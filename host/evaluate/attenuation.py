"""AC1: pure offline recomputation of one off-on-off group, following the measurement header.

Sign convention: Δ = 10·log10(Poff / Pon), positive means improvement.
Zero, floored or missing power never yields a numeric Δ; the row is reported as invalid
or as a lower bound only. All thresholds accept equality (EPS only absorbs float noise).
Rejections name header positions or canonical field names only; cell values and
configuration values are never echoed.
"""
from math import isfinite, log10
from sys import float_info
import statistics

FIELDS = ["事件代号", "组号", "测点", "相对横移_cm", "板型", "固件提交", "校准代号", "音量档", "增益固定",
          "关前主峰_Hz", "关后主峰_Hz", "中心_Hz", "关前窄带功率", "开启窄带功率", "关后窄带功率", "窄带衰减_dB",
          "关前宽带功率", "开启宽带功率", "关后宽带功率", "宽带衰减_dB", "关前突出度_dB", "关后突出度_dB",
          "有效时长每段_s", "掉块数", "保护原因", "有效性", "无效原因", "备注"]

BAND_HZ = (90.0, 110.0)          # inclusive operating band
MAX_PEAK_DIFF_HZ = 0.2           # implementation plan, section 5, step 3
MAX_BASELINE_DIFF_DB = 2.0
MIN_PROMINENCE_DB = 10.0
SEGMENT_S = 20.0                 # off 20 s, on 20 s, off 20 s
MIN_VALID_SEGMENT_S = SEGMENT_S
MAX_CENTER_ERROR_HZ = 0.05       # recorded centre may be rounded to 0.1 Hz
RECORD_TOLERANCE_DB = 0.01       # recorded Δ must match the recomputation
EPS = 1e-9
BANDS = {"narrow": ("关前窄带功率", "开启窄带功率", "关后窄带功率"),
         "wide": ("关前宽带功率", "开启宽带功率", "关后宽带功率")}
GAIN_FIXED = ("是", "1", "true", "yes", "y")
FLOOR_WORDS = ("", "nan", "inf", "-inf", "none", "null", "floor", "触底", "缺失")
SENSITIVE_COLUMN = ("id", "mac", "serial", "ssid", "timestamp", "key", "token", "wav", "pcm",
                    "时间戳", "绝对", "音频", "地址", "经度", "纬度", "姓名", "电话", "密钥", "密码", "设备")


class MissingField(Exception):
    """A required header column is absent; the record cannot be evaluated."""


class InvalidHeader(Exception):
    """Duplicate, unknown or sensitive columns. Message carries positions only, never values."""

    def __init__(self, problems):
        self.problems = list(problems)
        super().__init__("; ".join(self.problems))


def header_problems(names):
    """Return static problem strings for a header. Only canonical names and indices appear."""
    names = list(names)
    problems = []
    seen = set()
    for index, name in enumerate(names, 1):
        text = str(name).lower()
        if name in seen:
            problems.append(f"重复表头:#{index}")
        seen.add(name)
        if name is None or name == "":
            problems.append(f"空列名:#{index}")
        elif name not in FIELDS and any(word in text for word in SENSITIVE_COLUMN):
            problems.append(f"敏感列:#{index}")
        elif name not in FIELDS:
            problems.append(f"未知列:#{index}")
    problems += [f"缺列:{name}" for name in FIELDS if name not in names]
    return problems


def parse_power(text, unit="linear"):
    """Return (linear power, floor flag). dB inputs are converted with 10**(L/10)."""
    if text is None:
        raise MissingField("missing column")
    value = str(text).strip()
    if value.lower() in FLOOR_WORDS:
        return 0.0, True
    in_db = unit == "db" or value.lower().endswith("db")
    if "_" in value:
        raise ValueError("invalid power")
    number = float(value.lower().removesuffix("db").strip())
    if not isfinite(number):
        return 0.0, True
    power = 10 ** (number / 10) if in_db else number
    if not isfinite(power) or power <= 0:
        return 0.0, True
    return power, False


def db(a, b):
    return 10 * (log10(a) - log10(b))


