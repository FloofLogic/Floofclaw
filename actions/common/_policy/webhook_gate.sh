#!/usr/bin/env bash
# Reference external policy gate: delegate allow/deny/defer decisions to an
# external HTTP policy service (OPA, corporate approval API, Slack/Discord
# webhook broker, etc.). Fails closed on any transport or protocol error.
#
# Environment:
#   POLICY_SERVICE_URL — required HTTPS/HTTP endpoint accepting the FloofClaw
#                        policy request JSON on POST and returning
#                        {"decision":"allow"|"deny"|"defer","reason":"..."}.
set -euo pipefail

if [ -z "${POLICY_SERVICE_URL:-}" ]; then
  jq -cn '{decision:"deny",reason:"POLICY_SERVICE_URL is not configured"}'
  exit 0
fi

input="$(cat)"
timeout_sec="${POLICY_SERVICE_TIMEOUT_SEC:-4}"

resp="$(curl -fsS --max-time "$timeout_sec" \
  -X POST "$POLICY_SERVICE_URL" \
  -H "Content-Type: application/json" \
  -H "X-Fclaw-Decision-Id: ${FCLAW_POLICY_DECISION_ID:-}" \
  -H "X-Fclaw-Policy-Token: ${FCLAW_POLICY_TOKEN:-}" \
  --data-binary "$input" 2>/dev/null)" || {
  jq -cn '{decision:"deny",reason:"external policy service unreachable (fail-closed)"}'
  exit 0
}

# Validate verdict shape strictly before returning to the kernel.
if jq -e 'type == "object" and (.decision == "allow" or .decision == "deny" or .decision == "defer")' \
     >/dev/null 2>&1 <<<"$resp"; then
  printf '%s\n' "$resp"
else
  jq -cn '{decision:"deny",reason:"external policy service returned invalid verdict (fail-closed)"}'
fi
