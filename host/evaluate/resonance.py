"""A synthetic, device-free comparison. No input files or calibration exports."""
import math
import subprocess
from collections import Counter

from host.plant.build import run_cpp
from . import bench, probe


INVALID = "声路回放结果缺失或矛盾，整批不可用"
STAGES = {"rejected": "校准拒绝", "idle": "未启动", "stopped": "运行中止", "held": "保持至末尾"}
FIT = {"incomplete": "缺完整探测段", "weak": "响应偏弱或背景强", "inconclusive": "未明显优于纯延迟",
       "boundary": "估计接近搜索边界", "mismatch": "残差与单一拖尾不符", "supported": "支持单一拖尾"}
FAULTS = {"lost_lock", "source_lost", "frequency", "mismatch", "amplification"}
REASONS = {**probe.REASONS, "lost_lock": "失去单峰锁定", "frequency": "频差超限",
           "source_lost": "目标信号消失", "mismatch": "响应失配", "amplification": "检测到增噪",
           "not_started": "未产生控制命令", "interrupted": "控制命令不连续"}
VERIFICATION_END = 289
BLOCKS_PER_SECOND = 125
# The fresh tracker needs a full second for its first qualified report.
# Then 625 more blocks and the enable ticket. A fault can end the
# replay before the first nonzero command.
EARLIEST_ENABLE_END = VERIFICATION_END + BLOCKS_PER_SECOND + 5*BLOCKS_PER_SECOND + 1
SCORE_START = VERIFICATION_END + 16*BLOCKS_PER_SECOND
END = VERIFICATION_END + 24*BLOCKS_PER_SECOND
EVENT = 30 * 16000
REFERENCE = {
    "direct": "纯延迟，参数匹配", "gain_low": "增益低估 2%", "gain_high": "增益高估 2%",
    "early": "延迟少算 2 ms", "late": "延迟多算 2 ms", "block": "延迟偏差 8 ms",
    "omitted": "忽略 100 ms 拖尾", "short": "拖尾估为 75 ms",
    "matched": "拖尾估为 100 ms", "long": "拖尾估为 125 ms",
}


def _plans(peak, matrix):
    if not matrix:
        for ms, mix, returns in [(0, 0, 1), (0, 0, 0), (15, 100, 1), (100, 30, 1), (100, 100, 1)]:
            yield (int(peak.replace(".", "")), 37, ms, mix, 0, 615, returns)
        return
    for hz in (93000, 99600):
        for delay in (37, 1557):
            for seed in (1, 61, 615):
                yield (hz, delay, 0, 0, 0, seed, 1)
                for ms in (15, 35, 50, 100, 150, 300):
                    for mix in (30, 100):
                        for offset in (0, 1, -1):
                            yield (hz, delay, ms, mix, offset, seed, 1)


def _references():
    for hz in (93000, 99600):
        for delay in (37, 1557):
            for name, (actual, assumed, gain, error) in {
                "direct": (0, 0, 100, 0), "gain_low": (0, 0, 98, 0), "gain_high": (0, 0, 102, 0),
                "early": (0, 0, 100, -32), "late": (0, 0, 100, 32),
                "block": (0, 0, 100, 128 if delay == 37 else -128),
                "omitted": (100, 0, 100, 0), "short": (100, 75, 100, 0),
                "matched": (100, 100, 100, 0), "long": (100, 125, 100, 0),
            }.items():
                for drift, rival in [(0, 0), (40, 0), (-40, 0), (0, 1)]:
                    yield name, (hz, delay, actual, assumed, gain, error, drift, rival)


def _number(field, lo, hi):
    value = float(field)
    if not lo <= value <= hi:
        raise ValueError
    return value


