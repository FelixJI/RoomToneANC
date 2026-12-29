"""Windowed-sinc conversion of 44.1/48 kHz host clips to the tracker rate."""
from array import array
from math import gcd, pi, sin, tau
from operator import mul

from host.fixtures.tones import RATE
from .bench import Refused

SOURCE_RATES = (44100, 48000)
CUTOFF = 7000
BETA = 18


def context_frames(rate):
    """Real input frames outside the requested half-open interval."""
    if rate == RATE:
        return 0, 0
    radius = 3 * rate // 1000
    # The last output center is rate/RATE source frames before the end.
    return radius, radius - (rate - 1) // RATE


def _kaiser(x):
    if abs(x) > 1:
        return 0
    # I0(z) = sum((z²/4)^k / k!²). The constant denominator cancels
    # when each phase is normalized. Here 0 <= z <= 18.
    factor = (BETA/2)**2 * (1 - x*x)
    total = term = 1.0
    k = 0
    while term > 1e-16 * total:
        k += 1
        term *= factor / (k*k)
        total += term
    return total


def _kernel(rate, radius, phase):
    taps = []
    for j in range(-radius, radius + 1):
        x = j - phase
        lowpass = 2*CUTOFF/rate if x == 0 else sin(tau*CUTOFF*x/rate)/(pi*x)
        taps.append(lowpass * _kaiser(x / radius))
    scale = sum(taps)
    return [v / scale for v in taps]


def convert(samples, rate):
    """Input includes exactly the two margins returned by context_frames."""
    radius, after = context_frames(rate)
    count = len(samples) - radius - after
    unit = gcd(RATE, rate)
    step, phases = rate // unit, RATE // unit
    kernels = [_kernel(rate, radius, i / phases) for i in range(phases)]
    output = array("f")
    for i in range(count * RATE // rate):
        # Integer timing avoids drift. Offset zero already includes the left margin.
        offset, phase = divmod(i * step, phases)
        taps = kernels[phase]
        output.append(sum(map(mul, taps, samples[offset:offset+len(taps)])))
    if any(not -1 < v < 1 for v in output):
        raise Refused("低通转换后触及或超出满量程，整段不作判断，请另选片段")
    return output
