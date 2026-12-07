# CLI Reference (current runtime)
<!-- ai-doc: category=reference | tasks="Exact flags, exit codes, and JSON/human shapes for every public fclaw subcommand" | tags="cli-reference, fclaw-cli, subcommands" -->

Top-level usage:

```text
fclaw [--root <dir>] [--dir <dir>] <command> [...]
fclaw run [-a|-h] [--floop <name>] [--text] TEXT
fclaw action list [-a|-h]
fclaw action exec [-a|-h] --name <action> --args '<json-object>'
fclaw action auth [-a|-h] --name <action> -- <action-owned arguments>
fclaw operation complete [-a|-h] [--operation-id <id>] [--token <token>] (--result-file <json> | --status <s> [--text <t>])
fclaw policy decide [-a|-h] [--id <id>] [--token <token>] --decision allow|deny [--reason <text>]
fclaw policy list [-a|-h] [--all]
fclaw task cancel [-a|-h] <task_id>
fclaw replay [-a|-h] <event_log.jsonl>
fclaw view [-a|-h] [-f] [-d] <run_id|run_dir>
fclaw usage [-a|-h] [--agent <id>] [--profile <id>]
fclaw cacheview [-a|-h] --agent <id> [-n <count>] [--run <run_id> [--call <seq>] | --list]
fclaw auth set|set-stdin|get|delete|header [-a|-h] <endpoint> [...]
fclaw bus publish|reserve|log [-a|-h] [...]
fclaw affair create|list|pause|resume|close|review|schedule [-a|-h] [...]
fclaw gateway start|run|status|stop|reload [-a|-h] [...]
fclaw -i [-a|-h] [--floop <name>]
fclaw channel cli|ws|irc [-a|-h] [--floop <name>]
fclaw clear [-a|-h] [--yes]
fclaw actions|adapters|floops|setup [-a|-h]
fclaw config get|set|enable|disable [-a|-h] <key> [<value>]
fclaw mcp sync|secret [-a|-h] [...]
fclaw --version|-v [-a|-h]
```

Top-level dispatch and the summary live in `runtime/main.c`; each command's
parser and behavior live in the matching `runtime/*_cli.c` or channel/runtime
module.

### Runtime root (`--root` / `FCLAW_ROOT`) and project directory (`--dir` / `FCLAW_PROJECT_DIR`)

`fclaw` can be invoked from any directory on disk:

- **FloofClaw root** (`config/`, `floops/`, `actions/`, `workspace/`, `.fclaw/`)
  resolves in order: `--root <dir>`, `$FCLAW_ROOT`, current working directory
  (when it contains `config/floofclaw_config.json` or `floops/`), or the
  executable's parent directory (when `<exe>/../floops/` or `<exe>/floops/`
  exists). Commands needing a runtime root fail loudly with `root_not_found`
  if none matches; invalid `--root` or `FCLAW_ROOT` values fail loudly with
  `invalid_root`. (`FCLAW_HOME` remains dedicated to relocating the secret
  store at `<FCLAW_HOME>/secrets/`.)
- **Target project directory** (`--dir <dir>` or `$FCLAW_PROJECT_DIR`): when
  invoked outside `FCLAW_ROOT` (or with explicit `--dir <dir>`), project-facing
  actions (`read_file`, `read_dir`, `write_file`, `rotate_file`, `bash`,
  `apply_patch`, `git_github`, `git_worktree`) confine reads, writes, and shell execution to
  that project directory while durable runtime state (`runs/`, `memory/`,
  `bus/`, `logs/`, scratch temp dirs) stays under `FCLAW_ROOT/workspace/`. When
  invoked inside `FCLAW_ROOT` with no `--dir`, actions confine to
  `FCLAW_ROOT/workspace/` as before. Invalid `--dir` values fail loudly with
  `invalid_dir`.
- Caller-relative paths passed to `replay <file>`, `view <run_dir>`, and
  `operation complete --result-file <file>` resolve against the caller's
  original directory before entering `FCLAW_ROOT`.

## Output contract
<!-- ai: id=cli-output-contract | tasks="Verify -a default JSON/JSONL, -h human output, conflict exit status, and stdout/stderr split" | tags="output-contract, agent-mode, human-mode" -->

Every public command has the same two output modes:

| flag | output |
|---|---|
| `-a` | compact agent output: JSON for one result, JSONL for a stream |
| `-h` | formatted, colored human output |

Omitting both flags is exactly equivalent to `-a`. Supplying both is an
error. This makes the shortest spelling the token-efficient, composable one:

