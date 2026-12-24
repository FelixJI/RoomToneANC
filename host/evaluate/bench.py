"""AC3: anonymous bench pre-check and record rehearsal for #7, #16, #30 and #32.

Everything produced here is SIMULATED. The generator never emits a real-device pass:
every record carries mode=SIMULATED, real items stay 待实测 until measured outside this
tool, and verdicts are limited to FAIL / EVIDENCE_MISSING / SIMULATED_PASS.
"""
from decimal import Decimal
from fractions import Fraction
import math
import re

from .attenuation import BAND_HZ, FIELDS

RATE = 16000
BLOCK = 128
VERDICTS = ("FAIL", "EVIDENCE_MISSING", "SIMULATED_PASS")
PENDING = "待实测"
STATUS = (PENDING, "SIMULATED_PASS", "FAIL", "UNVERIFIED")
SIMULATED = "SIMULATED"
ADV = "cardputer_adv"
ATOM = "atoms3r_v1b_a166"
UNMARKED_CALIBRATION = "<校准代号>"
LAUNCHER_PREFIX = "LNC-"
ALLOWED = {"#7": (ATOM,), "#16": (ADV,), "#30": (ADV,), "#32": (ADV, ATOM)}
FORBIDDEN_KEYS = ("绝对时间", "时间戳", "timestamp", "设备id", "serial", "mac", "ssid", "音频", "wav",
                  "经度", "纬度", "地址")
BOARDS = {
    "cardputer_adv": dict(firmware="RoomToneANC-Cardputer-ADV-Integrated.bin", prefix="ADV-",
                          keys="控制或探测中按 Esc 急停，等待中按 Esc 取消。键盘选择校准、确认启用",
                          audio="板载麦克风与 ES8311；3.5 mm 静音插入，核实内置扬声器关闭"),
    "atoms3r_v1b_a166": dict(firmware="RoomToneANC-AtomS3R-A166-Integrated.bin", prefix="A16-",
                             keys="输出中按下即停，等待中按屏幕键取消。监听时短按选择、长按确认",
                             audio="A166 板载麦克风拨到 ON，板载扬声器关闭，CTIA 座接 RCA"),
}
ISSUES = {
    "#7": "Atom 独立版台架实测",
    "#16": "ADV 独立版台架实测",
    "#30": "ADV 基线，含 Launcher 停止、退出与重入",
    "#32": "按板核对，禁止跨板拼组或移用结论",
}
LAYOUT = [("P0", 0, "目标耳位，独立复测设备"), ("PL", -20, "左偏约 20 cm"),
          ("PR", 20, "右偏约 20 cm"), ("P1", None, "室内另一常用位置")]


class Refused(ValueError):
    """Static, content-free refusals: real-pass claims or non-anonymous fields."""


def _item(code, item, simulated, evidence):
    return dict(code=code, item=item, simulated=simulated, real=PENDING, evidence=evidence)


def check_commit(commit):
    if not isinstance(commit, str) or not re.fullmatch("[0-9a-f]{40}", commit):
        raise Refused("需要完整提交号")


def peak_label(value):
    """Exact Hz labels on the tracker's 0.001 Hz grid. Never round an input into the band."""
    if not isinstance(value, str) or not re.fullmatch(r"[1-9][0-9]{1,2}(?:\.[0-9]{1,3})?", value):
        raise Refused("目标主频应为十进制 Hz，最多三位小数")
    whole, _, fraction = value.partition(".")
    label = whole + "." + fraction.ljust(3, "0")
    if not BAND_HZ[0] <= float(label) <= BAND_HZ[1]:
        raise Refused("目标主频须在 90–110 Hz 内")
    return label


def plan_peak(board, calibration):
    """Only reserved bench placeholders carry an expected peak. Other IDs are opaque."""
    prefix, marker, suffix = calibration.partition(UNMARKED_CALIBRATION)
    if not marker or not suffix:  # ordinary IDs and older templates without a peak
        return None
    boards = {cfg["prefix"]: name for name, cfg in BOARDS.items()}
    boards[LAUNCHER_PREFIX] = ADV
    if boards.get(prefix) != board:
        raise Refused("主频计划中的板型与记录不符")
    label = peak_label(suffix.removeprefix("-").removesuffix("Hz"))
    if suffix != f"-{label}Hz":
        raise Refused("主频计划标记不完整")
    return label


