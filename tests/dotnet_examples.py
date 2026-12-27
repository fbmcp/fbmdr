#!/usr/bin/env python3
# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

"""Builds and runs the C# examples (needs the .NET SDK).

1. Publishes examples/reporters/csharp_plugin with NativeAOT and loads the
   resulting native library from fbmdr-cli.
2. Builds examples/reporters/csharp_host and runs it (runtime registration).
"""

import argparse
import json
import os
import platform
import subprocess

ap = argparse.ArgumentParser()
ap.add_argument("--repo")
ap.add_argument("--cli")
ap.add_argument("--gen")
ap.add_argument("--libdir")
ap.add_argument("--tmp")
a = ap.parse_args()
os.makedirs(a.tmp, exist_ok=True)

machine = platform.machine().lower()
arch = "arm64" if machine in ("arm64", "aarch64") else "x64"
osname = {"Darwin": "osx", "Linux": "linux"}[platform.system()]
ext = {"osx": ".dylib", "linux": ".so"}[osname]
rid = f"{osname}-{arch}"

data = os.path.join(a.tmp, "dotnet.ndjson")
subprocess.run([a.gen, "--rows", "1000", "--out", data], check=True)

plugin_dir = os.path.join(a.repo, "examples/reporters/csharp_plugin")
subprocess.run(
    ["dotnet", "publish", "-c", "Release", "-r", rid, "-o", os.path.join(a.tmp, "cs_plugin")],
    cwd=plugin_dir,
    check=True,
)
plugin = os.path.join(a.tmp, "cs_plugin", "GroupCountPlugin" + ext)
out = os.path.join(a.tmp, "groups.json")
cfg = {
    "input": {"fields": [{"name": "id", "type": "int64"}, {"name": "tag", "path": "$.tags[0]"}]},
    "reporters": [{"type": "cs_group_count", "plugin": plugin, "column": "tag", "path": out}],
}
cfg_path = os.path.join(a.tmp, "dotnet_cfg.json")
json.dump(cfg, open(cfg_path, "w"))
subprocess.run([a.cli, "-c", cfg_path, "-i", data, "-q"], check=True)
groups = json.load(open(out))
assert groups["rows"] == 1000 and sum(groups["groups"].values()) == 1000, groups

host_dir = os.path.join(a.repo, "examples/reporters/csharp_host")
r = subprocess.run(
    [
        "dotnet",
        "run",
        "-c",
        "Release",
        f"-p:FbmdrLibDir={a.libdir}",
        "--",
        data,
        os.path.join(a.tmp, "dotnet_host.csv"),
    ],
    cwd=host_dir,
    capture_output=True,
    text=True,
)
print(r.stdout, r.stderr)
assert r.returncode == 0 and "C# reporter: 1000 rows" in r.stdout
print("dotnet examples: OK")
