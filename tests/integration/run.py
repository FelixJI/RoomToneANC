"""Offline dual-board replay. All build products stay in build/integration."""
import os
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
build = root / "build/integration"
build.mkdir(parents=True, exist_ok=True)
sources = [root / path for path in ("dsp/control/control.cpp", "dsp/tracker/tracker.cpp",
                                    "firmware/runtime/runtime.cpp", "firmware/diagnostics/diagnostics.cpp",
                                    "tests/integration/replay.cpp")]
includes = [root / "firmware/audio", root / "firmware/board"]
if os.name == "nt":
    cmd = ["cl", "/nologo", "/std:c++17", "/EHsc", "/O2", "/W4", "/I", includes[0],
           "/I", includes[1], *sources, "/Fe:replay.exe"]
    exe = build / "replay.exe"
else:
    cmd = [os.getenv("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
           "-I", includes[0], "-I", includes[1], *sources, "-o", "replay"]
    exe = build / "replay"
subprocess.run(cmd, cwd=build, check=True)
subprocess.run([exe], cwd=build, check=True)
