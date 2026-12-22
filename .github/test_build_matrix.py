"""Exercise the V7 gate offline against both real builds, then recheck recovery."""
import json
from pathlib import Path
import subprocess
import shutil
import sys
import tarfile
import tempfile

import build_matrix as matrix


def reject(label, expected, command, cwd=None):
    p = subprocess.run(command, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if p.returncode <= 0 or expected not in p.stdout:
        raise RuntimeError(f"{label}: unexpected exit {p.returncode}\n{p.stdout}")
    print(f"{label}: exit {p.returncode}, saw {expected}", flush=True)


def signed_trials(root):
    # Use only temporary copies. espsecure v2 signs sector-padded images.
    key = root / "trial.pem"
    tool = "espsecure.py"
    subprocess.run([tool, "generate_signing_key", "--version", "2", key], check=True)
    for board in ("cardputer_adv_integrated", "atoms3r_v1b_a166_integrated"):
        image = Path(board, "firmware/build/roomtone.bin").read_bytes()
        padded = root / "trial.bin"
        padded.write_bytes(image + bytes([255]) * (-len(image) % 4096))
        signed = root / "signed.bin"
        subprocess.run([tool, "sign_data", "--version", "2", "--keyfile", key,
                        "--output", signed, padded], check=True)
        verify = [tool, "verify_signature", "--version", "2", "--keyfile", key, signed]
        subprocess.run(verify, check=True)
        if signed.stat().st_size > matrix.SLOT:
            raise RuntimeError("signed image too large")
        broken = bytearray(signed.read_bytes())
        broken[300] ^= 1
        signed.write_bytes(broken)
        if subprocess.run(verify, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT).returncode != 2:
            raise RuntimeError("expected espsecure rejection")
        print("V17 signed and altered copy rejected:", board)


def main(commit):
    script = Path(matrix.__file__).resolve()
    check = [sys.executable, script, commit]
    adv = Path("cardputer_adv/firmware")
    atom = Path("atoms3r_v1b_a166/firmware")
    reject("unknown integration mode", "ROOMTONE_INTEGRATED must be", [
        "cmake", "-S", adv, "-B", "bad-mode", "-DROOMTONE_BOARD=cardputer_adv",
        "-DROOMTONE_INTEGRATED=maybe"])
    for label, board, variant in [("atom-launcher", "atoms3r_v1b_a166", "launcher"),
                                  ("unknown-variant", "cardputer_adv", "other")]:
        reject(label, "invalid ROOMTONE_VARIANT", ["cmake", "-S", adv, "-B", label,
               "-DROOMTONE_BOARD=" + board, "-DROOMTONE_VARIANT=" + variant])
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
    integrated = dist / matrix.BOARDS["cardputer_adv_integrated"][0]
    saved_integrated = integrated.read_bytes()
    integrated.write_bytes(original)
    reject("default as integrated", "image mismatch: App version", check)
    integrated.write_bytes(saved_integrated)
    launcher = dist / matrix.BOARDS[matrix.LAUNCHER][0]
    app = launcher.read_bytes()
    launcher.unlink()
    reject("missing Launcher", "wrong file list", check)
    launcher.write_bytes(app)
    for path, bad, good in ((launcher, original, app), (first, app, original)):
        path.write_bytes(bad)
        reject("renamed ADV " + path.name, "image mismatch: App version", check)
        path.write_bytes(good)

    binary = adv / "build/roomtone.bin"
    with binary.open("ab") as out:
        out.truncate(matrix.SLOT + 1)
    reject("oversized", "oversized application", check)
    binary.write_bytes(original)
    for name, error in [("bootloader/bootloader.bin", "missing or invalid USB resource"),
                        ("partition_table/partition-table.bin", "wrong partition table")]:
        path = adv / "build" / name
        saved = path.read_bytes()
        path.write_bytes(b"" if "bootloader" in name else
                         (Path(matrix.LAUNCHER) / "firmware/build" / name).read_bytes())
        reject(name, error, check)
        path.write_bytes(saved)

    # Inject each remaining layout fault into one artifact, then restore it.
    for label, path, error, fault in [
            ("wrong flash size", adv / "build/config/sdkconfig.json", "wrong flash size",
             lambda raw: json.dumps({**json.loads(raw), "ESPTOOLPY_FLASHSIZE": "4MB"}).encode()),
            ("wrong USB layout", adv / "build/flasher_args.json", "wrong USB layout",
             lambda raw: json.dumps({**json.loads(raw), "flash_files": {
                 k: v for k, v in json.loads(raw)["flash_files"].items() if k != "0xd000"}}).encode()),
            ("wrong initial otadata", adv / "build/ota_data_initial.bin", "wrong initial otadata",
             lambda raw: bytes(len(raw))),
            ("Launcher rollback", Path(matrix.LAUNCHER, "firmware/build/config/sdkconfig.json"),
             "unexpected rollback", lambda raw: json.dumps(
                 {**json.loads(raw), "BOOTLOADER_APP_ROLLBACK_ENABLE": True}).encode())]:
        saved = path.read_bytes()
        path.write_bytes(fault(saved))
        reject(label, error, check)
        path.write_bytes(saved)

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
    records[key]["image_digest"] = saved["image_digest"]
    manifest.write_text(json.dumps(records))
    reject("over budget", "internal RAM budget exceeded", check)
    config.write_bytes(old)
    records[key] = saved
    manifest.write_text(json.dumps(records, indent=2))
    subprocess.run(check, check=True)
    print("V7 recovery: exit 0")
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        signed_trials(root)
        shutil.copytree(adv, root / "firmware", ignore=shutil.ignore_patterns("build", "sdkconfig", "sdkconfig.old"))
        shutil.copytree(adv.parent / "dsp", root / "dsp")
        subprocess.run(["idf.py", "-D", "ROOMTONE_BOARD=cardputer_adv", "-D",
                        "ROOMTONE_RELEASE_REVISION=42", "build"], cwd=root / "firmware", check=True,
                       stdout=subprocess.DEVNULL)
        build = root / "firmware/build"
        revision = int.from_bytes((build / "roomtone.bin").read_bytes()[36:40], "little")
        if revision != 42 or json.loads((build / "config/sdkconfig.json").read_text()).get("BOOTLOADER_APP_ANTI_ROLLBACK"):
            raise RuntimeError("incorrect application revision or hardware anti-rollback enabled")
        print("V17 descriptor revision 42, hardware anti-rollback off")


if __name__ == "__main__":
    main(*sys.argv[1:])
