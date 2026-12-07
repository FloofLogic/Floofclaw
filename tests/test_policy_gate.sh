#!/usr/bin/env bash
# End-to-end contract test for FloofClaw's generic 3-verdict policy gate
# (allow | deny | defer + fclaw policy decide/list + fail-closed guarantees).
set -euo pipefail

fail() {
  printf 'test_policy_gate: %s\n' "$1" >&2
  exit 1
}

command -v jq >/dev/null 2>&1 || fail 'jq is required'

gw_pid=""
cleanup() {
  if [ -n "$gw_pid" ]; then
    kill "$gw_pid" 2>/dev/null || true
    wait "$gw_pid" 2>/dev/null || true
  fi
}
trap cleanup EXIT

# Minimal one-pass test floop: LLM calls write_file or message on user_message;
# policy_resolved runs execute the frozen action without waking any LLM.
mkdir -p floops/policy_test/agents/actor
cat > floops/policy_test/loop.json <<'JSON'
{
  "version": 1,
  "name": "policy_test",
  "description": "Generic policy gate contract fixture",
  "one_pass": true,
  "serialize_contexts": true,
  "steps": [
    { "id": "actor", "type": "agent", "agent": "actor", "gate": "event_kind:user_message" },
    { "id": "dispatch", "type": "builtin", "builtin": "action_runner" }
  ]
}
JSON
cat > floops/policy_test/agents/actor/agent.json <<'JSON'
{
  "id": "actor",
  "executor": "llm",
  "model": { "ref": "responses" },
  "actions": ["write_file", "message"],
  "listen": ["event"]
}
JSON
printf '{{json}}\n' > floops/policy_test/agents/actor/prompt.md

export FCLAW_MODEL_PROFILES="$PWD/tests/fixtures/smoke/model_profiles_mock.json"

# 1. Fail-closed when policy.actions gates write_file with NO policy.gate configured.
cat > config/floofclaw_config.json <<'JSON'
{
  "bot_name": "PolicyTest",
  "default_floop": "policy_test",
  "force_disable": [],
  "policy": {
    "actions": ["write_file"]
  }
}
JSON
export LLM_MOCK_RESPONSE='{"calls":[{"name":"write_file","args":{"op":"start","path":"unconfigured.txt","content":"should not exist"}},{"name":"message","args":{"message":"tried write"}}]}'
./bin/fclaw run -a --floop policy_test --text "attempt unconfigured write" >/dev/null
[ ! -e workspace/unconfigured.txt ] || fail 'unconfigured policy gate allowed write_file to execute'
grep -Rq '"reason":"policy_unconfigured"' workspace/runs/*/event_log.jsonl || \
  fail 'missing policy_unconfigured rejection in event_log'

# 2. Fail-closed when policy gate returns malformed JSON or exits non-zero.
./bin/fclaw clear -a --yes >/dev/null
cat > workspace/broken_gate.sh <<'SH'
#!/usr/bin/env bash
printf 'not-valid-json\n'
SH
chmod +x workspace/broken_gate.sh
cat > config/floofclaw_config.json <<'JSON'
{
  "bot_name": "PolicyTest",
  "default_floop": "policy_test",
  "force_disable": [],
  "policy": {
    "gate": "workspace/broken_gate.sh",
    "actions": ["write_file"],
    "timeout_ms": 3000
  }
}
JSON
export LLM_MOCK_RESPONSE='{"calls":[{"name":"write_file","args":{"op":"start","path":"broken.txt","content":"nope"}},{"name":"message","args":{"message":"done"}}]}'
./bin/fclaw run -a --floop policy_test --text "attempt broken gate" >/dev/null
[ ! -e workspace/broken.txt ] || fail 'broken policy gate allowed write_file to execute'
grep -Rq '"reason":"policy_gate_error"' workspace/runs/*/event_log.jsonl || \
  fail 'missing policy_gate_error rejection'

