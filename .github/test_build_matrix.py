"""Exercise the V7 gate offline against both real builds, then recheck recovery."""
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

import build_matrix as matrix


def reject(label, expected, command, cwd=None):
    p = subprocess.run(command, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if p.returncode <= 0 or expected not in p.stdout:
        raise RuntimeError(f"{label}: unexpected exit {p.returncode}\n{p.stdout}")
    print(f"{label}: exit {p.returncode}, saw {expected}", flush=True)


def main(commit):
    script = Path(matrix.__file__).resolve()
    check = [sys.executable, script, commit]
    adv = Path("cardputer_adv/firmware")
    atom = Path("atoms3r_v1b_a166/firmware")
    for case, flags in [("missing", []), ("unknown", ["-DROOMTONE_BOARD=unknown"])]:
        reject(case, "ROOMTONE_BOARD must be", ["cmake", "-S", adv, "-B", case, *flags])

    # Exercise the full build command with a genuine IDF configuration failure.
    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory, "firmware")
        source.mkdir(parents=True)
        (source / "CMakeLists.txt").write_text('cmake_minimum_required(VERSION 3.16)\n'
                                             'message(FATAL_ERROR "injected failure")\n')
        archive = Path(directory, "bad.tar")
        with tarfile.open(archive, "w", pax_headers={"comment": commit}) as bad:
            bad.add(source, arcname="firmware")
        reject("failed build", "injected failure", [*check, archive], directory)

    dist = Path("dist")
    first = dist / "RoomToneANC-Cardputer-ADV.bin"
    second = dist / "RoomToneANC-AtomS3R-A166.bin"
    original = first.read_bytes()
    first.unlink()
    reject("missing target", "wrong file list", check)
    first.write_bytes(second.read_bytes())
    reject("renamed Atom", "image mismatch: App version", check)
    first.write_bytes(original)

    manifest = dist / "manifest.json"
    records = json.loads(manifest.read_text())
    records["cardputer_adv"]["board"] = "atoms3r_v1b_a166"
    manifest.write_text(json.dumps(records))
    reject("wrong board", "wrong metadata", check)
    records["cardputer_adv"]["board"] = "cardputer_adv"
    manifest.write_text(json.dumps(records))

    first.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
    reject("bad digest", "Validation hash:", check)
    first.write_bytes(original)
    # Keep the distributed image valid and its metadata intact. Simulate
    # pairing it with a different, equal-length linker output.
    linked = adv / "build/roomtone.bin"
    linked.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
    reject("same version, different build", "wrong build output", check)
    linked.write_bytes(original)
    stale = ("0" if commit[0] != "0" else "1") + commit[1:]
    reject("old commit", "wrong project", [sys.executable, script, stale])

    # Exercise both directions of the board-specific diagnostic boundary.
    for firmware in (adv, atom):
        link = firmware / "build/roomtone.map"
        original_map = link.read_bytes()
        if firmware == adv:
            link.write_bytes(original_map.replace(b"roomtone_summary", b"missing_summary"))
        else:
            link.write_bytes(original_map + b"\n 0x40000000 roomtone_summary\n")
        reject("diagnostic entry " + str(firmware), "wrong diagnostic entry: roomtone_summary", check)
        link.write_bytes(original_map)

    config = atom / "build/config/sdkconfig.json"
    old = config.read_bytes()
    changed = json.loads(old)
    changed["ESP_MAIN_TASK_STACK_SIZE"] += records["atoms3r_v1b_a166"]["memory"]["margin"] + 1
    config.write_text(json.dumps(changed))
    key = "atoms3r_v1b_a166"
    saved = records[key]
    records[key] = matrix.describe(key, commit)
    manifest.write_text(json.dumps(records))
    reject("over budget", "internal RAM budget exceeded", check)
    config.write_bytes(old)
    records[key] = saved
    manifest.write_text(json.dumps(records, indent=2))
    subprocess.run(check, check=True)
    print("V7 recovery: exit 0")


if __name__ == "__main__":
    main(*sys.argv[1:])
