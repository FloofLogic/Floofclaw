# Floops
<!-- ai-doc: category=concepts | tasks="Author loop.json step profiles, agent.json packets, gates, listen blocks, and prompt templates" | tags="floops-concept, loop-json, agent-json, step-gates" -->

A floop is a self-contained FloofClaw loop bundle. It is the unit you copy,
share, and select at runtime.

```text
floops/<name>/
├── loop.json
└── agents/
    └── <agent_id>/
        ├── agent.json
        ├── prompt.md
        └── run.sh
```

`loop.json` defines the ordered phases. The `agents/` directory contains the
agent packets those phases reference. Actions stay runtime-wide under
`actions/`; a floop chooses visible actions through its agent `actions` allowlists.

## Running a floop

The floop name is the directory name:

```bash
./bin/fclaw run -h --floop floofclaw --text "hello"
./bin/fclaw gateway start -h --floop assistant
./bin/fclaw -i -h  # client of that gateway-owned assistant runtime
```

When a command becomes the runtime owner and `--floop` is omitted, it reads
`default_floop` from `config/floofclaw_config.json`. If that file is missing,
malformed, or does not contain a nonempty value, the compiled fallback is
`floofclaw`. A fresh clone's committed config selects `hello`, the no-account
mock loop.

A live gateway already owns one floop: clients with no `--floop` follow it,
and a matching explicit value is only an assertion. A conflicting value fails
before bus publication and names the active and requested floops plus the fix,
`./bin/fclaw gateway reload -h --floop <name>`.

## Sharing a floop

To share a configured loop, copy the whole directory:

```bash
cp -R floops/floofclaw floops/my_assistant
```

Then set `name` to `my_assistant` in the copied `loop.json`; the directory and
declared profile name should agree.

The receiving checkout can run it with:

```bash
./bin/fclaw run -h --floop my_assistant --text "hello"
```

This keeps prompts, executor config, model references, listen blocks, and loop
ordering together instead of splitting them across unrelated top-level paths.

## Resolution

Production resolution prefers:

```text
floops/<name>/loop.json
floops/<name>/agents/<agent_id>/
```

The runtime also supports fallback paths for tests:

```text
loops/<name>.json
agents/<agent_id>/
```

Those fallback paths are for fixture setup. Production floops should live under
`floops/`.

## Profile Options

Beyond `steps`, a `loop.json` may declare generic execution options:

- `one_pass` — one event → one run → one complete profile pass; the
  end-of-profile check never rewinds to phase zero. It does not change task
  state.
- `serialize_contexts` — same-context runs advance in intake order;
  other contexts advance concurrently.
- `retry_attempts` — bounded per-event retry after a failed phase job;
  committed calls are memoized by effect signature.
- `operation_timeout_ms` — optional floop-level shortening of
  managed-operation completion deadlines; the action's declared
  `default_timeout_ms`/`max_timeout_ms` policy still bounds it.

Per step: `gate` (including `"event_kind:kind1,kind2"`, `"no_message_delivered"`,
`"after_message_result"`, and `&`-composed conjunctions such as
`"event_kind:user_message,operation_result&no_message_delivered"`) and
`non_critical` (step failure never fails the processed event). `no_message_delivered`
lets a deterministic `script` step handle healthy or fast-path turns with zero
LLM calls while waking a downstream `llm` step only when no reply was delivered.

### Gating a custom event kind

