/* Subprocess action launch.
 *
 * Actions that aren't runtime intrinsics fork+exec a run.sh under their
 * action dir. This file owns the input-envelope build, the
 * action_calls/<seq>_<rid>.* path naming, the readable-exec check, and
 * the rt_run_start_tracked_job spec construction. The terminal event
 * is emitted later by action_events.c when the jobrunner reports the
 * child exited. */

#include "action_internal.h"
#include "support/heap_guard.h"
#include "support/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int rt_action_call_paths_next(const RtRun *r, const char *rid,
                             RtActionCallPaths *out) {
  int seq = 1;
  const char *runs;
  if (!r || !rid || !*rid || !out) return -1;
  while (seq < 1000) {
    char probe[PATH_MAX];
    snprintf(probe, sizeof(probe),
             "%s/action_calls/%03d_%s.input.json", r->ctx.run_dir, seq, rid);
    if (!fs_file_exists(probe)) break;
    seq++;
  }
  out->seq = seq;
  snprintf(out->in_path,   sizeof(out->in_path),   "%s/action_calls/%03d_%s.input.json",  r->ctx.run_dir, seq, rid);
  snprintf(out->out_path,  sizeof(out->out_path),  "%s/action_calls/%03d_%s.output.json", r->ctx.run_dir, seq, rid);
  snprintf(out->err_path,  sizeof(out->err_path),  "%s/action_calls/%03d_%s.stderr",      r->ctx.run_dir, seq, rid);
  snprintf(out->call_id,   sizeof(out->call_id),   "%03d_%s", seq, rid);
  snprintf(out->body_path, sizeof(out->body_path), "%s/action_calls/%s.body.html",        r->ctx.run_dir, out->call_id);
  runs = strstr(out->body_path, "/runs/");
  if (!runs) return -1;
  snprintf(out->body_rel_path, sizeof(out->body_rel_path), "%s",
           runs + 1);
  return 0;
}

static int workspace_root_from_run_dir(const char *run_dir,
                                       char *out, size_t out_len) {
  const char *runs;
  size_t n;
  if (!run_dir || !*run_dir || !out || out_len == 0) return -1;
  runs = strstr(run_dir, "/runs/");
  if (!runs || runs == run_dir) return -1;
  n = (size_t)(runs - run_dir);
  if (n >= out_len) return -1;
  memcpy(out, run_dir, n);
  out[n] = '\0';
  return 0;
}

static int emit_start_failure(RtRun *r, const char *rid,
                              const RtActionDef *def,
                              const char *task_id,
                              const char *reason,
                              const char *detail) {
  char emessage[RT_LARGE];
  char error[RT_LARGE];
  if (!r || !rid || !def || !reason || !detail ||
      json_escape(detail, emessage, sizeof(emessage)) != 0)
    return -1;
  if (snprintf(error, sizeof(error), "{\"message\":\"%s\"}",
               emessage) >= (int)sizeof(error))
    return -1;
  return rt_action_emit_terminal(r, "action_failed", rid, def->id, NULL,
                                 task_id, reason, "{}", error);
}

