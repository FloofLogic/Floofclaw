#!/usr/bin/env bash
# Contract test for R1: run anywhere (FCLAW_ROOT + FCLAW_PROJECT_DIR / --dir)
# and daemon-optional interactive CLI (`fclaw -i`).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ROOT"

if [[ "${FCLAW_TEST_ISOLATED:-0}" != "1" || ! -f .fclaw-test-isolated ]]; then
  printf '%s\n' 'run-anywhere cli: refusing to run outside an isolated copy' >&2
  exit 2
fi

fail() { printf 'run-anywhere cli: %s\n' "$*" >&2; exit 1; }

BIN="$ROOT/bin/fclaw"
[[ -x "$BIN" ]] || fail "missing $BIN"

PROJ="$(mktemp -d "${TMPDIR:-/tmp}/fclaw-ext-proj.XXXXXX")"
ORPHAN_BIN_DIR="$(mktemp -d "${TMPDIR:-/tmp}/fclaw-orphan-bin.XXXXXX")"
cleanup() {
  (cd "$ROOT" && "$BIN" gateway stop -a >/dev/null 2>&1 || true)
  rm -rf -- "$PROJ" "$ORPHAN_BIN_DIR"
}
trap cleanup EXIT

# ---------------------------------------------------------------- 1
# One-shot `fclaw run` from an empty directory outside FCLAW_ROOT.
# Auto-discovers FCLAW_ROOT from executable parent, writes runtime state
# inside FCLAW_ROOT/workspace/, and leaves the caller directory spotless.
run_out="$(cd "$PROJ" && "$BIN" run -a --floop hello --text "hello")" ||
  fail "external-dir fclaw run failed"
run_id="$(jq -r '.run_id // ""' <<<"$run_out")"
status="$(jq -r '.status // ""' <<<"$run_out")"
[[ -n "$run_id" && "$status" == "done" ]] ||
  fail "unexpected external-dir run result: $run_out"
[[ -f "$ROOT/workspace/runs/$run_id/event_log.jsonl" ]] ||
  fail "run artifacts did not land under FCLAW_ROOT/workspace"
[[ ! -e "$PROJ/.fclaw" && ! -e "$PROJ/workspace" ]] ||
  fail "external project directory was polluted with runtime state"

# ---------------------------------------------------------------- 2
# Caller-relative `replay` and `view` from outside FCLAW_ROOT.
cp "$ROOT/workspace/runs/$run_id/event_log.jsonl" "$PROJ/local.jsonl"
(cd "$PROJ" && "$BIN" replay -a local.jsonl >/dev/null) ||
  fail "caller-relative replay failed"
(cd "$PROJ" && "$BIN" replay -a "workspace/runs/$run_id/event_log.jsonl" >/dev/null) ||
  fail "FCLAW_ROOT-relative replay fallback failed"
(cd "$PROJ" && "$BIN" view -a "$run_id" >/dev/null) ||
  fail "external-dir view by run_id failed"
rm -f "$PROJ/local.jsonl"

# ---------------------------------------------------------------- 3
# Daemon-optional `fclaw -i` from an external project directory (no gateway!).
i_out="$(cd "$PROJ" && printf 'hello one\nhello two\n' | "$BIN" -i -a --floop hello)" ||
  fail "embedded fclaw -i -a failed without a gateway"
line_count="$(printf '%s\n' "$i_out" | grep -c '^{' || true)"
[[ "$line_count" -eq 2 ]] ||
  fail "expected 2 JSONL turns from embedded fclaw -i, got $line_count: $i_out"
printf '%s\n' "$i_out" | while IFS= read -r line; do
  [[ -z "$line" ]] && continue
  jq -e '.channel == "cli" and .status == "done"' >/dev/null <<<"$line" ||
    fail "bad embedded fclaw -i JSONL line: $line"
done

ih_out="$(cd "$PROJ" && printf 'hello human\n' | "$BIN" -i -h --floop hello)" ||
  fail "embedded fclaw -i -h failed without a gateway"
[[ "$ih_out" == *$'\033['* ]] ||
  fail "embedded fclaw -i -h omitted human color formatting"