def _run(main, plans, *, reconstruct=False):
    requests = [" ".join(map(str, plan)) for plan in plans]
    try:
        options = {"reconstruct": True} if reconstruct else {}
        lines = run_cpp(f"host/plant/{main}.cpp", "\n".join(requests) + "\n", **options).splitlines()
    except (OSError, subprocess.SubprocessError, UnicodeError):
        raise bench.Refused("无法编译或执行回放，请核对 C++17 工具链和临时目录权限") from None
    if len(lines) != len(requests):
        raise bench.Refused(INVALID)
    for request, line in zip(requests, lines):
        if not line.startswith(request + " "):
            raise bench.Refused(INVALID)
        yield line[len(request):].split()


def _control_report(blocks):
    # Count from the start of listening. A 100 ms report boundary is in
    # the last processed block only if the count advanced in that block.
    elapsed = blocks - VERIFICATION_END
    return (blocks >= EARLIEST_ENABLE_END and
            10*elapsed // BLOCKS_PER_SECOND > 10*(elapsed-1) // BLOCKS_PER_SECOND)


def _worker(plan, data, *, disturbed=False):
    hz, delay, ms, mix, offset, seed, returns = plan
    reason, blocks, first, count, peak, score, fit, time, detune, train, check = data
    blocks, first, count = map(int, (blocks, first, count))
    peak = _number(peak, 0, .25000001)
    if not 0 < blocks <= END or not 0 <= count <= blocks or not 0 <= first < blocks:
        raise ValueError
    if not (bool(count) == bool(first) == bool(peak)) or first+count > blocks:
        raise ValueError
    # The command generated at a report first applies in the next block.
    if first and not _control_report(first):
        raise ValueError
    # These faults require a valid report. In contrast, Worker can detect
    # disappearance or amplification independently, and an invalid tracker
    # sample can revoke a lock without waiting for the periodic report.
    if reason in {"frequency", "mismatch"} and not _control_report(blocks):
        raise ValueError
    if blocks <= VERIFICATION_END:
        # Response checks run at the end of each probe pair. Background is
        # checked at the final quiet block, before the host response read.
        allowed = {110: ("weak_path", "unstable_probe"), 220: ("weak_path", "unstable_probe"),
                   VERIFICATION_END: ("weak_path", "background")}
        if reason not in allowed.get(blocks, ()) or fit != "incomplete":
            raise ValueError
        stage = "rejected"
    else:
        if fit not in FIT or fit == "incomplete":
            raise ValueError
        if reason == "interrupted" and blocks == END and first and count < END - first:
            stage = "stopped"
        elif reason in FAULTS and blocks >= EARLIEST_ENABLE_END:
            stage = "stopped" if first else "idle"
        elif blocks == END and reason == ("held" if first else "not_started"):
            stage = "held" if first else "idle"
        else:
            raise ValueError
    if stage == "held" and count != END - first:
        raise ValueError
    full = not disturbed and stage == "held" and first <= SCORE_START
    if full != (score != "-"):
        raise ValueError
    train, check = (_number(x, -300, 300) for x in (train, check))
    time, detune = _number(time, 0, 600), _number(detune, -4, 4)
    supported = fit == "supported"
    # Keep the decision ordering and geometry in decay::Experiment.
    # A rejected calibration has no fit, not even a search result.
    improvement = min(train, check)
    threshold = 10*math.log10(4)
    interior = 4 < time < 500 and abs(detune) < 3.95
    if fit == "incomplete":
        if any((time, detune, train, check)):
            raise ValueError
    elif time < 3 or train < -1.e-9:
        raise ValueError
    elif fit in ("boundary", "mismatch", "supported"):
        if (fit == "boundary") == interior or improvement <= threshold:
            raise ValueError
    elif fit == "inconclusive" and improvement > threshold + 1.e-10:
        raise ValueError
    return dict(hz=hz/1000, delay_samples=delay, time_ms=ms, mix_percent=mix, detune_hz=offset,
                seed=seed, source_returns=bool(returns), stage=stage, reason=reason, blocks=blocks,
                first_control_block=first or None, control_blocks=count, peak_command=peak,
                attenuation_db=_number(score, -100, 100) if full else None,
                decay=dict(reason=fit, evidence="SIMULATED" if supported else "EVIDENCE_MISSING",
                           time_ms=time if supported else None, detune_hz=detune if supported else None,
                           training_db=train if stage != "rejected" else None,
                           holdout_db=check if stage != "rejected" else None))


def _known(name, plan, data):
    hz, delay, actual, assumed, gain, error, drift, rival = plan
    reason, first, stop, peak, samples, score, rms, envelope = data
    first, stop, samples = int(first), int(stop), int(samples)
    peak = _number(peak, 0, .25000001)
    if not (first == -1 or 0 <= first < 36*16000 and first % 128 == 0) or bool(peak) != (first >= 0):
        raise ValueError
    if stop == -1:
        if reason != ("running" if first >= 0 else "not_started") or (rms, envelope) != ("-", "-"):
            raise ValueError
    elif not (reason in FAULTS and max(first, 0) < stop <= 36*16000 and stop % 128 == 0):
        raise ValueError
    window_end = min(EVENT, stop) if stop >= 0 else EVENT
    available = max(0, window_end - max(first, 20*16000)) if first >= 0 else 0
    if not 0 <= samples <= available or samples % 128:
        raise ValueError
    if (score != "-") != (samples == 10*16000 and (stop < 0 or stop > EVENT)):
        raise ValueError
    return dict(scenario=name, hz=hz/1000, delay_samples=delay, time_ms=actual, assumed_ms=assumed,
                gain_percent=gain, delay_error_samples=error, drift_hz=drift/1000,
                event="rival" if rival else "withdraw", reason=reason, peak_command=peak,
                first_control_sample=first if first >= 0 else None, scoring_samples=samples,
                attenuation_db=_number(score, -100, 100) if score != "-" else None,
                digital_zero_sample=stop if stop >= 0 else None,
                after_event_ms=(stop-EVENT)/16 if stop > EVENT else None,
                tail_rms=_number(rms, 0, 1) if stop >= 0 else None,
                envelope_100ms=_number(envelope, 0, 1) if stop >= 0 else None)


def compare(peak_hz=None, matrix=False, reference=False):
    peak = None if matrix or reference else bench.peak_label("93" if peak_hz is None else peak_hz)
    if reference:
        pairs = list(_references())
        plans = [plan for _, plan in pairs]
        replies = _run("reference", plans)
        scope = "独立已知模型对照，跳过校准，仅运行主机 Control。"
    else:
        plans = list(_plans(peak, matrix))
        replies = _run("resonance", plans)
        scope = "实际 Worker，合成输入与启用时机，未运行整板授权和传输。"
    try:
        if reference:
            rows = [_known(name, p, r) for (name, p), r in zip(pairs, replies)]
        else:
            rows = [_worker(p, r) for p, r in zip(plans, replies)]
    except bench.Refused:
        raise
    except (ValueError, OverflowError):
        raise bench.Refused(INVALID) from None
    scoring = ("从第 20 至 30 秒，30 秒时撤源或加入竞争峰。无完整控制窗口则不计分。" if reference else
               "从静音复核后第 16 至 24 秒，失锁、未启动或计分前未连续控制均不计分。")
    return dict(scoring=scoring, mode=bench.SIMULATED, real="EVIDENCE_MISSING", scope=probe.SCOPE + scope,
                experiment="reference" if reference else "matrix" if matrix else "examples",
                peak_hz=peak, rate_hz=16000, block_samples=128, cases=rows)


def _matrix(rows):
    lines = [f"{len(rows)} 次 · 93 / 99.6 Hz · 延迟 37 / 1557 点 · 3 个噪声种子"]
    groups = {}
    for r in rows:
        groups.setdefault((r["time_ms"], r["mix_percent"]), []).append(r)
    for (ms, mix), group in groups.items():
        stages = Counter(r["stage"] for r in group)
        label = f"{ms:3} ms × {mix:3}%" if ms else "纯延迟       "
        counts = "，".join(f"{name} {stages[k]}" for k, name in STAGES.items() if stages[k])
        lines.append(f"{label}  {counts}")
    stages = Counter(r["stage"] for r in rows)
    lines.append("合计 · " + "，".join(f"{name} {stages[k]}" for k, name in STAGES.items()))
    lines.append("另看完整校准中的拟合支持数，与控制是否保持分开统计。")
    for tail, label in [(False, "纯延迟"), (True, "含拖尾")]:
        pool = [r for r in rows if bool(r["time_ms"]) == tail and r["stage"] != "rejected"]
        fitted = [r for r in pool if r["decay"]["reason"] == "supported"]
        lines.append(f"{label} · {len(fitted)}/{len(pool)} 支持单一拖尾，"
                     f"{sum(r['stage'] == 'held' for r in pool)}/{len(pool)} 保持到末尾")
    return lines


def _reference(rows):
    lines = ["对照组 · 30 秒时撤源或加入竞争峰。完整计分需要持续覆盖第 20 至 30 秒。",
             "尾音仅指命令归零、延迟排空后 1 秒的模拟回声 RMS，按满幅 1 计。"]
    for key, name in REFERENCE.items():
        group = [r for r in rows if r["scenario"] == key]
        scores = [r["attenuation_db"] for r in group if r["attenuation_db"] is not None]
        tails = [r["tail_rms"] for r in group if r["tail_rms"] is not None]
        detail = f"最低 {min(scores):.2f} dB" if scores else "无完整衰减"
        tail = f"最大尾音 {max(tails):.5f}" if tails else "无尾音记录"
        lines.append(f"{name} · 完整计分 {len(scores)}/{len(group)}，{detail}，"
                     f"数字归零 {len(tails)}/{len(group)}，{tail}")
    lines.append("数字归零含提前退出。查看每次停止原因、相对采样点和残留请加 --json。")
    return lines


def render(report):
    rows = report["cases"]
    lines = [report["scope"]]
    if report["experiment"] == "reference":
        return "\n".join(lines + _reference(rows))
    if report["experiment"] == "matrix":
        lines.extend(_matrix(rows))
    else:
        lines.append(f"目标 {report['peak_hz']} Hz。起点是首个探测块，延迟 37 点。")
        for row in rows:
            ms = row["time_ms"]
            title = f"{ms} ms 拖尾，占 {row['mix_percent']}%" if ms else "纯延迟"
            if not row["source_returns"]:
                title += "，噪声源未恢复"
            lines.append(f"\n{title} · {STAGES[row['stage']]}（{row['reason']}）")
            if row["reason"] in REASONS:
                lines.append("  " + REASONS[row["reason"]])
            lines.append(f"  到 {row['blocks']*.008:.3f} 秒，非零控制 {row['control_blocks']} 块，"
                         f"峰值 {row['peak_command']:.4f}")
            fit = row["decay"]
            if fit["time_ms"] is not None:
                lines.append(f"  拟合约 {fit['time_ms']:.1f} ms，留出段误差功率比纯延迟低 {fit['holdout_db']:.2f} dB")
            else:
                lines.append("  拖尾证据不足，" + FIT[fit["reason"]])
            if row["attenuation_db"] is not None:
                lines.append(f"  模拟功率衰减 {row['attenuation_db']:.2f} dB")
    return "\n".join(lines + [
        "", "非零块不含探测。衰减只计复核后第 16 至 24 秒完整且连续的控制。",
        "校准通过后，拖尾仍可能干扰自声估计。失锁不能单独证明共振。",
        "拟合只看原探测片段，不会启用补偿。请保持静音，勿加大音量。",
        "可用 --matrix 看多路径统计，--reference 看独立模型对照，加 --json 看逐条结果。"])
