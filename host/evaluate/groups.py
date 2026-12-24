"""AC2: group isolation and V3/V4 summary over synthetic off-on-off records.

Verdicts are simulated only: FAIL, EVIDENCE_MISSING or SIMULATED_PASS. They never
close a real field goal. Invalid groups are retained in the report, never dropped.
"""
from collections import Counter
from sys import float_info

from .attenuation import BAND_HZ, MissingField, attenuation, median
from .bench import ADV, SIMULATED, UNMARKED_CALIBRATION, Refused, peak_label, plan_peak

CONFIG = ("板型", "固件提交", "校准代号", "音量档")
POSITION = "测点"
EVENT = "事件代号"
GROUP_KEY = (*CONFIG, POSITION, EVENT, "组号")
MIN_GROUPS = 3
MIN_EVENTS = 2
CAL_TOLERANCE_HZ = 0.05 + BAND_HZ[1] * float_info.epsilon  # Binary64 rounding in Control::matches
TARGET_MEDIAN_DB = 6.0
TARGET_GROUP_DB = 3.0
NEIGHBOR_MAX_RISE_DB = 3.0
EPS = 1e-9
DEFAULT_TARGET = "P0"
DEFAULT_NEIGHBORS = ("PL", "PR", "P1")
# Template offsets only. A single lateral coordinate cannot locate the room control.
NOMINAL_CM = {"P0": 0, "PL": -20, "PR": 20}


class MixedConfiguration(Exception):
    """Records from more than one board, firmware, calibration or volume were mixed.

    The message carries the count and the differing column names only, never the values.
    """

    def __init__(self, configs):
        self.count = len(configs)
        self.columns = [name for index, name in enumerate(CONFIG)
                        if len({c[index] for c in configs}) > 1]
        super().__init__(f"拒绝混用: {self.count} 种配置, 差异列: {','.join(self.columns)}")


def group_key(row):
    for name in GROUP_KEY:
        if name not in row:
            raise MissingField(name)
    return tuple(str(row[name]).strip() for name in GROUP_KEY)


def check_single_configuration(rows):
    configs = {group_key(r)[:len(CONFIG)] for r in rows}
    if len(configs) > 1:
        raise MixedConfiguration(configs)
    return next(iter(configs)) if configs else None


def evaluate_groups(rows, unit="linear"):
    """Return one result per input row, in order, with invalid rows retained."""
    rows = list(rows)  # Accept one-pass readers as well as in-memory fixtures.
    check_single_configuration(rows)
    results = [dict(key=group_key(r), **attenuation(r, unit)) for r in rows]
    offsets = {}
    for row, result in zip(rows, results):
        key = result["key"]
        if not all(key) or any(row[field] is None for field in GROUP_KEY):
            raise ValueError("missing group key")
        try:
            offset = float(row["相对横移_cm"])
        except (TypeError, ValueError):
            raise ValueError("invalid position") from None
        if not abs(offset) < float("inf") or offsets.setdefault(key[4], offset) != offset:
            raise ValueError("mixed position")
        result["layout_ok"] = key[4] not in NOMINAL_CM or offset == NOMINAL_CM[key[4]]
        result["rise_bands"] = [band for band in ("narrow", "wide")
                                if result[band + "_db"] is not None and
                                result[band + "_db"] < -NEIGHBOR_MAX_RISE_DB - EPS]
    seen = Counter(r["key"] for r in results)
    for result in results:
        if seen[result["key"]] > 1:
            result["reasons"].append("重复组")
            result["valid"] = False
            result["power_issues"] = {}
    return results


def _frequency_conflict(results):
    """Find two groups that cannot share one calibration under the off-window drift model."""
    valid = [g for g in results if g["valid"]]
    if not valid:
        return []
    # Allow any frequency between the before and after readings, plus the
    # controller's tolerance on either side. The two tightest bounds decide
    # the full intersection. Break ties by group key, independent of CSV order.
    low = min(valid, key=lambda g: (max(g["off_peaks_hz"]), g["key"]))
    high = max(valid, key=lambda g: (min(g["off_peaks_hz"]), g["key"]))
    left, right = max(low["off_peaks_hz"]), min(high["off_peaks_hz"])
    if left >= right:
        return []
    # For disjoint ranges the nearest binary64 midpoint minimizes the larger
    # distance. Test both offsets, since they need not round symmetrically.
    midpoint = (left + right) / 2
    if max(midpoint - left, right - midpoint) <= CAL_TOLERANCE_HZ:
        return []
    return [dict(point=g["key"][4], event=g["key"][5], group=g["key"][6],
                 off_peaks_hz=g["off_peaks_hz"]) for g in (low, high)]


