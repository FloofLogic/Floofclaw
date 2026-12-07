#!/usr/bin/env bash
# End-to-end contract test for the lean next-gen `assistant` floop:
#   1. Zero-LLM deterministic slash commands (/status, /affairs, /tasks, /policy, /help)
#   2. Grounded ordinary chat with byte-stable prompt-cache prefix & auto-closing tasks
#   3. Dynamic discovery of custom deployment actions + append-only progressive tool promotion
#   4. Quiet scheduled affair_review (1 LLM call, 0 messages) + deterministic review_close safeguard
#   5. External policy gate defer -> allow (0-LLM frozen resume) and defer -> deny (0-LLM notice)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ROOT"

if [[ "${FCLAW_TEST_ISOLATED:-0}" != "1" || ! -f .fclaw-test-isolated ]]; then
  printf '%s\n' 'assistant floop: refusing to run outside an isolated copy' >&2
  exit 2
fi

fail() { printf 'assistant floop: %s\n' "$*" >&2; exit 1; }

BIN="$ROOT/bin/fclaw"
[[ -x "$BIN" ]] || fail "missing $BIN"
command -v jq >/dev/null 2>&1 || fail "jq is required"

gw_pid=""
cleanup() {
  if [[ -n "$gw_pid" ]]; then
    kill "$gw_pid" 2>/dev/null || true
    wait "$gw_pid" 2>/dev/null || true
  fi
}
trap cleanup EXIT

# Point LLM profiles used by `assistant` to the offline mock provider inside this isolated copy.
jq '.profiles |= map(if .id == "floofclaw_manager" or .id == "responses" then .provider = "mock" | .model = "mock" else . end)' \
  config/model_profiles.json > config/model_profiles.json.tmp
mv config/model_profiles.json.tmp config/model_profiles.json

# Add a synthetic custom deployment action (mirrors deployment-specific actions and MCP tools)
# to prove `assistant` discovers and promotes it without hardcoding its name in the floop.
mkdir -p actions/custom/send_ping
cat > actions/custom/send_ping/action.json <<'JSON'
{
  "id": "send_ping",
  "description": "Send a synthetic test ping to a named target.",
  "outside_world": true,
  "args_schema": {
    "type": "object",
    "required": ["op"],
    "additionalProperties": false,
    "properties": {
      "op": { "type": "string", "enum": ["start", "poll"] },
      "target": { "type": "string", "description": "Target name to ping." },
      "handle": { "type": "string" }
    }
  },
  "exec": ["bash", "run.sh"],
  "timeout_ms": 10000,
  "contract": "managed_operation",
  "default_timeout_ms": 30000,
  "max_timeout_ms": 60000
}
JSON
cat > actions/custom/send_ping/run.sh <<'SH'
#!/usr/bin/env bash
set -euo pipefail
input="$(cat)"
target="$(jq -r '.args.target // "unknown"' <<<"$input")"
mkdir -p workspace/logs
printf 'ping:%s\n' "$target" >> workspace/logs/send_ping.log
jq -cn --arg t "$target" '{ok:true,result:{text:("Pinged " + $t)}}'
SH
chmod +x actions/custom/send_ping/run.sh

mkdir -p workspace

# 1. Zero-LLM slash commands (/status, /help, /affairs, /tasks, /policy)
out="$("$BIN" run -a --floop assistant --text "/status")"
run_status="$(jq -r '.run_id // ""' <<<"$out")"
[[ "$(jq -r '.status // ""' <<<"$out")" == "done" ]] || fail "/status failed: $out"
[[ "$(jq -r '.result // ""' <<<"$out")" == *"0 active affair(s)"* && "$(jq -r '.result // ""' <<<"$out")" == *"send_ping"* ]] || \
  fail "unexpected /status output: $out"
if [[ -d "workspace/runs/$run_status/provider_calls" ]] && [[ -n "$(ls -A "workspace/runs/$run_status/provider_calls")" ]]; then
  fail "/status unexpectedly called LLM provider"
