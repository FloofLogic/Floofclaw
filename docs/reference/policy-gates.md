# Generic policy gates
<!-- ai-doc: category=reference | tasks="Configure external pre-execution policy gates (allow, deny, defer), wire pre-approval rules or external policy services, and resolve deferred decisions with fclaw policy decide" | tags="policy-gates, approval, pre-approval, fclaw-policy, governance" -->

FloofClaw enforces a **generic pre-execution policy gate boundary** in the C
kernel without managing policy rules, allowlists, webhooks, or human approval
UX inside `bin/fclaw`.

A policy gate is any external executable or script configured by the
deployment. It can implement static pre-approval rules, query an external
policy service (OPA, Cedar, corporate API, rate/budget service), route a
request to a human via CLI/Discord/Slack/web UI, or hand off to another floop.
Human approval is just one use case — the kernel never assumes it.

## Configuration
<!-- ai: id=policy-gates-config | tasks="Enable require_approval on action.json or configure the top-level policy block in config/floofclaw_config.json" | tags="policy-config, require-approval, fail-closed" -->

There are two ways to mark an action as policy-gated:

1. **Action manifest (`action.json`):** set `"require_approval": true` on an
   action that must never run without passing a configured policy gate.
2. **Deployment config (`config/floofclaw_config.json`):** configure the gate
   executable, timeout, and any additional gated actions:

```json
{
  "policy": {
    "gate": "actions/common/_policy/rules_gate.sh",
    "actions": ["bash", "git_worktree", "manage_codex"],
    "timeout_ms": 5000
  }
}
```

- `policy.gate`: either a path string to an executable (`"scripts/gate.sh"` or
  `"/usr/local/bin/my-policy"`) or a 2-element command array
  (`["bash", "actions/common/_policy/rules_gate.sh"]`). Resolved and checked
  once at startup.
- `policy.actions`: array of action IDs, plus `"outside_world"` (every
  `outside_world: true` action) or `"*"` (every action).
- `policy.timeout_ms`: optional gate execution timeout in `100..60000` ms
  (default `5000`).
- **Fail-closed:** if an action requires policy approval and no `policy.gate`
  is configured (`policy_unconfigured`), or the gate exits non-zero, times out,
  or outputs invalid JSON (`policy_gate_error`), the action is rejected and
  never runs.
- Operator CLI calls (`fclaw action exec`) bypass `require_approval` the same
  way they bypass `force_disable`.

## Gate contract (stdin, environment, stdout)
<!-- ai: id=policy-gates-contract | tasks="Implement a custom external policy gate executable using the stdin JSON request, trusted env capability token, and 3-verdict stdout JSON" | tags="policy-contract, stdin-request, verdicts" -->

The gate runs after argument coercion and schema validation, and strictly
**before** `action_started` (so crashing during gate evaluation never produces
an ambiguous outside-world effect).

### Stdin JSON request

```json
{
  "decision_id": "pol_actionreq_run_001_000005",
  "request_id": "actionreq_run_001_000005",
  "run_id": "run_001",
  "floop": "coder",
  "context_id": "chat:cli",
  "source_agent": "coder",
  "task_id": "task_run_001_000002",
  "action": "bash",
  "outside_world": true,
  "args": { "command": "git status" }
}
```

### Trusted environment variables

- `FCLAW_POLICY_DECISION_ID`: unique decision ID (`pol_<request_id>`).
- `FCLAW_POLICY_TOKEN`: one-shot 64-hex CSPRNG capability token required by
  `fclaw policy decide` if the gate returns `defer`. This token travels only in
  the gate's environment, mode-`0600` `workspace/memory/state/policy_pending.json`,
  and bus claim envelopes — never in `event_log.jsonl`, prompts, or
  `fclaw policy list`.
- `FCLAW_BIN`, `FCLAW_ACTION_ROOT`, `FCLAW_WORKSPACE_ROOT`, and (when present)
  `FCLAW_BOUND_TASK_ID`.

### Stdout JSON verdicts

The gate prints one JSON object and exits `0`:

| Verdict | Stdout JSON | Kernel behavior |
| --- | --- | --- |
| **Allow** | `{"decision":"allow","reason":"..."}` | Appends `policy_decision` (`allow`) and executes the action immediately in the same run (zero extra LLM turns). |
| **Deny** | `{"decision":"deny","reason":"..."}` | Appends `policy_decision` (`deny`) and emits `action_rejected` (`policy_denied`). |
| **Defer** | `{"decision":"defer","reason":"..."}` | Appends `policy_decision` (`defer`), freezes the exact validated `{action, args}` in bounded `workspace/memory/state/policy_pending.json` (cap 32, mode `0600`), emits `action_rejected` (`policy_deferred`), and frees the run slot immediately. |

## Resolving deferred decisions (`fclaw policy`)
<!-- ai: id=policy-gates-resolve | tasks="Inspect pending deferred decisions with fclaw policy list and resolve them via fclaw policy decide without extra LLM turns" | tags="fclaw-policy-decide, deferred-resume, frozen-args" -->

When a gate returns `defer`, **any** external actor holding the capability
token (an external HTTP service callback, webhook bridge, monitoring floop,
cron checker, or human operator) resolves it with:

```bash
fclaw policy decide -a --id <decision_id> --token <token> \
  --decision allow --reason "approved by policy service"
```

- **Frozen execution:** on `allow`, the gateway opens a correlated follow-up
  run whose first event is `policy_resolved`, burns the one-shot token, and
  immediately executes the **exact frozen `{action, args}`** from
  `policy_pending.json` without another LLM turn or re-running the gate.
- **One-shot & replay-proof:** wrong tokens fail with `policy_token_mismatch`;
  replayed decisions fail with `policy_decision_already_resolved`; reserved
  `policy_*` bus envelopes cannot be forged through `fclaw bus publish`.
- **Inspection without secrets:** `fclaw policy list [-a|-h] [--all]` displays
  deferred records and status without ever printing secret tokens.

## Reference gates
<!-- ai: id=policy-gates-examples | tasks="Use shipped reference policy gates for static pre-approval rules or external HTTP policy services" | tags="rules-gate, webhook-gate, reference-examples" -->

Shipped outside the C binary under `actions/common/_policy/`:

- `actions/common/_policy/rules_gate.sh`: pre-approves read-only actions and
  safe `git`/`make test` commands, hard-denies destructive patterns, and defers
  everything else into mode-`0600` `workspace/logs/policy_queue.jsonl`.
- `actions/common/_policy/webhook_gate.sh`: forwards the canonical request and
  `X-Fclaw-Decision-Id` / `X-Fclaw-Policy-Token` headers to `POLICY_SERVICE_URL`
  and fails closed on transport or schema errors.

See also [CLI reference](cli.md#fclaw-policy-decide--list) and
[Workspace status](workspace-status.md).
