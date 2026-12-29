"""Command line: python3 -m host.evaluate demo | track | probe | resonance | recompute records.csv | bench --board B --issue N

Output goes to stdout, or with --output to a new file created exclusively inside the
system temporary directory. Existing files, docs/ and measurements.csv are never written.
Exit 0 means the calculation finished. Check the simulated verdict separately.
Exit 1 means rejected input, including duplicate --commit or --recovery in report.
Exit 2 means a usage error or a refused output path. In bench, specifying --board,
--issue or --commit more than once is a usage error. A target --peak-hz can only be specified once
in demo, probe, resonance, bench and recompute.
Rejections never echo cell values, configuration values or file system paths.
A rejected --retest record is located by its input index only.
"""
import argparse
import csv
from decimal import Decimal, InvalidOperation
from functools import partial
import io
import json
from pathlib import Path
import sys
import tempfile

from .attenuation import FIELDS, InvalidHeader, MissingField, header_problems
from .bench import BOARDS, ISSUES, Refused, assert_anonymous, peak_label, precheck, record
from .report import VARIANTS, calibration_target, generate, review_batch, review_bench
from .groups import MixedConfiguration, summarize
from .demo import rehearsal, render as render_demo

# Any of these from one input refuses the whole command; no usable subset is reported.
REJECTED = (InvalidHeader, MissingField, MixedConfiguration, Refused, ValueError, csv.Error,
            KeyError, TypeError, AttributeError, OSError, RecursionError)


def refusal(error):
    """Static, content-free message for a rejected input."""
    if isinstance(error, (InvalidHeader, MissingField, MixedConfiguration, Refused)):
        return str(error)
    if isinstance(error, (ValueError, csv.Error, RecursionError)):
        return "记录无法解析、含禁止字段或声称实机通过"
    if isinstance(error, (KeyError, TypeError, AttributeError)):
        return "记录结构不符"
    return "无法读取输入或新建输出"


class AnonymousParser(argparse.ArgumentParser):
    def __init__(self, *args, formatter_class=argparse.HelpFormatter, **kwargs):
        # From 3.14 both constructors can probe stdout before we even
        # parse --output. Either probe can fail on a closed stream.
        if sys.version_info >= (3, 14):
            kwargs["color"] = False
            formatter_class = partial(formatter_class, color=False)
        super().__init__(*args, formatter_class=formatter_class, **kwargs)

    def error(self, message):
        # argparse embeds unknown arguments, paths and invalid values in message.
        write_line(sys.stderr, self.format_usage().rstrip("\n"))
        self.exit(2, "参数有误，请用 --help 核对命令和选项。")

    def exit(self, status=0, message=None):
        if message:
            write_line(sys.stderr, message.rstrip("\n"))
        raise SystemExit(status)

    def print_help(self, file=None):
        if not write_line(sys.stdout if file is None else file, self.format_help().rstrip("\n")):
            self.exit(2, "拒绝写入: 标准输出不可用")


class Once(argparse.Action):
    """Target options bind to one value. Repeating a binding is a usage error."""

    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest, None) is not None:
            parser.exit(2, f"{self.option_strings[0]} 只能指定一次\n")
        setattr(namespace, self.dest, values)


def load_rows(source):
    """Read CSV text from a path or stdin and validate the header before any DictReader."""
    if source == "-":
        text = sys.stdin.read()
    else:
        text = Path(source).read_text(encoding="utf-8-sig")
    reader = csv.reader(io.StringIO(text, newline=""), strict=True)
    names = next(reader, None)
    if names is None:
        raise InvalidHeader(["空输入"])
    problems = header_problems(names)
    if problems:
        raise InvalidHeader(problems)
    rows = []
    for values in reader:
        if not any(value.strip() for value in values):
            continue
        if len(values) != len(names):
            raise InvalidHeader([f"列数不符:第{reader.line_num}行"])
        rows.append(dict(zip(names, values)))
    return rows


