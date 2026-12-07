#!/usr/bin/env bash
# Deterministic zero-LLM grounding for newly admitted background work tasks.
# Stamps [now] and dynamically discovered enabled execution tool IDs into the
# work task's working_memory ONCE so work_manager keeps a 100% cache-stable
# system prompt and promotes any enabled tool (including deployment-specific
# and MCP actions) on demand via action_list(op="start", name="<tool>").
set -euo pipefail

input="$(cat)"

if ! command -v jq >/dev/null 2>&1; then
  printf '{"calls":[]}\n'
  exit 0
fi

ws="${FCLAW_WORKSPACE_ROOT:-workspace}"
root="${FCLAW_ROOT:-.}"
if [ ! -d "$root/actions" ] && [ -d "$(dirname "$ws")/actions" ]; then
  root="$(dirname "$ws")"
fi

list_worker_tools() {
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
    (["action_list","work_complete","work_blocked","working_memory_append",
      "note_add","work","message"] + $dis) as $skip |
    [.[] | .id // empty | select(. as $id | ($skip | index($id)) == null)]
    | unique | sort | if length == 0 then "none" else join(", ") end
  ' "${files[@]}" 2>/dev/null || printf 'none'
}

tools_csv="$(list_worker_tools)"

work_meta="$(jq -r --arg tools "$tools_csv" '
  (.event.payload.task_id // "") as $ev_tid |
  ((if $ev_tid != "" then
     (.tasks.active // []
       | map(select(.task_id == $ev_tid and .kind == "work" and ((.state.status // "") == "open" or (.state.status // "") == "working")))
       | first)
   else null end) //
   (.tasks.active // []
     | map(select(.kind == "work" and ((.state.status // "") == "open" or (.state.status // "") == "working")))
     | last)) as $t |
  if $t == null then
    ""
  else
    (($t.state.work_rev // 1) | tostring) as $rev |
    (($t.state.working_memory // "") | split("\n")) as $lines |
    if ($lines | any(startswith("[rev=" + $rev + "] [now] ") and endswith(" | [tools] " + $tools))) then
      ""
    else
      ($t.task_id // "") + "\t" + $rev
    end
  end
' <<<"$input")"

if [ -z "$work_meta" ]; then
  printf '{"calls":[]}\n'
  exit 0
fi

IFS=$'\t' read -r work_task_id work_rev <<<"$work_meta"
now_str="$(date '+%Y-%m-%d %H:%M %Z (%A), UTC%z')"
wm="[rev=${work_rev}] [now] ${now_str} | [tools] ${tools_csv}"

jq -cn --arg tid "$work_task_id" --arg wm "$wm" \
  '{calls:[{name:"working_memory_append",args:{task_id:$tid,working_memory:$wm}}]}'