def _peak_check(results, peak_hz):
    """Test a known target against each interval, independently of their common intersection."""
    requested = peak_label(peak_hz) if peak_hz is not None else None
    plan = issue = None
    if results:
        board, _, calibration, *_ = results[0]["key"]
        try:
            plan = plan_peak(board, calibration)
        except Refused:
            # A damaged plan must not suppress a stop from the measurement rows.
            issue = "主频计划标记有误，请核对原始计划与板型"
    if requested and plan and requested != plan:
        issue = "指定主频与计划目标不同，请核对原表和计划"
    target = float(requested or plan) if requested or plan else None
    low = high = None
    mismatched = 0
    for group in results:
        group["peak_mismatch"] = None
        if not group["valid"]:
            continue
        start, end = sorted(group["off_peaks_hz"])
        low = start if low is None else min(low, start)
        high = end if high is None else max(high, end)
        if target is not None:
            group["peak_mismatch"] = max(start - target, target - end) > CAL_TOLERANCE_HZ
            mismatched += group["peak_mismatch"]
    return dict(requested_hz=requested, plan_hz=plan, plan_issue=issue, mismatched=mismatched,
                off_range_hz=None if low is None else [low, high])


def _worst(valid):
    return min(valid, key=lambda g: min(g["narrow_db"], g["wide_db"]))["key"] if valid else None


def _position_entry(name, groups, role, target, batch_missing):
    valid = [g for g in groups if g["valid"]]
    events = sorted({g["key"][5] for g in valid})
    missing = list(batch_missing)
    if any(g["peak_mismatch"] for g in valid):
        missing.append("关窗主峰与目标主频不相符")
    missing.extend(dict.fromkeys(issue for g in valid for issue in g["power_issues"]))
    if len(valid) < MIN_GROUPS:
        missing.append(f"有效组不足{MIN_GROUPS}")
    if name == target and len(events) < MIN_EVENTS:
        missing.append(f"独立事件不足{MIN_EVENTS}")
    narrow = [g["narrow_db"] for g in valid]
    wide = [g["wide_db"] for g in valid]
    failures, warnings = [], []
    if any(g["protection"] for g in groups):
        failures.append("保护触发")
    if any(not g["layout_ok"] for g in groups):
        missing.append(f"核对测点横移，模板为 {NOMINAL_CM[name]} cm")
    # Invalid rows never contribute to V3/V4 statistics. A possible adverse
    # effect still warrants a stop and an independent repeat.
    if any(not g["valid"] and g["rise_bands"] for g in groups):
        warnings.append("无效组出现疑似增噪，不能认定为有效测量")
        missing.append("复核无效组中超过 3 dB 的增噪读数")
    if name == target:
        if narrow and median(narrow) < TARGET_MEDIAN_DB - EPS:
            failures.append("V3中位数<6dB")
        if any(g["v3_group_failure"] for g in valid):
            failures.append("V3单组<3dB")
        if any("wide" in g["rise_bands"] for g in valid):
            warnings.append("警告：目标宽带增噪>3dB，V3 仅评价窄带")
            missing.append("独立复核目标宽带增噪")
    elif any(g["rise_bands"] for g in valid):
        failures.append("V4增噪>3dB")
    entry = dict(
        role=role,
        groups=[{k: g[k] for k in ("key", "narrow_db", "wide_db", "valid", "reasons", "rise_bands",
                                  "v3_group_failure", "power_issues", "peak_mismatch")} for g in groups],
        valid_groups=len(valid), events=events,
        median_narrow_db=median(narrow), median_wide_db=median(wide),
        worst_group=_worst(valid),
        invalid_reasons=dict(Counter(r for g in groups if not g["valid"] for r in g["reasons"])),
        missing_evidence=missing, failures=failures, warnings=warnings,
    )
    entry["verdict"] = "FAIL" if failures else "EVIDENCE_MISSING" if missing else "SIMULATED_PASS"
    return entry


