# FloofClaw Documentation — AI Index

Generated from 44 active public docs (8392 lines, ~99525 tokens). Load only the doc or exact `[Lstart–Lend]` slice needed for your task.

## Always-true rules

- The kernel is a walker, not a judge ([PHILOSOPHY.md](PHILOSOPHY.md)). Put rules in the narrowest owner.
- `event_log.jsonl` is behavioral truth; `state.json` and durable stores are reducer-owned projections applied at append time.
- Outside-world actions with a durable start and no provable terminal result block as `ambiguous_completion`; never blind-replay.
- Public CLI commands default to `-a` (compact JSON/JSONL on stdout; diagnostics on stderr); `-h` is human terminal output.
- Discord is the human channel; automated deployed-bot probes run only on an authorized IRC test deployment ([discord_and_irc.md](discord_and_irc.md)).
- Check [owner-decisions.md](owner-decisions.md) before changing stack, release, channel, CLI, or durability contracts.
- For exact `##` line ranges of multi-section contracts, use [DOCS_SECTIONS_INDEX.md](DOCS_SECTIONS_INDEX.md).

## Fast local retrieval (deterministic, zero dependencies)

```sh
bash scripts/docs-index.sh --search "ambiguous_completion recovery"
bash scripts/docs-index.sh --search "managed_operation" --show
bash scripts/docs-index.sh --toc docs/concepts/actions.md
bash scripts/docs-index.sh --section docs/owner-decisions.md#decisions-channels
```

Multi-section contracts and large docs (11 files) have exact section line links in [`DOCS_SECTIONS_INDEX.md`](DOCS_SECTIONS_INDEX.md) (marked `§` below).

## Overview & positioning

| Document | Lines | ~Tok | Use when… | Tags |
| --- | ---: | ---: | --- | --- |
| [`README.md`](../README.md) | 189 | 2403 | Public entry point, quickstart, measured footprint, floop selector, and top-level doc links | `readme, quickstart` |
| [`getting-started/overview.md`](getting-started/overview.md) | 135 | 1659 | Operational runtime map: gateway modules, uniform managed-operation result flow, and recommended reading order | `operational-overview, reading-order` |
| [`what_is_floofclaw.md`](what_is_floofclaw.md) | 173 | 2189 | Positioning pitch: multi-agent orchestration over coding workers, glass-box provider artifacts, and durable perspective | `what-is-floofclaw, positioning, orchestration-pitch` |

## Philosophy, architecture & binding contracts