def refuse_output(path):
    if not path:
        return "需提供输出文件名"
    resolved = Path(path).resolve()
    temp = Path(tempfile.gettempdir()).resolve()
    if temp not in resolved.parents:
        return "仅允许系统临时目录"
    if resolved.name == "measurements.csv" or "docs" in resolved.parts:
        return "正式测量表或 docs/ 不写入"
    return None


def render(report):
    lines = [f"mode: {report['mode']}  目标: {report['target']}  结论: {report['verdict']}  最差点: {report['worst_position']}"]
    lines.append(report["next_step"])
    for name, entry in report["positions"].items():
        for cause in entry["failures"] + entry["warnings"]:
            lines.append(f"  {name} · {cause}")
    peak = report["peak_check"]
    labels = []
    if peak["requested_hz"]:
        labels.append(f"指定主频 {peak['requested_hz']} Hz")
    if peak["plan_hz"]:
        labels.append(f"计划主频 {peak['plan_hz']} Hz")
    if not labels:
        labels.append("未指定主频，可加 --peak-hz 核对目标")
    if peak["off_range_hz"]:
        low, high = peak["off_range_hz"]
        labels.append(f"有效组关窗主峰 {low} Hz" if low == high else f"有效组关窗主峰 {low}–{high} Hz")
    else:
        labels.append("无有效组可核对")
    if peak["mismatched"]:
        labels.append(f"{peak['mismatched']} 组主频待核")
    lines.append(" · ".join(labels))
    for group in report["frequency_conflict"]:
        before, after = group["off_peaks_hz"]
        lines.append(f"  核对 {group['point']}/{group['event']}/{group['group']} 关前 {before} Hz，关后 {after} Hz")
    for result in report["groups"]:
        key = result["key"]
        parts = []
        for band in ("narrow", "wide"):
            value = result[band + "_db"]
            reading = "None" if value is None else format(value, "+.2f")
            if band in result["rise_bands"]:
                reading += "（增噪>3dB）" if result["valid"] else "（疑似增噪>3dB）"
            if band == "narrow" and result["v3_group_failure"]:
                reading += "（V3单组<3dB）"
            parts.append(band + "=" + reading)
        state = "有效" if result["valid"] else "无效"
        if result["power_issues"]:
            details = (f"{'、'.join(windows)}{issue}" for issue, windows in result["power_issues"].items())
            state = "功率待核（" + "，".join(details) + "）"
        if result["peak_mismatch"]:
            before, after = result["off_peaks_hz"]
            state = (state + "，" if result["power_issues"] else "") + f"主频待核（关前 {before} Hz，关后 {after} Hz）"
        lines.append(f"  {key[4]}/{key[5]}/{key[6]} {state} " + ", ".join(parts)
                     + (f"  原因: {'; '.join(result['reasons'])}" if result["reasons"] else ""))
    for name, entry in report["positions"].items():
        pending = sum(bool(g["power_issues"]) for g in entry["groups"])
        count = f"有效组 {entry['valid_groups']}"
        if pending:
            count = f"计入衰减 {entry['valid_groups']} 组，其中 {pending} 组功率待核"
        mismatched = sum(bool(g["peak_mismatch"]) for g in entry["groups"])
        if mismatched:
            if not pending:
                count = f"计入衰减 {entry['valid_groups']} 组"
            count += f"，{mismatched} 组主频待核"
        lines.append(f"{name} [{entry['role']}] {count} 事件 {entry['events']} "
                     f"中位 窄带 {entry['median_narrow_db']} 宽带 {entry['median_wide_db']} "
                     f"最差组 {entry['worst_group']} 结论 {entry['verdict']}")
        if entry["invalid_reasons"]:
            lines.append(f"  无效原因: {entry['invalid_reasons']}")
        if entry["missing_evidence"]:
            lines.append(f"  缺证据: {entry['missing_evidence']}")
    lines.append("以上为合成数据的模拟结果，不代表实机或现场通过。")
    return "\n".join(lines)


