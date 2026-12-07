#include "test_support.h"

#include "../../runtime/agent_exec.h"
#include "../../runtime/llm/llm.h"
#include "../../runtime/llm/request.h"
#include "../../runtime/runtime.h"
#include "../../runtime/support/fsutil.h"
#include "../../runtime/support/json.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char *capture_env_value(const char *name) {
  const char *value = getenv(name);
  if (!value) return NULL;
  return strdup(value);
}

static void restore_env_value(const char *name, char *value) {
  if (!name) return;
  if (value) {
    (void)setenv(name, value, 1);
    free(value);
  } else {
    (void)unsetenv(name);
  }
}

static int fd_write_all(int fd, const void *bytes, size_t len) {
  const unsigned char *p = (const unsigned char *)bytes;
  size_t off = 0U;
  while (off < len) {
    ssize_t n = write(fd, p + off, len - off);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    off += (size_t)n;
  }
  return 0;
}

static int spawn_sse_server(const char *sse_body,
                            const char *capture_req_path,
                            int truncate_mid_chunk,
                            const char *count_path,
                            int stop_read_fd,
                            pid_t *pid_out,
                            unsigned *port_out) {
  struct sockaddr_in address;
  socklen_t address_len = sizeof(address);
  int listener;
  pid_t pid;
  if (!sse_body || !pid_out || !port_out) return -1;
  listener = socket(AF_INET, SOCK_STREAM, 0);
  if (listener < 0) return -1;
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
      listen(listener, 4) != 0 ||
      getsockname(listener, (struct sockaddr *)&address, &address_len) != 0) {
    close(listener);
    return -1;
  }
  *port_out = (unsigned)ntohs(address.sin_port);
  pid = fork();
  if (pid < 0) {
    close(listener);
    return -1;
  }
  if (pid == 0) {
    int max_accepts = truncate_mid_chunk ? 2 : 1;
    int accepted = 0;
    alarm(10);
    for (int i = 0; i < max_accepts; ++i) {
      char req[8192];
      ssize_t got;
      int client;
      if (i > 0 && stop_read_fd >= 0) {
        struct pollfd pfds[2];
        pfds[0].fd = listener;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = stop_read_fd;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        if (poll(pfds, 2, 2000) <= 0 || !(pfds[0].revents & POLLIN)) break;
      }
      client = accept(listener, NULL, NULL);
      if (client < 0) break;
      accepted++;
      got = read(client, req, sizeof(req) - 1);
      if (got > 0 && capture_req_path) {
        req[got] = '\0';
        (void)fs_write_text_atomic(capture_req_path, req);
      }
      if (truncate_mid_chunk) {
        char head[256];
        int hlen = snprintf(head, sizeof(head),
                            "HTTP/1.1 200 OK\r\n"
                            "Content-Type: text/event-stream\r\n"
                            "Transfer-Encoding: chunked\r\n"
                            "Connection: close\r\n\r\n"
                            "%zx\r\n",
                            strlen(sse_body));
        if (hlen > 0) {
          (void)fd_write_all(client, head, (size_t)hlen);
          (void)fd_write_all(client, sse_body, strlen(sse_body));
          (void)fd_write_all(client, "\r\n", 2);
        }
        /* Deliberately omit terminating 0\r\n\r\n chunk so curl sees
         * CURLE_PARTIAL_FILE after a text delta has already been emitted. */
      } else {
        char head[256];
        int hlen = snprintf(head, sizeof(head),
                            "HTTP/1.1 200 OK\r\n"
                            "Content-Type: text/event-stream\r\n"
                            "Content-Length: %zu\r\n"
                            "Connection: close\r\n\r\n",
                            strlen(sse_body));
        if (hlen > 0) {
          (void)fd_write_all(client, head, (size_t)hlen);
          (void)fd_write_all(client, sse_body, strlen(sse_body));
        }
      }
      close(client);
    }
    if (count_path) {
      char buf[32];
      snprintf(buf, sizeof(buf), "%d\n", accepted);
      (void)fs_write_text_atomic(count_path, buf);
    }
    if (stop_read_fd >= 0) close(stop_read_fd);
    close(listener);
    _exit(0);
  }
  close(listener);
  *pid_out = pid;
  return 0;
}

static int drain_progress_deltas(int read_fd, char *joined, size_t joined_cap,
                                 int *event_count_out) {
  char buf[8192];
  size_t used = 0;
  size_t joined_len = 0;
  int count = 0;
  char *line;
  joined[0] = '\0';
  for (;;) {
    ssize_t n = read(read_fd, buf + used, sizeof(buf) - 1 - used);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    used += (size_t)n;
    if (used + 1 >= sizeof(buf)) break;
  }
  buf[used] = '\0';
  line = buf;
  while (line && *line) {
    char *nl = strchr(line, '\n');
    JsonRef root;
    char kind[64] = "", delta[512] = "";
    if (nl) *nl = '\0';
    if (json_ref_top_object(line, &root) == 0 &&
        json_ref_object_get_string(&root, "kind", kind, sizeof(kind)) == 0 &&
        strcmp(kind, "assistant_text_delta") == 0 &&
        json_ref_object_get_string(&root, "delta", delta, sizeof(delta)) == 0) {
      size_t dlen = strlen(delta);
      if (joined_len + dlen + 1 <= joined_cap) {
        memcpy(joined + joined_len, delta, dlen);
        joined_len += dlen;
        joined[joined_len] = '\0';
      }
      count++;
    }
    line = nl ? nl + 1 : NULL;
  }
  if (event_count_out) *event_count_out = count;
  return 0;
}