fi
open_tasks="$(jq '[.tasks // [] | .[] | select(.state.status == "open")] | length' workspace/memory/state/tasks.json)"
[[ "$open_tasks" == "0" ]] || fail "expected 0 open tasks after /status, got $open_tasks"

out_help="$("$BIN" run -a --floop assistant --text "/help")"
[[ "$(jq -r '.result // ""' <<<"$out_help")" == *"/status"* && "$(jq -r '.result // ""' <<<"$out_help")" == *"/policy"* ]] || \
  fail "unexpected /help output: $out_help"

# 2. Ordinary chat: 1 LLM call, [now]+[tools] in user input (NOT system), auto-closed task
cat > workspace/mock_chat.json <<'EOF'
{"calls":[{"name":"message","args":{"message":"Hi! Everything is ready."}}]}
EOF
out_chat="$(LLM_MOCK_RESPONSE_PATH="$PWD/workspace/mock_chat.json" \
  "$BIN" run -a --floop assistant --text "Hello there")"
run_chat="$(jq -r '.run_id // ""' <<<"$out_chat")"
[[ "$(jq -r '.status // ""' <<<"$out_chat")" == "done" ]] || fail "ordinary chat failed: $out_chat"
[[ "$(jq -r '.result // ""' <<<"$out_chat")" == "Hi! Everything is ready." ]] || fail "unexpected chat reply: $out_chat"
chat_req="$(ls "workspace/runs/$run_chat/agent_outputs/"*_assistant.llm_request.json | head -n 1)"
[[ "$(jq -c '[.tools[].name]' "$chat_req")" == '["message","action_list","affair_open","note_add","defer","affair_close","working_memory_append"]' ]] || \
  fail "unexpected Turn-1 bootstrap tools: $(jq -c '[.tools[].name]' "$chat_req")"
grep -Fq '[now] ' "$chat_req" || fail "chat turn missing deterministic [now] grounding"
grep -Fq 'send_ping' "$chat_req" || fail "chat turn missing dynamically discovered custom action send_ping"
if jq -r '.system' "$chat_req" | grep -Eq '20[0-9]{2}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}'; then
  fail "dynamic wall-clock timestamp leaked into static system prompt"
fi
open_tasks="$(jq '[.tasks // [] | .[] | select(.state.status == "open")] | length' workspace/memory/state/tasks.json)"
[[ "$open_tasks" == "0" ]] || fail "ordinary chat leaked open tasks: $open_tasks"

# 3. Progressive discovery of custom action send_ping -> execute -> reply -> auto-close
cat > workspace/step1.json <<'EOF'
{"calls":[{"name":"action_list","args":{"op":"start","name":"send_ping"}}]}
EOF
cat > workspace/step2.json <<'EOF'
{"calls":[{"name":"send_ping","args":{"op":"start","target":"ops-team"}}]}
EOF
cat > workspace/step3.json <<'EOF'
{"calls":[{"name":"message","args":{"message":"Sent the ping to ops-team."}}]}
EOF
out_disc="$(LLM_MOCK_RESPONSE_PATHS="$PWD/workspace/step1.json:$PWD/workspace/step2.json:$PWD/workspace/step3.json" \
  "$BIN" run -a --floop assistant --text "Please ping ops-team")"
[[ "$(jq -r '.status // ""' <<<"$out_disc")" == "done" ]] || fail "progressive discovery flow failed: $out_disc"
[[ "$(jq -r '.result // ""' <<<"$out_disc")" == "Sent the ping to ops-team." ]] || fail "unexpected discovery reply: $out_disc"
grep -Fxq 'ping:ops-team' workspace/logs/send_ping.log || fail "custom action send_ping did not execute"

# Verify byte-identical system prompt AND bootstrap tool prefix across Turn 1 and Turn 2!
req_t1="$(ls workspace/runs/run_004/agent_outputs/*_assistant.llm_request.json | head -n 1)"
req_t2="$(ls workspace/runs/run_005/agent_outputs/*_assistant.llm_request.json | head -n 1)"
[[ "$(jq -c '.system' "$req_t1")" == "$(jq -c '.system' "$req_t2")" ]] || \
  fail "system prompt was not byte-identical across turns (prompt cache busted)"
