#!/usr/bin/env bash
# git_worktree — isolated per-task Git worktree lifecycle inside the target
# project repository (ALLOWED_PROJECT_ROOT or FCLAW_PROJECT_DIR).
set -euo pipefail

emit_err() {
  jq -cn --arg msg "$1" '{events:[],result:{},error:{message:$msg}}'
  exit 1
}

emit_ok() {
  jq -cn --argjson res "$1" '{events:[],result:$res,error:null}'
  exit 0
}

command -v jq >/dev/null 2>&1 || {
  printf '%s\n' '{"events":[],"result":{},"error":{"message":"git_worktree requires jq"}}'
  exit 1
}
command -v git >/dev/null 2>&1 || emit_err "git_worktree requires git on PATH"

input="$(cat)"
jq -e 'type == "object" and (.args | type == "object")' >/dev/null 2>&1 <<<"$input" || \
  emit_err "args object is required"

op="$(jq -r '.args.op // ""' <<<"$input")"
name="$(jq -r '.args.name // ""' <<<"$input")"
base="$(jq -r '.args.base // "HEAD"' <<<"$input")"
branch="$(jq -r '.args.branch // ""' <<<"$input")"
force="$(jq -r 'if .args.force == true then "1" else "0" end' <<<"$input")"
delete_branch="$(jq -r 'if .args.delete_branch == false then "0" else "1" end' <<<"$input")"

# Resolve project root strictly: ALLOWED_PROJECT_ROOT > FCLAW_PROJECT_DIR.
target_dir="${ALLOWED_PROJECT_ROOT:-${FCLAW_PROJECT_DIR:-}}"
[ -n "$target_dir" ] || \
  emit_err "git_worktree requires FCLAW_PROJECT_DIR (--dir) or actions.git_worktree.allowed_project_root"
[ -d "$target_dir" ] || emit_err "project directory does not exist"
target_abs="$(cd -P "$target_dir" && pwd -P)" || emit_err "project directory is unreadable"

repo_root="$(git -C "$target_abs" rev-parse --show-toplevel 2>/dev/null)" || \
  emit_err "target project directory is not a Git repository"
repo_root="$(cd -P "$repo_root" && pwd -P)"

# Ensure the resolved repo top-level does not escape an explicitly configured
# ALLOWED_PROJECT_ROOT.
if [ -n "${ALLOWED_PROJECT_ROOT:-}" ]; then
  allowed_abs="$(cd -P "$ALLOWED_PROJECT_ROOT" && pwd -P)" || emit_err "invalid allowed_project_root"
  case "$repo_root" in
    "$allowed_abs"|"$allowed_abs"/*) ;;
    *) emit_err "Git repository root escapes configured allowed_project_root" ;;
  esac
fi

wt_base="$repo_root/.fclaw-worktrees"

validate_name() {
  local n="$1"
  [ -n "$n" ] || emit_err "args.name is required for op=$op"
  case "$n" in
    -*|*/*|*..*) emit_err "args.name must be a single safe identifier without slashes or leading dash" ;;
  esac
  [[ "$n" =~ ^[A-Za-z0-9._-]+$ ]] || emit_err "args.name must match ^[A-Za-z0-9._-]+$"
}

validate_ref() {
  local r="$1" label="$2"
  [ -n "$r" ] || emit_err "$label cannot be empty"
  case "$r" in
    -*|*..*|*@\{*|*\\*) emit_err "$label contains disallowed Git ref characters" ;;
  esac
  [[ "$r" =~ ^[A-Za-z0-9._/@^-]+$ ]] || emit_err "$label contains invalid characters"
}

worktree_branch_of() {
  local dir="$1"
  git -C "$dir" symbolic-ref --short HEAD 2>/dev/null || echo ""
}

