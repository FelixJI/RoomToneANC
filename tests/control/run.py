"""Run the offline V2 experiment and independently integrate paired target bands."""
import csv
import json
import math
import os
from pathlib import Path
import statistics
import struct
import subprocess
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "control"
RATE = 16000
TARGETS = (90, 93, 110)


def run_driver(folder):
    sources = [ROOT / "dsp/tracker/tracker.cpp", ROOT / "dsp/control/control.cpp",
               ROOT / "tests/control/driver.cpp"]
    if os.name == "nt":
        cmd = ["cl", "/nologo", "/std:c++17", "/EHsc", "/O2", "/W4", *sources, "/Fe:driver.exe"]
        exe = folder / "driver.exe"
    else:
        exe = folder / "driver"
        cmd = [os.getenv("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-pedantic",
               *sources, "-o", exe]
    subprocess.run(cmd, cwd=folder, check=True)
    subprocess.run([exe], cwd=folder, check=True)


def band(name, center, data):
    n = 4 * RATE
    window = [0.5 - 0.5 * math.cos(math.tau * i / n) for i in range(n)]
    power = [0.0, 0.0]
    for k in range(-4, 5):
        omega = math.tau * (center + k / 4) / RATE
        rotation = complex(math.cos(omega), -math.sin(omega))
        phase = 1
        off = on = 0j
        for w, (x, y) in zip(window, struct.iter_unpack("=ff", data)):
            off += x * w * phase
            on += y * w * phase
            phase *= rotation
        power[0] += abs(off)**2
        power[1] += abs(on)**2
    p_off, p_on = [2 * p / (n * sum(w*w for w in window)) for p in power]
    if not all(math.isfinite(p) and p > 0 for p in (p_off, p_on)):
        raise ValueError(f"{name} invalid power")
    return dict(case=name, off=p_off, on=p_on, db=10 * math.log10(p_off / p_on))


def recipes():
    """Independent coverage list. A repeated path cannot stand in for a missing one."""
    for i in range(8):
        seed = 5100 + i
        path = (0.8 + 0.2 * (i % 4), 45 + 90 * (i % 4), 37 if i < 4 else 1557)
        yield f"steady{seed}", (seed, 99.6 if i % 2 else 101.2, *path)
        for hz in TARGETS:
            yield f"steady{hz}_{seed}", (seed, hz, *path)
    other = ("stop", "self", "phase", "notch", "clip", "invalid", "gap", "reject", "limit", "listen")
    for seed, name in enumerate(other, 5108):
        gain = {"reject": 0.02, "limit": 0.3}.get(name, 1)
        yield name, (seed, 99.6, gain, 45, 1557)
    for change in ("swap", "stale"):
        yield f"{change}_path", (5200, 99.6, 0.8, 45, 37)
        yield f"{change}_cal", (5200, 99.6, 1.2, 135, 1557)


def rows(path, fields):
    """Require complete driver records, including the tail after the last fault."""
    with path.open(newline="") as stream:
        reader = csv.DictReader(stream)
        if reader.fieldnames != fields.split():
            raise ValueError(f"{path.name}: wrong columns")
        for row in reader:
            if None in row or not all(row.values()):
                raise ValueError(f"{path.name} line {reader.line_num}: incomplete record")
            for key, value in row.items():
                if key not in ("case", "reason", "tracker", "fault") and not math.isfinite(float(value)):
                    raise ValueError(f"{row['case']}: invalid {key}")
            yield row


def check_cases(rows):
    expected = dict(recipes())
    cases = {}
    for row in rows:
        name = row["case"]
        if name in cases or name not in expected:
            raise ValueError(f"{name}: duplicate or unexpected case")
        inputs = (int(row["seed"]), float(row["hz"]), float(row["gain"]),
                  int(row["degrees"]), int(row["delay"]))
        path = 1 if inputs[-1] == 37 else 2
        ids = (path, 1, 2 if name.endswith("_path") else path, 2 if name.endswith("_cal") else 1)
        recorded = tuple(int(row[k]) for k in ("path_id", "calibration_id", "end_path_id", "end_calibration_id"))
        if inputs != expected[name] or ids != recorded:
            raise ValueError(f"{name}: wrong seed, frequency or path")
        if name.startswith("steady"):
            center = float(row["locked_hz"])
            # Tracker publishes whole mHz. 99.65 - 99.6 in binary64 exceeds .05.
            if not (90 <= center <= 110 and center == round(center * 1000) / 1000
                    and abs(round(center * 1000) - round(inputs[1] * 1000)) <= 50
                    and 0 <= float(row["h_error"]) < 1e-9 and int(row["last_nonzero"]) == 22 * RATE - 1
                    and row["reason"] == "none" and row["trip"] == "-1"):
                raise ValueError(f"{name}: invalid steady lock or output")
        cases[name] = row
    missing = expected.keys() - cases.keys()
    if missing:
        raise ValueError(f"missing cases: {', '.join(sorted(missing))}")
    return cases


def check_commands(name, records, trip, reason):
    # u describes the interval that just ended. active, fault and next apply
    # from end onwards, including the boundary at the first scored sample.
    previous = 0j
    for end, row in sorted(records.items()):
        applied = complex(float(row["u_i"]), float(row["u_q"]))
        requested = complex(float(row["next_i"]), float(row["next_q"]))
        if applied != previous or abs(requested) > 0.25 + 1e-12:
            raise ValueError(f"{name}: command discontinuity at {end}")
        active = row["active"] == "1"
        if (row["active"] not in ("0", "1") or row["fault"] != (reason if end == trip else "none")
                or (not active and requested) or (active and end == trip)
                or (name.startswith("steady") and end >= 18 * RATE and not active)):
            raise ValueError(f"{name}: inconsistent state at {end}")
        previous = requested


def read_windows(folder, cases):
    # Each 100 ms report is stamped at the end of its 128-sample block.
    scheduled = {(i * (RATE // 10) + 127) // 128 * 128 for i in range(1, 221)}
    windows = {name: {} for name in cases}
    fields = "case end hz tracker active fault u_i u_q next_i next_q h_i h_q d_i d_q e_i e_q"
    for row in rows(folder / "windows.csv", fields):
        name, end = row["case"], int(row["end"])
        if name not in windows or end in windows[name]:
            raise ValueError(f"{name}: unexpected or repeated window at {end}")
        windows[name][end] = row
    for name, records in windows.items():
        # A hard fault can add one final report between regular ticks.
        trip = int(cases[name]["trip"])
        last = 22 * RATE if trip == -1 else trip
        expected = {t for t in scheduled if t < last} | {last}
        reason = cases[name]["reason"]
        if records.keys() != expected or (trip == -1) != (reason == "none"):
            raise ValueError(f"{name}: missing or inconsistent window")
        check_commands(name, records, trip, reason)
    return windows


def verified_pairs(folder, case, records):
    """Reconstruct the delayed virtual path independently from the recorded commands."""
    name = case["case"]
    data = (folder / f"{name}.bin").read_bytes()
    if len(data) != 8 * 4 * RATE:
        raise ValueError(f"{name}: incomplete pairs")
    pairs = struct.iter_unpack("=ff", data)
    delay = int(case["delay"])
    gain, angle = float(case["gain"]), float(case["degrees"]) * math.tau / 360
    source = math.tau * float(case["hz"]) / RATE
    carrier = math.tau * float(case["locked_hz"]) / RATE
    first = 18 * RATE
    for end, row in sorted(records.items()):
        # u applies up to (but excluding) end. Check the entire command window,
        # including commands whose echoes arrive too late to contribute.
        u = complex(float(row["u_i"]), float(row["u_q"]))
        if end > 18 * RATE and not (row["active"] == "1" and row["fault"] == "none"
                                    and 0 < abs(u) <= 0.25 + 1e-12):
            raise ValueError(f"{name}: invalid command at {end}")
        # Earlier commands can be zero but still matter for the delayed path.
        stop = min(22 * RATE, end + delay)
        if stop <= first:
            continue
        for i in range(first, stop):
            off, on = next(pairs)
            phase = carrier * (i - delay) + angle
            echo = gain * (u.real * math.cos(phase) - u.imag * math.sin(phase))
            noise = off - 0.12 * math.cos(source * i + 0.7)
            # The known background is bounded by .006. At |off| <= .126 and
            # |on| <= .476 the two float32 roundings cost < 2.3e-8 in total.
            if not (abs(noise) <= 0.00600001 and abs(on - off - echo) <= 3e-8):
                raise ValueError(f"{name}: inconsistent pair at sample {i}")
        first = stop
    return data


def summarize(scores):
    return dict(median_db=statistics.median(s["db"] for s in scores),
                worst=min(scores, key=lambda s: s["db"]), scores=scores)


def evaluate(folder):
    fields = ("case seed hz gain degrees delay locked_hz h_error peak max_step event last_nonzero "
              "trip reason path_id calibration_id end_path_id end_calibration_id")
    cases = check_cases(rows(folder / "cases.csv", fields))
    windows = read_windows(folder, cases)
    # Preserve the original eight-case result. Never pool it with a new frequency.
    groups = {"original": [], **{str(hz): [] for hz in TARGETS}}
    for name, inputs in recipes():
        if name.startswith("steady"):
            hz = inputs[1]
            group = str(hz) if hz in TARGETS else "original"
            pairs = verified_pairs(folder, cases[name], windows[name])
            groups[group].append(band(name, float(cases[name]["locked_hz"]), pairs))
    results = {key: summarize(scores) for key, scores in groups.items()}
    failed = [key for key, group in results.items() if group["median_db"] < 10]
    original = results.pop("original")
    return dict(verdict="FAIL" if failed else "SIMULATED_PASS", real="EVIDENCE_MISSING",
                failed=failed, **original, targets=results)


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    output = BUILD / "summary.json"
    # Invalidate the last result even if compilation fails. Only score this run's files.
    output.write_text(json.dumps(dict(verdict="EVIDENCE_MISSING", real="EVIDENCE_MISSING")), encoding="utf-8")
    with TemporaryDirectory(dir=BUILD) as tmp:
        folder = Path(tmp)
        run_driver(folder)
        result = evaluate(folder)
        for name in ("cases.csv", "windows.csv"):
            os.replace(folder / name, BUILD / name)
        for name, _ in recipes():
            if name.startswith("steady"):
                os.replace(folder / f"{name}.bin", BUILD / f"{name}.bin")
    output.write_text(json.dumps(result, indent=2, allow_nan=False), encoding="utf-8")
    print(f"V2 {result['verdict']} (simulation only, real {result['real']})")
    groups = {"original": result, **{f"{hz} Hz": r for hz, r in result["targets"].items()}}
    for label, group in groups.items():
        worst = group["worst"]
        print(f"{label} median {group['median_db']:.3f} dB, worst {worst['case']} {worst['db']:.3f} dB")
    if result["failed"]:
        raise SystemExit("Stop. V2 attenuation below 10 dB in " + ", ".join(result["failed"]))


if __name__ == "__main__":
    try:
        main()
    except (OSError, subprocess.CalledProcessError, ValueError, csv.Error) as error:
        raise SystemExit(f"V2 EVIDENCE_MISSING. Stop and check this run. {error}") from None
