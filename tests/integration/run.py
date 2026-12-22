"""Offline dual-board replay. All build products stay in build/integration."""
import argparse
import json
import os
from pathlib import Path, PureWindowsPath
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
build = root / "build/integration"
build.mkdir(parents=True, exist_ok=True)


def revision():
    # WSL's Git cannot follow Windows absolute gitdir paths in linked worktrees.
    link = root / ".git"
    native = (os.name != "nt" and link.is_file() and
              PureWindowsPath(link.read_text(encoding="utf-8").partition("gitdir: ")[2]).is_absolute())

    def git(*args):
        return subprocess.check_output(["git.exe" if native else "git", "--no-optional-locks", *args],
                                       cwd=root, text=True).strip()

    return git("rev-parse", "--verify", "HEAD"), bool(git("status", "--porcelain"))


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
    if not definitions:
        subprocess.run([exe, *args], cwd=build, check=True)
        return
    with subprocess.Popen([exe, *args], cwd=build, stdout=subprocess.PIPE, text=True) as process:
        records = []
        for line in process.stdout:
            print(line, end="", flush=True)
            if line.startswith("recovery "):
                records.append(line.split())
        if process.wait():
            raise subprocess.CalledProcessError(process.returncode, exe)
    expected = ["cleanup_failed", "null"] if name == "launcher" else ["interrupted", "0"]
    if records != [["recovery", *expected]]:
        raise ValueError(f"{name}: missing or conflicting recovery evidence")
    _, fault, slot = records[0]
    return dict(variant=name, fault=fault, active_slot=json.loads(slot),
                old_token_rejected=True, muted=True)


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--evidence", type=Path, help="create a new synthetic recovery JSON after all checks")
output = parser.parse_args().evidence
if output:
    if output.exists():
        parser.error("evidence file already exists")
    commit, dirty = revision()

run("replay", "replay.cpp")
with tempfile.TemporaryDirectory(dir=build) as tmp:
    trace = Path(tmp) / "scheduled.tmp"
    results = [
        run("adv", "scheduled.cpp", ("cardputer_adv", "STANDALONE"), (trace, "record")),
        run("atom", "scheduled.cpp", ("a166", "STANDALONE"), (trace,)),
        run("launcher", "scheduled.cpp", ("cardputer_adv", "LAUNCHER"), (trace,)),
    ]
    print("V8 three schedulers: exact states, transitions, grants, valid Hz and TX samples")

if output:
    if revision() != (commit, dirty):
        raise RuntimeError("revision or working tree status changed during replay")
    with output.open("x", encoding="utf-8") as stream:
        json.dump(dict(schema="roomtone-recovery-v1", commit=commit, dirty=dirty, results=results),
                  stream, indent=2)
        stream.write("\n")
