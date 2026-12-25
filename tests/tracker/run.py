"""Build and exercise the production tracker from the repository root."""
from array import array
import csv
import json
import math
import os
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "tracker"
ARTIFACTS = ("summary.json", "windows.csv", "synthetic.bin")


def invalidate_previous():
    BUILD.mkdir(parents=True, exist_ok=True)
    for name in ARTIFACTS:
        (BUILD / name).unlink(missing_ok=True)


def missing(error):
    sys.exit(f"V1 EVIDENCE_MISSING. Stop and check this run. {error}")


sys.path.insert(0, str(ROOT / "host" / "fixtures"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
# The CLI clears old output before loading local code. Importing this
# module in a unit test must leave the normal build directory untouched.
try:
    if __name__ == "__main__":
        invalidate_previous()
    from tones import BLOCK, RATE, SECONDS, generate
    from evidence import check_cases, check_input, check_shape, window_failures
except (Exception, SystemExit) as error:
    if __name__ != "__main__":
        raise
    missing(error)

DRIVER = "driver.exe" if os.name == "nt" else "driver"
FIELDS = ["end_sample", "hz", "raw_hz", "prominence_db", "confidence", "valid", "reason", "peak_pending"]
REASONS = {"warmup", "gap", "invalid_sample", "silence", "weak_tone", "out_of_band",
           "low_prominence", "ambiguous", "unstable", "ok", "stabilizing"}


def compile_driver(folder):
    dsp = ROOT / "dsp" / "tracker"
    sources = [dsp / "tracker.cpp", Path(__file__).with_name("driver.cpp").resolve()]
    if os.name == "nt":
        cmd = ["cl", "/nologo", "/std:c++17", "/EHsc", "/O2", "/W4", "/I", dsp, *sources, "/Fe:driver.exe"]
    else:
        cmd = [os.getenv("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-pedantic",
               "-I", dsp, *sources, "-o", folder / DRIVER]
    subprocess.run(cmd, cwd=folder, check=True)


def cases():
    for hz in [95, 99.6, 100, 105, 97.317]:
        for snr in [10, 20]:
            yield f"single_{hz}_{snr}", dict(hz=hz, snr_db=snr)
    yield "silence", dict(hz=0)
    yield "noise", dict(hz=0, snr_db=10)
    # Old guard-band samples keep their seed and become positive
    # controls. No existing single-tone or interference case is lost.
    for hz in [94.9, 105.1]:
        yield f"single_{hz}", dict(hz=hz, snr_db=10)
    yield "outside_700", dict(hz=700, snr_db=10)
    for ratio in [1, 0.85]:
        yield f"pair_{ratio}", dict(hz=99.6, second=100, ratio=ratio)
    yield "stop", dict(hz=99.6, stop=True, snr_db=10)
    yield "drift", dict(hz=98, slope=0.01, snr_db=10)
    yield "jump", dict(hz=97, jump_to=103, snr_db=10)
    yield "gap", dict(hz=101, skip=10 * RATE, snr_db=10)
    yield "invalid", dict(hz=101, invalid=10 * RATE, snr_db=10)
    for hz in [94.995, 105.005]:
        yield f"single_{hz}", dict(hz=hz, snr_db=10)


def seeded_cases():
    result = {name: dict(params, seed=4200+i) for i, (name, params) in enumerate(cases())}
    for hz in (94.999, 105.001):
        for snr in (10, 20):
            result[f"single_{hz}_{snr}"] = dict(hz=hz, snr_db=snr, seed=4222)
    for hz in (90, 92.9, 93, 93.1, 107, 110):
        for snr, seed in ((10, 4200), (20, 4201)):
            result[f"single_{hz}_{snr}"] = dict(hz=hz, snr_db=snr, seed=seed)
    for hz in (89.9, 89.995, 89.999, 110.001, 110.005, 110.1):
        for snr in (10, 20):
            result[f"outside_{hz}_{snr}"] = dict(hz=hz, snr_db=snr, seed=4222)
    for hz in (90, 93, 110):
        other = hz - .01 if hz == 110 else hz + .01
        result[f"pair_close_{hz}"] = dict(hz=hz, second=other, ratio=1, seed=1)
    for hz in [99.9, 99.95, 99.99, 99.995]:
        result[f"pair_{hz}_100"] = dict(hz=hz, second=100, ratio=1, seed=1)
    result["single_close"] = dict(hz=99.95, seed=1)
    for snr in (10, 20):
        result[f"single_midpoint_{snr}"] = dict(hz=99.995, snr_db=snr, seed=8609)
    for hz in (93, 100):
        for name, jitter, pulse in (("on_time", .025, 0), ("late", .025, .035), ("revoke", .024, .035)):
            result[f"deadline_{name}_{hz}"] = dict(hz=hz, jitter=jitter, pulse=pulse, seed=None)
    for onset in (25, 29.9, 30):
        result[f"deadline_noise_{onset}"] = dict(result["deadline_revoke_100"], onset=onset, seconds=31)
    return result


def samples(case):
    if "pulse" not in case:
        return generate(case)
    # Force the cumulative check to mature at 25 s (or half a second
    # earlier). A small isolated excursion also rules out a flat crest.
    # In the pulse trials the first half-second of the final five
    # seconds differs. The short trend may vanish one report too late.
    data = array("f")
    for i in range(case.get("seconds", SECONDS) * 100):
        # After revocation at 25 s, compare a steady background with
        # the same line added at the very end of (or after) the refill.
        if "onset" in case and i >= 2500:
            level = 1 + .002 * (-1)**i * (i >= 3000)
            noise = .1 if i >= round(100 * case["onset"]) else 0
            for j in range(i * 160, (i + 1) * 160):
                t = math.tau * j / RATE
                data.append(.12 * (level * math.cos(100*t) + noise * math.cos(1000*t)))
            continue
        level = (1 + case["jitter"] * (-1)**i + .02 * math.sin(math.tau*i/50)
                 + .04 * (i == 212) + case["pulse"] * (2000 <= i < 2050))
        for j in range(i * 160, (i + 1) * 160):
            t = math.tau * j * case["hz"] / RATE
            data.append(.12 * (level * math.cos(t) + .01 * math.sin(2*t)))
    return data


def beat_intervals(data):
    # Locate envelope peaks from 100 ms RMS, independently of tracker results.
    width = RATE // 10
    powers = [sum(x*x for x in data[i:i+width])
              for i in range(0, len(data) - width + 1, width // 2)]
    peaks = [i for i in range(1, len(powers)-1) if powers[i-1] < powers[i] > powers[i+1]]
    return [(b-a) * width / (2*RATE) for a, b in zip(peaks, peaks[1:])]


def truth(name, params, t):
    if name.startswith(("outside", "pair")) or name in ("silence", "noise"):
        return None
    if name == "stop" and 10 < t <= 16:
        return None
    if name == "jump" and t > 10:
        return params["jump_to"]
    return params["hz"] + params.get("slope", 0) * t


def evaluate(name, params, lines, writer, *, repeat=False):
    rows = []
    for number, fields in enumerate(csv.reader(lines.splitlines(), strict=True), 1):
        if len(fields) != len(FIELDS):
            raise ValueError(f"{name} row {number}: wrong field count")
        rows.append(dict(zip(FIELDS, fields)))
    failures = []
    errors = []
    raw_errors = []
    valid_after = 0
    unlocked = []
    locks = []
    checked = []
    false_locks = 0
    evaluated = 0
    events = {}
    step = RATE // 10
    ends = list(range(step, params.get("seconds", SECONDS) * RATE + 1, step))
    if name in ("gap", "invalid"):
        event = 10 * RATE + BLOCK
        ends = ends[:100] + list(range(event, SECONDS * RATE + 1, step))
    if [int(r["end_sample"]) for r in rows] != ends:
        raise ValueError(f"{name}: unexpected window count or clock")
    for row in rows:
        t = int(row["end_sample"]) / RATE
        hz = float(row["hz"])
        raw = float(row["raw_hz"])
        valid = row["valid"] == "1"
        confidence = float(row["confidence"])
        prominence = float(row["prominence_db"])
        if (row["valid"] not in ("0", "1") or valid != (row["reason"] == "ok")
                or row["reason"] not in REASONS or row["peak_pending"] not in ("0", "1")
                or (row["peak_pending"] == "1" and not valid)
                or not 0 <= confidence <= 1 or not all(map(math.isfinite, (hz, raw, prominence)))):
            raise ValueError(f"{name}: invalid fields at {t}")
        if row["reason"] in ("warmup", "silence", "weak_tone", "gap", "invalid_sample") and any(
                (hz, raw, prominence, confidence)):
            raise ValueError(f"{name}: measurement without an estimate at {t}")
        # A raw estimate copied into both columns always has zero difference.
        on_grid = round(hz, 3) == hz
        # The driver prints 15 significant digits. Near 100 Hz the last
        # printed place can be 1e-12 Hz, so exact half steps are ambiguous.
        if not on_grid or abs(hz - raw) > .0005 + 1e-12 or (valid and not 90 <= hz <= 110):
            failures.append(f"frequency reporting or band at {t}")
        if valid and row["peak_pending"] == "0":
            checked.append(t)
        target = truth(name, params, t)
        error = abs(hz - target) if target is not None and valid else None
        # All V1 targets, including drift at 100 ms ticks, are whole mHz.
        # Preserve other errors but make the inclusive 50 mHz edge exact.
        if (error is not None and on_grid and 90 <= hz <= 110
                and abs(round(hz * 1000) - round(target * 1000)) == 50):
            error = 0.05
        if t >= 5:
            evaluated += 1
            valid_after += valid
            if error is not None:
                errors.append(error)
                raw_errors.append(abs(raw - target))
        if valid:
            locks.append(t)
            if target is None or error > 0.05:
                false_locks += 1
        else:
            unlocked.append(t)
        if row["reason"] in ("gap", "invalid_sample"):
            events[t] = row["reason"]
        writer.writerow([name + "#2" if repeat else name, *row.values(), target, error])

    failures.extend(window_failures(name, rows))
    fraction = valid_after / evaluated if evaluated else 0
    p95 = sorted(errors)[math.ceil(0.95 * len(errors))-1] if errors else None
    raw_p95 = sorted(raw_errors)[math.ceil(0.95 * len(raw_errors))-1] if raw_errors else None
    stats = dict(windows=len(rows), raw_p95_hz=raw_p95, reasons=dict(Counter(r["reason"] for r in rows)),
                 peak_checked=len(checked), first_peak_checked_s=next(iter(checked), None),
                 valid=len(locks), false_locks=false_locks, post_warmup_windows=evaluated,
                 post_warmup_valid=valid_after, valid_fraction=fraction, p95_hz=p95)
    if any(t < 5 for t in locks):
        failures.append("premature lock")
    if name.startswith("single") or name == "drift":
        if fraction < 0.95 or p95 is None or p95 > 0.05:
            failures.append("accuracy or availability")
        if not checked or checked[0] > 25:
            failures.append("single tone never cleared peak check in 25 s")
    elif name.startswith("deadline_"):
        if 24.9 not in locks or false_locks:
            failures.append("missing frequency control before 25 s")
        if name.startswith("deadline_on_time_"):
            if not checked or checked[0] != 25:
                failures.append("lost confirmation at the inclusive deadline")
        elif name.startswith("deadline_late_"):
            if 25 in locks or checked:
                failures.append("expired peak evidence reused")
        elif not checked or checked[0] != 24.5 or any(25 <= t < 30 for t in checked):
            failures.append("lost earlier confirmation or reused a revoked peak")
        if "onset" in params:
            if 30 not in checked or ((30.1 in checked) != (params["onset"] == 25)):
                failures.append("background baseline lost during peak recheck")
    elif name in ("stop", "jump", "gap", "invalid"):
        restart = {"stop": 16, "jump": 10, "gap": 10.008, "invalid": 10.008}[name]
        lost = next((t for t in unlocked if t > 10), None)
        relock = next((t for t in locks if t > 10), None)
        stats.update(lost_s=lost, relock_s=relock)
        if (10 not in locks or lost is None or lost > 12 or relock is None
                or relock < restart + 5 or false_locks):
            failures.append("withdrawal or recovery")
    elif locks:
        failures.append("unauthorized lock")
    fault = {"gap": "gap", "invalid": "invalid_sample"}.get(name)
    if events != ({10.008: fault} if fault else {}):
        failures.append("missing fault event" if fault else "unexpected fault event")
    return stats, failures


def replay_cases(folder):
    compile_driver(folder)
    cases = seeded_cases()
    repeats = seeded_cases()
    check_cases(cases)
    check_cases(repeats)
    report = {}
    path = folder / "synthetic.bin"
    with (folder / "windows.csv").open("x", newline="", encoding="utf8") as stream:
        writer = csv.writer(stream)
        writer.writerow(["case", *FIELDS, "truth_hz", "abs_error_hz"])
        for name, params in cases.items():
            replay = repeats[name]
            data = samples(params)
            again = samples(replay)
            for trial in (data, again):
                check_shape(name, params, trial)
                if "invalid" in params:
                    trial[params["invalid"]] = float("nan")
            outputs = []
            inputs = (data.tobytes(), again.tobytes())
            same_input = inputs[0] == inputs[1]
            for index, payload in enumerate(inputs):
                path.write_bytes(payload)
                written = path.read_bytes()
                if written != payload:
                    raise ValueError(f"{name}: incomplete or changed input on disk")
                if index == 0 or not same_input:
                    check_input(name, params, array("f", written))
                outputs.append(subprocess.check_output([folder / DRIVER, path, str(params.get("skip", -1))], text=True))
            stats, failures = evaluate(name, params, outputs[0], writer)
            same_results = outputs[0] == outputs[1]
            if not same_results:
                # Distinguish a complete but different repeat from missing evidence.
                second, issues = evaluate(name, params, outputs[1], writer, repeat=True)
                stats["repeat"] = dict(second, failures=issues)
            stats.update(same_seed=params["seed"] == replay["seed"],
                         same_input=same_input, same_results=same_results)
            if not (stats["same_seed"] and stats["same_input"] and stats["same_results"]):
                failures.append("non-repeatable input or output")
            if name.startswith("pair") and abs(params["hz"] - params["second"]) >= 0.09:
                intervals = beat_intervals(data)
                stats["beat_intervals_s"] = intervals
                expected = 1 / abs(params["hz"] - params["second"])
                stats["theory_s"] = expected
                minimum = math.floor(SECONDS / expected + 1e-9) - 2
                if len(intervals) < minimum or any(abs(x-expected) > 0.05 for x in intervals):
                    failures.append("beat interval")
            report[name] = dict(params=params, rate=RATE, block=BLOCK,
                                seconds=params.get("seconds", SECONDS), failures=failures, **stats)
            print(name, stats, failures, flush=True)
    check_cases({name: row["params"] for name, row in report.items()})
    return report


def publish_status(report):
    failed = [name for name, result in report.items() if result["failures"]]
    verdict = "FAIL" if failed else "SIMULATED_PASS"
    print(f"V1 {verdict} ({len(report)} cases, simulation only, real EVIDENCE_MISSING)")
    for hz in (90, 93, 110):
        for db in (10, 20):
            row = report[f"single_{hz}_{db}"]
            first = row["first_peak_checked_s"]
            when = "none" if first is None else f"{first} s"
            print(f"{hz} Hz {db} dB: valid {row['post_warmup_valid']}/{row['post_warmup_windows']}, "
                  f"first peak confirmation {when}")
    if failed:
        sys.exit("Stop. Check build/tracker/summary.json and windows.csv for " + ", ".join(failed))


def main():
    if __name__ != "__main__":
        invalidate_previous()
    if (RATE, BLOCK, SECONDS) != (16000, 128, 30):
        raise ValueError("unexpected sampling configuration")
    with TemporaryDirectory(dir=BUILD) as tmp:
        folder = Path(tmp)
        report = replay_cases(folder)
        (folder / "summary.json").write_text(json.dumps(report, indent=2, allow_nan=False), encoding="utf8")
        for name in (*ARTIFACTS[1:], "summary.json"):
            os.replace(folder / name, BUILD / name)
    publish_status(report)


if __name__ == "__main__":
    try:
        main()
    except (OSError, subprocess.CalledProcessError, ValueError, csv.Error) as error:
        missing(error)
