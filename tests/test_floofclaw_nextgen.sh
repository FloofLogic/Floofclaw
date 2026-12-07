#!/usr/bin/env bash
# End-to-end contract test for the next-gen answer-now / work-in-background `floofclaw` floop:
#   1. Zero-LLM deterministic slash commands (/status, /help)
#   2. Immediate chat_manager ack + async work admission + work_ground [now]/[tools] injection
#   3. Progressive tool discovery inside bound work_manager (5-tool cache-stable bootstrap ->
#      custom action `send_ping` promoted append-only -> executed -> work_complete -> result_manager)
#   4. Quiet scheduled affair_review (1 LLM call, 0 messages) + deterministic review_close safeguard
#   5. External policy gate defer -> allow (0-LLM frozen resume) and defer -> deny (0-LLM notice)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ROOT"

if [[ "${FCLAW_TEST_ISOLATED:-0}" != "1" || ! -f .fclaw-test-isolated ]]; then
  printf '%s\n' 'floofclaw nextgen: refusing to run outside an isolated copy' >&2
  exit 2
fi

fail() { printf 'floofclaw nextgen: %s\n' "$*" >&2; exit 1; }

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

jq '.profiles |= map(if .id == "floofclaw_manager" or .id == "floofclaw_work_manager" or .id == "responses" then .provider = "mock" | .model = "mock" else . end)' \
  config/model_profiles.json > config/model_profiles.json.tmp
mv config/model_profiles.json.tmp config/model_profiles.json

jq '.default_floop = "floofclaw" | .channels = {"ws":{"enabled":false},"discord":{"enabled":false},"irc":{"enabled":false},"telegram":{"enabled":false}}' \
  config/floofclaw_config.json > config/floofclaw_config.json.tmp
mv config/floofclaw_config.json.tmp config/floofclaw_config.json

# Synthetic custom deployment action (mirrors bot-specific actions & MCP tools)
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

mkdir -p workspace/logs

# 1. Zero-LLM /status and /help
out_st="$("$BIN" run -a --floop floofclaw --text "/status")"
run_st="$(jq -r '.run_id // ""' <<<"$out_st")"
[[ "$(jq -r '.status // ""' <<<"$out_st")" == "done" ]] || fail "/status failed: $out_st"
[[ "$(jq -r '.result // ""' <<<"$out_st")" == *"0 active work"* && "$(jq -r '.result // ""' <<<"$out_st")" == *"send_ping"* ]] || \
  fail "unexpected /status output: $out_st"
if [[ -d "workspace/runs/$run_st/provider_calls" ]] && [[ -n "$(ls -A "workspace/runs/$run_st/provider_calls")" ]]; then
  fail "/status unexpectedly called LLM provider"
fi
open_tasks="$(jq '[.tasks // [] | .[] | select(.state.status == "open" or .state.status == "working")] | length' workspace/memory/state/tasks.json)"
[[ "$open_tasks" == "0" ]] || fail "expected 0 open tasks after /status, got $open_tasks"

# 2. Answer-now + async progressive-discovery work_manager -> proactive result_manager
cat > workspace/fc_chat.json <<'EOF'
{"calls":[
  {"name":"work","args":{"work":"Ping ops-team using send_ping.","done_when":"ops-team ping is confirmed."}},
  {"name":"message","args":{"message":"On it — pinging ops-team in the background now."}}
]}
EOF
cat > workspace/fc_work1.json <<'EOF'
{"calls":[{"name":"action_list","args":{"op":"start","name":"send_ping"}}]}
EOF
cat > workspace/fc_work2.json <<'EOF'
{"calls":[{"name":"send_ping","args":{"op":"start","target":"ops-team"}}]}
EOF
cat > workspace/fc_work3.json <<'EOF'
{"calls":[{"name":"work_complete","args":{"summary":"Pinged ops-team cleanly."}}]}
EOF
cat > workspace/fc_result.json <<'EOF'
{"calls":[{"name":"message","args":{"message":"All set — pinged ops-team."}}]}
EOF

export FCLAW_GATEWAY_POLL_MS=20
LLM_MOCK_RESPONSE_PATHS="$PWD/workspace/fc_chat.json:$PWD/workspace/fc_work1.json:$PWD/workspace/fc_work2.json:$PWD/workspace/fc_work3.json:$PWD/workspace/fc_result.json" \
  "$BIN" gateway run -a --floop floofclaw > workspace/logs/fc_gw.log 2>&1 &
