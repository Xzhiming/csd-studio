#!/usr/bin/env python3
"""Summarize CSD Studio agent audit logs for P1-2 baseline / after comparisons.

Reads every ``events.jsonl`` under the given paths (or the platform default
audit directory) and reports:

  * tool-call counts and error distribution
  * tool calls per turn (median / p90 / max)
  * consecutive write calls, their intervals and longest run
  * ``get_resources`` NOT_FOUND count
  * ``verify_workspace_resources`` duration distribution
  * approval confirmations (``tool.confirm``)

Examples:
    python3 scripts/agent_audit_stats.py
    python3 scripts/agent_audit_stats.py ~/path/to/agent/sessions
    python3 scripts/agent_audit_stats.py events.jsonl --since 2026-12-01 --json
"""

from __future__ import annotations

import argparse
import json
import os
import re
import statistics
import sys
from collections import Counter, defaultdict
from datetime import date, datetime, time, timezone
from pathlib import Path
from typing import Iterable, Optional

# Effects that mutate the open document (or a project artifact). Read-only
# effects such as PROJECT_READ / VIEW_CAPTURE are deliberately excluded.
WRITE_EFFECTS = {
    "SCENE_WRITE",
    "NODE_PROPERTY_WRITE",
    "NODE_CREATE",
    "NODE_DELETE",
    "RESOURCE_WRITE",
    "ATLAS_WRITE",
    "ANIMATION_WRITE",
    "EXPORT_WRITE",
}

# Fallback for older logs that predate the effects field.
WRITE_TOOLS = {
    "add_node",
    "align_nodes",
    "create_node",
    "delete_nodes",
    "distribute_nodes",
    "duplicate_nodes",
    "move_nodes",
    "pack_atlas",
    "patch_nodes",
    "rename_node",
    "set_layout",
    "set_node_alpha",
    "set_node_color",
    "set_node_props",
    "set_node_resource",
    "set_node_text",
    "set_node_transform",
    "set_node_visible",
    "set_scale9",
    "set_timeline_frame",
    "set_timeline_keyframes",
}


def default_audit_roots() -> list[Path]:
    roots: list[Path] = []
    env = os.environ.get("CSD_AGENT_AUDIT_ROOT")
    if env:
        roots.append(Path(env).expanduser())
    home = Path.home()
    roots.extend(
        [
            home / "Library" / "Application Support" / "CSDStudio",
            home / ".local" / "share" / "CSDStudio",
        ]
    )
    for variable in ("APPDATA", "LOCALAPPDATA"):
        value = os.environ.get(variable)
        if value:
            roots.append(Path(value) / "CSDStudio")
    return roots


def collect_event_files(paths: Iterable[str]) -> tuple[list[Path], list[str]]:
    roots = [Path(p).expanduser() for p in paths] if paths else default_audit_roots()
    files: dict[Path, None] = {}
    warnings: list[str] = []

    def on_scan_error(error: OSError) -> None:
        name = error.filename or "?"
        warnings.append(f"cannot scan {name}: {error.strerror or error}")

    for root in roots:
        if root.is_file() and root.name == "events.jsonl":
            files[root.resolve()] = None
            continue
        if not root.is_dir():
            continue
        try:
            for dirpath, _, filenames in os.walk(root, onerror=on_scan_error):
                if "events.jsonl" not in filenames:
                    continue
                path = Path(dirpath) / "events.jsonl"
                if path.is_file():
                    files[path.resolve()] = None
        except OSError as error:
            warnings.append(f"cannot scan {root}: {error}")
    return sorted(files), warnings


def parse_timestamp(value) -> Optional[datetime]:
    if not isinstance(value, str) or not value:
        return None
    try:
        parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
    except ValueError:
        return None
    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=timezone.utc)
    return parsed


def parse_bound(value: str, end_of_day: bool) -> datetime:
    try:
        if "T" not in value:
            day = date.fromisoformat(value)
            bound = datetime.combine(day, time.max if end_of_day else time.min)
        else:
            bound = datetime.fromisoformat(value.replace("Z", "+00:00"))
    except ValueError as error:
        raise argparse.ArgumentTypeError(f"invalid timestamp: {value}") from error
    if bound.tzinfo is None:
        bound = bound.replace(tzinfo=timezone.utc)
    return bound


