"""Paired, simulated Worker replays with a frozen calibration-only echo estimate."""
from collections import Counter

from . import bench, probe, resonance


EVENT_BLOCK = resonance.SCORE_START
EVENTS = ("none", "withdraw", "rival", "split", "shift", "gain", "disconnect")
LABELS = ("无", "撤走声源", "加入相差 0.4 Hz 的邻音", "分裂 ±0.0025 Hz", "主音突升 0.08 Hz",
          "声路增益降低 2%", "断开回声路径")
METHODS = ("baseline", "candidate")
COUNTEREXAMPLES = (
    (98349, 104, 9, 55, -2, 79, 1, 1730, 6000, 0),
    (91779, 149, 40, 41, -3, 195, 1, 170, 1500, 0),
)


def _trials(peak, matrix):
    for p in resonance._plans(peak, matrix):
        yield "steady", p + (700, 6000, 0)
    if matrix:
        # Independent cases where a supported prediction can lose lock.
        for plan in COUNTEREXAMPLES:
            yield "counterexample", plan
        # The standard 15 ms pure-tail baseline exits before the event.
        # Also challenge all three mixed-tail cases that both methods held.
        for offset in (-1, 0, 1):
            for event in range(1, len(EVENTS)):
                yield "matched", (99600, 37, 15, 30, offset, 61, 1, 700, 6000, event)
    for mhz in (93000, 99600) if matrix else (int(peak.replace(".", "")),):
        for delay in (37, 1557) if matrix else (37,):
            for event in range(1, len(EVENTS)):
                yield "disturbed", (mhz, delay, 15, 100, 0, 615, 1, 700, 6000, event)


def _event(row, block=EVENT_BLOCK):
    first = row["first_control_block"]
    if first is None or first > block:
        return "inactive", None
    if row["blocks"] <= block:
        return "early", None
    if row["stage"] == "held":
        return "still_active", None
    if row["reason"] in resonance.FAULTS and row["control_blocks"] == row["blocks"] - first:
        return "stopped", (row["blocks"] - block)*8
    return "interrupted", None


def _pair(group, plan, before, after, *, frozen=False, event_block=EVENT_BLOCK, events=EVENTS):
    # The C++ runner echoes every parameter, including the variant (checked
    # by _run). The fit and the pre-enable decision must be the same.
    if before[0] != (after[0] if frozen else "0") or after[0] not in ("0", "1") or before[-5:] != after[-5:]:
        raise ValueError
    installed = after[0] == "1"
    event = plan[-1]
    rows = [resonance._worker(plan[:7], reply[1:], disturbed=bool(event)) for reply in (before, after)]
    base, candidate = rows
    supported = base["decay"]["reason"] == "supported"
    if installed and not supported:
        raise ValueError
    started = bool(base["control_blocks"]) or base["reason"] in resonance.FAULTS
    if not installed and (base != candidate or (supported and started)):
        raise ValueError
    if base["first_control_block"] != candidate["first_control_block"]:
        raise ValueError
    result = dict(group=group, phase_mrad=plan[7], background_ppm=plan[8], event=events[event],
                  installed=installed)
    for key in ("hz", "delay_samples", "time_ms", "mix_percent", "detune_hz", "seed", "source_returns", "decay"):
        result[key] = base.pop(key)
        candidate.pop(key)
    for key, row in zip(METHODS, rows):
        if event:
            row["event_state"], row["after_event_ms"] = _event(row, event_block)
        result[key] = row
    return result


def compare(peak_hz=None, matrix=False):
    peak = None if matrix else bench.peak_label("93" if peak_hz is None else peak_hz)
    trials = list(_trials(peak, matrix))
    plans = [plan + (variant,) for _, plan in trials for variant in (0, 1)]
    replies = resonance._run("resonance", plans, reconstruct=True)
    try:
        rows = [_pair(group, plan, next(replies), next(replies)) for group, plan in trials]
    except bench.Refused:
        raise
    except (ValueError, IndexError, StopIteration, OverflowError):
        raise bench.Refused(resonance.INVALID) from None
    return dict(mode=bench.SIMULATED, real="EVIDENCE_MISSING", experiment="reconstruction",
                scope=probe.SCOPE + "仅在本次实验中替换预测回声，不改变设备。未运行整板授权与传输。",
                peak_hz=peak, rate_hz=16000, block_samples=128, event_block=EVENT_BLOCK,
                scoring="仅无扰动且连续控制覆盖静音复核后第 16 至 24 秒时计分。", cases=rows)