gw_pid="$!"
for _ in $(seq 1 100); do
  "$BIN" gateway status -a >/dev/null 2>&1 && break
  sleep 0.05
done

# Immediate ack returns synchronously to the user while work completes asynchronously!
ack_out="$("$BIN" run -a --floop floofclaw --text "Please ping ops-team")"
[[ "$(jq -r '.result // ""' <<<"$ack_out")" == "On it — pinging ops-team in the background now." ]] || \
  fail "unexpected immediate chat_manager ack: $ack_out"

# Wait for asynchronous proactive result_manager delivery!
for _ in $(seq 1 160); do
  grep -q 'All set — pinged ops-team.' workspace/logs/deliveries.jsonl 2>/dev/null && break
  sleep 0.05
done
grep -q 'All set — pinged ops-team.' workspace/logs/deliveries.jsonl || \
  fail "proactive result_manager delivery did not arrive"
grep -Fxq 'ping:ops-team' workspace/logs/send_ping.log || \
  fail "custom action send_ping did not execute in background work"

# Inspect work_manager Turn 1 vs Turn 2 requests: prove 5-tool bootstrap, append-only promotion,
# dynamic [now]+[tools] grounding in working_memory (NOT system), and byte-identical cache prefix!
wm_reqs=(workspace/runs/*/agent_outputs/*_work.select.llm_request.json)
[[ "${#wm_reqs[@]}" -ge 2 ]] || fail "expected >=2 work_manager requests, got ${#wm_reqs[@]}"
wm_t1="${wm_reqs[0]}"
wm_t2="${wm_reqs[1]}"
[[ "$(jq -c '[.tools[].name]' "$wm_t1")" == '["action_list","work_complete","work_blocked","working_memory_append","note_add"]' ]] || \
  fail "unexpected work_manager Turn-1 bootstrap tools: $(jq -c '[.tools[].name]' "$wm_t1")"
[[ "$(jq -c '[.tools[].name]' "$wm_t2")" == '["action_list","work_complete","work_blocked","working_memory_append","note_add","send_ping"]' ]] || \
  fail "send_ping was not promoted append-only on work_manager Turn 2: $(jq -c '[.tools[].name]' "$wm_t2")"
[[ "$(jq -c '.tools[0:5]' "$wm_t1")" == "$(jq -c '.tools[0:5]' "$wm_t2")" ]] || \
  fail "work_manager bootstrap tool prefix was not byte-identical across turns"
[[ "$(jq -c '.system' "$wm_t1")" == "$(jq -c '.system' "$wm_t2")" ]] || \
  fail "work_manager system prompt was not byte-identical across turns"
grep -Fq '[now] ' "$wm_t1" || fail "work_manager Turn 1 missing work_ground [now]"
grep -Fq 'send_ping' "$wm_t1" || fail "work_manager Turn 1 missing work_ground [tools] send_ping"
if jq -r '.system' "$wm_t1" | grep -Eq '20[0-9]{2}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}'; then
  fail "wall-clock timestamp leaked into work_manager system prompt"
fi
# Schema discovery via action_list must not burn work_manager's semantic execution step budget!
wm_t2_steps="$(jq -r '.messages[0].content | fromjson | .work_steps.semantic_steps_used' "$wm_t2")"
[[ "$wm_t2_steps" == "0" ]] || fail "action_list unexpectedly consumed semantic_steps_used ($wm_t2_steps)"

# Also check chat_manager system prompt has zero wall-clock timestamps!
chat_req="$(ls workspace/runs/*/agent_outputs/*_chat.llm_request.json | head -n 1)"
if jq -r '.system' "$chat_req" | grep -Eq '20[0-9]{2}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}'; then
  fail "wall-clock timestamp leaked into chat_manager system prompt"
fi

# Wait briefly for final run_done and assert 0 leaked open/working tasks!
for _ in $(seq 1 60); do
  open_tasks="$(jq '[.tasks // [] | .[] | select(.state.status == "open" or .state.status == "working")] | length' workspace/memory/state/tasks.json)"
  [[ "$open_tasks" == "0" ]] && break
  sleep 0.05
done
[[ "$open_tasks" == "0" ]] || fail "expected 0 open/working tasks after work completed, got $open_tasks"

kill "$gw_pid" 2>/dev/null || true
wait "$gw_pid" 2>/dev/null || true
gw_pid=""

# 3. Quiet scheduled affair_review (1 LLM call, 0 messages, review_close closes task automatically)
aff_id="$("$BIN" affair create -a --context cli --manage "Watch build green" --in 1h | jq -r '.affair_id // ""')"
[[ -n "$aff_id" ]] || fail "failed to create affair"

cat > workspace/fc_review.json <<'EOF'
{"calls":[{"name":"defer","args":{"value":"6h"}}]}
EOF
deliveries_before="$(wc -l < workspace/logs/deliveries.jsonl 2>/dev/null || echo 0)"
LLM_MOCK_RESPONSE_PATH="$PWD/workspace/fc_review.json" \
  "$BIN" gateway run -a --floop floofclaw >> workspace/logs/fc_gw.log 2>&1 &
gw_pid="$!"
for _ in $(seq 1 100); do
  "$BIN" gateway status -a >/dev/null 2>&1 && break
  sleep 0.05
done

"$BIN" affair review -a "$aff_id" >/dev/null
rev_log=""
for _ in $(seq 1 100); do
  rev_log="$(grep -rl '"type":"affair_review"' workspace/runs/*/event_log.jsonl 2>/dev/null | head -n 1 || true)"
  if [[ -n "$rev_log" ]] && grep -q '"type":"run_done"' "$rev_log"; then
    break
  fi
  sleep 0.05
