"""Offline V1–V17 matrix. Never infer measurements from a simulated check."""
from . import bench
from .bench import Refused, SIMULATED, VERDICTS

VARIANTS = {"adv": (bench.ADV, "#16"), "atom": (bench.ATOM, "#7"), "launcher": (bench.ADV, "#30")}
FAIL, MISSING, PASS = VERDICTS
# Gates a bench record can qualify; a batch takes the worst record for each.
BENCH_GATES = ("V5", "V6", "V9", "V10")
# Evidence still needed to close the gate, independent of any partial simulation.
NEEDED = {
    "V1": "tests/tracker 识别与拒识",
    "V2": "tests/control 闭环衰减与撤出",
    "V3": "#8 目标耳位独立复算",
    "V4": "#8 邻点与房间对照",
    "V5": "台架与现场停止时间、声学尾音",
    "V6": "台架与现场各 30 min 有人监测",
    "V7": "required 同提交构建、工具链与内存记录",
    "V8": "tests/integration 三形态完整一致性回放",
    "V9": "本板实机资源与时序",
    "V10": "本板按键与故障保护",
    "V11": "60 s 静默等待、校准与重启实测",
    "V12": "单次模式跨界复现",
    "V13": "持续模式重捕获与故障撤权",
    "V14": "本机确认、取消、并发冲突与站点权限实测",
    "V15": "诊断、断网与慢读实测",
    "V16": "三形态镜像、布局、安装与切换恢复实测",
    "V17": "错包拒绝、掉电、首启失败与回退实测",
}


def review_bench(data, board, issue, commit):
    pre = data.get("precheck", data)
    if not isinstance(pre, dict) or pre.get("board") != board or pre.get("issue") != issue:
        raise Refused("预检与指定板型或 Issue 不符")
    result = bench.assess(pre, commit)
    if "precheck" in data:
        expected = bench.record(board, issue, commit=commit, peak_hz=pre["config"].get("peak_hz"))
        # assess verified the entire config against the current or legacy template.
        expected["rows"][0]["校准代号"] = pre["config"]["calibration"]
        if set(data) != {"precheck", "record"} or data["record"] != expected:
            raise Refused("合成样例与指定提交、板型或形态不符")
    return result


def calibration_target(result):
    return result.get("calibration_band", {}).get("peak_hz")


def review_batch(results):
    """Every retest of one target in input order. A later pass never drops an earlier fault or gap."""
    return dict(mode=SIMULATED, board=results[0]["board"], issue=results[0]["issue"],
                verdict=worst(r["verdict"] for r in results),
                gates={key: worst(r["gates"][key] for r in results) for key in BENCH_GATES},
                records=[dict(r, source=f"--retest {index}") for index, r in enumerate(results, 1)],
                retest_rule=results[0]["retest_rule"])


def recovery_rows(data, commit):
    if not isinstance(data, dict) or set(data) != {"schema", "commit", "dirty", "results"}:
        raise Refused("联合故障报告结构不符")
    if data["schema"] != "roomtone-recovery-v1" or data["commit"] != commit or data["dirty"] is not False:
        raise Refused("联合故障报告版本、提交不符或工作区不干净")
    if not isinstance(data["results"], list):
        raise Refused("联合故障结果须为列表")
    rows = {}
    for row in data["results"]:
        name = row.get("variant")
        if name not in VARIANTS or name in rows:
            raise Refused("联合故障形态未知或重复")
        rows[name] = row
    return rows


def recovery_result(name, row):
    launcher = name == "launcher"
    expected = dict(fault="cleanup_failed" if launcher else "interrupted",
                    active_slot=None if launcher else 0, old_token_rejected=True, muted=True)
    if row.keys() - {"variant", *expected}:
        raise Refused("联合故障结果含未知字段")
    failures, missing, observed, status = [], [], {}, {}
    for key, value in expected.items():
        if key not in row:
            status[key] = MISSING
            missing.append(key)
            continue
        actual = row[key]
        if key == "fault" and actual != value:
            raise Refused("联合故障类型与形态不符")
        if type(actual) is not type(value) or actual != value:
            status[key] = FAIL
            failures.append(f"{key} 与预期 {value} 不符")
        else:
            status[key] = PASS
        if status[key] == PASS or type(actual) is bool or (type(actual) is int and actual in (0, 1)):
            observed[key] = actual
    gates = {"V11": status["muted"], "V14": status["old_token_rejected"],
             "V16": worst([status["fault"], status["muted"]]),
             "V17": worst([status["fault"], status["active_slot"], status["muted"]])}
    if failures or missing:
        # A partial or contradictory joint replay cannot establish success.
        gates = {key: worst([verdict, MISSING]) for key, verdict in gates.items()}
    return dict(source=f"tests/integration/run.py roomtone-recovery-v1/{name}",
                verdict=FAIL if failures else MISSING if missing else PASS,
                failures=failures, missing=missing, observed=observed, gates=gates)