# ---------------------------------------------------------------- 4
# Action target confinement to external project dir (`read_file`, `write_file`,
# `bash`, `apply_patch`), with zero `.fclaw/` left inside `$PROJ` and sandbox
# refusing writes outside `$PROJ`.
printf 'seed-from-external-project\n' > "$PROJ/hello.txt"

# Disable outward channel adapters inside this isolated copy so gateway tests
# stay hermetic regardless of which FCLAW_ADAPTERS are compiled in or enabled
# on a deployment branch.
jq '.channels = {"ws":{"enabled":false},"discord":{"enabled":false},"irc":{"enabled":false},"telegram":{"enabled":false}}' \
  "$ROOT/config/floofclaw_config.json" > "$ROOT/config/floofclaw_config.json.tmp"
mv "$ROOT/config/floofclaw_config.json.tmp" "$ROOT/config/floofclaw_config.json"

(cd "$PROJ" && "$BIN" gateway start -a --floop hello >/dev/null) ||
  fail "gateway start from external project dir failed"

# Confirm `fclaw -i` still attaches cleanly to a live gateway and rejects
# a conflicting explicit `--floop`.
gw_i_out="$(cd "$PROJ" && printf 'live gw turn\n' | "$BIN" -i -a)" ||
  fail "fclaw -i failed against live gateway"
jq -e '.channel == "cli" and .status == "done"' >/dev/null <<<"$gw_i_out" ||
  fail "unexpected live-gateway fclaw -i output: $gw_i_out"

if (cd "$PROJ" && printf 'conflict\n' | "$BIN" -i -a --floop assistant >/dev/null 2>&1); then
  fail "fclaw -i accepted conflicting --floop against live gateway"
fi

# `read_file` reads from `$PROJ`
rf_out="$(cd "$PROJ" && "$BIN" action exec -a --name read_file --args '{"op":"start","path":"hello.txt"}')" ||
  fail "read_file in external project dir failed"
jq -e '(.text // "") | contains("seed-from-external-project")' \
  >/dev/null <<<"$rf_out" || fail "read_file did not read external project file: $rf_out"

# `write_file` writes inside `$PROJ`
wf_out="$(cd "$PROJ" && "$BIN" action exec -a --name write_file --args '{"op":"start","path":"created.txt","content":"written-ok\n"}')" ||
  fail "write_file in external project dir failed"
jq -e '.status == "finished" or .path == "created.txt"' >/dev/null <<<"$wf_out" ||
  fail "write_file failed: $wf_out"
[[ "$(cat "$PROJ/created.txt")" == "written-ok" ]] ||
  fail "write_file did not land in external project dir"

# Path traversal escape is refused (non-zero exit)
if (cd "$PROJ" && "$BIN" action exec -a --name read_file --args '{"op":"start","path":"../escape.txt"}' >/dev/null 2>&1); then
  fail "read_file did not refuse traversal outside project dir"
fi

# `bash` runs in `$PROJ`, writes inside `$PROJ`, leaves no `.fclaw/` in `$PROJ`,
# and sandbox denies writes outside `$PROJ`.
bash_out="$(cd "$PROJ" && "$BIN" action exec -a --name bash --args '{"op":"start","cmd":"echo bash-ok > bash_out.txt && pwd"}')" ||
  fail "bash action in external project dir failed"
jq -e '.exit_code == 0' >/dev/null <<<"$bash_out" ||
  fail "bash action returned non-success: $bash_out"
[[ "$(cat "$PROJ/bash_out.txt")" == "bash-ok" ]] ||
  fail "bash action write did not land in external project dir"
[[ ! -e "$PROJ/.fclaw" ]] ||
  fail "bash action left .fclaw directory inside external project dir"

escape_probe="$ROOT/RUN_ANYWHERE_SANDBOX_ESCAPE"
rm -f "$escape_probe"
if (cd "$PROJ" && "$BIN" action exec -a --name bash --args "{\"op\":\"start\",\"cmd\":\"echo nope > $escape_probe\"}" >/dev/null 2>&1); then
  rm -f "$escape_probe"
  fail "sandboxed escape write was not rejected"