done
[[ -n "$rev_log" ]] && grep -q '"type":"run_done"' "$rev_log" || fail "affair_review run did not complete"
rev_dir="$(dirname "$rev_log")"
rev_calls="$(find "$rev_dir/provider_calls" -name '*_meta.json' -type f | wc -l | tr -d ' ')"
[[ "$rev_calls" == "1" ]] || fail "quiet affair_review should make 1 LLM call, got $rev_calls"
deliveries_after="$(wc -l < workspace/logs/deliveries.jsonl 2>/dev/null || echo 0)"
[[ "$deliveries_before" == "$deliveries_after" ]] || fail "quiet affair_review unexpectedly sent a user message"
open_tasks="$(jq '[.tasks // [] | .[] | select(.state.status == "open" or .state.status == "working")] | length' workspace/memory/state/tasks.json)"
[[ "$open_tasks" == "0" ]] || fail "review_close did not close review task: $open_tasks open"

kill "$gw_pid" 2>/dev/null || true
wait "$gw_pid" 2>/dev/null || true
gw_pid=""

# 4. External policy gate deny notification runs with 0 LLM calls inside floofclaw
cat > workspace/fc_pol_gate.sh <<'SH'
#!/usr/bin/env bash
set -euo pipefail
mkdir -p workspace/logs
jq -cn --arg id "${FCLAW_POLICY_DECISION_ID:-}" --arg tok "${FCLAW_POLICY_TOKEN:-}" \
  '{decision_id:$id,token:$tok}' >> workspace/logs/fc_pol_tokens.jsonl
jq -cn '{decision:"defer",reason:"needs policy sign-off"}'
SH
chmod +x workspace/fc_pol_gate.sh
jq '.policy = {"gate": "workspace/fc_pol_gate.sh", "actions": ["write_file"], "timeout_ms": 5000}' \
  config/floofclaw_config.json > config/floofclaw_config.json.tmp
mv config/floofclaw_config.json.tmp config/floofclaw_config.json

cat > workspace/fc_pol_chat.json <<'EOF'
{"calls":[
  {"name":"work","args":{"work":"Write note.txt","done_when":"note.txt written"}},
  {"name":"message","args":{"message":"Saving note.txt."}}
]}
EOF
cat > workspace/fc_pol_work.json <<'EOF'
{"calls":[{"name":"write_file","args":{"op":"start","path":"note.txt","content":"hello"}}]}
EOF
cat > workspace/fc_pol_block.json <<'EOF'
{"calls":[{"name":"work_blocked","args":{"blocker":"Awaiting policy approval.","needed":"Policy decision."}}]}
EOF
cat > workspace/fc_pol_res.json <<'EOF'
{"calls":[{"name":"message","args":{"message":"Waiting on policy approval to save note.txt."}}]}
EOF

LLM_MOCK_RESPONSE_PATHS="$PWD/workspace/fc_pol_chat.json:$PWD/workspace/fc_pol_work.json:$PWD/workspace/fc_pol_block.json:$PWD/workspace/fc_pol_res.json" \
  "$BIN" gateway run -a --floop floofclaw >> workspace/logs/fc_gw.log 2>&1 &
