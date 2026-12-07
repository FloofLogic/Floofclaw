#!/usr/bin/env bash
# Runs one shell command in the workspace root.
#
# Two things this script deliberately does not decide for itself: how long
# it may run (the manifest's timeout_ms is what the kernel kills the job
# at, and it arrives as FCLAW_ACTION_TIMEOUT_MS) and whether it may write
# outside the workspace (it may not, unless the operator says so). Both
# live in actions/common/_lib/sandbox.sh so every executing action answers
# them the same way.
set -euo pipefail

lib=""
probe="$(cd "$(dirname "$0")" && pwd -P)"
while [ "$probe" != "/" ]; do
  if [ -f "$probe/common/_lib/sandbox.sh" ]; then lib="$probe/common/_lib/sandbox.sh"; break; fi
  probe="$(dirname "$probe")"
done
if [ -z "$lib" ]; then
  printf '%s\n' '{"events":[],"result":{},"error":{"message":"bash action could not locate actions/common/_lib/sandbox.sh"}}'
  exit 1
fi
# shellcheck source=/dev/null
. "$lib"

input="$(cat)"
workspace_root="${FCLAW_WORKSPACE_ROOT:-}"
if [ -z "$workspace_root" ]; then
  printf '%s\n' '{"events":[],"result":{},"error":{"message":"FCLAW_WORKSPACE_ROOT is required"}}'
  exit 1
fi
target_root="${FCLAW_PROJECT_DIR:-$workspace_root}"
if [ ! -d "$target_root" ]; then
  printf '%s\n' '{"events":[],"result":{},"error":{"message":"FCLAW_PROJECT_DIR is not an accessible directory"}}'
  exit 1
fi

sandbox_argv=""
if [ "$(fclaw_sandbox_mode)" = "on" ]; then
  if ! sandbox_argv="$(fclaw_sandbox_argv "$target_root")"; then
    python3 -c 'import json,sys; print(json.dumps({"events":[],"result":{},"error":{"message":sys.argv[1]}}))' \
      "$(fclaw_sandbox_unavailable_message bash)"
    exit 1
  fi
fi

scratch="$(fclaw_sandbox_scratch "$workspace_root")" || {
  printf '%s\n' '{"events":[],"result":{},"error":{"message":"could not create the confined scratch directory"}}'
  exit 1
}
export TMPDIR="$scratch" TMP="$scratch" TEMP="$scratch"
cleanup() { [ -n "${scratch:-}" ] && rm -rf "$scratch"; return 0; }
trap cleanup EXIT

if [ "$(fclaw_sandbox_mode)" = "on" ] && [ "$target_root" != "$workspace_root" ]; then
  sandbox_argv="$(fclaw_sandbox_argv "$target_root" "$scratch")" || {
    python3 -c 'import json,sys; print(json.dumps({"events":[],"result":{},"error":{"message":sys.argv[1]}}))' \
      "$(fclaw_sandbox_unavailable_message bash)"
    exit 1
  }
fi
export FCLAW_SANDBOX_ARGV="$sandbox_argv"
export FCLAW_CMD_TIMEOUT_S="$(fclaw_action_timeout_s 30 5)"
export FCLAW_TARGET_ROOT="$target_root"


python3 - "$input" <<'PY'
import json, os, subprocess, sys
req = json.loads(sys.argv[1])
cmd = req.get("args", {}).get("cmd", "")
# Keep the entire serialized JSON envelope below the kernel's RT_LARGE (4096)
# action result cap so large command output never fails with result_too_large.
CEILING_TOTAL = 3600

def build_envelope(stdout_text, stderr_text, exit_code, truncated,
                   raw_stdout_bytes, raw_stderr_bytes):
    text = stdout_text
    if truncated:
        if text:
            text = text + "\n...[truncated]"
        elif stderr_text:
            text = stderr_text + "\n...[truncated]"
    res = {
        "stdout": stdout_text,
        "stderr": stderr_text,
        "exit_code": exit_code,
        "text": text,
    }
    if truncated:
        res["truncated"] = True
        res["stdout_bytes"] = raw_stdout_bytes
        res["stderr_bytes"] = raw_stderr_bytes
    err_obj = None
    if exit_code != 0:
        err_msg = stderr_text or "command failed"
        err_obj = {"message": err_msg[:800]}
    return {"events": [], "result": res, "error": err_obj}

try:
    target_root = os.environ["FCLAW_TARGET_ROOT"]
    prefix = [a for a in os.environ.get("FCLAW_SANDBOX_ARGV", "").split("\n") if a]
    timeout = int(os.environ.get("FCLAW_CMD_TIMEOUT_S", "30"))
    p = subprocess.run(prefix + ["/bin/sh", "-c", cmd], cwd=target_root,
                       text=True, capture_output=True, timeout=timeout)
    raw_out = p.stdout or ""
    raw_err = p.stderr or ""
    raw_out_bytes = len(raw_out.encode("utf-8", "replace"))
    raw_err_bytes = len(raw_err.encode("utf-8", "replace"))
    out = raw_out
    err = raw_err
    truncated = False
    payload = json.dumps(build_envelope(out, err, p.returncode, False,
                                        raw_out_bytes, raw_err_bytes))
    if len(payload.encode("utf-8")) > CEILING_TOTAL:
        truncated = True
        out = raw_out[:1400]
        err = raw_err[:700]
        payload = json.dumps(build_envelope(out, err, p.returncode, True,
                                            raw_out_bytes, raw_err_bytes))
        while len(payload.encode("utf-8")) > CEILING_TOTAL and (out or err):
            if len(out) >= len(err) and out:
                out = out[:max(0, len(out) - 128)]
            elif err:
                err = err[:max(0, len(err) - 128)]
            payload = json.dumps(build_envelope(out, err, p.returncode, True,
                                                raw_out_bytes, raw_err_bytes))
    print(payload)
    sys.exit(p.returncode)
except subprocess.TimeoutExpired:
    print(json.dumps({"events": [], "result": {}, "error": {"message": "command exceeded the %ss action deadline" % os.environ.get("FCLAW_CMD_TIMEOUT_S", "30")}}))
    sys.exit(1)
except Exception as exc:
    print(json.dumps({"events": [], "result": {}, "error": {"message": str(exc)[:1000]}}))
    sys.exit(1)
PY