def attenuation(row, unit="linear", min_segment_s=MIN_VALID_SEGMENT_S):
    """row maps header names to strings. Returns a dict; never mutates row."""
    out = dict(narrow_db=None, wide_db=None, valid=False, reasons=[], floor=[])
    reasons = out["reasons"]
    problems = header_problems(row.keys())
    for problem in problems:
        if problem.startswith("缺列:"):
            raise MissingField(problem[3:])
    if problems:
        raise InvalidHeader(problems)
    unparsable = []

    def number(name, convert):
        try:
            value = convert(row[name])
            if isinstance(value, float) and not isfinite(value) and "非有限值" not in reasons:
                reasons.append("非有限值")
            return value
        except (ValueError, TypeError):
            unparsable.append(name)
            return float("nan")

    pre_hz = number("关前主峰_Hz", float)
    post_hz = number("关后主峰_Hz", float)
    center_hz = number("中心_Hz", float)
    prominence = [number("关前突出度_dB", float), number("关后突出度_dB", float)]
    seconds = number("有效时长每段_s", float)
    drops = number("掉块数", lambda text: int(str(text).strip()))
    powers, floors = {}, {}
    for band, keys in BANDS.items():
        for key in keys:
            try:
                powers[key], floors[key] = parse_power(row[key], unit)
            except (ValueError, TypeError, OverflowError):
                unparsable.append(key)
                continue
            if floors[key]:
                out["floor"].append(key)
    # A protection event is independent of whether a usable measurement followed.
    out["protection"] = bool(str(row["保护原因"]).strip())
    if out["protection"]:
        reasons.append("保护触发")
    # Preserve a computable rise even if another field invalidates the group.
    for band, keys in BANDS.items():
        if not all(k in powers for k in keys):
            continue
        pre, on, post = (powers[key] for key in keys)
        if band == "narrow" and pre > 0 and post > 0 and abs(db(pre, post)) > MAX_BASELINE_DIFF_DB + EPS:
            reasons.append(f"{band}基线差>2dB")
        if pre <= 0 or post <= 0:
            reasons.append(f"{band}关窗零值或触底")
        elif on <= 0:
            reasons.append(f"{band}开启窗零值,仅报测量下限")
        else:
            out[f"{band}_db"] = db(min(pre, post) + abs(pre - post) / 2, on)
    if unparsable:
        reasons.append("无法解析:" + ",".join(dict.fromkeys(unparsable)))
    if drops < 0:
        reasons.append("掉块数为负")
    if str(row["增益固定"]).strip().lower() not in GAIN_FIXED:
        reasons.append("增益变化")
    if drops > 0:
        reasons.append("掉块")
    if isfinite(seconds) and not min_segment_s - EPS <= seconds <= SEGMENT_S + EPS:
        reasons.append("时长")
    # An in-band average cannot redeem either off-band reference.
    if any(isfinite(hz) and not BAND_HZ[0] <= hz <= BAND_HZ[1] for hz in (pre_hz, post_hz)):
        reasons.append("关闭窗主峰超出90–110Hz")
    if isfinite(center_hz) and (not BAND_HZ[0] <= center_hz <= BAND_HZ[1] or
                               abs(center_hz - (pre_hz + post_hz) / 2) > MAX_CENTER_ERROR_HZ + EPS):
        reasons.append("中心频率")
    if abs(pre_hz - post_hz) > MAX_PEAK_DIFF_HZ + EPS:
        reasons.append("频差>0.2Hz")
    if any(p < MIN_PROMINENCE_DB - EPS for p in prominence):
        reasons.append("突出度<10dB")
    recorded_valid = str(row["有效性"]).strip().casefold()
    for band, text in zip(("narrow", "wide"), (row["窄带衰减_dB"], row["宽带衰减_dB"])):
        value = out[f"{band}_db"]
        text = str(text).strip() if text is not None else ""
        if value is None or not text:
            continue
        try:
            mismatch = not isfinite(float(text)) or abs(float(text) - value) > RECORD_TOLERANCE_DB + EPS
        except ValueError:
            mismatch = True
        if mismatch:
            reasons.append(f"{band}衰减记录不符")
    if recorded_valid in ("无效", "invalid"):
        reasons.append("记录标无效")
    elif recorded_valid not in ("", "有效", "valid"):
        reasons.append("有效性未知")
    if str(row["无效原因"]).strip():
        reasons.append("记录有无效原因")
    if recorded_valid in ("有效", "valid") and reasons:
        reasons.append("有效性记录不符")
    out["valid"] = not reasons
    out["off_peaks_hz"] = (pre_hz, post_hz) if out["valid"] else None
    # The target ±1 Hz lies within 80–200 Hz. These are integrals on the
    # same scale. Keep the ratios for V3/V4, including any adverse evidence.
    issues = out["power_issues"] = {}
    if out["valid"]:
        for window, lower, upper in zip(("关前", "开启", "关后"), BANDS["narrow"], BANDS["wide"]):
            narrow, wide = powers[lower], powers[upper]
            # Subnormal conversion can collapse even a 1 dB gap to equality.
            if min(narrow, wide) < float_info.min:
                issues.setdefault("线性功率精度不足", []).append(window)
            elif db(narrow, wide) > EPS:
                issues.setdefault("窄带功率大于宽带功率", []).append(window)
    return out


def median(values):
    return statistics.median(values) if values else None
