"""Single, bounded change to the frozen prediction in a host-only replay."""
from collections import Counter

from . import bench, probe, reconstruction as paired, resonance as replay


EVENTS = paired.EVENTS + ("fade", "rise")
LABELS = paired.LABELS + ("主音缓降 0.5%", "主音缓升 0.5%")
# The replay listens for at least 750 blocks before enabling. Only the
# standalone estimator can lack the required 500 blocks ("short_history").
DECISIONS = {
    "inactive": "未使用拟合回声", "unstable": "监听幅值波动偏大",
    "incomplete": "渐入观察未完成", "weak_drive": "回声证据过弱", "out_of_range": "估计超限",
    "inconclusive": "改善证据不足", "adjusted": "已校正",
}
SETTLED = {"weak_drive", "out_of_range", "inconclusive", "adjusted"}
RAMP_BLOCKS = 2 * replay.BLOCKS_PER_SECOND
BLOCK_SAMPLES = 128


def _trials(peak, matrix):
    # Group, original replay input, event time after verification, correlated background.
    for p in replay._plans(peak, matrix):
        yield "steady", p + (700, 6000, 0), 16, 0
    if matrix:
        for p in paired.COUNTEREXAMPLES:
            yield "previous", p, 16, 0
        for p in ((91779, 149, 175, 24, 3, 3147, 1, 170, 1500, 0),
                  (92217, 653, 118, 28, 2, 219647, 1, 1560, 10700, 0),
                  (98524, 1342, 169, 8, 2, 481427602, 1, -770, 2000, 0)):
            yield "regression", p, 16, 0
        yield "colored", (100314, 1124, 75, 43, 3, 14770865, 1, -2057, 2000, 0), 16, 1
        # Under a real fade, the path recovered by the steady trial can lose lock.
        yield "ambiguity", paired.COUNTEREXAMPLES[1][:-1] + (7,), 7, 0
    for hz in (93000, 99600) if matrix else (int(peak.replace(".", "")),):
        for ms, seed in ((150, 1), (300, 615)):
            p = (hz, 37, ms, 30, -1, seed, 1, 700, 6000)
            if not matrix:  # already present in the 444-case grid
                yield "steady", p + (0,), 16, 0
            for event in range(1, 7):
                yield "late", p + (event,), 16, 0
            if ms == 150:
                for event in (1, 3, 6, 7, 8):
                    yield "startup", p + (event,), 8, 0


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


