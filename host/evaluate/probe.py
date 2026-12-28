"""Rehearse a calibration on synthetic blocks. No device or record input."""
import os
import subprocess

from host.plant.build import run_cpp
from . import bench

SCOPE = "仅限主机模拟，不连接设备或播放声音。实机待测，不授权控制。"
SCENES = {
    "reference": "稳定声路",
    "silent": "切断声路",
    "beats": "切断声路，叠加环境拍频",
    "moving": "接通声路，叠加强拍频",
    "background": "探测后背景突变",
    "masked": "同频背景偏强",
    "gain": "第三次幅值变化",
    "phase": "跨 ±180° 且第三次偏转",
    "wrap": "仅跨 ±180°",
    "stop": "第三次中途取消",
}
REASONS = {
    "weak_path": "响应超出可信范围，保持静音并核对声路和背景，不能据此断定音箱故障",
    "unstable_probe": "分段响应或背景不一致，等拍频或干扰减弱后重新核对",
    "background": "静音复核时背景变化，等背景平稳后重新核对",
    "cancelled": "已取消，本组读数不完整，禁止拿其他组补齐",
}
INVALID = "模拟回放与计划不符，整批结果不可用"


def _request(scene, row):
    return f"{scene} {row['hz'].replace('.', '')} {row['trial']}"


def _reading(line, request):
    """Bind every answer to its planned scene, frequency, repeat, path and revision."""
    fields = line.split()
    if len(fields) < 7 or fields[:5] != [*request.split(), "1", "1"]:
        raise bench.Refused(INVALID)
    blocks, result = fields[5:7]
    if not 1 <= len(blocks) <= 3 or not blocks.isdigit() or int(blocks) > 289:
        raise bench.Refused(INVALID)
    data = dict(blocks=int(blocks), result=result)
    if result in REASONS and len(fields) == 7:
        # A cut-short trial has no valid reading at the final block.
        if result == "cancelled" and int(blocks) == 289:
            raise bench.Refused(INVALID)
        return data
    if result != "ok" or blocks != "289" or len(fields) != 10:
        raise bench.Refused(INVALID)
    try:
        prominence, amplitude, phase = map(float, fields[7:])
    except ValueError:
        raise bench.Refused(INVALID) from None
    # Finite bounds for this fixed drive, gain range and background floor.
    if not (abs(prominence) <= 130 and -15 <= amplitude <= 13 and abs(phase) <= 180):
        raise bench.Refused(INVALID)
    return dict(**data, prominence_db=prominence, amplitude_db=amplitude, phase_deg=phase)


def _scene(scene, peak, rows, lines):
    # Start with a blank grid every time. Worker failures leave empty slots.
    plan = bench.precheck(bench.ATOM, "#7", peak_hz=peak)
    plan["calibration"] = []
    readings = []
    faults = {}
    for row in rows:
        item = _reading(next(lines), _request(scene, row))
        readings.append(dict(hz=row["hz"], trial=row["trial"], **item))
        plan["calibration"].append({k: item.get(k, v) for k, v in row.items()})
        if item["result"] != "ok":
            where = f"{row['hz']} Hz 第 {row['trial']} 次"
            faults.setdefault(item["result"], where)
    check = bench.assess(plan)
    band = check["calibration_band"]
    verdict = band["verdict"] if scene == "reference" else band["points"][peak]
    if any(code != "cancelled" for code in faults):
        verdict = "FAIL"
    reasons = [f"{REASONS[code]}。首次出现于 {where}" for code, where in faults.items()]
    reasons.extend(check["failures"])
    if check["failures"]:
        reasons.append("保持静音，核对背景、固定增益和摆位，勿加大音量")
    return dict(title=SCENES[scene], verdict=verdict, reasons=reasons, readings=readings)


def rehearse(peak_hz=None):
    peak = bench.peak_label("99.1" if peak_hz is None else peak_hz)
    grid = bench.precheck(bench.ATOM, "#7", peak_hz=peak)["calibration"]
    target = [row for row in grid if row["hz"] == peak]
    groups = {s: grid if s == "reference" else target for s in SCENES}
    requests = [_request(s, row) for s, rows in groups.items() for row in rows]
    try:
        lines = run_cpp("host/plant/probe.cpp", "\n".join(requests) + "\n").splitlines()
    except (OSError, subprocess.SubprocessError, UnicodeError):
        raise bench.Refused("无法编译或执行主机回放，请核对 C++17 工具链和临时目录权限") from None
    if len(lines) != len(requests):
        raise bench.Refused(INVALID)
    answers = iter(lines)
    scenes = {s: _scene(s, peak, rows, answers) for s, rows in groups.items()}
    python = "python" if os.name == "nt" else "python3"
    command = f'{python} -m host.evaluate bench --board {bench.ATOM} --issue "#7" --peak-hz {peak}'
    return dict(mode=bench.SIMULATED, real="EVIDENCE_MISSING", scope=SCOPE, peak_hz=peak,
                scenes=scenes, next_step="模拟读数不能填入实测表。查看逐点计划和合成记录样例请运行\n" + command)


def render(report):
    peak = report["peak_hz"]
    lines = [report["scope"], f"目标 {peak} Hz，稳定声路覆盖全计划，其余场景只测目标。",
             "每点需三次，突出度至少 10 dB，幅值极差最多 2 dB，相位最短跨度最多 20°。"]
    for scene in report["scenes"].values():
        rows = scene["readings"]
        ok = [r for r in rows if r["result"] == "ok"]
        lines.append(f"\n{scene['title']}  {scene['verdict']}  运行时完成 {len(ok)}/{len(rows)} 次")
        sample = [r for r in ok if r["hz"] == peak]
        if sample:
            angles = " / ".join(f"{r['phase_deg']:.1f}°" for r in sample)
            amps = [r["amplitude_db"] for r in sample]
            margin = min(r["prominence_db"] for r in sample)
            lines.append(f"  目标最低突出度 {margin:.2f} dB，幅值极差 {max(amps)-min(amps):.2f} dB，相位 {angles}")
        lines.extend("  " + reason for reason in scene["reasons"])
    return "\n".join([*lines, "", report["next_step"]])