def write_line(stream, text):
    # A missing stderr must never fall back to stdout and corrupt JSON.
    try:
        if stream is None or getattr(stream, "closed", False):
            return False
        if (stream is sys.__stdout__ or stream is sys.__stderr__) and not stream.isatty():
            # Own the buffer, not the redirected descriptor. A failed flush
            # must not be retried by Python at shutdown (exit code 120).
            stream.flush()
            with open(stream.fileno(), "w", encoding="utf-8", closefd=False) as output:
                print(text, file=output)
        else:
            if hasattr(stream, "reconfigure"):
                stream.reconfigure(encoding="utf-8")
            print(text, file=stream, flush=True)
        return True
    except (OSError, ValueError):
        return False


def emit(args, text, notice=None):
    if args.output is None and write_line(sys.stdout, text):
        return 0
    if notice:
        write_line(sys.stderr, notice)
    if args.output is None:
        write_line(sys.stderr, "拒绝写入: 标准输出不可用")
        return 2
    try:
        reason = refuse_output(args.output)
        if not reason:
            with open(args.output, "x", encoding="utf-8", newline="\n") as stream:
                stream.write(text + "\n")
            return 0
    except FileExistsError:
        reason = "不覆盖已有文件"
    except (OSError, RuntimeError, ValueError):
        # Path resolution (including symlink loops) is an output error too.
        reason = "无法新建文件"
    write_line(sys.stderr, "拒绝写入: " + reason)
    return 2


def render_bench(data, issue, board):
    pre = data["precheck"]
    lines = [f"mode: {pre['mode']}  Issue {issue}: {pre['purpose']}",
             f"板型 {board}  固件 {pre['firmware']}",
             "配置: " + ", ".join(f"{k}={v}" for k, v in pre["config"].items()),
             "布局: " + ", ".join(f"{p['point']}({p['offset_cm'] if p['offset_cm'] is not None else '室内对照'}) {p['role']}"
                                   for p in pre["layout"]),
             "预检（实测列恒为 待实测）:"]
    for item in pre["items"]:
        lines.append(f"  {item['code']} {item['item']} | 模拟: {item['simulated']} | 实测: {item['real']} | 证据: {item['evidence']}")
    lines.append("时间线（相对样本，16 kHz）:")
    for row in pre["timeline"]:
        lines.append(f"  {row['check']} {row['step']} @ {row['sample']} ({row['seconds']} s) | {row['expected']} | 模拟: {row['simulated']} | 实测: {row['real']}")
    if "peak_hz" in pre["config"]:
        points = list(dict.fromkeys(r["hz"] for r in pre["calibration"]))
        lines.extend([
            f"目标 {pre['config']['peak_hz']} Hz，共 {len(points)} 个频点，每点 3 次，共 {len(pre['calibration'])} 次。",
            "计划频点（Hz） " + "、".join(points),
            "仅作离线演练。使用 --json 获取空白读数位，按频点和次数填入合成读数，再用 --retest 复检。",
            "每次突出度至少 10 dB，每点幅值极差至多 2 dB、最短相位包络弧至多 20°。不提高音量补信噪比。",
        ])
    else:
        lines.append("单点演练未注明频率，不证明全频带覆盖。可加 --peak-hz 93 生成逐点计划。")
        lines.append("calibration (SIMULATED): " + json.dumps(pre["calibration"]))
    for section in ("resources", "stops"):
        lines.append(section + " (SIMULATED): " + json.dumps(pre[section]))
    lines.append("缺项: " + "; ".join(pre["missing"]))
    lines.append("重测判定: " + pre["retest_rule"])
    lines.append("结论: " + pre["verdict"])
    lines.append("合成记录样例 (" + data["record"]["source"] + "):")
    lines.append(",".join(FIELDS))
    for row in data["record"]["rows"]:
        lines.append(",".join(str(row[name]) for name in FIELDS))
    lines.append("以上为合成数据的模拟结果，不代表实机或现场通过。")
    return "\n".join(lines)


