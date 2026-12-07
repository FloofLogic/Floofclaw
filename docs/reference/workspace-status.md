# Workspace status and monitoring contract
<!-- ai-doc: category=reference | tasks="Read durable workspace files directly to monitor FloofClaw, build custom dashboards, or write a separate HTTP status sidecar" | tags="workspace-status, pulse, monitoring, filesystem-api, dashboards" -->

**The filesystem is the status.** FloofClaw keeps dashboard projections out of
the C runtime binary. Every piece of live and historical truth is written as
plain UTF-8 JSON or JSONL files under `<FCLAW_ROOT>` using atomic file
renames (`write temp -> fsync -> rename`) or append-only line writes.

External dashboards, terminal watchers, monitoring floops, and optional HTTP
sidecars read these files directly without talking to the gateway or mutating
runtime state.

## File map
<!-- ai: id=workspace-status-file-map | tasks="Look up every durable workspace and daemon status file path, format, and write mode" | tags="status-files, workspace-paths, file-map" -->

| Path (under `<FCLAW_ROOT>`) | Format | Write mode | What it tells you |
| --- | --- | --- | --- |
| `config/floofclaw_config.json` | JSON | Operator edit | `bot_name`, `default_floop`, enabled channels, `force_disable` |
| `.fclaw/run/gateway.pid` | Text (int) | Gateway start | Live daemon PID (verify with `kill -0 <pid>`) |
| `.fclaw/run/gateway.loop` | Text (name) | Gateway start | Active floop owned by the live gateway |
| `.fclaw/run/gateway.status.sock` | Unix socket | Live reactor | Instant JSON snapshot of active runs, jobs, inbox count, reactor stats |
| `workspace/memory/state/affairs.json` | JSON | Atomic rename | Standing concerns, review deadlines, notes |
| `workspace/memory/state/tasks.json` | JSON | Atomic rename | Active/recent input and work tasks, `work_rev`, `state.external` |
| `workspace/memory/state/tasks_archive.jsonl` | JSONL | Append-only | Archived terminal tasks (line count = archived count) |
| `workspace/memory/state/operations.json` | JSON | Atomic rename | Detached managed worker operations and completion deadlines |
| `workspace/memory/state/policy_pending.json` | JSON (0600) | Atomic rename | Deferred policy gate records awaiting `fclaw policy decide` (tokens cleared on resolution) |
| `workspace/memory/state/work_steps.json` | JSON | Atomic rename | Bound work-step dispatch and retry ledger |
| `workspace/logs/bus.jsonl` | JSONL | Append-only | Inbound bus events (`user_message`, `affair_review`, `operation_result`, `operation_completed`, custom events) |
| `workspace/logs/deliveries.jsonl` | JSONL | Append-only | Committed outbound replies (`delivery.origin_event_id`, `delivery.text`, `run_id`) |
| `workspace/logs/llm_usage.jsonl` | JSONL | Append-only | Current segment LLM call token/char/duration facts |
| `workspace/logs/narration.jsonl` | JSONL | Append-only | Runtime narration notes (worker starts/finishes, task cap warnings) |
| `workspace/logs/rejected_events.jsonl` | JSONL | Append-only | Malformed or rejected events |
| `workspace/logs/gateway.log` | Text | Append-only | Human-readable daemon narration and error lines |
| `workspace/runs/run_NNNNNN/event_log.jsonl` | JSONL | Append-only | Authoritative per-run event stream (sole truth for that run) |
| `workspace/runs/run_NNNNNN/runstate.json` | JSON | Atomic rename | Scheduler run lifecycle state (`active`, `done`, `failed`, `canceled`) |
| `workspace/runs/run_NNNNNN/state.json` | JSON | Atomic rename | Reduced per-run projection |
| `workspace/runs/run_NNNNNN/provider_calls/` | JSON files | Per-call write | Raw wire request/response/meta artifacts (`*_raw_request.json`, `*_meta.json`) |
| `workspace/runs/run_NNNNNN/action_calls/` | JSON/text | Per-call write | Subprocess action stdin, stdout, stderr (`NNN_<rid>.{input.json,output.json,stderr}`) |