int llm_sse_streams_all_four_http_providers_over_loopback(void) {
  typedef struct {
    const char *label;
    const char *kind;
    const char *url_suffix;
    const char *model;
    const char *sse_body;
    const char *expect_req_1;
    const char *expect_req_2;
    const char *expect_meta_usage;
  } SseCase;

  static const SseCase cases[] = {
    {
      "anthropic", "http", "/v1/messages", "claude-test",
      "event: message_start\n"
      "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":20,\"cache_read_input_tokens\":100,\"cache_creation_input_tokens\":30,\"output_tokens\":1}}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"secret\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"{\\\"calls\\\":[{\\\"name\\\":\\\"message\\\",\\\"args\\\":{\\\"message\\\":\\\"Hello \"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"stream!\\\"}}]}\"}}\n\n"
      "event: message_delta\n"
      "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":18}}\n\n",
      "anthropic-version: 2023-06-01",
      "\"stream\":true",
      "\"input_tokens\":150,\"output_tokens\":18,\"total_tokens\":168,\"provider_cached_input_tokens\":100,\"provider_cache_creation_input_tokens\":30"
    },
    {
      "openai_chat", "openai_chat", "/v1/chat/completions", "gpt-test",
      "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"{\\\"calls\\\":[{\\\"name\\\":\\\"message\\\",\\\"args\\\":{\\\"message\\\":\\\"Hello \"},\"finish_reason\":null}],\"usage\":null}\n\n"
      "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"stream!\\\"}}]}\"},\"finish_reason\":\"stop\"}]}\n\n"
      "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":60,\"completion_tokens\":14,\"total_tokens\":74,\"prompt_tokens_details\":{\"cached_tokens\":25}}}\n\n"
      "data: [DONE]\n\n",
      "Accept: text/event-stream",
      "\"stream\":true,\"stream_options\":{\"include_usage\":true}",
      "\"input_tokens\":60,\"output_tokens\":14,\"total_tokens\":74,\"provider_cached_input_tokens\":25"
    },
    {
      "openai_responses", "openai_responses", "/v1/responses", "gpt-resp-test",
      "event: response.output_text.delta\n"
      "data: {\"type\":\"response.output_text.delta\",\"delta\":\"{\\\"calls\\\":[{\\\"name\\\":\\\"message\\\",\\\"args\\\":{\\\"message\\\":\\\"Hello \"}\n\n"
      "event: response.output_text.delta\n"
      "data: {\"type\":\"response.output_text.delta\",\"delta\":\"stream!\\\"}}]}\"}\n\n"
      "event: response.completed\n"
      "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\",\"usage\":{\"input_tokens\":45,\"output_tokens\":11,\"input_tokens_details\":{\"cached_tokens\":12}}}}\n\n",
      "Accept: text/event-stream",
      "\"stream\":true}",
      "\"input_tokens\":45,\"output_tokens\":11,\"total_tokens\":56,\"provider_cached_input_tokens\":12"
    },
    {
      "gemini", "gemini_key", "/v1beta", "gemini-test",
      "data: {\"candidates\":[{\"content\":{\"parts\":[{\"thought\":true,\"text\":\"plan\"}]}}]}\n\n"
      "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"{\\\"calls\\\":[{\\\"name\\\":\\\"message\\\",\\\"args\\\":{\\\"message\\\":\\\"Hello \"}]}}]}\n\n"
      "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"stream!\\\"}}]}\"}]},\"finishReason\":\"STOP\"}],\"usageMetadata\":{\"promptTokenCount\":33,\"candidatesTokenCount\":8,\"thoughtsTokenCount\":4,\"totalTokenCount\":45,\"cachedContentTokenCount\":11}}\n\n",
      "/v1beta/models/gemini-test:streamGenerateContent?alt=sse",
      "Accept: text/event-stream",
      "\"input_tokens\":33,\"output_tokens\":12,\"total_tokens\":45,\"provider_cached_input_tokens\":11"
    }
  };

  char *saved_registry = capture_env_value("FCLAW_LLM_REGISTRY");
  char *saved_progress = capture_env_value("FCLAW_PROGRESS_FD");
  char *saved_disable = capture_env_value("FCLAW_DISABLE_LLM_STREAM");
  char *saved_retries = capture_env_value("FCLAW_LLM_MAX_RETRIES");
  int rc = 0;

  rc |= test_reset_workspace();
  (void)unsetenv("FCLAW_DISABLE_LLM_STREAM");
  (void)setenv("FCLAW_LLM_MAX_RETRIES", "0", 1);

  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    char reg_path[128], req_path[128], run_dir[128], meta_path[256], raw_path[256];
    char reg_json[1024], fd_text[32], response[LLM_RESP_MAX], joined[512];
    char *req_text = NULL, *meta_text = NULL, *raw_text = NULL;
    LlmProfile profile;
    int pfd[2] = {-1, -1};
    int delta_events = 0;
    pid_t server = -1;
    unsigned port = 0;
    int status = 0;

    snprintf(reg_path, sizeof(reg_path), "workspace/sse_reg_%s.json", cases[i].label);
    snprintf(req_path, sizeof(req_path), "workspace/sse_req_%s.txt", cases[i].label);
    snprintf(run_dir, sizeof(run_dir), "workspace/runs/run_sse_%s", cases[i].label);
    snprintf(meta_path, sizeof(meta_path), "%s/provider_calls/001_meta.json", run_dir);
    snprintf(raw_path, sizeof(raw_path), "%s/provider_calls/001_raw_response.json", run_dir);

    rc |= test_mkdir_p(run_dir);
    rc |= expect(spawn_sse_server(cases[i].sse_body, req_path, 0, NULL, -1,
                                  &server, &port) == 0,
                 "loopback SSE server starts");
    snprintf(reg_json, sizeof(reg_json),
             "{\"version\":1,\"providers\":[{\"id\":\"p_%s\",\"kind\":\"%s\","
             "\"url\":\"http://127.0.0.1:%u%s\"}]}\n",
             cases[i].label, cases[i].kind, port, cases[i].url_suffix);
    rc |= test_write_file(reg_path, reg_json);
    (void)setenv("FCLAW_LLM_REGISTRY", reg_path, 1);

    rc |= expect(pipe(pfd) == 0, "create progress pipe");
    snprintf(fd_text, sizeof(fd_text), "%d", pfd[1]);
    (void)setenv("FCLAW_PROGRESS_FD", fd_text, 1);

    memset(&profile, 0, sizeof(profile));
    snprintf(profile.id, sizeof(profile.id), "prof_%s", cases[i].label);
    snprintf(profile.provider, sizeof(profile.provider), "p_%s", cases[i].label);
    snprintf(profile.model, sizeof(profile.model), "%s", cases[i].model);
    profile.max_output_tokens = 256;

    rc |= expect(llm_call(run_dir, "hello", "agent", &profile, "hi",
                          response, sizeof(response)) == 0,
                 "loopback SSE llm_call succeeds");
    close(pfd[1]);
    drain_progress_deltas(pfd[0], joined, sizeof(joined), &delta_events);
    close(pfd[0]);
    if (server > 0) (void)waitpid(server, &status, 0);

    rc |= expect(strcmp(response,
                        "{\"calls\":[{\"name\":\"message\",\"args\":{\"message\":\"Hello stream!\"}}]}") == 0,
                 "normalized response carries full reassembled call");
    rc |= expect(delta_events >= 2 && strcmp(joined, "Hello stream!") == 0,
                 "incremental assistant_text_delta events reassemble exact reply");

    rc |= test_read_file(req_path, &req_text);
    rc |= expect_substr(req_text, cases[i].expect_req_1,
                        "outbound HTTP request carries provider streaming marker 1");
    rc |= expect_substr(req_text, cases[i].expect_req_2,
                        "outbound HTTP request carries provider streaming marker 2");
    rc |= test_read_file(meta_path, &meta_text);
    rc |= expect_substr(meta_text, cases[i].expect_meta_usage,
                        "provider meta records exact streamed token usage");
    rc |= test_read_file(raw_path, &raw_text);
    rc |= expect_substr(raw_text, "data:",
                        "raw provider artifact retains SSE wire transcript");
    free(req_text);
    free(meta_text);
    free(raw_text);
  }

  restore_env_value("FCLAW_LLM_REGISTRY", saved_registry);
  restore_env_value("FCLAW_PROGRESS_FD", saved_progress);
  restore_env_value("FCLAW_DISABLE_LLM_STREAM", saved_disable);
  restore_env_value("FCLAW_LLM_MAX_RETRIES", saved_retries);
  return rc;
}

