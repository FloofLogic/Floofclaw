# The floofclaw floop
<!-- ai-doc: category=concepts | tasks="Understand the flagship floofclaw floop: affairs, bound work revisions, managed operations, and four-manager routing" | tags="floofclaw-floop, affairs, review-manager, work-manager, result-manager" -->

The floofclaw floop is the full shipped floop for durable, background concerns: the
bot accepts long-running requests, keeps working while the user is
gone, and speaks up on its own when something matters. A fresh clone selects
the smaller `hello` mock floop by default; select `floofclaw` when these
durable manager behaviors are wanted.

Two canonical conversations define it:

```text
you:  check for Kill Tony tickets and let me know when they're available.
bot:  I'll keep an eye on it.
[an affair is created; every day a review checks; nothing changed -> silence]
bot:  Tickets are on sale — you should grab one now.
```

```text
you:  put this YouTube playlist on my Spotify.
bot:  I'll work on that.
[you disconnect; a detached worker runs; the runtime waits silently
 for its completion claim — no polling, no runs, no token spend]
bot:  I can't continue: SPOTIFY_API_KEY is unavailable. Put it in the
      FloofClaw environment and tell me when it's ready.
```

## The Three Durable Things
<!-- ai: id=three-durable-things | tasks="Compare Affair, Task (work_rev), and Attempt (operation handle) models" | tags="affair-model, task-work-rev, operation-attempt" -->

1. **Affair** — a standing concern with one scheduling field,
   `next_review_at_ms`. The gateway's affair watcher publishes an
   `affair_review` bus envelope when it is due (carrying the affair's
   full context route, including adapter). An active affair with no
   armed review is dormant.
2. **Task** — bounded durable work intent. Immutable root; mutable
   `state.work` / `state.done_when`; a reducer-owned `state.work_rev`
   revision counter that increments on every accepted work-mutating
   update.
3. **Attempt** — one detached external execution of a task at a
   specific `work_rev`, tracked by an opaque adapter-owned operation
   handle in the durable operation store
   (`workspace/memory/state/operations.json`).

## The Loop
<!-- ai: id=floofclaw-loop | tasks="Inspect step order and gating across preflight, chat_manager, review_manager, review_close, work_ground, work_manager, and result_manager" | tags="preflight, chat-manager, review-manager, work-manager, result-manager" -->

```text
memory.before -> preflight -> preflight.dispatch
             -> chat -> review -> admission.dispatch -> review.close
             -> work.ground -> work.ground.dispatch -> work.select -> work.dispatch
             -> result -> result.dispatch
             -> memory.after -> memory.compact
```

- `preflight` (`script`, gated `event_kind:user_message,affair_review,policy_resolved`,
  0 LLM tokens) answers instant slash commands (`/status`, `/affairs`, `/tasks`,
  `/policy`, `/help`) directly from durable workspace projections, handles
  `policy_resolved` allow/deny deterministically, and stamps `[now]` and
  enabled `[tools]` into task `working_memory` so every LLM agent keeps a
  byte-identical, prompt-cacheable `system` prefix.
- `chat_manager` (LLM, gated `event_kind:user_message&no_message_delivered`)
  handles ordinary chat immediately, opens standing concerns with `affair_open`,
  and admits bounded `work` alongside an immediate acknowledgment reply so
  conversation never stalls.
- `review_manager` (LLM, gated `event_kind:affair_review&no_message_delivered`)
  decides whether to delegate a live check via `work`, add a note, defer,
  message, or close. Silence is the default when nothing changed; deterministic
  `review.close` (`script`, 0 LLM tokens) guarantees the bounded review input
  task closes even if the model omits `task.update`.
- `work_ground` (`script`, gated `work_consequence`, 0 LLM tokens) stamps
  `[now]` and dynamically discovered enabled worker tools onto each newly
  admitted `work` task's `working_memory` once.
- `work_manager` (LLM, gated `work_consequence`, bound via
  `bind_task: "open_work"`) advances the open work task one exact
  revision at a time. It declares `"actions": ["all_actions"]` with a 5-tool
  `bootstrap_actions` core (`action_list`, `work_complete`, `work_blocked`,
  `working_memory_append`, `note_add`) and promotes any enabled tool (including
  `gcal`, `web_read`, `git_worktree`, `manage_claude`, `manage_codex`,
  deployment-specific actions, and generated MCP tools) append-only on demand
  via `action_list(op="start", name="...")` without consuming its 8-step
  semantic execution budget. It ends a revision only with an explicit
  `work_complete` or `work_blocked`. A managed operation it starts detaches
  immediately — the loop sleeps until the worker's completion claim (or the
  deadline's timeout claim) re-enters as its own `operation_result` run.