| Document | Lines | ~Tok | Use when… | Tags |
| --- | ---: | ---: | --- | --- |
| [`PHILOSOPHY.md`](PHILOSOPHY.md) [§](DOCS_SECTIONS_INDEX.md#docsphilosophymd) | 156 | 2010 | Canonical design rules, kernel boundary test, durability truth, and stack discipline | `philosophy, design-contract, boundary-test` |
| [`architecture.md`](architecture.md) [§](DOCS_SECTIONS_INDEX.md#docsarchitecturemd) | 247 | 3080 | Current runtime module map, layer ownership boundaries, dataflow, and source entry points | `architecture, ownership-map, module-map` |
| [`concepts/floof-struct-definitions.md`](concepts/floof-struct-definitions.md) | 142 | 1264 | Look up canonical JSON envelope shapes across runs, jobs, tasks, artifacts, and events | `struct-definitions, json-envelopes` |
| [`concepts/runstate-v1.3.8.md`](concepts/runstate-v1.3.8.md) | 168 | 1280 | Inspect immutable runstate.json scheduling and crash-recovery envelope specification | `runstate, runstate-v1-3-8, runstate-json` |
| [`concepts/task-feature.md`](concepts/task-feature.md) [§](DOCS_SECTIONS_INDEX.md#docsconceptstask-featuremd) | 240 | 3346 | Binding durable task envelope, lifecycle transitions, 32-slot task closing rule, work controllers, and projection | `task-feature, tasks-json, autocomplete-message-task, work-controller` |
| [`owner-decisions.md`](owner-decisions.md) [§](DOCS_SECTIONS_INDEX.md#docsowner-decisionsmd) | 123 | 2067 | Check standing owner architecture, stack, durability, CLI, extension, channel, and release decisions before changing a subsystem | `owner-decisions, policy, conventions` |

## Getting started & setup

| Document | Lines | ~Tok | Use when… | Tags |
| --- | ---: | ---: | --- | --- |
| [`getting-started/adding-an-action.md`](getting-started/adding-an-action.md) | 92 | 730 | Quickstart walkthrough for creating a new actions/ directory with action.json and run.sh | `adding-an-action, custom-action` |
| [`getting-started/adding-an-adapter.md`](getting-started/adding-an-adapter.md) | 110 | 994 | Quickstart walkthrough for adding a native C channel adapter directory under adapters/ | `adding-an-adapter, fc-adapter, custom-adapter` |
| [`getting-started/android-arm64.md`](getting-started/android-arm64.md) | 80 | 619 | Cross-compile the fclaw CLI binary for Android ARM64 / Termux via NDK and static deps | `android-arm64, termux, cross-compile` |
| [`getting-started/discord.md`](getting-started/discord.md) | 189 | 2317 | Build with FCLAW_ADAPTERS=discord, configure Discord Gateway token/channels, and handle media attachments | `discord-setup, discord-adapter, discord-media` |
| [`getting-started/first-run.md`](getting-started/first-run.md) | 108 | 998 | Execute the offline mock-backed hello floop, start a local gateway, and inspect your first run | `first-run, hello-floop` |
| [`getting-started/floops.md`](getting-started/floops.md) | 48 | 1175 | Compare shipped floops (hello, floofclaw, assistant, coder, watchdog, fast, thrash_cap) and gateway floop selection rules | `choosing-a-floop, shipped-floops, floofclaw-floop, assistant-floop, coder-floop, watchdog-floop` |
| [`getting-started/installation-and-build.md`](getting-started/installation-and-build.md) | 144 | 1290 | Build bin/fclaw from source on macOS or Linux, select FCLAW_ADAPTERS, MOCK_ONLY=1, and run make test | `installation-and-build, build-from-source, mock-only, onboard` |
| [`getting-started/irc.md`](getting-started/irc.md) | 117 | 1118 | Build with FCLAW_ADAPTERS=irc and configure TLS/plaintext IRC channels, nick, and ops_channel narration | `irc-setup, irc-adapter` |
| [`getting-started/mcp.md`](getting-started/mcp.md) | 237 | 2280 | Configure config/mcp.json and run fclaw mcp sync to generate ordinary actions from MCP tools/list catalogs | `mcp-servers, mcp-json, mcp-sync, mcp-bridge` |
| [`getting-started/prebuilt-binaries.md`](getting-started/prebuilt-binaries.md) | 44 | 471 | Download, verify SHA-256 checksums, and unpack official macOS arm64 and static Linux x86_64 musl release archives | `prebuilt-binaries, release-archives, sha256-verify` |
| [`getting-started/project-layout.md`](getting-started/project-layout.md) [§](DOCS_SECTIONS_INDEX.md#docsgetting-startedproject-layoutmd) | 271 | 4450 | Locate source directories, runtime C files, workspace artifact paths, and the workspace_task_id_collision reset rule | `project-layout, directory-map, workspace-task-id-collision, starting-fresh` |
| [`getting-started/providers.md`](getting-started/providers.md) [§](DOCS_SECTIONS_INDEX.md#docsgetting-startedprovidersmd) | 339 | 3702 | Configure LLM providers (Gemini, OpenAI, Anthropic, OpenRouter, local servers), model profiles, auth keys, and limits | `providers, llm-registry, model-profiles, gemini, openai, anthropic, openrouter` |
| [`getting-started/telegram.md`](getting-started/telegram.md) | 179 | 1679 | Build with FCLAW_ADAPTERS=telegram, configure BotFather token/polling, chunking, and media attachments | `telegram-setup, telegram-adapter, telegram-media` |

## Runtime concepts & subsystems

| Document | Lines | ~Tok | Use when… | Tags |
| --- | ---: | ---: | --- | --- |
| [`concepts/actions.md`](concepts/actions.md) [§](DOCS_SECTIONS_INDEX.md#docsconceptsactionsmd) | 1018 | 11436 | Author, validate, configure, and trace actions (action.json, args_schema, allowlists, force_disable, run.sh, and managed_operation) | `actions, action-json, args-schema, managed-operation, run-sh` |
| [`concepts/events-and-replay.md`](concepts/events-and-replay.md) [§](DOCS_SECTIONS_INDEX.md#docsconceptsevents-and-replaymd) | 391 | 4674 | Understand event_log.jsonl format, bus envelopes, event types, apply-at-append reducers, and offline replay | `events-and-replay, event-log-jsonl, replay, reducers` |
| [`concepts/executors.md`](concepts/executors.md) | 110 | 1547 | Choose and configure native, llm, and script agent executors plus model.ref profile lookup | `executors, native-executor, llm-executor, script-executor` |
| [`concepts/extensions.md`](concepts/extensions.md) | 221 | 2539 | Compare directory-discovered extension surfaces (actions, native adapters, floops) and why FloofClaw avoids dlopen | `extensions, directory-discovery, plugin-surfaces` |
| [`concepts/floofclaw_floop.md`](concepts/floofclaw_floop.md) [§](DOCS_SECTIONS_INDEX.md#docsconceptsfloofclaw_floopmd) | 252 | 3636 | Understand the flagship floofclaw floop: affairs, bound work revisions, managed operations, and four-manager routing | `floofclaw-floop, affairs, review-manager, work-manager, result-manager` |
| [`concepts/floops.md`](concepts/floops.md) | 229 | 2178 | Author loop.json step profiles, agent.json packets, gates, listen blocks, and prompt templates | `floops-concept, loop-json, agent-json, step-gates` |
| [`concepts/gateway-reactor.md`](concepts/gateway-reactor.md) [§](DOCS_SECTIONS_INDEX.md#docsconceptsgateway-reactormd) | 359 | 5031 | Understand the single-threaded poll(2) reactor, FcReactorModule order, jobrunner child processes, per-run state machine, and shutdown | `gateway-reactor, poll-reactor, fc-reactor-module, jobrunner` |
| [`concepts/testing.md`](concepts/testing.md) | 135 | 1969 | Understand make checks, make test, isolated test copies, make test-full, make robustness, and live-smoke layers | `testing, isolated-copy, robustness-gate, test-layers` |

## CLI & local API reference

| Document | Lines | ~Tok | Use when… | Tags |
| --- | ---: | ---: | --- | --- |
| [`reference/cli.md`](reference/cli.md) [§](DOCS_SECTIONS_INDEX.md#docsreferenceclimd) | 781 | 9292 | Exact flags, exit codes, and JSON/human shapes for every public fclaw subcommand | `cli-reference, fclaw-cli, subcommands` |
| [`reference/local-client-api-v1.md`](reference/local-client-api-v1.md) | 147 | 1740 | Inspect loopback HTTP/WebSocket local client routes (/v1/fchat, /v1/usage, status, auth) for local apps | `local-client-api, v1-fchat, loopback-http` |
| [`reference/policy-gates.md`](reference/policy-gates.md) | 129 | 1659 | Configure external pre-execution policy gates (allow, deny, defer), wire pre-approval rules or external policy services, and resolve deferred decisions with fclaw policy decide | `policy-gates, approval, pre-approval, fclaw-policy, governance` |
| [`reference/workspace-status.md`](reference/workspace-status.md) | 242 | 2920 | Read durable workspace files directly to monitor FloofClaw, build custom dashboards, or write a separate HTTP status sidecar | `workspace-status, pulse, monitoring, filesystem-api, dashboards` |

## Footprint, memory, durability & testing evidence

| Document | Lines | ~Tok | Use when… | Tags |
| --- | ---: | ---: | --- | --- |
| [`performance/durability.md`](performance/durability.md) | 49 | 659 | Check fsync policy, atomic temp-file replacement, torn-tail JSONL recovery, and ambiguous_completion refusal rules | `durability, fsync-policy, atomic-replace, torn-tail` |
| [`performance/footprint.md`](performance/footprint.md) | 138 | 1612 | Check measured C/H LOC, stripped release-small binary size, Mach physical_footprint vs RSS, and fixed scheduler pool caps | `footprint, binary-size, physical-footprint, pool-caps` |
| [`performance/heap-budget.md`](performance/heap-budget.md) | 161 | 1687 | Verify firmware-style static ownership, heap_guard counters, and per-event malloc allocation limits | `heap-budget, heap-guard, malloc-budget` |
| [`performance/rss_baseline.md`](performance/rss_baseline.md) | 74 | 924 | Run scripts/rss_soak.sh ad-hoc memory and workspace disk sampling reference | `rss-baseline, rss-soak` |
| [`performance/testing_investment.md`](performance/testing_investment.md) | 81 | 1077 | Review historical fuzz, SIGKILL chaos, thrash, disk-full, and regression campaign evidence | `testing-investment, fuzz-evidence, chaos-evidence, thrash-evidence` |
| [`performance/tls-verification.md`](performance/tls-verification.md) | 34 | 337 | Check OpenSSL peer certificate verification, hostname matching, and default trust root behavior | `tls-verification, openssl-verify, peer-certificates` |

## Channel safety, probing & project policies

| Document | Lines | ~Tok | Use when… | Tags |
| --- | ---: | ---: | --- | --- |
| [`CONTRIBUTING.md`](../CONTRIBUTING.md) | 46 | 582 | Contribution guidelines, C11/bash stack requirements, and required verification gates | `contributing, pull-requests` |
| [`SECURITY.md`](../SECURITY.md) | 68 | 948 | Security vulnerability reporting, threat posture, and secret-handling rules | `security, vulnerability-reporting, secret-handling` |
| [`discord_and_irc.md`](discord_and_irc.md) | 102 | 1056 | Verify hard channel safety rule: Discord is human-only; automated probes run exclusively on authorized IRC | `discord-and-irc, channel-safety, probe-convention` |
| [`testing/irc_probing.md`](testing/irc_probing.md) | 94 | 901 | Run end-to-end automated bot probes over an authorized IRC deployment with scripts/irc_probe.py | `irc-probing, irc-probe-py` |