def percentile(values: list[float], fraction: float) -> Optional[float]:
    if not values:
        return None
    ordered = sorted(values)
    if len(ordered) == 1:
        return ordered[0]
    # Linear interpolation between closest ranks; enough for a distribution
    # summary and avoids depending on statistics.quantiles' sample rules.
    position = (len(ordered) - 1) * fraction
    lower = int(position)
    upper = min(lower + 1, len(ordered) - 1)
    weight = position - lower
    return ordered[lower] * (1.0 - weight) + ordered[upper] * weight


def duration_stats(values: list[float]) -> dict:
    return {
        "calls": len(values),
        "medianMs": round(statistics.median(values), 2) if values else None,
        "p90Ms": round(percentile(values, 0.9), 2) if values else None,
        "maxMs": round(max(values), 2) if values else None,
        "totalMs": round(sum(values), 2) if values else 0,
    }


def format_ms(value: Optional[float]) -> str:
    return "-" if value is None else f"{value}ms"


def is_write_call(event: dict) -> bool:
    effects = event.get("effects")
    if isinstance(effects, list) and effects:
        return bool({str(effect) for effect in effects} & WRITE_EFFECTS)
    return str(event.get("tool", "")) in WRITE_TOOLS


def cli_permission_target(event: dict) -> str:
    """Tool the CLI asked permission for (Bash, Read, ...).

    New logs carry an explicit ``cliTool`` field. Older logs only have the
    bounded ``params`` string; once that is truncated to 300 characters the
    trailing ``tool_name`` can be cut off, so fall back to a regex search for
    whatever part of it is still present.
    """
    target = event.get("cliTool")
    if isinstance(target, str) and target.strip():
        return target.strip()
    params = event.get("params")
    if isinstance(params, dict):
        name = params.get("tool_name")
        if isinstance(name, str) and name.strip():
            return name.strip()
    elif isinstance(params, str) and params.strip():
        try:
            parsed = json.loads(params)
        except json.JSONDecodeError:
            parsed = None
        if isinstance(parsed, dict):
            name = parsed.get("tool_name")
            if isinstance(name, str) and name.strip():
                return name.strip()
        match = re.search(r'"tool_name"\s*:\s*"([^"]+)"', params)
        if match:
            return match.group(1)
        # Legacy logs are truncated at 300 chars before tool_name is written.
        # Infer the target from the remaining input shape: Bash has command,
        # Read has file_path.
        if '"command"' in params:
            return "Bash"
        if '"file_path"' in params:
            return "Read"
    if event.get("tool") != "approve_permission":
        return ""
    return "unparsed"


def load_events(files: list[Path], since: Optional[datetime],
                until: Optional[datetime]) -> tuple[list[dict], int, list[str]]:
    events: list[dict] = []
    malformed = 0
    warnings: list[str] = []
    for path in files:
        try:
            with path.open("r", encoding="utf-8", errors="replace") as handle:
                for line in handle:
                    line = line.strip()
                    if not line:
                        continue
                    try:
                        event = json.loads(line)
                    except json.JSONDecodeError:
                        malformed += 1
                        continue
                    if not isinstance(event, dict):
                        malformed += 1
                        continue
                    timestamp = parse_timestamp(event.get("ts"))
                    if timestamp is None:
                        # With a time filter, an event without a timestamp
                        # cannot be proven to belong to the requested range.
                        if since is not None or until is not None:
                            continue
                    else:
                        if since is not None and timestamp < since:
                            continue
                        if until is not None and timestamp > until:
                            continue
                        event["_timestamp"] = timestamp
                    events.append(event)
        except OSError as error:
            warnings.append(f"cannot read {path}: {error}")
    return events, malformed, warnings