int llm_sse_does_not_retry_after_first_delta_is_emitted(void) {
  static const char partial_sse[] =
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,"
      "\"delta\":{\"type\":\"text_delta\",\"text\":\"{\\\"calls\\\":[{\\\"name\\\":\\\"message\\\",\\\"args\\\":{\\\"message\\\":\\\"Part\"}}\n\n";
  char *saved_registry = capture_env_value("FCLAW_LLM_REGISTRY");
  char *saved_progress = capture_env_value("FCLAW_PROGRESS_FD");
  char *saved_disable = capture_env_value("FCLAW_DISABLE_LLM_STREAM");
  char *saved_retries = capture_env_value("FCLAW_LLM_MAX_RETRIES");
  char reg_json[512], fd_text[32], response[LLM_RESP_MAX], joined[256];
  char *count_text = NULL;
  LlmProfile profile;
  int pfd[2] = {-1, -1};
  int stop_pipe[2] = {-1, -1};
  int delta_events = 0;
  pid_t server = -1;
  unsigned port = 0;
  int status = 0;
  int rc = 0;

  rc |= test_reset_workspace();
  rc |= test_mkdir_p("workspace/runs/run_sse_noretry");
  (void)unsetenv("FCLAW_DISABLE_LLM_STREAM");
  (void)setenv("FCLAW_LLM_MAX_RETRIES", "2", 1);

  rc |= expect(pipe(stop_pipe) == 0, "create server stop pipe");
  rc |= expect(spawn_sse_server(partial_sse, NULL, 1,
                                "workspace/sse_noretry_count.txt",
                                stop_pipe[0],
                                &server, &port) == 0,
               "truncating loopback SSE server starts");
  close(stop_pipe[0]);
  snprintf(reg_json, sizeof(reg_json),
           "{\"version\":1,\"providers\":[{\"id\":\"p_trunc\",\"kind\":\"http\","
           "\"url\":\"http://127.0.0.1:%u/v1/messages\"}]}\n", port);
  rc |= test_write_file("workspace/sse_noretry_reg.json", reg_json);
  (void)setenv("FCLAW_LLM_REGISTRY", "workspace/sse_noretry_reg.json", 1);

  rc |= expect(pipe(pfd) == 0, "create progress pipe");
  snprintf(fd_text, sizeof(fd_text), "%d", pfd[1]);
  (void)setenv("FCLAW_PROGRESS_FD", fd_text, 1);

  memset(&profile, 0, sizeof(profile));
  snprintf(profile.id, sizeof(profile.id), "prof_trunc");
  snprintf(profile.provider, sizeof(profile.provider), "p_trunc");
  snprintf(profile.model, sizeof(profile.model), "claude-test");
  profile.max_output_tokens = 256;

  rc |= expect(llm_call("workspace/runs/run_sse_noretry", "hello", "agent",
                        &profile, "hi", response, sizeof(response)) != 0,
               "truncated SSE stream fails");
  (void)write(stop_pipe[1], "x", 1);
  close(stop_pipe[1]);
  close(pfd[1]);
  drain_progress_deltas(pfd[0], joined, sizeof(joined), &delta_events);
  close(pfd[0]);
  if (server > 0) (void)waitpid(server, &status, 0);

  rc |= expect(delta_events >= 1 && strcmp(joined, "Part") == 0,
               "first delta was emitted before connection dropped");
  rc |= test_read_file("workspace/sse_noretry_count.txt", &count_text);
  rc |= expect(count_text && atoi(count_text) == 1,
               "HTTP client did not retry once user-visible delta was emitted");
  free(count_text);

  restore_env_value("FCLAW_LLM_REGISTRY", saved_registry);
  restore_env_value("FCLAW_PROGRESS_FD", saved_progress);
  restore_env_value("FCLAW_DISABLE_LLM_STREAM", saved_disable);
  restore_env_value("FCLAW_LLM_MAX_RETRIES", saved_retries);
  return rc;
}