int rt_action_subprocess_launch(RtRun *r, const char *rid, const RtActionDef *def,
                               const char *task_id, const char *args,
                               RtJobRunner *runner) {
  char body_path_esc[PATH_MAX * 2];
  char *input = NULL;
  size_t input_cap;
  char exec_path[PATH_MAX], workspace_root[PATH_MAX];
  char working_memory[RT_TASK_WORKING_MEMORY_MAX] = "";
  char *wm_esc = NULL;
  RtActionCallPaths paths;
  RtJob *job = NULL;
  uint64_t deadline;
  if (rt_jobrunner_count_active(runner, JOB_ACTION) > 0) return 1;
  if (rt_action_call_paths_next(r, rid, &paths) != 0)
    return emit_start_failure(
        r, rid, def, task_id, "action_artifact_path_failed",
        "action call artifact paths could not be allocated");
  if (workspace_root_from_run_dir(r->ctx.run_dir, workspace_root,
                                  sizeof(workspace_root)) != 0)
    return emit_start_failure(
        r, rid, def, task_id, "action_workspace_invalid",
        "action workspace root could not be resolved");
  if (json_escape(paths.body_rel_path, body_path_esc, sizeof(body_path_esc)) != 0) body_path_esc[0] = '\0';
  if (def->managed_operation && task_id && *task_id)
    (void)rt_task_working_memory_of(task_id, working_memory, sizeof(working_memory));
  if (working_memory[0]) {
    size_t wm_cap = strlen(working_memory) * 6U + 1U;
    wm_esc = (char *)fc_xmalloc(wm_cap);
    if (!wm_esc || json_escape(working_memory, wm_esc, wm_cap) != 0) {
      fc_xfree(wm_esc);
      return emit_start_failure(
          r, rid, def, task_id, "action_input_write_failed",
          "action working_memory could not be encoded");
    }
  }
  input_cap = RT_LARGE * 2U + (args ? strlen(args) : 2U) +
              (wm_esc ? strlen(wm_esc) + 32U : 0U);
  input = (char *)fc_xmalloc(input_cap);
  if (!input) {
    fc_xfree(wm_esc);
    return emit_start_failure(
        r, rid, def, task_id, "action_input_write_failed",
        "action input envelope allocation failed");
  }
  snprintf(input, input_cap,
           "{\"request_id\":\"%s\",\"action\":\"%s\",\"args\":%s,\"run_id\":\"%s\","
           "%s%s%s"
           "%s%s%s"
           "\"call_id\":\"%s\",\"artifacts\":{\"body\":\"%s\"}}\n",
           rid, def->id, args && args[0] ? args : "{}", r->ctx.run_id,
           task_id && *task_id ? "\"task_id\":\"" : "",
           task_id && *task_id ? task_id : "",
           task_id && *task_id ? "\"," : "",
           wm_esc ? "\"task_working_memory\":\"" : "",
           wm_esc ? wm_esc : "",
           wm_esc ? "\"," : "",
           paths.call_id, body_path_esc);
  fc_xfree(wm_esc);
  if (fs_write_text_atomic(paths.in_path, input) != 0) {
    fc_xfree(input);
    return emit_start_failure(
        r, rid, def, task_id, "action_input_write_failed",
        "action input artifact could not be written");
  }
  fc_xfree(input);
  snprintf(exec_path, sizeof(exec_path), "%s/%s", def->dir, def->exec_arg);
  deadline = fc_now_ms() + (def->timeout_ms > 0 ? (uint64_t)def->timeout_ms : RT_ACTION_TIMEOUT_MS_DEFAULT);
  if (access(exec_path, R_OK) != 0) {
    char error[RT_LARGE];
    snprintf(error, sizeof(error),
             "{\"message\":\"action %s missing executable %s\"}", def->id, def->exec_arg);
    return rt_action_emit_terminal(
        r, "action_failed", rid, def->id, NULL, task_id,
        "missing_executable", "{}", error);
  }
  /* This synchronous claim is the crash-recovery boundary. It must be
   * durable before fork, because the child may perform an outside-world
   * effect immediately after exec. A post-claim launch failure is converted
   * to the correlated terminal below. */
  if (rt_action_emit_started(r, rid, def->id, NULL, task_id) != 0)
    return -1;
  /* Preallocate the operation identity + completion capability +
   * deadline durably before the worker process can exist. */
  if (def->managed_operation) {
    int pidx = rt_action_runner_pending_index(r, rid);
    if (pidx < 0 ||
        rt_operation_allocate_for_call(r, def,
                                       &r->pending_actions[pidx]) != 0) {
      return rt_action_emit_terminal(
          r, "action_failed", rid, def->id, NULL, task_id,
          "operation_allocation_failed", "{}",
          "{\"message\":\"managed-operation identity allocation failed\"}");
    }
  }
  {
    char *argv[] = { (char *)def->exec_argv0, exec_path, NULL };
    /* Declared config resolved from config/floofclaw_config.json
     * actions.<id>. Stack-owned: fork copies it into the child, and the
     * launch call returns after the fork. Managed actions additionally
     * receive the completion capability and the callback binary through
     * the child environment — never through argv, the persisted stdin
     * envelope, or model-authored args. */
    char cfg_buf[RT_ACTION_CONFIG_MAX][PATH_MAX + 64];
    char op_env_buf[5][PATH_MAX + 64];
    char timeout_env[RT_MED];
    char *cfg_env[RT_ACTION_CONFIG_MAX + 7];
    int cfg_n = rt_action_resolve_config_cached(
        r && r->scheduler ? &r->scheduler->actions : NULL,
        def, &cfg_buf[0][0], sizeof(cfg_buf[0]));
    int ci, env_n = 0;
    if (cfg_n < 0) {
      char error[RT_LARGE];
      snprintf(error, sizeof(error),
               "{\"message\":\"action %s is missing required config; set it "
               "under actions.%s in config/floofclaw_config.json\"}",
               def->id, def->id);
      return rt_action_emit_terminal(
          r, "action_failed", rid, def->id, NULL, task_id,
          "config_missing", "{}", error);
    }
    for (ci = 0; ci < cfg_n; ++ci) cfg_env[env_n++] = cfg_buf[ci];
    /* The manifest's timeout_ms is the one deadline: the kernel kills the
     * job at it, so a script that enforces its own separate constant can
     * only disagree. Hand the child the same number it is being judged
     * by, and let it bound its own work slightly inside it — a script
     * that reports a clean timeout beats one that is SIGKILLed. */
    if (snprintf(timeout_env, sizeof(timeout_env),
                 "FCLAW_ACTION_TIMEOUT_MS=%d",
                 def->timeout_ms > 0 ? def->timeout_ms
                                     : (int)RT_ACTION_TIMEOUT_MS_DEFAULT) <
        (int)sizeof(timeout_env))
      cfg_env[env_n++] = timeout_env;
    if (def->managed_operation) {
      int pidx = rt_action_runner_pending_index(r, rid);
      char runtime_root[PATH_MAX] = "";
      char exe_abs[PATH_MAX] = "";
      const char *exe = rt_exe_path();
      const RtPendingAction *p = pidx >= 0 ? &r->pending_actions[pidx] : NULL;
      (void)getcwd(runtime_root, sizeof(runtime_root));
      if (exe && *exe) {
        if (!realpath(exe, exe_abs)) {
          if (exe[0] == '/')
            snprintf(exe_abs, sizeof(exe_abs), "%s", exe);
          else if (runtime_root[0])
            snprintf(exe_abs, sizeof(exe_abs), "%s/%s", runtime_root, exe);
          else
            snprintf(exe_abs, sizeof(exe_abs), "%s", exe);
        }
      }
      if (runtime_root[0] &&
          snprintf(op_env_buf[2], sizeof(op_env_buf[2]),
                   "FCLAW_ACTION_ROOT=%s", runtime_root) <
              (int)sizeof(op_env_buf[2])) {
        cfg_env[env_n++] = op_env_buf[2];
      }
      if (exe_abs[0] &&
          snprintf(op_env_buf[3], sizeof(op_env_buf[3]),
                   "FCLAW_BIN=%s", exe_abs) <
              (int)sizeof(op_env_buf[3])) {
        cfg_env[env_n++] = op_env_buf[3];
      }
      if (p && p->op_id[0] &&
          snprintf(op_env_buf[0], sizeof(op_env_buf[0]),
                   "FCLAW_OPERATION_ID=%s", p->op_id) <
              (int)sizeof(op_env_buf[0]) &&
          snprintf(op_env_buf[1], sizeof(op_env_buf[1]),
                   "FCLAW_COMPLETION_TOKEN=%s", p->op_token) <
              (int)sizeof(op_env_buf[1])) {
        cfg_env[env_n++] = op_env_buf[0];
        cfg_env[env_n++] = op_env_buf[1];
      }
      {
        const char *bound_tid = (p && p->task_id[0]) ? p->task_id
                                                     : (task_id ? task_id : "");
        if (bound_tid[0] &&
            snprintf(op_env_buf[4], sizeof(op_env_buf[4]),
                     "FCLAW_BOUND_TASK_ID=%s", bound_tid) <
                (int)sizeof(op_env_buf[4])) {
          cfg_env[env_n++] = op_env_buf[4];
        }
      }
    }
    cfg_env[env_n] = NULL;
    RtJobSpec spec = {
      .argv = argv, .stdin_path = paths.in_path,
      .stdout_path = paths.out_path, .stderr_path = paths.err_path,
      .kind = JOB_ACTION, .run_id = r->ctx.run_id, .step_id = NULL,
      .origin_event_id = r->ctx.origin_event_id,
      .request_id = rid, .workspace_root = workspace_root,
      .action_id = def->id,
      .private_channel = def->private_credentials,
      .env_extra = cfg_env,
      .deadline_ms = deadline,
    };
    if (rt_run_start_tracked_job(r, runner, &spec, &job) != 0)
      return emit_start_failure(
          r, rid, def, task_id, "action_start_failed",
          "action process could not be started");
  }
  return 0;
}

