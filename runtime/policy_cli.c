/* `fclaw policy ...` — external policy gate callback and inspection CLI.
 *
 *   decide — publish a one-shot decision claim (`allow` or `deny`) for a
 *            deferred action through the ordinary bus. Accepts ONLY the
 *            decision id, secret policy token, verdict, and optional reason;
 *            the runtime restores the exact frozen action, arguments, task
 *            binding, and delivery route from its durable store at intake.
 *   list   — inspect deferred policy decisions (never prints secret tokens). */

#include "runtime.h"

#include "support/cli_output.h"
#include "support/color.h"
#include "support/heap_guard.h"
#include "support/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void policy_usage(void) {
  fprintf(stderr,
          "usage:\n"
          "  fclaw policy decide [-a|-h] [--id <decision_id>] [--token <token>]\n"
          "                      --decision allow|deny [--reason <text>]\n"
          "  fclaw policy list [-a|-h] [--all]\n"
          "\n"
          "--id and --token default to FCLAW_POLICY_DECISION_ID and\n"
          "FCLAW_POLICY_TOKEN from the trusted policy-gate environment.\n");
}

static int enter_runtime_root(void) {
  const char *root = getenv("FCLAW_ACTION_ROOT");
  if (!root || !*root) return 0;
  if (chdir(root) == 0) return 0;
  fprintf(stderr, "fclaw policy: cannot enter runtime root %s: %s\n",
          root, strerror(errno));
  return -1;
}

static int policy_decide_main(int argc, char **argv) {
  const char *decision_id = getenv("FCLAW_POLICY_DECISION_ID");
  const char *token = getenv("FCLAW_POLICY_TOKEN");
  const char *decision = NULL;
  const char *reason = "";
  FcCliOutputMode mode;
  int rc;
  fc_cli_output_mode_init(&mode);
  for (int i = 0; i < argc; ++i) {
    int mode_rc = fc_cli_output_mode_arg(&mode, argv[i], "fclaw policy decide");
    if (mode_rc < 0) {
      fc_cli_print_json_error("policy.decide", "output_mode_conflict",
                              "choose exactly one output mode: -a or -h");
      return 2;
    }
    if (mode_rc > 0) continue;
    if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) {
      decision_id = argv[++i];
    } else if (strcmp(argv[i], "--token") == 0 && i + 1 < argc) {
      token = argv[++i];
    } else if (strcmp(argv[i], "--decision") == 0 && i + 1 < argc) {
      decision = argv[++i];
    } else if (strcmp(argv[i], "--reason") == 0 && i + 1 < argc) {
      reason = argv[++i];
    } else {
      policy_usage();
      if (!mode.human)
        fc_cli_print_json_error("policy.decide", "invalid_arguments",
                                "invalid policy decide arguments");
      return 2;
    }
  }
  if (!decision_id || !*decision_id || !token || !*token) {
    policy_usage();
    if (!mode.human)
      fc_cli_print_json_error(
          "policy.decide", "missing_capability",
          "decision id and policy token are required (flags or "
          "FCLAW_POLICY_DECISION_ID/FCLAW_POLICY_TOKEN)");
    return 2;
  }
  if (!decision ||
      (strcmp(decision, "allow") != 0 && strcmp(decision, "deny") != 0)) {
    policy_usage();
    if (!mode.human)
      fc_cli_print_json_error("policy.decide", "invalid_decision",
                              "--decision must be allow or deny");
    return 2;
  }
  rc = rt_policy_publish_decision_claim(decision_id, token, decision, reason);
  if (rc != 0) {
    fprintf(stderr, "fclaw policy decide: claim publication failed\n");
    if (!mode.human)
      fc_cli_print_json_error("policy.decide", "publish_failed",
                              "policy decision claim could not be published");
    return 1;
  }
  if (mode.human) {
    printf(COLOR_GREEN_BRIGHT "policy:" COLOR_RESET
           " decision published for %s (%s)\n", decision_id, decision);
  } else {
    fputs("{\"ok\":true,\"command\":\"policy.decide\",\"decision_id\":", stdout);
    fc_cli_print_json_string(stdout, decision_id);
    fputs(",\"decision\":", stdout);
    fc_cli_print_json_string(stdout, decision);
    puts("}");
  }
  return 0;
}

static int policy_list_main(int argc, char **argv) {
  FcCliOutputMode mode;
  int show_all = 0;
  char *json = NULL;
  size_t cap = 64U * 1024U;
  fc_cli_output_mode_init(&mode);
  for (int i = 0; i < argc; ++i) {
    int mode_rc = fc_cli_output_mode_arg(&mode, argv[i], "fclaw policy list");
    if (mode_rc < 0) {
      fc_cli_print_json_error("policy.list", "output_mode_conflict",
                              "choose exactly one output mode: -a or -h");
      return 2;
    }
    if (mode_rc > 0) continue;
    if (strcmp(argv[i], "--all") == 0) {
      show_all = 1;
    } else {
      policy_usage();
      if (!mode.human)
        fc_cli_print_json_error("policy.list", "invalid_arguments",
                                "invalid policy list arguments");
      return 2;
    }
  }
  json = (char *)fc_xmalloc(cap);
  if (!json || rt_policy_list_json(json, cap, !show_all) != 0) {
    fc_xfree(json);
    if (!mode.human)
      fc_cli_print_json_error("policy.list", "read_failed",
                              "could not list pending policy decisions");
    return 1;
  }
  if (!mode.human) {
    printf("%s\n", json);
  } else {
    JsonRef root, arr;
    if (json_ref_top_object(json, &root) == 0 &&
        json_ref_object_get_array(&root, "pending", &arr) == 0) {
      size_t n = json_ref_array_size(&arr);
      if (n == 0) {
        printf(COLOR_CYAN "policy:" COLOR_RESET " no %spolicy decisions\n",
               show_all ? "" : "pending ");
      } else {
        for (size_t i = 0; i < n; ++i) {
          JsonRef item;
          char id[RT_SMALL] = "", st[RT_SMALL] = "", act[RT_SMALL] = "";
          char run[RT_SMALL] = "", reason[RT_MED] = "";
          if (json_ref_array_get(&arr, i, &item) != 0) continue;
          (void)json_ref_object_get_string(&item, "decision_id", id, sizeof(id));
          (void)json_ref_object_get_string(&item, "status", st, sizeof(st));
          (void)json_ref_object_get_string(&item, "action", act, sizeof(act));
          (void)json_ref_object_get_string(&item, "run_id", run, sizeof(run));
          (void)json_ref_object_get_string(&item, "reason", reason, sizeof(reason));
          printf(COLOR_CYAN "%s" COLOR_RESET "  [%s]  action=%s  run=%s%s%s\n",
                 id, st, act, run, reason[0] ? "  " : "", reason);
        }
      }
    }
  }
  fc_xfree(json);
  return 0;
}

int rt_policy_cli_main(int argc, char **argv) {
  if (enter_runtime_root() != 0) return 1;
  if (argc < 1) {
    policy_usage();
    return 2;
  }
  if (strcmp(argv[0], "decide") == 0)
    return policy_decide_main(argc - 1, argv + 1);
  if (strcmp(argv[0], "list") == 0)
    return policy_list_main(argc - 1, argv + 1);
  policy_usage();
  return 2;
}
