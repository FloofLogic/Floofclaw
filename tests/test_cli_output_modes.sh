#!/usr/bin/env bash
set -euo pipefail

fail() {
  printf 'cli output mode test: %s\n' "$1" >&2
  exit 1
}

assert_agent_text() {
  local label="$1" text="$2" line
  [ -n "$text" ] || fail "$label returned no agent output"
  [[ "$text" != *$'\033['* ]] || fail "$label leaked color into agent output"
  while IFS= read -r line; do
    [ -z "$line" ] && continue
    case "$line" in
      \{*\}|\[*\]) ;;
      *) fail "$label returned a non-JSON line: $line" ;;
    esac
  done <<< "$text"
}

assert_agent() {
  local label="$1"
  shift
  local text
  text="$("$@")" || fail "$label failed"
  assert_agent_text "$label" "$text"
  printf '%s' "$text"
}

assert_agent_failure() {
  local label="$1"
  shift
  local text rc=0
  text="$("$@")" || rc=$?
  [ "$rc" -ne 0 ] || fail "$label unexpectedly succeeded"
  assert_agent_text "$label" "$text"
}

assert_human() {
  local label="$1"
  shift
  local text
  text="$("$@" 2>&1)" || fail "$label failed"
  [[ "$text" == *$'\033['* ]] || fail "$label omitted human color"
}

assert_human_failure() {
  local label="$1"
  shift
  local text rc=0
  text="$("$@" 2>&1)" || rc=$?
  [ "$rc" -ne 0 ] || fail "$label unexpectedly succeeded"
  [[ "$text" == *$'\033['* ]] || fail "$label omitted human color"
}

assert_rejected() {
  local label="$1"
  shift
  local rc=0
  "$@" >/dev/null 2>&1 || rc=$?
  [ "$rc" -ne 0 ] || fail "$label was not rejected"
}

mkdir -p workspace

seed_open_task() {
  mkdir -p workspace/memory/state
  printf '%s\n' \
    '{"tasks":[{"task_id":"task_cli_mode_001","context_id":"chat:cli:mode","kind":"work","input":null,"created_event_id":"evt_cli_mode_001","created_ms":1,"state":{"status":"open","work":"verify task output","done_when":"the command is covered","work_rev":1,"working_memory":"","artifacts":[],"external":null,"updated_ms":1}}]}' \
    > workspace/memory/state/tasks.json
}

assert_agent "actions default" ./bin/fclaw actions >/dev/null
assert_agent "actions -a" ./bin/fclaw actions -a >/dev/null
assert_agent "adapters default" ./bin/fclaw adapters >/dev/null
assert_agent "adapters -a" ./bin/fclaw adapters -a >/dev/null
assert_agent "floops default" ./bin/fclaw floops >/dev/null
assert_agent "floops -a" ./bin/fclaw floops -a >/dev/null
assert_agent "action list default" ./bin/fclaw action list >/dev/null
assert_agent "action list -a" ./bin/fclaw action list -a >/dev/null
assert_agent "setup default" ./bin/fclaw setup >/dev/null
assert_agent "setup -a" ./bin/fclaw setup -a >/dev/null
assert_agent "version default" ./bin/fclaw --version >/dev/null
assert_agent "version -a" ./bin/fclaw --version -a >/dev/null
assert_agent "empty affair list default" ./bin/fclaw affair list >/dev/null
assert_agent_failure "stopped gateway status default" ./bin/fclaw gateway status
assert_agent_failure "stopped gateway status -a" ./bin/fclaw gateway status -a
assert_agent_failure "operation complete missing capability default" \
  ./bin/fclaw operation complete --status succeeded
assert_agent_failure "operation complete missing capability -a" \
  ./bin/fclaw operation complete -a --status succeeded
assert_agent_failure "operation complete unknown flag -a" \
  ./bin/fclaw operation complete -a --nonsense
assert_agent "policy list default" ./bin/fclaw policy list >/dev/null
assert_agent "policy list -a" ./bin/fclaw policy list -a >/dev/null
assert_human "policy list -h" ./bin/fclaw policy list -h >/dev/null
assert_agent_failure "policy decide missing capability default" \
  ./bin/fclaw policy decide --decision allow
assert_agent_failure "policy decide missing capability -a" \
  ./bin/fclaw policy decide -a --decision allow
assert_rejected "policy list mode conflict" \
  ./bin/fclaw policy list -a -h
assert_rejected "policy decide mode conflict" \
  ./bin/fclaw policy decide -a -h --decision allow

run_json="$(assert_agent "run default" ./bin/fclaw run --text hello)"
run_id="$(printf '%s\n' "$run_json" |
  sed -n 's/^{"run_id":"\([^"]*\)".*/\1/p')"
