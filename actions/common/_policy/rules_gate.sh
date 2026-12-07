#!/usr/bin/env bash
# Reference external policy gate: pre-approve safe calls, deny dangerous ones,
# and defer ambiguous/high-impact calls to an out-of-band queue file.
#
# Configure in config/floofclaw_config.json:
#   "policy": {
#     "gate": "actions/common/_policy/rules_gate.sh",
#     "actions": ["bash", "git_worktree", "manage_codex"],
#     "timeout_ms": 5000
#   }
#
# The kernel sends the canonical request JSON on stdin and passes the one-shot
# FCLAW_POLICY_DECISION_ID and FCLAW_POLICY_TOKEN in the environment (never
# visible to the LLM). This gate returns {"decision":"allow"|"deny"|"defer"}.
set -euo pipefail

input="$(cat)"
action="$(jq -r '.action // ""' <<<"$input")"
cmd="$(jq -r '.args.command // ""' <<<"$input")"
op="$(jq -r '.args.op // ""' <<<"$input")"

# 1. Pre-approved safe read-only rules (instant allow, zero human friction).
case "$action" in
  read_file|read_dir|action_list)
    jq -cn '{decision:"allow",reason:"pre-approved read-only action"}'
    exit 0
    ;;
  git_worktree)
    case "$op" in
      list|status|diff)
        jq -cn '{decision:"allow",reason:"pre-approved read-only worktree inspection"}'
        exit 0
        ;;
    esac
    ;;
  bash)
    if [[ "$cmd" =~ ^(git\ (status|diff|log|branch)|ls(\ |$)|pwd$|make\ (test|checks)$) ]] && \
       [[ ! "$cmd" =~ [\;\&\|\`\$\(\)\>\<\n] ]]; then
      jq -cn '{decision:"allow",reason:"pre-approved read-only shell command"}'
      exit 0
    fi
    ;;
esac

# 2. Static hard-deny rules (instant rejection, never deferred).
if [ "$action" = "bash" ]; then
  if [[ "$cmd" =~ (rm[[:space:]]+-rf[[:space:]]+/|git[[:space:]]+push[[:space:]]+--force|mkfs\.|dd[[:space:]]+if=) ]]; then
    jq -cn '{decision:"deny",reason:"command matches static safety denylist"}'
    exit 0
  fi
fi

# 3. Everything else defers out-of-band. Record a mode-0600 queue entry holding
#    the callback command so an operator, webhook bridge, or monitoring floop
#    can resolve it with `fclaw policy decide`.
queue_file="${FCLAW_POLICY_QUEUE:-workspace/logs/policy_queue.jsonl}"
mkdir -p "$(dirname "$queue_file")"
umask 077
jq -cn \
  --arg id "${FCLAW_POLICY_DECISION_ID:-}" \
  --arg token "${FCLAW_POLICY_TOKEN:-}" \
  --argjson req "$input" \
  '{decision_id:$id,token:$token,request:$req}' >>"$queue_file"
chmod 600 "$queue_file" 2>/dev/null || true

jq -cn --arg action "$action" \
  '{decision:"defer",reason:("deferred " + $action + " for external approval")}'