def summarize(events: list[dict]) -> dict:
    tool_calls = [e for e in events if e.get("event") == "tool.call"]
    confirms = [e for e in events if e.get("event") == "tool.confirm"]
    turns_begun = {e.get("turnId") for e in events if e.get("event") == "turn.begin"}

    errors: Counter[str] = Counter()
    tools: Counter[str] = Counter()
    write_calls = 0
    calls_without_turn = 0
    turn_tools: dict[tuple[str, str], list[dict]] = defaultdict(list)
    by_day: Counter[str] = Counter()
    timestamps = [e["_timestamp"] for e in events if "_timestamp" in e]

    for event in tool_calls:
        tool = str(event.get("tool") or "")
        tools[tool] += 1
        if not event.get("ok", True):
            errors[str(event.get("errorCode") or "UNKNOWN")] += 1
        if is_write_call(event):
            write_calls += 1
        turn_id = str(event.get("turnId") or "")
        if turn_id:
            turn_key = (str(event.get("sessionId") or ""), turn_id)
            turn_tools[turn_key].append(event)
        else:
            calls_without_turn += 1
        timestamp = event.get("_timestamp")
        if timestamp is not None:
            by_day[timestamp.date().isoformat()] += 1

    # Consecutive write calls inside one turn. A read between two writes ends
    # the run, because the model had to make another round trip there.
    write_pairs = 0
    write_runs = 0
    longest_run = 0
    intervals: list[float] = []
    for calls in turn_tools.values():
        ordered = sorted(
            enumerate(calls),
            key=lambda pair: (
                pair[1].get("_timestamp") or datetime.min.replace(tzinfo=timezone.utc),
                pair[0],
            ),
        )
        run_length = 0
        previous_write: Optional[datetime] = None
        for _, call in ordered:
            if not is_write_call(call):
                if run_length:
                    write_runs += 1
                run_length = 0
                previous_write = None
                continue
            run_length += 1
            longest_run = max(longest_run, run_length)
            timestamp = call.get("_timestamp")
            if previous_write is not None:
                write_pairs += 1
                if timestamp is not None:
                    intervals.append((timestamp - previous_write).total_seconds())
            previous_write = timestamp
        if run_length:
            write_runs += 1

    call_counts = sorted(len(calls) for calls in turn_tools.values())
    verify_calls = [
        event for event in tool_calls
        if event.get("tool") == "verify_workspace_resources"
    ]
    verify_values = [
        float(event["durationMs"])
        for event in verify_calls
        if event.get("ok", True)
        and isinstance(event.get("durationMs"), (int, float))
    ]
    confirm_values = [
        float(event["durationMs"])
        for event in confirms
        if isinstance(event.get("durationMs"), (int, float))
    ]
    decisions = Counter(str(event.get("decision") or "unknown") for event in confirms)
    get_resources_not_found = sum(
        1
        for event in tool_calls
        if event.get("tool") == "get_resources"
        and not event.get("ok", True)
        and event.get("errorCode") == "NOT_FOUND"
    )
    permission_targets = Counter(
        cli_permission_target(event)
        for event in tool_calls
        if event.get("tool") == "approve_permission"
    )
    permission_targets.pop("", None)
    verify_stats = duration_stats(verify_values)
    verify_stats["attempts"] = len(verify_calls)
    verify_stats["failed"] = sum(
        1 for event in verify_calls if not event.get("ok", True)
    )

    return {
        "files": None,  # filled by main(), which knows the file list
        "events": len(events),
        "sessions": len({str(e.get("sessionId") or "") for e in events} - {""}),
        "turnsBegun": len(turns_begun - {None, ""}),
        "turnsWithToolCalls": len(turn_tools),
        "toolCalls": len(tool_calls),
        "callsWithoutTurn": calls_without_turn,
        "timeRange": {
            "start": min(timestamps).isoformat() if timestamps else None,
            "end": max(timestamps).isoformat() if timestamps else None,
        },
        "errors": dict(errors.most_common()),
        "tools": [
            {"tool": tool, "calls": calls} for tool, calls in tools.most_common()
        ],
        "callsPerTurn": {
            "median": statistics.median(call_counts) if call_counts else None,
            "p90": round(percentile(call_counts, 0.9), 2)
            if call_counts
            else None,
            "max": max(call_counts) if call_counts else 0,
        },
        "writes": {
            "calls": write_calls,
            "runs": write_runs,
            "adjacentPairs": write_pairs,
            "medianIntervalSeconds": round(statistics.median(intervals), 3)
            if intervals
            else None,
            "totalIntervalSeconds": round(sum(intervals), 1),
            "longestRun": longest_run,
        },
        "getResourcesNotFound": get_resources_not_found,
        "verifyWorkspaceResources": verify_stats,
        "confirmations": {
            "count": len(confirms),
            "byDecision": dict(decisions.most_common()),
            "medianMs": round(statistics.median(confirm_values), 2)
            if confirm_values
            else None,
            "maxMs": round(max(confirm_values), 2) if confirm_values else None,
        },
        "permissionTargets": dict(permission_targets.most_common()),
        "toolCallsByDay": dict(sorted(by_day.items())),
    }


