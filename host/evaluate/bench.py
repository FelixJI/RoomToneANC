"""AC3: anonymous bench pre-check and record rehearsal for #7, #16, #30 and #32.

Everything produced here is SIMULATED. The generator never emits a real-device pass:
every record carries mode=SIMULATED, real items stay 待实测 until measured outside this
tool, and verdicts are limited to FAIL / EVIDENCE_MISSING / SIMULATED_PASS.
"""
from .attenuation import FIELDS
from .groups import SIMULATED

RATE = 16000
BLOCK = 128
VERDICTS = ("FAIL", "EVIDENCE_MISSING", "SIMULATED_PASS")
PENDING = "待实测"
STATUS = (PENDING, "SIMULATED_PASS", "FAIL", "UNVERIFIED")
FORBIDDEN_STATUS = ("PASS", "通过", "实测通过")
FORBIDDEN_KEYS = ("绝对时间", "时间戳", "timestamp", "设备id", "serial", "mac", "ssid", "音频", "wav",
                  "经度", "纬度", "地址")
BOARDS = {
    "cardputer_adv": dict(firmware="RoomToneANC-Cardputer-ADV.bin",
                          keys="Esc 单击急停；键盘选择校准、确认启用",
                          audio="板载麦克风与 ES8311；3.5 mm 静音插入，核实内置扬声器关闭"),
    "atoms3r_v1b_a166": dict(firmware="RoomToneANC-AtomS3R-A166.bin",
                             keys="输出中按下即停；静音时短按选择、长按确认",
                             audio="A166 板载麦克风拨到 ON，板载扬声器关闭，CTIA 座接 RCA"),
}
ISSUES = {
    "#7": "各板台架实测，板型与分工按 Issue 核对",
    "#16": "各板台架实测，板型与分工按 Issue 核对",
    "#30": "ADV 基线，含 Launcher 停止、退出与重入",
    "#32": "按板核对，禁止跨板拼组或移用结论",
}
LAYOUT = [("P0", 0, "目标耳位，独立复测设备"), ("PL", -20, "左偏约 20 cm"),
          ("PR", 20, "右偏约 20 cm"), ("P1", None, "室内另一常用位置")]


class Refused(ValueError):
    """Static, content-free refusals: real-pass claims or non-anonymous fields."""


def _item(code, item, simulated, evidence):
    return dict(code=code, item=item, simulated=simulated, real=PENDING, evidence=evidence)


def precheck(board, issue):
    """Anonymous pre-check list. Real column is always 待实测; only the simulated column is filled."""
    if board not in BOARDS or issue not in ISSUES:
        raise Refused("未知板型或 Issue")
    cfg = BOARDS[board]
    items = [
        _item("C1", "板型、固件提交、构建目标、编解码器配置与固件名一致",
              f"{board} / {cfg['firmware']} / 提交占位 <固件提交>", "构建记录与 SHA"),
        _item("C2", "校准代号绑定板型、音频配置、增益、音箱输入与摆位", "校准代号占位 <校准代号>", "校准日志"),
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
    return dict(
        mode=SIMULATED, issue=issue, purpose=ISSUES[issue], board=board, firmware=cfg["firmware"],
        config=dict(firmware_commit="<固件提交>", build_target=board, calibration="<校准代号>", volume="<音量档>",
                    gain_fixed="是", authorization="planning-only，实测须另行授权"),
        layout=[dict(point=p, offset_cm=o, role=r) for p, o, r in LAYOUT],
        items=items, timeline=rows,
        missing=[f"{r['check']} {r['step']}" for r in rows if r["real"] == PENDING],
        retest_rule=("任一 FAIL 阻止该板进入现场，保留触发与归零证据后整改重测；"
                     "缺项为 EVIDENCE_MISSING，不得以主机或模拟结果替代；全部仅有模拟证据时最多为 SIMULATED_PASS"),
        verdict="EVIDENCE_MISSING",
    )


def record(board, issue, event="SIM-E1", group=1, point="P0"):
    """Synthetic measurement record using the formal header, clearly marked as simulated."""
    precheck(board, issue)
    row = {name: "" for name in FIELDS}
    row.update(事件代号=event, 组号=str(group), 测点=point,
               相对横移_cm=str(dict((p, o) for p, o, _ in LAYOUT)[point] or 0), 板型=board,
               固件提交="<固件提交>", 校准代号="<校准代号>", 音量档="<音量档>", 增益固定="是",
               关前主峰_Hz="99.6", 关后主峰_Hz="99.6", 中心_Hz="99.6",
               关前窄带功率="1", 开启窄带功率="0.25", 关后窄带功率="1", 窄带衰减_dB="6.02",
               关前宽带功率="1", 开启宽带功率="0.5", 关后宽带功率="1", 宽带衰减_dB="3.01",
               关前突出度_dB="15", 关后突出度_dB="15", 有效时长每段_s="20", 掉块数="0", 保护原因="",
               有效性="有效", 备注=f"{SIMULATED} 合成样例，非实测")
    return dict(mode=SIMULATED, source="合成样例，非实测", rows=[row])


def retest(record_in):
    """Verdict over a bench record's items and timeline. Refuses real-pass claims."""
    if record_in.get("mode") != SIMULATED:
        raise Refused("禁止生成实机通过记录: 缺少 SIMULATED 标识")
    template = precheck(record_in["board"], record_in["issue"])
    for section in ("items", "timeline"):
        def fields(row):
            return {k: v for k, v in row.items() if k not in ("real", "simulated")}
        if [fields(i) for i in record_in.get(section, [])] != [fields(i) for i in template[section]]:
            return "EVIDENCE_MISSING"
    statuses = [i.get("real") for i in record_in.get("items", [])]
    statuses += [r.get("real") for r in record_in.get("timeline", [])]
    if any(s in FORBIDDEN_STATUS for s in statuses):
        raise Refused("禁止生成实机通过记录: 实测状态只能由台架流程填写")
    statuses += [i.get("simulated") for i in record_in.get("items", [])]
    statuses += [r.get("simulated") for r in record_in.get("timeline", [])]
    if "FAIL" in statuses:
        return "FAIL"
    if any(s != "SIMULATED_PASS" for s in statuses):
        return "EVIDENCE_MISSING"
    return "SIMULATED_PASS"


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
