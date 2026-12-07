#!/usr/bin/env bash
# Deterministic probe for the watchdog floop (zero LLM calls).
# - Healthy check -> emits message immediately; triage LLM step skips.
# - Failing check -> records deterministic evidence in task working_memory
#   (when present) and emits no message so the triage LLM wakes up.
set -euo pipefail

input="$(cat)"

if ! command -v jq >/dev/null 2>&1; then
  printf '{"calls":[]}\n'
  exit 0
fi

kind="$(jq -r '.event.kind // ""' <<<"$input")"
user_text="$(jq -r '.event.text // ""' <<<"$input" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
task_id="$(jq -r '(.tasks.active // [] | map(select(.kind == "input" and (.state.status // "") == "open")) | last | .task_id) // ""' <<<"$input")"

target="${FCLAW_PROJECT_DIR:-${FCLAW_WORKSPACE_ROOT:-workspace}}"
if [ ! -d "$target" ]; then
  target="."
fi

emit_ok() {
  local msg="$1"
  if [ -n "$task_id" ]; then
    jq -cn --arg tid "$task_id" --arg msg "$msg" \
      '{calls:[{name:"message",args:{task_id:$tid,message:$msg}}]}'
  else
    jq -cn --arg msg "$msg" \
      '{calls:[{name:"message",args:{message:$msg}}]}'
  fi
  exit 0
}

emit_fail() {
  local detail="$1"
  if [ -n "$task_id" ]; then
    jq -cn --arg tid "$task_id" --arg wm "$detail" \
      '{calls:[{name:"working_memory_append",args:{task_id:$tid,working_memory:$wm}}]}'
  else
    printf '{"calls":[]}\n'
  fi
  exit 0
}

is_safe_relpath() {
  local p="$1"
  [ -n "$p" ] || return 1
  case "$p" in
    /*|*..*) return 1 ;;
  esac
  return 0
}

check_git_clean() {
  if ! command -v git >/dev/null 2>&1 || ! git -C "$target" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    emit_ok "[watchdog] OK: target=$(basename "$(cd "$target" && pwd -P)") (not a git repository, directory readable)"
  fi
  local branch porcelain count sample
  branch="$(git -C "$target" rev-parse --abbrev-ref HEAD 2>/dev/null || echo detached)"
  porcelain="$(git -C "$target" status --porcelain 2>/dev/null || true)"
  if [ -z "$porcelain" ]; then
    emit_ok "[watchdog] OK: git clean on branch=${branch}"
  fi
  count="$(printf '%s\n' "$porcelain" | wc -l | tr -d ' ')"
  sample="$(printf '%s\n' "$porcelain" | head -n 8 | tr '\n' '; ')"
  emit_fail "[watchdog] FAIL: git dirty on branch=${branch} entries=${count} sample=${sample}"
}

check_path_exists() {
  local rel="$1"
  if ! is_safe_relpath "$rel"; then
    emit_fail "[watchdog] FAIL: invalid relative path '${rel}'"
  fi
  if [ -e "$target/$rel" ]; then
    emit_ok "[watchdog] OK: path exists (${rel})"
  fi
  emit_fail "[watchdog] FAIL: missing required path (${rel}) under $(basename "$(cd "$target" && pwd -P)")"
}

if [ "$kind" = "watchdog_check" ]; then
  payload_status="$(jq -r '.event.payload.status // ""' <<<"$input")"
  payload_check="$(jq -r '.event.payload.check // ""' <<<"$input")"
  payload_target="$(jq -r '.event.payload.target // "service"' <<<"$input")"
  payload_detail="$(jq -r '.event.payload.detail // ""' <<<"$input")"
  if [ "$payload_status" = "ok" ]; then
    emit_ok "[watchdog] OK: ${payload_target}${payload_detail:+ (${payload_detail})}"
  elif [ "$payload_status" = "fail" ]; then
    emit_fail "[watchdog] FAIL: ${payload_target}${payload_detail:+ (${payload_detail})}"
  elif [ "$payload_check" = "path_exists" ]; then
    check_path_exists "$(jq -r '.event.payload.path // ""' <<<"$input")"
  else
    check_git_clean
  fi
fi

case "$user_text" in
  "check file "*)
    check_path_exists "${user_text#check file }"
    ;;
  "check git"|check|status|"")
    check_git_clean
    ;;
  *)
    # Unrecognized natural-language ask: pass through to triage LLM.
    emit_fail "[watchdog] ESCALATE: manual request='${user_text}'"
    ;;
esac
