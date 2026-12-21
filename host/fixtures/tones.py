"""Synthetic inputs only. Times in seconds, frequencies in Hz, native float32."""
from array import array
from math import sin, tau, sqrt
from random import Random

RATE = 16000
BLOCK = 128
SECONDS = 30


def generate(case):
    rng = Random(case["seed"])
    phase = 0.0
    data = array("f")
    noise = array("f")
    for i in range(RATE * SECONDS):
        t = i / RATE
        hz = case["hz"] + case.get("slope", 0) * t
        if "jump_to" in case and t >= 10:
            hz = case["jump_to"]
        tone = 0.25 * sin(phase)
        phase += tau * hz / RATE
        if "second" in case:
            tone += 0.25 * case["ratio"] * sin(tau * case["second"] * t)
        if case.get("stop") and 10 <= t < 16:
            tone = 0
        data.append(tone)
        noise.append(rng.uniform(-1, 1))

    if "snr_db" in case:
        # Whole-record noise power relative to an uninterrupted 0.25 peak tone.
        scale = 0.25 / sqrt(2) * 10 ** (-case["snr_db"] / 20)
        scale /= sqrt(sum(x*x for x in noise) / len(noise))
        for i, x in enumerate(noise):
            data[i] += scale * x
    return data
