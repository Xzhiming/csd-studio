#!/usr/bin/env python3
"""Small regression tests for scripts/agent_audit_stats.py."""

from __future__ import annotations

import importlib.util
import io
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stderr
from pathlib import Path

SCRIPT = Path(__file__).with_name("agent_audit_stats.py")
SPEC = importlib.util.spec_from_file_location("agent_audit_stats", SCRIPT)
assert SPEC is not None and SPEC.loader is not None
stats = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = stats
SPEC.loader.exec_module(stats)


def event(**overrides):
    value = {
        "event": "tool.call",
        "sessionId": "s1",
        "turnId": "t1",
        "ts": "2026-12-01T00:00:00Z",
        "tool": "set_node_props",
        "effects": ["NODE_PROPERTY_WRITE"],
        "ok": True,
        "durationMs": 10,
    }
    value.update(overrides)
    return value


class AuditStatsTests(unittest.TestCase):
    def load(self, events, since=None, until=None):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "events.jsonl"
            path.write_text(
                "\n".join(json.dumps(item) for item in events) + "\n",
                encoding="utf-8",
            )
            return stats.load_events([path], since, until)

    def test_time_filter_skips_untimed_events(self):
        events = [
            event(tool="set_node_alpha"),
            event(ts="2026-12-02T00:00:00Z", tool="set_node_transform"),
        ]
        loaded, malformed, _ = self.load(
            events, since=stats.parse_bound("2026-12-02", end_of_day=False),
            until=None,
        )
        self.assertEqual(malformed, 0)
        self.assertEqual([item["tool"] for item in loaded], ["set_node_transform"])

    def test_events_without_turn_are_not_grouped_as_a_turn(self):
        loaded, _, _ = self.load(
            [
                event(ts="2026-12-01T00:00:00Z"),
                event(ts="2026-12-01T00:00:01Z"),
                event(ts="2026-12-01T00:00:02Z", turnId=""),
            ]
        )
        summary = stats.summarize(loaded)
        self.assertEqual(summary["turnsWithToolCalls"], 1)
        self.assertEqual(summary["callsWithoutTurn"], 1)
        self.assertEqual(summary["callsPerTurn"]["max"], 2)

    def test_missing_durations_do_not_become_zero(self):
        loaded, _, _ = self.load(
            [
                event(tool="verify_workspace_resources", durationMs=None),
                event(
                    tool="verify_workspace_resources",
                    ok=False,
                    errorCode="TIMEOUT",
                    durationMs=None,
                ),
            ]
        )
        summary = stats.summarize(loaded)
        summary["files"] = 1
        verify = summary["verifyWorkspaceResources"]
        self.assertEqual(verify["attempts"], 2)
        self.assertEqual(verify["failed"], 1)
        self.assertEqual(verify["calls"], 0)
        self.assertIsNone(verify["medianMs"])
        text = stats.format_summary(summary)
        self.assertNotIn("None", text)
        self.assertNotIn("Nonems", text)

    def test_cli_permission_targets(self):
        loaded, _, _ = self.load(
            [
                event(
                    tool="approve_permission",
                    cliTool="Bash",
                    params='{"tool_name":"Bash","input":{"command":"ls -la"}}',
                ),
                event(
                    tool="approve_permission",
                    params='{"input":{"command":"sed -n 1,60p file"},"tool_name":"Read"',
                ),
                event(tool="approve_permission", params='{"input":{"command":"ls"}'),
                event(tool="approve_permission", params='{"input":{"file_path":"a.csd"'),
                event(tool="approve_permission", params='{"input":{'),
            ]
        )
        summary = stats.summarize(loaded)
        summary["files"] = 1
        self.assertEqual(
            summary["permissionTargets"],
            {"Bash": 2, "Read": 2, "unparsed": 1},
        )
        self.assertIn("Bash=2", stats.format_summary(summary))

    def test_top_must_be_non_negative(self):
        parser = stats.build_parser()
        with self.assertRaises(SystemExit), redirect_stderr(io.StringIO()):
            parser.parse_args(["--top", "-1"])


if __name__ == "__main__":
    unittest.main()