```bash
./bin/fclaw actions                    # compact JSON (default / -a)
./bin/fclaw actions -a                 # the same compact JSON
./bin/fclaw actions -h                 # colored operator table
```

Agent mode keeps machine data on stdout and may also put a diagnostic on
stderr when a command fails. Human mode is for terminal use. The private
`fclaw internal …` child-process interface is not a public CLI and is outside
this presentation contract.

The old `-c`/`--color` and `gateway status --json` spellings are retired; use
`-h` and `-a` respectively. Unknown legacy flags fail instead of creating
command-specific exceptions to the shared rule.

---

## `fclaw run [-a|-h] [--floop <name>] [--text] TEXT`
<!-- ai: id=cli-run | tasks="Run one synchronous message through a live gateway or embedded runtime and check exit codes 0/1/2" | tags="fclaw-run, exit-codes" -->

Submit one user message and print the matching delivery. This is a
wrapper around the same runtime-owner path as channels:

- if the gateway is running, `run` follows its floop, checks any explicit
  floop assertion, then publishes to the bus and waits for the gateway-owned
  delivery
- if no gateway is running, `run` hosts an embedded single-process
  runtime owner, publishes the same bus envelope, drives the scheduler,
  and waits for the same delivery shape

```bash
./bin/fclaw run --text "hello"
./bin/fclaw run -h "hello"
```

The first form emits one compact object with `run_id`, terminal `status`, and
`result`. The second renders those fields with colored labels and, when running
embedded (no live gateway), streams incremental `assistant_text_delta` chunks
live to stdout before reconciling cleanly against the durable delivery (same
for embedded `fclaw -i -h`). `-a` stdout stays pure compact JSON/JSONL with no
incremental fragments.

With no gateway active, `--floop` selects the embedded owner. With a live
gateway, omitting `--floop` follows the gateway's active floop and an explicit
matching value asserts that the expected owner is running. A conflicting
value exits before publishing the message and names both floops plus the fix:
`./bin/fclaw gateway reload -h --floop <name>`.

When no gateway is active and `--floop` is omitted, the embedded owner reads
`default_floop` from `config/floofclaw_config.json`; the committed fresh-clone
value is the mock-backed `hello`. `floofclaw`, `assistant`, `coder`, and `watchdog` are
provider-backed product bundles. `fast` and `thrash_cap` are
test/performance fixtures, not newcomer loops. If the config file is missing,
malformed, or has no nonempty `default_floop`, the compiled fallback is
`floofclaw`.

No command path allocates run IDs directly; the runtime owner creates
and advances runs after consuming events.

### Exit status

`fclaw run` reports either the run's terminal state or a pre-run refusal:

| code | meaning |
|---:|---|
| `0` | `run_done` — the printed `result` is the reply |
| `2` | `run_failed`, or a pre-run `workspace_task_id_collision` refusal; the printed `result` explains which |
| `1` | no terminal delivery, a setup/I-O error, or a live-gateway `--floop` conflict before the run started |

Scripts can rely on `set -e` catching either hard refusal. A script that needs
to distinguish a failed run from a pre-run collision must inspect the printed
result and whether a run ID was assigned; exit status `2` alone does not make
that distinction. A failed agent-input build preserves its typed error and
diagnostic in the result; the floop step id is used only when no more specific
run error exists.

## `fclaw action list | exec | auth`
<!-- ai: id=cli-action | tasks="List actions, execute one action directly with JSON args, or run action-owned auth flow" | tags="fclaw-action, action-exec, action-auth" -->

Discover and invoke the runtime's installed actions from a managed worker or
another command-line client:

```bash
fclaw action list -a
fclaw action exec -a --name read_file \
  --args '{"op":"start","path":"notes/today.txt"}'
fclaw action auth -h --name gcal -- status personal
```

`action list` loads the normal action registry and prints the same
manifest-backed catalog rendered into agent `{{tools}}` prompts. The output
contains each available action's name, description, and JSON argument schema.
It does not maintain a separate CLI catalog.

`action exec` accepts one action name and a JSON object (default `{}`), then
publishes an `action_exec` envelope to the active runtime owner. Intake turns
that envelope into an ordinary `action_request`; the normal action runner owns
lookup, argument coercion and validation, config and secret injection,
dispatch, result extraction, and terminal event recording. The command prints
the action result JSON and exits `0` for `action_succeeded`; rejection,
failure, timeout, or malformed input exits nonzero.

A gateway or embedded runtime owner must be active to consume the request.
Managed Codex processes already run beneath an active owner and receive both
commands in their injected worker instructions. No authentication token is
required by this local bridge.

