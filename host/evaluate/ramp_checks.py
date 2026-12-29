"""Consistency checks for the host-only ramp comparison."""
import math
from typing import NamedTuple

from . import resonance as replay


BLOCK_SAMPLES = 128
WINDOW_BLOCKS = 10
MIN_EXCITATION = 1.e-6
PROJECTION_ALLOWANCE = 1 + 1.e-8
RAMP_BLOCKS = 2 * replay.BLOCKS_PER_SECOND
SLEW = .01
REPORTS = tuple(k for k in range(replay.EARLIEST_ENABLE_END, replay.END+1) if replay._control_report(k))


def _commands(side, changes):
    # The host reports transitions between nonzero output and silence.
    # Keep this private to the replay parser, with one byte per block.
    first, end = side["first_control_block"], side["blocks"]
    active = bytearray(end)
    if first is None:
        if changes:
            raise ValueError
        return active
    edges = [first, *map(int, changes), end]
    for i, (start, stop) in enumerate(zip(edges, edges[1:])):
        if not start < stop <= end or not replay._control_report(start):
            raise ValueError
        if i % 2 == 0:
            active[start:stop] = b"\x01" * (stop-start)
    if sum(active) != side["control_blocks"]:
        raise ValueError
    return active


def _bounds(sides, active, split, enabled, drives):
    """Largest possible levels under slew, silence and a shared prefix."""
    first = sides[0]["first_control_block"]
    last_block = max(map(len, active))
    reports = [k for k in REPORTS if first <= k < last_block]
    for i, side in enumerate(sides):
        if side["peak_command"] > sides[1-i]["peak_command"] and not any(active[i][split:]):
            raise ValueError
    levels = []
    for side, state, drive in zip(sides, active, drives):
        # Each proposal changes by at most SLEW. A later return to
        # zero bounds the preceding commands too. A fault just ends the run.
        v = [side["peak_command"] if state[k] else 0. for k in reports if k < len(state)]
        if drive:
            for i, k in enumerate(reports[:len(v)]):
                if k in drive.commands:
                    v[i] = min(v[i], abs(drive.commands[k]))
        for i in range(len(v)-2, -1, -1):
            v[i] = min(v[i], v[i+1]+SLEW)
        levels.append(v)
    # Each trace constrains its own run. Intersect only the common
    # reports, then verify the observed magnitudes against that result
    # even when the other run stopped before it could return a trace.
    for i, (x, y) in enumerate(zip(*levels)):
        if reports[i] >= split:
            break
        levels[0][i] = levels[1][i] = min(x, y)
    for side, v, drive in zip(sides, levels, drives):
        # The initial report may be partial. The timed ramp cannot
        # advance faster than 0.25 in 250 blocks.
        last = 0.
        for i, value in enumerate(v):
            last = v[i] = min(value, last+SLEW, .25*(reports[i]-enabled)/RAMP_BLOCKS)
            k = reports[i]
            if drive and k in drive.commands and abs(drive.commands[k]) > v[i] + 1.e-10:
                raise ValueError
        if side["peak_command"] > max(v) + 1.e-10:
            raise ValueError


class _Drive(NamedTuple):
    hz: float
    gain: float
    excitation: float
    commands: dict
    windows: tuple


