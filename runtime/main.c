#include "runtime.h"
#include "channel/channel.h"
#include "support/cli_output.h"
#include "support/color.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <pthread.h>
#elif __linux__
#include <sys/prctl.h>
#endif

static char g_exe_path[PATH_MAX] = "./bin/fclaw";
static char g_caller_cwd[PATH_MAX] = "";
static char g_fclaw_root[PATH_MAX] = "";

static void resolve_exe_path(const char *argv0) {
  char buf[PATH_MAX];
#ifdef __APPLE__
  uint32_t size = sizeof(buf);
  if (_NSGetExecutablePath(buf, &size) == 0) {
    char resolved[PATH_MAX];
    if (realpath(buf, resolved)) {
      snprintf(g_exe_path, sizeof(g_exe_path), "%s", resolved);
      return;
    }
  }
#elif __linux__
  ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n > 0) {
    buf[n] = '\0';
    snprintf(g_exe_path, sizeof(g_exe_path), "%s", buf);
    return;
  }
#endif
  if (argv0 && argv0[0]) {
    char resolved[PATH_MAX];
    if (realpath(argv0, resolved)) {
      snprintf(g_exe_path, sizeof(g_exe_path), "%s", resolved);
      return;
    }
    snprintf(g_exe_path, sizeof(g_exe_path), "%s", argv0);
  }
}

const char *rt_exe_path(void) { return g_exe_path; }