`action auth` does not publish model work. It resolves the named action through
the same installed registry, then runs the manifest's optional
`operator_exec`. The executable receives the operator arguments after `--`
and a private action-scoped credential channel. OAuth consent, redirect URLs,
and destructive account maintenance therefore remain trusted terminal work;
they are never routed through chat or model text. Each action documents its
own stable operator syntax. In default/`-a` mode the command captures the
operator process and emits one compact object containing `ok`, `exit_code`,
`stdout`, `stderr`, and a truncation marker. Use `-h` for an interactive OAuth
or other operator session.

## `fclaw operation complete`
<!-- ai: id=cli-operation-complete | tasks="Submit a detached managed-operation completion claim with operation_id and token" | tags="fclaw-operation-complete, completion-claim-cli" -->

The action-facing managed-operation completion helper. A detached worker (or
its supervising runner) submits its terminal result through the ordinary bus:

```bash
fclaw operation complete -a --result-file result.json
fclaw operation complete -a --status succeeded --text "done"
```

`--operation-id` and `--token` default to `FCLAW_OPERATION_ID` and
`FCLAW_COMPLETION_TOKEN`, which the runtime places in the trusted child
environment when it launches a managed action. A `--result-file` must be a
JSON object with `status` (`succeeded` | `failed`) and an optional bounded
`text`; result text over the bounded cap fails loudly rather than
truncating. The helper accepts no routing, correlation, event ids, run ids,
request ids, task revisions, or timestamps — the runtime stamps all of those
from its durable operation record at intake.

Publication is a durable inbox envelope plus a best-effort wake knock, so it
works while the gateway is stopped; the claim is admitted after restart.
Duplicate invocations are safe: idempotent admission and the operation
store's terminal gate absorb them. A wrong token, unknown operation id, or
already-terminal operation is rejected into
`workspace/logs/rejected_events.jsonl` without creating any run.

Subprocess actions that need a long-lived local waiter should detach it with
`fclaw internal detach -- <command...>` (double fork + `setsid`, stdio to
`/dev/null`), so the waiter survives the action's own timeout, gateway
shutdown, and Ctrl-C.

## `fclaw policy decide` / `list`
<!-- ai: id=cli-policy | tasks="Submit a one-shot external policy decision (allow or deny) or list deferred policy decisions without exposing tokens" | tags="fclaw-policy, policy-decide, policy-list" -->

Resolves or inspects actions deferred by a configured external policy gate (see
[Generic policy gates](policy-gates.md)):

```bash
fclaw policy list -a
fclaw policy list -h --all
fclaw policy decide -a --id <decision_id> --token <token> --decision allow --reason "approved"
fclaw policy decide -h --id <decision_id> --token <token> --decision deny --reason "blocked"
```

- `--id` and `--token` default to `FCLAW_POLICY_DECISION_ID` and
  `FCLAW_POLICY_TOKEN` when called from a gate-owned helper environment.
- `policy decide` publishes a narrow `policy_decision_claim` envelope through
  the bus (durable even when the gateway is stopped). On `allow`, the runtime
  burns the one-shot token and executes the exact frozen action and arguments
  without another LLM turn; on `deny`, it records `policy_resolved` (`deny`).
- `policy list` reads `workspace/memory/state/policy_pending.json` and emits
  pending decisions (or all retained records with `--all`) without ever
  printing secret tokens.

## `fclaw replay <event_log.jsonl>`
<!-- ai: id=cli-replay | tasks="Replay one run's event_log.jsonl offline to inspect rebuilt state" | tags="cli-replay, replay-command" -->

Re-run the reducer over an event log and print the final state.

```bash
./bin/fclaw replay -h workspace/runs/<run_id>/event_log.jsonl
```

Agent mode emits the compact reconstructed state object; human mode labels the
formatted state. Output should match the run's `state.json`. This is the
canonical correctness check that behavior is event-driven.

## `fclaw view <run>`
<!-- ai: id=cli-view | tasks="Inspect a run's events, timing, provider calls, and action artifacts (-f, -d)" | tags="fclaw-view, inspect-run" -->

Inspect a run.

| flag | meaning |
|---|---|
| `-f` | add trace, provider-call bodies, artifact-directory listings, and `state.json` |
| `-d` | add full failure/rejection payloads and request-correlated action subprocess stderr when present |

```bash
./bin/fclaw view -h -f -d <run_id>
```

Default/`-a` output is event and trace JSONL. Add `-h` when the timeline is
being read in a terminal.

