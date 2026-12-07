#!/usr/bin/env python3
"""Standalone Pulse snapshot generator — reads FloofClaw workspace files directly.

The filesystem IS the status: FloofClaw does not embed a dashboard projection
in the C binary. This stdlib-only reference implementation reads durable JSON,
JSONL, and run files directly from a FloofClaw root and writes a bounded
schema_version=1 Pulse view model for app/pulse/app.js or any custom viewer.

See docs/reference/workspace-status.md for the complete file contract and an
example separate HTTP sidecar pattern that imports build_pulse().
"""

import argparse
from datetime import datetime, timezone
import errno
import json
import os
from pathlib import Path
import sys
import time

PULSE_MAX_AFFAIRS = 32
PULSE_MAX_TASKS = 128
PULSE_MAX_OPERATIONS = 128
PULSE_MAX_BUS = 256
PULSE_MAX_MESSAGES = 80
PULSE_MAX_RUNS = 80
PULSE_MAX_RUN_NAMES = 256
PULSE_MAX_WARNINGS = 96
PULSE_NOTE_KEEP = 6
PULSE_ACTION_KEEP = 16


def _read_json(path: Path):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def _iter_jsonl(path: Path):
    try:
        with path.open("r", encoding="utf-8", errors="replace") as fh:
            for line in fh:
                line = line.strip()
                if not line:
                    continue
                try:
                    obj = json.loads(line)
                except ValueError:
                    continue
                if isinstance(obj, dict):
                    yield obj
    except OSError:
        return


def _iso_to_ms(value) -> int:
    if not isinstance(value, str) or not value:
        return 0
    text = value.strip()
    if text.endswith("Z"):
        text = text[:-1] + "+00:00"
    try:
        dt = datetime.fromisoformat(text)
    except ValueError:
        return 0
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    return int(dt.timestamp() * 1000)


def _wall_iso(now_ms: int) -> str:
    return datetime.fromtimestamp(now_ms / 1000.0, tz=timezone.utc).strftime(
        "%Y-%m-%dT%H:%M:%SZ"
    )


def _as_str(value, fallback: str = "") -> str:
    return value if isinstance(value, str) else fallback


def _as_int(value, fallback: int = 0) -> int:
    if isinstance(value, bool):
        return fallback
    if isinstance(value, (int, float)):
        return int(value)
    return fallback


def _pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    try:
        os.kill(pid, 0)
        return True
    except OSError as exc:
        return exc.errno == errno.EPERM


def _add_warning(warnings: list, text: str) -> None:
    if len(warnings) < PULSE_MAX_WARNINGS:
        warnings.append(text)


def _collect_gateway(root: Path, warnings: list) -> dict:
    pid_path = root / ".fclaw/run/gateway.pid"
    loop_path = root / ".fclaw/run/gateway.loop"
    pid = 0
    try:
        pid = int(pid_path.read_text(encoding="utf-8").strip())
    except (OSError, ValueError):
        pid = 0
    running = _pid_alive(pid)
    loop_name = None
    try:
        raw_loop = loop_path.read_text(encoding="utf-8").strip()
        if raw_loop:
            loop_name = raw_loop
    except OSError:
        loop_name = None
    if not running:
        _add_warning(warnings, "gateway is not running")
    return {
        "running": running,
        "pid": pid if running else None,
        "loop": loop_name,
        "started_ts": None,
    }


