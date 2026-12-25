"""Offline dual-board replay. All build products stay in build/integration."""
import argparse
import json
import os
from pathlib import Path, PureWindowsPath
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
build = root / "build/integration"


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
    with subprocess.Popen([exe, *args], cwd=build, stdout=subprocess.PIPE, text=True) as process:
        records = []
        for line in process.stdout:
            if line.startswith("evidence "):
                records.append(line.removeprefix("evidence ").strip())
            else:
                print(line, end="", flush=True)
        if process.wait():
            raise subprocess.CalledProcessError(process.returncode, exe)
    return name, records


def check_records(name, records, expected):
    # These are completion records, independent of human-readable log lines.
    for record in expected:
        if records.count(record) != 1:
            raise ValueError(f"{name}: expected exactly one '{record}'")
    if len(records) != len(expected):
        raise ValueError(f"{name}: unexpected extra evidence")


def recovery(runs):
    """Do not let three copies of the same replay certify one another."""
    if [name for name, _ in runs] != ["replay", "adv", "atom", "launcher"]:
        raise ValueError("need dual replay and all three schedulers")
    # Both boards write 225000 blocks. The pair comparison includes one startup block.
    check_records("replay", runs[0][1], ["dual 225000 225000 28800128"])
    results = []
    for name, records in runs[1:]:
        role = "record" if name == "adv" else "compare"
        fault, slot, normal_slot = ("cleanup_failed", "null", "null") if name == "launcher" else (
            "interrupted", "0", "1")
        # Scheduler traces include both startup ticks. Check the actual compiled variant,
        # not just the executable name. A gap cannot replace a manual stop.
        expected = [f"trace {name} {role} {case}" for case in (
            "repeat source_loss 225002", "single source_loss 4501", "single gap 3801", "single stop 3801")]
        expected += [f"band {trial}" for trial in (
            "90 90 250 0", "110 110 250 0", "93 93 3738 0", "93 93 3749 0", "93 93 3750 0",
            "93 93 3763 1", "100 93 0 0", "93 100 0 0")]
        expected += [f"reload {name} normal {normal_slot} 0 1 300", f"reload {name} {fault} {slot} 1 1 300"]
        check_records(name, records, expected)
        row = next(line for line in records if line.startswith(f"reload {name} {fault} "))
        _, variant, reason, active, before, after, quiet = row.split()
        results.append(dict(variant=variant, fault=reason, active_slot=json.loads(active),
                            old_token_rejected=before == after == "1", muted=quiet == "300"))
    return results


def main():
    build.mkdir(parents=True, exist_ok=True)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence", type=Path, help="create a new synthetic recovery JSON after all checks")
    output = parser.parse_args().evidence
    if output:
        if output.exists():
            parser.error("evidence file already exists")
        commit, dirty = revision()

    with tempfile.TemporaryDirectory(dir=build) as tmp:
        trace = Path(tmp) / "scheduled.tmp"
        results = recovery([
            run("replay", "replay.cpp"),
            run("adv", "scheduled.cpp", ("cardputer_adv", "STANDALONE"), (trace, "record")),
            run("atom", "scheduled.cpp", ("a166", "STANDALONE"), (trace,)),
            run("launcher", "scheduled.cpp", ("cardputer_adv", "LAUNCHER"), (trace,)),
        ])

    if output:
        if revision() != (commit, dirty):
            raise RuntimeError("revision or working tree status changed during replay")
        with output.open("x", encoding="utf-8") as stream:
            json.dump(dict(schema="roomtone-recovery-v1", commit=commit, dirty=dirty, results=results),
                      stream, indent=2)
            stream.write("\n")
    for row in results:
        print(f"recovery {row['fault']} {json.dumps(row['active_slot'])} variant={row['variant']}")
    print("V8 three schedulers: exact states, transitions, grants, valid Hz and TX samples")


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        command = error.cmd[0] if isinstance(error.cmd, list) else error.cmd
        raise SystemExit(f"EVIDENCE_MISSING: {Path(command).name} failed ({error.returncode}). "
                         "Stop and check this replay.") from None
    except (ValueError, RuntimeError, OSError) as error:
        raise SystemExit(f"EVIDENCE_MISSING: {error}. Stop and check this replay.") from None