For an `action_failed` terminal, `-d` follows `payload.request_id` to the
newest matching numbered `action_calls/<seq>_<request_id>.stderr` artifact.
Agent failure `error` events carry a `payload.artifact` naming their exact
numbered `agent_outputs/<seq>_<step>.stderr` file, and `-d` renders that file
directly — never guessing among attempts. Action rejections, runtime
intrinsics, and pre-exec failures may have no subprocess stderr; their
complete payload still appears in the debug section.

CLI argument parsing is strict everywhere: unknown arguments, missing
values, and flag-shaped values fail with a one-line fix-naming error
instead of silently running under a default.

## `fclaw usage`
<!-- ai: id=cli-usage | tasks="Query token and call usage ledger totals filtered by agent or model profile" | tags="fclaw-usage, usage-ledger" -->

Show LLM usage (tokens, latency, profile) from the current
`workspace/logs/llm_usage.jsonl` segment.

```bash
./bin/fclaw usage -a --agent main_claw
./bin/fclaw usage -h --profile anthropic_chat
```

The janitor rotates that ledger and `fclaw usage` does not aggregate its
rotated `.1` / `.gz` predecessors, so it is not necessarily lifetime usage for
the workspace. Human output states this boundary explicitly as `scope:
current log segment only; rotated history not included`. Exact per-run
provider evidence remains under
`workspace/runs/<run_id>/provider_calls/`.

Default/`-a` output is the same versioned JSON aggregate served by `/v1/usage`,
with no table text or terminal color. Rows are grouped by agent, profile,
provider, and model and include provider-reported cached-input tokens when
available. The runtime does not price usage; apply rates outside it (see
Tokenwatch in `app/tokenwatch/`).

## `fclaw cacheview`
<!-- ai: id=cli-cacheview | tasks="Inspect prompt cache prefix overlap across consecutive provider calls for an agent" | tags="fclaw-cacheview, prompt-cache" -->

Compare the latest raw provider request bodies for one LLM-backed agent.
The command is intentionally agent-scoped because provider prompt caching
is agent-prefix behavior.

```bash
./bin/fclaw cacheview -a --agent main_claw
./bin/fclaw cacheview -a --agent main_claw -n 5
./bin/fclaw cacheview -h --agent main_claw
./bin/fclaw cacheview -h --agent main_claw --run run_031 --call 1
./bin/fclaw cacheview -h --agent main_claw --list
```

It reads only:

```text
workspace/runs/*/provider_calls/*_meta.json
workspace/runs/*/provider_calls/*_raw_request.json
```

Human output starts with the shared raw prefix, follows it with one
whole-request aggregate heatmap, and puts the summary at the bottom. It does
not dump every divergent tail. `--run` selects one run's divergence;
`--call` disambiguates multiple calls from the same agent in that run.
`--list` explicitly opts into the per-call divergent-tail list. Default/`-a`
emits one versioned JSON object containing the selected call records, raw
request data, provider cache evidence, shared-prefix boundary, heatmap buckets,
and summary, without ANSI text.

## `fclaw auth …`
<!-- ai: id=cli-auth | tasks="Store, inspect, delete, or format secrets in the local auth store (set-stdin)" | tags="fclaw-auth, set-stdin, secret-store" -->

Manage credentials in FloofClaw's local secret store. Files live in a
gitignored `./secrets/` in the working directory — part of the
self-contained deployment directory alongside `workspace/` and `.fclaw/`.
The directory is mode `0700` and each secret is mode `0600`. Set
`FCLAW_HOME` to relocate the store. A provider-specific environment
variable, when configured in `config/llm_registry.json`, takes precedence at
request time.

```bash
./bin/fclaw auth set -h <endpoint> <value>  # value is visible in argv/history
./bin/fclaw auth set-stdin -h <endpoint>    # preferred: reads value from stdin
./bin/fclaw auth get -h <endpoint>
./bin/fclaw auth delete -h <endpoint>
./bin/fclaw auth header -h <endpoint>       # prints the provider-specific header
```

Known provider endpoints include `anthropic_key`, `openai_key`,
`openrouter_key`, and `gemini_key`. Avoid `auth get` and `auth header` in logs:
both intentionally print secret material.

Default/`-a` mode returns compact objects. For example, `auth get` returns
`{"endpoint":"…","value":"…"}`; the warning about logs applies equally to
that machine-readable form.

## `fclaw bus …`
<!-- ai: id=cli-bus | tasks="Publish raw bus envelopes or inspect workspace/logs/bus.jsonl" | tags="fclaw-bus, bus-publish, bus-log" -->

Inspect or publish bus envelopes. Publishing does not create runs; the
runtime owner consumes inbox envelopes and creates/wakes runs.