- `result_manager` (LLM, gated `terminal_work_outcome`) routes terminal
  work outcomes to the user. A completed outcome carries both the
  controller's concise decision summary and the exact selected consequence
  text; the latter remains the user-facing result instead of being replaced
  by the summary. A blocked outcome carries its blocker and needed input. It
  does not close affairs: closure stays on a later `affair_review`, whose
  review manager has the active lifecycle context. Its agent packet declares
  `required_call: "message"`, so every terminal outcome produces one reply;
  empty and note-only responses enter bounded output repair, then fail loudly
  through the existing run-failure delivery if repair is exhausted.
- The dispatch steps are the ordinary `action_runner` builtin; every
  agent's calls flow through one.

A custom floop may instead bind the native `workers` agent, which
applies the mechanical attempt rule against the durable operation
store:

```text
no attempt recorded                        -> start at current work_rev
attempt running                            -> wait (completion arrives
                                              as its own bus-driven
                                              result run)
attempt terminal, rev == current work_rev  -> stop; do nothing
attempt terminal, rev <  current work_rev  -> start one attempt at the
                                              current rev, fed the prior
                                              attempt's result
```

Either way, a task left open after a terminal attempt never restarts by
itself — only a newer revision makes it eligible again. That is the
no-blocker-retry-loop invariant, enforced with integer comparison, not
prose interpretation.

## Profile options it uses
<!-- ai: id=profile-options | tasks="Check loop.json options: one_pass, serialize_contexts, retry_attempts, operation_timeout_ms, gates" | tags="one-pass, serialize-contexts, retry-attempts, operation-timeout-ms" -->

Declared in `loop.json`, all generic:

| option | effect |
| --- | --- |
| `one_pass` | one event → one run → one complete profile pass; never rewinds to phase zero or changes task state |
| `serialize_contexts` | same-context runs advance in intake order; other contexts advance concurrently |
| `retry_attempts` | bounded per-event retry after a failed phase job; committed calls are memoized by effect signature so retries never re-deliver or re-execute |
| `operation_timeout_ms` | optional floop-level shortening of managed-operation completion deadlines; never extends past an action's declared maximum |
| per-step `non_critical` | maintenance failure (memory phases) never fails the processed event |
| per-step `gate: "event_kind:a,b"` | step runs only for the listed triggering-event kinds (opaque tokens) |

## The Managed-Operation Contract
<!-- ai: id=floop-managed-ops | tasks="Trace operation_driver record/admit/bound/publish flow for detached workers" | tags="operation-driver, completion-claim, timeout-claim" -->

An action declares `"contract": "managed_operation"` plus its deadline
policy (`default_timeout_ms`, optional `max_timeout_ms`) in its
`action.json`:

```text
runtime allocates operation_id + completion token + deadline  (before exec)
start(args) -> running(worker_handle) | finished(result)
worker      -> operation_completed claim through the bus
deadline    -> the runtime's own idempotent timeout claim
either      -> one operation_result -> one result run
```

The **operation driver** (kernel service, enabled by the contract
declaration itself) reacts to terminals of contract-declaring actions,
dispatching on the declared contract — never on action names, and
never reading meaning out of result text:

- **record**: identity is allocated durably BEFORE the action executes
  (`operation_started` with full correlation and the deadline); a
  `running(worker_handle)` result binds the worker's own identity as
  kill/query metadata and projects the attempt into `state.external`
  with the `work_rev` it started from.
- **admit**: a worker's `operation_completed` claim (operation id +
  secret token + bounded result) is validated against the durable store
  BEFORE any run exists; the accepted claim becomes the one result
  run's first canonical `operation_result`. Duplicates, forgeries, and
  late claims are rejected inspectably.
- **bound**: the deadline enters the reactor's poll timeout; expiry
  submits the runtime's idempotent timeout claim through the same
  admission path (`status:"timed_out"`); completion and timeout compete
  through one reducer-owned terminal gate.
- **publish**: an immediate `finished(result)` appends exactly one
  `operation_result` and publishes it as a correlated bus envelope; it
  re-enters the floop through normal intake as a new run.

