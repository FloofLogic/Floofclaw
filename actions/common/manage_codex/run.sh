#!/usr/bin/env bash
# manage_codex — run Codex CLI as a detached managed external operation.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -P)"
# shellcheck source=../_lib/managed_worker.sh
source "$SCRIPT_DIR/../_lib/managed_worker.sh"

# ---- detached supervising runner (argv, no stdin envelope) -----------
if [ "${1:-}" = "__runner" ]; then
  op_dir="${2:-}"
  [ -n "$op_dir" ] && [ -r "$op_dir/state.json" ] || exit 1
  set +e
  # Retain completion capability strictly inside this supervisor; strip it
  # from the untrusted Codex CLI child environment before exec.
  fc_op_id="${FCLAW_OPERATION_ID:-}"
  fc_op_token="${FCLAW_COMPLETION_TOKEN:-}"
  fc_bin="${FCLAW_BIN:-}"
  fc_action_root="${FCLAW_ACTION_ROOT:-}"
  fc_bound_task="${FCLAW_BOUND_TASK_ID:-}"
  binary="${MW_BINARY:-codex}"
  model="${MW_MODEL:-}"

  state_file="$op_dir/state.json"
  cwd_abs="$(jq -r '.launch_path // ""' "$state_file")"
  prompt_path="$(jq -r '.prompt_path // ""' "$state_file")"
  stdout_path="$(jq -r '.stdout_path // ""' "$state_file")"
  stderr_path="$(jq -r '.stderr_path // ""' "$state_file")"
  final_path="$(jq -r '.final_path // ""' "$state_file")"
  exit_path="$(jq -r '.exit_path // ""' "$state_file")"
  perm="$(jq -r '.permission_mode // "safe"' "$state_file")"

  bin_dir=""
  [ -n "$fc_bin" ] && bin_dir="$(dirname "$fc_bin")"

  argv=("$binary" exec --json -o "$final_path" -C "$cwd_abs")
  if [ -n "$model" ]; then
    argv+=(--model "$model")
  fi
  if [ "$perm" = "dangerous" ]; then
    argv+=(--dangerously-bypass-approvals-and-sandbox)
  else
    argv+=(--sandbox workspace-write)
  fi
  argv+=(--skip-git-repo-check -)

  (
    unset FCLAW_OPERATION_ID FCLAW_COMPLETION_TOKEN MW_BINARY MW_MODEL
    if [ -n "$bin_dir" ]; then
      export PATH="${bin_dir}${PATH:+:$PATH}"
    fi
    [ -n "$fc_action_root" ] && export FCLAW_ACTION_ROOT="$fc_action_root"
    [ -n "$fc_bin" ] && export FCLAW_BIN="$fc_bin"
    if [ -n "$fc_bound_task" ]; then
      export FCLAW_BOUND_TASK_ID="$fc_bound_task"
    else
      unset FCLAW_BOUND_TASK_ID
    fi
    cd "$cwd_abs" || exit 126
    exec "${argv[@]}" <"$prompt_path" >"$stdout_path" 2>"$stderr_path"
  )
  code=$?
  printf '%s\n' "$code" >"${exit_path}.tmp.$$" && mv "${exit_path}.tmp.$$" "$exit_path"
  mw_finalize_state_file "$op_dir" "Codex"
  if [ -e "$op_dir/.sync_window" ]; then
    sync_wait=0
    while [ -e "$op_dir/.sync_window" ] && [ "$sync_wait" -lt 6000 ]; do
      sleep 0.02
      sync_wait=$((sync_wait + 20))
    done
  fi
  if [ ! -e "$op_dir/.inline_finished" ]; then
    mw_submit_completion_claim "$op_dir" "$fc_op_id" "$fc_op_token" "$fc_bin"
  fi
  exit 0
fi

# ---- ordinary action invocation (stdin envelope) ---------------------
input="$(cat)"
command -v jq >/dev/null 2>&1 || {
  printf '%s\n' '{"events":[],"result":{},"error":{"message":"manage_codex requires jq"}}'
  exit 1
}
jq -e 'type == "object" and (.args | type == "object")' >/dev/null 2>&1 <<<"$input" || \
  mw_emit_error "args.op is required"

op="$(jq -r '.args.op // ""' <<<"$input")"
[ -n "$op" ] || mw_emit_error "args.op is required"
task="$(jq -r '.args.task // ""' <<<"$input")"
op_id_arg="$(jq -r '.args.op_id // ""' <<<"$input")"
cwd_arg="$(jq -r '.args.cwd // "."' <<<"$input")"
[ -n "$cwd_arg" ] || cwd_arg="."
root_arg="$(jq -r '.args.root // "workspace"' <<<"$input")"
[ -n "$root_arg" ] || root_arg="workspace"
perm_arg="$(jq -r '.args.permission_mode // "safe"' <<<"$input")"
[ -n "$perm_arg" ] || perm_arg="safe"
if [ "$perm_arg" != "safe" ] && [ "$perm_arg" != "dangerous" ]; then
  mw_emit_error "permission_mode must be safe or dangerous"