def _description(row):
    label = resonance.STAGES[row["stage"]]
    if row["attenuation_db"] is not None:
        return f"{label} {row['attenuation_db']:.2f} dB"
    return f"{label} {row['reason']}（{row['control_blocks']} 块）"


def _events(group, key):
    phases = Counter(r[key]["event_state"] for r in group)
    stops = [r[key]["after_event_ms"] for r in group if r[key]["event_state"] == "stopped"]
    pieces = []
    if stops:
        time = str(max(stops)) if min(stops) == max(stops) else f"{min(stops)}–{max(stops)}"
        pieces.append(f"{len(stops)} 次在 {time} ms 后退出")
    for state, label in (("early", "事前已退出"), ("inactive", "事发时未控制"),
                         ("still_active", "8 秒后仍控制"), ("interrupted", "控制不连续")):
        if phases[state]:
            pieces.append(f"{phases[state]} 次{label}")
    return "，".join(pieces)


def render(report):
    rows = report["cases"]
    steady = [r for r in rows if r["group"] == "steady"]
    target = report["peak_hz"] or "93 / 99.6"
    changes = Counter((r["baseline"]["stage"] == "held", r["candidate"]["stage"] == "held") for r in steady)
    gains, losses = changes[False, True], changes[True, False]
    both = changes[True, True]
    lines = [report["scope"], "",
             f"{target} Hz · 原预测 → 拟合预测 · {len(steady)} 条无扰动路径",
             f"保持至末尾 {both+losses} → {both+gains}，新增 {gains}，失去 {losses}。",
             f"{sum(r['installed'] for r in steady)} 条使用拟合回声。校准失败或证据不足时沿用原结果。",
             report["scoring"] + "衰减是模拟总功率比。"]
    if report["peak_hz"]:
        for r in steady:
            name = f"{r['time_ms']} ms 拖尾 {r['mix_percent']}%" if r["time_ms"] else "纯延迟"
            if not r["source_returns"]:
                name += "，未恢复"
            lines.append(f"{name}  {_description(r['baseline'])} → {_description(r['candidate'])}")
    else:
        for key, label in zip(METHODS, ("原预测", "拟合预测")):
            stages = Counter(r[key]["stage"] for r in steady)
            lines.append(label + "  " + "，".join(f"{s} {stages[k]}" for k, s in resonance.STAGES.items()))
        stopped = [r for r in steady if all(r[k]["stage"] == "stopped" for k in METHODS)]
        earlier = sum(r["candidate"]["blocks"] < r["baseline"]["blocks"] for r in stopped)
        lines.append(f"两种方法都中止的 {len(stopped)} 条中，拟合预测有 {earlier} 条更早中止。")
        lines.append("\n独立反例 · 不计入上述路径")
        for r in rows:
            if r["group"] == "counterexample":
                lines.append(f"{r['hz']} Hz  {_description(r['baseline'])} → {_description(r['candidate'])}")
    lines.append("\n复核后第 16 秒加入扰动 · 原预测 → 拟合预测")
    for category, caption in (("disturbed", "15 ms 纯拖尾"), ("matched", "99.6 Hz · 15 ms 拖尾占 30% · 三种失谐")):
        tests = [r for r in rows if r["group"] == category]
        if not tests:
            continue
        lines.append(caption)
        for event, label in zip(EVENTS[1:], LABELS[1:]):
            group = [r for r in tests if r["event"] == event]
            delays = [r["candidate"]["after_event_ms"] - r["baseline"]["after_event_ms"] for r in group
                      if all(r[k]["event_state"] == "stopped" for k in METHODS)]
            cost = f"（最多延后 {max(delays)} ms）" if delays and max(delays) > 0 else ""
            lines.append(f"{label}  {_events(group, 'baseline')} → {_events(group, 'candidate')}{cost}")
    lines.append("只统计软件退出并提出零命令的时间，不能推断扬声器实际停声时间。")
    if report["peak_hz"]:
        lines.append("拟合也可能提前失锁。可用 --reconstruct --matrix 查看反例。")
    lines.append("追加 --json 查看每条路径的退出原因、命令峰值与首次控制块。")
    return "\n".join(lines)