```bash
./bin/fclaw bus publish -h [--channel <id>] [--adapter-id <id>] [--ref <json>] --text <text>
./bin/fclaw bus publish -h --type <kind> (--payload <json> | --payload-stdin)
                        [--channel <id>] [--adapter-id <id>] [--context-id <id>]
                        [--ref <json>] [--event-id <reserved>]
./bin/fclaw bus reserve -h
./bin/fclaw bus log -h [-f|--follow] [--channel <id>] [--type <name>] [-n|--last <count>]
```

`log` reads `workspace/logs/bus.jsonl` with optional filters. `--channel`
and `--type` are exact at any envelope size, so a producer can tail its own
kind and see only its own events.

### `--text`: the user-message shortcut

`publish --text` writes a `user_message` envelope to `workspace/bus/inbox/`
and the gateway or embedded runtime owner picks it up. Its payload shape and
its agent-mode output — `{"event_id":…,"channel":…}` — are unchanged.

### `--type`: typed-event ingress

`publish --type` is the supported way for a local producer (a cron job, a git
hook, a build wrapper, a device bridge) to publish a **product-owned fact**
without disguising it as chat and without hand-writing an inbox file:

```bash
printf '%s' '{"scope":"installed_applications"}' |
  ./bin/fclaw bus publish -a \
    --type device_scan_requested \
    --channel local_product \
    --adapter-id local_product_android \
    --context-id device \
    --ref '{"session_id":"session_123"}' \
    --payload-stdin
```

```json
{"event_id":"bus_000042","type":"device_scan_requested","channel":"local_product","context_id":"device"}
```

- **`--type`** is the custom event kind, matched byte-for-byte by a floop's
  `event_kind:` gate. Grammar: 1–63 bytes, first byte `[A-Za-z]`, the rest
  `[A-Za-z0-9_.:-]` — so `build.observed`, `wishware:scan`, and
  `device_scan_requested` are all fine. Runtime-owned namespaces are
  reserved and refused: `user_`, `action_`, `affair_`, `operation_`,
  `work_`, `task_`, `run_`, `memory_`.
- **`--payload` / `--payload-stdin`** supply exactly one JSON *object*, up to
  16 KiB. Prefer stdin: no shell escaping, and the payload never appears
  in process arguments. The object reaches the floop unchanged — no `text`
  key is required or invented.
- **`--channel`** (default `cli`) is the delivery route a `message` action
  replies through, using the ordinary channel contract.
- **`--adapter-id`** (≤64 bytes) records producer provenance. It is a label,
  not authentication.