`event_kind:` tokens are opaque to the kernel — it compares bytes. That means
a step can gate a **product-defined** kind published by a local producer
through [`fclaw bus publish --type`](../reference/cli.md#--type-typed-event-ingress),
with no engine change and no registration:

```json
{
  "steps": [
    {"id": "scan", "type": "agent", "agent": "scan_handler",
     "gate": "event_kind:device_scan_requested"},
    {"id": "dispatch", "type": "builtin", "builtin": "action_runner"}
  ]
}
```

The handler listens to `event` and sees the kind plus the producer's payload
unchanged:

```json
{"event": {"kind": "device_scan_requested",
           "text": "",
           "payload": {"scope": "installed_applications"}}}
```

`text` is empty for a custom kind — the projection keeps the field for shape
stability, and the payload is where the facts are. A deterministic `script`
agent can map those facts to its allowlisted actions and a reply with no
provider call at all; an LLM agent is for when interpretation is actually
needed.

Opting in is the gate. A floop that does not name a kind never sees it: the
event still becomes an inspectable run, every step skips, and the run
completes. It does not fall through to the chat agent.

## LLM output repair

The kernel validates call intent, not the product meaning of a response. It
does not classify a call set as a continuation or final answer. Any LLM output
the ordinary normalizer rejects — a stray key beside `args`, a missing `name`,
an unknown action, or invalid arguments — is preserved, and the phase re-runs
as another ordinary provider call whose prompt names the rejection. Unknown
action ids and `args_schema` violations are checked against the loaded
registry before the turn commits, and the repair prompt carries the exact
schema errors (for example `{"path":"$.manage","code":"required"}`); the
action runner still re-validates at execution. The agent sets that bounded
repair budget at the top level of `agent.json`:

```json
{
  "executor": "llm",
  "repair_attempts": 2
}
```

The default is `2`; `0` through `4` are accepted, and `0` restores the old
behavior of failing on the first rejection. The setting is invalid on a
non-LLM agent — a script or native agent is deterministic, so re-running the
identical turn buys nothing.

Exhausting the budget fails the run as `agent_output_invalid`, with the
normalizer's own detail in the message. Without this, one slip ended the turn
and floop `retry_attempts` re-ran the identical turn at full model price with
nothing said about what was wrong.

An ordinary agent packet may make one action structurally mandatory:

```json
{
  "executor": "llm",
  "required_call": "message",
  "actions": ["message", "note_add"]
}
```

The named action must exist in that agent's allowlist, and every output must
contain exactly one such call. Other allowed calls may accompany it. This is a
floop-owned output-shape rule, not a scheduler judgment; rejection uses the
same bounded LLM repair path above. The shipped FloofClaw result manager uses
it so a terminal work outcome cannot become a note-only or empty turn.

## Bound Work Controller Policy

An agent with `"bind_task": "open_work"` may configure its semantic repair
persistence in `agent.json`:

```json
{
  "bind_task": "open_work",
  "work_policy": {
    "max_repair_attempts": 3
  }
}
```

`max_repair_attempts` is the number of additional controller selections
allowed after rejected or failed actions. It accepts `0` through `8` and
defaults to `1` when omitted for compatibility. The floop owns the behavioral
choice; the engine only enforces the selected value and the absolute safety
ceiling. The separate eight-selection semantic-lineage ceiling can still stop
a lineage earlier. Every bound-controller turn must contain exactly one
ordinary call; an optional `working_memory_append` may accompany it but cannot
replace it.

## Shipped Floops

- `hello` — the fresh-clone default: a no-account mock conversation that proves
  setup and local execution without a provider key.
- `floofclaw` — the flagship async assistant loop: answers immediately while a
  5-tool progressive-discovery `work_manager` handles background work,
  standing affairs with scheduled reviews (`review_close`), and proactive
  results. See [the floofclaw floop](floofclaw_floop.md).
- `assistant` — lean synchronous chat and tool loop with zero-LLM slash
  commands (`/status`, `/affairs`, `/tasks`, `/policy`, `/help`), 7-tool
  progressive discovery, auto-closing tasks, and quiet scheduled reviews.
- `coder` — lean coding loop mixing deterministic `--dir` repo preflight with a
  progressive-discovery coding agent.
- `watchdog` — deterministic-first health/git watchdog (0 LLM calls on healthy
  checks; AI triage only on failure).
- `fast` — native `noop_agent` perf/test floop.
- `thrash_cap` — cap-saturation harness profile, shipped for robustness tests
  rather than normal conversation.

Future routing can classify input and choose a floop before submitting work,
but the floop bundle itself stays the same: one directory with a loop profile
and its agent packets.