def unique_fields(pairs):
    data = dict(pairs)
    if len(data) != len(pairs):
        raise Refused("记录含重复字段")
    return data


def reject_constant(_):
    raise Refused("记录含非标准 JSON 数值")


def read_object(path):
    try:
        # Keep the written digits. A just-failing reading can round to a passing float.
        data = json.loads(Path(path).read_text(encoding="utf-8-sig"), parse_float=Decimal,
                          object_pairs_hook=unique_fields, parse_constant=reject_constant)
    except InvalidOperation:
        raise Refused("记录数值超出范围") from None
    if not isinstance(data, dict):
        raise Refused("需要 JSON 对象")
    return data


def review_retests(paths, board, issue, commit, peak=None):
    """Review every record with the full single-record rules before anything is emitted."""
    results = []
    for index, path in enumerate(paths, 1):
        try:
            result = review_bench(read_object(path), board, issue, commit)
            if index == 1 and peak is None:
                peak = calibration_target(result)
            if peak != calibration_target(result):
                raise Refused("校准计划与目标不符，请分开复检")
            results.append(result)
        except REJECTED as error:
            raise Refused(f"--retest {index}: {refusal(error)}") from None
    return results


def main(argv=None):
    parser = AnonymousParser(prog="host.evaluate", description=__doc__,
                             formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--json", action="store_true", help="输出 JSON")
    parser.add_argument("--output", help="仅在系统临时目录排他新建文件；默认只输出到 stdout")
    common = AnonymousParser(add_help=False)
    common.add_argument("--json", action="store_true", default=argparse.SUPPRESS, help=argparse.SUPPRESS)
    common.add_argument("--output", default=argparse.SUPPRESS, help=argparse.SUPPRESS)
    sub = parser.add_subparsers(dest="command", required=True)
    cmd = sub.add_parser("demo", parents=[common], help="静默演练补证、可能有效与停测",
                         description="只用内置合成数据，无需设备或表格。可加 --json 或 --output。")
    cmd.add_argument("--peak-hz", action=Once, metavar="HZ",
                     help="演练 90–110 Hz 目标与容差边界，最多三位小数。例如 demo --peak-hz 93")
    cmd.add_argument("--variant", choices=sorted(VARIANTS), action=Once,
                     help="配合 --peak-hz 选择形态，默认为 adv 独立版")
    cmd = sub.add_parser("track", parents=[common], help="静默复核单峰确认、撤回和重获",
                         formatter_class=argparse.RawDescriptionHelpFormatter,
                         description="默认用合成示例。可选本地整数 PCM WAV，按 16 kHz 跟踪 6–60 秒。\n"
                                     "需要 C++17，可加 --json 或 --output。不采集、不播放，请保持静音。\n"
                                     "仅限主机诊断，不能代替台架或现场验收。",
                         epilog="转换时先留足前后滤波所需的原始帧。省略 --duration 时，分析时长按 0.2 秒向下取整。\n"
                                "报告注明原采样率、声道和实际分析起止，分列滤波所用的前后帧和未用尾帧。")
    cmd.add_argument("--wav", action=Once, metavar="FILE", help="16 或 24 位，单声道或双声道")
    cmd.add_argument("--resample", action="store_true", help="允许将 44.1 或 48 kHz 低通转换到 16 kHz。"
                     "转换需起止两侧各约 3 毫秒的原始帧，可能影响确认和撤回。")
    cmd.add_argument("--channel", action=Once, choices=("left", "right"), help="双声道默认取左声道")
    cmd.add_argument("--start", action=Once, metavar="S", help="文件内秒数，最多一位小数。默认 0，转换时最早和默认均为 0.1")
    cmd.add_argument("--duration", action=Once, metavar="S", help="指定 WAV 分析时长 6–60 秒，按 0.2 秒递增，最多一位小数。"
                     "帧数不足时拒绝，不缩短片段。")
    cmd = sub.add_parser("probe", parents=[common], help="静默对照真实校准逻辑与三次复核",
                         description="主机模拟声路与拍频，不接设备。需 C++17 工具链，可加 --json 或 --output。")
    cmd.add_argument("--peak-hz", action=Once, metavar="HZ",
                     help="模拟 90–110 Hz 目标，最多三位小数，默认 99.1")
    cmd = sub.add_parser("resonance", parents=[common], help="静默复核校准后失锁和声路拖尾",
                         description="C++17 主机模拟，默认用五个场景解释校准和控制。可加 --json 或 --output。")
    group = cmd.add_mutually_exclusive_group()
    group.add_argument("--peak-hz", action=Once, metavar="HZ", help="90–110 Hz，最多三位小数，默认 93")
    group.add_argument("--matrix", action="store_true", help="固定的 444 条校准至控制路径")
    group.add_argument("--reference", action="store_true", help="已知模型对照，跳过校准，复核停机和余响")
    study = cmd.add_mutually_exclusive_group()
    study.add_argument("--reconstruct", action="store_true", help="配对比较已有校准片段的回声预测，可与 --peak-hz 或 --matrix 同用")
    study.add_argument("--ramp-check", action="store_true", help="比较冻结预测与渐入后一次校正，可与 --peak-hz 或 --matrix 同用")
    cmd = sub.add_parser("recompute", parents=[common], help="按表头复算关-开-关功率并按 V3/V4 汇总")
    cmd.add_argument("source", help="CSV 路径或 - (stdin)")
    cmd.add_argument("--unit", choices=("linear", "db"), default="linear")
    cmd.add_argument("--peak-hz", action=Once, metavar="HZ",
                     help="核对 90–110 Hz 内的预期主频，最多三位小数。省略时仅从标准计划读取目标")
    cmd = sub.add_parser("bench", parents=[common], help="生成匿名台架预检与合成记录样例")
    cmd.add_argument("--board", choices=sorted(BOARDS), required=True, action=Once)
    cmd.add_argument("--issue", choices=sorted(ISSUES), required=True, action=Once)
    cmd.add_argument("--retest", action="append", metavar="FILE",
                     help="每份 JSON 台架记录各用一个 --retest，按序号保留，批次取最差")
    cmd.add_argument("--commit", action=Once, help="绑定完整固件提交号")
    cmd.add_argument("--peak-hz", action=Once, metavar="HZ",
                     help="按 90–110 Hz 内主峰生成逐点校准计划或核对复检目标，最多三位小数")
    cmd = sub.add_parser("report", parents=[common], help="逐板逐形态输出 V1–V17 离线 JSON")
    cmd.add_argument("--commit", required=True, action="append", help="预期完整固件提交号")
    cmd.add_argument("--recovery", action="append", help="tests/integration 生成的联合故障 JSON")
    group = cmd.add_mutually_exclusive_group()
    group.add_argument("--templates", action="store_true", help="三形态使用内置合成台架模板")
    group.add_argument("--bench", action="append", nargs=2, metavar=("VARIANT", "FILE"),
                       help="adv、atom 或 launcher 及其绑定提交的台架 JSON，可重复")
    args = parser.parse_args(argv)
    try:
        if args.command == "demo":
            demo = rehearsal(peak_hz=args.peak_hz, variant=args.variant)
            text = json.dumps(demo, ensure_ascii=False, indent=2) if args.json else render_demo(demo)
            return emit(args, text, demo["scope"])
        if args.command == "track":
            from . import track
            if args.wav is None and (args.resample or args.channel is not None
                                     or args.start is not None or args.duration is not None):
                parser.error("文件选项需要 --wav")
            report = track.replay(args.wav, args.channel, args.start, args.resample, args.duration)
            text = json.dumps(report, ensure_ascii=False, indent=2) if args.json else track.render(report)
            return emit(args, text, report["scope"])
        if args.command == "probe":
            from . import probe
            report = probe.rehearse(args.peak_hz)
            text = json.dumps(report, ensure_ascii=False, indent=2) if args.json else probe.render(report)
            return emit(args, text, report["scope"])
        if args.command == "resonance":
            if args.reconstruct or args.ramp_check:
                if args.reference:
                    parser.error("不能同时选择拟合和已知模型")
                if args.ramp_check:
                    from . import ramp as experiment
                else:
                    from . import reconstruction as experiment
                report = experiment.compare(args.peak_hz, args.matrix)
            else:
                from . import resonance as experiment
                report = experiment.compare(args.peak_hz, args.matrix, args.reference)
            text = json.dumps(report, ensure_ascii=False, indent=2) if args.json else experiment.render(report)
            return emit(args, text, report["scope"])
        if args.command == "recompute":
            report = summarize(load_rows(args.source), unit=args.unit, peak_hz=args.peak_hz)
            notice = report["next_step"] if report["action"] == "STOP" else None
            text = json.dumps(report, ensure_ascii=False, indent=2, default=str) if args.json else render(report)
            return emit(args, text, notice)
        if args.command == "report":
            if len(args.commit) != 1 or len(args.recovery or []) > 1:
                raise Refused("提交号与联合故障报告各只能指定一次")
            recovery = read_object(args.recovery[0]) if args.recovery else None
            inputs = [(name, read_object(path)) for name, path in args.bench or ()]
            report = generate(args.commit[0], recovery, inputs, args.templates)
            # Preserve the decision even when the JSON is redirected or refused.
            notice = report["next_step"]
            if report["action"] == "STOP":
                write_line(sys.stderr, notice)
                notice = None
                for stop in report["stop_sources"]:
                    write_line(sys.stderr, "  " + stop["source"] + "　" + "，".join(stop["failures"]))
            return emit(args, json.dumps(report, ensure_ascii=False, indent=2), notice)
        peak = peak_label(args.peak_hz) if args.peak_hz is not None else None
        if args.retest:
            results = review_retests(args.retest, args.board, args.issue, args.commit, peak)
            result = review_batch(results) if len(results) > 1 else results[0]
            if result["verdict"] == "FAIL":
                failed = "、".join(f"--retest {i}" for i, r in enumerate(results, 1) if r["verdict"] == "FAIL")
                # A long point-by-point report may be redirected or truncated.
                write_line(sys.stderr, f"请停测。{failed} 判 FAIL。{result['retest_rule']}")
            return emit(args, json.dumps(result, ensure_ascii=False, indent=2))
        data = dict(precheck=precheck(args.board, args.issue, args.commit, peak_hz=peak),
                    record=record(args.board, args.issue, commit=args.commit, peak_hz=peak))
        assert_anonymous(data)
        data["precheck"]["verdict"] = review_bench(data, args.board, args.issue, args.commit)["verdict"]
        if args.json:
            return emit(args, json.dumps(data, ensure_ascii=False, indent=2))
        return emit(args, render_bench(data, args.issue, args.board))
    except REJECTED as error:
        message = refusal(error)
    write_line(sys.stderr, "拒绝: " + message)
    if args.command == "report" or (args.command == "bench" and args.retest):
        check = "板型、形态与同提交集成版的目标、文件和配置"
        if args.command == "report" and args.recovery:
            check = check + "，并复核联合回放" if args.bench else "联合回放的提交、工作区及各形态记录"
        write_line(sys.stderr, f"本批无法判定，请先停测并保持静音。保留原记录和失败原因，核对{check}后再复检。")
    elif args.command == "recompute":
        write_line(sys.stderr, "无法复算，请先停测并保持静音，核对保护记录、配置和表格。")
    return 1


if __name__ == "__main__":
    sys.exit(main())