def _band_trials(peak):
    # Integer millihertz keep offsets, endpoints and coincidences exact.
    low, high = (int(hz * 1000) for hz in BAND_HZ)
    center = int(peak.replace(".", ""))
    grid = set(range(low, high + 1, 1000))
    grid.update(p for p in (center - 200, center, center + 200) if low <= p <= high)
    return [dict(hz=f"{p // 1000}.{p % 1000:03d}", trial=i,
                 prominence_db=None, amplitude_db=None, phase_deg=None)
            for p in sorted(grid) for i in (1, 2, 3)]


def precheck(board, issue, commit=None, *, peak_hz=None):
    """Anonymous pre-check list. Real column is always 待实测; only the simulated column is filled."""
    return _precheck(board, issue, commit, legacy=False, peak_hz=peak_hz)


def _precheck(board, issue, commit, *, legacy, peak_hz):
    if not isinstance(issue, str) or board not in ALLOWED.get(issue, ()):
        raise Refused("未知板型或 Issue")
    if commit is not None:
        check_commit(commit)
    revision = commit or "<固件提交>"
    cfg = BOARDS[board]
    launcher = issue == "#30"
    # Only integrated targets call the scheduler. The default RAM self-test
    # cannot exercise the calibration, control or stop paths in this plan.
    target = ("cardputer_adv_launcher" if launcher else board) + "_integrated"
    scope = "planning-only，默认版仅做静音内存自检。集成版仅供离线核对，禁止上板。实测须另行授权。"
    if launcher:
        cfg = dict(cfg, firmware="RoomToneANC-Cardputer-ADV-Launcher-Integrated.bin", prefix=LAUNCHER_PREFIX,
                   keys="等待或控制中按 Esc 急停并锁止。正常取消等待可用网页取消")
        scope += "Launcher 禁止自刷。"
    calibration = UNMARKED_CALIBRATION if legacy else cfg["prefix"] + UNMARKED_CALIBRATION
    if peak_hz is not None:
        if legacy:
            raise Refused("旧版样例没有频带校准计划")
        peak = peak_label(peak_hz)
        # Preserve the selected plan even when the sample CSV row is copied alone.
        calibration += f"-{peak}Hz"
    items = [
        _item("C1", "核对板型、集成目标、固件名、版本前缀、提交与编解码器配置",
              f"{board} / {target} / {cfg['firmware']} / {cfg['prefix']} / {revision}",
              "同提交构建记录与集成入口检查"),
        _item("C2", "校准代号绑定板型、音频配置、增益、音箱输入与摆位", f"校准代号占位 {calibration}", "校准日志"),
        _item("C3", "音量最低起、固定音量档，增益固定，音箱 LINE 输入", "音量档占位 <音量档>", "操作者确认"),
        _item("C4", cfg["audio"], "模拟：插线后麦克风连续采集，扬声器不参与", "插线与底噪复测"),
        _item("L1", "控制麦与音箱固定，独立复测设备每次只移动自身", "P0/PL/PR/P1 相对横移 0/-20/+20 cm，P1 室内对照", "布局记录"),
        _item("L2", "测点方向与增益不变，先排查供电 50/100 Hz 干扰", "模拟：无供电干扰", "频谱摘要"),
        _item("K1", cfg["keys"], "模拟：按下沿优先，松键、连发或唤屏不重新启用", "按键日志"),
    ]
    timeline = [
        ("V5", "上电自检", 0, "静音，仅监听，无授权", "SIMULATED_PASS"),
        ("V5", "校准短探测（单独授权）", 16 * RATE, "成功后静音回监听；无效清除校准", "SIMULATED_PASS"),
        ("V5", "布防后噪声出现，锁定复核", 60 * RATE, "≥80000 样本满足跟踪条件才允许渐入", "SIMULATED_PASS"),
        ("V5", "渐入", 65 * RATE, "首块零命令，≥32000 样本后才全幅", "SIMULATED_PASS"),
        ("V5", "仿真外源停止", 120 * RATE, "≤32000 样本（2 s）归零，清除旧帧与控制量", "SIMULATED_PASS"),
        ("V5", "急停 / 硬故障", 180 * RATE, "检测后 ≤1600 样本（100 ms）数字归零；记录触发、末个非零样本", "SIMULATED_PASS"),
        ("V5", "声学尾音与实听停止", 180 * RATE, "实机另测；任务卡死须独立超时保护", PENDING),
        ("V5", "人工复位与恢复", 200 * RATE, "重新自检，仅监听；故障后校准作废，须重校准并重新授权", "SIMULATED_PASS"),
        ("V6", "连续 30 min 有人监测", 30 * 60 * RATE, "225000 块无掉块、溢出、失控或无故发声", PENDING),
        ("V6", "演练掉块与断开输入", None, "验证保护静音；现场不足 30 min 单列未覆盖", PENDING),
        ("V9", "内部内存低水位、任务栈余量、CPU、块耗时、队列峰值", None, "无分配失败、截止期违约或丢块；未测板型 EVIDENCE_MISSING", PENDING),
        ("V10", "按键、断流、复位、错误校准、旧帧残留", None, "满足 V5；失效后静音直至人工复位", PENDING),
    ]
    rows = [dict(check=c, step=s, sample=n, seconds=None if n is None else n / RATE, expected=e, simulated=st,
                 real=PENDING) for c, s, n, e, st in timeline]
    plan = dict(
        mode=SIMULATED, issue=issue, purpose=ISSUES[issue], board=board, firmware=cfg["firmware"],
        config=dict(firmware_commit=revision, build_target=target, version_prefix=cfg["prefix"],
                    variant="launcher" if launcher else "standalone", calibration=calibration, volume="<音量档>",
                    gain_fixed="是", authorization=scope),
        layout=[dict(point=p, offset_cm=o, role=r) for p, o, r in LAYOUT],
        items=items, timeline=rows,
        calibration=[dict(prominence_db=12, amplitude_db=-3, phase_deg=angle)
                     for angle in (179, -179, 180)],
        resources=dict(blocks=225000, heap_min_bytes=8192, stack_free_bytes=1024,
                       cpu_pct=60, max_block_us=6000, queue_peak=2, allocation_failures=0,
                       dropped_blocks=0, deadline_misses=0, overflows=0),
        stops=dict(source=dict(trigger=120 * RATE, last_before=120 * RATE - 1,
                               last=120 * RATE + 383, zero=120 * RATE + 384),
                   emergency=dict(trigger=180 * RATE, last_before=180 * RATE - 1,
                                  last=180 * RATE - 1, zero=180 * RATE),
                   fault=dict(trigger=180 * RATE, last_before=180 * RATE - 1,
                              last=180 * RATE + 127, zero=180 * RATE + 128)),
        missing=[f"{r['check']} {r['step']}" for r in rows if r["real"] == PENDING],
        retest_rule=("任一 FAIL 阻止该板进入现场，保留触发与归零证据后整改重测；"
                     "缺项为 EVIDENCE_MISSING，不得以主机或模拟结果替代；全部仅有模拟证据时最多为 SIMULATED_PASS"),
        verdict="EVIDENCE_MISSING",
    )
    if peak_hz is not None:
        plan["config"]["peak_hz"] = peak
        plan["calibration"] = _band_trials(peak)
    return plan