[[ "$(jq -c '.tools[0:7]' "$req_t1")" == "$(jq -c '.tools[0:7]' "$req_t2")" ]] || \
  fail "bootstrap tool prefix was not byte-identical after promotion"
[[ "$(jq -c '[.tools[].name]' "$req_t2")" == '["message","action_list","affair_open","note_add","defer","affair_close","working_memory_append","send_ping"]' ]] || \
  fail "send_ping was not appended after bootstrap prefix: $(jq -c '[.tools[].name]' "$req_t2")"
open_tasks="$(jq '[.tasks // [] | .[] | select(.state.status == "open")] | length' workspace/memory/state/tasks.json)"
[[ "$open_tasks" == "0" ]] || fail "progressive discovery flow leaked open tasks: $open_tasks"

# 4. Quiet scheduled affair_review (1 LLM call, 0 messages, review_close closes task automatically)
aff_out="$("$BIN" affair create -a --context cli --manage "Watch ticket drop" --in 1h)"
aff_id="$(jq -r '.affair_id // ""' <<<"$aff_out")"
[[ -n "$aff_id" ]] || fail "failed to create affair: $aff_out"

out_aff_cmd="$("$BIN" run -a --floop assistant --text "/affairs")"
[[ "$(jq -r '.result // ""' <<<"$out_aff_cmd")" == *"$aff_id"* && "$(jq -r '.result // ""' <<<"$out_aff_cmd")" == *"Watch ticket drop"* ]] || \
  fail "/affairs did not list active affair: $out_aff_cmd"

# Trigger affair_review via gateway; mock reviewer returns ONLY defer (no message, no task.update!)
cat > workspace/mock_review.json <<'EOF'
{"calls":[{"name":"defer","args":{"value":"6h"}}]}
EOF
jq '.default_floop = "assistant" | .channels = {"ws":{"enabled":false},"discord":{"enabled":false},"irc":{"enabled":false},"telegram":{"enabled":false}}' \
  config/floofclaw_config.json > config/floofclaw_config.json.tmp
mv config/floofclaw_config.json.tmp config/floofclaw_config.json

export FCLAW_GATEWAY_POLL_MS=20
deliveries_before="$(wc -l < workspace/logs/deliveries.jsonl 2>/dev/null || echo 0)"
LLM_MOCK_RESPONSE_PATH="$PWD/workspace/mock_review.json" \
  "$BIN" gateway run -a --floop assistant > workspace/logs/assistant_gw.log 2>&1 &
gw_pid="$!"
for _ in $(seq 1 100); do
  "$BIN" gateway status -a >/dev/null 2>&1 && break
  sleep 0.05
done

"$BIN" affair review -a "$aff_id" >/dev/null
rev_run=""
for _ in $(seq 1 100); do
  rev_run="$(grep -rl '"type":"affair_review"' workspace/runs/*/event_log.jsonl 2>/dev/null | head -n 1 || true)"
  if [[ -n "$rev_run" ]] && grep -q '"type":"run_done"' "$rev_run"; then
    break
  fi
  sleep 0.05
done
[[ -n "$rev_run" ]] && grep -q '"type":"run_done"' "$rev_run" || fail "affair_review run did not complete"
rev_dir="$(dirname "$rev_run")"
rev_calls="$(find "$rev_dir/provider_calls" -name '*_meta.json' -type f 2>/dev/null | wc -l | tr -d ' ')"
[[ "$rev_calls" == "1" ]] || fail "quiet affair_review should make exactly 1 LLM call, made $rev_calls"
deliveries_after="$(wc -l < workspace/logs/deliveries.jsonl 2>/dev/null || echo 0)"
[[ "$deliveries_before" == "$deliveries_after" ]] || fail "quiet affair_review unexpectedly sent a user message"
open_tasks="$(jq '[.tasks // [] | .[] | select(.state.status == "open")] | length' workspace/memory/state/tasks.json)"
[[ "$open_tasks" == "0" ]] || fail "review_close did not close the review task: $open_tasks open"

