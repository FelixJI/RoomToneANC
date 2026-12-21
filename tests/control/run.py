"""Run the offline V2 experiment and independently integrate paired target bands."""
import csv
import json
import math
import os
from pathlib import Path
import statistics
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "control"
RATE = 16000


def run_driver():
    BUILD.mkdir(parents=True, exist_ok=True)
    sources = [ROOT / "dsp/tracker/tracker.cpp", ROOT / "dsp/control/control.cpp",
               ROOT / "tests/control/driver.cpp"]
    if os.name == "nt":
        cmd = ["cl", "/nologo", "/std:c++17", "/EHsc", "/O2", "/W4", *sources, "/Fe:driver.exe"]
        exe = BUILD / "driver.exe"
    else:
        exe = BUILD / "driver"
        cmd = [os.getenv("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-pedantic",
               *sources, "-o", exe]
    subprocess.run(cmd, cwd=BUILD, check=True)
    subprocess.run([exe], cwd=BUILD, check=True)


def band(name, center):
    data = (BUILD / f"{name}.bin").read_bytes()
    n = 4 * RATE
    if len(data) != 8 * n:
        raise ValueError(f"{name} incomplete")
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


def main():
    run_driver()
    with (BUILD / "cases.csv").open(newline="") as stream:
        scores = [band(row["case"], float(row["locked_hz"])) for row in csv.DictReader(stream)
                  if row["case"].startswith("steady")]
    if len(scores) != 8:
        raise ValueError("incomplete matrix")
    median = statistics.median(s["db"] for s in scores)
    worst = min(scores, key=lambda s: s["db"])
    result = dict(median_db=median, worst=worst, scores=scores)
    (BUILD / "summary.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"V2 median {median:.3f} dB, worst {worst['case']} {worst['db']:.3f} dB")
    if median < 10:
        raise SystemExit("V2 attenuation below 10 dB")


if __name__ == "__main__":
    main()
