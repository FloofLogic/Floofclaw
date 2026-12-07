#!/usr/bin/env bash
# Deterministic zero-LLM preflight for the assistant floop.
# - policy_resolved:
#     * allow -> emits no calls so action_runner executes the kernel-frozen action with 0 LLM calls.
#     * deny  -> replies directly to the user with 0 LLM calls.
# - user_message slash commands (/status, /affairs, /tasks, /policy, /help):
#     * reads durable workspace/memory/state/*.json files directly and replies with 0 LLM calls
#       (autocomplete_message_task_on_send closes the input task and skips the LLM).
# - normal user_message and affair_review:
#     * appends [now] (exact local wall-clock time) and [tools] (all enabled discoverable tool IDs)
#       to the active input task's working_memory so system prompts stay 100% cache-stable across turns.
set -euo pipefail

input="$(cat)"

if ! command -v jq >/dev/null 2>&1; then
  printf '{"calls":[]}\n'
  exit 0
fi

event_kind="$(jq -r '.event.kind // "user_message"' <<<"$input")"
user_text="$(jq -r '.event.text // ""' <<<"$input" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
task_id="$(jq -r '
  (if (.event.text // "") != "" then .event.text else (.event.payload.text // "") end) as $et |
  ((.tasks.active // []
    | map(select(.kind == "input" and (.state.status // "") == "open" and (.input.text // "") == $et))
    | last | .task_id)
   // (.tasks.active // []
    | map(select(.kind == "input" and (.state.status // "") == "open"))
    | last | .task_id)
   // "")
' <<<"$input")"

ws="${FCLAW_WORKSPACE_ROOT:-workspace}"
root="${FCLAW_ROOT:-.}"
if [ ! -d "$root/actions" ] && [ -d "$(dirname "$ws")/actions" ]; then
  root="$(dirname "$ws")"
fi

emit_message() {
  local msg="$1"
  if [ -n "$task_id" ]; then
    jq -cn --arg tid "$task_id" --arg msg "$msg" \
      '{calls:[{name:"message",args:{task_id:$tid,message:$msg}}]}'
  else
    jq -cn --arg msg "$msg" \
      '{calls:[{name:"message",args:{message:$msg}}]}'
  fi
}

# List all enabled non-bootstrap, non-legacy action IDs dynamically from actions/*/*/action.json.
# Automatically includes deployment-specific actions and generated MCP actions without hardcoding them.
list_discoverable_tools() {
  local cfg="$root/config/floofclaw_config.json"
  local files=()
  local manifest dir base parent
  for manifest in "$root"/actions/*/action.json "$root"/actions/*/*/action.json; do
    [ -f "$manifest" ] || continue
    dir="$(dirname "$manifest")"
    base="$(basename "$dir")"
    parent="$(basename "$(dirname "$dir")")"
    case "$base" in _*) continue ;; esac
    case "$parent" in _*) continue ;; esac
    files+=("$manifest")
  done
  if [ "${#files[@]}" -eq 0 ]; then
    printf 'none'
    return 0
  fi
  local disabled_json='[]'
  if [ -f "$cfg" ]; then
    disabled_json="$(jq -c '.force_disable // []' "$cfg" 2>/dev/null || printf '[]')"
  fi
  jq -rs --argjson dis "$disabled_json" '
    (["message","action_list","affair_open","note_add","defer","affair_close",
      "working_memory_append","work","work_complete","work_blocked"] + $dis) as $skip |
    [.[] | .id // empty | select(. as $id | ($skip | index($id)) == null)]
    | unique | sort | if length == 0 then "none" else join(", ") end
  ' "${files[@]}" 2>/dev/null || printf 'none'
}

# 1. Handle policy_resolved deterministically (0 LLM calls).
if [ "$event_kind" = "policy_resolved" ]; then
  decision="$(jq -r '.event.payload.decision // ""' <<<"$input")"
  if [ "$decision" = "deny" ]; then
    action_name="$(jq -r '.event.payload.action // "action"' <<<"$input")"
    reason="$(jq -r '.event.payload.reason // "denied by policy"' <<<"$input")"
    emit_message "Policy denied ${action_name}: ${reason}."
    exit 0
  fi
  printf '{"calls":[]}\n'
  exit 0
fi

# 2. Handle zero-LLM slash commands on user_message.
if [ "$event_kind" = "user_message" ]; then
  cmd="$(printf '%s' "$user_text" | tr '[:upper:]' '[:lower:]')"
  state_dir="$ws/memory/state"
  case "$cmd" in
    /status)
      affairs_n=0
      if [ -f "$state_dir/affairs.json" ]; then
        affairs_n="$(jq '[.affairs // [] | .[] | select((.status // "") == "active")] | length' "$state_dir/affairs.json" 2>/dev/null || echo 0)"
      fi
      tasks_n=0
      if [ -f "$state_dir/tasks.json" ]; then
        tasks_n="$(jq --arg cur "$task_id" '[.tasks // [] | .[] | select((.state.status // "") == "open" and .task_id != $cur)] | length' "$state_dir/tasks.json" 2>/dev/null || echo 0)"
      fi
      ops_n=0
      if [ -f "$state_dir/operations.json" ]; then
        ops_n="$(jq '[.operations // [] | .[] | select((.status // "") == "running" or (.status // "") == "pending")] | length' "$state_dir/operations.json" 2>/dev/null || echo 0)"
      fi
      pol_n=0
      if [ -f "$state_dir/policy_pending.json" ]; then
        pol_n="$(jq '[.pending // [] | .[] | select((.status // "") == "pending")] | length' "$state_dir/policy_pending.json" 2>/dev/null || echo 0)"
      fi
      warn=""
      if [ "$tasks_n" -ge 24 ] 2>/dev/null; then
        warn=" (WARNING: task store nearing 32-slot cap)"
      fi
      tools_csv="$(list_discoverable_tools)"
      msg="Status: ${affairs_n} active affair(s) | ${tasks_n}/32 open task(s)${warn} | ${ops_n} running op(s) | ${pol_n} pending policy decision(s)
Discoverable tools: ${tools_csv}"
      emit_message "$msg"
      exit 0
      ;;
    /affairs)
      if [ ! -f "$state_dir/affairs.json" ]; then
        emit_message "No active affairs."
        exit 0
      fi
      body="$(jq -r '
        [.affairs // [] | .[] | select((.status // "") == "active")] as $a |
        if ($a | length) == 0 then
          "No active affairs."
        else
          "Active affairs (\($a | length)):\n" +
          ($a | map("- \(.affair_id): \(.manage // "(no description)") [notes: \((.notes // []) | length), review: \(if (.next_review_at_ms // 0) > 0 then "scheduled" else "manual" end)]") | join("\n"))
        end
      ' "$state_dir/affairs.json" 2>/dev/null || echo "No active affairs.")"
      emit_message "$body"
      exit 0
      ;;
    /tasks)
      if [ ! -f "$state_dir/tasks.json" ]; then
        emit_message "No open tasks."
        exit 0
      fi
      body="$(jq -r --arg cur "$task_id" '
        [.tasks // [] | .[] | select((.state.status // "") == "open" and .task_id != $cur)] as $t |
        if ($t | length) == 0 then
          "No open tasks (0/32)."
        else
          "Open tasks (\($t | length)/32):\n" +
          ($t | map("- \(.task_id) [\(.kind // "task")]: \((.state.work // .input.text // "(no text)") | gsub("[\\r\\n]+"; " ") | .[0:90])") | join("\n"))
        end
      ' "$state_dir/tasks.json" 2>/dev/null || echo "No open tasks.")"
      emit_message "$body"
      exit 0
      ;;
    /policy)
      if [ ! -f "$state_dir/policy_pending.json" ]; then
        emit_message "No pending policy decisions."
        exit 0
      fi
      # Never read or expose secret .token values.
      body="$(jq -r '
        [.pending // [] | .[] | select((.status // "") == "pending")] as $p |
        if ($p | length) == 0 then
          "No pending policy decisions."
        else
          "Pending policy decisions (\($p | length)):\n" +
          ($p | map("- \(.decision_id): \(.action // "unknown") (\(.reason // "deferred"))") | join("\n"))
        end
      ' "$state_dir/policy_pending.json" 2>/dev/null || echo "No pending policy decisions.")"
      emit_message "$body"
      exit 0
      ;;
    /help)
      emit_message "Instant commands (0 LLM tokens):
- /status  — active affairs, open tasks, running ops, pending policy gates, enabled tools
- /affairs — list active standing concerns
- /tasks   — list open tasks
- /policy  — list deferred policy gate decisions awaiting resolution
- /help    — show this command list"
      exit 0
      ;;
  esac
fi

# 3. Ground normal user_message and affair_review runs in task working_memory.
# Putting [now] and [tools] here instead of prompt.md keeps the LLM system prefix byte-identical for prompt caching.
if [ -n "$task_id" ]; then
  now_str="$(date '+%Y-%m-%d %H:%M %Z (%A), UTC%z')"
  tools_csv="$(list_discoverable_tools)"
  pol_note=""
  if [ -f "$ws/memory/state/policy_pending.json" ]; then
    pol_n="$(jq '[.pending // [] | .[] | select((.status // "") == "pending")] | length' "$ws/memory/state/policy_pending.json" 2>/dev/null || echo 0)"
    if [ "$pol_n" -gt 0 ] 2>/dev/null; then
      pol_note=" | [policy_pending] ${pol_n}"
    fi
  fi
  wm="[now] ${now_str} | [tools] ${tools_csv}${pol_note}"
  jq -cn --arg tid "$task_id" --arg wm "$wm" \
    '{calls:[{name:"working_memory_append",args:{task_id:$tid,working_memory:$wm}}]}'
else
  printf '{"calls":[]}\n'
fi
