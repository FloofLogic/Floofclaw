#!/usr/bin/env bash
# Contract test for mixed deterministic + AI floops (`watchdog` and `coder`),
# composable `&` / `no_message_delivered` gates, zero-LLM fast paths,
# progressive tool discovery prefix stability, and `--dir` project confinement.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ROOT"

if [[ "${FCLAW_TEST_ISOLATED:-0}" != "1" || ! -f .fclaw-test-isolated ]]; then
  printf '%s\n' 'mixed floops: refusing to run outside an isolated copy' >&2
  exit 2
fi

fail() { printf 'mixed floops: %s\n' "$*" >&2; exit 1; }

BIN="$ROOT/bin/fclaw"
[[ -x "$BIN" ]] || fail "missing $BIN"
command -v jq >/dev/null 2>&1 || fail "jq is required"
command -v git >/dev/null 2>&1 || fail "git is required"

# Point LLM profiles used by coder/watchdog to the offline mock provider inside
# this disposable isolated copy only.
jq '.profiles |= map(if .id == "responses" or .id == "default_gemini_flash" then .provider = "mock" | .model = "mock" else . end)' \
  config/model_profiles.json > config/model_profiles.json.tmp
mv config/model_profiles.json.tmp config/model_profiles.json

EXT_REPO="$(mktemp -d "${TMPDIR:-/tmp}/fclaw-mixed-repo.XXXXXX")"
cleanup() {
  rm -rf -- "$EXT_REPO"
}
trap cleanup EXIT

git -C "$EXT_REPO" init -q
git -C "$EXT_REPO" config user.email "test@example.com"
git -C "$EXT_REPO" config user.name "Test"
printf 'all:\n\t@echo ok\n' > "$EXT_REPO/Makefile"
printf '# Demo\n' > "$EXT_REPO/README.md"
git -C "$EXT_REPO" add Makefile README.md
git -C "$EXT_REPO" commit -q -m "init"

mkdir -p workspace

# 1. watchdog GREEN path: clean git repo -> 0 LLM calls, task closed, replay ok
out="$("$BIN" --dir "$EXT_REPO" run -a --floop watchdog --text "check git")"
run1="$(jq -r '.run_id // ""' <<<"$out")"
[[ "$(jq -r '.status // ""' <<<"$out")" == "done" ]] || fail "watchdog green failed: $out"
[[ "$(jq -r '.result // ""' <<<"$out")" == "[watchdog] OK: git clean"* ]] || fail "unexpected watchdog green reply: $out"
if [[ -d "workspace/runs/$run1/provider_calls" ]] && [[ -n "$(ls -A "workspace/runs/$run1/provider_calls")" ]]; then
  fail "watchdog green unexpectedly made provider calls"
fi
"$BIN" replay -a "workspace/runs/$run1/event_log.jsonl" >/dev/null || fail "watchdog green replay failed"

# 2. watchdog RED path: dirty repo -> probe records FAIL -> no_message_delivered wakes triage LLM
printf 'dirty\n' > "$EXT_REPO/untracked.txt"
cat > workspace/mock_triage.json <<'EOF'
{"calls":[{"name":"message","args":{"message":"Triage: untracked.txt makes the worktree dirty."}}]}
EOF
out="$(LLM_MOCK_RESPONSE_PATH="$PWD/workspace/mock_triage.json" \
  "$BIN" --dir "$EXT_REPO" run -a --floop watchdog --text "check git")"
run2="$(jq -r '.run_id // ""' <<<"$out")"
[[ "$(jq -r '.status // ""' <<<"$out")" == "done" ]] || fail "watchdog red failed: $out"
[[ "$(jq -r '.result // ""' <<<"$out")" == *"untracked.txt"* ]] || fail "unexpected watchdog red reply: $out"
triage_req="$(ls "workspace/runs/$run2/agent_outputs/"*_triage.llm_request.json | head -n 1)"
grep -Fq 'FAIL: git dirty' "$triage_req" || fail "triage did not receive deterministic probe failure"
[[ "$(jq -c '[.tools[].name]' "$triage_req")" == '["message","action_list","read_file","read_dir"]' ]] || \
  fail "unexpected triage bootstrap tools: $(jq -c '[.tools[].name]' "$triage_req")"