int agent_prompt_escape_expansion_fails_at_preparation(void) {
  /* Heap-owned: RtActionRegistry (~850KB) + RtContext (~170KB) exceed the
   * 1MB small-stack robustness gate when placed together on the stack. */
  RtContext *ctx = NULL;
  RtStep step;
  RtActionRegistry *actions = NULL;
  RtAgentMeta meta;
  RtAgentInvocation *inv = NULL;
  char *prompt_quotes = NULL;
  char err[RT_LARGE] = "";
  int rc = 0;

  rc |= test_reset_workspace();
  rc |= test_mkdir_p("floops/budget_test/agents/quotey");
  rc |= test_mkdir_p("workspace/runs/run_budget_prep");
  ctx = (RtContext *)calloc(1, sizeof(*ctx));
  actions = (RtActionRegistry *)calloc(1, sizeof(*actions));
  prompt_quotes = (char *)malloc(42000U);
  inv = (RtAgentInvocation *)calloc(1, sizeof(*inv));
  rc |= expect(ctx != NULL && actions != NULL &&
                   prompt_quotes != NULL && inv != NULL,
               "allocate prompt fixture and invocation");
  if (!ctx || !actions || !prompt_quotes || !inv) {
    free(ctx);
    free(actions);
    free(prompt_quotes);
    free(inv);
    return rc;
  }
  /* 40,000 raw quote chars fit RT_XL - 1 (65,535) easily, but JSON escaping
   * doubles them past LLM_TEXT_ESCAPED_PROMPT_MAX (65,536). */
  memset(prompt_quotes, '"', 40000U);
  snprintf(prompt_quotes + 40000U, 2000U, "\n{{json}}\n");
  rc |= test_write_file("floops/budget_test/agents/quotey/prompt.md",
                        prompt_quotes);

  snprintf(ctx->run_id, sizeof(ctx->run_id), "run_budget_prep");
  snprintf(ctx->run_dir, sizeof(ctx->run_dir), "workspace/runs/run_budget_prep");
  snprintf(ctx->workspace, sizeof(ctx->workspace), "workspace");
  snprintf(ctx->context_id, sizeof(ctx->context_id), "cli");
  snprintf(ctx->event_kind, sizeof(ctx->event_kind), "user_message");
  snprintf(ctx->user_text, sizeof(ctx->user_text), "hi");

  memset(&step, 0, sizeof(step));
  snprintf(step.id, sizeof(step.id), "quotey");
  snprintf(step.target, sizeof(step.target), "quotey");

  memset(&meta, 0, sizeof(meta));
  snprintf(meta.id, sizeof(meta.id), "quotey");
  snprintf(meta.executor, sizeof(meta.executor), "llm");
  meta.conversational_payload_only = 1;

  rc |= expect(rt_action_registry_load(actions, err, sizeof(err)) == 0,
               "action registry loads");
  rc |= expect(rt_agent_prepare_invocation(ctx, "budget_test", &step, "llm",
                                           actions, &meta, NULL, 0, inv) != 0,
               "escape-expanded prompt fails during preparation");
  rc |= expect_substr(inv->prepare_error_message, "escaped prompt is",
                      "preparation error names measured escaped byte size");
  rc |= expect_substr(inv->prepare_error_message, "65536-byte request boundary",
                      "preparation error names exact unified request cap");

  free(ctx);
  free(actions);
  free(prompt_quotes);
  free(inv);
  return rc;
}

