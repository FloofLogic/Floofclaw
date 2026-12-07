# Actions
<!-- ai-doc: category=concepts | tasks="Author, validate, configure, and trace actions (action.json, args_schema, allowlists, force_disable, run.sh, and managed_operation)" | tags="actions, action-json, args-schema, managed-operation, run-sh" -->

Actions are FloofClaw's tool boundary. Agents do not write files, fetch URLs,
run shell commands, or deliver user-visible messages directly. Agents emit
tool intent; most agents use the `{"calls":[]}` envelope, while selected-task
compatibility processors use the smaller `{"tool":...}` envelope. No shipped
modern floop depends on that compatibility path. The runtime maps accepted
calls into durable `action_request` events with runtime-owned `request_id`
values, validates them
against loaded `action.json` contracts, then executes the action and emits
terminal lifecycle events.

## Runtime Shape
<!-- ai: id=actions-runtime-shape | tasks="Inspect action discovery directories, intrinsic vs subprocess boundaries, and registry layout" | tags="action-registry, intrinsic-actions, subprocess-actions" -->

```text
actions/
└── <area>/
    └── <action_dir>/
        ├── action.json
        └── run.sh        # subprocess actions only
```

Discovery is the directory tree. There is no registration list: `actions/` is
scanned recursively at startup, and every directory holding a valid
`action.json` is loaded. Copying a directory in is the whole install.

`action.json`'s `id` is the action's identity and must be unique across
everything under `actions/`. A collision fails startup naming both manifests,
so an action is never silently shadowed by installation order. The first path
segment (`<area>` above) is a display grouping only — it appears in
`fclaw actions -h` and names nothing.

Directories whose names start with `_` or `.` are skipped. That is the disable
mechanism: `mv actions/github actions/_github` unloads an area while leaving it
visible in the tree, and it is what keeps build tooling such as
`actions/common/web_read/_pluck/` out of the scan.

### The `common` and `core` areas

`actions/common/` holds capabilities shared by the shipped general-purpose
floops:

- `gcal` — Google Calendar read/create/update
- `git_github` — literal-argv Git and GitHub CLI operations with setup checks
- `git_worktree` — isolated per-task Git worktrees under `.fclaw-worktrees/` (`create | list | status | diff | merge | remove`)
- `http_call` — bounded HTTP request/response access
- `manage_codex` — managed Codex worker lifecycle
- `manage_claude` — managed Claude Code worker lifecycle
- `manage_hermes` — managed Hermes worker lifecycle
- `web_read` — Reader-style URL extraction via `pluck`

Any action manifest may also set `"require_approval": true` (or be listed under
`config/floofclaw_config.json` `policy.actions`) so the kernel enforces an
external pre-execution policy gate (`allow` | `deny` | `defer`, fail-closed if
unconfigured). See [Generic policy gates](../reference/policy-gates.md).

