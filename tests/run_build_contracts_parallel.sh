#!/usr/bin/env bash
# Run the five independent rebuild/feature-selection build contracts in
# parallel, each in its own isolated repository copy, and replay their logs
# in deterministic order with per-contract wall-clock timings.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ROOT"

contracts=(
  tests/test_mock_only_build_contract.sh
  tests/test_adapter_selection.sh
  tests/test_android_arm64_build_contract.sh
  tests/test_release_small_build_contract.sh
  tests/test_release_packaging.sh
)

log_dir="$(mktemp -d "${TMPDIR:-/tmp}/fclaw-build-contracts.XXXXXX")"
pids=()
cleanup() {
  local status=$?
  trap - EXIT HUP INT TERM
  for pid in "${pids[@]:-}"; do
    kill "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
  rm -rf -- "$log_dir"
  exit "$status"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

now_s() { date +%s; }

idx=0
for contract in "${contracts[@]}"; do
  (
    t0="$(now_s)"
    ./tests/run_in_isolated_copy.sh bash "./$contract"
    rc=$?
    t1="$(now_s)"
    printf 'build-contract: %s (%ds)\n' "$(basename "$contract")" "$((t1 - t0))"
    exit "$rc"
  ) >"$log_dir/$idx.log" 2>&1 &
  pids+=("$!")
  idx=$((idx + 1))
done

status=0
for pid in "${pids[@]}"; do
  if ! wait "$pid"; then status=1; fi
done
pids=()

for i in $(seq 0 $((idx - 1))); do
  cat "$log_dir/$i.log"
done
[ "$status" -eq 0 ]