def _projection_energy(hz, enabled, segments):
    """Exact real sinusoid fit per window from the piecewise constant IQ prediction."""
    omega = 2*math.pi*hz / (replay.BLOCKS_PER_SECOND*BLOCK_SAMPLES)
    origin = (enabled-replay.VERIFICATION_END)*BLOCK_SAMPLES
    size = WINDOW_BLOCKS*BLOCK_SAMPLES
    finish = RAMP_BLOCKS*BLOCK_SAMPLES

    def image(start, n):
        # Sum of exp(-2j*theta) on this particular contiguous span.
        phase = -omega*(2*(origin+start) + n-1)
        return complex(math.cos(phase), math.sin(phase)) * (math.sin(n*omega)/math.sin(omega))

    # Twice the complex inner product of the real prediction with the carrier.
    sums = [0j] * (finish//size)
    for (start, value), (stop, _) in zip(segments, segments[1:] + [(finish, 0j)]):
        while start < stop:
            index = start//size
            length = min(stop, (index+1)*size) - start
            sums[index] += length*value + image(start, length)*value.conjugate()
            start += length
    energy = []
    for i, total in enumerate(sums):
        mirror = image(i*size, size)
        fit = (size*total - mirror*total.conjugate()) / (size**2 - abs(mirror)**2)
        energy.append(abs(fit)**2)
    return tuple(energy)


def _drive(row, fields, active):
    """Check evidence for decisions that require non-negligible excitation."""
    enabled, delay = row["enable_block"], row["delay_samples"]
    f, scale, power = fields[0].split(",")
    hz = replay._number(f, 90, 110)
    gain = replay._number(scale, .2, 4)
    excitation = float(power)
    if (abs(hz-row["hz"]) > .05 + 110*math.ulp(1.) or
            not math.isfinite(excitation) or excitation <= MIN_EXCITATION):
        raise ValueError
    segments, changes = [], {}
    previous = 0j
    for item in fields[1:]:
        offset, real, imag = item.split(",")
        start, value = int(offset), complex(float(real), float(imag))
        block, extra = divmod(start-delay, BLOCK_SAMPLES)
        if (block <= 0 or extra or start >= RAMP_BLOCKS*BLOCK_SAMPLES or
                not replay._control_report(enabled+block) or segments and start <= segments[-1][0] or
                not math.isfinite(abs(value)) or value == previous or abs(value-previous) > gain*SLEW+1.e-10):
            raise ValueError
        segments.append((start, value))
        changes[enabled+block] = value/gain
        previous = value

    # Undo the delay and gain. A fixed phase rotation does not change
    # command magnitudes, slew or transitions to and from silence.
    commands = {}
    command = 0j
    for k in REPORTS:
        if k <= enabled:
            continue
        if (k-enabled)*BLOCK_SAMPLES + delay >= RAMP_BLOCKS*BLOCK_SAMPLES:
            break
        command = changes.get(k, command)
        if bool(command) != bool(active[k]):
            raise ValueError
        commands[k] = command
    # |x| <= |p|. Allow for roundoff between the sample-by-sample C++
    # oscillator and the closed form, never for missing excitation.
    windows = _projection_energy(hz, enabled, segments)
    available = sum(windows)
    if available <= MIN_EXCITATION or excitation > available*PROJECTION_ALLOWANCE:
        raise ValueError
    return _Drive(hz, gain, excitation, commands, windows)


def _stop(side, enabled):
    end, reason = side["blocks"], side["reason"]
    first = side["first_control_block"]
    report = replay._control_report(end)
    # Worker resets the raw 100 ms energy clock at enable and can
    # stop before Control ingests that block, even at fit completion.
    if reason == "amplification":
        elapsed = end-enabled
        periods = 10*elapsed//replay.BLOCKS_PER_SECOND
        raw = periods >= 2 and periods > 10*(elapsed-1)//replay.BLOCKS_PER_SECOND
        projected = report and first and end-first >= 2*replay.BLOCKS_PER_SECOND//10
        if not raw and not projected:
            raise ValueError
        return not projected
    # Control seeds both references on the first accepted report.
    # A mismatch needs a prior report, even if the first one was partial.
    if reason == "mismatch" and not any(enabled < k < end for k in REPORTS):
        raise ValueError
    if reason == "source_lost" and not report and (not first or end < first+2):
        raise ValueError
    if reason == "lost_lock" and not first and not report:
        raise ValueError
    return False


def _score(row, side):
    score = side["attenuation_db"]
    if score is None:
        return
    # A held run never clips. Bound the uncorrected RMS from below
    # using the finite cosine sum and the largest possible noise/rounding.
    count = (replay.END - replay.SCORE_START)*BLOCK_SAMPLES
    amplitude = .12 if row["source_returns"] else .003
    noise = row["background_ppm"]/1.e6 if row["source_returns"] else .006
    if row["background"] == "ar_095":
        noise *= math.sqrt(1-.95**2)/(1-.95)
    floor = amplitude*math.sqrt(.5-29/(2*count)) - noise - 1/65536
    if floor <= 0:
        return
    ratio = 10**(-score/20)
    # The direct path has unit magnitude. Bound the modal part by
    # the absolute sum of its impulse response, including probe history.
    echo = side["peak_command"]
    if row["time_ms"]:
        rate = replay.BLOCKS_PER_SECOND*BLOCK_SAMPLES
        radius = math.exp(-1000/(rate*row["time_ms"]))
        angle = 2*math.pi*row["detune_hz"]/rate
        gain = math.hypot(1-radius*math.cos(angle), radius*math.sin(angle))/(1-radius)
        elapsed = (replay.SCORE_START-replay.VERIFICATION_END)*BLOCK_SAMPLES-row["delay_samples"]
        tail = gain*(echo + .25*radius**elapsed)
        echo += (tail-echo)*row["mix_percent"]/100
    # Reverse triangle inequality, allowing for both PCM16 roundings.
    if floor*ratio > 1 or floor*abs(1-ratio) > echo + 1/32768 + 1.e-10:
        raise ValueError


def validate(row, changes, fields):
    requires = row["decision"] in ("adjusted", "out_of_range", "inconclusive", "trend")
    if requires != bool(fields):
        raise ValueError
    sides = row["baseline"], row["candidate"]
    a, b = (_commands(side, edges) for side, edges in zip(sides, changes))
    enabled = row["enable_block"]
    if not enabled:
        if (row["installed"] or a != b or sides[0] != sides[1] or
                any(s["control_blocks"] or s["reason"] in replay.FAULTS for s in sides)):
            raise ValueError
        return (a, b), None

    end, last = min(len(a), len(b)), max(len(a), len(b))
    first = sides[0]["first_control_block"]
    reason = row["decision"]
    finish = enabled + RAMP_BLOCKS
    if (not replay.EARLIEST_ENABLE_END - 1 <= enabled < end or (first and enabled >= first)
            or row["installed"] != (row["decay"]["reason"] == "supported")):
        raise ValueError
    raw_only = [_stop(side, enabled) for side in sides]
    for side in sides:
        _score(row, side)
    if reason == "incomplete":
        if end > finish or end == finish and sides[0]["reason"] != "amplification":
            raise ValueError
    elif reason not in ("inactive", "unstable"):
        if end < finish or end == finish and any(raw_only):
            raise ValueError

    delay = row["delay_samples"]
    # The correction needs at least one nonzero delayed sample before
    # either exit. A report can react only on the following block.
    start = a.find(b"\x01", finish - (delay + BLOCK_SAMPLES - 1)//BLOCK_SAMPLES)
    effect = max(finish, start + delay//BLOCK_SAMPLES)
    split = last
    if row["gain_step"] and start >= 0 and effect < end:
        split = next((k for k in REPORTS if k > effect), last)
        common = min(split, end)
        if a[:common] != b[:common]:
            raise ValueError
        # Both amplification checks use the microphone, which cannot
        # respond until a different command reaches the simulated plant.
        limit = end-delay//BLOCK_SAMPLES
        if not any(a[split:limit]) and not any(b[split:limit]):
            for side, raw in zip(sides, raw_only):
                if side["blocks"] == end and side["reason"] == "amplification":
                    if end != last or raw and any(s["reason"] != "amplification" for s in sides):
                        raise ValueError
    elif a != b or sides[0] != sides[1]:
        raise ValueError
    drive = _drive(row, fields, a) if requires else None
    if first:
        _bounds(sides, (a, b), split, enabled, (drive, drive))
    return (a, b), drive


def _shared_energy(drive, peer, decision, common):
    # Already completed windows have identical x. Only later windows,
    # including any straddling the event, can add to the difference.
    # A weak fit also completed all windows and has a known upper bound.
    if not drive or (not peer and decision != "weak_drive"):
        return
    ceiling = peer.excitation if peer else MIN_EXCITATION
    remaining = sum(drive.windows[common:])
    if drive.excitation > ceiling + remaining*PROJECTION_ALLOWANCE:
        raise ValueError


def check_scenarios(records):
    # Same generated path, seed, return and background. Only the event
    # and its start time vary. Compare every shared prefix, in either order.
    groups = {}
    calibrations = {}
    gains = {}
    for trial, row, active, fit, drive in records:
        _, plan, _, colored = trial
        # Return, disturbance and colored background all begin after
        # calibration. All calibration failures have the same empty fit.
        key = plan[:6], plan[7]
        base = row["baseline"]
        failure = (base["blocks"], base["reason"]) if base["stage"] == "rejected" else None
        if drive and gains.setdefault(key, drive.gain) != drive.gain:
            raise ValueError
        result = fit, failure
        if calibrations.setdefault(key, result) != result:
            raise ValueError
        group = groups.setdefault((plan[:-1], colored), [])
        for other, states, previous in group:
            event = min(r["event_block"] or replay.END for r in (row, other))
            enabled = row["enable_block"]
            if min(enabled or replay.END+1, other["enable_block"] or replay.END+1) <= event:
                if enabled != other["enable_block"] or row["installed"] != other["installed"]:
                    raise ValueError
                if drive and previous and (drive.hz != previous.hz or any(
                        command != previous.commands.get(k)
                        for k, command in drive.commands.items() if k <= event)):
                    raise ValueError
                common = (event - enabled) // WINDOW_BLOCKS
                _shared_energy(drive, previous, other["decision"], common)
                _shared_energy(previous, drive, row["decision"], common)
                # RampEcho.begin uses only the preceding listening blocks,
                # even when the first disturbed block also enables control.
                if (enabled + RAMP_BLOCKS <= event or
                        min(row["baseline"]["blocks"], other["baseline"]["blocks"]) <= event or
                        "unstable" in (row["decision"], other["decision"])):
                    if ((row["decision"], row["gain_step"]) != (other["decision"], other["gain_step"])
                            or drive != previous):
                        raise ValueError
            for method, a, b in zip(("baseline", "candidate"), active, states):
                x, y = row[method], other[method]
                # Command in the event block was proposed one block earlier.
                if a[:event+1] != b[:event+1]:
                    raise ValueError
                if min(len(a), len(b)) <= event:
                    if any(x[k] != y[k] for k in ("blocks", "reason", "peak_command", "control_blocks")):
                        raise ValueError
                elif x["first_control_block"] and x["first_control_block"] <= event:
                    _bounds((x, y), (a, b), event+1, enabled, (drive, previous))
        group.append((row, active, drive))