int rt_action_policy_gate_launch(RtRun *r, RtPendingAction *p,
                                 const RtActionDef *def, const char *args,
                                 RtJobRunner *runner) {
  char in_path[PATH_MAX], out_path[PATH_MAX], err_path[PATH_MAX];
  char workspace_root[PATH_MAX], runtime_root[PATH_MAX] = "", exe_abs[PATH_MAX] = "";
  char erid[RT_MED], erun[RT_MED], efloop[RT_MED], ectx[RT_LARGE];
  char esrc[RT_MED], etask[RT_MED], eact[RT_MED], edec[RT_MED];
  char env_buf[5][PATH_MAX + 64];
  char *env_extra[6];
  char *argv_buf[3];
  char *input = NULL;
  size_t input_cap;
  int env_n = 0, seq = 1;
  RtJob *job = NULL;
  uint64_t deadline;
  const RtActionRegistry *reg;
  const char *exe;
  if (!r || !r->scheduler || !p || !def || !runner) return -1;
  if (rt_jobrunner_count_active(runner, JOB_ACTION) > 0) return 1;
  reg = &r->scheduler->actions;
  if (!reg->policy_gate_arg[0]) return -1;
  if (workspace_root_from_run_dir(r->ctx.run_dir, workspace_root,
                                  sizeof(workspace_root)) != 0)
    return -1;
  while (seq < 1000) {
    snprintf(in_path, sizeof(in_path), "%s/action_calls/%03d_%s.policy.input.json",
             r->ctx.run_dir, seq, p->request_id);
    if (!fs_file_exists(in_path)) break;
    seq++;
  }
  snprintf(out_path, sizeof(out_path), "%s/action_calls/%03d_%s.policy.output.json",
           r->ctx.run_dir, seq, p->request_id);
  snprintf(err_path, sizeof(err_path), "%s/action_calls/%03d_%s.policy.stderr",
           r->ctx.run_dir, seq, p->request_id);
  snprintf(r->policy_pending_id, sizeof(r->policy_pending_id), "pol_%s", p->request_id);
  if (rt_operation_generate_token(r->policy_pending_token,
                                  sizeof(r->policy_pending_token)) != 0)
    return -1;
  if (json_escape(r->policy_pending_id, edec, sizeof(edec)) != 0 ||
      json_escape(p->request_id, erid, sizeof(erid)) != 0 ||
      json_escape(r->ctx.run_id, erun, sizeof(erun)) != 0 ||
      json_escape(r->scheduler->loop_name, efloop, sizeof(efloop)) != 0 ||
      json_escape(r->ctx.context_id, ectx, sizeof(ectx)) != 0 ||
      json_escape(p->source_agent, esrc, sizeof(esrc)) != 0 ||
      json_escape(p->task_id, etask, sizeof(etask)) != 0 ||
      json_escape(def->id, eact, sizeof(eact)) != 0)
    return -1;
  input_cap = RT_LARGE * 2U + (args ? strlen(args) : 2U);
  input = (char *)fc_xmalloc(input_cap);
  if (!input) return -1;
  if (snprintf(input, input_cap,
               "{\"decision_id\":\"%s\",\"request_id\":\"%s\",\"run_id\":\"%s\","
               "\"floop\":\"%s\",\"context_id\":\"%s\",\"source_agent\":\"%s\","
               "\"task_id\":\"%s\",\"action\":\"%s\",\"outside_world\":%s,"
               "\"args\":%s}\n",
               edec, erid, erun, efloop, ectx, esrc, etask, eact,
               def->outside_world ? "true" : "false",
               args && args[0] ? args : "{}") >= (int)input_cap ||
      fs_write_text_atomic(in_path, input) != 0) {
    fc_xfree(input);
    return -1;
  }
  fc_xfree(input);

  (void)getcwd(runtime_root, sizeof(runtime_root));
  exe = rt_exe_path();
  if (exe && *exe) {
    if (!realpath(exe, exe_abs)) {
      if (exe[0] == '/') snprintf(exe_abs, sizeof(exe_abs), "%s", exe);
      else if (runtime_root[0]) snprintf(exe_abs, sizeof(exe_abs), "%s/%s", runtime_root, exe);
      else snprintf(exe_abs, sizeof(exe_abs), "%s", exe);
    }
  }
  if (snprintf(env_buf[0], sizeof(env_buf[0]), "FCLAW_POLICY_DECISION_ID=%s",
               r->policy_pending_id) < (int)sizeof(env_buf[0]))
    env_extra[env_n++] = env_buf[0];
  if (snprintf(env_buf[1], sizeof(env_buf[1]), "FCLAW_POLICY_TOKEN=%s",
               r->policy_pending_token) < (int)sizeof(env_buf[1]))
    env_extra[env_n++] = env_buf[1];
  if (runtime_root[0] &&
      snprintf(env_buf[2], sizeof(env_buf[2]), "FCLAW_ACTION_ROOT=%s",
               runtime_root) < (int)sizeof(env_buf[2]))
    env_extra[env_n++] = env_buf[2];
  if (exe_abs[0] &&
      snprintf(env_buf[3], sizeof(env_buf[3]), "FCLAW_BIN=%s",
               exe_abs) < (int)sizeof(env_buf[3]))
    env_extra[env_n++] = env_buf[3];
  if (p->task_id[0] &&
      snprintf(env_buf[4], sizeof(env_buf[4]), "FCLAW_BOUND_TASK_ID=%s",
               p->task_id) < (int)sizeof(env_buf[4]))
    env_extra[env_n++] = env_buf[4];
  env_extra[env_n] = NULL;

  if (reg->policy_gate_argv0[0]) {
    argv_buf[0] = (char *)reg->policy_gate_argv0;
    argv_buf[1] = (char *)reg->policy_gate_arg;
    argv_buf[2] = NULL;
  } else {
    argv_buf[0] = (char *)reg->policy_gate_arg;
    argv_buf[1] = NULL;
  }
  deadline = fc_now_ms() +
             (uint64_t)(reg->policy_timeout_ms > 0 ? reg->policy_timeout_ms
                                                   : RT_POLICY_TIMEOUT_MS_DEFAULT);
  {
    RtJobSpec spec = {
      .argv = argv_buf, .stdin_path = in_path,
      .stdout_path = out_path, .stderr_path = err_path,
      .kind = JOB_ACTION, .run_id = r->ctx.run_id, .step_id = NULL,
      .origin_event_id = r->ctx.origin_event_id,
      .request_id = p->request_id, .workspace_root = workspace_root,
      .action_id = def->id, .private_channel = 0,
      .env_extra = env_extra, .deadline_ms = deadline,
    };
    if (rt_run_start_tracked_job(r, runner, &spec, &job) != 0) {
      r->policy_pending_id[0] = '\0';
      r->policy_pending_token[0] = '\0';
      return rt_action_emit_rejected(
                 r, p->request_id, def->id, p->task_id, "policy_gate_error",
                 "policy gate process could not be started", "[]", p->sig) == 0
                 ? 0 : -1;
    }
  }
  p->policy_state = RT_POLICY_GATE_RUNNING;
  return 0;
}