def _collect_affairs(root: Path, now_ms: int, warnings: list):
    data = _read_json(root / "workspace/memory/state/affairs.json")
    raw_items = data.get("affairs") if isinstance(data, dict) else None
    if not isinstance(raw_items, list):
        return [], False
    affairs = []
    truncated = False
    for item in raw_items:
        if len(affairs) >= PULSE_MAX_AFFAIRS:
            truncated = True
            break
        if not isinstance(item, dict):
            continue
        affair_id = _as_str(item.get("affair_id"))
        status = _as_str(item.get("status"))
        next_review_at_ms = _as_int(item.get("next_review_at_ms"))
        raw_notes = item.get("notes") if isinstance(item.get("notes"), list) else []
        notes = []
        for note in raw_notes[-PULSE_NOTE_KEEP:]:
            if isinstance(note, dict) and isinstance(note.get("text"), str):
                notes.append(note["text"])
        entry = {
            "affair_id": affair_id,
            "context_id": _as_str(item.get("context_id")),
            "status": status,
            "manage": _as_str(item.get("manage")),
            "next_review_at_ms": next_review_at_ms,
            "notes": notes,
            "created_ms": _as_int(item.get("created_ms")),
        }
        if status == "active" and not next_review_at_ms:
            entry["dormant"] = True
            _add_warning(
                warnings,
                f"affair {affair_id} is active but has no next review armed (dormant)",
            )
        if status == "active" and next_review_at_ms and next_review_at_ms < now_ms - 60000:
            _add_warning(
                warnings,
                f"affair {affair_id} review is overdue and has not fired",
            )
        affairs.append(entry)
    affairs.sort(
        key=lambda a: (
            0 if a["status"] == "active" else 1,
            a["next_review_at_ms"] if a["next_review_at_ms"] else (1 << 62),
        )
    )
    return affairs, truncated


def _collect_tasks(root: Path):
    data = _read_json(root / "workspace/memory/state/tasks.json")
    raw_items = data.get("tasks") if isinstance(data, dict) else None
    tasks = []
    truncated = False
    if isinstance(raw_items, list):
        for item in raw_items:
            if len(tasks) >= PULSE_MAX_TASKS:
                truncated = True
                break
            if not isinstance(item, dict):
                continue
            state = item.get("state") if isinstance(item.get("state"), dict) else {}
            inp = item.get("input") if isinstance(item.get("input"), dict) else {}
            work = _as_str(state.get("work")) or _as_str(inp.get("text"))
            tasks.append(
                {
                    "task_id": _as_str(item.get("task_id")),
                    "kind": _as_str(item.get("kind")),
                    "status": _as_str(state.get("status")),
                    "work": work,
                    "done_when": _as_str(state.get("done_when")),
                    "work_rev": _as_int(state.get("work_rev")),
                    "external": state.get("external") if "external" in state else None,
                    "updated_ms": _as_int(state.get("updated_ms")),
                }
            )
    archived = 0
    archive_path = root / "workspace/memory/state/tasks_archive.jsonl"
    try:
        with archive_path.open("r", encoding="utf-8", errors="replace") as fh:
            for line in fh:
                if line.strip():
                    archived += 1
    except OSError:
        pass
    return tasks, archived, truncated


def _collect_operations(root: Path, warnings: list):
    data = _read_json(root / "workspace/memory/state/operations.json")
    raw_items = data.get("operations") if isinstance(data, dict) else None
    if not isinstance(raw_items, list):
        return [], False
    operations = []
    truncated = False
    for item in raw_items:
        if len(operations) >= PULSE_MAX_OPERATIONS:
            truncated = True
            break
        if not isinstance(item, dict):
            continue
        handle = _as_str(item.get("handle"))
        status = _as_str(item.get("status"))
        deadline_ms = _as_int(item.get("deadline_ms"))
        if status == "running" and not deadline_ms:
            _add_warning(
                warnings,
                f"operation {handle} is running with no completion deadline",
            )
        operations.append(
            {
                "handle": handle,
                "worker_handle": _as_str(item.get("worker_handle")),
                "action": _as_str(item.get("action")),
                "task_id": _as_str(item.get("task_id")),
                "status": status,
                "work_rev": _as_int(item.get("work_rev")),
                "deadline_ms": deadline_ms,
            }
        )
    return operations, truncated