def _missing_position(name, role):
    return dict(role=role, groups=[], valid_groups=0, events=[], median_narrow_db=None, median_wide_db=None,
                worst_group=None, invalid_reasons={}, missing_evidence=["测点缺记录"], failures=[], warnings=[],
                verdict="EVIDENCE_MISSING")


def summarize(rows, target=DEFAULT_TARGET, neighbors=DEFAULT_NEIGHBORS, unit="linear", *, peak_hz=None):
    """Summarize by position. Verdicts are simulated and never close a real goal."""
    results = evaluate_groups(rows, unit)
    # One configuration per batch. Legacy ADV examples lost their variant
    # when copied out of the precheck. Keep measurements and adverse evidence.
    unmarked_adv = False
    if results:
        board, _, calibration, *_ = results[0]["key"]
        unmarked_adv = board == ADV and calibration == UNMARKED_CALIBRATION
    peak = _peak_check(results, peak_hz)
    conflict = _frequency_conflict(results)
    power_issues = any(g["power_issues"] for g in results)
    batch_missing = [peak["plan_issue"]] if peak["plan_issue"] else []
    if unmarked_adv:
        batch_missing.append("旧 ADV 校准占位无法区分独立版与 Launcher")
    if conflict:
        batch_missing.append("本批有效组缺少共同的校准频率依据")
    positions = {}
    for result in results:
        name = result["key"][4]
        result["v3_group_failure"] = (name == target and result["valid"] and
                                      result["narrow_db"] < TARGET_GROUP_DB - EPS)
        positions.setdefault(name, []).append(result)
    report = dict(mode=SIMULATED, target=target, groups=results, positions={},
                  frequency_conflict=conflict, peak_check=peak)
    for name, groups in positions.items():
        role = "target" if name == target else "neighbor"
        report["positions"][name] = _position_entry(name, groups, role, target, batch_missing)
    for name in (target, *neighbors):
        if name not in report["positions"]:
            report["positions"][name] = _missing_position(name, "target" if name == target else "neighbor")
    scored = [(name, e) for name, e in report["positions"].items() if e["valid_groups"]]
    report["worst_position"] = min(
        scored, key=lambda item: min(min(g["narrow_db"], g["wide_db"]) for g in item[1]["groups"] if g["valid"]))[0] if scored else None
    verdicts = [p["verdict"] for p in report["positions"].values()]
    report["verdict"] = ("FAIL" if "FAIL" in verdicts else
                         "EVIDENCE_MISSING" if "EVIDENCE_MISSING" in verdicts else "SIMULATED_PASS")
    if report["verdict"] == "FAIL" or any(p["warnings"] for p in report["positions"].values()):
        report["action"] = "STOP"
        report["next_step"] = "停测并保持静音。核对失败或警告所在测点、保护记录和功率，排查原因后再申请复测。"
    elif report["verdict"] == "EVIDENCE_MISSING":
        report["action"] = "RECHECK"
        report["next_step"] = ("证据不足。" if conflict or power_issues or peak["mismatched"] or peak["plan_issue"] else
                               "证据不足，按测点补证。核对布局和无效原因，获授权后用相同配置补齐有效组和独立事件。")
    else:
        report["action"] = "POSSIBLE"
        report["next_step"] = "合成对照显示可能有效。实测仍缺证据，须另行核对本板台架准入和现场授权。"
    if conflict:
        report["next_step"] += ("按关前和关后主峰估算，缺少共同适用的校准频率。核对校准代号，按频率分开复算，"
                                "保留所有失败记录。获授权后再补齐各测点和独立事件。")
    if peak["plan_issue"]:
        report["next_step"] += peak["plan_issue"] + "。保留原始记录和全部失败。"
    if peak["mismatched"]:
        report["next_step"] += ("关窗主峰与目标主频不相符。按测点、事件和组号核对原始读数及校准，"
                                "保留失败记录，另获授权后再补测。")
    if power_issues:
        report["next_step"] += ("核对标出的窗口、积分单位及共同参考。同一窗窄带功率不能大于宽带功率。"
                                "保留失败记录，用精度充分的原始读数复算。")
    if unmarked_adv:
        report["next_step"] += "旧占位缺少 ADV 形态，核对原记录，分形态重新演练。"
    return report