def worst(values):
    return min(values, key=VERDICTS.index, default=MISSING)


def matrix(name, commit, records, recovery, consistent):
    board, issue = VARIANTS[name]
    peak = calibration_target(records[0]) if records else None
    template = bench.precheck(board, issue, commit, peak_hz=peak)
    gates = {key: dict(simulated=MISSING, sources=[], missing=[need]) for key, need in NEEDED.items()}
    for key in BENCH_GATES:
        gates[key]["simulated"] = worst(r["gates"][key] for r in records)
        gates[key]["sources"] = [r["source"] for r in records]
        if not records:
            gates[key]["missing"].append("未提供本形态的 bench 记录")
    if consistent:
        gates["V8"].update(simulated=PASS, sources=["tests/integration/run.py roomtone-recovery-v1"], missing=[])
    subchecks = {"V11": "故障恢复后静音", "V14": "旧令牌拒绝",
                 "V16": "退出清理失败后静音" if name == "launcher" else "更新断链后静音",
                 "V17": "无自刷槽位且静音" if name == "launcher" else "断链后活动槽不变且静音"}
    for key, verdict in recovery["gates"].items():
        if recovery["observed"] or recovery["failures"]:
            gates[key].update(simulated=worst([verdict, MISSING]), sources=[recovery["source"]],
                              subcheck=dict(item=subchecks[key], simulated=verdict))
        else:
            gates[key]["missing"].append("未提供本形态的联合故障结果")
    if name == "launcher":
        gates["V17"]["not_applicable"] = "Launcher 不自刷，独立版备用槽写入与回滚不适用"
        gates["V17"]["missing"][0] = "Launcher 禁止自刷与恢复实测"
    else:
        gates["V16"]["not_applicable"] = "独立版无 Launcher 退出与返回菜单流程"
    # The real column remains missing even for a complete simulated matrix.
    verdict = worst([recovery["verdict"], *(r["verdict"] for r in records),
                     *(g["simulated"] for g in gates.values())])
    return dict(board=board, firmware=template["firmware"], config=template["config"],
                bench=records, recovery=recovery, gates=gates, verdict=verdict, real=MISSING)


def generate(commit, recovery=None, inputs=(), templates=False):
    bench.check_commit(commit)
    rows = recovery_rows(recovery, commit) if recovery is not None else {}
    results = {name: recovery_result(name, rows.get(name, {})) for name in VARIANTS}
    consistent = all(r["verdict"] == PASS for r in results.values())
    records = {name: [] for name in VARIANTS}
    if templates:
        for name, (board, issue) in VARIANTS.items():
            result = bench.assess(bench.precheck(board, issue, commit), commit)
            records[name].append(dict(result, source=f"host.evaluate bench {issue} 内置模板"))
    for index, (name, data) in enumerate(inputs, 1):
        if name not in VARIANTS or templates:
            raise Refused("台架形态未知或与内置模板混用")
        board, default_issue = VARIANTS[name]
        issue = data.get("precheck", data).get("issue")
        if issue != default_issue and (issue != "#32" or name == "launcher"):
            raise Refused("台架任务与指定形态不匹配")
        result = review_bench(data, board, issue, commit)
        if records[name] and calibration_target(records[name][0]) != calibration_target(result):
            raise Refused("同一形态的校准计划不一致，请分开复检")
        records[name].append(dict(result, source=f"--bench {index} {name} {issue}"))
    variants = {name: matrix(name, commit, records[name], results[name], consistent) for name in VARIANTS}
    verdict = worst(v["verdict"] for v in variants.values())
    # Use the assessed sources, not gate counts. An original FAIL can stand
    # alone even when every individual gate now passes.
    stops = []
    for name, variant in variants.items():
        for record in variant["bench"]:
            if record["verdict"] == FAIL:
                stops.append(dict(source=record["source"], failures=record["failures"]))
        if variant["recovery"]["verdict"] == FAIL:
            stops.append(dict(source=f"--recovery {name}", failures=variant["recovery"]["failures"]))
    if verdict == FAIL:
        action = "STOP"
        next_step = "请停测并保持静音。离线检查失败，保留原记录，排查原因后另存复检结果。禁止上板或进入现场。"
    else:
        action = "RECHECK"
        next_step = "证据不足。按各形态的 missing 列表补证，实测须另获授权。离线报告不代表准入。"
    return dict(mode=SIMULATED, verdict=verdict, action=action, next_step=next_step, stop_sources=stops,
                real=MISSING, commit=commit, variants=variants)
