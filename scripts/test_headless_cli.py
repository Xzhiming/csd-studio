#!/usr/bin/env python3
"""Smoke-tests the headless CLI (`CSDStudio --cli ...`) on a tiny CSD fixture."""

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

FIXTURE = """<GameFile>
  <PropertyGroup Name="demo" Type="Node" ID="8c387929-3fb5-4605-8805-20d9918513e5" Version="3.10.0.0" />
  <Content ctype="GameProjectContent">
    <Content>
      <Animation Duration="0" Speed="1.0000" />
      <ObjectData Name="Node" Tag="1" ctype="GameNodeObjectData">
        <Size X="0.0000" Y="0.0000" />
        <Children>
          <AbstractNodeData Name="label" ActionTag="-118872834" Tag="2" IconVisible="False" FontSize="30" LabelText="Text Label" HorizontalAlignmentType="HT_Center" ctype="TextObjectData">
            <Size X="800.0000" Y="140.0000" />
            <AnchorPoint ScaleX="0.5000" ScaleY="0.5000" />
            <Position X="100.0000" Y="200.0000" />
          </AbstractNodeData>
        </Children>
      </ObjectData>
    </Content>
  </Content>
</GameFile>
"""


def run_cli(binary, *args):
    env = dict(os.environ)
    env.setdefault("QT_QPA_PLATFORM", "offscreen")
    return subprocess.run(
        [binary, "--cli", *args],
        capture_output=True,
        text=True,
        env=env,
        timeout=120,
    )


def main():
    if len(sys.argv) != 2:
        print("usage: test_headless_cli.py <CSDStudio binary>", file=sys.stderr)
        return 2
    binary = sys.argv[1]

    with tempfile.TemporaryDirectory(prefix="csdstudio-cli-") as tmp:
        tmp = Path(tmp)
        csd = tmp / "demo.csd"
        csd.write_text(FIXTURE, encoding="utf-8")

        proc = run_cli(binary, "lint", str(csd), "--json")
        payload = json.loads(proc.stdout)
        assert proc.returncode == 0, proc.stderr
        assert payload["command"] == "lint" and payload["ok"] is True
        assert payload["issueCount"] == 0, payload

        csb = tmp / "demo.csb"
        proc = run_cli(binary, "export", str(csd), "--out", str(csb), "--json")
        payload = json.loads(proc.stdout)
        assert proc.returncode == 0, proc.stderr
        assert payload["ok"] is True and payload["format"] == "csb"
        assert csb.exists() and csb.stat().st_size > 0

        json_out = tmp / "demo.json"
        proc = run_cli(binary, "export", str(csd), "--out", str(json_out),
                       "--format", "json", "--json")
        payload = json.loads(proc.stdout)
        assert proc.returncode == 0, proc.stderr
        assert payload["ok"] is True and payload["format"] == "json"
        assert json_out.exists() and json_out.stat().st_size > 0

        png = tmp / "demo.png"
        proc = run_cli(binary, "render", str(csd), "--out", str(png), "--json")
        payload = json.loads(proc.stdout)
        assert proc.returncode == 0, proc.stderr
        assert payload["ok"] is True
        assert payload["width"] > 0 and payload["height"] > 0
        assert png.exists() and png.stat().st_size > 0

        node_png = tmp / "node.png"
        proc = run_cli(binary, "render", str(csd), "--out", str(node_png),
                       "--node-path", "0", "--json")
        payload = json.loads(proc.stdout)
        assert proc.returncode == 0, proc.stderr
        assert payload["ok"] is True and payload["width"] > 0
        assert node_png.exists() and node_png.stat().st_size > 0

        proc = run_cli(binary, "lint", str(tmp / "missing.csd"), "--json")
        payload = json.loads(proc.stdout)
        assert proc.returncode == 2
        assert payload["ok"] is False and payload["error"]

        proc = run_cli(binary, "bogus")
        assert proc.returncode == 2

        # --json must still produce a JSON error when it trails a bad argument.
        proc = run_cli(binary, "lint", str(tmp / "missing.csd"), "--bogus", "--json")
        payload = json.loads(proc.stdout)
        assert proc.returncode == 2
        assert payload["ok"] is False and payload["error"]

    return 0


if __name__ == "__main__":
    sys.exit(main())