rm -f "$EXT_REPO/untracked.txt"

# 3. coder /status fast-path: 0 LLM calls, grounded project snapshot, 0 open tasks
out="$("$BIN" --dir "$EXT_REPO" run -a --floop coder --text "/status")"
run3="$(jq -r '.run_id // ""' <<<"$out")"
[[ "$(jq -r '.status // ""' <<<"$out")" == "done" ]] || fail "coder /status failed: $out"
[[ "$(jq -r '.result // ""' <<<"$out")" == *"[preflight] project="* && "$(jq -r '.result // ""' <<<"$out")" == *"build=Makefile"* ]] || \
  fail "unexpected coder /status reply: $out"
if [[ -d "workspace/runs/$run3/provider_calls" ]] && [[ -n "$(ls -A "workspace/runs/$run3/provider_calls")" ]]; then
  fail "coder /status unexpectedly made provider calls"
fi
open_tasks="$(jq '[.tasks[] | select(.state.status == "open")] | length' workspace/memory/state/tasks.json)"
[[ "$open_tasks" == "0" ]] || fail "expected 0 open tasks after /status, got $open_tasks"

# 4. coder multi-turn progressive discovery -> write_file in external --dir repo
cat > workspace/coder_step1.json <<'EOF'
{"calls":[{"name":"action_list","args":{"op":"start","name":"write_file"}}]}
EOF
cat > workspace/coder_step2.json <<'EOF'
{"calls":[{"name":"write_file","args":{"op":"start","path":"CODER_PROOF.txt","content":"mixed-loop-ok"}}]}
EOF
cat > workspace/coder_step3.json <<'EOF'
{"calls":[{"name":"message","args":{"message":"Created CODER_PROOF.txt in the target repo."}}]}
EOF
out="$(LLM_MOCK_RESPONSE_PATHS="$PWD/workspace/coder_step1.json:$PWD/workspace/coder_step2.json:$PWD/workspace/coder_step3.json" \
  "$BIN" --dir "$EXT_REPO" run -a --floop coder --text "Create CODER_PROOF.txt")"
[[ "$(jq -r '.status // ""' <<<"$out")" == "done" ]] || fail "coder multi-turn failed: $out"
[[ -f "$EXT_REPO/CODER_PROOF.txt" ]] || fail "write_file did not write into external --dir repo"
[[ "$(cat "$EXT_REPO/CODER_PROOF.txt")" == "mixed-loop-ok" ]] || fail "unexpected file content in external repo"
[[ ! -e "workspace/CODER_PROOF.txt" ]] || fail "write_file leaked into runtime workspace instead of --dir"

# Verify turn-1 bootstrap prefix is byte-identical on turn 2 after write_file promotion
t1_req="$(ls workspace/runs/run_004/agent_outputs/*_coder.llm_request.json | head -n 1)"
t2_req="$(ls workspace/runs/run_005/agent_outputs/*_coder.llm_request.json | head -n 1)"
grep -Fq '[preflight] project=' "$t1_req" || fail "coder turn 1 missing deterministic preflight snapshot"
[[ "$(jq -c '[.tools[].name]' "$t1_req")" == '["task.update","message","action_list","read_file","read_dir"]' ]] || \
  fail "unexpected coder turn 1 tools: $(jq -c '[.tools[].name]' "$t1_req")"
[[ "$(jq -c '[.tools[].name]' "$t2_req")" == '["task.update","message","action_list","read_file","read_dir","write_file"]' ]] || \
  fail "unexpected coder turn 2 tools: $(jq -c '[.tools[].name]' "$t2_req")"
[[ "$(jq -c '.tools[0:5]' "$t1_req")" == "$(jq -c '.tools[0:5]' "$t2_req")" ]] || \
  fail "progressive discovery did not preserve byte-identical bootstrap tool prefix"

for r in "$run1" "$run2" "$run3" run_004 run_005 run_006; do
  "$BIN" replay -a "workspace/runs/$r/event_log.jsonl" >/dev/null || fail "replay failed for $r"
done

printf 'mixed floops contract: PASS\n'
