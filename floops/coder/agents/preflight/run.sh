#!/usr/bin/env bash
# Deterministic repo preflight for the coder floop (zero LLM calls).
# - For exact "/status" or "status", replies immediately so the LLM step skips.
# - Otherwise appends a compact project snapshot to the active input task's
#   working_memory so the coding LLM starts grounded without wasted tool turns.
set -euo pipefail

input="$(cat)"

if ! command -v jq >/dev/null 2>&1; then
  printf '{"calls":[]}\n'
  exit 0
fi

user_text="$(jq -r '.event.text // ""' <<<"$input" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
task_id="$(jq -r '(.tasks.active // [] | map(select(.kind == "input" and (.state.status // "") == "open")) | last | .task_id) // ""' <<<"$input")"

target="${FCLAW_PROJECT_DIR:-${FCLAW_WORKSPACE_ROOT:-workspace}}"
if [ ! -d "$target" ]; then
  target="."
fi

project_name="$(basename "$(cd "$target" && pwd -P)")"

git_info="git=none"
if command -v git >/dev/null 2>&1 && git -C "$target" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  branch="$(git -C "$target" rev-parse --abbrev-ref HEAD 2>/dev/null || echo detached)"
  sha="$(git -C "$target" rev-parse --short HEAD 2>/dev/null || echo unborn)"
  porcelain="$(git -C "$target" status --porcelain 2>/dev/null || true)"
  if [ -z "$porcelain" ]; then
    dirty_n=0
    untracked_n=0
  else
    dirty_n="$(printf '%s\n' "$porcelain" | grep -cv '^?? ' || true)"
    untracked_n="$(printf '%s\n' "$porcelain" | grep -c '^?? ' || true)"
  fi
  git_info="git=${branch}@${sha} modified=${dirty_n} untracked=${untracked_n}"
fi

markers=""
for m in Makefile CMakeLists.txt package.json Cargo.toml pyproject.toml go.mod; do
  if [ -f "$target/$m" ]; then
    markers="${markers:+$markers,}$m"
  fi
done
[ -n "$markers" ] || markers="none"

entries="$(ls -1 "$target" 2>/dev/null | grep -v '^\.' | head -n 16 | paste -sd ',' - || true)"
[ -n "$entries" ] || entries="(empty)"

summary="[preflight] project=${project_name} ${git_info} build=${markers} top=[${entries}]"

if [ "$user_text" = "/status" ] || [ "$user_text" = "status" ]; then
  if [ -n "$task_id" ]; then
    jq -cn --arg tid "$task_id" --arg msg "$summary" \
      '{calls:[{name:"message",args:{task_id:$tid,message:$msg}}]}'
  else
    jq -cn --arg msg "$summary" \
      '{calls:[{name:"message",args:{message:$msg}}]}'
  fi
  exit 0
fi

if [ -n "$task_id" ]; then
  jq -cn --arg tid "$task_id" --arg wm "$summary" \
    '{calls:[{name:"working_memory_append",args:{task_id:$tid,working_memory:$wm}}]}'
else
  printf '{"calls":[]}\n'
fi
