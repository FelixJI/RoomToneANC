"""Replay the listening tracker on a host, without a controller or sound device."""
from array import array
from math import cos, pi, sin, tau
import re
import struct
import subprocess

from host.fixtures.tones import RATE, generate
from host.plant.build import run_tracker
from .bench import Refused
from .pcm import read_clip

SCOPE = "仅限主机离线跟踪，不能代替台架或现场验收。保持静音，不能据此开声或认定实机降噪。"
INVALID = "跟踪报告不完整或与输入不符，无法判读"
STEP = RATE // 10
REJECTIONS = {
    "silence": "信号近乎静音",
    "weak_tone": "目标频带不够突出",
    "out_of_band": "主峰在跟踪范围外",
    "low_prominence": "主峰不突出",
    "ambiguous": "无法确认单峰",
    "unstable": "频率不稳定",
}
DEADLINES = {
    "recent_trend": "最近五秒的幅度趋势未通过检查",
    "jitter_and_crest": "周期抖动仍偏大，峰顶复核也未通过",
    "envelope": "每半秒的平均幅度未通过趋势复核",
}
LABELS = {
    **REJECTIONS,
    "warmup": "重新积累样本",
    "stabilizing": "核对稳定性",
    "pending": "有候选，单峰待复核",
}


def _pair(t):
    return .12 * cos(tau*93*t + .5) * cos(pi*.0025*(t-9))


def _sweep(t):
    # Integral of 86 Hz, a linear ramp to 93, a plateau, then a ramp to 114.
    cycles = (86*t + 7/6 * (max(t-4, 0)**2 - max(t-7, 0)**2)
              + 21/8 * (max(t-18, 0)**2 - max(t-22, 0)**2))
    return .12 * sin(tau * cycles)


def _pcm16(signal):
    return array("f", (round(signal(i / RATE) * 32768) / 32768 for i in range(30 * RATE)))


def _examples():
    for snr, seed in ((10, 4200), (20, 4201)):
        yield f"single_93_{snr}", f"93 Hz 单音，信噪比 {snr} dB", generate(
            dict(hz=93, snr_db=snr, seed=seed))
    yield "pair", "93 Hz 附近慢拍音，频差 0.0025 Hz", _pcm16(_pair)
    yield "sweep", "变速，86 → 93 → 114 Hz", _pcm16(_sweep)


def _decision(line, index, end):
    fields = line.split()
    if len(fields) < 3 or fields[:2] != [str(index), str(end)]:
        raise Refused(INVALID)
    state = fields[2]
    if state == "ambiguous":
        if len(fields) != 4 or (fields[3] != "none" and fields[3] not in DEADLINES):
            raise Refused(INVALID)
        return dict(s=end / RATE, state=state), None if fields[3] == "none" else fields[3]
    if state == "confirmed":
        if len(fields) != 4 or not re.fullmatch(r"[0-9]{2,3}\.[0-9]{3}", fields[3]):
            raise Refused(INVALID)
        hz = float(fields[3])
        if not 90 <= hz <= 110:
            raise Refused(INVALID)
        return dict(s=end / RATE, state=state, hz=hz), None
    if len(fields) != 3 or state not in LABELS:
        raise Refused(INVALID)
    return dict(s=end / RATE, state=state), None


def _weak_warning(selection, signal, end):
    samples = signal[end-STEP:end]
    threshold = 2 / (1 << (selection["bits"] - 1))
    if "source_rate_hz" in selection:
        # Ringing can take isolated samples above the original two-code limit.
        if sum(x*x for x in samples) > STEP * threshold**2:
            return None
        detail = "转换后的均方根不超过原文件的 2 个量化步长"
    else:
        if any(abs(x) > threshold for x in samples):
            return None
        detail = "所有样点都在零点 ±2 个量化步长以内"
    return (f"极弱输入　片段第 {end / RATE:.1f} 秒的已确认报告，末 0.1 秒{detail}。"
            "频率确认不能说明实际响度。")