# 3. Full 3-verdict policy gate (allow | deny | defer + external callback).
./bin/fclaw clear -a --yes >/dev/null
cat > workspace/test_gate.sh <<'SH'
#!/usr/bin/env bash
set -euo pipefail
input="$(cat)"
path="$(jq -r '.args.path // ""' <<<"$input")"
case "$path" in
  allowed.txt)
    jq -cn '{decision:"allow",reason:"pre-approved safe path"}'
    ;;
  denied.txt)
    jq -cn '{decision:"deny",reason:"path blocked by policy"}'
    ;;
  deferred_*.txt)
    mkdir -p workspace/logs
    jq -cn --arg id "${FCLAW_POLICY_DECISION_ID:-}" --arg tok "${FCLAW_POLICY_TOKEN:-}" \
      --arg path "$path" '{decision_id:$id,token:$tok,path:$path}' >> workspace/logs/test_gate_tokens.jsonl
    jq -cn --arg p "$path" '{decision:"defer",reason:("awaiting sign-off for " + $p)}'
    ;;
  *)
    jq -cn '{decision:"deny",reason:"default deny"}'
    ;;
esac
SH
chmod +x workspace/test_gate.sh

cat > config/floofclaw_config.json <<'JSON'
{
  "bot_name": "PolicyTest",
  "default_floop": "policy_test",
  "force_disable": [],
  "channels": {
    "ws": { "enabled": false },
    "discord": { "enabled": false },
    "irc": { "enabled": false },
    "telegram": { "enabled": false }
  },
  "policy": {
    "gate": "workspace/test_gate.sh",
    "actions": ["write_file"],
    "timeout_ms": 5000
  }
}
JSON
export FCLAW_GATEWAY_POLL_MS=20

# 3a. Pre-approved allow executes immediately in the same run (1 LLM call total).
export LLM_MOCK_RESPONSE='{"calls":[{"name":"write_file","args":{"op":"start","path":"allowed.txt","content":"allowed-ok"}},{"name":"message","args":{"message":"allow ok"}}]}'
./bin/fclaw run -a --floop policy_test --text "write allowed" >/dev/null
[ -f workspace/allowed.txt ] || fail 'allow verdict did not execute write_file'
grep -q 'allowed-ok' workspace/allowed.txt || fail 'allowed.txt content mismatch'
grep -Rq '"type":"policy_decision".*"decision":"allow"' workspace/runs/*/event_log.jsonl || \
  fail 'missing policy_decision allow event'

# 3b. Hard deny rejects immediately without executing write_file.
export LLM_MOCK_RESPONSE='{"calls":[{"name":"write_file","args":{"op":"start","path":"denied.txt","content":"never"}},{"name":"message","args":{"message":"deny ok"}}]}'
./bin/fclaw run -a --floop policy_test --text "write denied" >/dev/null
[ ! -e workspace/denied.txt ] || fail 'deny verdict executed write_file'
grep -Rq '"reason":"policy_denied"' workspace/runs/*/event_log.jsonl || \
  fail 'missing policy_denied rejection'

