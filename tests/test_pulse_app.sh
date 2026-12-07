#!/usr/bin/env bash
# Contract test for the standalone filesystem-reading Pulse reference app.
# Proves app/pulse/generate.py builds schema_version=1 Pulse JSON directly from
# workspace/ without invoking bin/fclaw, preserves warnings and truncation
# limits, and stays compatible with app/pulse/app.js.
set -euo pipefail

fail() {
  printf 'test_pulse_app: %s\n' "$1" >&2
  exit 1
}

command -v jq >/dev/null 2>&1 || fail 'jq is required'

mkdir -p workspace/memory/state workspace/logs workspace/runs/run_001

cat > workspace/memory/state/affairs.json <<'JSON'
{"affairs":[{"affair_id":"aff_1","context_id":"chat:tests","status":"active","manage":"watch it","next_review_at_ms":0,"created_ms":10,"notes":[{"text":"note one"}]}]}
JSON

cat > workspace/memory/state/tasks.json <<'JSON'
{"tasks":[{"task_id":"task_1","kind":"work","input":null,"state":{"status":"open","work":"do it","done_when":"done","work_rev":2,"external":null,"updated_ms":20}}]}
JSON

printf '{"task_id":"task_0","state":{"status":"completed"}}\n' > workspace/memory/state/tasks_archive.jsonl

cat > workspace/memory/state/operations.json <<'JSON'
{"operations":[{"handle":"op_1","action":"fixture","task_id":"task_1","status":"running","work_rev":2,"deadline_ms":0}]}
JSON

cat > workspace/logs/bus.jsonl <<'JSONL'
{"event_id":"bus_1","ts":"2023-11-14T22:13:19Z","channel":"tests","type":"user_message","payload":{"text":"hello","ref":{"nick":"tester"}}}
JSONL

cat > workspace/logs/deliveries.jsonl <<'JSONL'
{"run_id":"run_001","request_id":"req_1","delivery":{"origin_event_id":"bus_1","text":"world"}}
JSONL

cat > workspace/runs/run_001/event_log.jsonl <<'JSONL'
{"event_id":"evt_1","ts":"2023-11-14T22:13:19Z","type":"user_message","payload":{}}
{"event_id":"evt_2","ts":"2023-11-14T22:13:20Z","type":"action_request","payload":{"action":"message"}}
{"event_id":"evt_3","ts":"2023-11-14T22:13:21Z","type":"run_done","payload":{}}
JSONL

out_full="workspace/pulse_full.json"
out_small="workspace/pulse_small.json"

python3 app/pulse/generate.py --repo-root . --now-ms 1700000000000 \
  --messages 40 --runs 25 --out "$out_full" >/dev/null

jq -e '
  .schema_version == 1 and
  .now_ms == 1700000000000 and
  .gateway.running == false and
  (.affairs | length == 1) and
  .affairs[0].affair_id == "aff_1" and
  .affairs[0].dormant == true and
  .affairs[0].notes == ["note one"] and
  (.tasks | length == 1) and
  .tasks[0].task_id == "task_1" and
  .tasks_archived == 1 and
  (.operations | length == 1) and
  .operations[0].handle == "op_1" and
  (.messages | length == 2) and
  .messages[0].text == "hello" and
  .messages[1].text == "world" and
  (.runs | length == 1) and
  .runs[0].outcome == "run_done" and
  .runs[0].actions == ["message"] and
  (.warnings | any(contains("dormant"))) and
  (.warnings | any(contains("no completion deadline"))) and
  .limits.messages == 40 and
  .limits.runs == 25 and
  .limits.truncated.any == false
' "$out_full" >/dev/null || fail 'full standalone pulse snapshot did not match schema_version 1 contract'

python3 app/pulse/generate.py --repo-root . --now-ms 1700000000000 \
  --messages 1 --runs 0 --out - > "$out_small"

jq -e '
  .schema_version == 1 and
  (.messages | length == 1) and
  (.runs | length == 0) and
  .limits.messages == 1 and
  .limits.runs == 0 and
  .limits.truncated.any == true and
  .limits.truncated.messages == true and
  .limits.truncated.runs == true
' "$out_small" >/dev/null || fail 'bounded standalone pulse stdout snapshot did not report deterministic truncation'

if command -v node >/dev/null 2>&1; then
  node --check app/pulse/app.js
fi

printf 'pulse app standalone test passed\n'
