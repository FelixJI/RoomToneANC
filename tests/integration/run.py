"""Offline dual-board replay. All build products stay in build/integration."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
build = root / "build/integration"
build.mkdir(parents=True, exist_ok=True)


def run(name, source, definitions=(), args=()):
    sources = ["dsp/control/control.cpp", "dsp/tracker/tracker.cpp", "firmware/runtime/runtime.cpp",
               "firmware/diagnostics/diagnostics.cpp", "tests/integration/" + source]
    if definitions:
        sources.append("firmware/web/service.cpp")
    includes = [root / "firmware/audio", root / "firmware/board"]
    if os.name == "nt":
        exe = build / (name + ".exe")
        cmd = ["cl", "/nologo", "/std:c++17", "/EHsc", "/O2", "/W4", "/I", includes[0],
               "/I", includes[1], "/Fe:" + exe.name]
    else:
        exe = build / name
        cmd = [os.getenv("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
               "-I", includes[0], "-I", includes[1], "-o", name]
    cmd.extend(("/D" if os.name == "nt" else "-D") + "ROOMTONE_" + key + "=1" for key in definitions)
    subprocess.run([*cmd, *(root / path for path in sources)], cwd=build, check=True)
    subprocess.run([exe, *args], cwd=build, check=True)


run("replay", "replay.cpp")
with tempfile.TemporaryDirectory(dir=build) as tmp:
    trace = Path(tmp) / "scheduled.tmp"
    run("adv", "scheduled.cpp", ("cardputer_adv", "STANDALONE"), (trace, "record"))
    run("atom", "scheduled.cpp", ("a166", "STANDALONE"), (trace,))
    run("launcher", "scheduled.cpp", ("cardputer_adv", "LAUNCHER"), (trace,))
    print("V8 three schedulers: exact states, transitions, grants, valid Hz and TX samples")