## Exact schemas
<!-- ai: id=workspace-status-schemas | tasks="Inspect field-level JSON schemas for gateway.pid, affairs.json, tasks.json, operations.json, bus.jsonl, deliveries.jsonl, and run event logs" | tags="status-schemas, pulse-fields, json-contracts" -->

### Gateway liveness (`.fclaw/run/`)

- `.fclaw/run/gateway.pid`: decimal PID of the running daemon. Treat the
  gateway as running only if the PID parses as `> 0` and `kill(pid, 0)`
  succeeds (or returns `EPERM`).
- `.fclaw/run/gateway.loop`: single-line active floop name (for example
  `floofclaw`, `coder`, or `watchdog`).
- `.fclaw/run/gateway.status.sock`: connecting and reading until EOF returns a
  single JSON document with `gateway.{running,pid}`,
  `runs.{active,waiting_action_slot,completed,failed}`,
  `jobs.{active,queued}`, `bus.inbox_count`, and per-module `reactor` counters.
  The same snapshot is printed by `./bin/fclaw gateway status -a`.

### Standing concerns (`workspace/memory/state/affairs.json`)

```json
{
  "affairs": [
    {
      "affair_id": "aff_000001",
      "context_id": "chat:cli",
      "status": "active",
      "manage": "Watch build status and summarize failures.",
      "next_review_at_ms": 1796520000000,
      "created_ms": 1796519000000,
      "notes": [{ "text": "Latest check green." }]
    }
  ]
}
```

Monitoring rules:

- `status == "active"` with `next_review_at_ms == 0` means the affair is
  **dormant** (no wake timer armed).
- `status == "active"` with `0 < next_review_at_ms < now_ms - 60000` means the
  scheduled review is **overdue**.

### Tasks (`workspace/memory/state/tasks.json` and `tasks_archive.jsonl`)

```json
{
  "tasks": [
    {
      "task_id": "task_run_001_000002",
      "kind": "work",
      "input": null,
      "state": {
        "status": "working",
        "work": "Build frogger.html",
        "done_when": "frogger.html exists",
        "work_rev": 1,
        "external": {
          "handle": "op_actionreq_run_001_000013",
          "action": "manage_codex",
          "status": "running",
          "work_rev": 1,
          "result_excerpt": ""
        },
        "updated_ms": 1796519898032
      }
    }
  ]
}
```

- Active capacity is firmware-bounded at 32 items in `tasks.json`. Completed
  tasks age into append-only `tasks_archive.jsonl` (one JSON object per line).
- For `kind == "input"` tasks, the original prompt lives in `input.text` when
  `state.work` is null or empty.

### Managed operations (`workspace/memory/state/operations.json`)

```json
{
  "operations": [
    {
      "handle": "op_actionreq_run_001_000013",
      "worker_handle": "codex_actionreq_run_001_000013",
      "action": "manage_codex",
      "task_id": "task_run_001_000008",
      "status": "running",
      "work_rev": 1,
      "deadline_ms": 1796521749438
    }
  ]
}
```

- `status == "running"` with `deadline_ms == 0` is a warning condition (no
  completion timeout armed).
- Worker-specific logs and artifacts live under `workspace/logs/<tool>_ops/`
  (for example `workspace/logs/codex_ops/<worker_handle>/state.json`).

### Interleaved messages (`workspace/logs/bus.jsonl` + `deliveries.jsonl`)

Each line in `bus.jsonl` is an inbound envelope:

```json
{"event_id":"bus_000001","ts":"2026-12-06T01:18:38Z","channel":"cli","type":"user_message","payload":{"text":"hello","ref":{"nick":"alice"}}}
```

Each line in `deliveries.jsonl` is a committed outbound reply:

```json
{"run_id":"run_001","request_id":"actionreq_run_001_000006","delivery":{"origin_event_id":"bus_000001","channel":"cli","text":"Hi there."}}
```

Correlation rules:

- Match `delivery.origin_event_id` against `bus.jsonl` `event_id`.
- `request_id == "run_failed"` marks a failure notice delivered to the user.
- If the matched bus origin has `type` in `{"affair_review", "operation_result"}`,
  the outbound delivery is **proactive** (initiated by a timer or detached
  worker rather than a direct user turn).

### Per-run truth (`workspace/runs/run_*/event_log.jsonl`)

Each run directory is named monotonically (`run_001`, `run_002`, ...). Reading
`event_log.jsonl` line by line gives the complete lifecycle:

- First line `type` and `ts` give `origin_kind` and `start_ms`.
- Every `type == "action_request"` carries `payload.action`.
- Terminal line `type` is one of `run_done`, `run_failed`, or `run_canceled`
  (with `ts` as `end_ms` and optional `payload.reason`). A run without a
  terminal line is `active`.

## What changes during a run
<!-- ai: id=workspace-status-run-timeline | tasks="Follow the exact filesystem mutation order during a run for pollers and file watchers" | tags="file-watching, run-lifecycle, atomic-writes" -->

If you are writing a poller, `fswatch`/`inotify` watcher, or custom UI, this is
the exact order files change during a live run:

1. **Intake**: new line appended to `workspace/logs/bus.jsonl`; envelope file
   moves from `workspace/bus/inbox/` to `workspace/bus/processed/`.
2. **Run start**: new directory `workspace/runs/run_NNNNNN/` appears with
   `runstate.json` (`active`) and `event_log.jsonl` (starting with the origin
   event + `run_started`).
3. **LLM / action steps**: `provider_calls/*_{raw_request,meta}.json` and
   `action_calls/*_{input,output}.json` are written; `event_log.jsonl` grows;
   `tasks.json`, `affairs.json`, and `operations.json` are atomically renamed
   whenever state changes.
4. **Detached worker (optional)**: `operations.json` gains a `running` entry;
   when the worker finishes, a completion claim appends to `bus.jsonl` and
   triggers a follow-up `operation_result` run.
5. **Delivery**: committed reply appends to `workspace/logs/deliveries.jsonl`.
6. **Completion**: terminal event (`run_done` / `run_failed` / `run_canceled`)
   appends to `event_log.jsonl`, `runstate.json` atomically updates to its
   terminal status, and `workspace/logs/llm_usage.jsonl` appends token facts.

Because JSON state files are replaced via atomic rename and JSONL logs are
append-only, readers never observe half-written JSON objects (for JSONL, ignore
a trailing incomplete line without `\n` if tailing mid-write).

## Reference implementation and separate HTTP sidecar
<!-- ai: id=workspace-status-reference-app | tasks="Run standalone app/pulse/generate.py or wrap build_pulse() in a separate HTTP status sidecar" | tags="pulse-reference, http-sidecar, generate-py" -->

FloofClaw ships a standalone, stdlib-only reference implementation in
`app/pulse/generate.py` that reads the files above directly and outputs the
bounded `schema_version: 1` Pulse JSON consumed by `app/pulse/index.html`:

```bash
# Write app/pulse/pulse.json atomically
python3 app/pulse/generate.py --repo-root .

# Or stream JSON directly to stdout for scripts / jq
python3 app/pulse/generate.py --repo-root . --out -
```

If you want a live HTTP `/pulse` endpoint (separate from `bin/fclaw`, so the C
runtime stays lean), run a thin sidecar in its own process that imports
`build_pulse()` from `app/pulse/generate.py`:

```python
from http.server import BaseHTTPRequestHandler, HTTPServer
import json, sys
sys.path.insert(0, "app/pulse")
from generate import build_pulse

class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path != "/pulse":
            self.send_error(404); return
        body = json.dumps(build_pulse(".")).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

HTTPServer(("127.0.0.1", 8099), Handler).serve_forever()
```

Keep any sidecar bound to loopback (`127.0.0.1`) or behind your own
authentication layer — `workspace/` files contain conversation history and tool
outputs.

See also [docs/reference/local-client-api-v1.md](local-client-api-v1.md) for
the authenticated loopback WebSocket chat and usage/cacheview routes owned by
the gateway.
