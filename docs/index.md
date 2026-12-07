# Documentation Index

> **[PHILOSOPHY.md](PHILOSOPHY.md) is the canonical design contract.**

Generated directory of all 41 documentation pages (verified by `make checks` via `scripts/docs-index.sh`). For AI task lookup and token budgets use [DOCS_INDEX.md](DOCS_INDEX.md); for exact section line ranges use [DOCS_SECTIONS_INDEX.md](DOCS_SECTIONS_INDEX.md).

## Overview & positioning

| Page | Lines | Scope |
| --- | ---: | --- |
| [Overview](getting-started/overview.md) | 135 | Operational runtime map: gateway modules, uniform managed-operation result flow, and recommended reading order |
| [What is FloofClaw](what_is_floofclaw.md) | 173 | Positioning pitch: multi-agent orchestration over coding workers, glass-box provider artifacts, and durable perspective |

## Philosophy, architecture & binding contracts

| Page | Lines | Scope |
| --- | ---: | --- |
| [FloofClaw philosophy](PHILOSOPHY.md) | 156 | Canonical design rules, kernel boundary test, durability truth, and stack discipline |
| [Architecture](architecture.md) | 247 | Current runtime module map, layer ownership boundaries, dataflow, and source entry points |
| [Floof struct definitions](concepts/floof-struct-definitions.md) | 142 | Look up canonical JSON envelope shapes across runs, jobs, tasks, artifacts, and events |
| [Runstate Spec v1.3.8](concepts/runstate-v1.3.8.md) | 168 | Inspect immutable runstate.json scheduling and crash-recovery envelope specification |
| [Task feature](concepts/task-feature.md) | 240 | Binding durable task envelope, lifecycle transitions, 32-slot task closing rule, work controllers, and projection |
| [Owner Decisions & Settled Conventions](owner-decisions.md) | 123 | Check standing owner architecture, stack, durability, CLI, extension, channel, and release decisions before changing a subsystem |

## Getting started & setup

| Page | Lines | Scope |
| --- | ---: | --- |
| [Adding an action](getting-started/adding-an-action.md) | 92 | Quickstart walkthrough for creating a new actions/ directory with action.json and run.sh |
| [Adding an adapter](getting-started/adding-an-adapter.md) | 110 | Quickstart walkthrough for adding a native C channel adapter directory under adapters/ |
| [Android ARM64 build](getting-started/android-arm64.md) | 80 | Cross-compile the fclaw CLI binary for Android ARM64 / Termux via NDK and static deps |
| [Discord setup](getting-started/discord.md) | 189 | Build with FCLAW_ADAPTERS=discord, configure Discord Gateway token/channels, and handle media attachments |
| [First Run](getting-started/first-run.md) | 108 | Execute the offline mock-backed hello floop, start a local gateway, and inspect your first run |
| [Choosing a floop](getting-started/floops.md) | 48 | Compare shipped floops (hello, floofclaw, assistant, coder, watchdog, fast, thrash_cap) and gateway floop selection rules |
| [Installation and Build](getting-started/installation-and-build.md) | 144 | Build bin/fclaw from source on macOS or Linux, select FCLAW_ADAPTERS, MOCK_ONLY=1, and run make test |
| [IRC in two minutes](getting-started/irc.md) | 117 | Build with FCLAW_ADAPTERS=irc and configure TLS/plaintext IRC channels, nick, and ops_channel narration |
| [MCP servers](getting-started/mcp.md) | 237 | Configure config/mcp.json and run fclaw mcp sync to generate ordinary actions from MCP tools/list catalogs |
| [Prebuilt binaries](getting-started/prebuilt-binaries.md) | 44 | Download, verify SHA-256 checksums, and unpack official macOS arm64 and static Linux x86_64 musl release archives |
| [Project Layout (current runtime)](getting-started/project-layout.md) | 271 | Locate source directories, runtime C files, workspace artifact paths, and the workspace_task_id_collision reset rule |
| [Provider setup](getting-started/providers.md) | 339 | Configure LLM providers (Gemini, OpenAI, Anthropic, OpenRouter, local servers), model profiles, auth keys, and limits |
| [Telegram](getting-started/telegram.md) | 179 | Build with FCLAW_ADAPTERS=telegram, configure BotFather token/polling, chunking, and media attachments |

