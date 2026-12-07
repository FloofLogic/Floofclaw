# Pulse

Pulse is a standalone, stdlib-only reference dashboard for a FloofClaw
workspace: what the bot is watching, what it is working on, what its recent
runs did, and what was said.

**The filesystem is the status.** Pulse does not call the gateway, does not
require `bin/fclaw` to be running, and does not mutate runtime state.
`app/pulse/generate.py` reads the durable workspace files directly (documented
in [docs/reference/workspace-status.md](../../docs/reference/workspace-status.md))
and atomically writes one bounded `schema_version: 1` JSON view model:

- `config/floofclaw_config.json` — bot identity
- `.fclaw/run/gateway.pid` + `.fclaw/run/gateway.loop` — live gateway PID and
  active floop with a real `kill(pid, 0)` liveness check
- `workspace/memory/state/affairs.json` — standing concerns, next review times,
  notes; flags dormant and overdue active affairs
- `workspace/memory/state/tasks.json` (+ `tasks_archive.jsonl` count) — work
  tasks, revisions, attempt state
- `workspace/memory/state/operations.json` — detached worker operations and
  their completion deadlines
- `workspace/logs/bus.jsonl` + `workspace/logs/deliveries.jsonl` — interleaved
  message log, highlighting proactive replies and failures
- `workspace/runs/run_*/event_log.jsonl` — recent runs, origin kinds, action
  calls, and outcomes

> **Snapshot warning:** generated `pulse.json` files are local evidence, not a
> statement of the repository's current version, branch, gateway liveness, or
> product status. Public source releases omit the snapshot. Regenerate only
> against a scratch or explicitly authorized local workspace; never read or
> publish a live user's conversation merely to refresh documentation.

## Generate

From the repo root:

```bash
python3 app/pulse/generate.py --repo-root .
```

To emit the JSON directly to stdout (for pipelines or a separate HTTP sidecar):

```bash
python3 app/pulse/generate.py --repo-root . --out -
```

## Serve

```bash
cd app/pulse
python3 -m http.server 8003
```

Open `http://127.0.0.1:8003/`. The page is fully static: it re-reads
`pulse.json` every 8 seconds (and on the Refresh button). Freshness comes from
re-running `generate.py` — `scripts/up.sh` does that on a loop; standalone,
rerun it by hand or wrap `build_pulse()` in your own separate HTTP sidecar (see
[docs/reference/workspace-status.md](../../docs/reference/workspace-status.md)).