int llm_native_tool_calls_stream_and_normalize_all_four_providers(void) {
  static const char tools_json[] =
      "[{\"name\":\"read_file\",\"description\":\"Read a file.\","
      "\"args\":{\"type\":\"object\",\"required\":[\"op\",\"path\"],"
      "\"additionalProperties\":false,\"properties\":{"
      "\"op\":{\"type\":\"string\",\"enum\":[\"start\"]},"
      "\"path\":{\"type\":\"string\"}}}},"
      "{\"name\":\"message\",\"description\":\"Send a message.\","
      "\"args\":{\"type\":\"object\",\"required\":[\"message\"],"
      "\"additionalProperties\":false,\"properties\":{"
      "\"message\":{\"type\":\"string\"}}}},"
      "{\"name\":\"task.update\",\"description\":\"Update task state.\","
      "\"args\":{\"type\":\"object\",\"required\":[\"task_id\",\"state\"],"
      "\"additionalProperties\":false,\"properties\":{"
      "\"task_id\":{\"type\":\"string\"},\"state\":{\"type\":\"string\"}}}}]";
  typedef struct {
    const char *label;
    const char *kind;
    const char *url_suffix;
    const char *model;
    const char *sse_body;
    const char *expect_req;
    const char *expect_no_req;
    const char *expect_norm;
    const char *expect_deltas;
  } NativeCase;

  static const NativeCase cases[] = {
    {
      "anthropic_tools", "http", "/v1/messages", "claude-v2",
      "event: message_start\n"
      "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":10,\"cache_read_input_tokens\":40,\"output_tokens\":1}}}\n\n"
      "event: content_block_start\n"
      "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"tool_use\",\"id\":\"tu_1\",\"name\":\"read_file\",\"input\":{}}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"op\\\":\\\"start\\\",\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"\\\"path\\\":\\\"README.md\\\"}\"}}\n\n"
      "event: content_block_start\n"
      "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"tool_use\",\"id\":\"tu_2\",\"name\":\"task_update\",\"input\":{}}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"task_id\\\":\\\"t1\\\",\\\"state\\\":\\\"completed\\\"}\"}}\n\n"
      "event: message_delta\n"
      "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":22}}\n\n",
      "\"cache_control\":{\"type\":\"ephemeral\"}",
      NULL,
      "{\"calls\":[{\"name\":\"read_file\",\"args\":{\"op\":\"start\",\"path\":\"README.md\"}},{\"name\":\"task.update\",\"args\":{\"task_id\":\"t1\",\"state\":\"completed\"}}]}",
      ""
    },
    {
      "openai_chat_tools", "openai_chat", "/v1/chat/completions", "gpt-v2",
      "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c1\",\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{\\\"op\\\":\\\"start\\\",\"}}]}}]}\n\n"
      "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"\\\"path\\\":\\\"README.md\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
      "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":30,\"completion_tokens\":9,\"total_tokens\":39}}\n\n"
      "data: [DONE]\n\n",
      "\"tools\":[{\"type\":\"function\",\"function\":{\"name\":\"read_file\"",
      NULL,
      "{\"calls\":[{\"name\":\"read_file\",\"args\":{\"op\":\"start\",\"path\":\"README.md\"}}]}",
      ""
    },
    {
      "openai_resp_tools", "openai_responses", "/v1/responses", "gpt-resp-v2",
      "event: response.output_item.added\n"
      "data: {\"type\":\"response.output_item.added\",\"output_index\":0,\"item\":{\"type\":\"function_call\",\"name\":\"task_update\"}}\n\n"
      "event: response.function_call_arguments.delta\n"
      "data: {\"type\":\"response.function_call_arguments.delta\",\"output_index\":0,\"delta\":\"{\\\"task_id\\\":\\\"t2\\\",\"}\n\n"
      "event: response.function_call_arguments.delta\n"
      "data: {\"type\":\"response.function_call_arguments.delta\",\"output_index\":0,\"delta\":\"\\\"state\\\":\\\"completed\\\"}\"}\n\n"
      "event: response.completed\n"
      "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\",\"usage\":{\"input_tokens\":25,\"output_tokens\":7}}}\n\n",
      "\"instructions\":\"System instructions.\"",
      NULL,
      "{\"calls\":[{\"name\":\"task.update\",\"args\":{\"task_id\":\"t2\",\"state\":\"completed\"}}]}",
      ""
    },
    {
      "gemini_tools", "gemini_key", "/v1beta", "gemini-v2",
      "data: {\"candidates\":[{\"content\":{\"parts\":[{\"functionCall\":{\"name\":\"read_file\",\"args\":{\"op\":\"start\",\"path\":\"README.md\"}}}]},\"finishReason\":\"STOP\"}],\"usageMetadata\":{\"promptTokenCount\":20,\"candidatesTokenCount\":6,\"totalTokenCount\":26}}\n\n",
      "\"functionDeclarations\":[{\"name\":\"read_file\"",
      "additionalProperties",
      "{\"calls\":[{\"name\":\"read_file\",\"args\":{\"op\":\"start\",\"path\":\"README.md\"}}]}",
      ""
    },
    {
      "anthropic_msg_tool_stream", "http", "/v1/messages", "claude-v2",
      "event: content_block_start\n"
      "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"tool_use\",\"id\":\"tu_m\",\"name\":\"message\",\"input\":{}}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"message\\\":\\\"Hi \"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"native!\\\"}\"}}\n\n"
      "event: message_delta\n"
      "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":5}}\n\n",
      "\"tools\":",
      NULL,
      "{\"calls\":[{\"name\":\"message\",\"args\":{\"message\":\"Hi native!\"}}]}",
      "Hi native!"
    },
    {
      "openai_plain_text_stream", "openai_chat", "/v1/chat/completions", "gpt-v2",
      "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Plain \"},\"finish_reason\":null}]}\n\n"
      "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"reply!\"},\"finish_reason\":\"stop\"}]}\n\n"
      "data: [DONE]\n\n",
      "\"messages\":[{\"role\":\"system\",\"content\":\"System instructions.\"}",
      NULL,
      "{\"calls\":[{\"name\":\"message\",\"args\":{\"message\":\"Plain reply!\"}}]}",
      "Plain reply!"
    }
  };

  char *saved_registry = capture_env_value("FCLAW_LLM_REGISTRY");
  char *saved_progress = capture_env_value("FCLAW_PROGRESS_FD");
  char *saved_disable = capture_env_value("FCLAW_DISABLE_LLM_STREAM");
  char *saved_retries = capture_env_value("FCLAW_LLM_MAX_RETRIES");
  int rc = 0;

  rc |= test_reset_workspace();
  (void)unsetenv("FCLAW_DISABLE_LLM_STREAM");
  (void)setenv("FCLAW_LLM_MAX_RETRIES", "0", 1);

  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    char reg_path[128], req_path[128], run_dir[128];
    char reg_json[1024], fd_text[32], response[LLM_RESP_MAX], joined[512];
    char *req_text = NULL;
    LlmProfile profile;
    LlmMessage msg = {"user", "{\"event\":{\"text\":\"go\"}}"};
    LlmRequest req = {0};
    int pfd[2] = {-1, -1};
    int delta_events = 0;
    pid_t server = -1;
    unsigned port = 0;
    int status = 0;

    snprintf(reg_path, sizeof(reg_path), "workspace/nt_reg_%s.json", cases[i].label);
    snprintf(req_path, sizeof(req_path), "workspace/nt_req_%s.txt", cases[i].label);
    snprintf(run_dir, sizeof(run_dir), "workspace/runs/run_nt_%s", cases[i].label);
    rc |= test_mkdir_p(run_dir);
    rc |= expect(spawn_sse_server(cases[i].sse_body, req_path, 0, NULL, -1,
                                  &server, &port) == 0,
                 "native tool loopback SSE server starts");
    snprintf(reg_json, sizeof(reg_json),
             "{\"version\":1,\"providers\":[{\"id\":\"p_%s\",\"kind\":\"%s\","
             "\"url\":\"http://127.0.0.1:%u%s\"}]}\n",
             cases[i].label, cases[i].kind, port, cases[i].url_suffix);
    rc |= test_write_file(reg_path, reg_json);
    (void)setenv("FCLAW_LLM_REGISTRY", reg_path, 1);

    rc |= expect(pipe(pfd) == 0, "create progress pipe");
    snprintf(fd_text, sizeof(fd_text), "%d", pfd[1]);
    (void)setenv("FCLAW_PROGRESS_FD", fd_text, 1);

    memset(&profile, 0, sizeof(profile));
    snprintf(profile.id, sizeof(profile.id), "prof_%s", cases[i].label);
    snprintf(profile.provider, sizeof(profile.provider), "p_%s", cases[i].label);
    snprintf(profile.model, sizeof(profile.model), "%s", cases[i].model);
    profile.max_output_tokens = 256;

    req.text = "flat fallback";
    req.system = "System instructions.";
    req.messages = &msg;
    req.message_count = 1U;
    req.tools_json = tools_json;
    req.allow_text_message = 1;

    rc |= expect(llm_call_request(run_dir, "hello", "agent", &profile, &req,
                                  response, sizeof(response)) == 0,
                 "native tool loopback llm_call_request succeeds");
    close(pfd[1]);
    drain_progress_deltas(pfd[0], joined, sizeof(joined), &delta_events);
    close(pfd[0]);
    if (server > 0) (void)waitpid(server, &status, 0);

    rc |= expect(strcmp(response, cases[i].expect_norm) == 0,
                 "native response normalizes to exact canonical calls JSON");
    rc |= expect(strcmp(joined, cases[i].expect_deltas) == 0,
                 "progress deltas match expected streamed text");
    rc |= test_read_file(req_path, &req_text);
    rc |= expect_substr(req_text, cases[i].expect_req,
                        "outbound native request carries expected provider field");
    if (cases[i].expect_no_req)
      rc |= expect_no_substr(req_text, cases[i].expect_no_req,
                             "outbound native request omits forbidden provider keyword");
    free(req_text);
  }

  restore_env_value("FCLAW_LLM_REGISTRY", saved_registry);
  restore_env_value("FCLAW_PROGRESS_FD", saved_progress);
  restore_env_value("FCLAW_DISABLE_LLM_STREAM", saved_disable);
  restore_env_value("FCLAW_LLM_MAX_RETRIES", saved_retries);
  return rc;
}