def _collect_messages(root: Path, limit: int):
    bus_by_id = {}
    all_msgs = []
    bus_count = 0
    for item in _iter_jsonl(root / "workspace/logs/bus.jsonl"):
        event_id = _as_str(item.get("event_id"))
        kind = _as_str(item.get("type"))
        channel = _as_str(item.get("channel"))
        ts_ms = _iso_to_ms(item.get("ts"))
        payload = item.get("payload") if isinstance(item.get("payload"), dict) else {}
        text = _as_str(payload.get("text"))
        ref = payload.get("ref") if isinstance(payload.get("ref"), dict) else {}
        nick = _as_str(ref.get("nick"))
        if event_id and bus_count < PULSE_MAX_BUS:
            bus_by_id[event_id] = {"kind": kind, "ts_ms": ts_ms}
            bus_count += 1
        if (
            text
            and kind in ("user_message", "affair_review", "operation_result")
            and len(all_msgs) < PULSE_MAX_MESSAGES * 2
        ):
            msg = {
                "ts_ms": ts_ms if ts_ms else None,
                "dir": "in",
                "kind": kind,
                "who": nick or channel,
                "text": text,
            }
            if event_id:
                msg["event_id"] = event_id
            all_msgs.append(msg)

    for item in _iter_jsonl(root / "workspace/logs/deliveries.jsonl"):
        if len(all_msgs) >= PULSE_MAX_MESSAGES * 2:
            break
        delivery = item.get("delivery") if isinstance(item.get("delivery"), dict) else None
        if not delivery:
            continue
        text = _as_str(delivery.get("text"))
        if not text:
            continue
        origin_id = _as_str(delivery.get("origin_event_id"))
        origin = bus_by_id.get(origin_id)
        ts_ms = (origin["ts_ms"] + 1) if (origin and origin["ts_ms"]) else None
        msg = {
            "ts_ms": ts_ms,
            "dir": "out",
            "kind": "delivery",
            "who": "bot",
            "text": text,
        }
        run_id = _as_str(item.get("run_id"))
        if run_id:
            msg["run_id"] = run_id
        if _as_str(item.get("request_id")) == "run_failed":
            msg["failure"] = True
        if origin and origin["kind"] in ("affair_review", "operation_result"):
            msg["proactive"] = True
        all_msgs.append(msg)

    all_msgs.sort(key=lambda m: (m["ts_ms"] or 0, m["dir"]))
    truncated = limit < len(all_msgs)
    return (all_msgs[-limit:] if limit > 0 else []), truncated


def _collect_runs(root: Path, limit: int):
    runs_dir = root / "workspace/runs"
    if not runs_dir.is_dir():
        return [], False
    names = []
    truncated = False
    try:
        for entry in os.listdir(runs_dir):
            if not entry.startswith("run_"):
                continue
            if len(names) >= PULSE_MAX_RUN_NAMES:
                truncated = True
                continue
            names.append(entry)
    except OSError:
        return [], False
    names.sort()
    begin = len(names) - limit if len(names) > limit else 0
    if begin > 0:
        truncated = True
    runs = []
    for run_id in reversed(names[begin:]):
        log_path = runs_dir / run_id / "event_log.jsonl"
        if not log_path.is_file():
            continue
        origin_kind = ""
        outcome = "active"
        reason = ""
        actions = []
        start_ms = 0
        end_ms = 0
        for item in _iter_jsonl(log_path):
            etype = _as_str(item.get("type"))
            ts_ms = _iso_to_ms(item.get("ts"))
            payload = item.get("payload") if isinstance(item.get("payload"), dict) else {}
            if not origin_kind and etype:
                origin_kind = etype
                start_ms = ts_ms
            if etype in ("run_done", "run_failed", "run_canceled"):
                outcome = etype
                end_ms = ts_ms
                reason = _as_str(payload.get("reason"))
            if etype == "action_request" and len(actions) < PULSE_ACTION_KEEP:
                act = _as_str(payload.get("action"))
                if act:
                    actions.append(act)
        if origin_kind:
            runs.append(
                {
                    "run_id": run_id,
                    "origin_kind": origin_kind,
                    "outcome": outcome,
                    "reason": reason,
                    "actions": actions,
                    "start_ms": start_ms if start_ms else None,
                    "end_ms": end_ms if end_ms else None,
                }
            )
    return runs, truncated