## Runtime concepts & subsystems

| Page | Lines | Scope |
| --- | ---: | --- |
| [Actions](concepts/actions.md) | 1018 | Author, validate, configure, and trace actions (action.json, args_schema, allowlists, force_disable, run.sh, and managed_operation) |
| [Events and Replay](concepts/events-and-replay.md) | 391 | Understand event_log.jsonl format, bus envelopes, event types, apply-at-append reducers, and offline replay |
| [Executors and model profiles](concepts/executors.md) | 110 | Choose and configure native, llm, and script agent executors plus model.ref profile lookup |
| [Extensions](concepts/extensions.md) | 221 | Compare directory-discovered extension surfaces (actions, native adapters, floops) and why FloofClaw avoids dlopen |
| [The floofclaw floop](concepts/floofclaw_floop.md) | 252 | Understand the flagship floofclaw floop: affairs, bound work revisions, managed operations, and four-manager routing |
| [Floops](concepts/floops.md) | 229 | Author loop.json step profiles, agent.json packets, gates, listen blocks, and prompt templates |
| [Gateway Reactor](concepts/gateway-reactor.md) | 359 | Understand the single-threaded poll(2) reactor, FcReactorModule order, jobrunner child processes, per-run state machine, and shutdown |
| [Testing](concepts/testing.md) | 135 | Understand make checks, make test, isolated test copies, make test-full, make robustness, and live-smoke layers |

## CLI & local API reference

| Page | Lines | Scope |
| --- | ---: | --- |
| [CLI Reference (current runtime)](reference/cli.md) | 781 | Exact flags, exit codes, and JSON/human shapes for every public fclaw subcommand |
| [Local client API v1](reference/local-client-api-v1.md) | 147 | Inspect loopback HTTP/WebSocket local client routes (/v1/fchat, /v1/usage, status, auth) for local apps |
| [Generic policy gates](reference/policy-gates.md) | 129 | Configure external pre-execution policy gates (allow, deny, defer), wire pre-approval rules or external policy services, and resolve deferred decisions with fclaw policy decide |
| [Workspace status and monitoring contract](reference/workspace-status.md) | 242 | Read durable workspace files directly to monitor FloofClaw, build custom dashboards, or write a separate HTTP status sidecar |

## Footprint, memory, durability & testing evidence

| Page | Lines | Scope |
| --- | ---: | --- |
| [Durability policy](performance/durability.md) | 49 | Check fsync policy, atomic temp-file replacement, torn-tail JSONL recovery, and ambiguous_completion refusal rules |
| [FloofClaw runtime footprint](performance/footprint.md) | 138 | Check measured C/H LOC, stripped release-small binary size, Mach physical_footprint vs RSS, and fixed scheduler pool caps |
| [Heap budget](performance/heap-budget.md) | 161 | Verify firmware-style static ownership, heap_guard counters, and per-event malloc allocation limits |
| [RSS + disk baseline](performance/rss_baseline.md) | 74 | Run scripts/rss_soak.sh ad-hoc memory and workspace disk sampling reference |
| [Testing investment](performance/testing_investment.md) | 81 | Review historical fuzz, SIGKILL chaos, thrash, disk-full, and regression campaign evidence |
| [TLS verification](performance/tls-verification.md) | 34 | Check OpenSSL peer certificate verification, hostname matching, and default trust root behavior |

## Channel safety, probing & project policies

| Page | Lines | Scope |
| --- | ---: | --- |
| [Discord and IRC — channel conventions](discord_and_irc.md) | 102 | Verify hard channel safety rule: Discord is human-only; automated probes run exclusively on authorized IRC |
| [IRC probing — `scripts/irc_probe.py`](testing/irc_probing.md) | 94 | Run end-to-end automated bot probes over an authorized IRC deployment with scripts/irc_probe.py |

## Repository references

- [README](../README.md) — quickstart, footprint, and top-level map
- [Changelog](../CHANGELOG.md) — release changes, upgrade notes, and known limits
- [Contributing](../CONTRIBUTING.md) — contribution rules and test gates
- [Security](../SECURITY.md) — security reporting and secret-handling posture