int agent_progressive_tool_discovery_promotes_action_list_preserving_prefix(void) {
  /* Heap-owned: RtActionRegistry (~850KB) + RtContext (~170KB) exceed the
   * 1MB small-stack robustness gate when placed together on the stack. */
  RtActionRegistry *actions = NULL;
  RtAgentMeta meta, bad_meta;
  RtContext *ctx = NULL;
  RtStep step;
  RtAgentInvocation *inv = NULL;
  char err[RT_LARGE] = "";
  char *req1 = NULL, *req2 = NULL;
  int rc = 0;

  rc |= test_reset_workspace();
  rc |= test_mkdir_p("floops/prog_test/agents/disc");
  rc |= test_mkdir_p("floops/prog_test/agents/bad_disc");
  rc |= test_mkdir_p("workspace/runs/run_prog_1");
  rc |= test_mkdir_p("workspace/runs/run_prog_2");
  rc |= test_write_file(
      "floops/prog_test/agents/disc/agent.json",
      "{\"id\":\"disc\",\"executor\":\"llm\",\"model\":{\"ref\":\"hello\"},"
      "\"actions\":[\"message\",\"action_list\",\"read_file\",\"bash\"],"
      "\"bootstrap_actions\":[\"message\",\"action_list\"],"
      "\"autocomplete_message_task_on_send\":true,"
      "\"listen\":[\"event\"]}\n");
  rc |= test_write_file(
      "floops/prog_test/agents/disc/prompt.md",
      "You discover actions on demand.\n{{json}}\n");
  rc |= test_write_file(
      "floops/prog_test/agents/bad_disc/agent.json",
      "{\"id\":\"bad_disc\",\"executor\":\"llm\",\"model\":{\"ref\":\"hello\"},"
      "\"actions\":[\"message\"],"
      "\"bootstrap_actions\":[\"message\",\"bash\"],"
      "\"listen\":[\"event\"]}\n");

  actions = (RtActionRegistry *)calloc(1, sizeof(*actions));
  ctx = (RtContext *)calloc(1, sizeof(*ctx));
  inv = (RtAgentInvocation *)calloc(1, sizeof(*inv));
  rc |= expect(actions != NULL && ctx != NULL && inv != NULL,
               "allocate progressive discovery test state");
  if (!actions || !ctx || !inv) {
    free(actions);
    free(ctx);
    free(inv);
    return rc;
  }

  rc |= expect(rt_action_registry_load(actions, err, sizeof(err)) == 0,
               "action registry loads");
  memset(&bad_meta, 0, sizeof(bad_meta));
  rc |= expect(rt_agent_read_action_allowlist("prog_test", "bad_disc", "llm",
                                              actions, &bad_meta,
                                              err, sizeof(err)) != 0,
               "unauthorized bootstrap_actions entry fails at load");
  rc |= expect_substr(err, "not authorized by actions",
                      "bootstrap_actions error explains authorization rule");

  memset(&meta, 0, sizeof(meta));
  snprintf(meta.id, sizeof(meta.id), "disc");
  snprintf(meta.executor, sizeof(meta.executor), "llm");
  rc |= expect(rt_agent_read_action_allowlist("prog_test", "disc", "llm",
                                              actions, &meta,
                                              err, sizeof(err)) == 0,
               "valid bootstrap_actions loads");
  rc |= expect(rt_agent_read_listen_config("prog_test", "disc", "llm",
                                           &meta, err, sizeof(err)) == 0,
               "listen config loads");
  rc |= expect(meta.has_bootstrap_actions && meta.bootstrap_action_count == 2U,
               "bootstrap_actions stores exactly 2 turn-1 tools");
  rc |= expect(rt_agent_allows_action(&meta, rt_action_registry_find(actions, "read_file")) &&
                   rt_agent_allows_action(&meta, rt_action_registry_find(actions, "bash")),
               "full actions allowlist stays authorized behind bootstrap_actions");

  /* Turn 1: only bootstrap_actions declared. */
  snprintf(ctx->run_id, sizeof(ctx->run_id), "run_prog_1");
  snprintf(ctx->run_dir, sizeof(ctx->run_dir), "workspace/runs/run_prog_1");
  snprintf(ctx->workspace, sizeof(ctx->workspace), "workspace");
  snprintf(ctx->context_id, sizeof(ctx->context_id), "cli");
  snprintf(ctx->event_kind, sizeof(ctx->event_kind), "user_message");
  snprintf(ctx->user_text, sizeof(ctx->user_text), "read README.md");
  snprintf(ctx->event_payload_json, sizeof(ctx->event_payload_json), "{\"text\":\"read README.md\"}");
  memset(&step, 0, sizeof(step));
  snprintf(step.id, sizeof(step.id), "disc");
  snprintf(step.target, sizeof(step.target), "disc");

  rc |= expect(rt_agent_prepare_invocation(ctx, "prog_test", &step, "llm",
                                           actions, &meta, NULL, 0, inv) == 0,
               "turn 1 invocation prepares");
  rc |= test_read_file(inv->llm_request_path, &req1);
  rc |= expect_substr(req1, "\"name\":\"message\"", "turn 1 includes bootstrap message");
  rc |= expect_substr(req1, "\"name\":\"action_list\"", "turn 1 includes bootstrap action_list");
  rc |= expect_no_substr(req1, "\"name\":\"read_file\"", "turn 1 omits undiscovered read_file");
  rc |= expect_no_substr(req1, "\"name\":\"bash\"", "turn 1 omits undiscovered bash");

  /* Turn 2: operation_result carries action_list(name="read_file") plus an
   * unauthorized mention of write_file (which must NOT be promoted!). */
  snprintf(ctx->run_id, sizeof(ctx->run_id), "run_prog_2");
  snprintf(ctx->run_dir, sizeof(ctx->run_dir), "workspace/runs/run_prog_2");
  snprintf(ctx->event_kind, sizeof(ctx->event_kind), "operation_result");
  snprintf(ctx->event_payload_json, sizeof(ctx->event_payload_json),
           "{\"action\":\"action_list\",\"result\":{\"text\":\"Action contract read_file:\\n[...] Action contract write_file:\\n[...]\",\"discovered_action\":\"read_file\"}}");

  rc |= expect(rt_agent_prepare_invocation(ctx, "prog_test", &step, "llm",
                                           actions, &meta, NULL, 0, inv) == 0,
               "turn 2 invocation prepares");
  rc |= test_read_file(inv->llm_request_path, &req2);
  rc |= expect_substr(req2, "\"name\":\"read_file\"",
                      "turn 2 promotes authorized discovered read_file");
  rc |= expect_no_substr(req2, "\"name\":\"bash\"",
                         "turn 2 still omits undiscovered bash");
  rc |= expect_no_substr(req2, "\"name\":\"write_file\"",
                         "turn 2 refuses to promote unauthorized action");
  {
    const char *p_msg = strstr(req2, "\"name\":\"message\"");
    const char *p_al = strstr(req2, "\"name\":\"action_list\"");
    const char *p_rf = strstr(req2, "\"name\":\"read_file\"");
    rc |= expect(p_msg && p_al && p_rf && p_msg < p_al && p_al < p_rf,
                 "discovered tool appends after bootstrap_actions preserving prefix order");
  }

  free(req1);
  free(req2);
  free(actions);
  free(ctx);
  free(inv);
  return rc;
}

