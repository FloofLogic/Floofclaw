/* `fclaw internal ...` subcommands.
 *
 *   agent-llm   — child entrypoint spawned by the gateway's run scheduler.
 *                 Reads agent.json for model.ref, calls llm_call, writes
 *                 the response to --out.
 *   now-ms      — print monotonic milliseconds for elapsed-time math.
 *                 Used by shell smokes for elapsed-time math instead of
 *                 spawning python.
 *   free-port   — bind 0.0.0.0:0, print kernel-assigned port. Same
 *                 reason: smokes need a fresh port without python. */

#include "runtime.h"

#include "agent_exec.h"
#include "gateway/reactor.h"
#include "llm/llm.h"
#include "llm/media.h"
#include "support/timing.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *opt(int *i, int argc, char **argv, const char *flag) {
  if (strcmp(argv[*i], flag) != 0) return NULL;
  if (*i + 1 >= argc) return NULL;
  (*i)++;
  return argv[*i];
}

#define AGENT_LLM_MAX_MESSAGES 32

typedef struct {
  char *raw;
  char *system;
  char *tools_json;
  char *roles[AGENT_LLM_MAX_MESSAGES];
  char *contents[AGENT_LLM_MAX_MESSAGES];
  LlmMessage messages[AGENT_LLM_MAX_MESSAGES];
  size_t message_count;
  int allow_text_message;
} ParsedStructuredRequest;

static void parsed_structured_request_free(ParsedStructuredRequest *p) {
  if (!p) return;
  free(p->raw);
  free(p->system);
  free(p->tools_json);
  for (size_t i = 0; i < p->message_count; ++i) {
    free(p->roles[i]);
    free(p->contents[i]);
  }
  memset(p, 0, sizeof(*p));
}

static int parse_structured_request_file(const char *path,
                                         ParsedStructuredRequest *out) {
  JsonRef root, sys_ref, msgs_ref, tools_ref, atm_ref;
  if (!path || !out) return -1;
  memset(out, 0, sizeof(*out));
  if (fs_read_text(path, &out->raw, FS_READ_TEXT_DEFAULT_CAP * 4U) != 0 ||
      !out->raw)
    goto fail;
  if (json_ref_top_object(out->raw, &root) != 0) goto fail;
  if (json_ref_object_get(&root, "system", &sys_ref) == 0 &&
      sys_ref.type == JSON_REF_STRING) {
    out->system = json_ref_string_dup(&sys_ref);
    if (!out->system) goto fail;
  }
  if (json_ref_object_get_array(&root, "messages", &msgs_ref) == 0) {
    size_t n = json_ref_array_size(&msgs_ref);
    if (n > AGENT_LLM_MAX_MESSAGES) n = AGENT_LLM_MAX_MESSAGES;
    for (size_t i = 0; i < n; ++i) {
      JsonRef item, role_ref, content_ref;
      if (json_ref_array_get(&msgs_ref, i, &item) != 0 ||
          item.type != JSON_REF_OBJECT)
        continue;
      if (json_ref_object_get(&item, "role", &role_ref) != 0 ||
          role_ref.type != JSON_REF_STRING ||
          json_ref_object_get(&item, "content", &content_ref) != 0 ||
          content_ref.type != JSON_REF_STRING)
        continue;
      out->roles[out->message_count] = json_ref_string_dup(&role_ref);
      out->contents[out->message_count] = json_ref_string_dup(&content_ref);
      if (!out->roles[out->message_count] || !out->contents[out->message_count])
        goto fail;
      out->messages[out->message_count].role = out->roles[out->message_count];
      out->messages[out->message_count].content = out->contents[out->message_count];
      out->message_count++;
    }
  }
  if (json_ref_object_get_array(&root, "tools", &tools_ref) == 0 &&
      json_ref_array_size(&tools_ref) > 0U) {
    out->tools_json = json_ref_value_compact_dup(&tools_ref);
    if (!out->tools_json) goto fail;
  }
  if (json_ref_object_get(&root, "allow_text_message", &atm_ref) == 0 &&
      atm_ref.type == JSON_REF_BOOL &&
      strncmp(atm_ref.start, "true", 4) == 0)
    out->allow_text_message = 1;
  return 0;
fail:
  parsed_structured_request_free(out);
  return -1;
}