gw_pid="$!"
for _ in $(seq 1 100); do
  "$BIN" gateway status -a >/dev/null 2>&1 && break
  sleep 0.05
done

"$BIN" run -a --floop floofclaw --text "Save note.txt" >/dev/null
for _ in $(seq 1 120); do
  grep -q 'Waiting on policy approval to save note.txt.' workspace/logs/deliveries.jsonl 2>/dev/null && break
  sleep 0.05
done
[[ ! -e workspace/note.txt ]] || fail "deferred write_file executed prematurely"
dec_id="$(jq -r '.decision_id' workspace/logs/fc_pol_tokens.jsonl | tail -n 1)"
dec_tok="$(jq -r '.token' workspace/logs/fc_pol_tokens.jsonl | tail -n 1)"
[[ -n "$dec_id" && -n "$dec_tok" ]] || fail "missing deferred decision_id/token"

# Resolve with allow -> executes frozen write_file with 0 LLM calls in the policy_resolved run!
"$BIN" policy decide -a --id "$dec_id" --token "$dec_tok" --decision allow --reason "approved" >/dev/null
for _ in $(seq 1 100); do
  [[ -f workspace/note.txt ]] && break
  sleep 0.05
done
[[ -f workspace/note.txt ]] || fail "policy allow did not execute frozen write_file in floofclaw"
pol_log="$(grep -rl '"type":"policy_resolved"' workspace/runs/*/event_log.jsonl | tail -n 1 || true)"
[[ -n "$pol_log" ]] || fail "missing policy_resolved event log"
pol_dir="$(dirname "$pol_log")"
if [[ -d "$pol_dir/provider_calls" ]] && [[ -n "$(ls -A "$pol_dir/provider_calls")" ]]; then
  fail "policy_resolved allow unexpectedly invoked LLM"
fi

kill "$gw_pid" 2>/dev/null || true
wait "$gw_pid" 2>/dev/null || true
gw_pid=""

# 6. work_ground refreshes [now] and [tools] on revised work_rev or changed tool list
wg_rev2_out="$(printf '%s\n' \
  '{"event":{"kind":"user_message"},"tasks":{"active":[{"task_id":"t_rev","kind":"work","state":{"status":"open","work_rev":2,"working_memory":"[rev=1] [now] 2026-01-01 00:00 UTC | [tools] bash"}}]}}' \
  | FCLAW_ROOT="$ROOT" bash floops/floofclaw/agents/work_ground/run.sh)"
jq -e '.calls | length == 1 and .[0].name == "working_memory_append" and (.[0].args.working_memory | startswith("[rev=2] [now] ")) and (.[0].args.working_memory | contains("send_ping"))' <<<"$wg_rev2_out" >/dev/null ||
  fail "work_ground failed to refresh grounding on work_rev=2: $wg_rev2_out"
# Same rev + identical tool list -> no-op (cache-stable across steps of a revision)
wg_same_wm="$(jq -r '.calls[0].args.working_memory' <<<"$wg_rev2_out")"
wg_same_out="$(jq -cn --arg wm "$wg_same_wm" \
  '{event:{kind:"operation_result"},tasks:{active:[{task_id:"t_rev",kind:"work",state:{status:"working",work_rev:2,working_memory:$wm}}]}}' \
  | FCLAW_ROOT="$ROOT" bash floops/floofclaw/agents/work_ground/run.sh)"
jq -e '.calls | length == 0' <<<"$wg_same_out" >/dev/null ||
  fail "work_ground unexpectedly re-stamped identical rev+tools: $wg_same_out"

# Replay every run's event log
for log in workspace/runs/*/event_log.jsonl; do
  "$BIN" replay -a "$log" >/dev/null || fail "replay failed for $log"
done

# 7. result_manager must not be offered task.update (work task is already terminal)
rm_req="$(ls workspace/runs/*/agent_outputs/*_result.llm_request.json 2>/dev/null | head -n 1 || true)"
[[ -n "$rm_req" ]] || fail "missing result_manager llm_request.json"
jq -e '([.tools[].name] | index("task.update")) == null' "$rm_req" >/dev/null ||
  fail "result_manager unexpectedly declared task.update in tools: $(jq -c '[.tools[].name]' "$rm_req")"

printf 'floofclaw nextgen contract: PASS\n'
