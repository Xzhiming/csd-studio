#!/usr/bin/env python3
"""Keeps the in-app Agent Skill text in sync with the canonical Claude Skill.

The app's Agent only reads packaging/agent/skills (AgentSkills.cpp), while the
authoritative UI-rebuild rules live in ~/.claude/skills/cocos-ui-rebuild, which
the app cannot execute: it ships Python tooling the Agent may not run. The prose
was therefore copied by hand and silently drifted (italic support and pixel
measurement were added upstream but never here). This check fails the build when
a rule that exists upstream is missing downstream.

Run: python3 packaging/agent/skills/check_sync.py [--canonical DIR] [--list]
Exit: 0 ok/skipped, 1 drift, 2 usage error.
"""

from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent

# packaged skill -> canonical skill -> (label, must appear in packaged, must appear
# upstream). An empty upstream tuple marks an app-only rule the canonical Skill
# expresses differently (it uses its own generator instead of MCP tools), so it is
# not treated as drift when missing upstream.
RULES = {
    "csd-text-and-fonts": (
        "cocos-ui-rebuild",
        [
            # Italic is a single-sided skew, not a font style flag.
            ("斜体走单边斜切", ("RotationSkewX",), ("RotationSkewX",)),
            ("斜体倾角范围", ("45",), ("45",)),
            ("通过 transform 工具写入", ("set_node_transform",), ()),
        ],
    ),
    "csd-design-to-ui": (
        "cocos-ui-rebuild",
        [
            ("斜体写 rotationSkew", ("rotationSkew",), ("RotationSkew",)),
            ("显式锚点", ("AnchorPoint",), ("锚点",)),
            ("按像素量坐标", ("像素",), ("像素",)),
        ],
    ),
}


def skill_text(directory: Path) -> str:
    parts: list[str] = []
    for path in sorted(directory.glob("**/*.md")):
        rel = path.relative_to(directory)
        # The canonical Skill ships a .venv; its site-packages docs are not rules.
        if any(part.startswith(".") or part == "node_modules" for part in rel.parts):
            continue
        if path.is_file():
            parts.append(path.read_text(encoding="utf-8", errors="replace"))
    return "\n".join(parts)


def check_manifest() -> list[str]:
    """Verifies every packaged Skill against manifest.json.

    The manifest's sha256 and revision are what the app trusts; editing a
    SKILL.md without bumping both leaves the library pointing at a hash that no
    longer matches, so the Skill silently stops loading.
    """
    import hashlib
    import json
    import re

    problems: list[str] = []
    manifest_path = HERE / "manifest.json"
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        return [f"无法读取 {manifest_path}：{error}"]

    for entry in manifest.get("skills", []):
        name = entry.get("name", "")
        skill_md = HERE / name / "SKILL.md"
        if not skill_md.is_file():
            problems.append(f"{name}：缺少 SKILL.md")
            continue
        raw = skill_md.read_bytes().replace(b"\r\n", b"\n")
        digest = hashlib.sha256(raw).hexdigest()
        if digest != entry.get("sha256"):
            problems.append(
                f"{name}：sha256 不匹配（文件 {digest[:12]}…，manifest "
                f"{str(entry.get('sha256'))[:12]}…）"
            )
        match = re.search(r"^revision:\s*(\d+)\s*$", raw.decode("utf-8", "replace"),
                          re.MULTILINE)
        if not match:
            problems.append(f"{name}：SKILL.md frontmatter 缺少 revision")
        elif int(match.group(1)) != entry.get("revision"):
            problems.append(
                f"{name}：frontmatter revision={match.group(1)} 与 manifest "
                f"revision={entry.get('revision')} 不一致"
            )
    return problems


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--canonical",
        default=os.environ.get(
            "CSD_CANONICAL_SKILLS", str(Path.home() / ".claude" / "skills")
        ),
    )
    parser.add_argument("--list", action="store_true", help="print the rule table")
    args = parser.parse_args()

    if args.list:
        for packaged, (canonical, rules) in sorted(RULES.items()):
            for label, packaged_phrases, upstream_phrases in rules:
                print(
                    f"{packaged} <- {canonical}: {label} "
                    f"{list(packaged_phrases)} upstream={list(upstream_phrases)}"
                )
        return 0

    # The manifest check needs no upstream tree, so it always runs: a stale
    # sha256/revision silently stops the Skill from loading in the app.
    failures: list[str] = check_manifest()
    checked = 0
    skipped: list[str] = []

    canonical_root = Path(args.canonical).expanduser()
    if not canonical_root.is_dir():
        print(f"跳过上游比对：找不到 canonical Skills 目录 {canonical_root}")
    else:
        for packaged_name, (canonical_name, rules) in sorted(RULES.items()):
            packaged_dir = HERE / packaged_name
            canonical_dir = canonical_root / canonical_name
            if not packaged_dir.is_dir():
                failures.append(f"缺少 app Skill 目录：{packaged_dir}")
                continue
            if not canonical_dir.is_dir():
                skipped.append(f"{packaged_name} <- {canonical_name}（上游缺失）")
                continue

            packaged = skill_text(packaged_dir)
            canonical = skill_text(canonical_dir)

            for label, packaged_phrases, upstream_phrases in rules:
                checked += 1
                missing_upstream = [p for p in upstream_phrases if p not in canonical]
                if missing_upstream:
                    # The rule was removed or reworded upstream: mapping is stale.
                    print(
                        f"警告：{canonical_name} 已不再包含规则「{label}」"
                        f"（{', '.join(missing_upstream)}），请更新 check_sync.py",
                        file=sys.stderr,
                    )
                    continue
                missing = [p for p in packaged_phrases if p not in packaged]
                if missing:
                    failures.append(
                        f"{packaged_name} 缺少规则「{label}」：未找到 "
                        f"{', '.join(missing)}（来自 {canonical_name}）"
                    )

    for line in skipped:
        print(f"跳过：{line}")

    if failures:
        print("\nSkill 校验未通过：", file=sys.stderr)
        for failure in failures:
            print(f"  - {failure}", file=sys.stderr)
        print(
            "\n补上缺失的上游规则后，同步更新 SKILL.md 的 revision 与 "
            "manifest.json 的 revision / sha256。",
            file=sys.stderr,
        )
        return 1

    print(f"Skill 同步检查通过：manifest 全量 + {checked} 条规则。")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except OSError as error:
        print(f"检查失败：{error}", file=sys.stderr)
        sys.exit(1)
