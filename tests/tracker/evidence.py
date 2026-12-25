"""Independent checks for the fixed V1 cases and the numeric input given to the driver."""
from array import array
import math
from random import Random


def baseline():
    """The required matrix, keyed by case rather than by execution order."""
    result = {
        "silence": dict(hz=0, seed=4210),
        "noise": dict(hz=0, seed=4211, snr_db=10),
        "outside_700": dict(hz=700, seed=4214, snr_db=10),
        "pair_1": dict(hz=99.6, second=100, ratio=1, seed=4215),
        "pair_0.85": dict(hz=99.6, second=100, ratio=.85, seed=4216),
        "stop": dict(hz=99.6, stop=True, seed=4217, snr_db=10),
        "drift": dict(hz=98, slope=.01, seed=4218, snr_db=10),
        "jump": dict(hz=97, jump_to=103, seed=4219, snr_db=10),
        "gap": dict(hz=101, skip=160000, seed=4220, snr_db=10),
        "invalid": dict(hz=101, invalid=160000, seed=4221, snr_db=10),
        "single_close": dict(hz=99.95, seed=1),
    }
    for hz, seed in ((94.9, 4212), (105.1, 4213), (94.995, 4222), (105.005, 4223)):
        result[f"single_{hz}"] = dict(hz=hz, seed=seed, snr_db=10)
    for db in (10, 20):
        for hz, seed in ((95, 4200), (99.6, 4202), (100, 4204), (105, 4206), (97.317, 4208),
                         (90, 4200), (92.9, 4200), (93, 4200), (93.1, 4200), (107, 4200), (110, 4200)):
            result[f"single_{hz}_{db}"] = dict(hz=hz, seed=seed + (db == 20), snr_db=db)
        for hz in (89.9, 89.995, 89.999, 94.999, 105.001, 110.001, 110.005, 110.1):
            kind = "single" if 90 <= hz <= 110 else "outside"
            result[f"{kind}_{hz}_{db}"] = dict(hz=hz, snr_db=db, seed=4222)
        result[f"single_midpoint_{db}"] = dict(hz=99.995, snr_db=db, seed=8609)
    for hz, other in ((90, 90.01), (93, 93.01), (110, 109.99)):
        result[f"pair_close_{hz}"] = dict(hz=hz, second=other, ratio=1, seed=1)
    for hz in (99.9, 99.95, 99.99, 99.995):
        result[f"pair_{hz}_100"] = dict(hz=hz, second=100, ratio=1, seed=1)
    for hz in (93, 100):
        result[f"deadline_on_time_{hz}"] = dict(hz=hz, jitter=.025, pulse=0, seed=None)
        result[f"deadline_late_{hz}"] = dict(hz=hz, jitter=.025, pulse=.035, seed=None)
        result[f"deadline_revoke_{hz}"] = dict(hz=hz, jitter=.024, pulse=.035, seed=None)
    for onset in (25, 29.9, 30):
        result[f"deadline_noise_{onset}"] = dict(hz=100, jitter=.024, pulse=.035, seed=None, onset=onset, seconds=31)
    return result


def check_cases(actual):
    expected = baseline()
    issues = []
    for label, names in (("missing", expected.keys() - actual.keys()),
                         ("unexpected", actual.keys() - expected.keys()),
                         ("changed", {k for k in expected.keys() & actual.keys() if expected[k] != actual[k]})):
        if names:
            issues.append(f"{label}: {', '.join(sorted(names))}")
    if issues:
        raise ValueError("V1 recipes: " + "; ".join(issues))


def deadline_sample(case, n):
    cycle = n // 160
    t = math.tau * n / 16000
    sign = 1 if cycle % 2 == 0 else -1
    if "onset" in case and cycle >= 2500:
        amplitude = 1 if cycle < 3000 else 1 + .002 * sign
        added = .1 * math.cos(1000 * t) if n >= round(16000 * case["onset"]) else 0
        return .12 * (amplitude * math.cos(100 * t) + added)
    level = 1 + sign * case["jitter"] + .02 * math.sin(math.pi * cycle / 25)
    if cycle == 212:
        level += .04
    if 2000 <= cycle < 2050:
        level += case["pulse"]
    angle = t * case["hz"]
    return .12 * (level * math.cos(angle) + .01 * math.sin(2 * angle))