int agent_structured_repair_appends_multi_turn_messages_with_identical_prefix(void) {
  char *saved_mock_paths = capture_env_value("LLM_MOCK_RESPONSE_PATHS");
  char run_id[RT_SMALL] = "";
  char req1_path[PATH_MAX], req2_path[PATH_MAX];
  char *run_out = NULL, *req1 = NULL, *req2 = NULL;
  JsonRef r1, r2, s1, s2, t1, t2, m2;
  char *sys1 = NULL, *sys2 = NULL, *tools1 = NULL, *tools2 = NULL;
  int rc = 0;

  rc |= test_reset_workspace();
  rc |= test_mkdir_p("floops/repair_v2/agents/worker");
  rc |= test_write_file(
      "floops/repair_v2/loop.json",
      "{\"version\":1,\"name\":\"repair_v2\",\"steps\":[{\"id\":\"worker\",\"type\":\"agent\",\"agent\":\"worker\"}]}\n");
  rc |= test_write_file(
      "floops/repair_v2/agents/worker/agent.json",
      "{\"id\":\"worker\",\"executor\":\"llm\",\"model\":{\"ref\":\"hello\"},"
      "\"actions\":[\"message\",\"bash\"],"
      "\"autocomplete_message_task_on_send\":true,"
      "\"repair_attempts\":1,"
      "\"listen\":[\"event\"]}\n");
  rc |= test_write_file(
      "floops/repair_v2/agents/worker/prompt.md",
      "Static repair-v2 system instructions.\n{{json}}\n");
  /* Attempt 1 calls bash without required cmd (pre-commit schema rejection);
   * Attempt 2 sends a valid message. */
  rc |= test_write_file(
      "workspace/mock_repair_1.json",
      "{\"calls\":[{\"name\":\"bash\",\"args\":{\"op\":\"start\"}}]}\n");
  rc |= test_write_file(
      "workspace/mock_repair_2.json",
      "{\"calls\":[{\"name\":\"message\",\"args\":{\"message\":\"Repaired cleanly.\"}}]}\n");
  (void)setenv("LLM_MOCK_RESPONSE_PATHS",
               "workspace/mock_repair_1.json:workspace/mock_repair_2.json", 1);

  rc |= expect(test_run_with_text("repair_v2", "check build",
                                  run_id, sizeof(run_id), &run_out) == 0,
               "repair_v2 run completes after repair");
  rc |= expect_substr(run_out, "Repaired cleanly.", "repaired reply delivered");

  snprintf(req1_path, sizeof(req1_path),
           "workspace/runs/%s/agent_outputs/001_worker.llm_request.json", run_id);
  snprintf(req2_path, sizeof(req2_path),
           "workspace/runs/%s/agent_outputs/002_worker.llm_request.json", run_id);
  rc |= test_read_file(req1_path, &req1);
  rc |= test_read_file(req2_path, &req2);
  rc |= expect(req1 && req2 &&
                   json_ref_top_object(req1, &r1) == 0 &&
                   json_ref_top_object(req2, &r2) == 0 &&
                   json_ref_object_get(&r1, "system", &s1) == 0 &&
                   json_ref_object_get(&r2, "system", &s2) == 0 &&
                   json_ref_object_get(&r1, "tools", &t1) == 0 &&
                   json_ref_object_get(&r2, "tools", &t2) == 0 &&
                   json_ref_object_get_array(&r2, "messages", &m2) == 0,
               "both attempts wrote valid v2 structured LLM requests");
  if (req1 && req2 && r1.type == JSON_REF_OBJECT && r2.type == JSON_REF_OBJECT) {
    sys1 = json_ref_value_compact_dup(&s1);
    sys2 = json_ref_value_compact_dup(&s2);
    tools1 = json_ref_value_compact_dup(&t1);
    tools2 = json_ref_value_compact_dup(&t2);
    rc |= expect(sys1 && sys2 && strcmp(sys1, sys2) == 0,
                 "repair turn keeps system prompt byte-identical for cache hits");
    rc |= expect(tools1 && tools2 && strcmp(tools1, tools2) == 0,
                 "repair turn keeps tool catalog byte-identical for cache hits");
    rc |= expect(json_ref_array_size(&m2) == 3U,
                 "repair turn appends [assistant, user] giving 3 structured messages");
    rc |= expect_substr(req2, "\"role\":\"assistant\"",
                        "repair messages include assistant rejection turn");
    rc |= expect_substr(req2, "Missing required property",
                        "repair user turn carries exact schema error");
  }

  free(sys1); free(sys2); free(tools1); free(tools2);
  free(req1); free(req2); free(run_out);
  restore_env_value("LLM_MOCK_RESPONSE_PATHS", saved_mock_paths);
  return rc;
}

