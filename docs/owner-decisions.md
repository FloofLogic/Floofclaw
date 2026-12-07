# Owner Decisions & Settled Conventions
<!-- ai-doc: category=contracts | tasks="Check standing owner architecture, stack, durability, CLI, extension, channel, and release decisions before changing a subsystem" | tags="owner-decisions, policy, conventions" -->

Durable subsystem-specific decisions extracted from project history and release
manifests. Check the relevant section before altering defaults, boundaries, or
packaging rules.

## Runtime boundaries and product ownership
<!-- ai: id=decisions-boundaries | tasks="Check kernel vs floop placement rules and action schema vs prompt ownership" | tags="walker-not-judge, boundary-test, action-schema-ownership" -->

- The C kernel is a walker, not a judge ([PHILOSOPHY.md](PHILOSOPHY.md)). If a
  runtime fix needs to know a product role, action name, or desired conversation
  outcome, repair the boundary contract instead.
- Capabilities live in the runtime; workflow policy lives in the floop. A floop
  may compose `llm`, `script`, and `native` steps in any mix (all-AI, mixed, or
  purely deterministic zero-LLM workflows), choose eager action catalogs or
  progressive `bootstrap_actions` discovery, and select `auto`/`native`/`prompt`
  tool calling per model profile without runtime hardcoding.
- Bad model tool calls are fixed in `action.json` descriptions and `args_schema`,
  not by growing agent prompts.
- Apps under `app/` (`pulse`, `runtime_flow`, `tokenwatch`) are pure read-only
  viewers of workspace artifacts; they never mutate runtime authority. **The
  filesystem is the status**: dashboard projections (such as Pulse) live outside
  the C binary and read durable files per
  [reference/workspace-status.md](reference/workspace-status.md), with
  `app/pulse/generate.py` shipped as the standalone reference implementation.
  The runtime records token facts (`daily_tokens`, usage ledger) and does not
  price model calls; `app/tokenwatch/` owns pricing tables.
- Managed external coding workers (`manage_codex`, `manage_claude`,
  `manage_hermes`) live outside the C kernel as subprocess actions using
  `fclaw internal detach` and `fclaw operation complete`, keeping worker CLI
  flags and process supervision out of `bin/fclaw`.
- Pre-execution action governance uses a generic external **policy gate**
  boundary (`allow` | `deny` | `defer` + one-shot `fclaw policy decide` token
  callback, fail-closed if unconfigured; [reference/policy-gates.md](reference/policy-gates.md)).
  The C kernel never manages policy rules, allowlists, webhooks, or human
  approval UX — human sign-off is just one external consumer alongside static
  pre-approval rules and external policy services.
- All LLM provider transport rules (URL, headers, media support, effort
  validation, response/usage extraction, and SSE streaming) live in one
  `LlmKind` table (`runtime/llm/kind.c`) so providers cannot land partially.
- Data-returning actions use `contract: "managed_operation"` and publish one
  correlated `operation_result` through the bus. There is no hidden same-run
  return channel.

## Stack and dependency limits
<!-- ai: id=decisions-stack | tasks="Check C11/bash stack rule, optional native libraries, and grandfathered Python boundaries" | tags="c11-stack, optional-libraries, grandfathered-python" -->

- New runtime code is C11; new tests and developer tooling are bash or tiny
  zero-dependency C11 utilities (such as `tools/docs_index.c`).
- OpenSSL 3 and libcurl are the only optional native runtime libraries.
  `make MOCK_ONLY=1` omits both cleanly.
- Existing static-app generators (`app/*/generate.py`) and `scripts/irc_probe.py`
  are grandfathered stdlib-only Python; they are not precedents for new runtime,
  build, or test-path Python dependencies.
- Subprocess actions under `actions/` sit outside the engine boundary and may use
  whatever runtime their own contract requires.

## Durability and crash recovery
<!-- ai: id=decisions-durability | tasks="Check event-log truth, conservative outside-world crash recovery, and workspace reset rules" | tags="ambiguous-completion, event-truth, workspace-reset" -->