case "$op" in
  create)
    validate_name "$name"
    validate_ref "$base" "args.base"
    if [ -z "$branch" ]; then
      branch="fclaw/wt/$name"
    else
      validate_ref "$branch" "args.branch"
    fi
    wt_dir="$wt_base/$name"
    [ ! -e "$wt_dir" ] || emit_err "worktree '$name' already exists at .fclaw-worktrees/$name"
    mkdir -p "$wt_base"
    if ! out="$(git -C "$repo_root" worktree add -b "$branch" "$wt_dir" "$base" 2>&1)"; then
      emit_err "git worktree add failed: $out"
    fi
    head_sha="$(git -C "$wt_dir" rev-parse --short HEAD 2>/dev/null || echo "")"
    res="$(jq -cn \
      --arg op "create" --arg name "$name" --arg branch "$branch" \
      --arg path "$wt_dir" --arg rel ".fclaw-worktrees/$name" \
      --arg commit "$head_sha" \
      --arg text "Created worktree '$name' on branch $branch at .fclaw-worktrees/$name ($head_sha)." \
      '{op:$op,name:$name,branch:$branch,path:$path,rel_path:$rel,commit:$commit,text:$text}')"
    emit_ok "$res"
    ;;

  list)
    items="[]"
    if [ -d "$wt_base" ]; then
      for d in "$wt_base"/*; do
        [ -d "$d" ] || continue
        wname="$(basename "$d")"
        wbranch="$(worktree_branch_of "$d")"
        wsha="$(git -C "$d" rev-parse --short HEAD 2>/dev/null || echo "")"
        dirty="$(git -C "$d" status --porcelain 2>/dev/null | wc -l | tr -d '[:space:]')"
        items="$(jq -c --arg name "$wname" --arg branch "$wbranch" \
          --arg rel ".fclaw-worktrees/$wname" --arg commit "$wsha" \
          --argjson dirty "${dirty:-0}" \
          '. + [{name:$name,branch:$branch,rel_path:$rel,commit:$commit,dirty_files:$dirty}]' \
          <<<"$items")"
      done
    fi
    count="$(jq 'length' <<<"$items")"
    res="$(jq -cn --arg op "list" --argjson worktrees "$items" --argjson count "$count" \
      --arg text "Found $count active worktree(s) under .fclaw-worktrees/." \
      '{op:$op,count:$count,worktrees:$worktrees,text:$text}')"
    emit_ok "$res"
    ;;

  status)
    validate_name "$name"
    wt_dir="$wt_base/$name"
    [ -d "$wt_dir" ] || emit_err "worktree '$name' does not exist"
    wbranch="$(worktree_branch_of "$wt_dir")"
    wsha="$(git -C "$wt_dir" rev-parse --short HEAD 2>/dev/null || echo "")"
    st="$(git -C "$wt_dir" status --short --branch 2>&1 | head -c 1600)"
    res="$(jq -cn --arg op "status" --arg name "$name" --arg branch "$wbranch" \
      --arg commit "$wsha" --arg status "$st" --arg path "$wt_dir" \
      --arg text "Worktree '$name' ($wbranch @ $wsha):\n$st" \
      '{op:$op,name:$name,branch:$branch,commit:$commit,path:$path,status:$status,text:$text}')"
    emit_ok "$res"
    ;;

  diff)
    validate_name "$name"
    wt_dir="$wt_base/$name"
    [ -d "$wt_dir" ] || emit_err "worktree '$name' does not exist"
    wbranch="$(worktree_branch_of "$wt_dir")"
    stat_out="$(git -C "$wt_dir" diff --stat HEAD 2>&1 | head -c 800)"
    patch_out="$(git -C "$wt_dir" diff HEAD 2>&1 | head -c 1600)"
    [ -n "$stat_out" ] || stat_out="(no uncommitted diff against HEAD)"
    res="$(jq -cn --arg op "diff" --arg name "$name" --arg branch "$wbranch" \
      --arg stat "$stat_out" --arg diff "$patch_out" \
      --arg text "Diff for worktree '$name' ($wbranch):\n$stat_out" \
      '{op:$op,name:$name,branch:$branch,stat:$stat,diff:$diff,text:$text}')"
    emit_ok "$res"
    ;;

  merge)
    validate_name "$name"
    wt_dir="$wt_base/$name"
    [ -d "$wt_dir" ] || emit_err "worktree '$name' does not exist"
    dirty="$(git -C "$wt_dir" status --porcelain 2>/dev/null | wc -l | tr -d '[:space:]')"
    [ "${dirty:-0}" -eq 0 ] || \
      emit_err "worktree '$name' has uncommitted changes; commit or discard before merging"
    wbranch="$(worktree_branch_of "$wt_dir")"
    [ -n "$wbranch" ] || emit_err "worktree '$name' is on a detached HEAD; cannot merge"
    target_branch="$(worktree_branch_of "$repo_root")"
    if ! out="$(git -C "$repo_root" merge --no-edit "$wbranch" 2>&1)"; then
      git -C "$repo_root" merge --abort >/dev/null 2>&1 || true
      emit_err "merge of '$wbranch' into '$target_branch' failed and was aborted: $out"
    fi
    merged_sha="$(git -C "$repo_root" rev-parse --short HEAD 2>/dev/null || echo "")"
    res="$(jq -cn --arg op "merge" --arg name "$name" --arg branch "$wbranch" \
      --arg target "$target_branch" --arg commit "$merged_sha" \
      --arg output "$(printf '%s' "$out" | head -c 800)" \
      --arg text "Merged $wbranch into $target_branch ($merged_sha)." \
      '{op:$op,name:$name,branch:$branch,target_branch:$target,commit:$commit,output:$output,text:$text}')"
    emit_ok "$res"
    ;;

  remove)
    validate_name "$name"
    wt_dir="$wt_base/$name"
    [ -d "$wt_dir" ] || emit_err "worktree '$name' does not exist"
    wbranch="$(worktree_branch_of "$wt_dir")"
    rm_args=(worktree remove)
    [ "$force" = "1" ] && rm_args+=(--force)
    rm_args+=("$wt_dir")
    if ! out="$(git -C "$repo_root" "${rm_args[@]}" 2>&1)"; then
      emit_err "git worktree remove failed: $out"
    fi
    branch_deleted="false"
    if [ "$delete_branch" = "1" ] && [ -n "$wbranch" ]; then
      case "$wbranch" in
        fclaw/wt/*)
          if [ "$force" = "1" ]; then
            git -C "$repo_root" branch -D "$wbranch" >/dev/null 2>&1 && branch_deleted="true" || true
          else
            git -C "$repo_root" branch -d "$wbranch" >/dev/null 2>&1 && branch_deleted="true" || true
          fi
          ;;
      esac
    fi
    rmdir "$wt_base" 2>/dev/null || true
    res="$(jq -cn --arg op "remove" --arg name "$name" --arg branch "$wbranch" \
      --argjson branch_deleted "$branch_deleted" \
      --arg text "Removed worktree '$name' (branch=$wbranch, branch_deleted=$branch_deleted)." \
      '{op:$op,name:$name,branch:$branch,branch_deleted:$branch_deleted,text:$text}')"
    emit_ok "$res"
    ;;

  *)
    emit_err "args.op must be create, list, status, diff, merge, or remove"
    ;;
esac