def record(board, issue, event="SIM-E1", group=1, point="P0", commit=None, *, peak_hz=None):
    """Synthetic measurement record using the formal header, clearly marked as simulated."""
    config = precheck(board, issue, commit, peak_hz=peak_hz)["config"]
    hz = config.get("peak_hz", "99.6")
    row = {name: "" for name in FIELDS}
    row.update(事件代号=event, 组号=str(group), 测点=point,
               相对横移_cm=str(dict((p, o) for p, o, _ in LAYOUT)[point] or 0), 板型=board,
               固件提交=config["firmware_commit"], 校准代号=config["calibration"], 音量档=config["volume"], 增益固定="是",
               关前主峰_Hz=hz, 关后主峰_Hz=hz, 中心_Hz=hz,
               关前窄带功率="1", 开启窄带功率="0.25", 关后窄带功率="1", 窄带衰减_dB="6.02",
               关前宽带功率="1", 开启宽带功率="0.5", 关后宽带功率="1", 宽带衰减_dB="3.01",
               关前突出度_dB="15", 关后突出度_dB="15", 有效时长每段_s="20", 掉块数="0", 保护原因="",
               有效性="有效", 备注=f"{SIMULATED} 合成样例，非实测")
    return dict(mode=SIMULATED, issue=issue, board=board, source="合成样例，非实测", rows=[row])


