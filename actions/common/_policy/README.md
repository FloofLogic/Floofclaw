# Reference external policy gates

FloofClaw enforces the policy gate boundary in C (`runtime/action_runner.c`,
`runtime/policy_state.c`) without embedding allowlists, human prompts, or
service clients inside `bin/fclaw`. Any executable or script can serve as a
gate by reading one JSON request on stdin and writing
`{"decision":"allow"|"deny"|"defer","reason":"..."}` on stdout.

Shipped reference examples (directory prefix `_` keeps them out of the agent
action catalog):

- `rules_gate.sh` — pre-approves safe read-only operations, denies destructive
  patterns, and defers everything else into `workspace/logs/policy_queue.jsonl`
  (mode `0600`) for resolution via `fclaw policy decide`.
- `webhook_gate.sh` — forwards the canonical request plus
  `X-Fclaw-Decision-Id` / `X-Fclaw-Policy-Token` headers to an external HTTP
  policy service (`POLICY_SERVICE_URL`) and fails closed on errors.

See [docs/reference/policy-gates.md](../../../docs/reference/policy-gates.md)
for the complete contract, security invariants, and configuration examples.