static int agent_llm_main(int argc, char **argv) {
  const char *agent = NULL, *floop = NULL, *run_dir = NULL, *step_id = NULL;
  const char *in_path = NULL, *req_path = NULL, *out_path = NULL, *media_path = NULL;
  char *step_input = NULL;
  ParsedStructuredRequest structured;
  int has_structured = 0;
  LlmMedia *media = NULL;
  size_t media_count = 0U;
  uint64_t media_bytes = 0U;
  char media_err[RT_LARGE];
  char response[LLM_RESP_MAX];
  char model_ref[RT_SMALL] = "";
  LlmProfile profile;
  int rc;

  memset(&structured, 0, sizeof(structured));
  for (int i = 0; i < argc; ++i) {
    const char *v;
    if ((v = opt(&i, argc, argv, "--agent"))     != NULL) agent     = v;
    else if ((v = opt(&i, argc, argv, "--floop")) != NULL) floop    = v;
    else if ((v = opt(&i, argc, argv, "--run-dir")) != NULL) run_dir  = v;
    else if ((v = opt(&i, argc, argv, "--step-id")) != NULL) step_id  = v;
    else if ((v = opt(&i, argc, argv, "--in"))      != NULL) in_path  = v;
    else if ((v = opt(&i, argc, argv, "--request")) != NULL) req_path = v;
    else if ((v = opt(&i, argc, argv, "--out"))     != NULL) out_path = v;
    else if ((v = opt(&i, argc, argv, "--media"))   != NULL) media_path = v;
    else {
      fprintf(stderr, "internal agent-llm: unknown arg %s\n", argv[i]);
      return 2;
    }
  }
  if (!agent || !run_dir || !step_id || !in_path || !out_path) {
    fprintf(stderr,
            "usage: fclaw internal agent-llm --agent <id> --run-dir <dir> "
            "--step-id <id> --in <path> --out <path> [--floop <name>] "
            "[--request <path>] [--media <manifest>]\n");
    return 2;
  }

  /* Read agent.json to pick up model.ref. */
  if (rt_agent_read_meta(floop ? floop : rt_default_loop(), agent, NULL, 0,
                         model_ref, sizeof(model_ref), NULL, 0) != 0)
    model_ref[0] = '\0';
  if (!model_ref[0]) {
    fprintf(stderr, "internal agent-llm: agent %s missing model.ref\n", agent);
    return 1;
  }
  {
    char profile_err[RT_LARGE];
    if (llm_load_profile_with_error(model_ref, &profile, profile_err,
                                    sizeof(profile_err)) != 0) {
      fprintf(stderr, "internal agent-llm: %s\n",
              profile_err[0] ? profile_err : "model profile load failed");
      return 1;
    }
  }

  /* Read agent step input. */
  if (fs_read_text(in_path, &step_input, FS_READ_TEXT_DEFAULT_CAP) != 0 || !step_input) {
    fprintf(stderr, "internal agent-llm: could not read %s\n", in_path);
    return 1;
  }
  if (req_path && req_path[0] &&
      parse_structured_request_file(req_path, &structured) == 0)
    has_structured = 1;
  (void)step_id;
  if (media_path &&
      llm_media_load(run_dir, media_path, &media, &media_count, &media_bytes,
                     media_err, sizeof(media_err)) != 0) {
    fprintf(stderr, "internal agent-llm: media load failed: %s\n",
            media_err[0] ? media_err : "unknown media error");
    parsed_structured_request_free(&structured);
    free(step_input);
    return 1;
  }
  {
    LlmRequest request = {step_input, media, media_count,
                          NULL, NULL, 0U, NULL, 0};
    if (has_structured) {
      request.system = structured.system;
      request.messages = structured.messages;
      request.message_count = structured.message_count;
      request.tools_json = structured.tools_json;
      request.allow_text_message = structured.allow_text_message;
    }
    rc = llm_call_request(run_dir, floop ? floop : rt_default_loop(), agent,
                          &profile, &request,
                          response, sizeof(response));
  }
  (void)media_bytes;
  llm_media_dispose(media);
  parsed_structured_request_free(&structured);
  free(step_input);
  if (rc != 0) {
    if (response[0] == '{')
      fprintf(stderr, "internal agent-llm: llm_call failed for %s: %.240s\n",
              agent, response);
    else
      fprintf(stderr, "internal agent-llm: llm_call failed for %s\n", agent);
    return 1;
  }
  if (fs_write_text_atomic(out_path, response) != 0) {
    fprintf(stderr, "internal agent-llm: could not write %s\n", out_path);
    return 1;
  }
  return 0;
}

static int now_ms_main(int argc, char **argv) {
  (void)argc; (void)argv;
  printf("%llu\n", (unsigned long long)fc_now_ms());
  return 0;
}

/* detach — run a command as a session-detached daemon child. Double
 * fork + setsid, stdio replaced with /dev/null (redirect inside the
 * command if a log is wanted), environment and cwd inherited. This is
 * the blessed detacher for subprocess managed actions that spawn a
 * completion waiter: it survives the action's own timeout kill, the
 * gateway's shutdown sweep, and a foreground Ctrl-C, exactly like the
 * intrinsic codex/claude runners (macOS ships no setsid(1)). */