def _check_commands(row, changes, finish, fraction):
    base, candidate = row["baseline"], row["candidate"]
    a, b = (_commands(side, edges) for side, edges in zip((base, candidate), changes))
    delay = row["delay_samples"]
    # Find the first applied block whose nonzero delayed samples can
    # reach the correction. A partial block still counts.
    start = a.find(b"\x01", finish - (delay + BLOCK_SAMPLES - 1)//BLOCK_SAMPLES)
    effect = max(finish, start + delay//BLOCK_SAMPLES)
    end = min(len(a), len(b))
    if not fraction or start < 0 or effect >= end:
        if a != b or base != candidate:
            raise ValueError
        return
    # Identical commands until a report can react to that sample.
    # A fault can still stop either replay during that interval.
    last = max(len(a), len(b))
    split = next((k for k in range(effect+1, last) if replay._control_report(k)), last)
    common = min(split, end)
    if a[:common] != b[:common]:
        raise ValueError
    if (base["peak_command"] > candidate["peak_command"] and not any(a[split:])
            or candidate["peak_command"] > base["peak_command"] and not any(b[split:])):
        raise ValueError


def _pair(trial, before, after):
    group, plan, second, colored = trial
    block = replay.VERIFICATION_END + second * replay.BLOCKS_PER_SECOND
    # The first control block can be followed by stop/resume block numbers.
    changes, replies = [], []
    for reply in (before, after):
        first, *edges = reply[6].split(",")
        changes.append(edges)
        replies.append(reply[:1] + reply[4:6] + [first] + reply[7:])
    row = paired._pair(group, plan, *replies, frozen=True, event_block=block, events=EVENTS)
    base, candidate = row["baseline"], row["candidate"]
    enabled = int(after[1])
    reason = after[2]
    fraction = replay._number(after[3], -.004, .004)
    if (before[1] != after[1] or before[2] != "inactive" or float(before[3]) != 0
            or reason not in DECISIONS or (reason == "adjusted") != bool(fraction)):
        raise ValueError
    if row["installed"] != (reason != "inactive"):
        raise ValueError
    # The sample completing the fit still uses the frozen path.
    finish = enabled + RAMP_BLOCKS
    if enabled:
        first = base["first_control_block"]
        end = min(base["blocks"], candidate["blocks"])
        if (not replay.EARLIEST_ENABLE_END - 1 <= enabled < end or (first and enabled >= first)
                or row["installed"] != (row["decay"]["reason"] == "supported")):
            raise ValueError
        # A complete observation can still contain zero delayed commands.
        # The first arrival must be strictly inside the half-open window.
        if reason in SETTLED and reason != "weak_drive":
            if first is None or first * BLOCK_SAMPLES + row["delay_samples"] >= finish * BLOCK_SAMPLES:
                raise ValueError
        if reason in SETTLED and end < finish or reason == "incomplete" and end >= finish:
            raise ValueError
    elif row["installed"] or base["control_blocks"] or base["reason"] in replay.FAULTS:
        raise ValueError
    _check_commands(row, changes, finish, fraction)
    return dict(row, enable_block=enabled or None, event_block=block if plan[-1] else None,
                background="ar_095" if colored else "uniform", decision=reason, gain_step=fraction)


def compare(peak_hz=None, matrix=False):
    peak = None if matrix else bench.peak_label("93" if peak_hz is None else peak_hz)
    trials = list(_trials(peak, matrix))
    plans = [p + (method, second, colored) for _, p, second, colored in trials for method in (2, 3)]
    replies = replay._run("resonance", plans, reconstruct=True)
    try:
        rows = [_pair(t, next(replies), next(replies)) for t in trials]
    except bench.Refused:
        raise
    except (ValueError, IndexError, StopIteration, OverflowError):
        raise bench.Refused(replay.INVALID) from None
    return dict(mode=bench.SIMULATED, real="EVIDENCE_MISSING", experiment="ramp_check",
                scope=probe.SCOPE + "仅比较冻结预测和渐入后一次校正，不改变设备、授权或控制参数。",
                peak_hz=peak, rate_hz=16000, block_samples=BLOCK_SAMPLES, ramp_blocks=RAMP_BLOCKS,
                scoring="仅无扰动且连续覆盖复核后第 16 至 24 秒的路径计模拟总功率衰减。",
                cases=rows)


def _decision(row):
    if row["decision"] == "adjusted":
        return f"校正 {row['gain_step']:+.4%}"
    return DECISIONS[row["decision"]]


def _status(side):
    label = replay.STAGES[side["stage"]]
    if side["stage"] == "held":
        return f"{label}，未覆盖计分窗" if side["attenuation_db"] is None else paired._description(side)
    return f"{label}（{replay.REASONS[side['reason']]}，控制 {side['control_blocks']} 块）"


def _exit(side, seconds):
    if side["event_state"] == "stopped":
        return f"{side['after_event_ms']} ms 后退出"
    return {"early": "事前已退出", "inactive": "事发时未控制",
            "still_active": f"{seconds} 秒后仍控制", "interrupted": "控制不连续"}[side["event_state"]]


def _result(row):
    name = f"{row['time_ms']} ms 拖尾 {row['mix_percent']}%" if row["time_ms"] else "纯延迟"
    if row["detune_hz"]:
        name += f"（失谐 {row['detune_hz']:+d} Hz）"
    if not row["source_returns"]:
        name += "，未恢复"
    result = " → ".join(_status(row[k]) for k in paired.METHODS)
    return f"{row['hz']} Hz · {name}  {result} · {_decision(row)}"


def render(report):
    rows = report["cases"]
    steady = [r for r in rows if r["group"] == "steady"]
    changes = Counter((r["baseline"]["stage"] == "held", r["candidate"]["stage"] == "held") for r in steady)
    gains, losses, both = changes[False, True], changes[True, False], changes[True, True]
    decisions = Counter(r["decision"] for r in steady)
    earlier = sum(r["candidate"]["blocks"] < r["baseline"]["blocks"] for r in steady
                  if all(r[k]["stage"] == "stopped" for k in paired.METHODS))
    target = report["peak_hz"] or "93 / 99.6"
    lines = [report["scope"], "", f"{target} Hz · 冻结预测 → 渐入校正 · {len(steady)} 条无扰动路径",
             f"保持至末尾 {both+losses} → {both+gains}，新增 {gains}，失去 {losses}。双方都中止时有 {earlier} 条更早退出。",
             "，".join(f"{label} {decisions[k]}" for k, label in DECISIONS.items() if decisions[k]),
             "只在启用后头两秒估计一次。校正比例相对已延迟的校准预测，上限 ±0.4%。",
             report["scoring"]]
    if report["peak_hz"]:
        lines.extend(map(_result, steady))
    else:
        for group, title in (("previous", "原拟合的反例"), ("regression", "校正导致提前失锁"),
                             ("colored", "相关背景下保留冻结预测")):
            lines.append(f"\n{title} · 不计入上述路径")
            lines.extend(_result(r) for r in rows if r["group"] == group)
    lines.append("\n声源缓变也可能被当成回声误差。以下扰动不计衰减。")
    last = None
    for r in rows:
        if r["event_block"] is None:
            continue
        at = (r["event_block"] - replay.VERIFICATION_END) // replay.BLOCKS_PER_SECOND
        heading = (at, r["hz"], r["time_ms"])
        if heading != last:
            lines.append(f"\n复核后第 {at} 秒 · {r['hz']} Hz · {r['time_ms']} ms 拖尾 · 冻结预测 → 渐入校正")
            last = heading
        label = LABELS[EVENTS.index(r["event"])]
        outcome = " → ".join(_exit(r[k], 24-at) for k in paired.METHODS)
        if all(r[k]["event_state"] == "stopped" for k in paired.METHODS):
            delay = r["candidate"]["after_event_ms"] - r["baseline"]["after_event_ms"]
            if delay > 0:
                outcome += f"（延后 {delay} ms）"
        lines.append(f"{label}  {outcome} · {_decision(r)}")
    lines.append("保持更久也可能意味着更晚退出。这里只看软件提出零命令的时间，不能推断实际停声。")
    if report["peak_hz"]:
        lines.append("用 --ramp-check --matrix 查看校正使原本保持的路径提前失锁的反例。")
    lines.append("追加 --json 查看逐条结果、启用块、扰动块与校正比例。")
    return "\n".join(lines)
