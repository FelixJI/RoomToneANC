"""Consistency checks for the host-only ramp comparison."""
import math

from . import resonance as replay


BLOCK_SAMPLES = 128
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


def _bounds(sides, active, split, enabled):
    """Largest possible levels under slew, silence and a shared prefix."""
    first = sides[0]["first_control_block"]
    last_block = max(map(len, active))
    reports = [k for k in REPORTS if first <= k < last_block]
    for i, side in enumerate(sides):
        if side["peak_command"] > sides[1-i]["peak_command"] and not any(active[i][split:]):
            raise ValueError
    levels = []
    for side, state in zip(sides, active):
        # Each proposal changes by at most SLEW. A later return to
        # zero bounds the preceding commands too. A fault just ends the run.
        v = [side["peak_command"] if state[k] else 0. for k in reports if k < len(state)]
        for i in range(len(v)-2, -1, -1):
            v[i] = min(v[i], v[i+1]+SLEW)
        levels.append(v)
    for i, (x, y) in enumerate(zip(*levels)):
        if reports[i] >= split:
            break
        levels[0][i] = levels[1][i] = min(x, y)
    for side, v in zip(sides, levels):
        # The initial report may be partial. The timed ramp cannot
        # advance faster than 0.25 in 250 blocks.
        last = 0.
        for i, value in enumerate(v):
            last = v[i] = min(value, last+SLEW, .25*(reports[i]-enabled)/RAMP_BLOCKS)
        if side["peak_command"] > max(v) + 1.e-10:
            raise ValueError
    return list(zip(reports, levels[0]))


def _drive_bound(updates, enabled, delay):
    # One fixed complex command per report. On n contiguous samples
    # the real carrier's Gram eigenvalues lie in (n +/- image)/2,
    # with image <= min(n, 1/sin(2*pi*f/16000)) <= min(n, 29).
    # Project each delayed segment into its 80 ms fit window. Bound
    # both its contribution to the normal equations and its energy.
    window = 10*BLOCK_SAMPLES
    sums = [0.] * (RAMP_BLOCKS//10)
    energy = [0.] * len(sums)
    finish = RAMP_BLOCKS*BLOCK_SAMPLES
    for i, (k, level) in enumerate(updates):
        start = (k-enabled)*BLOCK_SAMPLES + delay
        if start >= finish:
            break
        stop = finish
        if i+1 < len(updates):
            stop = min(stop, (updates[i+1][0]-enabled)*BLOCK_SAMPLES + delay)
        peak = 4*level  # maximum calibration gain
        while start < stop:
            index = start//window
            length = min(stop, (index+1)*window) - start
            weight = (length + min(length, 29)) / (window-29)
            sums[index] += weight*peak
            energy[index] += weight*peak**2
            start += length
    # A short fragment can have appreciable energy but little effect
    # on the fit. A long, quiet drive is also bounded by its total energy.
    return sum(min(s*s, e) for s, e in zip(sums, energy))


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


def validate(row, changes):
    sides = row["baseline"], row["candidate"]
    a, b = (_commands(side, edges) for side, edges in zip(sides, changes))
    enabled = row["enable_block"]
    if not enabled:
        if (row["installed"] or a != b or sides[0] != sides[1] or
                any(s["control_blocks"] or s["reason"] in replay.FAULTS for s in sides)):
            raise ValueError
        return a, b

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
    updates = _bounds(sides, (a, b), split, enabled) if first else []
    if reason in ("adjusted", "out_of_range", "inconclusive", "trend"):
        if _drive_bound(updates, enabled, delay) <= 1.e-6:
            raise ValueError
    return a, b


def check_scenarios(records):
    # Same generated path, seed, return and background. Only the event
    # and its start time vary. Compare every shared prefix, in either order.
    groups = {}
    calibrations = {}
    for trial, row, active, fit in records:
        _, plan, _, colored = trial
        # Return, disturbance and colored background all begin after
        # calibration. All calibration failures have the same empty fit.
        key = plan[:6], plan[7]
        base = row["baseline"]
        failure = (base["blocks"], base["reason"]) if base["stage"] == "rejected" else None
        result = fit, failure
        if calibrations.setdefault(key, result) != result:
            raise ValueError
        group = groups.setdefault((plan[:-1], colored), [])
        for other, states in group:
            event = min(r["event_block"] or replay.END for r in (row, other))
            enabled = row["enable_block"]
            if min(enabled or replay.END+1, other["enable_block"] or replay.END+1) <= event:
                if enabled != other["enable_block"] or row["installed"] != other["installed"]:
                    raise ValueError
                # RampEcho.begin uses only the preceding listening blocks,
                # even when the first disturbed block also enables control.
                if (enabled + RAMP_BLOCKS <= event or
                        min(row["baseline"]["blocks"], other["baseline"]["blocks"]) <= event or
                        "unstable" in (row["decision"], other["decision"])):
                    if (row["decision"], row["gain_step"]) != (other["decision"], other["gain_step"]):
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
                    _bounds((x, y), (a, b), event+1, enabled)
        group.append((row, active))