static int detach_main(int argc, char **argv) {
  int start = 0;
  pid_t first;
  int pipefd[2];
  if (argc > 0 && strcmp(argv[0], "--") == 0) start = 1;
  if (argc - start < 1) {
    fprintf(stderr, "usage: fclaw internal detach -- <command> [args...]\n");
    return 2;
  }
  if (pipe(pipefd) != 0) {
    fprintf(stderr, "internal detach: pipe failed\n");
    return 1;
  }
  first = fork();
  if (first < 0) {
    close(pipefd[0]); close(pipefd[1]);
    fprintf(stderr, "internal detach: fork failed\n");
    return 1;
  }
  if (first == 0) {
    pid_t worker;
    close(pipefd[0]);
    if (setsid() < 0) _exit(111);
    worker = fork();
    if (worker < 0) _exit(112);
    if (worker > 0) {
      (void)write(pipefd[1], &worker, sizeof(worker));
      close(pipefd[1]);
      _exit(0);
    }
    close(pipefd[1]);
    {
      int devnull = open("/dev/null", O_RDWR);
      if (devnull >= 0) {
        (void)dup2(devnull, STDIN_FILENO);
        (void)dup2(devnull, STDOUT_FILENO);
        (void)dup2(devnull, STDERR_FILENO);
        if (devnull > 2) close(devnull);
      }
    }
    execvp(argv[start], &argv[start]);
    _exit(127);
  }
  close(pipefd[1]);
  {
    pid_t worker_pid = 0;
    ssize_t got = read(pipefd[0], &worker_pid, sizeof(worker_pid));
    int status = 0;
    close(pipefd[0]);
    (void)waitpid(first, &status, 0);
    if (got != (ssize_t)sizeof(worker_pid) || worker_pid <= 0) {
      fprintf(stderr, "internal detach: launch failed\n");
      return 1;
    }
    printf("{\"ok\":true,\"pid\":%lld}\n", (long long)worker_pid);
  }
  return 0;
}

static int free_port_main(int argc, char **argv) {
  (void)argc; (void)argv;
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) { perror("socket"); return 1; }
  struct sockaddr_in addr = {0};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    perror("bind"); close(s); return 1;
  }
  socklen_t len = sizeof(addr);
  if (getsockname(s, (struct sockaddr *)&addr, &len) != 0) {
    perror("getsockname"); close(s); return 1;
  }
  printf("%u\n", (unsigned)ntohs(addr.sin_port));
  close(s);
  return 0;
}

static int abort_op_main(int argc, char **argv) {
  const char *worker_handle = NULL;
  const char *text = "Operation aborted.";
  const char *root = getenv("FCLAW_ACTION_ROOT");
  int rc;
  for (int i = 0; i < argc; ++i) {
    const char *v;
    if ((v = opt(&i, argc, argv, "--worker-handle")) != NULL) worker_handle = v;
    else if ((v = opt(&i, argc, argv, "--text")) != NULL) text = v;
    else {
      fprintf(stderr, "internal abort-op: unknown arg %s\n", argv[i]);
      return 2;
    }
  }
  if (!worker_handle || !*worker_handle) {
    fprintf(stderr, "internal abort-op: --worker-handle is required\n");
    return 2;
  }
  if (root && *root && chdir(root) != 0) {
    fprintf(stderr, "internal abort-op: cannot enter %s: %s\n",
            root, strerror(errno));
    return 1;
  }
  rc = rt_operation_submit_abort_claim(worker_handle, text);
  return rc < 0 ? 1 : 0;
}

int rt_internal_main(int argc, char **argv) {
  if (argc < 1) {
    fprintf(stderr, "usage: fclaw internal <subcommand> ...\n"
                    "  subcommands: agent-llm, now-ms, free-port, detach, abort-op\n");
    return 2;
  }
  if (strcmp(argv[0], "agent-llm") == 0) return agent_llm_main(argc - 1, argv + 1);
  if (strcmp(argv[0], "detach")    == 0) return detach_main(argc - 1, argv + 1);
  if (strcmp(argv[0], "abort-op")  == 0) return abort_op_main(argc - 1, argv + 1);
  if (strcmp(argv[0], "now-ms")    == 0) return now_ms_main(argc - 1, argv + 1);
  if (strcmp(argv[0], "free-port") == 0) return free_port_main(argc - 1, argv + 1);
  fprintf(stderr, "internal: unknown subcommand %s\n", argv[0]);
  return 2;
}