- The filesystem is the database: no PostgreSQL, SQLite, Redis, or vector store.
- `event_log.jsonl` is behavioral truth; reducers apply at append time and
  `state.json` plus `workspace/memory/` stores are rebuildable projections.
- Outside-world actions record a durable start before execution. On crash
  recovery, a started request without a provable terminal event blocks as
  `ambiguous_completion` and is never replayed automatically.
- Never partially wipe `workspace/`. Use `fclaw clear -h --yes` in disposable
  deployments so monotonic run IDs and task/archive stores reset together.
- Raw provider and subprocess artifacts are retained under per-run directories;
  authorization headers are never written to artifacts.

## Public CLI and gateway ownership
<!-- ai: id=decisions-cli | tasks="Check default -a JSON/JSONL CLI output contract and gateway floop ownership rules" | tags="cli-output-contract, agent-first-cli, gateway-floop-owner" -->

- Public commands default to `-a` (compact JSON for one result, JSONL for
  streams on stdout; diagnostics on stderr). `-h` selects human terminal output
  (streaming incremental reply deltas live during embedded `fclaw run -h` and
  `fclaw -i -h`); passing both is an error.
- Any public CLI change updates both `-a` and `-h`, [reference/cli.md](reference/cli.md),
  examples, and `tests/test_cli_output_modes.sh`.
- `fclaw setup -h` prints a checklist and never mutates configuration.
- A live gateway owns the active floop. Clients omitting `--floop` follow it; a
  conflicting explicit `--floop` fails before bus publication. When no gateway
  is running, both `fclaw run` and `fclaw -i` run embedded in-process.
- `fclaw` decouples `FCLAW_ROOT` (runtime config and durable state) from
  `FCLAW_PROJECT_DIR` (`--dir` or external caller `$PWD`), confining project
  actions to the target directory without polluting it with `.fclaw/` or
  `workspace/`. (`FCLAW_HOME` remains dedicated to relocating the secret store.)

## Extensions and build-time adapter selection
<!-- ai: id=decisions-extensions | tasks="Check directory discovery, no-dlopen rule, MCP-as-actions, and FCLAW_ADAPTERS build contract" | tags="no-dlopen, mcp-generated-actions, fclaw-adapters" -->

- Actions (`actions/`), native adapters (`adapters/`), and floops (`floops/`) are
  discovered by directory with no central registration list and no `dlopen`.
- MCP servers are integrated by generating ordinary `actions/mcp/` wrappers via
  `fclaw mcp sync`, keeping MCP protocol code out of the C binary.
- Default `make` links only `ws`. Outward channels (`discord`, `irc`, `telegram`)
  must be passed via `FCLAW_ADAPTERS` on every `make` call, including tests,
  before restarting a bot.

## Channel safety and probing
<!-- ai: id=decisions-channels | tasks="Check Discord human-only rule and IRC automated probing convention" | tags="discord-human-only, irc-probe-policy" -->

- Discord is strictly a human channel. Automated probes, tests, and scripts never
  send to Discord ([discord_and_irc.md](discord_and_irc.md)).
- Automated deployed-bot probes run exclusively against an explicitly authorized
  IRC test deployment via `scripts/irc_probe.py`.
- Experiments and test suites run only in disposable isolated copies, never
  against an operator's live `workspace/` or deployed bot.

## Branches and public releases
<!-- ai: id=decisions-releases | tasks="Check three-branch ownership, public manifest allowlist, and no-GitHub-Actions release policy" | tags="branch-ownership, no-github-actions, public-release-policy" -->

- `main` is the neutral reusable engine; `fclaw_*` branches are deployed bot
  products (engine changes flow `main -> fclaw_*`, never the reverse); `release`
  is assembled from the public manifest and never merged back into `main`.
- No `.github/workflows` ship in public releases; verification and publication
  run locally through guarded release scripts.
- Public releases ship `app/pulse`, `app/runtime_flow`, and `app/tokenwatch`
  without generated `.json` snapshots, flatten the pinned `pluck` submodule
  source, and exclude private research (`dev_research/`) and internal workflow
  docs.