int floop_deterministic_script_step_runs_with_zero_llm_coupling(void) {
  char run_id[RT_SMALL] = "";
  char req_path[PATH_MAX];
  char *run_out = NULL;
  int rc = 0;

  rc |= test_reset_workspace();
  rc |= test_mkdir_p("floops/det_only/agents/rule");
  rc |= test_write_file(
      "floops/det_only/loop.json",
      "{\"version\":1,\"name\":\"det_only\",\"steps\":[{\"id\":\"rule\",\"type\":\"agent\",\"agent\":\"rule\"}]}\n");
  rc |= test_write_file(
      "floops/det_only/agents/rule/agent.json",
      "{\"id\":\"rule\",\"executor\":\"script\",\"actions\":[\"message\"],"
      "\"autocomplete_message_task_on_send\":true,\"listen\":[\"event\"]}\n");
  rc |= test_write_file(
      "floops/det_only/agents/rule/run.sh",
      "#!/bin/sh\n"
      "cat >/dev/null\n"
      "printf '{\"calls\":[{\"name\":\"message\",\"args\":{\"message\":\"Deterministic OK\"}}]}\\n'\n");
  rc |= expect(chmod("floops/det_only/agents/rule/run.sh", 0755) == 0,
               "chmod deterministic script agent");

  rc |= expect(test_run_with_text("det_only", "ping",
                                  run_id, sizeof(run_id), &run_out) == 0,
               "zero-LLM deterministic floop completes cleanly");
  rc |= expect_substr(run_out, "Deterministic OK",
                      "deterministic script step delivers reply");
  snprintf(req_path, sizeof(req_path),
           "workspace/runs/%s/agent_outputs/001_rule.llm_request.json", run_id);
  rc |= expect_file_not_exists(req_path);
  free(run_out);
  return rc;
}