fi

ws_root="${FCLAW_WORKSPACE_ROOT:-}"
[ -n "$ws_root" ] || mw_emit_error "workspace root unavailable"
ws_abs="$(cd -P "$ws_root" 2>/dev/null && pwd -P)" || mw_emit_error "workspace root unavailable"

case "$op" in
  start)
    [ -n "$task" ] || mw_emit_error "args.task is required for op=start"
    if jq -e '(.args.cwd // "") | contains("\u0000")' >/dev/null 2>&1 <<<"$input"; then
      mw_emit_error "cwd contains an embedded NUL"
    fi
    mw_resolve_launch_path "$root_arg" "$cwd_arg" "manage_codex" "$ws_abs"
    rid="$(jq -r '.request_id // ""' <<<"$input")"
    [ -n "$rid" ] || mw_emit_error "codex op setup failed"
    op_id="$(mw_sanitize_id "codex_" "$rid")"
    op_dir="$ws_abs/logs/codex_ops/$op_id"
    mkdir -p "$op_dir" || mw_emit_error "codex op setup failed"

    bound_task_id="$(jq -r '.task_id // ""' <<<"$input")"
    working_memory="$(jq -r '.task_working_memory // ""' <<<"$input")"
    expected_path="$(mw_extract_deliverable "$task")"

    stdout_path="$op_dir/stdout.jsonl"
    stderr_path="$op_dir/stderr.log"
    final_path="$op_dir/final.txt"
    prompt_path="$op_dir/prompt.txt"
    exit_path="$op_dir/exit_code"
    now_ms="$(mw_now_ms)"

    mw_write_prompt_file "$prompt_path" "$SCRIPT_DIR/AGENTS.md" "$task" "$working_memory"
    rm -f "$exit_path"

    initial_state="$(jq -cn \
      --arg op_id "$op_id" \
      --arg perm "$perm_arg" \
      --arg root "$root_arg" \
      --arg cwd "$cwd_arg" \
      --arg root_path "$MW_ROOT_ABS" \
      --arg launch_path "$MW_CWD_ABS" \
      --arg task "$task" \
      --arg expected_path "$expected_path" \
      --arg bound_task_id "$bound_task_id" \
      --arg working_memory "$working_memory" \
      --arg stdout_path "$stdout_path" \
      --arg stderr_path "$stderr_path" \
      --arg final_path "$final_path" \
      --arg prompt_path "$prompt_path" \
      --arg exit_path "$exit_path" \
      --arg op_dir "$op_dir" \
      --argjson now_ms "$now_ms" \
      '{op_id:$op_id,state:"running",permission_mode:$perm,root:$root,cwd:$cwd,
        root_path:$root_path,launch_path:$launch_path,task:$task,
        expected_path:$expected_path,bound_task_id:$bound_task_id,
        working_memory:$working_memory,stdout_path:$stdout_path,
        stderr_path:$stderr_path,final_path:$final_path,prompt_path:$prompt_path,
        exit_path:$exit_path,op_dir:$op_dir,pid:0,exit_code:-1,
        last_checked_ms:$now_ms,needs_input:false,pending_input:null,final_text:""}')"
    mw_write_state_atomic "$op_dir" "$initial_state"

    [ -n "${FCLAW_BIN:-}" ] || mw_emit_error "codex runner launch failed"
    sync_ms="${FCLAW_CODEX_START_SYNC_MS:-}"
    use_sync=0
    if [ -n "$sync_ms" ] && [[ "$sync_ms" =~ ^[0-9]+$ ]] && [ "$sync_ms" -gt 0 ] && [ "$sync_ms" -le 5000 ]; then
      use_sync=1
      : >"$op_dir/.sync_window"
      trap 'rm -f "$op_dir/.sync_window"' EXIT
    fi
    codex_bin="$(mw_resolve_binary "${FCLAW_CODEX_BIN:-codex}" "${FCLAW_ACTION_ROOT:-}")"
    detach_out="$(MW_BINARY="$codex_bin" MW_MODEL="${MODEL:-}" \
      "$FCLAW_BIN" internal detach -- bash "$SCRIPT_DIR/run.sh" __runner "$op_dir" 2>/dev/null)" || \
      mw_emit_error "codex runner launch failed"
    runner_pid="$(jq -r '.pid // 0' <<<"$detach_out" 2>/dev/null || echo 0)"
    [ "$runner_pid" -gt 0 ] || mw_emit_error "codex runner launch failed"

    # Persist runner pid without clobbering a fast-finishing runner's terminal state.
    if [ "$(jq -r '.state // "running"' "$op_dir/state.json")" = "running" ]; then
      updated="$(jq -c --argjson pid "$runner_pid" '.pid = $pid' "$op_dir/state.json")"
      mw_write_state_atomic "$op_dir" "$updated"
    fi

    if [ "$use_sync" -eq 1 ]; then
      waited=0
      while [ "$waited" -lt "$sync_ms" ]; do
        cur_exit=-1
        if [ -r "$exit_path" ]; then
          cur_exit="$(tr -d '[:space:]' <"$exit_path" 2>/dev/null || echo -1)"
        fi
        if [[ "$cur_exit" =~ ^[0-9]+$ ]] && [ "$(jq -r '.state // "running"' "$op_dir/state.json")" != "running" ]; then
          break
        fi
        sleep 0.02
        waited=$((waited + 20))
      done
      mw_finalize_state_file "$op_dir" "Codex"
    fi

    # Keep synchronous stdout under RT_LARGE (4096 B). When a fast worker wrote
    # a large final_text, return running so the detached runner's operation
    # complete claim delivers the full 8,192-byte result intact.
    final_len="$(jq -r '(.final_text // "") | length' "$op_dir/state.json")"
    cur_state="$(jq -r '.state // "running"' "$op_dir/state.json")"
    if [ "$final_len" -gt 1600 ]; then
      res="$(jq -cn --arg op_id "$op_id" --arg root "$root_arg" --arg cwd "$cwd_arg" \
        --arg log_dir "logs/codex_ops/$op_id" --argjson ts "$(mw_now_ms)" \
        '{op_id:$op_id,status:"running",handle:$op_id,state:"running",tool:"manage_codex",
          root:$root,cwd:$cwd,last_checked_ms:$ts,needs_input:false,pending_input:null,
          text:"",final_text:"",log_dir:$log_dir}')"
    else
      if [ "$use_sync" -eq 1 ] && [ "$cur_state" != "running" ]; then
        : >"$op_dir/.inline_finished"
      fi
      res="$(mw_build_result_json "$op_dir/state.json" "manage_codex" 1 1 0)"
    fi
    rm -f "$op_dir/.sync_window"
    mw_emit_result "$res"
    exit 0
    ;;
  poll|status)
    [ -n "$op_id_arg" ] || mw_emit_error "unknown or missing op_id"
    case "$op_id_arg" in */*|*..*) mw_emit_error "unknown or missing op_id" ;; esac
    op_dir="$ws_abs/logs/codex_ops/$op_id_arg"
    [ -r "$op_dir/state.json" ] || mw_emit_error "unknown or missing op_id"
    mw_finalize_state_file "$op_dir" "Codex"
    res="$(mw_build_result_json "$op_dir/state.json" "manage_codex" 0 1 1600)"
    mw_emit_result "$res"
    exit 0
    ;;
  abort)
    [ -n "$op_id_arg" ] || mw_emit_error "unknown or missing op_id"
    case "$op_id_arg" in */*|*..*) mw_emit_error "unknown or missing op_id" ;; esac
    op_dir="$ws_abs/logs/codex_ops/$op_id_arg"
    [ -r "$op_dir/state.json" ] || mw_emit_error "unknown or missing op_id"
    pid="$(jq -r '.pid // 0' "$op_dir/state.json")"
    if [ "$pid" -gt 0 ] && kill -0 "$pid" 2>/dev/null; then
      kill -TERM -- -"$pid" 2>/dev/null || kill -TERM "$pid" 2>/dev/null || true
    fi
    now_ms="$(mw_now_ms)"
    updated="$(jq -c --argjson ts "$now_ms" \
      '.state = "failed" | .final_text = "Codex operation aborted." | .exit_code = 130 | .last_checked_ms = $ts' \
      "$op_dir/state.json")"
    mw_write_state_atomic "$op_dir" "$updated"
    if [ -n "${FCLAW_BIN:-}" ]; then
      "$FCLAW_BIN" internal abort-op --worker-handle "$op_id_arg" \
        --text "Codex operation aborted." >/dev/null 2>&1 || true
    fi
    res="$(mw_build_result_json "$op_dir/state.json" "manage_codex" 0 1 0)"
    mw_emit_result "$res"
    exit 0
    ;;
  reply)
    mw_emit_error "manage_codex reply is not supported for noninteractive codex exec operations"
    ;;
  *)
    mw_emit_error "args.op must be start, poll, reply, abort, or status"
    ;;
esac