kill "$gw_pid" 2>/dev/null || true
wait "$gw_pid" 2>/dev/null || true
gw_pid=""

# 5. External policy gate integration: defer -> /policy (no token leak) -> allow (0-LLM resume) & deny (0-LLM notice)
cat > workspace/policy_gate.sh <<'SH'
#!/usr/bin/env bash
set -euo pipefail
input="$(cat)"
path="$(jq -r '.args.path // ""' <<<"$input")"
mkdir -p workspace/logs
jq -cn --arg id "${FCLAW_POLICY_DECISION_ID:-}" --arg tok "${FCLAW_POLICY_TOKEN:-}" \
  --arg path "$path" '{decision_id:$id,token:$tok,path:$path}' >> workspace/logs/policy_tokens.jsonl
jq -cn --arg p "$path" '{decision:"defer",reason:("requires sign-off for " + $p)}'
SH
chmod +x workspace/policy_gate.sh

jq '.policy = {"gate": "workspace/policy_gate.sh", "actions": ["write_file"], "timeout_ms": 5000}' \
  config/floofclaw_config.json > config/floofclaw_config.json.tmp
mv config/floofclaw_config.json.tmp config/floofclaw_config.json

cat > workspace/pol_step1.json <<'EOF'
{"calls":[{"name":"action_list","args":{"op":"start","name":"write_file"}}]}
EOF
cat > workspace/pol_step2.json <<'EOF'
{"calls":[{"name":"write_file","args":{"op":"start","path":"approved_note.txt","content":"policy-ok"}}]}
EOF
cat > workspace/pol_step3.json <<'EOF'
{"calls":[{"name":"message","args":{"message":"Write is waiting for policy approval."}}]}
EOF
out_pol="$(LLM_MOCK_RESPONSE_PATHS="$PWD/workspace/pol_step1.json:$PWD/workspace/pol_step2.json:$PWD/workspace/pol_step3.json" \
  "$BIN" run -a --floop assistant --text "Save approved_note.txt")"
[[ "$(jq -r '.status // ""' <<<"$out_pol")" == "done" ]] || fail "policy defer flow failed: $out_pol"
[[ ! -e workspace/approved_note.txt ]] || fail "deferred write_file ran prematurely"

dec_id="$(jq -r 'select(.path=="approved_note.txt") | .decision_id' workspace/logs/policy_tokens.jsonl)"
dec_tok="$(jq -r 'select(.path=="approved_note.txt") | .token' workspace/logs/policy_tokens.jsonl)"
[[ -n "$dec_id" && -n "$dec_tok" ]] || fail "missing deferred decision_id/token"

# /policy slash command lists pending decision with 0 LLM calls and NEVER leaks secret token
out_pol_cmd="$("$BIN" run -a --floop assistant --text "/policy")"
[[ "$(jq -r '.result // ""' <<<"$out_pol_cmd")" == *"$dec_id"* ]] || fail "/policy did not list $dec_id: $out_pol_cmd"
if grep -Fq "$dec_tok" <<<"$out_pol_cmd"; then
  fail "/policy leaked secret policy token"
fi

# Start gateway to resume frozen write_file via fclaw policy decide allow
cat > workspace/mock_post_allow.json <<'EOF'
{"calls":[{"name":"message","args":{"message":"Saved approved_note.txt after policy approval."}}]}
EOF
LLM_MOCK_RESPONSE_PATH="$PWD/workspace/mock_post_allow.json" \
  "$BIN" gateway run -a --floop assistant >> workspace/logs/assistant_gw.log 2>&1 &
gw_pid="$!"
for _ in $(seq 1 100); do
  "$BIN" gateway status -a >/dev/null 2>&1 && break
  sleep 0.05
done

"$BIN" policy decide -a --id "$dec_id" --token "$dec_tok" --decision allow --reason "approved" >/dev/null
for _ in $(seq 1 100); do
  [[ -f workspace/approved_note.txt ]] && break
  sleep 0.05
