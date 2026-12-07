<!-- ai-doc: category=overview | tasks="Public entry point, quickstart, measured footprint, floop selector, and top-level doc links" | tags="readme, quickstart" -->
<div align="center">

<img width="100%" alt="FloofClaw — Tiny code. Sharp claws." src="docs/assets/floofclaw-github-social-card.png">

<p>
  <img height="20" alt="C11" src="https://img.shields.io/badge/C-C11-A8B9CC?style=flat&amp;logo=c&amp;logoColor=white">
  <img height="20" alt="Source build: ~577 KiB" src="https://img.shields.io/badge/source%20build-~577%20KiB-16A34A?style=flat">
  <img height="20" alt="Platforms: macOS, Linux, Android ARM64" src="https://img.shields.io/badge/macOS%20%7C%20Linux%20%7C%20Android-2563EB?style=flat">
  <a href="LICENSE"><img height="20" alt="Apache 2.0 license" src="https://img.shields.io/badge/license-Apache%202.0-D22128?style=flat&amp;logo=apache&amp;logoColor=white"></a>
</p>

<p>
  <a href="https://floofclaw.com/">Website</a> ·
  <a href="docs/index.md">Documentation</a> ·
  <a href="docs/DOCS_INDEX.md">AI Doc Index</a> ·
  <a href="docs/architecture.md">Architecture</a> ·
  <a href="docs/reference/cli.md">CLI reference</a>
</p>

</div>

**FloofClaw is a tiny C11 runtime for durable AI workflows.** It turns messages,
timers, API calls, and worker results into inspectable event-driven loops that
mix deterministic code with AI reasoning, survive restarts, and continue until
no work remains.

**~577 KiB all-adapter core · ~4.3 MiB idle RAM · native SSE streaming & tool
calling · progressive tool discovery · generic policy gates · macOS, Linux, and
Android ARM64**

## Quickstart

The offline path needs only a C11 compiler, `make`, and a POSIX userland. It
uses the committed mock-backed `hello` floop with no account, API key, daemon,
or network connection.

```bash
git clone https://github.com/FloofLogic/Floofclaw.git
cd Floofclaw
make -j4
./bin/fclaw run -h --text "hello"
```

Tagged releases include native macOS arm64 and static Linux x86_64 musl
archives ([Prebuilt binaries](docs/getting-started/prebuilt-binaries.md)).
Chat interactively with live token streaming (no daemon required) or run the
always-on local gateway:

```bash
./bin/fclaw -i -h                   # embedded streaming chat (attaches if gateway is up)
./bin/fclaw --dir /path/to/repo -i -h --floop coder   # run from any repo without polluting it
./bin/fclaw gateway start -h        # optional always-on background gateway
```

Configure a real model (Anthropic, OpenAI, Gemini, OpenRouter, or local
Ollama/vLLM), channels, and actions via `./scripts/onboard.sh`, or store a key
with `./bin/fclaw auth set-stdin -h gemini_key`
([Providers](docs/getting-started/providers.md)).

### Optional components

`libcurl` enables real HTTP providers; OpenSSL 3 enables TLS channels;
`make MOCK_ONLY=1` omits both (~493 KiB stripped). Optional actions and
read-only inspection apps may use `python3`, `jq`, or `curl`, but none sits
underneath the C runtime. Checkouts wanting `web_read` build `pluck` with:

```bash
git submodule update --init actions/common/web_read/_pluck
bash actions/common/web_read/build.sh
```

> [!NOTE]
> FloofClaw is not another chatbot framework. It is a tiny event-driven engine
> where deterministic scripts, AI steps, and detached workers compose cleanly
> on durable filesystem state. See [What is FloofClaw?](docs/what_is_floofclaw.md).

## Why FloofClaw

- **Native C11, firmware-bounded memory:** ~577 KiB stripped `release-small`
  binary carrying all four adapters (WS, Discord, IRC, Telegram); ~4.34 MiB
  idle and ~7.13 MiB at full 16/16 saturation.
- **Native streaming, tool calling, and prompt caching:** First-class SSE
  streaming and native provider tool calling across Anthropic, OpenAI, Gemini,
  and OpenRouter — plus **progressive tool discovery** (`bootstrap_actions` +
  append-only `action_list` promotion) that cuts Turn-1 tool payloads by >85%.
- **Mix deterministic code and AI freely:** Any step in a floop can be a zero-LLM
  `script`/`native` step or an `llm` agent. Slash commands (`/status`, `/tasks`,
  `/affairs`, `/policy`) and healthy watchdog checks burn **0 tokens**.
- **Filesystem as database and status:** Append-only `event_log.jsonl` is truth,
  projections rebuild on replay ([Events and Replay](docs/concepts/events-and-replay.md)),
  and dashboards read files directly ([Workspace Status](docs/reference/workspace-status.md)).
- **Generic external policy gates:** Enforce fail-closed pre-execution
  `allow` / `deny` / `defer` policies via any external script, rule engine,
  webhook, or human workflow ([Policy Gates](docs/reference/policy-gates.md)).

## Small enough to audit

Host measurements taken 2026-12-07 on arm64 macOS (Apple clang 17.0.0) in an
isolated copy; Linux archive measured from the static x86_64 musl builder.
Reproduce host numbers with `./scripts/metrics.sh`. Full breakdown:
[Footprint](docs/performance/footprint.md).