def format_summary(summary: dict) -> str:
    lines: list[str] = []
    lines.append("Agent audit stats")
    lines.append(f"  files: {summary['files']}")
    lines.append(f"  sessions: {summary['sessions']}")
    lines.append(f"  events: {summary['events']}")
    lines.append(
        f"  time range: {summary['timeRange']['start']} .. {summary['timeRange']['end']}"
    )
    lines.append(
        f"  tool calls: {summary['toolCalls']} in "
        f"{summary['turnsWithToolCalls']} turns "
        f"({summary['turnsBegun']} turns begun, "
        f"{summary['callsWithoutTurn']} calls without a turn)"
    )
    calls_per_turn = summary["callsPerTurn"]
    lines.append(
        "  calls per turn: median={median}, p90={p90}, max={max}".format(
            **{key: value if value is not None else "-" for key, value in calls_per_turn.items()}
        )
    )

    if summary["errors"]:
        lines.append(
            "  errors: "
            + ", ".join(f"{code}={count}" for code, count in summary["errors"].items())
        )
    else:
        lines.append("  errors: none")

    lines.append("  top tools:")
    for item in summary["tools"]:
        lines.append(f"    {item['tool']}: {item['calls']}")

    writes = summary["writes"]
    lines.append(
        "  writes: calls={calls}, adjacent write->write pairs={adjacentPairs}, "
        "longest run={longestRun}".format(**writes)
    )
    lines.append(
        "  write intervals: median={}, total={}s".format(
            writes["medianIntervalSeconds"]
            if writes["medianIntervalSeconds"] is not None
            else "-",
            writes["totalIntervalSeconds"],
        )
    )
    lines.append(f"  get_resources NOT_FOUND: {summary['getResourcesNotFound']}")

    verify = summary["verifyWorkspaceResources"]
    lines.append(
        "  verify_workspace_resources: attempts={attempts}, failed={failed}, "
        "timed={calls}, median={median}, p90={p90}, max={max}, total={total}ms".format(
            attempts=verify["attempts"],
            failed=verify["failed"],
            calls=verify["calls"],
            median=format_ms(verify["medianMs"]),
            p90=format_ms(verify["p90Ms"]),
            max=format_ms(verify["maxMs"]),
            total=verify["totalMs"],
        )
    )
    confirmations = summary["confirmations"]
    lines.append(
        "  confirmations: {count} ({byDecision}), median={median}, max={max}".format(
            count=confirmations["count"],
            byDecision=confirmations["byDecision"],
            median=format_ms(confirmations["medianMs"]),
            max=format_ms(confirmations["maxMs"]),
        )
    )
    permission_targets = summary.get("permissionTargets") or {}
    if permission_targets:
        lines.append(
            "  permission targets (approve_permission): "
            + ", ".join(
                f"{name}={count}" for name, count in permission_targets.items()
            )
        )
    if summary["toolCallsByDay"]:
        lines.append("  tool calls by day:")
        for day, count in summary["toolCallsByDay"].items():
            lines.append(f"    {day}: {count}")
    return "\n".join(lines)


def non_negative_int(value: str) -> int:
    try:
        parsed = int(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError(f"expected an integer, got {value!r}") from error
    if parsed < 0:
        raise argparse.ArgumentTypeError("must be >= 0")
    return parsed


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Summarize CSD Studio agent audit logs.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    parser.add_argument(
        "paths",
        nargs="*",
        help="events.jsonl files or session/audit directories. "
        "Defaults to the CSD Studio application data directory.",
    )
    parser.add_argument(
        "--since",
        type=lambda value: parse_bound(value, end_of_day=False),
        help="only include events at/after this date or ISO timestamp",
    )
    parser.add_argument(
        "--until",
        type=lambda value: parse_bound(value, end_of_day=True),
        help="only include events at/before this date or ISO timestamp",
    )
    parser.add_argument(
        "--top",
        type=non_negative_int,
        default=15,
        help="number of top tools to print (default: 15)",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="print the summary as JSON instead of text",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    args = build_parser().parse_args(argv)
    files, scan_warnings = collect_event_files(args.paths)
    for warning in scan_warnings:
        print(f"warning: {warning}", file=sys.stderr)
    if not files:
        print(
            "No events.jsonl found. Pass an events.jsonl file or an audit directory, "
            "or set CSD_AGENT_AUDIT_ROOT.",
            file=sys.stderr,
        )
        return 1

    events, malformed, warnings = load_events(files, args.since, args.until)
    if not events:
        print("No matching audit events found.", file=sys.stderr)
        return 1
    for warning in warnings:
        print(f"warning: {warning}", file=sys.stderr)

    summary = summarize(events)
    summary["files"] = len(files)
    summary["malformedLines"] = malformed
    summary["tools"] = summary["tools"][: max(0, args.top)]

    if args.json:
        print(json.dumps(summary, ensure_ascii=False, indent=2, sort_keys=True))
    else:
        print(format_summary(summary))
        if malformed:
            print(f"  malformed lines: {malformed}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())