def build_pulse(
    repo_root,
    now_ms: int = None,
    message_limit: int = 40,
    run_limit: int = 25,
) -> dict:
    """Build a bounded schema_version=1 Pulse projection directly from disk."""
    if message_limit < 0 or message_limit > PULSE_MAX_MESSAGES:
        raise ValueError(f"messages limit must be in 0..{PULSE_MAX_MESSAGES}")
    if run_limit < 0 or run_limit > PULSE_MAX_RUNS:
        raise ValueError(f"runs limit must be in 0..{PULSE_MAX_RUNS}")

    root = Path(repo_root).resolve()
    ts_ms = int(time.time() * 1000) if now_ms is None else int(now_ms)
    warnings = []

    cfg = _read_json(root / "config/floofclaw_config.json")
    bot_name = (
        _as_str(cfg.get("bot_name"), "floofclaw")
        if isinstance(cfg, dict)
        else "floofclaw"
    )
    gateway = _collect_gateway(root, warnings)
    affairs, affairs_trunc = _collect_affairs(root, ts_ms, warnings)
    tasks, archived, tasks_trunc = _collect_tasks(root)
    operations, ops_trunc = _collect_operations(root, warnings)
    messages, msgs_trunc = _collect_messages(root, message_limit)
    runs, runs_trunc = _collect_runs(root, run_limit)
    any_trunc = any((affairs_trunc, tasks_trunc, ops_trunc, msgs_trunc, runs_trunc))

    return {
        "schema_version": 1,
        "generated_at": _wall_iso(ts_ms),
        "now_ms": ts_ms,
        "bot_name": bot_name,
        "gateway": gateway,
        "affairs": affairs,
        "tasks": tasks,
        "tasks_archived": archived,
        "operations": operations,
        "messages": messages,
        "runs": runs,
        "warnings": warnings,
        "limits": {
            "messages": message_limit,
            "runs": run_limit,
            "affairs": PULSE_MAX_AFFAIRS,
            "tasks": PULSE_MAX_TASKS,
            "operations": PULSE_MAX_OPERATIONS,
            "truncated": {
                "any": any_trunc,
                "messages": msgs_trunc,
                "runs": runs_trunc,
                "affairs": affairs_trunc,
                "tasks": tasks_trunc,
                "operations": ops_trunc,
            },
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Build Pulse JSON directly from FloofClaw workspace files."
    )
    parser.add_argument("--repo-root", default=".")
    parser.add_argument("--out", default="app/pulse/pulse.json")
    parser.add_argument("--messages", type=int, default=40)
    parser.add_argument("--runs", type=int, default=25)
    parser.add_argument("--now-ms", type=int, default=None)
    args = parser.parse_args()

    try:
        projection = build_pulse(
            args.repo_root,
            now_ms=args.now_ms,
            message_limit=args.messages,
            run_limit=args.runs,
        )
    except ValueError as exc:
        print(f"pulse: {exc}", file=sys.stderr)
        return 2

    rendered = json.dumps(projection, indent=2) + "\n"
    if args.out == "-":
        sys.stdout.write(rendered)
        return 0

    root = Path(args.repo_root).resolve()
    out_path = Path(args.out)
    if not out_path.is_absolute():
        out_path = root / out_path
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_name(f"{out_path.name}.tmp.{os.getpid()}")
    tmp_path.write_text(rendered, encoding="utf-8")
    os.replace(tmp_path, out_path)
    print(f"wrote {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