[ -n "$run_id" ] || fail "run default omitted run_id"
assert_agent "run -a" ./bin/fclaw run -a --text hello >/dev/null
assert_agent "view default" ./bin/fclaw view "$run_id" >/dev/null
assert_agent "view -a" ./bin/fclaw view -a "$run_id" >/dev/null
assert_agent "replay default" ./bin/fclaw replay \
  "workspace/runs/$run_id/event_log.jsonl" >/dev/null
assert_agent "replay -a" ./bin/fclaw replay -a \
  "workspace/runs/$run_id/event_log.jsonl" >/dev/null
assert_agent "usage default" ./bin/fclaw usage >/dev/null
assert_agent "usage -a" ./bin/fclaw usage -a >/dev/null

assert_agent "auth set default" ./bin/fclaw auth set openai_key fixture >/dev/null
auth_json="$(assert_agent "auth get default" ./bin/fclaw auth get openai_key)"
[[ "$auth_json" == *'"value":"fixture"'* ]] || fail "auth get omitted value"
assert_agent "auth get -a" ./bin/fclaw auth get -a openai_key >/dev/null
assert_agent "auth header default" ./bin/fclaw auth header openai_key >/dev/null
assert_agent "auth delete default" ./bin/fclaw auth delete openai_key >/dev/null

publish_json="$(assert_agent "bus publish default" ./bin/fclaw bus publish --text mode-test)"
[[ "$publish_json" == *'"event_id":'* ]] || fail "bus publish omitted event_id"
assert_agent "bus log default" ./bin/fclaw bus log -n 1 >/dev/null
assert_agent "bus log -a" ./bin/fclaw bus log -a -n 1 >/dev/null
assert_agent "bus reserve default" ./bin/fclaw bus reserve >/dev/null
assert_agent "bus reserve -a" ./bin/fclaw bus reserve -a >/dev/null
typed_json="$(assert_agent "bus publish --type default" ./bin/fclaw bus publish \
  --type mode_test_kind --channel mode_test --context-id mode \
  --payload '{"probe":true}')"
[[ "$typed_json" == *'"type":"mode_test_kind"'* ]] ||
  fail "typed bus publish omitted type"
assert_agent_failure "bus publish reserved type" \
  ./bin/fclaw bus publish -a --type work_forged --payload '{}'
assert_agent_failure "bus publish non-object payload" \
  ./bin/fclaw bus publish -a --type mode_test_kind --payload '[]'
assert_human "bus publish --type -h" ./bin/fclaw bus publish -h \
  --type mode_test_kind --channel mode_test --payload '{"probe":true}'
assert_human "bus reserve -h" ./bin/fclaw bus reserve -h
assert_human_failure "bus publish reserved type -h" \
  ./bin/fclaw bus publish -h --type work_forged --payload '{}'

affair_json="$(assert_agent "affair create default" ./bin/fclaw affair create \
  --context cli-mode --manage verify-output)"
affair_id="$(printf '%s\n' "$affair_json" |
  sed -n 's/^{"affair_id":"\([^"]*\)".*/\1/p')"
[ -n "$affair_id" ] || fail "affair create omitted affair_id"
assert_agent "affair list default" ./bin/fclaw affair list >/dev/null
assert_agent "affair list -a" ./bin/fclaw affair list -a >/dev/null
assert_agent "affair pause default" ./bin/fclaw affair pause "$affair_id" >/dev/null
assert_agent "affair resume default" ./bin/fclaw affair resume "$affair_id" >/dev/null
assert_agent "affair schedule default" ./bin/fclaw affair schedule \
  "$affair_id" --in 1m >/dev/null
assert_agent "affair review default" ./bin/fclaw affair review "$affair_id" >/dev/null
assert_agent "affair close default" ./bin/fclaw affair close "$affair_id" >/dev/null

seed_open_task
task_json="$(assert_agent "task cancel default" \
  ./bin/fclaw task cancel task_cli_mode_001)"
[[ "$task_json" == *'"command":"task.cancel"'* ]] ||
  fail "task cancel omitted command"
[[ "$task_json" == *'"status":"canceled"'* ]] ||
  fail "task cancel omitted status"
seed_open_task
assert_agent "task cancel -a" \
  ./bin/fclaw task cancel -a task_cli_mode_001 >/dev/null
seed_open_task
assert_human "task cancel -h" \
  ./bin/fclaw task cancel -h task_cli_mode_001
assert_agent_failure "task cancel terminal task" \
  ./bin/fclaw task cancel task_cli_mode_001
assert_agent_failure "task cancel missing task" \
  ./bin/fclaw task cancel -a task_missing_mode
assert_agent_failure "task cancel conflicting output modes" \
  ./bin/fclaw task cancel -a -h task_cli_mode_001

assert_agent "action auth default" ./bin/fclaw action auth \
  --name gcal -- client list >/dev/null