`actions/core/` holds runtime primitives. These two areas are the only action
directories tracked by the repository, apart from the shared MCP bridge at
`actions/mcp/_bridge.sh` (see [generated actions](#generated-actions)); other
top-level areas are local installation surface and ignored by Git. Common `web_read` owns a public
`pluck` submodule from [FloofLogic/pluck](https://github.com/FloofLogic/pluck),
and public releases flatten its pinned contents into ordinary files.

Discovery makes an area loadable, not universally visible. An agent must name
an action explicitly or receive it through the deliberate `all_actions`
grant. The same `action.json` contract applies — runtime intrinsic vs
subprocess, allowlist enforcement, terminal-event shape — so an agent cannot
tell which display area supplied an action. See `actions/common/README.md` for
current dependencies and contracts.

Core `web_fetch` is the bounded raw-fetch path used by OpenClaw. It writes the
full body to the runtime-provided action-call artifact, records the HTTP code
as `http_status`, and returns a small `text` summary containing that code and a
1,200-character body excerpt. The managed-operation wrapper owns the separate
`status:"finished"` lifecycle field and publishes the summary exactly once on
a later `operation_result` turn.

### Generated actions

`actions/mcp/` is written, not hand-installed. `scripts/mcp_sync.sh` asks each
server in `config/mcp.json` for its `tools/list` and emits one action per
tool: `actions/mcp/<server>__<tool>/`, each with an `action.json` carrying the
tool's own `inputSchema` as its `args_schema` and a two-line `run.sh` that
execs the shared `actions/mcp/_bridge.sh`.

Nothing about them is special once written. They are discovered by the same
scan, gated by the same allowlists and `force_disable`, bounded by the same
`timeout_ms`, and — being `contract: "managed_operation"` — return through the
same `operation_result` path. The runtime holds no MCP protocol code — only
`fclaw mcp sync`, a wrapper that execs the generator.

The generated directories are git-ignored and rewritten from scratch on every
sync; only the bridge is committed. Sync never runs at startup, so the on-disk
catalog is the truth between syncs. See
[MCP servers](../getting-started/mcp.md).

### Delegate actions

`actions/common/manage_codex/` and `actions/common/manage_claude/` are
subprocess managed-operation actions (`exec: ["bash", "run.sh"]`, sharing
`actions/common/_lib/managed_worker.sh`) that detach an external agent CLI via
`fclaw internal detach` and report completion via `fclaw operation complete`.
Op kinds: `start | abort | status`. Op state
persists under `workspace/logs/codex_ops/<op_id>/` and
`workspace/logs/claude_ops/<op_id>/`. A floop's native workers agent
invokes the action named by its configured `handler`; the runtime dispatches
the declared managed-operation contract without matching action names or
carrying worker CLI code in the C kernel. See
[Architecture](../architecture.md) and [the floofclaw floop](floofclaw_floop.md).

`manage_codex` also prepends its action-owned `AGENTS.md` to each delegated
prompt and places the running `fclaw` binary on the child process's `PATH`.
That worker can use `fclaw action list -a` to inspect the exact catalog rendered
for native agents and `fclaw action exec -a --name <action> --args
'<json-object>'` to invoke one through the active runtime owner. The exec
bridge becomes a normal runtime-authored `action_request`; it does not
implement a second action dispatcher.

## `action.json`
<!-- ai: id=action-json-manifest | tasks="Look up every action.json manifest field: id, description, timeout_ms, outside_world, contract, exec, args_schema" | tags="action-manifest, outside-world, timeout-ms" -->

`action.json` is the single source of truth for the action contract:

```json
{
  "id": "write_file",
  "description": "Write UTF-8 text content to a workspace-relative file path. Managed operation: call with op:start.",
  "outside_world": true,
  "args_schema": {
    "type": "object",
    "required": ["op", "path", "content"],
    "additionalProperties": false,
    "properties": {
      "op": {
        "type": "string",
        "enum": ["start"]
      },
      "path": {
        "type": "string",
        "description": "Workspace-relative path to write. Required with op:start."
      },
      "content": {
        "type": "string",
        "description": "File content to write. Required with op:start."
      }
    }
  },
  "exec": ["runtime", "fc_write_file()"],
  "timeout_ms": 0,
  "contract": "managed_operation"
}
```

Runtime-facing fields:

- `id` is matched against model tool intent before the runtime writes
  `action_request.payload.action`.
- `outside_world` marks actions that perform outside-world effects.
- `args_schema` is used for pre-execution argument validation. A call that
  fails it is recorded as `action_rejected` (`invalid_args`) and never
  reaches `action_started`. Any argument the action cannot run without
  belongs in `required`; a description saying "Required" is guidance for
  the model, not enforcement.
- `exec` selects either a subprocess command or a compiled runtime function.
- `timeout_ms` is the action-specific execution timeout.

Model-facing fields:

- `id`, `description`, and the model-facing parts of `args_schema` are rendered
  as a JSON array in the generated available-tools section in LLM prompts.
  Each item has `name`, `description`, and a compact model-facing `args` object.
- `exec`, `timeout_ms`, and `outside_world` are not shown to the model.

Action authors own the complete model-facing description. The engine does not
truncate it or derive a second routing summary. If one agent's complete
eligible catalog cannot fit the prompt boundary, startup fails and names the
source manifest descriptions/schemas or agent catalog that must be smaller.

## Where calling guidance lives
<!-- ai: id=action-calling-guidance | tasks="Verify rule that action usage guidance belongs in action.json descriptions, not prompts" | tags="calling-guidance, manifest-descriptions" -->

**All per-action calling guidance goes in `action.json` — never in an agent
prompt.** The top-level `description` says when to reach for the action and
what to provide; each `args_schema` property `description` carries the format
rules for that field.

If a model calls an action with bad or missing arguments, **that is the
action's bug.** Fix the manifest, not the caller. The registry renders
`description` and `args_schema` to every agent allowed to call it, so one edit
reaches every caller. A prompt patch fixes one agent in one floop and starts a
second source of truth that will drift.

Write field descriptions with an example, not just a format name:

```json
"time_min": {
  "type": "string",
  "description": "list only: earliest event start, as an absolute RFC3339 dateTime like 2026-08-01T18:00:00-05:00. Never a relative word such as \"today\"."
}
```

A real failure this prevents: a work manager called `gcal` with
`time_min: "todayT18:00:00-00:00"` and Google returned `400`. The field's
description said only `RFC3339` — correct, and useless. The neighbouring
`start` field gave a concrete example and was called correctly every time.

See [Philosophy](../PHILOSOPHY.md#actions-own-capability-contracts).

## Args schema
<!-- ai: id=action-args-schema | tasks="Check supported JSON Schema subset, required fields, type coercion, and invalid_args refusal" | tags="args-schema, type-coercion, invalid-args" -->

FloofClaw's runtime validator enforces a deliberately small JSON Schema
subset:

- `type`: `object`, `string`, `number`, `integer`, `boolean`, or `array`.
- `required`: array of required object property names.
- `properties`: object property schemas.
- `additionalProperties`: `false` rejects unknown object properties.
- `enum`: string enum values.
- `description`: model-facing field or property description.
- `items`: item schema for arrays.

An action manifest may carry additional JSON Schema keywords as model-facing
guidance or validate them inside the action itself. The runtime does not treat
keywords outside the list above as an authorization or validation boundary.

If a model omits `args`, the runtime normalizes it as `{}` for schema
validation. If `args` is present but is not an object, the model output
is malformed and no `action_request` is appended.

## Exec forms
<!-- ai: id=action-exec-forms | tasks="Compare intrinsic, shell script, and argv command execution forms in action.json" | tags="exec-forms, action-exec-spec" -->

Subprocess actions use:

```json
"exec": ["bash", "run.sh"]
```

The runtime writes a request JSON object to stdin, runs the command, captures
stdout/stderr under `workspace/runs/<run_id>/action_calls/`, and maps process
exit status plus stdout `{ "result": ..., "error": ... }` to `action_succeeded`
or `action_failed`.

Runtime-function actions use:

```json
"exec": ["runtime", "fc_list_directory()"]
```

The second array item is a stable contract-facing function name. It is resolved
through a compiled runtime action function table, not dynamic symbol lookup.
Runtime functions do not create subprocess artifacts.

## Agent allowlists
<!-- ai: id=action-allowlists | tasks="Configure per-agent action allowlists and explicit all_actions grants in agent.json" | tags="agent-allowlists, all-actions" -->

LLM-visible and runtime-permitted actions are selected in `floops/<floop>/agents/<id>/agent.json`:

```json
{
  "id": "main_claw",
  "executor": "llm",
  "model": { "ref": "responses" },
  "actions": ["write_file", "read_file", "bash", "web_fetch"]
}
```

The scheduler loads these arrays once at startup and resolves registry actions
to numeric slots. Explicit ids are both hard authorization and bootstrap
presentation order. Authorization thereafter is a bit-mask test, while
durable events retain stable string ids. The runtime rejects any request
outside the mask with `action_rejected.reason = "not_allowed"`.

`all_actions` is a special grant-and-presentation sentinel, not a registered
action. It fills the agent's allow mask and expands in place to every loaded
action's complete authoritative description and schema. An agent that should
receive the complete registry therefore needs only:

```json
"actions": ["all_actions"]
```

Expansion preserves exact configuration order and deliberately does not
deduplicate. For example, `["message", "all_actions"]` presents `message`
once explicitly and once again inside the full expansion; that overlap is a
configuration flaw and must be removed from `agent.json`, not hidden by the
renderer.

`action_list` remains an ordinary managed action. Without `name` it returns
the ids authorized by the calling agent's mask. With one returned `name` it
returns that action's complete authoritative `description` and `args_schema`
alongside `"discovered_action": "<id>"` in one result. Restricted agents
receive only their restricted ids. The engine does not rank or automatically
select actions.

### Progressive tool discovery (`bootstrap_actions`)

An `llm` agent may declare optional `"bootstrap_actions"` alongside `"actions"`
in `agent.json`:

```json
{
  "actions": ["all_actions"],
  "bootstrap_actions": ["message", "action_list"]
}
```

`"actions"` remains the hard authorization allowlist (`action_allow_mask`).
Without `"bootstrap_actions"`, every authorized action is sent eagerly at turn
start. With `"bootstrap_actions"`, startup verifies every entry is valid,
non-duplicated, not `all_actions`, and authorized by `"actions"`. Only the
bootstrap actions are rendered initially; when a prior turn inspects an
authorized action through `action_list` with `name`, subsequent turns
deterministically append that action's schema after the fixed bootstrap prefix.
Unauthorized or `force_disabled` actions are never promoted. Keeping the
bootstrap entries first and append-only preserves a byte-identical tool prefix
for provider prompt caching.

The catalog is deterministic text. Put `{{tools}}` once in the stable part of
`prompt.md`, before the changing `{{json}}` input, when provider prefix caching
matters. FloofClaw preserves the bytes and order; whether a provider serves a
cache hit is provider behavior, not an engine guarantee.

## Deployment `force_disable`
<!-- ai: id=action-force-disable | tasks="Disable actions deployment-wide via config/floofclaw_config.json force_disable" | tags="force-disable, deployment-disable" -->

The allowlist is the floop author's control: which actions this agent may
use. `force_disable` in `config/floofclaw_config.json` is the operator's:
which actions this deployment currently runs.

```json
"force_disable": ["web_read", "gcal"]
```

Entries are action ids (`action.json` `id`), never directory groupings. A
masked action stays registered, so floop allowlists that name it keep
loading and keep declaring intent — disabling an action while working on it
never requires editing a floop. The mask is applied everywhere the model
could meet the action: it is omitted from every rendered catalog (including
`all_actions` expansion and `action_list` results), and a call that arrives
anyway is rejected with `action_rejected.reason = "force_disabled"`. The
gateway states each masked action once at startup:
`gateway: action web_read force_disabled (config)`.

The operator surfaces are exempt: `fclaw action list` shows the whole
registry with `"force_disabled": true` stated per masked entry, and
`fclaw action exec` runs a masked action directly — that is how setup gets
verified before its id is removed from the list.

An id the registry does not hold is inert — an absent action needs no
disabling — so one list travels unchanged across deployment branches.

The shipped config lists every bundled action that cannot work before
operator setup (a built helper, credentials, or an installed worker CLI).
Complete the setup described in the action's `SETUP_<NAME>.md` or README,
then delete the id from the list to enable it.

## Request lifecycle
<!-- ai: id=action-request-lifecycle | tasks="Trace action_request, action_started, action_succeeded, action_failed, and ambiguous_completion crash recovery" | tags="action-lifecycle, action-request, action-started, ambiguous-completion-action" -->

Agents emit model-facing tool intent as a call:

```json
{
  "calls": [
    {
      "name": "write_file",
      "args": {
        "task_id": "task_run_001_000002",
        "op": "start",
        "path": "note.txt",
        "content": "hello"
      }
    }
  ]
}
```

Ordinary task-bound calls include an existing `task_id` from trusted task
input. A controller configured with `"bind_task":"open_work"` is narrower:
the runtime selects the exact same-context open task and `work_rev`, injects
that trusted binding, and rejects model attempts to replace it. A
`work_consequence` gate invokes that controller only for a correlated
selection result. The retained selected-task compatibility processor may
instead return simple `{"tool":...}` intent; no shipped modern floop depends
on it.

The runtime validates readiness, strips task linkage before action-schema
validation, stamps linkage onto the durable `action_request`, then emits one
of:

- `action_rejected` for pre-execution refusal.
- `action_started` followed by `action_succeeded` for success.
- `action_failed` before `action_started` when subprocess artifact preparation
  or executable validation fails. Process launch and execution failures occur
  after the checked, synchronous `action_started` claim.

V1 rejection reasons are:

- `unknown_action`: not loaded from an enabled area.
- `not_allowed`: action exists, but the source agent allowlist does not permit it.
- `invalid_args`: normalized arguments failed the action's `args_schema`.

For an `llm` agent, `unknown_action` and `invalid_args` are also checked
before the turn commits: the call is never recorded, and the agent's bounded
output repair receives the exact registry or schema rejection instead (see
[LLM output repair](floops.md#llm-output-repair)). The runner's checks above
remain the authority for every source, including `fclaw action exec` and
script and native agents.
- `outside_world_denied`: reserved for outside-world policy denial.
- `duplicate_terminal_request_id`: an already-terminal request id was seen
  again; the runtime records this instead of silently ignoring it.
- `duplicate_equivalent_action_call`: the same source, action, args, and work
  binding are already in flight. A completed equivalent call is memoized from
  its recorded terminal outcome under the new request id rather than executed
  again.

### Task working-memory sidecar

`working_memory_append` is the one task-working-memory mutation. Its content
argument is only `working_memory`; task identity remains routing metadata.
The task reducer appends the opaque text in event order and the runtime never
interprets, replaces, deletes, or compacts it.

A controller bound with `bind_task: "open_work"` may return this sidecar plus
one ordinary action. Normalization validates both calls, orders the sidecar
first even when the model returned it second, and omits `work_rev` and
`trigger_event_id` from the sidecar request. It therefore neither competes
with nor increments the controller's semantic selection and repair budgets.

`action_result` is no longer emitted. All normal agent executors use the same
authority boundary: they emit call intent only, and the runtime stamps durable
IDs, trusted `source`, and lifecycle events.

At the untrusted model boundary, a call object may use `action` as a safe alias
for the canonical `name` field. The normalizer accepts exactly one of those
keys, never both, and still rejects every other non-intent key. Raw provider
bytes remain unchanged in artifacts; durable events always use the canonical
runtime-owned action field.

Inside `args`, key names are the action's business: an `action_request`
nests `args` beside the runtime's own `request_id`, `run_id`, and
`task_id`, so an action may declare an argument called `event_id` or
`source` and receive it verbatim. The runtime's names (`event_id`,
`run_id`, `request_id`, `job_id`, `source`, `created_by`, `work_rev`) are
refused only where the args object becomes a runtime payload itself —
`task.create`, `task.update`, and the `memory.*` calls — and a bound work
controller may not assert `work_rev` or `trigger_event_id` inside `args`,
because the runtime stamps both from its trusted work binding. Each
rejection names the offending key. `task_id` is the one key read out of
`args` on every call, as the task binding.

Successful data is not projected into task artifacts. A data-returning
managed action publishes a later `operation_result`, and the floop's configured
agent turn decides what to message, note, or do next. OpenClaw routes that
later turn to the same `main_claw`; FloofClaw routes it to the bound
`work_manager`, whose terminal decision then carries the selected result text
to `result_manager`.
Ordinary managed-action failure or rejection also returns through the
correlated `operation_result` continuation. Failed task-bound actions retain
one narrow diagnostic path: the runtime may append tool, reason, and error
context to the task through a runtime-owned `task_updated` event. That failure
record is for debugging, not a second result channel.
The runtime stamps the diagnostic artifact with the exact bound `work_rev`;
agent-facing task projections expose retained artifacts under separate
`current` and `historical` arrays by comparing that stamp with the task's
current revision.
For the shipped FloofClaw manager, a result turn may record affair evidence
but cannot close the affair; closure belongs to a later `affair_review` turn
with active review context.

### Bound work consequences and recovery

A trigger-bearing controller selection is synchronously committed before it
can enter the dispatch queue. Its terminal action result, failure, or
rejection becomes a correlated `work_step_result` or `operation_result`
consequence with the originating task, `work_rev`, `request_id`, action,
trigger, and source event. The reducer-owned work-step ledger allows at most
eight semantic selections in one external work lineage. The bound controller's
agent packet owns `work_policy.max_repair_attempts` (default `1`, accepted
range `0` through the engine safety ceiling of `8`). A rejected or failed
selection may receive another repair while that configured budget remains.
Exceeding either the semantic bound or the configured repair budget appends
`work_blocked` mechanically before another model invocation.

A controller-selected `work` revision inherits both counters. Only a new
external revision resets them. On cold recovery, an outside-world request
without `action_started` remains launchable under its stable request id. Once
`action_started` is durable and no terminal can be proven, the runtime never
replays or infers success: it records `ambiguous_completion` and blocks the
current bound revision. This conservative recovery behavior is why
`outside_world` must describe the manifest honestly.

### Local actions are replayed, so their effects are keyed

An `outside_world: false` action is the other half of that rule: a started
request with no terminal stays launchable and recovery dispatches it again
under the same request id. That is only safe if a second dispatch cannot
repeat an effect the first one committed, and for every durable mutation the
effect is an appended event that survives the crash whether or not its
terminal did.

Every mutating runtime intrinsic therefore stamps its `request_id` into the
event it appends and consults `rt_action_committed_effect` first. When the
effect is already committed the replay appends nothing and returns the
committed answer with `"recovered": true` — the affair that was opened, the
deadline that was chosen, the task and revision that exist. The alternatives
are all worse than they look: a duplicated note is visible noise, a
duplicated counter delta is a number that is quietly wrong, a replayed
`defer` silently pushes a review out by however long the gateway was down,
and a replayed `work` create mints a second task from the run's event
counter — after which every later `work` call in that context fails as an
ambiguous revision target.

This is a contract for new local actions, not just a property of the
existing ones. An `outside_world: false` action whose effect is not keyed to
its request id is a durability defect, and
`tests/integration/test_local_action_replay.c` covers both halves of the
crash window — the effect not yet applied, and the effect applied without a
terminal — for each mutation class.

## `run.sh` Contract
<!-- ai: id=action-run-sh-contract | tasks="Implement stdin/stdout JSON envelopes, error fields, exit codes, and secret injection for subprocess actions" | tags="run-sh-contract, stdin-json, action-secret-broker" -->

Subprocess actions read one JSON object from stdin:

```json
{
  "request_id": "actionreq_run_042_000005",
  "action": "bash",
  "args": {
    "op": "start",
    "cmd": "printf hello"
  },
  "run_id": "run_042",
  "task_id": "task_run_042_000002",
  "call_id": "001_actionreq_run_042_000005",
  "artifacts": {
    "body": "runs/run_042/action_calls/001_actionreq_run_042_000005.body.html"
  }
}
```

The runtime also sets `FCLAW_WORKSPACE_ROOT` for subprocess actions. Paths in
the JSON envelope are workspace-relative; actions must not hardcode the current
workspace directory name into inputs or outputs.

### Secrets

Legacy read-only action credentials are injected as plain environment
variables the action names *without any prefix*:

```sh
: "${CLIENT_ID:?}" "${CLIENT_SECRET:?}" "${REFRESH_TOKEN:?}"
```

The operator stores each one under the action's own namespace:

```sh
printf '%s' "$CLIENT_ID" \
  | ./bin/fclaw auth set-stdin -h action:<action_id>:client_id
printf '%s' "$CLIENT_SECRET" \
  | ./bin/fclaw auth set-stdin -h action:<action_id>:client_secret
printf '%s' "$REFRESH_TOKEN" \
  | ./bin/fclaw auth set-stdin -h action:<action_id>:refresh_token
```

Before `exec`, the runtime enumerates `action:<this action's id>:*`, strips the
prefix, uppercases what remains, and sets it in the child's environment.
For a legacy environment-backed action, `action:example:client_id` becomes
`$CLIENT_ID` inside that action's subprocess.

**The action never names its own namespace, so it cannot reach another's.**
The prefix is built by the runtime from the id it dispatched, not from
anything the action supplies. `gcal` cannot read `action:another_action:*`, cannot
read provider keys like `gemini_key`, and cannot sweep the store: an empty or
path-bearing prefix is rejected by the same charset check that guards whole
keys.

Secrets live at `secrets/<key>`, mode 0600, gitignored. They are never written
to the run dir, the event log, or trace artifacts.

Actions that need credential rotation declare both an action-owned operator
entry point and the private broker:

```json
{
  "private_credentials": true,
  "operator_exec": ["bash", "auth.sh"]
}
```

The runtime then suppresses environment injection and passes a private
full-duplex `FCLAW_SECRET_FD`. The generic broker supports validated suffix
read, list, atomic set, and delete operations only below the resolved action's
`action:<id>:` namespace. The parent stamps the registry identity; the child
cannot choose a sibling namespace. Values have fixed size limits and never
travel through argv, stdout, stderr, events, traces, or workspace files.

The trusted operator surface uses the same registry definition and broker:

```sh
fclaw action auth -h --name <action> -- <action-owned arguments>
```

The runtime knows only how to resolve and execute that entry point. Command
names, OAuth flows, account policy, and sanitized diagnostics remain owned by
the action.

Do **not** source `.env` files into the gateway to supply action credentials.
That puts every action's secrets in every action's environment, and it fails
silently and totally the first time someone starts the gateway without the
extra step. New mutable credential integrations should use the private broker;
existing read-only integrations may retain scoped environment injection.

### Config

Non-secret deployment settings — an ssh host, a mail profile, a base URL —
are **declared** in `action.json` and **supplied** by the deployment.

Declare the names in the manifest. Values never go here:

```json
"config": [
  {"name": "SERVICE_BASE_URL", "description": "service endpoint", "required": true},
  {"name": "SERVICE_PROFILE", "description": "local profile",     "required": false}
]
```

Supply the values in `config/floofclaw_config.json`, keyed by action id:

```json
"actions": {
  "my_action": {
    "SERVICE_BASE_URL": "https://service.example.test",
    "SERVICE_PROFILE": "example"
  }
}
```

The runtime sets each resolved name in the action's environment, so `run.sh`
reads `$SERVICE_BASE_URL` and never learns where the value came from.

**Why the split:** an action can be shared across deployments. A concrete
endpoint is a fact about *one install*, not about the action. The manifest says
what the action *needs*; the deployment says what it *points at*.
The test is whether the value would be identical for someone else who
installed the action: `timeout_ms` yes, your ssh host no.

A **required** name with no supplied value fails the call loudly with
`config_missing`, naming the config path to fix. It does not start the action
and let it misbehave.

Config names must be `[A-Z0-9_]`. A name that looks like a credential
(`*SECRET*`, `*TOKEN*`, `*PASSWORD*`, `*API_KEY*`, …) is **rejected at load**:
manifests are shipped, shared, world-readable code, so secrets belong in the
action's secret namespace above, not here.

Per-call values the model chooses — a recipient, a message body — are neither
config nor secrets. Those are `args_schema` args.

Subprocess actions write one JSON object to stdout:

```json
{
  "events": [],
  "result": {
    "stdout": "hello",
    "stderr": "",
    "exit_code": 0
  },
  "error": null
}
```

`events` is reserved for future expansion. Today, the runtime preserves raw
stdout as an artifact and trusts only `result` and `error` body content when
emitting durable terminal events. For subprocess actions, the process exit status
decides success or failure.

### Result size limits

The serialized result of a subprocess action must fit in `RT_LARGE` (a
4096-byte C buffer, including its terminating NUL). Larger ordinary payloads
are refused: the runtime emits `action_failed` with error
`result_too_large: N bytes exceeds max 4096`, calls `rt_narrate` so the ops
channel logs the refusal, and preserves raw stdout on disk in
`workspace/runs/<run_id>/action_calls/*.output.json` for forensics. For a
managed-operation result, the runtime first attempts to salvage the small
contract fields `status` and `handle`, plus bounded `text` when present. A
successful salvage emits an `action_succeeded` result containing those fields
plus `_salvaged:true`; the full output remains in the artifact. Missing or
oversized required contract fields use the same loud failure path as an
ordinary result.

The operation driver may forward at most 8192 decoded bytes from a terminal
managed operation's `text` or `final` field. Its correlated event and bus
payloads each have a fixed 16384-byte cap. `action_list` checks the first cap
before returning a definition, so a named action contract arrives complete in
one result or the discovery call fails loudly; it is never silently truncated
or paginated.

This is a design cap, not a memory constraint. Data returned through a managed
operation enters an LLM prompt on a later turn, so small results are the
discipline that keeps prompt cost and context usage predictable. Managed-op
contract fields (`status`, `handle`, `text`) all fit easily; the cap only
bites when an action author stuffs redundant structured data into the
result alongside the human-facing text.

For big data — a fetched page, a query result, a report — write it to a
workspace file and return a pointer + short excerpt.
`actions/common/http_call/run.sh` is the current canonical example: it
writes the body to `artifacts.body` and returns

```json
{
  "url": "...",
  "status": "finished",
  "handle": "http_call_example",
  "http_status": "200",
  "body_artifact": "body.txt",
  "body_excerpt": "first 1200 chars",
  "body_bytes": 4531234
}
```

The LLM sees the excerpt, decides whether it needs more, and calls
`read_file` with the pointer (with `offset` / `length` for pagination).
For multi-step research, use a managed-op action shaped like `manage_codex`
that summarizes internally to a small `text` field — its working notes live
under `workspace/logs/codex_ops/<op_id>/` (or the corresponding adapter-owned
operation directory). The terminal result carries the operation's `log_dir`
when follow-up inspection is needed.

## Add an Action
<!-- ai: id=action-add-walkthrough | tasks="Step-by-step recipe for authoring, testing, and enabling a new action directory" | tags="author-action, new-action-recipe" -->

### 1. Pick the action ID and location

Use a stable, lowercase action id such as `write_file`, `read_dir`, or
`web_fetch`. Put shipped runtime actions under `actions/core/<id>/`. Any other
directory under `actions/` works exactly the same way — there is nothing to
register — as long as the id does not collide with an existing action.

The directory must contain `action.json`. Subprocess actions also contain
`run.sh`. Runtime-function actions do not need `run.sh`.

### 2. Write `action.json`

Every enabled action contract needs these fields:

```json
{
  "id": "my_action",
  "description": "Do one clear thing.",
  "outside_world": true,
  "args_schema": {
    "type": "object",
    "required": ["name"],
    "additionalProperties": false,
    "properties": {
      "name": {
        "type": "string",
        "description": "Name to process."
      }
    }
  },
  "exec": ["bash", "run.sh"],
  "timeout_ms": 30000
}
```

Keep the schema small and explicit. Use `additionalProperties: false` unless
the action intentionally accepts open-ended JSON. Descriptions are model-facing,
so they should explain what each argument means without mentioning runtime
implementation details.

### 3. Choose an execution form

For a subprocess action:

- Set `exec` to `["bash", "run.sh"]`.
- Make `run.sh` executable.
- Read one request JSON object from stdin.
- Return one JSON object on stdout containing `result` and `error`.
- Exit `0` for success and nonzero for failure.
- Do not emit durable runtime events from the script. `events` is reserved and
  ignored for truth today.
- Take the deadline from `FCLAW_ACTION_TIMEOUT_MS`, not a constant. The
  kernel exports the manifest's own `timeout_ms` and kills the job at it, so
  a script that enforces a different number can only disagree.
- If the action executes anything — a shell command, a patch, a fetch —
  confine its writes. See below.

### Deadlines and confinement for executing actions

An action that runs another program is the one place a model's output
becomes local execution, so two rules apply to it that do not apply to a
manifest-only action. Both live in `actions/common/_lib/sandbox.sh`, which
every such action sources; the kernel stays ignorant of both.

**One deadline.** `timeout_ms` is what the kernel kills the job at. It
arrives in the child as `FCLAW_ACTION_TIMEOUT_MS`, and
`fclaw_action_timeout_s` derives the command's own budget from it, reserving
a few seconds so the script reports a clean timeout instead of being
SIGKILLed mid-write. A managed-operation action also declares
`default_timeout_ms` / `max_timeout_ms`: those are the backstop for a result
that never arrives, so they belong just above the job deadline, not an order
of magnitude above it.

**Write confinement.** `fclaw_sandbox_argv` returns the argv prefix that
confines writes to the workspace — `sandbox-exec` on macOS, `bwrap` on
Linux. Reads and execution stay unrestricted; scratch space is a
per-invocation directory inside the workspace that `TMPDIR` points at. It
fails closed: with no mechanism available the action refuses rather than
running unconfined, and the operator opts out deliberately by setting
`actions.<id>.sandbox` to `"off"`, which the manifest declares as ordinary
action config so a model cannot reach it. `SECURITY.md` states what this
does and does not protect against.

For a runtime-function action:

- Set `exec` to `["runtime", "fc_name()"]`.
- Register the stable manifest-facing function name in the compiled runtime
  action function table in `runtime/action_runtime.c`.
- Keep the function name stable even if the internal C function changes later.
- Do not add subprocess-only files or artifact assumptions.

### 4. Add the action to agent allowlists

Add the action id to each `floops/<floop>/agents/<id>/agent.json` `actions`
array that should be allowed to see and call it. The registry only says the
action exists; explicit entries control bootstrap visibility and permission.
Agents deliberately configured with `all_actions` receive it in the expanded
catalog. A loaded action outside the resolved mask is rejected
as `not_allowed`.

Do not hand-document the new tool in `prompt.md`. LLM tool docs are generated
from `action.json` and the agent allowlist.

### 5. Store any secrets it needs

If the action reads credentials, store them under its namespace and put the
exact commands in the action's own `SETUP_<NAME>.md` so an operator can
copy-paste them:

```bash
printf '%s' '<value>' | ./bin/fclaw auth set-stdin -h action:my_action:api_key
```

The action reads `$API_KEY`. See [Secrets](#secrets) for the scoping rules.

### 6. Validate it

Run the direct subprocess smoke for `run.sh` actions:

```bash
printf '%s\n' \
  '{"request_id":"x","action":"my_action","args":{"name":"Ada"},"run_id":"manual"}' \
  | ./actions/mine/my_action/run.sh
```

Then run registry and end-to-end checks:

```bash
./bin/fclaw actions -h
make test
```

## Managed-operation contract
<!-- ai: id=managed-operation-contract | tasks="Implement data-returning managed_operation actions, completion tokens, deadlines, and operation_result wakes" | tags="managed-operation, operation-result, completion-token" -->

An action that runs detached external work declares it in
`action.json`:

```json
{ "contract": "managed_operation" }
```

A managed-operation manifest also declares its completion deadline policy:
`default_timeout_ms` (required) and optionally `max_timeout_ms`. A statically
configured floop may shorten the deadline (`operation_timeout_ms` in
`loop.json`); nothing may extend it past the action's maximum.

`start` returns `{"status":"running","handle":"..."}` (or `finished`
immediately). `handle` is the WORKER's own identity — a PID, a provider job
id — recorded as kill/query metadata only. Durable identity is the runtime's
preallocated operation id, and completion travels through the bus completion
contract: before the action executes, the runtime places
`FCLAW_OPERATION_ID`, `FCLAW_COMPLETION_TOKEN`, `FCLAW_ACTION_ROOT`, and
`FCLAW_BIN` into the trusted child environment (never argv, never the
persisted stdin envelope, never model-visible text). When the detached
worker's result is durable, it submits exactly one claim:

```text
"$FCLAW_BIN" operation complete -a --result-file <bounded-json>
```

(or `--status succeeded|failed --text "..."`). The helper writes a durable
bus envelope and knocks the wake socket; it works even while the gateway is
stopped, and duplicate invocations are safe. A worker that spawns its own
waiter process should detach it with `fclaw internal detach -- <cmd...>` so
it survives the action's timeout and gateway shutdown. Delegates may expose
additional schema ops such as `abort` or `status`; those are adapter
features layered on the same contract. `text` is opaque result prose. The
kernel's operation driver records, terminalizes, and publishes results for
any contract-declaring action without knowing its id — see
[the floofclaw floop](floofclaw_floop.md). `manage_codex` and `manage_claude`
implement it; the fake adapters in the acceptance tests prove the
handler is swappable by config alone.

### Result routing

Every action writes its ordinary start and terminal lifecycle into the source
run. What happens next is declared by the floop and action contract:

- A fire-and-forget call may end at its terminal action event. When a bound
  work controller selected it, that terminal also publishes a correlated
  `work_step_result`, so the exact controller decides whether to continue,
  complete, or block.
- A data-returning action declares `managed_operation`. Its immediate or
  detached terminal result publishes exactly one correlated
  `operation_result`; the floop routes that event to the configured agent.

There is no hidden same-run result pickup. If an agent needs fresh external
data before it can answer—current prices, URL contents, a database lookup, or
a worker report—use a managed-operation action rather than prefetching data in
the kernel.

The managed-operation flow is:

1. An agent calls the action with `op:"start"`.
2. Fast work may return `finished` immediately; slow work returns `running`
   and later submits its durable completion claim. The manifest deadline
   bounds a worker that never reports.
3. The runtime terminalizes the operation and publishes `operation_result`.
4. The floop's gated agent consumes that result. In `floofclaw`, a bound
   `work_manager` evaluates it before a terminal outcome reaches
   `result_manager`.

`web_read` and the bounded file/HTTP actions are synchronous examples that
can return `finished` from `start`. `manage_codex` is the canonical async
example: a real detached process whose supervising runner verifies the
result and submits the completion claim itself.

`manage_codex` starts in FloofClaw's runtime workspace unless the action call
explicitly sets `"root":"project"`. Deployments may opt into that second
root with:

```json
{
  "actions": {
    "manage_codex": {
      "allowed_project_root": "/absolute/app-private/projects"
    }
  }
}
```

The configured directory is canonicalized once when the action registry
loads. For `root:"project"`, `cwd` remains relative and must resolve to an
existing directory at or beneath that root after symlink resolution. Missing
configuration, absolute paths, empty/dot-dot components, sibling-prefix
tricks, and symlink escapes fail before Codex launches. Operation prompts,
stdout, stderr, exit status, final text, and state remain under
`workspace/logs/codex_ops/`; project files do not move into the clearable
runtime workspace. Existing calls that omit `root` retain workspace-only
behavior.

Deployments may also pin the Codex model for this action:

```json
{
  "actions": {
    "manage_codex": {
      "model": "gpt-5.6-luna"
    }
  }
}
```

When `model` is omitted, FloofClaw passes no model flag and Codex uses its own
configured default. The model is deployment config, not an action argument, so
the calling floop or model cannot change it per request.

Both managed coding workers let the calling model choose `permission_mode` for
each `op:"start"`, but deployment config sets the upper bound:

```json
{
  "actions": {
    "manage_codex": { "max_permission_mode": "safe" },
    "manage_claude": { "max_permission_mode": "safe" }
  }
}
```

The modes are ordered `safe`, then `dangerous`. The ceiling defaults to
`safe` when omitted. A `dangerous` request under a `safe` ceiling becomes a
durable `action_rejected` event with `reason:"permission_ceiling"`; validation
happens before `action_started`, the operation directory, or the external
process. Raising a ceiling to `dangerous` permits either request but never
promotes a `safe` request: Codex still receives its workspace-write sandbox,
and Claude still runs without its permission-bypass flag. Set the ceiling to
`dangerous` only for a deployment where that specific worker is trusted to
bypass its normal protections.

**Prefer this over engine surgery.** If a feature is tempting you
to add a periodic tick that stashes data into the LLM's input
projection, or to hard-code a lookup table into a C reducer — stop
and write a managed-operation action first. The two-turn UX cost
is real but small, and the surface stays entirely in config +
scripts. The engine-vs-config principle bites hardest exactly
here, because prefetch/reducer patches feel small until three of
them stack.