# 3c. Defer freezes exact call; generic callback resumes frozen call with 0 extra LLM calls.
export LLM_MOCK_RESPONSE='{"calls":[{"name":"write_file","args":{"op":"start","path":"deferred_allow.txt","content":"frozen-payload-42"}},{"name":"message","args":{"message":"deferred allow"}}]}'
./bin/fclaw run -a --floop policy_test --text "write deferred allow" >/dev/null
[ ! -e workspace/deferred_allow.txt ] || fail 'defer verdict executed write_file prematurely'
grep -Rq '"reason":"policy_deferred"' workspace/runs/*/event_log.jsonl || \
  fail 'missing policy_deferred rejection'

# Verify token was handed to gate env, persisted only in mode-0600 store, and never leaked into runs/ or policy list!
[ -s workspace/logs/test_gate_tokens.jsonl ] || fail 'gate did not receive FCLAW_POLICY_DECISION_ID/TOKEN'
dec_id="$(jq -r 'select(.path=="deferred_allow.txt") | .decision_id' workspace/logs/test_gate_tokens.jsonl)"
dec_tok="$(jq -r 'select(.path=="deferred_allow.txt") | .token' workspace/logs/test_gate_tokens.jsonl)"
[ -n "$dec_id" ] && [ -n "$dec_tok" ] || fail 'empty decision_id or token'
if grep -RFq "$dec_tok" workspace/runs; then
  fail 'secret policy token leaked into workspace/runs artifacts'
fi
list_json="$(./bin/fclaw policy list -a)"
jq -e --arg id "$dec_id" '.pending | any(.decision_id == $id and .status == "pending")' <<<"$list_json" >/dev/null || \
  fail 'fclaw policy list -a did not show pending decision'
if grep -Fq "$dec_tok" <<<"$list_json"; then
  fail 'fclaw policy list exposed secret policy token'
fi
./bin/fclaw policy list -h | grep -Fq "$dec_id" || fail 'fclaw policy list -h omitted decision_id'

# Reserved policy_* bus types cannot be forged via `fclaw bus publish`.
if ./bin/fclaw bus publish -a --channel policy --type policy_decision_claim --payload '{}' >/dev/null 2>&1; then
  fail 'fclaw bus publish accepted reserved policy_decision_claim type'
fi

# Start gateway to drive async policy_decision_claim intake.
mkdir -p workspace/logs
./bin/fclaw gateway run -a --floop policy_test > workspace/logs/policy_gw.log 2>&1 &
gw_pid="$!"
for _ in $(seq 1 100); do
  ./bin/fclaw gateway status -a >/dev/null 2>&1 && break
  sleep 0.05
done

# Count provider calls BEFORE resuming so we prove 0 extra LLM turns on resume!
calls_before="$(find workspace/runs -path '*/provider_calls/*_meta.json' -type f | wc -l | tr -d ' ')"

# Wrong token MUST be rejected without creating deferred_allow.txt.
./bin/fclaw policy decide -a --id "$dec_id" --token "deadbeef" --decision allow --reason "forged" >/dev/null
for _ in $(seq 1 60); do
  if [ -f workspace/logs/rejected_events.jsonl ] && grep -q 'policy_token_mismatch' workspace/logs/rejected_events.jsonl; then
    break
  fi
  sleep 0.05
done
grep -q 'policy_token_mismatch' workspace/logs/rejected_events.jsonl || \
  fail 'wrong policy token was not rejected with policy_token_mismatch'
[ ! -e workspace/deferred_allow.txt ] || fail 'wrong policy token executed deferred action'

# Valid callback resumes the EXACT frozen action with 0 extra LLM calls!
./bin/fclaw policy decide -a --id "$dec_id" --token "$dec_tok" --decision allow --reason "approved by external service" | \
  jq -e --arg id "$dec_id" '.ok == true and .decision_id == $id and .decision == "allow"' >/dev/null || \
  fail 'fclaw policy decide -a output mismatch'
for _ in $(seq 1 100); do
  [ -f workspace/deferred_allow.txt ] && break
  sleep 0.05
done
[ -f workspace/deferred_allow.txt ] || fail 'valid policy decide allow did not execute frozen write_file'
grep -q 'frozen-payload-42' workspace/deferred_allow.txt || fail 'frozen file content mismatch'

calls_after="$(find workspace/runs -path '*/provider_calls/*_meta.json' -type f | wc -l | tr -d ' ')"
[ "$calls_before" = "$calls_after" ] || \
  fail "resumed frozen action triggered unexpected LLM calls ($calls_before -> $calls_after)"

# Wait for token burn & verify one-shot replay protection!
for _ in $(seq 1 60); do
  ./bin/fclaw policy list -a | jq -e '.pending | length == 0' >/dev/null && break
  sleep 0.05
done
if grep -Fq "$dec_tok" workspace/memory/state/policy_pending.json; then
  fail 'resolved policy token was not burned from policy_pending.json'
fi
./bin/fclaw policy decide -a --id "$dec_id" --token "$dec_tok" --decision allow >/dev/null
for _ in $(seq 1 60); do
  grep -q 'policy_decision_already_resolved' workspace/logs/rejected_events.jsonl && break
  sleep 0.05
done
grep -q 'policy_decision_already_resolved' workspace/logs/rejected_events.jsonl || \
  fail 'replayed policy decide was not rejected as already resolved'

# Stop gateway, trigger a second deferred call, and resolve it with DENY.
kill "$gw_pid" 2>/dev/null || true
wait "$gw_pid" 2>/dev/null || true
gw_pid=""

export LLM_MOCK_RESPONSE='{"calls":[{"name":"write_file","args":{"op":"start","path":"deferred_deny.txt","content":"must-not-write"}},{"name":"message","args":{"message":"deferred deny"}}]}'
./bin/fclaw run -a --floop policy_test --text "write deferred deny" >/dev/null
deny_id="$(jq -r 'select(.path=="deferred_deny.txt") | .decision_id' workspace/logs/test_gate_tokens.jsonl)"
deny_tok="$(jq -r 'select(.path=="deferred_deny.txt") | .token' workspace/logs/test_gate_tokens.jsonl)"
[ -n "$deny_id" ] && [ -n "$deny_tok" ] || fail 'missing second deferred decision_id/token'

# Publish deny while gateway is stopped (proves offline bus durability!), then start gateway.
./bin/fclaw policy decide -h --id "$deny_id" --token "$deny_tok" --decision deny --reason "rejected by service" | \
  grep -Fq "$deny_id" || fail 'fclaw policy decide -h did not report decision_id'
./bin/fclaw gateway run -a --floop policy_test >> workspace/logs/policy_gw.log 2>&1 &
gw_pid="$!"
for _ in $(seq 1 100); do
  ./bin/fclaw policy list -a --all | jq -e --arg id "$deny_id" '.pending | any(.decision_id == $id and .status == "denied")' >/dev/null 2>&1 && break
  sleep 0.05
done
./bin/fclaw policy list -a --all | jq -e --arg id "$deny_id" '.pending | any(.decision_id == $id and .status == "denied")' >/dev/null || \
  fail 'offline deferred deny decision was not resolved on gateway start'
[ ! -e workspace/deferred_deny.txt ] || fail 'denied deferred action unexpectedly created file'

# 4. Reference actions/common/_policy/rules_gate.sh direct contract check.
printf '{"action":"bash","args":{"command":"git status"}}\n' | \
  bash actions/common/_policy/rules_gate.sh | jq -e '.decision == "allow"' >/dev/null || \
  fail 'rules_gate.sh did not pre-approve git status'
printf '{"action":"bash","args":{"command":"rm -rf /"}}\n' | \
  bash actions/common/_policy/rules_gate.sh | jq -e '.decision == "deny"' >/dev/null || \
  fail 'rules_gate.sh did not deny rm -rf /'
FCLAW_POLICY_DECISION_ID=pol_ref_1 FCLAW_POLICY_TOKEN=tok_ref_1 FCLAW_POLICY_QUEUE=workspace/logs/ref_queue.jsonl \
  bash actions/common/_policy/rules_gate.sh <<<'{"action":"bash","args":{"command":"make deploy"}}' | \
  jq -e '.decision == "defer"' >/dev/null || \
  fail 'rules_gate.sh did not defer make deploy'
grep -q 'pol_ref_1' workspace/logs/ref_queue.jsonl || fail 'rules_gate.sh did not enqueue deferred item'

printf 'policy gate test passed\n'
