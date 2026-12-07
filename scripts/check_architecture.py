#!/usr/bin/env python3
"""Enforce the dependency rules in docs/architecture-refactor.md section 3.3.

Rules checked:
  1. src/core is Qt-free.
  2. Views (panels, viewport, MainWindow partials) never write the model
     directly; writes go through a Controller/Service.
  3. The MCP transport does not include domain types.
  4. Agent tools do not call session write/undo methods directly.

Exits non-zero and prints each violation when a rule is broken.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

QT_INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]Q[A-Za-z_]')
# Write/undo entry points on the session. Reads such as undoLabel()/redoLabel()
# are not matched because they are not calls to undo()/redo().
SESSION_WRITE = re.compile(
    r'session\(\)\s*\.\s*'
    r'(?:(?:set|remove|add|move|rename)[A-Za-z_]*|undo|redo)\s*\('
)
DOMAIN_INCLUDE = re.compile(
    r'^\s*#\s*include\s*[<"](?:core/scene/SceneModel\.h|.*SceneNode\.h)'
)

SOURCE_SUFFIXES = {".h", ".hpp", ".cpp", ".cc"}


def source_files(*relative_paths: str):
    for relative in relative_paths:
        base = ROOT / relative
        if not base.exists():
            continue
        if base.is_file():
            yield base
            continue
        for path in sorted(base.rglob("*")):
            if path.is_file() and path.suffix in SOURCE_SUFFIXES:
                yield path


def scan(files, pattern: re.Pattern[str]):
    for path in files:
        for number, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
            if pattern.search(line):
                yield path.relative_to(ROOT), number, line.strip()


def main() -> int:
    violations: list[str] = []

    def report(rule: str, path: Path, number: int, line: str):
        violations.append(f"{path}:{number}: [{rule}] {line}")

    for path, number, line in scan(source_files("src/core"), QT_INCLUDE):
        report("core-must-be-qt-free", path, number, line)

    view_files = set(source_files("src/app/panels", "src/app/viewport"))
    view_files.update(
        path
        for path in (ROOT / "src/app").glob("MainWindow*")
        if path.is_file() and path.suffix in SOURCE_SUFFIXES
    )
    for path, number, line in scan(view_files, SESSION_WRITE):
        report("views-must-use-controller-or-service", path, number, line)

    for path, number, line in scan(source_files("src/app/agent/McpHttpServer.cpp",
                                                "src/app/agent/McpHttpServer.h"),
                                   DOMAIN_INCLUDE):
        report("transport-must-not-include-domain", path, number, line)

    agent_tools = [
        p for p in source_files("src/app/agent")
        if p.name.startswith("AgentTools") and p.suffix == ".cpp"
    ]
    for path, number, line in scan(agent_tools, SESSION_WRITE):
        report("agent-tools-must-use-service", path, number, line)

    if violations:
        print("Architecture dependency check failed:")
        for violation in violations:
            print(f"  {violation}")
        return 1

    print("Architecture dependency check passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