static int path_is_dir(const char *path) {
  struct stat st;
  return path && path[0] && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int path_is_file(const char *path) {
  struct stat st;
  return path && path[0] && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int resolve_existing_dir(const char *raw, char *out, size_t out_len) {
  char resolved[PATH_MAX];
  if (!raw || !raw[0] || !out || out_len < 2) return -1;
  if (!realpath(raw, resolved)) return -1;
  if (!path_is_dir(resolved)) return -1;
  if (snprintf(out, out_len, "%s", resolved) >= (int)out_len) return -1;
  return 0;
}

static int is_fclaw_root_dir(const char *dir) {
  char probe[PATH_MAX];
  if (!path_is_dir(dir)) return 0;
  if (snprintf(probe, sizeof(probe), "%s/config/floofclaw_config.json", dir) < (int)sizeof(probe) &&
      path_is_file(probe))
    return 1;
  if (snprintf(probe, sizeof(probe), "%s/floops", dir) < (int)sizeof(probe) &&
      path_is_dir(probe))
    return 1;
  return 0;
}

static int parent_dir_of(const char *path, char *out, size_t out_len) {
  const char *slash;
  size_t n;
  if (!path || !path[0] || !out || out_len < 2) return -1;
  slash = strrchr(path, '/');
  if (!slash) return -1;
  n = (slash == path) ? 1U : (size_t)(slash - path);
  if (n >= out_len) return -1;
  memcpy(out, path, n);
  out[n] = '\0';
  return 0;
}

static int argv_has_human_flag(int argc, char **argv) {
  for (int i = 0; i < argc; ++i) {
    if (strcmp(argv[i], "-h") == 0) return 1;
  }
  return 0;
}

static int main_cli_error(int human, const char *code, const char *message) {
  fprintf(stderr, "fclaw: %s\n", message);
  if (!human) fc_cli_print_json_error("fclaw", code, message);
  return 1;
}

/* Resolve a caller-supplied path against g_caller_cwd before chdir(FCLAW_ROOT).
 * If the path is relative and exists relative to g_caller_cwd, write its
 * absolute path into out and return 1; otherwise return 0 so callers keep the
 * original string (e.g. a bare run_id or FCLAW_ROOT-relative path). */
static int resolve_caller_path_if_exists(const char *raw, int require_dir,
                                         char *out, size_t out_len) {
  char candidate[PATH_MAX];
  char resolved[PATH_MAX];
  if (!raw || !raw[0] || raw[0] == '/' || !g_caller_cwd[0]) return 0;
  if (snprintf(candidate, sizeof(candidate), "%s/%s", g_caller_cwd, raw) >= (int)sizeof(candidate))
    return 0;
  if (!realpath(candidate, resolved)) return 0;
  if (require_dir ? !path_is_dir(resolved) : !path_is_file(resolved)) return 0;
  if (snprintf(out, out_len, "%s", resolved) >= (int)out_len) return 0;
  return 1;
}

static int command_needs_root(const char *cmd) {
  if (!cmd || !cmd[0]) return 0;
  if (strcmp(cmd, "-a") == 0 || strcmp(cmd, "-h") == 0 ||
      strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0 ||
      strcmp(cmd, "replay") == 0)
    return 0;
  return 1;
}

static int setup_runtime_dirs(const char *explicit_root,
                              const char *explicit_dir,
                              const char *cmd,
                              int human) {
  char cwd_buf[PATH_MAX];
  const char *env_root = getenv("FCLAW_ROOT");
  const char *env_proj = getenv("FCLAW_PROJECT_DIR");
  char proj_resolved[PATH_MAX] = "";
  int needs_root = command_needs_root(cmd);

  if (getcwd(cwd_buf, sizeof(cwd_buf))) {
    if (!realpath(cwd_buf, g_caller_cwd))
      snprintf(g_caller_cwd, sizeof(g_caller_cwd), "%s", cwd_buf);
  }

  g_fclaw_root[0] = '\0';
  if (explicit_root) {
    if (resolve_existing_dir(explicit_root, g_fclaw_root, sizeof(g_fclaw_root)) != 0)
      return main_cli_error(human, "invalid_root",
                            "--root must name an existing directory");
  } else if (env_root && env_root[0]) {
    if (resolve_existing_dir(env_root, g_fclaw_root, sizeof(g_fclaw_root)) != 0)
      return main_cli_error(human, "invalid_root",
                            "FCLAW_ROOT must name an existing directory");
  } else if (g_caller_cwd[0] && is_fclaw_root_dir(g_caller_cwd)) {
    snprintf(g_fclaw_root, sizeof(g_fclaw_root), "%s", g_caller_cwd);
  } else {
    char exe_dir[PATH_MAX] = "";
    char exe_parent[PATH_MAX] = "";
    if (parent_dir_of(g_exe_path, exe_dir, sizeof(exe_dir)) == 0) {
      if (parent_dir_of(exe_dir, exe_parent, sizeof(exe_parent)) == 0 &&
          is_fclaw_root_dir(exe_parent)) {
        (void)resolve_existing_dir(exe_parent, g_fclaw_root, sizeof(g_fclaw_root));
      } else if (is_fclaw_root_dir(exe_dir)) {
        (void)resolve_existing_dir(exe_dir, g_fclaw_root, sizeof(g_fclaw_root));
      }
    }
  }

  if (needs_root && !g_fclaw_root[0]) {
    return main_cli_error(
        human, "root_not_found",
        "could not locate FloofClaw root; pass --root <dir> or set FCLAW_ROOT");
  }

  if (explicit_dir) {
    if (resolve_existing_dir(explicit_dir, proj_resolved, sizeof(proj_resolved)) != 0)
      return main_cli_error(human, "invalid_dir",
                            "--dir must name an existing directory");
    (void)setenv("FCLAW_PROJECT_DIR", proj_resolved, 1);
  } else if (env_proj && env_proj[0]) {
    if (resolve_existing_dir(env_proj, proj_resolved, sizeof(proj_resolved)) != 0)
      return main_cli_error(human, "invalid_dir",
                            "FCLAW_PROJECT_DIR must name an existing directory");
    (void)setenv("FCLAW_PROJECT_DIR", proj_resolved, 1);
  } else if (g_fclaw_root[0] && g_caller_cwd[0] &&
             strcmp(g_caller_cwd, g_fclaw_root) != 0) {
    (void)setenv("FCLAW_PROJECT_DIR", g_caller_cwd, 1);
  }

  if (g_fclaw_root[0]) {
    (void)setenv("FCLAW_ROOT", g_fclaw_root, 1);
  }
  return 0;
}

static int label_char(int c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static int gateway_label(char *out, size_t out_len) {
  char *text = NULL;
  JsonRef root;
  char bot[RT_SMALL];
  size_t pos = 0;
  if (!out || out_len < 8) return -1;
  out[0] = '\0';
  if (fs_read_text("config/floofclaw_config.json", &text, FS_READ_TEXT_DEFAULT_CAP) != 0 || !text)
    return -1;
  if (json_ref_first_object(text, &root) != 0 ||
      json_ref_object_get_string(&root, "bot_name", bot, sizeof(bot)) != 0 ||
      !bot[0]) {
    free(text);
    return -1;
  }
  free(text);
  pos = (size_t)snprintf(out, out_len, "fclaw_");
  for (const char *p = bot; *p && pos + 1 < out_len; ++p)
    out[pos++] = (char)(label_char((unsigned char)*p) ? *p : '_');
  out[pos] = '\0';
  return pos > strlen("fclaw_") ? 0 : -1;
}

static void maybe_label_gateway_process(int argc, char **argv) {
  char label[RT_SMALL];
  size_t arg0_len, label_len;
  if (argc < 3 || strcmp(argv[1], "gateway") != 0 ||
      (strcmp(argv[2], "start") != 0 && strcmp(argv[2], "run") != 0) ||
      gateway_label(label, sizeof(label)) != 0)
    return;
#ifdef __APPLE__
  (void)pthread_setname_np(label);
#elif __linux__
  (void)prctl(PR_SET_NAME, label, 0, 0, 0);
#endif
  arg0_len = strlen(argv[0]);
  label_len = strlen(label);
  if (label_len <= arg0_len) {
    memset(argv[0], 0, arg0_len);
    memcpy(argv[0], label, label_len);
  }
}

typedef struct {
  int started;
  int printed_run_id;
  int overflow;
  char streamed[RT_MESSAGE_TEXT_MAX + 1];
  size_t streamed_len;
} RunHumanStreamState;

static void run_human_stream_delta(const char *delta, size_t delta_len,
                                   const char *run_id, void *user) {
  RunHumanStreamState *st = (RunHumanStreamState *)user;
  if (!st || !delta || delta_len == 0) return;
  if (!st->started) {
    if (run_id && run_id[0]) {
      printf(COLOR_CYAN "run_id:" COLOR_RESET " %s\n", run_id);
      st->printed_run_id = 1;
    }
    printf(COLOR_GREEN_BRIGHT "result:" COLOR_RESET " ");
    st->started = 1;
  }
  fwrite(delta, 1, delta_len, stdout);
  fflush(stdout);
  if (!st->overflow) {
    if (st->streamed_len + delta_len >= sizeof(st->streamed)) {
      st->overflow = 1;
    } else {
      memcpy(st->streamed + st->streamed_len, delta, delta_len);
      st->streamed_len += delta_len;
      st->streamed[st->streamed_len] = '\0';
    }
  }
}

static void usage(int human) {
  if (!human) {
    fputs("{\"ok\":false,\"command\":\"fclaw\",\"error\":{"
          "\"code\":\"usage\",\"message\":\"a command is required\"},"
          "\"commands\":[\"run\",\"replay\",\"view\",\"usage\","
          "\"cacheview\",\"auth\",\"bus\",\"affair\",\"gateway\","
          "\"channel\",\"clear\",\"actions\",\"adapters\",\"floops\","
          "\"action\",\"operation\",\"policy\",\"task\",\"mcp\",\"config\",\"setup\","
          "\"-i\",\"--version\"]}\n", stdout);
    return;
  }
  fprintf(stderr,
          COLOR_CYAN "usage:" COLOR_RESET "\n"
          "  fclaw [--root <dir>] [--dir <dir>] <command> [...]\n"
          "  fclaw run [-a|-h] [--floop <name>] [--text] TEXT\n"
          "  fclaw replay [-a|-h] workspace/runs/<run_id>/event_log.jsonl\n"
          "  fclaw view [-a|-h] [-f] [-d] <run_id|run_dir>\n"
          "  fclaw usage [-a|-h] [--agent <id>] [--profile <id>]\n"
          "  fclaw cacheview [-a|-h] --agent <id> [-n count] "
          "[--run <run_id> [--call <seq>] | --list]\n"
          "  fclaw auth set|set-stdin|get|delete|header [-a|-h] <endpoint> [...]\n"
          "  fclaw bus publish|log [-a|-h] [...]\n"
          "  fclaw affair create|list|pause|resume|close|review|schedule [-a|-h] [...]\n"
          "  fclaw gateway start|run|status|stop|reload [-a|-h] [...]\n"
          "  fclaw -i [-a|-h] [--floop <name>]\n"
          "  fclaw channel cli|ws|irc [-a|-h] [--floop <name>]\n"
          "  fclaw clear [-a|-h] [--yes]\n"
          "  fclaw actions|adapters|floops [-a|-h]\n"
          "  fclaw action list [-a|-h]\n"
          "  fclaw action exec [-a|-h] --name <action> --args '<json-object>'\n"
          "  fclaw action auth [-a|-h] --name <action> -- <action-owned arguments>\n"
          "  fclaw operation complete [-a|-h] [--operation-id <id>] [--token <token>] "
          "(--result-file <json> | --status <s> [--text <t>])\n"
          "  fclaw policy decide [-a|-h] [--id <id>] [--token <token>] "
          "--decision allow|deny [--reason <text>]\n"
          "  fclaw policy list [-a|-h] [--all]\n"
          "  fclaw task cancel [-a|-h] <task_id>\n"
          "  fclaw mcp sync|secret [-a|-h] [...]\n"
          "  fclaw setup [-a|-h]\n"
          "  fclaw config get|set|enable|disable [-a|-h] <key> [<value>]\n"
          "  fclaw --version|-v [-a|-h]\n"
          "\n"
          "Output defaults to -a (compact JSON/JSONL). Use -h for colored human output.\n");
}

static int loop_flag_error(void) {
  fprintf(stderr, "unknown flag --loop. Did you mean --floop? Run `fclaw` with no arguments for usage.\n");
  return 1;
}

static const char *arg_value(int *i, int argc, char **argv) {
  if (*i + 1 >= argc) return NULL;
  (*i)++;
  return argv[*i];
}

int main(int argc, char **argv) {
  const char *explicit_root = NULL;
  const char *explicit_dir = NULL;
  int cmd_idx = 1;
  int sub_argc;
  char **sub_argv;
  const char *cmd;
  char resolved_arg[PATH_MAX] = "";

  resolve_exe_path(argv[0]);
  while (cmd_idx < argc) {
    if (strcmp(argv[cmd_idx], "--root") == 0) {
      int human = argv_has_human_flag(argc - cmd_idx, argv + cmd_idx);
      if (cmd_idx + 1 >= argc || argv[cmd_idx + 1][0] == '-')
        return main_cli_error(human, "missing_root",
                              "missing value for --root; fix: --root <dir>");
      explicit_root = argv[++cmd_idx];
      cmd_idx++;
      continue;
    }
    if (strcmp(argv[cmd_idx], "--dir") == 0) {
      int human = argv_has_human_flag(argc - cmd_idx, argv + cmd_idx);
      if (cmd_idx + 1 >= argc || argv[cmd_idx + 1][0] == '-')
        return main_cli_error(human, "missing_dir",
                              "missing value for --dir; fix: --dir <dir>");
      explicit_dir = argv[++cmd_idx];
      cmd_idx++;
      continue;
    }
    break;
  }

  if (cmd_idx >= argc) {
    if (explicit_root || explicit_dir) {
      if (setup_runtime_dirs(explicit_root, explicit_dir, NULL, 0) != 0) return 1;
    }
    usage(0);
    return 1;
  }
  cmd = argv[cmd_idx];
  sub_argc = argc - cmd_idx - 1;
  sub_argv = argv + cmd_idx + 1;

  if ((strcmp(cmd, "-a") == 0 || strcmp(cmd, "-h") == 0) && sub_argc == 0) {
    if (explicit_root || explicit_dir) {
      if (setup_runtime_dirs(explicit_root, explicit_dir, cmd,
                             strcmp(cmd, "-h") == 0) != 0)
        return 1;
    }
    usage(strcmp(cmd, "-h") == 0);
    return 1;
  }

  if (setup_runtime_dirs(explicit_root, explicit_dir, cmd,
                         argv_has_human_flag(sub_argc, sub_argv)) != 0)
    return 1;

  /* Resolve caller-relative file/directory arguments before chdir(FCLAW_ROOT). */
  if (g_fclaw_root[0] && g_caller_cwd[0] &&
      strcmp(g_caller_cwd, g_fclaw_root) != 0) {
    if (strcmp(cmd, "replay") == 0) {
      for (int i = 0; i < sub_argc; ++i) {
        if (sub_argv[i][0] != '-') {
          if (resolve_caller_path_if_exists(sub_argv[i], 0,
                                            resolved_arg, sizeof(resolved_arg)))
            sub_argv[i] = resolved_arg;
          break;
        }
      }
    } else if (strcmp(cmd, "view") == 0) {
      for (int i = 0; i < sub_argc; ++i) {
        if (sub_argv[i][0] != '-') {
          if (resolve_caller_path_if_exists(sub_argv[i], 1,
                                            resolved_arg, sizeof(resolved_arg)))
            sub_argv[i] = resolved_arg;
          break;
        }
      }
    } else if (strcmp(cmd, "operation") == 0) {
      for (int i = 0; i + 1 < sub_argc; ++i) {
        if (strcmp(sub_argv[i], "--result-file") == 0) {
          if (resolve_caller_path_if_exists(sub_argv[i + 1], 0,
                                            resolved_arg, sizeof(resolved_arg)))
            sub_argv[i + 1] = resolved_arg;
          break;
        }
      }
    }
  }

  if (command_needs_root(cmd) && g_fclaw_root[0] &&
      (!g_caller_cwd[0] || strcmp(g_caller_cwd, g_fclaw_root) != 0)) {
    if (chdir(g_fclaw_root) != 0) {
      return main_cli_error(argv_has_human_flag(sub_argc, sub_argv),
                            "root_chdir_failed",
                            "failed to enter FloofClaw root directory");
    }
  }

  if (strcmp(cmd, "gateway") == 0 && sub_argc >= 1 &&
      (strcmp(sub_argv[0], "start") == 0 || strcmp(sub_argv[0], "run") == 0)) {
    char *gw_argv[3] = { argv[0], (char *)"gateway", sub_argv[0] };
    maybe_label_gateway_process(3, gw_argv);
  }
  if (strcmp(cmd, "internal") == 0) {
    return rt_internal_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "run") == 0) {
    const char *loop = NULL;
    const char *text = NULL;
    char response[RT_LARGE];
    char run_id[RT_SMALL];
    FcCliOutputMode mode;
    fc_cli_output_mode_init(&mode);
    for (int i = 0; i < sub_argc; ++i) {
      int mode_rc = fc_cli_output_mode_arg(&mode, sub_argv[i], "fclaw run");
      if (mode_rc < 0) {
        fc_cli_print_json_error("run", "output_mode_conflict",
                                "choose exactly one output mode: -a or -h");
        return 1;
      } else if (mode_rc > 0) {
        continue;
      } else if (strcmp(sub_argv[i], "--loop") == 0) {
        return loop_flag_error();
      } else if (strcmp(sub_argv[i], "--floop") == 0) {
        loop = arg_value(&i, sub_argc, sub_argv);
        if (!loop || loop[0] == '-') {
          fprintf(stderr, "missing value for --floop; fix: --floop <name>\n");
          return 1;
        }
      } else if (strcmp(sub_argv[i], "--text") == 0) {
        text = arg_value(&i, sub_argc, sub_argv);
        if (!text || text[0] == '-') {
          fprintf(stderr, "missing value for --text; fix: --text \"your message\"\n");
          return 1;
        }
      } else if (sub_argv[i][0] != '-' && !text) {
        text = sub_argv[i];
      } else {
        usage(mode.human);
        return 1;
      }
    }
    if (!text) {
      usage(mode.human);
      return 1;
    }
    /* Exit-status contract for `fclaw run`:
     *   0 -> run_done; result holds the reply
     *   2 -> run_failed; result holds the "Run failed: …" message
     *   1 -> no terminal delivery (timeout, lock failure, bus error) */
    {
      RunHumanStreamState stream_st;
      int rc;
      memset(&stream_st, 0, sizeof(stream_st));
      rc = channel_synchronous_stream("cli", loop, text,
                                      mode.human ? run_human_stream_delta : NULL,
                                      mode.human ? &stream_st : NULL,
                                      response, sizeof(response),
                                      run_id, sizeof(run_id));
      if (rc == CHANNEL_FLOOP_CONFLICT) return 1;
      if (rc == 1) {
        if (mode.human && stream_st.started) putchar('\n');
        fprintf(stderr, "run failed\n");
        if (!mode.human)
          fc_cli_print_json_error("run", "no_terminal_delivery",
                                  "run failed before a terminal delivery");
        return 1;
      }
      if (mode.human) {
        const char *final_text = response[0] ? response : "(no message)";
        if (!stream_st.started) {
          printf(COLOR_CYAN "run_id:" COLOR_RESET " %s\n", run_id);
          printf(COLOR_GREEN_BRIGHT "result:" COLOR_RESET " %s\n", final_text);
        } else {
          if (!stream_st.overflow && response[0] &&
              strcmp(stream_st.streamed, response) == 0) {
            putchar('\n');
          } else if (!stream_st.overflow && response[0] &&
                     strncmp(response, stream_st.streamed,
                             stream_st.streamed_len) == 0) {
            printf("%s\n", response + stream_st.streamed_len);
          } else {
            putchar('\n');
            printf(COLOR_GREEN_BRIGHT "result:" COLOR_RESET " %s\n", final_text);
          }
          if (!stream_st.printed_run_id && run_id[0])
            printf(COLOR_CYAN "run_id:" COLOR_RESET " %s\n", run_id);
          fflush(stdout);
        }
      } else {
        fputs("{\"run_id\":", stdout);
        fc_cli_print_json_string(stdout, run_id);
        fputs(",\"status\":", stdout);
        fc_cli_print_json_string(stdout, rc == 0 ? "done" : "failed");
        fputs(",\"result\":", stdout);
        fc_cli_print_json_string(stdout, response[0] ? response : "");
        fputs("}\n", stdout);
      }
      return rc;
    }
  }
  if (strcmp(cmd, "view") == 0) {
    return rt_view_main(sub_argc, sub_argv) == 0 ? 0 : 1;
  }
  if (strcmp(cmd, "usage") == 0) {
    return rt_usage_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "cacheview") == 0) {
    return rt_cacheview_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "clear") == 0) {
    return rt_clear_main(sub_argc, sub_argv);
  }
  /* "tools" is the former name of "actions"; kept working, no longer listed. */
  if (strcmp(cmd, "actions") == 0 || strcmp(cmd, "tools") == 0) {
    return rt_tools_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "adapters") == 0) {
    return rt_adapters_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "floops") == 0) {
    return rt_floops_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "action") == 0) {
    return rt_action_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "operation") == 0) {
    return rt_operation_cli_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "policy") == 0) {
    return rt_policy_cli_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "task") == 0) {
    return rt_task_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "setup") == 0) {
    return rt_setup_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "config") == 0) {
    return rt_config_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0) {
    return rt_version_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "auth") == 0) {
    return rt_auth_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "bus") == 0) {
    return rt_bus_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "affair") == 0) {
    return rt_affair_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "gateway") == 0) {
    return rt_gateway_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "channel") == 0) {
    return rt_channel_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "mcp") == 0) {
    return rt_mcp_main(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "-i") == 0) {
    return rt_chat_interactive(sub_argc, sub_argv);
  }
  if (strcmp(cmd, "replay") == 0) {
    char *events = NULL;
    char state[RT_XL];
    const char *path = NULL;
    FcCliOutputMode mode;
    fc_cli_output_mode_init(&mode);
    for (int i = 0; i < sub_argc; ++i) {
      int mode_rc = fc_cli_output_mode_arg(&mode, sub_argv[i], "fclaw replay");
      if (mode_rc < 0) {
        fc_cli_print_json_error("replay", "output_mode_conflict",
                                "choose exactly one output mode: -a or -h");
        return 1;
      }
      if (mode_rc > 0) continue;
      if (!path && sub_argv[i][0] != '-') path = sub_argv[i];
      else {
        usage(mode.human);
        return 1;
      }
    }
    if (!path) {
      usage(mode.human);
      return 1;
    }
    if (fs_read_text(path, &events, FS_READ_TEXT_DEFAULT_CAP) != 0) {
      char root_path[PATH_MAX];
      int loaded = 0;
      if (path[0] != '/' && g_fclaw_root[0] &&
          snprintf(root_path, sizeof(root_path), "%s/%s", g_fclaw_root, path) <
              (int)sizeof(root_path) &&
          fs_read_text(root_path, &events, FS_READ_TEXT_DEFAULT_CAP) == 0) {
        loaded = 1;
      }
      if (!loaded) {
        fprintf(stderr, "failed to read event log\n");
        if (!mode.human)
          fc_cli_print_json_error("replay", "event_log_unreadable",
                                  "failed to read event log");
        return 1;
      }
    }
    if (rt_reduce_event_log_text(events, state, sizeof(state)) != 0) {
      free(events);
      fprintf(stderr, "failed to replay event log\n");
      if (!mode.human)
        fc_cli_print_json_error("replay", "replay_failed",
                                "failed to replay event log");
      return 1;
    }
    free(events);
    if (mode.human)
      printf(COLOR_CYAN "replayed state" COLOR_RESET "\n%s", state);
    else {
      char *compact = (char *)malloc(RT_XL);
      if (!compact || json_compact(state, compact, RT_XL) != 0) {
        free(compact);
        fc_cli_print_json_error("replay", "state_compaction_failed",
                                "failed to compact replayed state");
        return 1;
      }
      printf("%s\n", compact);
      free(compact);
    }
    return 0;
  }
  usage(0);
  return 1;
}