def window_failures(name, rows):
    """Check the observed 100 ms sequence, without reconstructing a spectrum."""
    history = 0
    previous = None
    cleared = False
    refill_until = None
    for row in rows:
        reason = row["reason"]
        where = f'{name} at sample {row["end_sample"]}'
        # Even the withdrawal case retains background. Only the silence
        # fixture has a zero-energy 100 ms window.
        if (name == "silence") != (reason == "silence"):
            yield f"silence inconsistent with input: {where}"
        if reason in ("weak_tone", "silence", "gap", "invalid_sample"):
            history, previous = 0, None
            continue

        # A reset requires 9 warmup reports, then 40 accepted estimates
        # before the first possible lock. A rejected estimate resets history.
        if not history:
            cleared, refill_until = False, None
        history += 1
        if (reason == "warmup") != (history < 10):
            yield f"unexpected warmup: {where}"
        if reason == "warmup":
            continue

        hz, raw = float(row["hz"]), float(row["raw_hz"])
        level, confidence = float(row["prominence_db"]), float(row["confidence"])
        if not hz or not raw:
            raise ValueError(f"{where}: missing frequency estimate")
        # Coarse peak 85..115 Hz, phase correction <= 1 Hz and fitted
        # slope correction < 0.6 Hz for count >= 100 and confidence >= .85.
        if not (83 <= hz <= 117 and 83 <= raw <= 117):
            yield f"estimate outside search range: {where}"
        if (reason == "out_of_band") != (history >= 50 and not 90 <= hz <= 110):
            yield f"contradictory band: {where}"
        # The printed value may round up to exactly 10 at the boundary.
        if (level < 0 or (reason == "low_prominence" and level > 10)
                or (reason not in ("low_prominence", "out_of_band") and level < 10)
                or (reason in ("stabilizing", "unstable", "ok") and confidence < .85)):
            yield f"contradictory peak quality: {where}"
        if reason not in ("ok", "stabilizing"):
            history, previous = 0, None
            continue
        if (reason == "ok") != (history >= 50):
            yield f"unexpected lock timing: {where}"
        if previous is not None and abs(hz - previous) > .1 + 1e-12:
            yield f"frequency jump without reset: {where}"
        previous = hz
        if reason == "ok":
            # PeakCheck first decides every five reports, through 25 s.
            # A short trend revokes clearance and starts a rolling 5 s
            # refill. Further trends may restart it on any report.
            if row["peak_pending"] == "1":
                if cleared:
                    cleared, refill_until = False, history + 50
                if refill_until is None and history >= 250:
                    yield f"peak timing past deadline: {where}"
            elif not cleared:
                if (refill_until is None and (history % 5 or history > 250)
                        or refill_until is not None and history < refill_until):
                    yield f"invalid peak timing: {where}"
                cleared = True


def check_shape(name, case, data):
    if (not isinstance(data, array) or len(data) != 16000 * case.get("seconds", 30)
            or data.typecode != "f" or data.itemsize != 4):
        raise ValueError(f"{name}: wrong sample count or format")


def check_input(name, case, data):
    """Compare the input on disk with the fixed recipe, including the actual noise sequence."""
    check_shape(name, case, data)
    if "snr_db" in case:
        rng = Random(case["seed"])
        noise = array("f", (2 * rng.random() - 1 for _ in range(len(data))))
        # RMS for a nominal uninterrupted 0.25 peak, including silence and dropouts.
        variance = sum(x*x for x in noise) / len(data)
        scale = math.sqrt(.25**2 / (2 * 10**(case["snr_db"] / 10) * variance))
    else:
        noise = None
    hz = case["hz"]
    angular = math.tau / 16000
    # Fixed tones use the nominal phase advance accumulated in binary64.
    # At 700 Hz n*delta alone drifts by up to 9.3e-7 rad from this convention.
    phase = 0.
    delta = math.tau * hz / 16000
    for n, value in enumerate(data):
        angle = phase
        phase += delta
        if n == case.get("invalid"):
            if not math.isnan(value):
                raise ValueError(f"{name}: missing bad sample at {n}")
            continue
        if "pulse" in case:
            expected = deadline_sample(case, n)
        else:
            if "slope" in case:
                angle = angular * (hz * n + case["slope"] * n * (n - 1) / 32000)
            if "jump_to" in case and n > 160000:
                angle = angular * (hz * 160000 + case["jump_to"] * (n - 160000))
            expected = .25 * math.sin(angle)
            if "second" in case:
                expected += .25 * case["ratio"] * math.sin(angular * case["second"] * n)
            if "stop" in case and 160000 <= n < 256000:
                expected = 0
            if noise is not None:
                expected += scale * noise[n]
        # Float32 rounding at creation/mixing plus accumulated phase roundoff.
        if not abs(value - expected) <= (0 if name == "silence" else 2e-7):
            raise ValueError(f"{name}: waveform or background mismatch at sample {n}")
