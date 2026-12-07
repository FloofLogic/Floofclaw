#!/usr/bin/env bash
# Deterministic zero-LLM safeguard closing the bounded affair_review input task
# if review_manager did not explicitly emit task.update.
set -euo pipefail

input="$(cat)"

if ! command -v jq >/dev/null 2>&1; then
  printf '{"calls":[]}\n'
  exit 0
fi

task_id="$(jq -r '
  (if (.event.text // "") != "" then .event.text else (.event.payload.text // "") end) as $et |
  (.tasks.active // []
    | map(select(.kind == "input" and (.state.status // "") == "open" and (.input.text // "") == $et))
    | last | .task_id) // ""
' <<<"$input")"

if [ -n "$task_id" ]; then
  jq -cn --arg tid "$task_id" \
    '{calls:[{name:"task.update",args:{task_id:$tid,state:"completed"}}]}'
else
  printf '{"calls":[]}\n'
fi
