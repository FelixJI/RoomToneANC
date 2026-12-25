"""Silent, input-free examples using the same records and decisions as recompute."""
from .attenuation import BAND_HZ
from .bench import SIMULATED, Refused, assert_anonymous, peak_label, record
from .groups import CAL_TOLERANCE_HZ, DEFAULT_NEIGHBORS, DEFAULT_TARGET, summarize
from .report import VARIANTS


EXITS = {
    "adv": "Cardputer ADV 独立版。等待或复现时按 Esc 取消，校准、控制或撤出时按 Esc 急停锁止。",
    "atom": "AtomS3R V1B + A166 独立版。等待或复现时按屏幕键取消，校准、控制或撤出时按屏幕键急停锁止。",
    "launcher": "Cardputer ADV Launcher。等待、复现或输出时按 Esc 急停锁止。",
}


def _case(change, rows, extra=None, *, peak=None):
    report = summarize(rows if extra is None else [*rows, extra], peak_hz=peak)
    points = report["positions"]
    target = points[report["target"]]
    case = dict(change=change, action=report["action"], verdict=report["verdict"],
                next_step=report["next_step"], target_db=target["median_narrow_db"],
                target_events=len(target["events"]),
                valid_groups={p: entry["valid_groups"] for p, entry in points.items()})
    if peak is not None:
        case["peak_check"] = report["peak_check"]
        case["right_min_wide_db"] = min(g["wide_db"] for g in points["PR"]["groups"] if g["valid"])
    if extra is not None:
        row = report["groups"][-1]
        case["added"] = dict(point=extra["测点"], valid=row["valid"], wide_db=row["wide_db"],
                             reasons=row["reasons"], rise_bands=row["rise_bands"])
    return case


def _records(variant, peak):
    board, issue = VARIANTS[variant]
    full = []
    for group, event in enumerate(("SIM-E1", "SIM-E1", "SIM-E2"), 1):
        for point in (DEFAULT_TARGET, *DEFAULT_NEIGHBORS):
            row = record(board, issue, event, group, point, peak_hz=peak)["rows"][0]
            if point != DEFAULT_TARGET:
                row.update(开启窄带功率="1", 开启宽带功率="1", 窄带衰减_dB="0", 宽带衰减_dB="0")
            full.append(row)
    return full


def _intro(full):
    one_event = [dict(row, 事件代号="SIM-E1") for row in full]
    right = next(row for row in full if row["测点"] == "PR")
    rise = dict(right, 组号="4", 开启宽带功率="4", 宽带衰减_dB="-6.02")
    typo = dict(rise, 宽带衰减_dB="6.02")
    trip = dict(full[0], 组号="4", 保护原因="急停", 开启窄带功率="触底")
    return [
        _case("只测了耳位 P0，缺 PL、PR、P1", full[:1]),
        _case("四点各三组，仍来自同一次事件", one_event),
        _case("四点各三组，跨两次独立事件", full),
        _case("右侧 PR 另加一组，宽带功率 1 → 4 → 1", full, rise),
        _case("PR 同一组，把衰减误填为 +6.02 dB", full, typo),
        _case("耳位另加一组，急停且窄带读数触底", full, trip),
    ]


def _at_frequency(full, peak):
    # Keep the plan and the four positions fixed. Use one direction for
    # both comparisons, including near the high end of the band.
    target = int(peak.replace(".", ""))
    edge = round(CAL_TOLERANCE_HZ * 1000)
    direction = 1 if target + edge + 1 <= BAND_HZ[1] * 1000 else -1

    def shifted(distance):
        value = target + direction * distance
        hz = f"{value // 1000}.{value % 1000:03d}"
        return [dict(r, 关前主峰_Hz=hz, 关后主峰_Hz=hz, 中心_Hz=hz) for r in full]

    outside = shifted(edge + 1)
    rise = [dict(r) for r in outside]
    right = next(r for r in rise if r["测点"] == "PR" and r["组号"] == "3")
    right.update(开启宽带功率="4", 宽带衰减_dB="-6.02")
    return [
        _case("与目标相同", full, peak=peak),
        _case("恰好到容差边界", shifted(edge), peak=peak),
        _case("再偏 0.001 Hz", outside, peak=peak),
        _case("仍错频，右邻点 PR 一组宽带功率 1 → 4 → 1", rise, peak=peak),
    ]


def rehearsal(*, peak_hz=None, variant=None):
    if variant is not None and peak_hz is None:
        raise Refused("选择形态时请同时指定 --peak-hz")
    variant = variant or "adv"
    peak = peak_label(peak_hz) if peak_hz is not None else None
    full = _records(variant, peak)
    demo = dict(mode=SIMULATED, scope="静默合成演练，无实测。未授权上板或发声。")
    if peak is None:
        demo["cases"] = _intro(full)
    else:
        demo.update(variant=variant, board=full[0]["板型"], peak_hz=peak, calibration=full[0]["校准代号"],
                    exit_hint=EXITS[variant], cases=_at_frequency(full, peak))
    assert_anonymous(demo)
    return demo


def render(demo):
    actions = {"RECHECK": "补证", "POSSIBLE": "可能有效", "STOP": "先停测并保持静音"}
    verdicts = {"EVIDENCE_MISSING": "证据不足", "SIMULATED_PASS": "仅模拟达标", "FAIL": "未达标"}
    lines = [demo["scope"], "P0 为耳位，PL、PR 为左右邻点，P1 为另一常用位置。衰减为负表示增噪。"]
    if "peak_hz" in demo:
        lines.insert(1, f"目标 {demo['peak_hz']} Hz · {demo['exit_hint']}")
        lines.insert(2, "断线不会撤销已在本机确认的授权。")
        lines.append("四点各三组，来自两次独立事件。比较关前和关后主峰。")
        for n, case in enumerate(demo["cases"], 1):
            check = case["peak_check"]
            lines.append(f"{n}　关前、关后均为 {check['off_range_hz'][0]:.3f} Hz，{case['change']}")
            lines.append(f"   {actions[case['action']]} · {verdicts[case['verdict']]}　"
                         f"{sum(case['valid_groups'].values())} 组可算衰减，{check['mismatched']} 组主频待核")
            lines.append(f"   P0 窄带中位 {case['target_db']:+.2f} dB，PR 最差宽带衰减 {case['right_min_wide_db']:+.2f} dB")
        lines.append("频差超过 0.05 Hz 要核对声源与校准。遇到增噪先停测，保留失败组。")
        lines.append("仅凭频差不能判断控制已启动或真实降噪，实测另需授权。")
        return "\n".join(lines)
    for n, case in enumerate(demo["cases"], 1):
        if n == 4:
            lines.append("以下三例各从第 3 例单独追加一组。")
        detail = ""
        if "added" in case:
            row = case["added"]
            if "wide" in row["rise_bands"]:
                label = "增噪" if row["valid"] else "无效组，疑似增噪"
                detail = f"　复算 {row['wide_db']:+.2f} dB（{label}）"
            elif not row["valid"]:
                detail = "　无效组仍保留保护记录"
        lines.append(f"{n}　{case['change']}{detail}")
        lines.append(f"   {actions[case['action']]} · {verdicts[case['verdict']]}　"
                     f"P0 窄带中位 {case['target_db']:+.2f} dB，"
                     f"{case['valid_groups']['P0']} 个有效组，{case['target_events']} 次事件")
    lines.append("仅凭耳位降幅不能判断效果。保留失败组，实测需要另行授权和独立复核。")
    return "\n".join(lines)