fi
[[ ! -e "$escape_probe" ]] || {
  rm -f "$escape_probe"
  fail "sandboxed bash wrote outside FCLAW_PROJECT_DIR into FCLAW_ROOT"
}

# `apply_patch` edits inside `$PROJ` and leaves no `.fclaw/` in `$PROJ`.
patch_args="$(python3 -c 'import json; print(json.dumps({"op":"start","patch":"--- a/hello.txt\n+++ b/hello.txt\n@@ -1 +1 @@\n-seed-from-external-project\n+patched-in-external-project\n"}))')"
ap_out="$(cd "$PROJ" && "$BIN" action exec -a --name apply_patch --args "$patch_args")" ||
  fail "apply_patch in external project dir failed"
jq -e '.exit_code == 0' >/dev/null <<<"$ap_out" ||
  fail "apply_patch failed: $ap_out"
[[ "$(cat "$PROJ/hello.txt")" == "patched-in-external-project" ]] ||
  fail "apply_patch did not update file in external project dir"
[[ ! -e "$PROJ/.fclaw" ]] ||
  fail "apply_patch left .fclaw directory inside external project dir"

(cd "$PROJ" && "$BIN" gateway stop -a >/dev/null) ||
  fail "gateway stop failed"

# ---------------------------------------------------------------- 5
# Explicit `--root` and `--dir` from checkout root, plus loud refusals.
dir_run="$("$BIN" --root "$ROOT" --dir "$PROJ" run -a --floop hello --text "hello explicit")" ||
  fail "explicit --root + --dir run failed"
jq -e '.status == "done"' >/dev/null <<<"$dir_run" ||
  fail "unexpected explicit --root + --dir output: $dir_run"

bad_root_out="$("$BIN" --root "$PROJ/does_not_exist" run -a --text hi 2>/dev/null || true)"
jq -e '.ok == false and .error.code == "invalid_root"' >/dev/null <<<"$bad_root_out" ||
  fail "invalid --root did not emit structured invalid_root error: $bad_root_out"

bad_dir_out="$("$BIN" --dir "$PROJ/does_not_exist" run -a --text hi 2>/dev/null || true)"
jq -e '.ok == false and .error.code == "invalid_dir"' >/dev/null <<<"$bad_dir_out" ||
  fail "invalid --dir did not emit structured invalid_dir error: $bad_dir_out"

# FCLAW_HOME remains reserved for secret-store relocation and never collides
# with FCLAW_ROOT resolution even when pointing to a not-yet-created vault path.
secret_run="$(cd "$PROJ" && FCLAW_HOME="$PROJ/custom-vault-not-created-yet" "$BIN" run -a --floop hello --text "hello vault")" ||
  fail "separate FCLAW_HOME secret vault interfered with FCLAW_ROOT"
jq -e '.status == "done"' >/dev/null <<<"$secret_run" ||
  fail "unexpected run output with custom FCLAW_HOME: $secret_run"

# Standalone copied binary with no FCLAW_ROOT and no sibling floops/:
# `--version` still succeeds; `run` fails loudly naming root_not_found.
cp "$BIN" "$ORPHAN_BIN_DIR/fclaw"
ver_out="$(cd "$ORPHAN_BIN_DIR" && env -u FCLAW_ROOT -u FCLAW_PROJECT_DIR ./fclaw --version -a)" ||
  fail "orphan binary --version failed"
jq -e '.version != ""' >/dev/null <<<"$ver_out" ||
  fail "orphan binary --version output malformed: $ver_out"

no_root_out="$(cd "$ORPHAN_BIN_DIR" && env -u FCLAW_ROOT -u FCLAW_PROJECT_DIR ./fclaw run -a --text hi 2>/dev/null || true)"
jq -e '.ok == false and .error.code == "root_not_found"' >/dev/null <<<"$no_root_out" ||
  fail "orphan binary without FCLAW_ROOT did not emit root_not_found: $no_root_out"

printf 'run-anywhere cli contract: PASS\n'