| What | Measured result |
| --- | ---: |
| `release-small` source build (all 4 adapters, stripped, macOS arm64) | **590,344 bytes (~577 KiB)** |
| `MOCK_ONLY=1` `-Oz -flto` stripped source build (zero external deps) | **504,504 bytes (~493 KiB)** |
| Static Linux x86_64 musl release binary (all 4 adapters, 0 shared libs) | **7,366,144 bytes (~7.0 MiB)** |
| Runtime C/header source (`runtime/`) | **46,009 lines** |
| Cold idle gateway Mach `phys_footprint` (`-O2` `ws` / `release-small` all 4) | **3.30 MiB / 4.34 MiB** |
| 250/s thrash load / 16/16 saturation peak Mach `phys_footprint` | **5.58 MiB / 7.13 MiB** |
| `floofclaw` `work_manager` Turn-1 request (progressive 5-tool bootstrap) | **6,482 B (−74% vs eager)** |
| `/status`, `/tasks`, `/affairs`, `/policy`, and healthy `watchdog` | **0 LLM calls (0 tokens)** |
| Quiet scheduled `affair_review` | **1 LLM call, 0 messages** |

## How it works

![A floop accepts an event, evaluates state, runs the next eligible AI or non-AI step, emits events, and repeats until the system is stable.](docs/assets/floop-stability-loop.png)

A **floop** is a declarative bundle of ordered, event-gated steps. The C kernel
walks the profile, validates envelopes, runs jobs, enforces policy gates,
appends events, and waits for consequences; product behavior stays in `floops/`,
agent packets, and `actions/` manifests ([Architecture](docs/architecture.md)).

```text
floops/     shippable loop + agent bundles
actions/    declared capabilities (incl. git_worktree, manage_codex/claude, _policy/)
adapters/   build-selected native channel transports (ws, discord, irc, telegram)
runtime/    the C11 kernel
workspace/  event logs, projections, and per-run raw artifacts
tests/      isolated unit, integration, contract, and robustness checks
```

Inspect any run directly from the CLI (`-a` JSON default, `-h` human terminal):

```bash
./bin/fclaw view -h -f -d <run_id>
./bin/fclaw replay -a workspace/runs/<run_id>/event_log.jsonl
./bin/fclaw usage -h
./bin/fclaw cacheview -h --agent assistant -n 8
./bin/fclaw policy list -h
```

## Pick a floop

| Floop | Best for | Model needed? |
| --- | --- | --- |
| `hello` | Offline smoke tests and zero-account first run | No (mock-backed) |
| `floofclaw` | Flagship async assistant: answers immediately while a 5-tool progressive-discovery worker handles background work, affairs, and proactive results | Yes (0 tokens on `/status`) |
| `assistant` | Lean synchronous chat & tool assistant: 0-LLM slash commands, 7-tool progressive discovery, affairs, and policy-gate support | Yes (0 tokens on `/status`) |
| `coder` | Lean coding loop: deterministic `--dir` repo preflight + progressive-discovery coding agent | Yes (0 tokens on `/status`) |
| `watchdog` | Deterministic-first health/git watchdog that wakes AI triage only on failure | Only on failure |

See [Choosing a floop](docs/getting-started/floops.md) for details and profiles.

## Extend, MCP, media, and targets

- **Directory extensions** (no central registry, no `dlopen`): drop a directory
  into `actions/`, `adapters/`, or `floops/` ([Extensions](docs/concepts/extensions.md)).
- **MCP servers:** paste `mcpServers` into `config/mcp.json` and run
  `./bin/fclaw mcp sync -h` to generate ordinary actions — automatically
  discovered by `floofclaw` and `assistant` via `action_list` ([MCP](docs/getting-started/mcp.md)).
- **Isolated worktrees & detached workers:** `git_worktree`, `manage_claude`,
  `manage_codex`, and `manage_hermes` run cleanly as external subprocess actions.
- **Inbound media & targets:** Discord/Telegram attachments flow safely through
  bounded model children; builds natively on macOS, Linux, and Android ARM64.

## Tested like a runtime

```bash
make checks && make test
```

The routine offline gate verifies doc indexes/links, 55 unit tests, 217
integration tests across 4 isolated shards, 23 shell contract probes, fixture
isolation, and hermetic smoke tests in under a minute. `make test-full` adds
build-selection and packaging contracts; `make robustness` adds ASan, UBSan,
small-stack, fuzz, chaos, disk-full, and thrash campaigns
([Testing investment](docs/performance/testing_investment.md)).

## Go deeper

- [Documentation Index](docs/index.md) · [AI Doc Index](docs/DOCS_INDEX.md) · [Exact Section Index](docs/DOCS_SECTIONS_INDEX.md)
- [Philosophy](docs/PHILOSOPHY.md) · [Architecture](docs/architecture.md) · [Owner Decisions](docs/owner-decisions.md)
- [CLI Reference](docs/reference/cli.md) · [Policy Gates](docs/reference/policy-gates.md) · [Workspace Status](docs/reference/workspace-status.md)

## License

FloofClaw is open source under the [Apache License 2.0](LICENSE).
