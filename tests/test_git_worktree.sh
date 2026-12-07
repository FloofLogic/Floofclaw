#!/usr/bin/env bash
# Contract test for actions/common/git_worktree/ (isolated worktree lifecycle
# and strict repo containment via both gateway allowed_project_root and
# FCLAW_PROJECT_DIR).
set -euo pipefail

fail() {
  printf 'test_git_worktree: %s\n' "$1" >&2
  exit 1
}

command -v jq >/dev/null 2>&1 || fail 'jq is required'
command -v git >/dev/null 2>&1 || fail 'git is required'

tmp_base="$(mktemp -d)"
gw_pid=""
cleanup() {
  if [ -n "$gw_pid" ]; then
    kill "$gw_pid" 2>/dev/null || true
    wait "$gw_pid" 2>/dev/null || true
  fi
  rm -rf "$tmp_base"
}
trap cleanup EXIT

non_git="$tmp_base/not_a_repo"
repo="$tmp_base/sample_repo"
mkdir -p "$non_git" "$repo"

# Seed a clean scratch Git repo.
git -C "$repo" init -b main >/dev/null 2>&1 || {
  git -C "$repo" init >/dev/null
  git -C "$repo" checkout -b main >/dev/null 2>&1
}
git -C "$repo" config user.name "FloofClaw Test"
git -C "$repo" config user.email "test@example.invalid"
printf 'hello\n' > "$repo/README.txt"
git -C "$repo" add README.txt
git -C "$repo" commit -m "initial commit" >/dev/null

# 1. Refuses non-git directory cleanly (via FCLAW_PROJECT_DIR).
if FCLAW_PROJECT_DIR="$non_git" bash actions/common/git_worktree/run.sh \
     <<<'{"args":{"op":"list"}}' >/dev/null 2>&1; then
  fail 'git_worktree succeeded in a non-git directory'
fi

# 2. Start isolated gateway configured with allowed_project_root=$repo.
cat > config/floofclaw_config.json <<JSON
{
  "bot_name": "WorktreeTest",
  "default_floop": "hello",
  "force_disable": [],
  "channels": {
    "ws": { "enabled": false },
    "discord": { "enabled": false },
    "irc": { "enabled": false },
    "telegram": { "enabled": false }
  },
  "actions": {
    "git_worktree": {
      "allowed_project_root": "$repo"
    }
  }
}
JSON
mkdir -p workspace/logs
export FCLAW_GATEWAY_POLL_MS=20
export FCLAW_ACTION_EXEC_TIMEOUT_MS=10000
./bin/fclaw gateway run -a --floop hello > workspace/logs/wt_gw.log 2>&1 &
gw_pid="$!"
for _ in $(seq 1 100); do
  ./bin/fclaw gateway status -a >/dev/null 2>&1 && break
  sleep 0.05
done

# 3. Refuses unsafe worktree names (traversal / slash / leading dash).
for bad in '../escape' 'sub/name' '-flag'; do
  if ./bin/fclaw action exec -a --name git_worktree \
       --args "{\"op\":\"create\",\"name\":\"$bad\"}" >/dev/null 2>&1; then
    fail "git_worktree accepted unsafe name: $bad"
  fi
done

# 4. Create worktree, inspect list, edit inside worktree without touching main checkout.
create_out="$(./bin/fclaw action exec -a --name git_worktree \
  --args '{"op":"create","name":"feat-a"}')"
jq -e '.branch == "fclaw/wt/feat-a" and .rel_path == ".fclaw-worktrees/feat-a"' \
  <<<"$create_out" >/dev/null || fail "create output invalid: $create_out"
wt_dir="$repo/.fclaw-worktrees/feat-a"
[ -d "$wt_dir" ] || fail 'worktree directory was not created'

list_out="$(./bin/fclaw action exec -a --name git_worktree --args '{"op":"list"}')"
jq -e '.count == 1 and .worktrees[0].name == "feat-a"' \
  <<<"$list_out" >/dev/null || fail "list output invalid: $list_out"

printf 'worktree change\n' > "$wt_dir/feature.txt"
[ ! -e "$repo/feature.txt" ] || fail 'worktree edit leaked into main checkout'

status_out="$(./bin/fclaw action exec -a --name git_worktree \
  --args '{"op":"status","name":"feat-a"}')"
jq -e '.status | contains("feature.txt")' \
  <<<"$status_out" >/dev/null || fail "status output missed dirty file: $status_out"

# 5. Merge refuses dirty worktree.
if ./bin/fclaw action exec -a --name git_worktree \
     --args '{"op":"merge","name":"feat-a"}' >/dev/null 2>&1; then
  fail 'merge succeeded on dirty worktree'
fi

# 6. Diff reports tracked modification cleanly.
printf 'updated\n' >> "$wt_dir/README.txt"
diff_out="$(./bin/fclaw action exec -a --name git_worktree \
  --args '{"op":"diff","name":"feat-a"}')"
jq -e '.diff | contains("+updated")' \
  <<<"$diff_out" >/dev/null || fail "diff output missed tracked change: $diff_out"

# 7. Commit inside worktree, merge cleanly back into main, and remove worktree + branch.
git -C "$wt_dir" add feature.txt README.txt
git -C "$wt_dir" commit -m "add feature from worktree" >/dev/null

merge_out="$(./bin/fclaw action exec -a --name git_worktree \
  --args '{"op":"merge","name":"feat-a"}')"
jq -e '.branch == "fclaw/wt/feat-a" and .target_branch == "main"' \
  <<<"$merge_out" >/dev/null || fail "merge output invalid: $merge_out"
[ -f "$repo/feature.txt" ] || fail 'merged file missing on main checkout'
grep -q 'updated' "$repo/README.txt" || fail 'merged edit missing on main checkout'

remove_out="$(./bin/fclaw action exec -a --name git_worktree \
  --args '{"op":"remove","name":"feat-a"}')"
jq -e '.branch_deleted == true' \
  <<<"$remove_out" >/dev/null || fail "remove output invalid: $remove_out"
[ ! -e "$wt_dir" ] || fail 'worktree directory remained after remove'

list_after="$(./bin/fclaw action exec -a --name git_worktree --args '{"op":"list"}')"
jq -e '.count == 0' \
  <<<"$list_after" >/dev/null || fail "list after remove not empty: $list_after"

printf 'git_worktree test passed\n'