done
[[ -f workspace/approved_note.txt ]] || fail "policy decide allow did not run frozen write_file"
grep -Fxq 'policy-ok' workspace/approved_note.txt || fail "unexpected content in approved_note.txt"

# Verify the policy_resolved run itself made 0 LLM calls!
pol_run_log="$(grep -rl '"type":"policy_resolved"' workspace/runs/*/event_log.jsonl | head -n 1 || true)"
[[ -n "$pol_run_log" ]] || fail "missing policy_resolved run"
pol_run_dir="$(dirname "$pol_run_log")"
if [[ -d "$pol_run_dir/provider_calls" ]]; then
  pol_run_calls="$(find "$pol_run_dir/provider_calls" -name '*_meta.json' -type f | wc -l | tr -d ' ')"
else
  pol_run_calls="0"
fi
[[ "$pol_run_calls" == "0" ]] || fail "policy_resolved allow run unexpectedly called LLM ($pol_run_calls calls)"

# Wait for the follow-up operation_result run to settle before stopping gateway
for _ in $(seq 1 100); do
  grep -q 'Saved approved_note.txt after policy approval.' workspace/logs/deliveries.jsonl 2>/dev/null && break
  sleep 0.05
done
grep -q 'Saved approved_note.txt after policy approval.' workspace/logs/deliveries.jsonl || \
  fail "follow-up operation_result after policy allow did not deliver confirmation"

kill "$gw_pid" 2>/dev/null || true
wait "$gw_pid" 2>/dev/null || true
gw_pid=""

# Now test defer -> deny: preflight notifies user with 0 LLM calls!
cat > workspace/pol_deny2.json <<'EOF'
{"calls":[{"name":"write_file","args":{"op":"start","path":"denied_note.txt","content":"never"}}]}
EOF
out_pol2="$(LLM_MOCK_RESPONSE_PATHS="$PWD/workspace/pol_step1.json:$PWD/workspace/pol_deny2.json:$PWD/workspace/pol_step3.json" \
  "$BIN" run -a --floop assistant --text "Save denied_note.txt")"
[[ "$(jq -r '.status // ""' <<<"$out_pol2")" == "done" ]] || fail "second policy defer failed: $out_pol2"
deny_id="$(jq -r 'select(.path=="denied_note.txt") | .decision_id' workspace/logs/policy_tokens.jsonl)"
deny_tok="$(jq -r 'select(.path=="denied_note.txt") | .token' workspace/logs/policy_tokens.jsonl)"
[[ -n "$deny_id" && -n "$deny_tok" ]] || fail "missing deny decision_id/token"

calls_before_deny="$(find workspace/runs -path '*/provider_calls/*_meta.json' -type f | wc -l | tr -d ' ')"
"$BIN" policy decide -a --id "$deny_id" --token "$deny_tok" --decision deny --reason "blocked by rules" >/dev/null
"$BIN" gateway run -a --floop assistant >> workspace/logs/assistant_gw.log 2>&1 &
gw_pid="$!"
for _ in $(seq 1 100); do
  grep -q 'Policy denied write_file: blocked by rules.' workspace/logs/deliveries.jsonl 2>/dev/null && break
  sleep 0.05
done
grep -q 'Policy denied write_file: blocked by rules.' workspace/logs/deliveries.jsonl || \
  fail "policy decide deny did not deliver deterministic 0-LLM notice"
[[ ! -e workspace/denied_note.txt ]] || fail "denied write_file unexpectedly executed"
calls_after_deny="$(find workspace/runs -path '*/provider_calls/*_meta.json' -type f | wc -l | tr -d ' ')"
[[ "$calls_before_deny" == "$calls_after_deny" ]] || \
  fail "policy decide deny made unexpected LLM calls ($calls_before_deny -> $calls_after_deny)"

kill "$gw_pid" 2>/dev/null || true
wait "$gw_pid" 2>/dev/null || true
gw_pid=""

# Replay every run's event log to verify deterministic state integrity!
for log in workspace/runs/*/event_log.jsonl; do
  "$BIN" replay -a "$log" >/dev/null || fail "replay failed for $log"
done

printf 'assistant floop contract: PASS\n'