assert_agent "action auth -a" ./bin/fclaw action auth -a \
  --name gcal -- client list >/dev/null

./bin/fclaw -i -a </dev/null || fail "embedded -i rejected -a"
./bin/fclaw -i -h </dev/null || fail "embedded -i rejected -h"
./bin/fclaw channel cli -a </dev/null || fail "channel cli rejected -a"
./bin/fclaw channel ws -a </dev/null || fail "channel ws rejected -a"
./bin/fclaw channel irc -a </dev/null || fail "channel irc rejected -a"
./bin/fclaw channel ws -h </dev/null || fail "channel ws rejected -h"
./bin/fclaw channel irc -h </dev/null || fail "channel irc rejected -h"
assert_agent_failure "invalid --root -a" ./bin/fclaw --root /nonexistent-fclaw-root run -a --text hi
assert_agent_failure "invalid --dir -a" ./bin/fclaw --dir /nonexistent-fclaw-dir run -a --text hi

assert_human_failure "top-level -h" ./bin/fclaw -h
assert_human "run -h" ./bin/fclaw run -h --text hello
stream_h="$(FCLAW_MOCK_STREAM_CHUNK_BYTES=4 FCLAW_MOCK_STREAM_DELAY_MS=5 ./bin/fclaw run -h --text hello)" ||
  fail "streamed run -h failed"
[[ "$stream_h" == *$'\033['* ]] || fail "streamed run -h omitted ANSI styling"
stream_hits="$(printf '%s\n' "$stream_h" | grep -c 'FloofClaw is running locally' || true)"
[[ "$stream_hits" -eq 1 ]] ||
  fail "streamed run -h printed reply $stream_hits times instead of once: $stream_h"
stream_a="$(FCLAW_MOCK_STREAM_CHUNK_BYTES=4 FCLAW_MOCK_STREAM_DELAY_MS=5 ./bin/fclaw run -a --text hello)" ||
  fail "streamed run -a failed"
[[ "$stream_a" != *$'\033['* ]] || fail "streamed run -a leaked ANSI bytes"
jq -e '.status == "done" and (.result | contains("FloofClaw is running locally"))' >/dev/null <<<"$stream_a" ||
  fail "streamed run -a emitted non-JSON or corrupted stdout: $stream_a"
stream_ih="$(printf 'hello\n' | FCLAW_MOCK_STREAM_CHUNK_BYTES=4 FCLAW_MOCK_STREAM_DELAY_MS=5 ./bin/fclaw -i -h)" ||
  fail "streamed embedded -i -h failed"
stream_ih_hits="$(printf '%s\n' "$stream_ih" | grep -c 'FloofClaw is running locally' || true)"
[[ "$stream_ih_hits" -eq 1 ]] ||
  fail "streamed embedded -i -h printed reply $stream_ih_hits times instead of once: $stream_ih"
stream_ia="$(printf 'hello\n' | FCLAW_MOCK_STREAM_CHUNK_BYTES=4 FCLAW_MOCK_STREAM_DELAY_MS=5 ./bin/fclaw -i -a)" ||
  fail "streamed embedded -i -a failed"
jq -e '.channel == "cli" and .status == "done"' >/dev/null <<<"$stream_ia" ||
  fail "streamed embedded -i -a emitted bad JSONL: $stream_ia"
assert_human "view -h" ./bin/fclaw view -h "$run_id"
assert_human "replay -h" ./bin/fclaw replay -h \
  "workspace/runs/$run_id/event_log.jsonl"
assert_human "usage -h" ./bin/fclaw usage -h
assert_human "actions -h" ./bin/fclaw actions -h
assert_human "adapters -h" ./bin/fclaw adapters -h
assert_human "floops -h" ./bin/fclaw floops -h
assert_human "action list -h" ./bin/fclaw action list -h
assert_human "action auth -h" ./bin/fclaw action auth -h \
  --name gcal -- client list
assert_human "setup -h" ./bin/fclaw setup -h
assert_human "version -h" ./bin/fclaw --version -h
assert_human "affair list -h" ./bin/fclaw affair list -h
assert_human "bus log -h" ./bin/fclaw bus log -h -n 1
assert_human_failure "gateway status -h" ./bin/fclaw gateway status -h

assert_agent_failure "conflicting output modes" ./bin/fclaw setup -a -h
assert_rejected "legacy view -c" ./bin/fclaw view -c "$run_id"
assert_rejected "legacy usage -c" ./bin/fclaw usage -c
assert_rejected "legacy cacheview -c" ./bin/fclaw cacheview -c --agent missing
assert_rejected "legacy gateway --json" ./bin/fclaw gateway status --json

assert_human "clear -h" ./bin/fclaw clear -h --yes
assert_agent "clear -a" ./bin/fclaw clear -a --yes >/dev/null

printf 'cli output mode test passed\n'