def _subset(node, allowed):
    if not isinstance(node, dict) or node.keys() - set(allowed):
        raise Refused("匿名记录结构或字段不符")
    # A numeric reading or a fixed label must not hide extra record fields.
    for key, value in node.items():
        if isinstance(value, (dict, list)) and not isinstance(allowed[key], type(value)):
            raise Refused("匿名记录结构或字段不符")


def _calibration_groups(trials, template, failures, missing):
    """Yield one point at a time. Even identical repeat values need their own attempt."""
    if not isinstance(trials, list):
        raise Refused("校准记录结构不符")
    expected = template["calibration"]
    for trial in trials:
        _subset(trial, expected[0])
    if "peak_hz" not in template["config"]:
        if len(trials) != 3:
            (missing if len(trials) < 3 else failures).append("校准须恰好三次")
        yield None, [(f"calibration[{i}]", row) for i, row in enumerate(trials)]
        return

    # Both the labels we print and the required slots come from the plan,
    # never from the length, order or unverified identifiers of the input.
    groups = {}
    for row in expected:
        groups.setdefault(row["hz"], {})[row["trial"]] = []
    for row in trials:
        hz, i = row.get("hz"), row.get("trial")
        if not isinstance(hz, str) or hz not in groups or type(i) is not int or i not in groups[hz]:
            raise Refused("校准频点或次数与计划不符")
        groups[hz][i].append(row)
    for hz, attempts in groups.items():
        readings = []
        for i, rows in attempts.items():
            name = f"{hz} Hz 第 {i} 次"
            if len(rows) > 1:
                failures.append(name + " 重复")
            if not rows:
                missing.append(name + " 缺项")
            for row in rows:
                if all(row.get(field) is None for field in ("prominence_db", "amplitude_db", "phase_deg")):
                    missing.append(name + " 缺读数")
                else:
                    readings.append((name, row))
        yield hz, readings