`manage_codex` and `manage_claude` implement the contract (their
legacy `op_id`/`state` fields ride alongside `handle`/`status`).
Handler substitution is proven by tests: rebinding the workers phase
from one fake adapter to another changes zero engine code.

## Actions it owns
<!-- ai: id=floop-actions | tasks="Review the floofclaw floop action set: work, affair_open, note_add, defer, affair_close, web_read, message" | tags="affair-open, note-add, defer, affair-close, proactive-message" -->

- `work` — mechanical create-or-revise of the durable work task.
  Single-work-task scope: revises the open work task when one exists,
  creates otherwise. Asynchronous by construction.
- `affair_open` — records a standing concern with an optional first
  `review_in` duration.
- `note_add` — appends an observation to an affair: from a review, or
  mid-chat with an explicit `affair_id` (user adds a URL to a watched
  concern).
- `defer` / `affair_close` — re-arm or end a concern from its review path;
  result turns record evidence but do not own lifecycle closure.
- `web_read` — pluck-backed clean-text page fetch (raw `web_fetch`
  stays off the manager's menu).
- `message` — ordinary delivery; replies retain their inbound route, while a
  ref-less proactive delivery uses the selected adapter's configured proactive
  destination (IRC's first configured `join` channel, or Discord
  `home_channel_id` / the first allowed channel). IRC `ops_channel` is for
  narration, not normal proactive message delivery.

## Listen blocks
<!-- ai: id=listen-blocks | tasks="Check event, memory, affairs, tasks, and usage listen projections fed to managers" | tags="listen-blocks, memory-recall-cap" -->

The three managers each declare `listen: ["event", "memory", "affairs",
"tasks", "usage"]`:

- `event` — the triggering envelope: kind, text, opaque payload.
- `usage` — LLM calls and tokens per agent plus worker-operation counts, so
  usage questions use measured facts. The runtime does not price them.
- `memory` recall is byte-bounded (clipped texts, oldest dropped) so a
  chatty tail can never blow the event budget.

## Conversation memory and legacy contexts
<!-- ai: id=legacy-contexts | tasks="Understand per-route conversation context keys and inert pre-v0.28 shared context records" | tags="conversation-route-key, legacy-contexts" -->

Current channel memory is keyed by the complete conversation route: adapter,
channel or DM, and thread where the adapter supplies one. Compaction only
selects contexts reached through that current route key.

Installations upgraded from before v0.28 may still contain the old shared
context key (for example `chat:discord:discord-main`). It is inert historical
data: no current conversation selects it, it is never sent to a model, and it
cannot compact automatically. Its bytes still appear in aggregate
`memory_bytes` until an operator deliberately archives or removes that legacy
record during an installation-specific migration. FloofClaw leaves it intact
by default rather than guessing which newer conversation should inherit a
formerly shared history. New and active per-conversation contexts compact
normally.

## Watching it run
<!-- ai: id=watching-it-run | tasks="Monitor narration.jsonl via IRC ops_channel and app/pulse live board" | tags="ops-channel, narration-jsonl, pulse-board" -->

- The channel configured by `channels.irc.ops_channel`: the runtime
  narrates reviews fired, workers started/finished, notes, defers,
  concerns opened/closed, and `RUN FAILED` reasons as one-liners
  (`workspace/logs/narration.jsonl`, mirrored by the IRC adapter).
- `app/pulse` — live board: concerns with review countdowns, work and
  attempts with completion deadlines, recent runs with failures
  highlighted, and the message log with proactive messages starred.

## Prompt lessons that are now load-bearing
<!-- ai: id=prompt-lessons | tasks="Review empirically learned prompt rules for small-model call envelopes and affair vs work split" | tags="prompt-lessons, affair-vs-work" -->

Learned live, encoded across the manager prompts:

- Small models need the literal call shape (`{"name","args"}`) with
  worked examples, or they invent their own envelope.
- "Are there any X?" is a question (queue `work`, answer in minutes);
  "let me know when X" is a concern (`affair_open`). The contrast must
  be explicit or everything becomes a watch.
- Capability honesty must be stated ("you cannot browse; only fetch a
  given URL") or the model claims fictional abilities.
- A topic ban ("never mention the backend") reads as "deflect
  questions about it"; ban the decision, not the honesty.
- Chat memory recall can out-vote instructions: a bad answer teaches
  future turns the bad answer. Correcting stored memory matters.