def _check_timing(rows, last_reset, waiting, deadline):
    # Only reject contradictions in the worker stream. Timing cannot tell
    # an ordinary rejection from an expired check in the same report.
    i = len(rows) - 1
    state = rows[i]["state"]
    age = (i - last_reset) * STEP
    if state in ("silence", "weak_tone"):
        return  # Raw power can reset the tracker at any report.
    if age < RATE:
        allowed = ("warmup",)
    elif age < 5*RATE:
        allowed = ("stabilizing", "low_prominence", "ambiguous", "unstable")
    else:
        allowed = ("pending", "confirmed", *REJECTIONS)
    if state not in allowed or (deadline and waiting is None):
        raise Refused(INVALID)
    if waiting is None:
        return

    elapsed = (i - waiting) * STEP
    if rows[waiting-1]["state"] == "confirmed":
        # A revoked peak refills for five seconds. Each trend can restart it.
        if (state == "confirmed" and elapsed < 5*RATE) or (deadline and elapsed < 25*RATE):
            raise Refused(INVALID)
    else:
        # A fresh peak is reconsidered every half second until the hard stop.
        if ((state == "pending" and elapsed >= 20*RATE)
                or (state == "confirmed" and elapsed % (RATE//2))
                or (deadline and elapsed != 20*RATE)):
            raise Refused(INVALID)


def _clip(name, title, decisions, warning):
    rows, waits, events = [], [], []
    waiting = None
    checked = False
    last_reset = -1
    for i, (row, deadline) in enumerate(decisions):
        rows.append(row)
        state = row["state"]
        _check_timing(rows, last_reset, waiting, deadline)
        if state == "pending":
            if waiting is None:
                waiting = i
                waits.append(dict(start_s=row["s"], next=None, deadline=None))
            waits[-1]["last_pending_s"] = row["s"]
        elif waiting is not None:
            waits[-1].update(next=dict(s=row["s"], state=state), deadline=deadline)
            waiting = None

        if (state == "confirmed") != checked:
            events.append(row)
            checked = state == "confirmed"
        if state in REJECTIONS:
            last_reset = i
    valid = next((r["s"] for r in rows if r["state"] in ("pending", "confirmed")), None)
    return dict(name=name, title=title, first_valid_s=valid, warning=warning, waits=waits,
                first_confirmed_s=events[0]["s"] if events else None, events=events,
                at_6s=rows[59], last=rows[-1], last_rejection=rows[last_reset] if last_reset >= 0 else None,
                reports=rows)


def replay(filename=None, channel=None, start=None, resample=False, duration=None):
    selection = None
    if filename is None:
        inputs = list(_examples())
    else:
        selection, signal = read_clip(filename, channel, start, resample, duration)
        inputs = [("local", "本机片段", signal)]
    payload = bytearray()
    for _, _, signal in inputs:
        payload.extend(struct.pack("=I", len(signal)))
        payload.extend(signal.tobytes())
    try:
        lines = iter(run_tracker(payload).splitlines())
    except (OSError, subprocess.SubprocessError, UnicodeError):
        raise Refused("无法运行跟踪器，请核对 C++17 工具链和临时目录权限") from None
    clips = []
    for index, (name, title, signal) in enumerate(inputs):
        decisions = []
        warning = None
        for end in range(STEP, len(signal) + 1, STEP):
            row, deadline = _decision(next(lines, ""), index, end)
            if selection and warning is None and row["state"] == "confirmed":
                warning = _weak_warning(selection, signal, end)
            decisions.append((row, deadline))
        clips.append(_clip(name, title, decisions, warning))
    if next(lines, None) is not None:
        raise Refused(INVALID)
    timing = "每段从空历史开始，报告时刻相对片段起点，以秒为单位。"
    if selection and duration is not None:
        timing += "只判断指定时段，短片段未确认时，后续仍可能确认。"
    return dict(scope=SCOPE, timing=timing, selection=selection, clips=clips)


def _state(row):
    if row["state"] == "confirmed":
        return f'确认 {row["hz"]:.3f} Hz'
    return LABELS[row["state"]]


def render(report):
    lines = [report["scope"], report["timing"],
             "网页的“三段主峰重复”描述六秒频谱。下面是跟踪器独立的单峰复核结果。"]
    start = 0
    if selected := report["selection"]:
        side = {"left": "左声道", "right": "右声道", "mono": "单声道"}[selected["channel"]]
        start = selected["start_s"]
        stop = start + selected["duration_s"]
        rate = selected.get("source_rate_hz", RATE)
        lines.append(f'文件 {start:.1f}–{stop:.1f} 秒　{side} · {rate/1000:g} kHz · {selected["bits"]} 位')
        if rate != RATE:
            lines.append(selected["conversion_note"])
            lines.append(f'滤波另用起点前 {selected["context_before_frames"]} 帧、'
                         f'从终点起 {selected["context_after_frames"]} 帧，帧数按原文件计。')
        if tail := selected["tail_frames"]:
            lines.append(f"末尾 {tail} 帧未分析（{tail / rate:.6g} 秒）")

    def stamp(t):
        return f"{t:.1f} 秒" + (f"（文件 {start+t:.1f} 秒）" if start else "")

    for clip in report["clips"]:
        lines.extend(["", clip["title"]])
        first = clip["first_valid_s"]
        if first is None:
            lines.append("  未取得有效频率")
        elif first != clip["first_confirmed_s"]:
            lines.append(f"  首次有候选 {stamp(first)}，尚未确认")
        lines.append(f'  前六秒结束 {stamp(6)}　{_state(clip["at_6s"])}')
        if clip["warning"]:
            lines.append("  " + clip["warning"])
        events, waits = clip["events"], clip["waits"]
        # A confirmation or a return to pending is already a change event.
        # Add only the missing starts and rejections, in the same timeline.
        timeline = {}
        for wait in waits:
            if wait["start_s"] != first:
                timeline[wait["start_s"]] = "再次出现候选，单峰待复核"
            end = wait["next"]
            if end and end["state"] != "confirmed":
                cause = wait["deadline"]
                change = "复核到期，" + DEADLINES[cause] if cause else _state(end)
                timeline[end["s"]] = change + "。重新积累"
        for i, event in enumerate(events):
            if event["state"] == "confirmed":
                change = ("再次" if i else "首次") + _state(event)
            else:
                change = "撤回确认，" + _state(event)
            timeline[event["s"]] = change
        for when, change in sorted(timeline.items()):
            lines.append(f"  {stamp(when)}　{change}")
        if not events:
            lines.append("  本段未确认单峰")
        if any(wait["deadline"] for wait in waits):
            lines.append("  可在同一声道回看对应时段的伴音和强弱起伏。到期不能说明声源数量。")
        last, reason = clip["last"], clip["last_rejection"]
        if (reason and reason != last and reason["s"] not in timeline
                and (not events or reason["s"] > events[-1]["s"])):
            lines.append(f'  最近一次拒识 {stamp(reason["s"])}　{_state(reason)}')
        lines.append(f'  末次 {stamp(last["s"])}　{_state(last)}')
    return "\n".join(lines)