def assess(data, commit=None):
    """Recompute synthetic evidence. Only fixed labels may reach the report."""
    assert_anonymous(data)
    if not isinstance(data, dict) or data.get("mode") != SIMULATED:
        raise Refused("禁止生成实机通过记录: 缺少 SIMULATED 标识")
    board, issue = data.get("board"), data.get("issue")
    config = data.get("config")
    # Only the calibration placeholder and its C2 description used to differ.
    legacy = isinstance(config, dict) and config.get("calibration") == UNMARKED_CALIBRATION
    peak = config.get("peak_hz") if isinstance(config, dict) else None
    template = _precheck(board, issue, commit, legacy=legacy, peak_hz=peak)
    _subset(data, template)
    if data.get("firmware") != template["firmware"] or data.get("config") != template["config"]:
        raise Refused("固件或配置不符，勿改名套用")
    for key in ("purpose", "layout", "retest_rule", "missing"):
        if data.get(key) != template[key]:
            raise Refused("预检配置与所选板型或形态不符")
    failures, missing = [], []
    if data.get("verdict") not in VERDICTS:
        raise Refused("禁止生成实机通过记录")
    if data["verdict"] == "FAIL":
        failures.append("原记录 FAIL")

    # Keep the existing detailed diagnostic lists and attribute each check
    # to its gate as it runs, without interpreting translated diagnostics.
    gates = {}
    previous = (len(failures), len(missing))

    def checkpoint(*checks):
        nonlocal previous
        counts = len(failures), len(missing)
        status = "FAIL" if counts[0] > previous[0] else (
            "EVIDENCE_MISSING" if counts[1] > previous[1] else "SIMULATED_PASS")
        for check in checks:
            gates[check] = min(status, gates.get(check, status), key=VERDICTS.index)
        previous = counts
        return status

    # Board/configuration checks qualify the entire bench. Layout and volume
    # checks remain separate from digital timing and fault protection.
    prerequisites = {"C1": ("V5", "V6", "V9", "V10"), "C2": ("V10",),
                     "C4": ("V6",), "K1": ("V10",)}
    for section in ("items", "timeline"):
        rows = data.get(section, [])
        expected = template[section]
        if not isinstance(rows, list):
            raise Refused("预检列表结构不符")
        if len(rows) != len(expected):
            missing.append(section + " 数量不符")
        checkpoint()
        def identity(row):
            return (row.get("check"), row.get("step")) if section == "timeline" else row.get("code")

        def affected(row):
            if section == "timeline":
                return (row["check"],)
            return prerequisites.get(row.get("code"), ())

        references = {identity(row): row for row in expected}
        seen = set()
        for index, row in enumerate(rows):
            label = f"{section}[{index}]"
            _subset(row, expected[0])
            key = identity(row)
            reference = references.get(key)
            if key in seen:
                missing.append(label + " 重复步骤")
            seen.add(key)
            if not reference or any(row.get(k) != v for k, v in reference.items()
                                    if k not in ("real", "simulated")):
                missing.append(label + " 模板不符")
            for column in ("real", "simulated"):
                value = row.get(column)
                description = (section == "items" and column == "simulated" and
                               reference and value == reference[column])
                if column == "real" and value == "SIMULATED_PASS":
                    raise Refused("禁止生成实机通过记录: 模拟状态只允许在模拟列")
                if value is not None and value not in STATUS and not description:
                    raise Refused("禁止生成实机通过记录: 状态不符")
                if value == "FAIL":
                    failures.append(f"{label}.{column} FAIL")
                elif column == "real" and value == PENDING:
                    continue
                elif value != "SIMULATED_PASS":
                    missing.append(f"{label}.{column} 缺证据")

            checkpoint(*(affected(reference) if reference else ()))
        for key, step in references.items():
            if key not in seen:
                name = " ".join(key) if section == "timeline" else key
                missing.append(name + " 缺项")
                checkpoint(*affected(step))

    def number(row, key, prefix, integer=False):
        value = row.get(key)
        name = prefix + "." + key
        if value is None:
            missing.append(name + " 缺项")
        elif type(value) is int and abs(value) <= 2**53 - 1:
            return value
        elif not integer and type(value) in (float, Decimal) and math.isfinite(value):
            # Use exact decimal differences and circular gaps. Check magnitude
            # before expanding an exponent, including zeros such as 0e-999999.
            if not value:
                return 0
            if float(value):
                return Fraction(value) if type(value) is Decimal else Fraction(str(value))
            failures.append(name + " 数值超出范围")
        else:
            failures.append(name + " 数值无效")

    points = {}
    for hz, readings in _calibration_groups(data.get("calibration", []), template, failures, missing):
        label = hz + " Hz " if hz else ""
        amplitudes, phases = [], []
        for prefix, trial in readings:
            prominence = number(trial, "prominence_db", prefix)
            amplitude = number(trial, "amplitude_db", prefix)
            phase = number(trial, "phase_deg", prefix)
            if prominence is not None and prominence < 10:
                failures.append(prefix + " 突出度不足 10 dB")
            if amplitude is not None:
                amplitudes.append(amplitude)
            if phase is not None:
                phases.append(phase % 360)
        if amplitudes and max(amplitudes) - min(amplitudes) > 2:
            failures.append(label + "校准幅值极差超过 2 dB")
        if phases:
            phases.sort()
            # Complement of the largest gap includes all readings, even across ±180°.
            gaps = [b - a for a, b in zip(phases, phases[1:] + [phases[0] + 360])]
            if 360 - max(gaps) > 20:
                failures.append(label + "校准相位跨度超过 20°")
        status = checkpoint("V5")
        if hz:
            points[hz] = status

    resources = data.get("resources", {})
    _subset(resources, template["resources"])
    for key in template["resources"]:
        value = number(resources, key, "resources", integer=key != "cpu_pct")
        if value is None:
            pass
        elif key == "blocks" and 0 <= value < 225000:
            missing.append("V6 未覆盖 30 min")
        elif key in ("heap_min_bytes", "stack_free_bytes", "max_block_us") and value <= 0:
            failures.append(key + " 必须为正")
        elif key == "max_block_us" and value >= BLOCK * 1000000 // RATE:
            failures.append("块耗时达到或超过 8000 µs")
        elif key == "cpu_pct" and value > 100:
            failures.append("CPU 负载越界")
        elif value < 0 or (key in ("allocation_failures", "dropped_blocks", "deadline_misses", "overflows")
                           and value != 0):
            failures.append(key + " 异常")
        if key in ("blocks", "dropped_blocks", "overflows"):
            checkpoint("V6", "V9")
        else:
            checkpoint("V9")

    stop_checks = {}
    stops = data.get("stops", {})
    _subset(stops, template["stops"])
    for kind, limit in (("source", 32000), ("emergency", 1600), ("fault", 1600)):
        stop = stops.get(kind, {})
        _subset(stop, template["stops"][kind])
        trigger, last, zero = [number(stop, k, kind, integer=True) for k in ("trigger", "last", "zero")]
        # As in the scheduled replay, a stop test must start with active output.
        # If nothing was emitted after the trigger, last already proves this.
        prior = None
        if stop.get("last_before") is not None:
            prior = number(stop, "last_before", kind, integer=True)
        elif trigger is not None and last is not None and last < trigger:
            prior = last
        else:
            missing.append(kind + ".last_before 缺项，复测时记录触发前的末个非零样本")
        if any(n is not None and n < 0 for n in (trigger, prior, last, zero)):
            failures.append(kind + " 相对样本为负")
        if prior is not None:
            if trigger is not None and prior >= trigger:
                failures.append(kind + ".last_before 未早于触发")
            elif trigger is not None and trigger - prior > BLOCK:
                missing.append(f"{kind} 触发前 {BLOCK} 点内无非零证据，需在有输出时重测")
            if last is not None and (prior > last or (trigger is not None and last < trigger and prior != last)):
                failures.append(kind + ".last_before 与末个非零样本矛盾")
            if zero is not None and prior >= zero:
                failures.append(kind + ".last_before 未早于归零")
        if trigger is not None and last is not None and last - trigger >= limit:
            failures.append(kind + " 归零期限到达时仍有非零样本")
        if last is not None and zero is not None and last >= zero:
            failures.append(kind + " 末个非零样本未早于归零")
        delay = zero - trigger if trigger is not None and zero is not None else None
        if delay is not None and not 0 <= delay <= limit:
            failures.append(f"{kind} 归零不在触发后 0–{limit} 样本内")
        # A clock mixed with a zero sentinel can leak through subtraction.
        # Bound only the displayed offsets to the widest V5 observation window.
        offsets = dict(last_before_offset=prior, last_offset=last, delay_samples=zero)
        hidden = []
        for key, sample in offsets.items():
            distance = sample - trigger if sample is not None and trigger is not None else None
            if distance is not None and not -BLOCK <= distance <= 2 * RATE:
                hidden.append(key)
                distance = None
            offsets[key] = distance
        stop_checks[kind] = dict(**offsets, hidden_offsets=hidden, limit_samples=limit,
                                 verdict=checkpoint("V5"))
    # V10 requires V5 even when the independent fault checks succeeded.
    gates["V10"] = min(gates["V5"], gates["V10"], key=VERDICTS.index)
    verdict = "FAIL" if failures else "EVIDENCE_MISSING" if missing else "SIMULATED_PASS"
    result = dict(mode=SIMULATED, board=board, issue=issue, verdict=verdict,
                  failures=failures, missing=missing, gates=gates, stop_checks=stop_checks,
                  retest_rule=template["retest_rule"])
    if points:
        result["calibration_band"] = dict(peak_hz=peak, points=points,
                                          verdict=min(points.values(), key=VERDICTS.index))
    else:
        result["retest_rule"] += " 单点演练未注明频率，重复复检不证明全频带覆盖。"
    return result


def retest(record_in):
    return assess(record_in)["verdict"]


def assert_anonymous(record_in):
    """Reject keys that could carry identity, absolute time or audio."""
    stack = [record_in]
    while stack:
        node = stack.pop()
        if isinstance(node, dict):
            for key, value in node.items():
                if str(key).lower() in FORBIDDEN_KEYS:
                    raise Refused("匿名记录含禁止字段（身份、绝对时间、位置或音频）")
                stack.append(value)
        elif isinstance(node, (list, tuple)):
            stack.extend(node)
    return True