- **`--context-id`** (≤128 bytes) selects the context lane — see
  [context namespaces](#context-namespaces) below.
- **`--ref`** (a JSON object, ≤512 bytes) is the opaque return address the
  delivery record carries back. Fire-and-forget producers omit it.
- **`--event-id`** republishes under a previously reserved identity — see
  [stable publication](#stable-publication).

`--text` and `--type` are mutually exclusive; so are `--payload` and
`--payload-stdin`. Routing metadata is carried in the envelope's own
`routing` block, so a `context_id` or `ref` key inside your payload is
ordinary product data and steers nothing.

Success means **published durably to the bus** — not handled, understood, or
completed. Publishing grants no action authority: an effect happens only when
the selected floop runs an agent that is explicitly allowed to call a
declared action.

#### Context namespaces

Typed events get their own namespace so a device or build fact never inherits
a conversation's memory scope or serialization lane:

| supplied `--context-id` | resulting context |
|---|---|
| `device` | `event:<channel>:device` |
| omitted, `--adapter-id android` given | `event:<channel>:android` |
| omitted, no adapter id | `event:<channel>` |
| `event:…` or `chat:…` (fully qualified) | preserved verbatim |

Passing a fully qualified `chat:` id is how a product deliberately runs an
event inside an existing conversation. The runtime-owned `action:` namespace
is refused.

#### Stable publication

A producer that may crash between "FloofClaw committed" and "I saw the
response" reserves the identity first, records it beside its own source row,
and republishes that exact envelope on restart:

```bash
id="$(./bin/fclaw bus reserve -a | jq -r .event_id)"
./bin/fclaw bus publish -a --type build_observation_changed \
  --event-id "$id" --payload '{"status":"green"}'
```

Republishing an identical envelope under the same id succeeds and creates no
second envelope or run. Reusing the id with a different type, payload, or
routing fails as a conflict. This is publication idempotency only: it never
retries a model call, an action, or a product effect.

#### Exit codes

| code | meaning |
|---|---|
| `0` | published (or an identical republish was absorbed) |
| `1` | validation: bad type, payload, routing, or reserved id |
| `3` | conflict: that reserved id already holds a different envelope |
| `4` | publication failure: the envelope could not be committed |

A nonzero exit publishes nothing — a refused command never leaves a partial
inbox envelope. Agent mode prints a JSON error object on stdout and the
specific field on stderr.

#### Inspecting what you published

```bash
./bin/fclaw bus log -a --type device_scan_requested   # the committed envelope
./bin/fclaw view -a <run_id>                          # the triggering event
cat workspace/logs/deliveries.jsonl                   # replies, with channel + ref
cat workspace/logs/rejected_events.jsonl              # refusals, with the exact field
```

An external integration that wants replies tails
`workspace/logs/deliveries.jsonl` for its exact `channel` and `adapter_id`.
That integration owns both directions: inbound publication, outbound
delivery, durable cursor/recovery state, the last-mile transport, and its
lifecycle under an OS supervisor. Core does not ship a shared
transport-specific bridge, and no native channel adapter is required to
receive a typed event's reply.

### `fclaw bus reserve`

Allocates one ordinary bus identity without publishing anything:

```json
{"event_id":"bus_000042"}
```

## `fclaw affair …`
<!-- ai: id=cli-affair | tasks="Create, list, pause, resume, close, review, or schedule durable affairs" | tags="fclaw-affair, affair-cli" -->

Manage durable concerns. An affair is a "thing to keep an eye on" —
distinct from a task. The watcher reactor module fires `affair_review`
bus envelopes for active affairs whose `next_review_at_ms` has passed.

```bash
./bin/fclaw affair create -h --context <id> --manage <text> [--in <duration>]
./bin/fclaw affair list -h [--context <id>]
./bin/fclaw affair pause -h <affair_id>
./bin/fclaw affair resume -h <affair_id>
./bin/fclaw affair close -h <affair_id>
./bin/fclaw affair review -h <affair_id>
./bin/fclaw affair schedule -h <affair_id> --in <duration>
```

`<duration>` accepts `ms | s | m | h | d` suffixes
(`60s`, `5m`, `1h`, `1d`). On `create`, `--in <duration>` sets
`next_review_at_ms = now + duration`. Omitting `--in` makes the
affair manual-only — it never fires from the watcher; only
`fclaw affair review` (or a later `schedule`) will trigger it.
`schedule` sets `next_review_at_ms` on an existing affair. After
the watcher fires once, the field is cleared to 0; the affair
goes dormant until the review manager calls `defer` with a duration in
`args.value`, or
the CLI runs `schedule` again.

`review` publishes an `affair_review` envelope synchronously (same
shape the watcher emits) so you can exercise the review path without
waiting for an interval.

Affair state lives at `workspace/memory/state/affairs.json`. See
[Architecture: Affair Watcher](../architecture.md) and
[the floofclaw floop](../concepts/floofclaw_floop.md) for the lifecycle and current
event-gated call contract.

## `fclaw task cancel <task_id>`
<!-- ai: id=cli-task-cancel | tasks="Cancel an active durable task by explicit task_id" | tags="fclaw-task-cancel, task-cancel" -->

Cancel one exact open task from the operator CLI:

```bash
./bin/fclaw task cancel -a task_run_947_000008
./bin/fclaw task cancel -h task_run_947_000008
```

The command accepts only a task whose current status is `open`. An unknown ID
fails as `task_not_found`; a `working`, `blocked`, or already-terminal task
fails as `task_not_open`. A successful command applies the canonical
`task_canceled` transition through the task reducer, preserves the task's work
contract and artifacts, and writes `task canceled by operator: <task_id>` to
`workspace/logs/narration.jsonl`.

This is a control path for an inert durable task. It does not cancel a live
run or external worker, create a run, or edit an existing run's event log.
Verify that the target has no live operation before using it for cleanup.

Agent output is one object:

```json
{"ok":true,"command":"task.cancel","task_id":"task_run_947_000008","status":"canceled"}
```

## `fclaw gateway …`
<!-- ai: id=cli-gateway | tasks="Start, run in foreground, query status, reload floop/config, or stop the gateway daemon" | tags="fclaw-gateway, gateway-start, gateway-reload, gateway-status" -->

Long-running coordinator that owns the reactor.

```bash
./bin/fclaw gateway start -h [--floop <name>]     # daemonize
./bin/fclaw gateway run -h [--floop <name>]       # foreground, ctrl-C to stop
./bin/fclaw gateway status -h
./bin/fclaw gateway stop -h
./bin/fclaw gateway reload -h [--floop <name>]    # stop, then start
```

`start` and `run` share the same runtime owner path. `start` daemonizes
around it; `run` keeps it in the foreground. Both register
`.fclaw/run/gateway.pid` and `.fclaw/run/gateway.loop`, so `status` and
`stop` work for either form.

`status -a` reports runs, jobs, and inbox depth plus a `reactor` block:
`module_errors` and `slow_ticks` per module, and `poll_overflows` — the
count of descriptors the reactor could not watch because its poll set was
full. `poll_overflows` should be 0; a nonzero value means some module's
descriptor went unwatched for a pass, which stalls whatever was behind it
until the next poll deadline.

For process-listing clarity, `start` and `run` best-effort label the gateway
process as `fclaw_<bot_name>`, for example `fclaw_FloofClaw` from the committed
`config/floofclaw_config.json`. This is only a process label; it does not
namespace gateway state, ports, pid files, sockets, or logs.

Default/`-a` `status` queries the live status socket and reports gateway, run,
job, bus, and reactor health. If the gateway is down, it emits a small
down-state document and exits nonzero. `reload` is a full orderly stop followed
by a new daemon start; it is not an in-process configuration reload.

Configure with:

- `FCLAW_GATEWAY_POLL_MS` — poll(2) timeout ceiling (default 5000 ms;
  the reactor clamps below this when modules report immediate work).
- `FCLAW_LLM_ATTEMPT_TIMEOUT_S` — per-attempt LLM transport timeout
  (default 25 s, sized for hosted providers). Raise it for slow local
  models, typically with `FCLAW_LLM_MAX_RETRIES=0`; both overrides are
  clamped so the retry ladder always fits the agent job budget.

## `fclaw -i`
<!-- ai: id=cli-interactive | tasks="Open daemon-optional interactive terminal chat (attaches to live gateway or runs embedded)" | tags="fclaw-i, interactive-cli, embedded-interactive" -->

Interactive REPL on the `cli` channel. If a gateway is already running,
`fclaw -i` attaches to it and follows its active floop (rejecting a conflicting
explicit `--floop` before publication). If no gateway is running, `fclaw -i`
runs embedded in-process turn by turn with no daemon setup required, selecting
`--floop` or `default_floop`.

```bash
./bin/fclaw -i -h
./bin/fclaw -i -h --floop hello
./bin/fclaw -i -a --floop hello   # newline-delimited JSONL on stdout
```

Type a line, see the message reply, and press Ctrl-D (or Ctrl-C) to exit. When
a live gateway owns the runtime, omitting `--floop` follows that owner; a
conflicting value fails before publication and tells you to run
`./bin/fclaw gateway reload -h --floop <name>`.

## `fclaw channel <cli|ws|irc>`
<!-- ai: id=cli-channel | tasks="Run local line-oriented CLI, WS JSONL, or IRC terminal channel bridges" | tags="fclaw-channel, channel-cli" -->

Run a simple stdin/stdout channel shim. These are local pipe interfaces, not
the gateway's real WebSocket or IRC network adapters.

```bash
./bin/fclaw channel cli -h                   # terminal UI (gateway or embedded)
./bin/fclaw channel cli -h --floop assistant # assert live gateway floop or pick embedded floop
./bin/fclaw channel ws -a --floop assistant  # newline JSON: {"text":"..."}
./bin/fclaw channel irc -a --floop assistant # each raw line is chat text
```

`channel ws` and `channel irc` can host an embedded owner when no gateway is
running; in that case `--floop` selects it. With a live gateway, omission
follows the active floop, a matching explicit value asserts it, and a
conflicting value fails before publication with the
`gateway reload -h --floop <name>` fix. `channel cli`, like `-i`, always requires
the gateway.

Note: when the **gateway** is running, channel modules
(`adapters/{irc,ws,discord}/`) handle real network
I/O directly inside the reactor. The `fclaw channel` CLI publishes
events and waits for deliveries; it does not allocate runs itself.

## `fclaw mcp <sync|secret>`
<!-- ai: id=cli-mcp | tasks="Sync MCP server tool catalogs into actions/mcp/ or bind MCP secrets" | tags="fclaw-mcp, mcp-sync-cli" -->

Regenerate the actions produced from your MCP servers, and give one server's
credential to every action generated from it. Both wrap the scripts in
`scripts/` — the verb exists so the entry point is discoverable and obeys the
output contract, not because the binary speaks MCP. It does not: the protocol
lives in `scripts/mcp_sync.sh` and `actions/mcp/_bridge.sh`.

```bash
./bin/fclaw mcp sync -h              # operator text: + added, ~ changed, - removed
./bin/fclaw mcp sync                 # one JSON result object (default / -a)
./bin/fclaw mcp sync --dry-run       # report the difference, change nothing
printf %s "$TOKEN" | ./bin/fclaw mcp secret github GITHUB_TOKEN
```

Agent mode returns a single object:

```json
{"ok":true,"config":"config/mcp.json","tools":28,"applied":true,"dry_run":false,
 "added":["github__create_issue"],"changed":[],"removed":["github__legacy_thing"],
 "unreachable":[]}
```

`ok` is false and the exit status is nonzero when a server did not answer;
`unreachable` names them. Those servers keep the actions they already have —
a transient outage must not delete a deployment's tool catalog.

`mcp secret` reads the value on **stdin**, never from an argument, and stores
one copy per generated action of that server, which is the only scope the
gateway injects. Re-run it after a sync that adds tools.

Sync writes files; the gateway reads them at startup. **Restart to pick up a
changed catalog.** Nothing syncs automatically — see
[MCP servers](../getting-started/mcp.md).

## `fclaw config get|set|enable|disable`
<!-- ai: id=cli-config | tasks="Read or update floofclaw_config.json values and action force_disable entries via CLI" | tags="fclaw-config, config-cli" -->

Reads and edits `config/floofclaw_config.json` in place. Keys are dotted
paths into that file: `bot_name`, `gateway.port`,
`channels.discord.enabled`.

```bash
fclaw config get -a bot_name                       # "Mox"
fclaw config get -h gateway.port                   # 41004
fclaw config set -a gateway.port 41099
fclaw config set -a channels.discord.guild_id '"123456789"'
```

`set` takes the value as it should appear in JSON, so a string needs its own
quotes; anything else is written verbatim. The edit is a span splice, not a
reserialize — sibling keys, ordering, comments-by-convention (`_notes`), and
formatting all survive untouched. Setting a key whose parent object does not
exist is an error naming the missing ancestor rather than an invented one:

```json
{"ok":false,"command":"config.get","error":{"code":"key_not_found","message":"no.such.key"}}
```

`enable` and `disable` take an action id and edit the `force_disable` list,
which is the deployment's own answer to "this action needs setup before it
can work":

```bash
fclaw config disable -a web_read   # {"type":"config.disable","key":"web_read","detail":"..."}
fclaw config enable  -a web_read   # {"type":"config.enable","key":"web_read","detail":"..."}
```

Both are idempotent and say which they did. A disabled action stays
registered — floop allowlists keep declaring intent and still validate — but
it is omitted from every agent catalog and rejected at dispatch. See
[Actions](../concepts/actions.md).

The gateway reads this file at startup and on `gateway reload`; editing it
under a running gateway does not take effect until one of those.

## `fclaw clear | actions | adapters | floops | setup | --version`
<!-- ai: id=cli-utilities | tasks="Reset disposable workspaces, list discovered extensions/adapters/floops, print setup checklist, or check version" | tags="fclaw-clear-cli, fclaw-actions, fclaw-adapters, fclaw-floops, fclaw-setup, fclaw-version" -->

These commands follow the same default-agent/`-h` presentation rule. For
example, `fclaw actions` returns a compact array while `fclaw actions -h`
prints its colored table.

- `clear -h --yes` — reset workspace artifacts (runs, memory state, inbound
  media, bus, logs, `.fclaw/`). The documented "start fresh" path. Required
  whenever you've partially wiped the workspace — see
  [Project Layout: Starting fresh](../getting-started/project-layout.md#starting-fresh)
  for the collision contract and the
  `workspace_task_id_collision` refusal it prevents.
- `actions` — list every discovered action with its area, `outside_world`
  flag, and manifest path. Fails loudly, naming both manifests, if two
  actions share an `id`. `tools` is the former name and still works.
- `adapters` — list every adapter built into this binary, whether its
  channel is enabled, and the config key that enables it.
- `floops` — list every floop directory holding a `loop.json`.
- `setup` — emit structured first-run steps; `-h` prints the checklist. It
  does not write configuration.
- `--version` / `-v` — emit the version object; `-h` prints a labeled version.

## `fclaw internal …` (private)
<!-- ai: id=cli-internal | tasks="Understand private child-process entrypoints such as internal agent-llm and --media handoff" | tags="fclaw-internal, internal-agent-llm" -->

Implementation detail: `internal agent-llm` is the child entrypoint the
gateway spawns for LLM-backed agents so blocking `llm_call` never runs
inside the reactor. Not for direct human use, but it's how
`executor: "llm"` agents work end-to-end. A selected media-bearing invocation
adds an internal `--media <manifest>` argument; callers must not construct or
scan that path themselves.
