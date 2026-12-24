"""Silent, input-free examples using the same records and decisions as recompute."""
from .bench import ADV, SIMULATED, assert_anonymous, record
from .groups import DEFAULT_NEIGHBORS, DEFAULT_TARGET, summarize


def _case(change, rows, extra=None):
    report = summarize(rows if extra is None else [*rows, extra])
    points = report["positions"]
    target = points[report["target"]]
    case = dict(change=change, action=report["action"], verdict=report["verdict"],
                next_step=report["next_step"], target_db=target["median_narrow_db"],
                target_events=len(target["events"]),
                valid_groups={p: entry["valid_groups"] for p, entry in points.items()})
    if extra is not None:
        row = report["groups"][-1]
        case["added"] = dict(point=extra["测点"], valid=row["valid"], wide_db=row["wide_db"],
                             reasons=row["reasons"], rise_bands=row["rise_bands"])
    return case


def rehearsal():
    # Use one standalone template throughout. Only event labels, position,
    # power and the explicitly injected recording faults differ.
    full = []
    for group, event in enumerate(("SIM-E1", "SIM-E1", "SIM-E2"), 1):
        for point in (DEFAULT_TARGET, *DEFAULT_NEIGHBORS):
            row = record(ADV, "#16", event, group, point)["rows"][0]
            if point != DEFAULT_TARGET:
                row.update(开启窄带功率="1", 开启宽带功率="1", 窄带衰减_dB="0", 宽带衰减_dB="0")
            full.append(row)
    one_event = [dict(row, 事件代号="SIM-E1") for row in full]
    right = next(row for row in full if row["测点"] == "PR")
    rise = dict(right, 组号="4", 开启宽带功率="4", 宽带衰减_dB="-6.02")
    typo = dict(rise, 宽带衰减_dB="6.02")
    trip = dict(full[0], 组号="4", 保护原因="急停", 开启窄带功率="触底")
    cases = [
        _case("只测了耳位 P0，缺 PL、PR、P1", full[:1]),
        _case("四点各三组，仍来自同一次事件", one_event),
        _case("四点各三组，跨两次独立事件", full),
        _case("右侧 PR 另加一组，宽带功率 1 → 4 → 1", full, rise),
        _case("PR 同一组，把衰减误填为 +6.02 dB", full, typo),
        _case("耳位另加一组，急停且窄带读数触底", full, trip),
    ]
    demo = dict(mode=SIMULATED, scope="静默合成演练，无实测。未授权上板或发声。", cases=cases)
    assert_anonymous(demo)
    return demo


def render(demo):
    actions = {"RECHECK": "补证", "POSSIBLE": "可能有效", "STOP": "先停测并保持静音"}
    verdicts = {"EVIDENCE_MISSING": "证据不足", "SIMULATED_PASS": "仅模拟达标", "FAIL": "未达标"}
    lines = [demo["scope"], "P0 为耳位，PL、PR 为左右邻点，P1 为另一常用位置。衰减为负表示增噪。"]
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
