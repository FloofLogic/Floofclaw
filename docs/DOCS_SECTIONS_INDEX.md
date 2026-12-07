# FloofClaw Large Docs — Exact Section Line Index

Generated from 11 multi-section docs (110 sections). Read only the exact `[Lstart–Lend]` range you need, or run `bash scripts/docs-index.sh --section <path>#<id>`.

## docs/PHILOSOPHY.md

FloofClaw philosophy — 156 lines (~2010 tok). [Full doc](PHILOSOPHY.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `boundary-test` | [L12–L33](PHILOSOPHY.md#L12-L33) | 231 | Decide which architectural layer owns a rule or fix | `walker-not-judge, layer-ownership` |
| `truth-and-evidence` | [L35–L50](PHILOSOPHY.md#L35-L50) | 186 | Check event-log truth vs projections, trace rules, and raw artifact retention | `event-log-truth, projections, raw-artifacts` |
| `floops-own-behavior` | [L52–L75](PHILOSOPHY.md#L52-L75) | 232 | Understand declarative floop role composition and admitted-work progression | `floop-behavior, admitted-work-contract` |
| `actions-own-contracts` | [L77–L93](PHILOSOPHY.md#L77-L93) | 216 | Check action.json schema ownership, managed operations, and conservative crash rules | `action-contracts, ambiguous-completion` |
| `durable-state-owner` | [L95–L104](PHILOSOPHY.md#L95-L104) | 118 | Check single-reducer ownership and explicit stable ID propagation | `reducer-ownership, stable-ids` |
| `reactor-discipline` | [L106–L123](PHILOSOPHY.md#L106-L123) | 174 | Check cooperative poll reactor rules, nonblocking callbacks, and bounded buffers | `reactor-discipline, bounded-queues` |
| `safety-observability` | [L125–L135](PHILOSOPHY.md#L125-L135) | 134 | Check secret-reference resolution, Discord vs IRC safety, and disposable workspace rules | `secret-references, workspace-safety` |
| `stack-discipline` | [L137–L156](PHILOSOPHY.md#L137-L156) | 243 | Check C11/bash stack boundaries, deletion bias, and testing gate tiers | `stack-discipline, deletion-bias` |

## docs/architecture.md

Architecture — 247 lines (~3080 tok). [Full doc](architecture.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `system-shape` | [L7–L35](architecture.md#L7-L35) | 287 | High-level event flow from channel/CLI through bus, runs, reducers, and workspace | `system-shape, dataflow` |
| `ownership-boundaries` | [L37–L53](architecture.md#L37-L53) | 230 | Check what each architectural layer owns and must not own | `ownership-boundaries, layer-matrix` |
| `gateway-and-reactor` | [L55–L72](architecture.md#L55-L72) | 169 | Overview of the cooperative poll(2) reactor modules and gateway floop ownership | `reactor-modules, gateway-overview` |
| `intake-and-runs` | [L74–L97](architecture.md#L74-L97) | 252 | Per-run directory artifact layout and scheduler profile walking | `run-artifacts, intake-lifecycle` |
| `floops-and-agents` | [L99–L126](architecture.md#L99-L126) | 281 | How loop.json, agent packets, and native/llm/script executors compose | `floop-steps, agent-roles` |
| `admitted-work` | [L128–L154](architecture.md#L128-L154) | 308 | Bound work_manager controller loop, work_rev binding, and result_manager delivery | `admitted-work, work-rev, bound-controller` |
| `actions-and-operations` | [L156–L171](architecture.md#L156-L171) | 197 | Action discovery, intrinsics vs subprocesses, and managed_operation bus return | `action-discovery, managed-operation-overview` |
| `events-and-projections` | [L173–L189](architecture.md#L173-L189) | 165 | rt_append_event validation, separate state reducers, and replay semantics | `rt-append-event, reducer-stores` |
| `contexts-recovery` | [L191–L207](architecture.md#L191-L207) | 213 | Per-context run serialization, atomic writes, outbox claims, and crash ambiguity | `context-serialization, publication-outbox, recovery-overview` |
| `llm-boundary` | [L209–L219](architecture.md#L209-L219) | 119 | Model profile resolution, runtime/llm/ transport, and secret-boundary redaction | `llm-boundary, secret-redaction` |
| `entry-points` | [L221–L236](architecture.md#L221-L236) | 182 | Map runtime questions directly to owning C source files under runtime/ | `source-entry-points, c-modules` |
| `deliberate-non-goals` | [L238–L247](architecture.md#L238-L247) | 104 | Check explicit architectural non-goals before proposing new subsystems | `non-goals, restraint` |

## docs/concepts/actions.md

Actions — 1018 lines (~11436 tok). [Full doc](concepts/actions.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `actions-runtime-shape` | [L14–L119](concepts/actions.md#L14-L119) | 1382 | Inspect action discovery directories, intrinsic vs subprocess boundaries, and registry layout | `action-registry, intrinsic-actions, subprocess-actions` |
| `action-json-manifest` | [L121–L179](concepts/actions.md#L121-L179) | 534 | Look up every action.json manifest field: id, description, timeout_ms, outside_world, contract, exec, args_schema | `action-manifest, outside-world, timeout-ms` |
| `action-calling-guidance` | [L181–L209](concepts/actions.md#L181-L209) | 315 | Verify rule that action usage guidance belongs in action.json descriptions, not prompts | `calling-guidance, manifest-descriptions` |
| `action-args-schema` | [L211–L231](concepts/actions.md#L211-L231) | 222 | Check supported JSON Schema subset, required fields, type coercion, and invalid_args refusal | `args-schema, type-coercion, invalid-args` |
| `action-exec-forms` | [L233–L255](concepts/actions.md#L233-L255) | 159 | Compare intrinsic, shell script, and argv command execution forms in action.json | `exec-forms, action-exec-spec` |
| `action-allowlists` | [L257–L325](concepts/actions.md#L257-L325) | 729 | Configure per-agent action allowlists and explicit all_actions grants in agent.json | `agent-allowlists, all-actions` |
| `action-force-disable` | [L327–L359](concepts/actions.md#L327-L359) | 394 | Disable actions deployment-wide via config/floofclaw_config.json force_disable | `force-disable, deployment-disable` |
| `action-request-lifecycle` | [L361–L523](concepts/actions.md#L361-L523) | 2119 | Trace action_request, action_started, action_succeeded, action_failed, and ambiguous_completion crash recovery | `action-lifecycle, action-request, action-started, ambiguous-completion-action` |
| `action-run-sh-contract` | [L525–L736](concepts/actions.md#L525-L736) | 2020 | Implement stdin/stdout JSON envelopes, error fields, exit codes, and secret injection for subprocess actions | `run-sh-contract, stdin-json, action-secret-broker` |
| `action-add-walkthrough` | [L738–L871](concepts/actions.md#L738-L871) | 1241 | Step-by-step recipe for authoring, testing, and enabling a new action directory | `author-action, new-action-recipe` |
| `managed-operation-contract` | [L873–L1018](concepts/actions.md#L873-L1018) | 1569 | Implement data-returning managed_operation actions, completion tokens, deadlines, and operation_result wakes | `managed-operation, operation-result, completion-token` |

## docs/concepts/events-and-replay.md

Events and Replay — 391 lines (~4674 tok). [Full doc](concepts/events-and-replay.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `events-where` | [L20–L44](concepts/events-and-replay.md#L20-L44) | 115 | Locate per-run event_log.jsonl, bus.jsonl, and workspace/memory projection stores | `event-locations, bus-jsonl` |
| `event-min-shape` | [L46–L62](concepts/events-and-replay.md#L46-L62) | 94 | Check required fields on every accepted event record (event_id, seq, ts, type, source, payload) | `event-shape, event-seq` |
| `bus-envelope-shape` | [L64–L92](concepts/events-and-replay.md#L64-L92) | 259 | Inspect inbox bus envelope JSON fields, routing metadata, and context derivation | `bus-envelope, inbox-envelope` |
| `event-types` | [L94–L210](concepts/events-and-replay.md#L94-L210) | 1547 | Look up every canonical event type across runs, agents, actions, tasks, affairs, and operations | `event-types, canonical-events` |
| `action-request-identity` | [L212–L239](concepts/events-and-replay.md#L212-L239) | 410 | Verify runtime-minted actionreq_<run>_<seq> IDs and correlation across retries | `actionreq-id, request-identity` |
| `reducer-state-agent` | [L241–L257](concepts/events-and-replay.md#L241-L257) | 192 | Compare synchronous event reducers against native state-projection agents | `reducer-vs-agent, state-projection` |
| `apply-at-append` | [L259–L295](concepts/events-and-replay.md#L259-L295) | 419 | Trace rt_append_event validation, atomic append, and live reducer dispatch | `apply-at-append, live-reducer-path` |
| `event-replay` | [L297–L337](concepts/events-and-replay.md#L297-L337) | 474 | Run offline replay (fclaw replay) to rebuild materialized state deterministically from event_log.jsonl | `offline-replay, fclaw-replay` |
| `what-is-an-event` | [L339–L374](concepts/events-and-replay.md#L339-L374) | 387 | Distinguish durable behavioral events from diagnostic trace.jsonl entries and raw artifacts | `event-vs-trace, trace-jsonl` |
| `run-side-artifacts` | [L376–L391](concepts/events-and-replay.md#L376-L391) | 141 | Inspect numbered provider_calls, agent_outputs, and action_calls raw artifact directories | `provider-calls-dir, agent-outputs-dir, action-calls-dir` |

## docs/concepts/floofclaw_floop.md

The floofclaw floop — 252 lines (~3636 tok). [Full doc](concepts/floofclaw_floop.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `three-durable-things` | [L28–L43](concepts/floofclaw_floop.md#L28-L43) | 192 | Compare Affair, Task (work_rev), and Attempt (operation handle) models | `affair-model, task-work-rev, operation-attempt` |
| `floofclaw-loop` | [L45–L117](concepts/floofclaw_floop.md#L45-L117) | 1058 | Inspect step order and gating across preflight, chat_manager, review_manager, review_close, work_ground, work_manager, and result_manager | `preflight, chat-manager, review-manager, work-manager, result-manager` |
| `profile-options` | [L119–L131](concepts/floofclaw_floop.md#L119-L131) | 213 | Check loop.json options: one_pass, serialize_contexts, retry_attempts, operation_timeout_ms, gates | `one-pass, serialize-contexts, retry-attempts, operation-timeout-ms` |
| `floop-managed-ops` | [L133–L174](concepts/floofclaw_floop.md#L133-L174) | 521 | Trace operation_driver record/admit/bound/publish flow for detached workers | `operation-driver, completion-claim, timeout-claim` |
| `floop-actions` | [L176–L195](concepts/floofclaw_floop.md#L176-L195) | 263 | Review the floofclaw floop action set: work, affair_open, note_add, defer, affair_close, web_read, message | `affair-open, note-add, defer, affair-close, proactive-message` |
| `listen-blocks` | [L197–L207](concepts/floofclaw_floop.md#L197-L207) | 111 | Check event, memory, affairs, tasks, and usage listen projections fed to managers | `listen-blocks, memory-recall-cap` |
| `legacy-contexts` | [L209–L224](concepts/floofclaw_floop.md#L209-L224) | 216 | Understand per-route conversation context keys and inert pre-v0.28 shared context records | `conversation-route-key, legacy-contexts` |
| `watching-it-run` | [L226–L235](concepts/floofclaw_floop.md#L226-L235) | 123 | Monitor narration.jsonl via IRC ops_channel and app/pulse live board | `ops-channel, narration-jsonl, pulse-board` |
| `prompt-lessons` | [L237–L252](concepts/floofclaw_floop.md#L237-L252) | 196 | Review empirically learned prompt rules for small-model call envelopes and affair vs work split | `prompt-lessons, affair-vs-work` |

## docs/concepts/gateway-reactor.md

Gateway Reactor — 359 lines (~5031 tok). [Full doc](concepts/gateway-reactor.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `reactor-main-loop` | [L13–L49](concepts/gateway-reactor.md#L13-L49) | 357 | Trace collect_fds -> poll(2) -> on_fd -> tick_modules cooperative loop | `reactor-loop, collect-fds` |
| `reactor-modules-iface` | [L51–L77](concepts/gateway-reactor.md#L51-L77) | 211 | Implement or inspect the FcReactorModule callback interface | `fc-reactor-module, module-interface` |
| `reactor-tick-order` | [L79–L131](concepts/gateway-reactor.md#L79-L131) | 1289 | Check exact tick order of bus_wake, jobrunner, bus_intake, runtime, status, affair_watcher, janitor, and adapters | `tick-order, bus-wake, bus-intake, affair-watcher, janitor` |
| `reactor-job-model` | [L133–L158](concepts/gateway-reactor.md#L133-L158) | 258 | Inspect supervised child jobs for LLM calls and subprocess actions, limits, and reaping | `jobrunner, child-jobs, rt-job` |
| `reactor-pipe-handling` | [L160–L177](concepts/gateway-reactor.md#L160-L177) | 158 | Check nonblocking stdout/stderr pipe draining, SIGPIPE suppression, and output byte caps | `pipe-draining, job-output-cap` |
| `reactor-run-state-machine` | [L179–L223](concepts/gateway-reactor.md#L179-L223) | 466 | Trace scheduler states from intake through agent/action waits to terminal run_done or run_failed | `run-state-machine, scheduler-states` |
| `reactor-static-shape` | [L225–L262](concepts/gateway-reactor.md#L225-L262) | 429 | Inspect fixed scheduler pools, lazy calloc page faulting, and zero hot-path dynamic growth | `static-shape, scheduler-pool` |
| `reactor-poll-timeout` | [L264–L281](concepts/gateway-reactor.md#L264-L281) | 195 | Check how deadlines from jobs, affairs, operations, and reconnects compute poll(2) sleep timeout | `poll-timeout, reactor-sleep` |
| `reactor-channel-routing` | [L283–L310](concepts/gateway-reactor.md#L283-L310) | 339 | Follow how channel adapters feed bus inbox and tail workspace/logs/deliveries.jsonl | `channel-routing, deliveries-jsonl` |
| `reactor-replay-protection` | [L312–L325](concepts/gateway-reactor.md#L312-L325) | 182 | Verify gateway startup recovery, outbox reconciliation, and non-duplication of deliveries | `replay-protection, delivery-dedup` |
| `reactor-shutdown` | [L327–L350](concepts/gateway-reactor.md#L327-L350) | 341 | Inspect SIGTERM/SIGINT graceful drain, child termination, and instance lock cleanup | `gateway-shutdown, graceful-drain` |
| `reactor-dns` | [L352–L359](concepts/gateway-reactor.md#L352-L359) | 82 | Check nonblocking child-process DNS resolution helper used by TLS adapters | `nonblocking-dns, resolver-child` |

## docs/concepts/task-feature.md

Task feature — 240 lines (~3346 tok). [Full doc](concepts/task-feature.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `task-envelope` | [L9–L54](concepts/task-feature.md#L9-L54) | 433 | Inspect durable task JSON fields: task_id, kind, state, work_rev, working_memory, external, artifacts | `task-envelope, task-fields, working-memory` |
| `task-lifecycle` | [L56–L140](concepts/task-feature.md#L56-L140) | 1278 | Check task states, input task closure rules (autocomplete_message_task_on_send), and 32-slot store cap | `task-lifecycle, autocomplete-message-task-on-send, task-slot-cap` |
| `task-authority` | [L142–L148](concepts/task-feature.md#L142-L148) | 76 | Verify which task fields are runtime/reducer-owned vs model-writable | `task-authority, reducer-owned-fields` |
| `work-controllers` | [L150–L192](concepts/task-feature.md#L150-L192) | 662 | Check bind_task open_work binding, work_steps lineage, work_complete/work_blocked, and selected results | `bind-task, work-steps, work-complete, work-blocked` |
| `task-projection` | [L194–L232](concepts/task-feature.md#L194-L232) | 436 | Inspect active vs archived task projection rules and tasks_archive.jsonl | `task-projection, tasks-archive` |
| `task-compat` | [L234–L240](concepts/task-feature.md#L234-L240) | 73 | Check legacy task field and schema migration notes | `task-compatibility` |

## docs/getting-started/project-layout.md

Project Layout (current runtime) — 271 lines (~4450 tok). [Full doc](getting-started/project-layout.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `layout-top-level` | [L7–L20](getting-started/project-layout.md#L7-L20) | 525 | Map repository root folders: runtime/, adapters/, floops/, actions/, config/, scripts/, tools/, tests/, workspace/ | `top-level-dirs, repo-tree` |
| `layout-adapters` | [L22–L43](getting-started/project-layout.md#L22-L43) | 245 | Locate build-selected native adapters under adapters/ (ws, discord, irc, telegram) | `adapter-layout, adapters-dir` |
| `layout-runtime` | [L45–L159](getting-started/project-layout.md#L45-L159) | 1869 | Locate C modules inside runtime/ (scheduler, reducers, bus, gateway, llm, secure, support) | `runtime-layout, runtime-c-files` |
| `layout-runtime-paths` | [L161–L204](getting-started/project-layout.md#L161-L204) | 705 | Map workspace/ runs, bus inbox/processed, memory stores, logs, and .fclaw/run/ locks | `workspace-paths, fclaw-run-dir` |
| `layout-starting-fresh` | [L206–L253](getting-started/project-layout.md#L206-L253) | 524 | Understand workspace_task_id_collision and reset disposable workspaces safely via fclaw clear --yes | `starting-fresh, workspace-task-id-collision, fclaw-clear` |
| `layout-key-properties` | [L255–L271](getting-started/project-layout.md#L255-L271) | 199 | Check routine test gate summary (make checks, make test) and opt-in live smoke invocation | `layout-properties, test-gate-summary` |

## docs/getting-started/providers.md

Provider setup — 339 lines (~3702 tok). [Full doc](getting-started/providers.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `provider-resolution` | [L8–L31](getting-started/providers.md#L8-L31) | 266 | Trace model.ref -> model_profiles.json -> llm_registry.json -> auth store resolution | `profile-resolution, llm-registry-lookup` |
| `provider-native-tools` | [L33–L80](getting-started/providers.md#L33-L80) | 636 | Configure profile tool_calling mode (auto, native, prompt), prompt caching, and native tool normalization across providers | `native-tools, tool-calling, prompt-caching` |
| `provider-gemini` | [L82–L165](getting-started/providers.md#L82-L165) | 1000 | Configure Gemini API key, thinkingConfig effort settings, and Gemini model profiles | `gemini-key, gemini-setup` |
| `provider-openai` | [L167–L199](getting-started/providers.md#L167-L199) | 312 | Configure OpenAI chat completions and responses endpoints with API key auth | `openai-key, openai-responses` |
| `provider-anthropic` | [L201–L229](getting-started/providers.md#L201-L229) | 203 | Configure Anthropic Messages API provider and effort output_config | `anthropic-key, claude-api` |
| `provider-openrouter` | [L231–L253](getting-started/providers.md#L231-L253) | 154 | Configure OpenRouter chat/responses endpoints and provider rate/budget limits | `openrouter-key, openrouter-setup` |
| `provider-local` | [L255–L315](getting-started/providers.md#L255-L315) | 412 | Connect LM Studio, Ollama, vLLM, or LiteLLM local loopback OpenAI-compatible endpoints | `local-llm, ollama, vllm, lmstudio, litellm` |
| `provider-unsupported` | [L317–L325](getting-started/providers.md#L317-L325) | 104 | Check unsupported provider transports such as OAuth browser flows | `unsupported-providers, oauth-not-implemented` |
| `provider-verify` | [L327–L339](getting-started/providers.md#L327-L339) | 100 | Verify provider calls via live-smoke, provider_calls artifacts, and fclaw usage | `provider-verify, live-smoke` |

## docs/owner-decisions.md

Owner Decisions & Settled Conventions — 123 lines (~2067 tok). [Full doc](owner-decisions.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `decisions-boundaries` | [L8–L44](owner-decisions.md#L8-L44) | 608 | Check kernel vs floop placement rules and action schema vs prompt ownership | `walker-not-judge, boundary-test, action-schema-ownership` |
| `decisions-stack` | [L46–L57](owner-decisions.md#L46-L57) | 155 | Check C11/bash stack rule, optional native libraries, and grandfathered Python boundaries | `c11-stack, optional-libraries, grandfathered-python` |
| `decisions-durability` | [L59–L71](owner-decisions.md#L59-L71) | 191 | Check event-log truth, conservative outside-world crash recovery, and workspace reset rules | `ambiguous-completion, event-truth, workspace-reset` |
| `decisions-cli` | [L73–L89](owner-decisions.md#L73-L89) | 265 | Check default -a JSON/JSONL CLI output contract and gateway floop ownership rules | `cli-output-contract, agent-first-cli, gateway-floop-owner` |
| `decisions-extensions` | [L91–L100](owner-decisions.md#L91-L100) | 135 | Check directory discovery, no-dlopen rule, MCP-as-actions, and FCLAW_ADAPTERS build contract | `no-dlopen, mcp-generated-actions, fclaw-adapters` |
| `decisions-channels` | [L102–L110](owner-decisions.md#L102-L110) | 110 | Check Discord human-only rule and IRC automated probing convention | `discord-human-only, irc-probe-policy` |
| `decisions-releases` | [L112–L123](owner-decisions.md#L112-L123) | 158 | Check three-branch ownership, public manifest allowlist, and no-GitHub-Actions release policy | `branch-ownership, no-github-actions, public-release-policy` |

## docs/reference/cli.md

CLI Reference (current runtime) — 781 lines (~9292 tok). [Full doc](reference/cli.md).

| Section | Lines | ~Tok | Use when… | Tags |
| --- | --- | ---: | --- | --- |
| `cli-output-contract` | [L62–L90](reference/cli.md#L62-L90) | 259 | Verify -a default JSON/JSONL, -h human output, conflict exit status, and stdout/stderr split | `output-contract, agent-mode, human-mode` |
| `cli-run` | [L92–L149](reference/cli.md#L92-L149) | 689 | Run one synchronous message through a live gateway or embedded runtime and check exit codes 0/1/2 | `fclaw-run, exit-codes` |
| `cli-action` | [L151–L191](reference/cli.md#L151-L191) | 515 | List actions, execute one action directly with JSON args, or run action-owned auth flow | `fclaw-action, action-exec, action-auth` |
| `cli-operation-complete` | [L193–L223](reference/cli.md#L193-L223) | 380 | Submit a detached managed-operation completion claim with operation_id and token | `fclaw-operation-complete, completion-claim-cli` |
| `cli-policy` | [L225–L246](reference/cli.md#L225-L246) | 258 | Submit a one-shot external policy decision (allow or deny) or list deferred policy decisions without exposing tokens | `fclaw-policy, policy-decide, policy-list` |
| `cli-replay` | [L248–L259](reference/cli.md#L248-L259) | 97 | Replay one run's event_log.jsonl offline to inspect rebuilt state | `cli-replay, replay-command` |
| `cli-view` | [L261–L288](reference/cli.md#L261-L288) | 275 | Inspect a run's events, timing, provider calls, and action artifacts (-f, -d) | `fclaw-view, inspect-run` |
| `cli-usage` | [L290–L312](reference/cli.md#L290-L312) | 231 | Query token and call usage ledger totals filtered by agent or model profile | `fclaw-usage, usage-ledger` |
| `cli-cacheview` | [L314–L343](reference/cli.md#L314-L343) | 283 | Inspect prompt cache prefix overlap across consecutive provider calls for an agent | `fclaw-cacheview, prompt-cache` |
| `cli-auth` | [L345–L370](reference/cli.md#L345-L370) | 288 | Store, inspect, delete, or format secrets in the local auth store (set-stdin) | `fclaw-auth, set-stdin, secret-store` |
| `cli-bus` | [L372–L518](reference/cli.md#L372-L518) | 1553 | Publish raw bus envelopes or inspect workspace/logs/bus.jsonl | `fclaw-bus, bus-publish, bus-log` |
| `cli-affair` | [L520–L555](reference/cli.md#L520-L555) | 384 | Create, list, pause, resume, close, review, or schedule durable affairs | `fclaw-affair, affair-cli` |
| `cli-task-cancel` | [L557–L582](reference/cli.md#L557-L582) | 240 | Cancel an active durable task by explicit task_id | `fclaw-task-cancel, task-cancel` |
| `cli-gateway` | [L584–L626](reference/cli.md#L584-L626) | 503 | Start, run in foreground, query status, reload floop/config, or stop the gateway daemon | `fclaw-gateway, gateway-start, gateway-reload, gateway-status` |
| `cli-interactive` | [L628–L646](reference/cli.md#L628-L646) | 188 | Open daemon-optional interactive terminal chat (attaches to live gateway or runs embedded) | `fclaw-i, interactive-cli, embedded-interactive` |
| `cli-channel` | [L648–L671](reference/cli.md#L648-L671) | 279 | Run local line-oriented CLI, WS JSONL, or IRC terminal channel bridges | `fclaw-channel, channel-cli` |
| `cli-mcp` | [L673–L707](reference/cli.md#L673-L707) | 387 | Sync MCP server tool catalogs into actions/mcp/ or bind MCP secrets | `fclaw-mcp, mcp-sync-cli` |
| `cli-config` | [L709–L748](reference/cli.md#L709-L748) | 419 | Read or update floofclaw_config.json values and action force_disable entries via CLI | `fclaw-config, config-cli` |
| `cli-utilities` | [L750–L771](reference/cli.md#L750-L771) | 308 | Reset disposable workspaces, list discovered extensions/adapters/floops, print setup checklist, or check version | `fclaw-clear-cli, fclaw-actions, fclaw-adapters, fclaw-floops, fclaw-setup, fclaw-version` |
| `cli-internal` | [L773–L781](reference/cli.md#L773-L781) | 105 | Understand private child-process entrypoints such as internal agent-llm and --media handoff | `fclaw-internal, internal-agent-llm` |

