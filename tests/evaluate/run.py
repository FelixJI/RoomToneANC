"""Exercise the offline measurement rehearsal from the repository root.

python3 tests/evaluate/run.py -v
Synthetic data only: fixed hand-computed values, temporary directories, no device access.
The formal docs/measurements.csv must stay byte-identical throughout.
"""
import csv
import io
import json
import math
import os
from pathlib import Path
import runpy
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "host"))
from evaluate import bench, report  # noqa: E402
from evaluate.attenuation import FIELDS, InvalidHeader, MissingField, attenuation, parse_power  # noqa: E402
from evaluate.groups import CONFIG, MixedConfiguration, evaluate_groups, summarize  # noqa: E402

TABLE = ROOT / "docs" / "measurements.csv"
ENV = {**os.environ, "PYTHONIOENCODING": "utf-8", "PYTHONUTF8": "1"}
EXPECTED_NARROW = 10 * math.log10(1 / 0.25)   # +6.0206 dB, independent of the tool
EXPECTED_WIDE = 10 * math.log10(1 / 0.5)      # +3.0103 dB


def make_row(**overrides):
    row = {name: "" for name in FIELDS}
    row.update(事件代号="E1", 组号="1", 测点="P0", 相对横移_cm="0", 板型="boardA", 固件提交="abc1234",
               校准代号="cal1", 音量档="3", 增益固定="是", 关前主峰_Hz="99.6", 关后主峰_Hz="99.6", 中心_Hz="99.6",
               关前窄带功率="1", 开启窄带功率="0.25", 关后窄带功率="1", 窄带衰减_dB="",
               关前宽带功率="1", 开启宽带功率="0.5", 关后宽带功率="1", 宽带衰减_dB="",
               关前突出度_dB="15", 关后突出度_dB="15", 有效时长每段_s="20", 掉块数="0", 保护原因="",
               有效性="", 无效原因="", 备注="SIMULATED 合成")
    row.update(overrides)
    return row


def to_csv(rows):
    buffer = io.StringIO()
    writer = csv.DictWriter(buffer, fieldnames=FIELDS, lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)
    return buffer.getvalue()


def cli(*args, stdin=None):
    return subprocess.run([sys.executable, "-m", "host.evaluate", *args], input=stdin, capture_output=True,
                          text=True, encoding="utf-8", env=ENV, cwd=ROOT)


def qualified(event, group, point, narrow_on=0.25, wide_on=0.5):
    offset = {"P0": "0", "PL": "-20", "PR": "20", "P1": "40"}[point]
    return make_row(事件代号=event, 组号=str(group), 测点=point, 相对横移_cm=offset,
                    开启窄带功率=str(narrow_on), 开启宽带功率=str(wide_on))


def peaks(row, before, after=None, center=None):
    after = before if after is None else after
    return dict(row, 关前主峰_Hz=str(before), 关后主峰_Hz=str(after),
                中心_Hz=str((before + after) / 2 if center is None else center))


def qualified_set():
    rows = []
    for point in ("P0", "PL", "PR", "P1"):
        rows += [qualified("E1", 1, point), qualified("E1", 2, point), qualified("E2", 1, point)]
    return rows


class Attenuation(unittest.TestCase):
    def test_reference_powers_give_plus_six_db(self):
        out = attenuation(make_row())
        self.assertAlmostEqual(out["narrow_db"], EXPECTED_NARROW, places=9)
        self.assertAlmostEqual(out["narrow_db"], 6.02, places=2)
        self.assertAlmostEqual(out["wide_db"], EXPECTED_WIDE, places=9)
        self.assertTrue(out["valid"], out["reasons"])
        self.assertGreater(out["narrow_db"], 0, "正号表示改善")

    def test_db_inputs_convert_back_to_linear(self):
        row = make_row(关前窄带功率="0dB", 开启窄带功率="-6.0206", 关后窄带功率="0 dB",
                       关前宽带功率="10 db", 开启宽带功率="6.9897dB", 关后宽带功率="10dB")
        out = attenuation(row, unit="db")
        self.assertTrue(out["valid"], out["reasons"])
        self.assertAlmostEqual(out["narrow_db"], EXPECTED_NARROW, places=3)
        self.assertAlmostEqual(out["wide_db"], EXPECTED_WIDE, places=3)
        self.assertEqual(parse_power("触底"), (0.0, True))
        self.assertEqual(parse_power(""), (0.0, True))
        self.assertEqual(parse_power("nan"), (0.0, True))
        self.assertEqual(parse_power("inf"), (0.0, True))
        self.assertEqual(parse_power("-1"), (0.0, True))

    def test_zero_and_floor_values(self):
        on = attenuation(make_row(开启窄带功率="0"))
        self.assertFalse(on["valid"])
        self.assertIsNone(on["narrow_db"], "零值不得给出数值衰减")
        self.assertIn("narrow开启窗零值,仅报测量下限", on["reasons"])
        pre = attenuation(make_row(关前宽带功率="触底"))
        self.assertFalse(pre["valid"])
        self.assertIn("wide关窗零值或触底", pre["reasons"])
        self.assertIsNone(pre["wide_db"])

    def test_non_finite_values(self):
        for field, value in (("关后主峰_Hz", "nan"), ("有效时长每段_s", "inf"), ("关前突出度_dB", "-inf")):
            out = attenuation(make_row(**{field: value}))
            self.assertFalse(out["valid"])
            self.assertIn("非有限值", out["reasons"])
        bad = attenuation(make_row(中心_Hz="abc"))
        self.assertFalse(bad["valid"])
        self.assertEqual(bad["reasons"], ["无法解析:中心_Hz"], "只报字段名，不回显单元格内容")

    def test_missing_column(self):
        row = make_row()
        del row["关后宽带功率"]
        with self.assertRaises(MissingField) as caught:
            attenuation(row)
        self.assertEqual(str(caught.exception), "关后宽带功率")

    def test_gain_protection_drops_duration(self):
        self.assertIn("增益变化", attenuation(make_row(增益固定="否"))["reasons"])
        self.assertIn("增益变化", attenuation(make_row(增益固定=""))["reasons"])
        self.assertIn("保护触发", attenuation(make_row(保护原因="急停"))["reasons"])
        self.assertNotIn("急停", " ".join(attenuation(make_row(保护原因="急停"))["reasons"]))
        self.assertIn("掉块", attenuation(make_row(掉块数="1"))["reasons"])
        self.assertFalse(attenuation(make_row(掉块数="1"))["valid"])
        for seconds, valid in (("10", False), ("20", True), ("9.99", False), ("20.01", False), ("0", False)):
            out = attenuation(make_row(有效时长每段_s=seconds))
            self.assertEqual(out["valid"], valid, seconds)
            self.assertEqual("时长" in out["reasons"], not valid, seconds)

    def test_threshold_equalities(self):
        self.assertTrue(attenuation(make_row(关后主峰_Hz="99.8", 中心_Hz="99.7"))["valid"], "频差恰 0.2 Hz")
        self.assertIn("频差>0.2Hz", attenuation(make_row(关后主峰_Hz="99.81", 中心_Hz="99.705"))["reasons"])
        edge = 10 ** -0.2   # exactly 2 dB below the pre window
        self.assertTrue(attenuation(make_row(关后窄带功率=str(edge)))["valid"], "基线差恰 2 dB")
        self.assertIn("narrow基线差>2dB", attenuation(make_row(关后窄带功率=str(10 ** -0.21)))["reasons"])
        self.assertTrue(attenuation(make_row(关前突出度_dB="10"))["valid"], "突出度恰 10 dB")
        self.assertIn("突出度<10dB", attenuation(make_row(关前突出度_dB="9.99"))["reasons"])

    def test_center_frequency(self):
        self.assertIn("中心频率", attenuation(make_row(中心_Hz="100.5"))["reasons"])
        for hz in ("90", "93", "94", "106", "110"):
            out = attenuation(make_row(关前主峰_Hz=hz, 关后主峰_Hz=hz, 中心_Hz=hz))
            self.assertTrue(out["valid"], (hz, out["reasons"]))
            self.assertAlmostEqual(out["narrow_db"], EXPECTED_NARROW)
        for hz, edge, inner in (("89.999", "90", "90.001"), ("110.001", "110", "109.999")):
            self.assertIn("中心频率", attenuation(make_row(关前主峰_Hz=edge, 关后主峰_Hz=edge, 中心_Hz=hz))["reasons"])
            for pre, post in ((hz, inner), (inner, hz)):
                out = attenuation(make_row(关前主峰_Hz=pre, 关后主峰_Hz=post, 中心_Hz=edge, 开启窄带功率="4"))
                self.assertFalse(out["valid"])
                self.assertIn("关闭窗主峰超出90–110Hz", out["reasons"])
                self.assertLess(out["narrow_db"], -3)  # stop evidence survives rejection

    def test_recorded_values_are_cross_checked(self):
        self.assertIn("narrow衰减记录不符", attenuation(make_row(窄带衰减_dB="-6.02"))["reasons"], "错误符号须被拒绝")
        self.assertIn("narrow衰减记录不符", attenuation(make_row(窄带衰减_dB="nan"))["reasons"])
        self.assertIn("narrow衰减记录不符", attenuation(make_row(窄带衰减_dB="abc"))["reasons"])
        self.assertTrue(attenuation(make_row(窄带衰减_dB="6.02", 宽带衰减_dB="3.01"))["valid"])
        self.assertIn("记录标无效", attenuation(make_row(有效性="无效"))["reasons"])
        reasons = attenuation(make_row(增益固定="否", 有效性="有效"))["reasons"]
        self.assertIn("有效性记录不符", reasons)

    def test_row_is_not_mutated(self):
        row = make_row()
        before = dict(row)
        attenuation(row)
        self.assertEqual(row, before)

    def test_extra_duplicate_or_sensitive_columns_are_refused(self):
        row = make_row()
        row["备注2"] = "x"
        with self.assertRaises(InvalidHeader) as caught:
            attenuation(row)
        self.assertEqual(caught.exception.problems, ["未知列:#29"])
        row = make_row()
        row["设备ID"] = "x"
        with self.assertRaises(InvalidHeader) as caught:
            attenuation(row)
        self.assertEqual(caught.exception.problems, ["敏感列:#29"])
        row = make_row()
        del row["掉块数"]
        with self.assertRaises(MissingField) as caught:
            attenuation(row)
        self.assertEqual(str(caught.exception), "掉块数")


class Groups(unittest.TestCase):
    def test_qualified_sample_passes_in_simulation(self):
        report = summarize(qualified_set())
        self.assertEqual(report["mode"], "SIMULATED")
        self.assertEqual(report["verdict"], "SIMULATED_PASS")
        for name in ("P0", "PL", "PR", "P1"):
            entry = report["positions"][name]
            self.assertEqual((entry["valid_groups"], entry["events"]), (3, ["E1", "E2"]), name)
            self.assertEqual(entry["verdict"], "SIMULATED_PASS", name)
            self.assertAlmostEqual(entry["median_narrow_db"], EXPECTED_NARROW, places=9)
            self.assertEqual(len(entry["groups"]), 3, "有效与无效组都保留")
        self.assertEqual(report["worst_position"], "P0")

    def test_same_calibration_requires_one_frequency_in_common(self):
        for hz in (90, 93, 100, 110):
            rows = [peaks(r, hz) for r in qualified_set()]
            self.assertEqual(summarize(rows)["action"], "POSSIBLE")
        for first, last, wanted in (
            # The two widened ranges meet even if the recorded centers round apart.
            ((93.05, 93.05, 93), (93.15, 93.15, 93.2), "POSSIBLE"),
            # Both readings can drift. Neither off-window direction is privileged.
            ((93.2, 93), (93.3, 93.5), "POSSIBLE"),
            # The centers round toward each other but the off peaks rule out a match.
            ((93.001, 93.001, 93.05), (93.102, 93.102, 93.10), "RECHECK"),
            ((93, 93.2), (93.501, 93.301), "RECHECK"),
        ):
            rows = [peaks(r, *(first if r["事件代号"] == "E1" else last)) for r in qualified_set()]
            for batch in (rows, reversed(rows)):
                result = summarize(batch)
                self.assertEqual(result["action"], wanted, (first, last))
                self.assertTrue(all(g["valid"] for g in result["groups"]))

        # Each successive pair could agree. There is no witness for all three.
        chain = [peaks(r, (93, 93.08, 93.16)[i // 4]) for i, r in enumerate(qualified_set())]
        self.assertEqual(summarize(chain)["verdict"], "EVIDENCE_MISSING")

    def test_shared_frequency_matches_controller_rounding_at_both_ends(self):
        # At the nearest representable midpoint, the two offsets can differ.
        # Rounding the total separation alone misses the second rejection.
        for hz, action in ((93.1, "POSSIBLE"), (93.10000000000002, "POSSIBLE"),
                           (93.1000000005, "RECHECK"), (93.10000000000004, "RECHECK")):
            with self.subTest(hz=hz):
                rows = [peaks(r, 93 if r["测点"] == "P0" else hz) for r in qualified_set()]
                self.assertEqual(summarize(rows)["action"], action)

    def test_right_neighbor_alone_can_break_frequency_agreement(self):
        rows = [peaks(r, 93) for r in qualified_set()]
        right = [peaks(r, 100) if r["测点"] == "PR" else r for r in rows]
        last = rows + [peaks(qualified("E3", 1, "PR"), 100)]
        for batch in (right, reversed(right), last, reversed(last)):
            result = summarize(batch)
            self.assertEqual((result["action"], result["verdict"]), ("RECHECK", "EVIDENCE_MISSING"))
            self.assertEqual(result["frequency_conflict"][1]["point"], "PR")

    def test_cross_frequency_keeps_adverse_and_invalid_evidence(self):
        rows = [peaks(r, 93) for r in qualified_set()]
        extra = peaks(qualified("E3", 1, "PR"), 100)
        for invalid in ([dict(extra, 掉块数="1")], [extra, extra]):
            result = summarize(rows + invalid)
            self.assertEqual(result["action"], "POSSIBLE")
            self.assertEqual(len(result["groups"]), 12 + len(invalid))
        for fault, verdict in ((dict(保护原因="PRIVATE_STOP", 开启窄带功率="0"), "FAIL"),
                               (dict(开启宽带功率="4"), "FAIL"),
                               (dict(开启宽带功率="4", 掉块数="1"), "EVIDENCE_MISSING")):
            batch = [dict(qualified("E4", 1, "PL"), **fault), *rows, extra]
            result = summarize(batch)
            self.assertEqual((result["action"], result["verdict"]), ("STOP", verdict))
            self.assertIn("停测", result["next_step"])
            self.assertIn("频率", result["next_step"])
            self.assertNotIn("PRIVATE_STOP", str(result))

    def test_power_conflicts_are_local_and_keep_ratios(self):
        for key, window in zip(("关前宽带功率", "开启宽带功率", "关后宽带功率"), ("关前", "开启", "关后")):
            rows = [peaks(r, 93) for r in qualified_set()]
            rows[-1][key] = "0.125"
            report = summarize(reversed(rows))
            self.assertEqual((report["verdict"], report["action"]), ("EVIDENCE_MISSING", "RECHECK"))
            point = report["positions"]["P1"]
            self.assertEqual(point["verdict"], "EVIDENCE_MISSING")
            self.assertIn("窄带", " ".join(point["missing_evidence"]))
            self.assertEqual(report["positions"]["P0"]["verdict"], "SIMULATED_PASS")
            self.assertEqual(point["groups"][0]["power_issues"], {"窄带功率大于宽带功率": [window]})
            self.assertEqual(report["groups"][0]["power_issues"], {"窄带功率大于宽带功率": [window]})
            self.assertAlmostEqual(point["median_narrow_db"], EXPECTED_NARROW)
        rows = qualified_set()
        for level, action in (("0.1", "POSSIBLE"), ("-10.0000000001dB", "POSSIBLE"),
                              ("-10.000001dB", "RECHECK"), ("1e-290", "RECHECK")):
            rows[-1].update(开启窄带功率="-10dB", 开启宽带功率=level)
            self.assertEqual(summarize(rows)["action"], action, level)

    def test_subnormal_power_cannot_certify_agreement(self):
        rows = qualified_set()
        for off, narrow, wide, action in (("-3224dB", "-3230dB", "-3231dB", "RECHECK"),
                                          ("4e-323", "1e-323", "8e-324", "RECHECK"),
                                          ("1e-320", "3e-320", "4e-320", "STOP"),
                                          ("-3024dB", "-3030dB", "-3030dB", "POSSIBLE")):
            rows[-1].update(关前窄带功率=off, 开启窄带功率=narrow, 关后窄带功率=off,
                            关前宽带功率=off, 开启宽带功率=wide, 关后宽带功率=off)
            report = summarize(rows)
            self.assertEqual(report["action"], action)
            if action != "POSSIBLE":
                self.assertEqual(report["groups"][-1]["power_issues"], {"线性功率精度不足": ["关前", "开启", "关后"]})
                self.assertIn("线性功率精度不足", report["positions"]["P1"]["missing_evidence"])

    def test_power_conflict_never_displaces_stop_or_frequency_evidence(self):
        rows = [peaks(r, 93) for r in qualified_set()]
        extra = peaks(qualified("E3", 1, "PL", 0.75), 100)
        for invalid in ([dict(extra, 掉块数="1")], [extra, extra]):
            report = summarize(rows + invalid)
            self.assertEqual(report["action"], "POSSIBLE")
            self.assertFalse(any(g["power_issues"] for g in report["groups"]))
        for change, verdict in ((dict(开启窄带功率="3"), "FAIL"),
                                (dict(掉块数="1", 开启窄带功率="3"), "EVIDENCE_MISSING"),
                                (dict(保护原因="PRIVATE_STOP"), "FAIL"),
                                (dict(测点="P0", 相对横移_cm="0"), "FAIL"),
                                (dict(测点="P0", 相对横移_cm="0", 开启窄带功率="0.25", 开启宽带功率="4"),
                                 "EVIDENCE_MISSING")):
            fault = dict(qualified("E4", 1, "PL", 0.75), **change)
            report = summarize([*rows, extra, fault])
            self.assertEqual((report["action"], report["verdict"]), ("STOP", verdict), change)
            self.assertTrue(report["next_step"].startswith("停测"))
            self.assertIn("共同参考", report["next_step"])
            self.assertIn("频率", report["next_step"])
            self.assertNotIn("PRIVATE_STOP", str(report))
            self.assertEqual(len(report["groups"]), 14)
        report = summarize([*rows, dict(extra, 开启窄带功率="3")])
        self.assertIn("V4增噪>3dB", report["positions"]["PL"]["failures"])
        rows[0].update(开启窄带功率="-2.999dB")  # rounds to 3.00, also greater than wide 0.5
        report = summarize(rows)
        self.assertEqual(report["action"], "STOP")
        self.assertEqual(report["groups"][0]["power_issues"], {"窄带功率大于宽带功率": ["开启"]})
        self.assertTrue(report["groups"][0]["v3_group_failure"])

    def test_neighbor_increase_fails_v4(self):
        rows = qualified_set()
        rows[3] = qualified("E1", 1, "PL", narrow_on=10 ** 0.31)   # +3.1 dB increase
        report = summarize(rows)
        self.assertEqual(report["positions"]["PL"]["verdict"], "FAIL")
        self.assertEqual(report["positions"]["PL"]["failures"], ["V4增噪>3dB"])
        self.assertEqual(report["verdict"], "FAIL")
        self.assertEqual(report["positions"]["PL"]["worst_group"][4], "PL")
        rows[3] = qualified("E1", 1, "PL", narrow_on=10 ** 0.3)   # exactly +3 dB, still allowed
        entry = summarize(rows)["positions"]["PL"]
        self.assertEqual((entry["failures"], entry["verdict"]), ([], "EVIDENCE_MISSING"))
        rows[3]["开启宽带功率"] = str(10 ** 0.3)   # Both increases exactly +3 dB
        self.assertEqual(summarize(rows)["positions"]["PL"]["verdict"], "SIMULATED_PASS")
        rows[6] = qualified("E1", 1, "PR", wide_on=10 ** 0.31)
        self.assertIn("V4增噪>3dB", summarize(rows)["positions"]["PR"]["failures"], "宽带增噪同样拒绝")

    def test_target_thresholds(self):
        rows = qualified_set()
        for i in range(3):
            rows[i] = qualified("E1" if i < 2 else "E2", i + 1 if i < 2 else 1, "P0", narrow_on=10 ** -0.6)
        self.assertEqual(summarize(rows)["positions"]["P0"]["verdict"], "SIMULATED_PASS", "中位数恰 6 dB")
        rows[1] = qualified("E1", 2, "P0", narrow_on=10 ** -0.29)
        rows[2] = qualified("E2", 1, "P0", narrow_on=10 ** -0.29)
        entry = summarize(rows)["positions"]["P0"]
        self.assertEqual(sorted(entry["failures"]), ["V3中位数<6dB", "V3单组<3dB"])
        rows = qualified_set()
        rows[1] = qualified("E1", 2, "P0", narrow_on=10 ** -0.3)
        entry = summarize(rows)["positions"]["P0"]
        self.assertEqual((entry["failures"], entry["verdict"]), ([], "EVIDENCE_MISSING"))
        rows[1]["开启宽带功率"] = str(10 ** -0.3)
        self.assertEqual(summarize(rows)["positions"]["P0"]["verdict"], "SIMULATED_PASS", "单组恰 3 dB")

    def test_insufficient_evidence(self):
        report = summarize(qualified_set()[:2])
        entry = report["positions"]["P0"]
        self.assertEqual(entry["verdict"], "EVIDENCE_MISSING")
        self.assertEqual(entry["missing_evidence"], ["有效组不足3", "独立事件不足2"])
        self.assertEqual(report["verdict"], "EVIDENCE_MISSING")
        self.assertEqual(report["positions"]["PL"]["missing_evidence"], ["测点缺记录"])
        neighbors = [qualified("E1", i, "PL") for i in range(3)]
        self.assertEqual(summarize(neighbors)["positions"]["PL"]["verdict"], "SIMULATED_PASS")
        self.assertFalse(attenuation(make_row(开启窄带功率="bad"))["valid"])
        self.assertFalse(attenuation(make_row(开启宽带功率="99999db"))["valid"])
        same_event = [qualified("E1", i, "P0") for i in range(3)]
        self.assertEqual(summarize(same_event)["positions"]["P0"]["missing_evidence"], ["独立事件不足2"])

    def test_invalid_groups_are_retained_with_reasons(self):
        rows = qualified_set()
        rows[0] = qualified("E1", 1, "P0", narrow_on=0.25)
        rows[0]["增益固定"] = "否"
        report = summarize(rows)
        entry = report["positions"]["P0"]
        self.assertEqual(len(entry["groups"]), 3)
        self.assertEqual(entry["valid_groups"], 2)
        self.assertEqual(entry["invalid_reasons"], {"增益变化": 1})
        self.assertEqual(entry["verdict"], "EVIDENCE_MISSING")
        self.assertEqual(len(report["groups"]), len(rows))

    def test_duplicates_are_rejected_not_merged(self):
        rows = qualified_set()
        rows.append(dict(rows[0]))
        report = summarize(rows)
        dupes = [g for g in report["groups"] if "重复组" in g["reasons"]]
        self.assertEqual(len(dupes), 2)
        self.assertFalse(any(g["valid"] for g in dupes))
        self.assertEqual(report["positions"]["P0"]["valid_groups"], 2)
        self.assertIn("重复组", report["positions"]["P0"]["invalid_reasons"])

    def test_mixed_configurations_are_refused_without_values(self):
        rows = qualified_set()
        rows[3]["板型"] = "boardB"
        with self.assertRaises(MixedConfiguration) as caught:
            evaluate_groups(rows)
        self.assertEqual(caught.exception.count, 2)
        self.assertEqual(caught.exception.columns, ["板型"])
        self.assertNotIn("boardB", str(caught.exception))
        for name in CONFIG:
            rows = qualified_set()
            rows[3][name] = "other"
            with self.assertRaises(MixedConfiguration, msg=name) as caught:
                summarize(rows)
            self.assertEqual(caught.exception.columns, [name])
            self.assertNotIn("other", str(caught.exception))
        self.assertEqual(len(CONFIG), 4)

    def test_protection_beats_good_groups_even_if_power_is_unusable(self):
        for power in ("0", "bad", "0.25"):
            stop = dict(qualified("E3", 1, "PL"), 保护原因="PRIVATE_STOP", 开启窄带功率=power)
            for rows in ([stop] + qualified_set(), qualified_set() + [stop, stop]):
                result = summarize(rows)
                self.assertEqual((result["verdict"], result["action"]), ("FAIL", "STOP"))
                self.assertEqual(len(result["groups"]), len(rows))
                self.assertEqual(result["positions"]["PL"]["valid_groups"], 3)
                self.assertIn("保护触发", result["positions"]["PL"]["failures"])
                self.assertNotIn("PRIVATE_STOP", str(result))

    def test_suspicious_rise_is_not_counted_or_hidden(self):
        for extra in (dict(开启宽带功率="4", 宽带衰减_dB="6.02"), dict(开启窄带功率="3", 掉块数="1"),
                      dict(开启宽带功率="4", 开启窄带功率="bad"), dict(开启窄带功率="4", 中心_Hz="bad")):
            rows = qualified_set() + [dict(qualified("E3", 1, "PR"), **extra)]
            result = summarize(rows)
            self.assertEqual((result["verdict"], result["action"]), ("EVIDENCE_MISSING", "STOP"))
            pr = result["positions"]["PR"]
            self.assertEqual((pr["valid_groups"], pr["failures"]), (3, []))
            self.assertIn("增噪", str(pr["missing_evidence"]))
        rows[0]["开启窄带功率"] = "1"
        self.assertEqual(summarize(rows)["verdict"], "FAIL")
        rows = qualified_set()
        rows[1]["开启宽带功率"] = "4"
        result = summarize(rows)
        self.assertEqual(result["positions"]["P0"]["failures"], [])
        self.assertTrue(result["positions"]["P0"]["warnings"])
        self.assertEqual(result["action"], "STOP")
        self.assertNotEqual(result["verdict"], "SIMULATED_PASS")

    def test_rounding_at_record_tolerance_does_not_drop_a_failure(self):
        for recorded in ("1.99", "2.01"):
            extra = dict(qualified("E3", 1, "P0"), 开启窄带功率="-2dB", 窄带衰减_dB=recorded)
            result = summarize(qualified_set() + [extra])
            self.assertEqual((result["verdict"], result["action"]), ("FAIL", "STOP"))
            self.assertEqual(result["positions"]["P0"]["valid_groups"], 4)
        self.assertFalse(attenuation(make_row(开启窄带功率="-2dB", 窄带衰减_dB="1.989"))["valid"])

    def test_one_pass_csv_reader_cannot_drop_a_protection_event(self):
        rows = qualified_set() + [dict(qualified("E3", 1, "PL"), 保护原因="急停")]
        report = summarize(csv.DictReader(io.StringIO(to_csv(rows))))
        self.assertEqual((len(report["groups"]), report["action"]), (13, "STOP"))

    def test_multiple_defects_are_kept_on_the_same_row(self):
        row = make_row(保护原因="PRIVATE", 增益固定="否", 中心_Hz="bad", 掉块数="2", 无效原因="PRIVATE")
        result = attenuation(row)
        self.assertFalse(result["valid"])
        for reason in ("保护触发", "增益变化", "掉块", "记录有无效原因", "无法解析:中心_Hz"):
            self.assertIn(reason, result["reasons"])

    def test_invalid_annotation_and_normal_background_exclusion(self):
        for fields in [dict(有效性="INVALID"), dict(有效性="待确认"), dict(无效原因="PRIVATE_NOTE"),
                       dict(有效性="有效", 无效原因="PRIVATE_NOTE")]:
            rows = qualified_set()
            rows[0].update(fields)
            result = summarize(rows)
            self.assertEqual((result["verdict"], result["action"]), ("EVIDENCE_MISSING", "RECHECK"))
            self.assertNotIn("PRIVATE_NOTE", str(result))
            rows.append(dict(qualified("E3", 1, "P0"), 有效性="Valid"))
            self.assertEqual(summarize(rows)["action"], "POSSIBLE")

    def test_nominal_layout_is_required_for_automatic_scoring(self):
        for point, offset in [("PL", "0"), ("PR", "-20"), ("PL", "20"), ("P0", "2"), ("PR", "200")]:
            rows = qualified_set()
            for row in rows:
                if row["测点"] == point:
                    row["相对横移_cm"] = offset
            result = summarize(rows)
            self.assertEqual((result["verdict"], result["action"]), ("EVIDENCE_MISSING", "RECHECK"))
            self.assertIn("横移", str(result["positions"][point]["missing_evidence"]))
        rows = qualified_set()
        for row in rows:
            if row["测点"] == "P1":
                row["相对横移_cm"] = "0"
        self.assertEqual(summarize(rows)["action"], "POSSIBLE")

    def test_position_and_event_isolation(self):
        report = summarize(qualified_set())
        keys = {g["key"] for g in report["groups"]}
        self.assertEqual(len(keys), 12, "同一事件在不同测点或不同组号算不同组")
        self.assertEqual({k[4] for k in keys}, {"P0", "PL", "PR", "P1"})


class ExpectedPeak(unittest.TestCase):
    @staticmethod
    def sample(board, issue):
        return [bench.record(board, issue, "B" if i == 3 else "A", i, point, peak_hz="93")["rows"][0]
                for i in range(1, 4) for point in ("P0", "PL", "PR", "P1")]

    def test_whole_batch_wrong_despite_common_frequency(self):
        for board, issue in ((bench.ADV, "#16"), (bench.ATOM, "#7"), (bench.ADV, "#30")):
            rows = self.sample(board, issue)
            wrong = summarize(peaks(r, 100) for r in rows)
            self.assertEqual(wrong["action"], "RECHECK")
            self.assertEqual(wrong["peak_check"]["plan_hz"], "93.000")
            self.assertEqual(wrong["peak_check"]["mismatched"], 12)
            self.assertFalse(wrong["frequency_conflict"])
            self.assertTrue(all(r["valid"] and r["peak_mismatch"] for r in wrong["groups"]))
            for point in wrong["positions"].values():
                self.assertEqual(point["verdict"], "EVIDENCE_MISSING")
                self.assertEqual(point["valid_groups"], 3)
                self.assertAlmostEqual(point["median_narrow_db"], EXPECTED_NARROW)
            self.assertEqual(summarize(rows, peak_hz="93.0")["action"], "POSSIBLE")

    def test_only_known_reference_and_valid_rows_count(self):
        base = [peaks(dict(row, 校准代号="my-93.000Hz"), 100) for row in qualified_set()]
        original = summarize(base)
        self.assertEqual(original["action"], "POSSIBLE")
        self.assertIsNone(original["peak_check"]["plan_hz"])
        self.assertEqual(summarize(base, peak_hz="93")["action"], "RECHECK")
        good = [peaks(r, 93) for r in base]
        other = dict(base[1], 组号="4")
        for extra in ([dict(other, 有效性="无效")], [other, other]):
            result = summarize(good + extra, peak_hz="93")
            self.assertEqual(result["action"], "POSSIBLE")
            self.assertEqual(result["peak_check"]["mismatched"], 0)
            self.assertIsNone(result["groups"][-1]["peak_mismatch"])

    def test_distance_to_interval_not_center_or_rounded_endpoint(self):
        for hz, left, right, expected in (
                ("93", 92.949, 92.949, False), ("93", 93.05, 93.051, True),
                ("93", 93.051, 93.0500000005, False), ("93", 93.199, 92.999, True),
                ("90", 90.05, 90.05, True), ("110", 109.95, 109.95, True),
                ("90.001", 90.052, 90.052, False), ("99.6", 99.65, 99.65, True)):
            with self.subTest(hz=hz, left=left, right=right):
                rows = [peaks(row, left, right) for row in qualified_set()]
                result = summarize(rows, peak_hz=hz)
                self.assertEqual(result["action"], "POSSIBLE" if expected else "RECHECK")
        rows = [peaks(row, 93.05) for row in qualified_set()]
        rows[7] = peaks(rows[7], 93.051)
        for selected in (rows, rows[::-1]):
            result = summarize(selected, peak_hz="93")
            self.assertEqual(result["action"], "RECHECK")
            self.assertEqual(result["positions"]["PR"]["verdict"], "EVIDENCE_MISSING")
            self.assertEqual(result["positions"]["P0"]["verdict"], "SIMULATED_PASS")
            self.assertEqual([g["key"][4:] for g in result["groups"] if g["peak_mismatch"]],
                             [("PR", "E1", "2")])

    def test_plan_conflict_keeps_stop_and_power_findings(self):
        rows = [peaks(row, 100) for row in self.sample(bench.ADV, "#30")]
        # The controller's matching margin must not merge different plans.
        near = summarize(self.sample(bench.ADV, "#30"), peak_hz="93.001")
        self.assertEqual(near["action"], "RECHECK")
        self.assertTrue(near["peak_check"]["plan_issue"])
        self.assertEqual(near["peak_check"]["mismatched"], 0)
        # A wrong frequency cannot make an actual harmful reading disappear.
        hazard = dict(rows[-1], 开启宽带功率="4", 宽带衰减_dB="-6.02")
        stop = summarize([*rows[:-1], hazard], peak_hz="93")
        self.assertEqual(stop["action"], "STOP")
        self.assertFalse(stop["peak_check"]["plan_issue"])
        affected = stop["groups"][-1]
        self.assertTrue(affected["valid"] and affected["peak_mismatch"])
        self.assertAlmostEqual(affected["wide_db"], -EXPECTED_NARROW)
        self.assertIn("wide", affected["rise_bands"])
        conflict = summarize(rows, peak_hz="100")
        self.assertEqual(conflict["action"], "RECHECK")
        self.assertTrue(conflict["peak_check"]["plan_issue"])
        self.assertEqual(conflict["peak_check"]["requested_hz"], "100.000")
        self.assertEqual(conflict["peak_check"]["plan_hz"], "93.000")
        for bad in [dict(rows[-1], 保护原因="急停"), dict(rows[0], 开启窄带功率="1", 窄带衰减_dB="0"),
                    dict(rows[-1], 开启宽带功率="4", 宽带衰减_dB="-6.02"),
                    dict(rows[-1], 开启宽带功率="4", 宽带衰减_dB="6.02")]:
            result = summarize(rows + [dict(bad, 组号="4")], peak_hz="100")
            self.assertEqual(result["action"], "STOP")
            self.assertTrue(result["next_step"].startswith("停测"))
            self.assertIn("主频", result["next_step"])
        rows[0].update(关前窄带功率="8", 开启窄带功率="2", 关后窄带功率="8")
        self.assertTrue(summarize(rows)["groups"][0]["power_issues"])

    def test_damaged_plan_does_not_hide_protection(self):
        for tag in ("LNC-<校准代号>-93Hz", "A16-<校准代号>-93.000Hz", "ADV-<校准代号>-110.001Hz",
                    "ADV-<校准代号>93.000Hz", "LNC-<校准代号>–93.000Hz", "<校准代号>-93.000Hz",
                    "ADX-<校准代号>-93.000Hz"):
            rows = [peaks(dict(row, 校准代号=tag), 100) for row in self.sample(bench.ADV, "#16")]
            self.assertEqual(summarize(rows)["action"], "RECHECK")
            rows[-1]["保护原因"] = "急停"
            result = summarize(rows)
            self.assertEqual(result["action"], "STOP")
            self.assertTrue(result["peak_check"]["plan_issue"])
            self.assertIn("保护触发", result["positions"]["P1"]["failures"])

    def test_peak_cli(self):
        data = to_csv([peaks(row, 93.051) for row in qualified_set()])
        plain = cli("recompute", "-", "--peak-hz", "93", stdin=data)
        self.assertEqual(plain.returncode, 0, plain.stderr)
        for hint in ("93.000 Hz", "93.051", "P0/E1/1", "主频待核", "EVIDENCE_MISSING"):
            self.assertIn(hint, plain.stdout)
        machine = cli("recompute", "-", "--json", "--peak-hz", "93", stdin=data)
        self.assertEqual(json.loads(machine.stdout)["action"], "RECHECK")
        self.assertIn("未指定主频", cli("recompute", "-", stdin=data).stdout)
        for bad in (["PRIVATE"], ["89.999"], ["110.0001"], ["93", "--peak-hz", "93"]):
            refused = cli("recompute", "-", "--peak-hz", *bad, stdin=data)
            self.assertEqual(refused.returncode, 1 if len(bad) == 1 else 2)
            self.assertNotIn("PRIVATE", refused.stderr)
            self.assertFalse(refused.stdout)


class Bench(unittest.TestCase):
    def test_precheck_is_simulated_and_anonymous(self):
        matrix = runpy.run_path(str(ROOT / ".github/build_matrix.py"))
        for board in bench.BOARDS:
            for issue in bench.ISSUES:
                if (board == "cardputer_adv" and issue == "#7") or (
                        board == "atoms3r_v1b_a166" and issue in ("#16", "#30")):
                    for generate in (bench.precheck, bench.record):
                        with self.assertRaises(bench.Refused):
                            generate(board, issue)
                    forged = bench.precheck(board, "#32")
                    forged.update(issue=issue, verdict="FAIL")
                    with self.assertRaises(bench.Refused):
                        bench.retest(forged)
                    continue
                data = bench.precheck(board, issue)
                self.assertEqual(data["mode"], "SIMULATED")
                self.assertTrue(all(i["real"] == "待实测" for i in data["items"]))
                self.assertTrue(all(r["real"] == "待实测" for r in data["timeline"]))
                self.assertEqual(data["verdict"], "EVIDENCE_MISSING")
                self.assertEqual(bench.retest(data), "EVIDENCE_MISSING")
                self.assertTrue(bench.assert_anonymous(data))
                base = "cardputer_adv_launcher" if issue == "#30" else board
                target = base + matrix["INTEGRATED"]
                filename, _, prefix = matrix["BOARDS"][target]
                self.assertEqual(data["config"]["build_target"], target)
                self.assertEqual(data["config"]["variant"], "launcher" if issue == "#30" else "standalone")
                self.assertEqual(data["firmware"], filename)
                self.assertEqual(data["config"]["version_prefix"], prefix + "-")
                self.assertIn("禁止上板", data["config"]["authorization"])
                self.assertEqual([p["point"] for p in data["layout"]], ["P0", "PL", "PR", "P1"])
        self.assertEqual(set(bench.ISSUES), {"#7", "#16", "#30", "#32"})

    def test_timeline_covers_stop_recovery_and_checks(self):
        data = bench.precheck("cardputer_adv", "#30")
        checks = {r["check"] for r in data["timeline"]}
        self.assertTrue({"V5", "V6", "V9", "V10"} <= checks, checks)
        text = json.dumps(data, ensure_ascii=False)
        for needle in ("人工复位", "校准作废", "1600 样本", "32000 样本", "30 min", "旧帧残留", "掉块"):
            self.assertIn(needle, text)
        self.assertTrue(data["missing"])
        self.assertIn("重测", data["retest_rule"])
        v6 = [r for r in data["timeline"] if r["step"].startswith("连续 30")]
        self.assertEqual(v6[0]["sample"], 30 * 60 * 16000)

    def test_record_uses_formal_header_and_recomputes(self):
        for board in bench.BOARDS:
            data = bench.record(board, "#32")
            self.assertEqual(data["mode"], "SIMULATED")
            row = data["rows"][0]
            self.assertEqual(list(row), FIELDS)
            self.assertIn("SIMULATED", row["备注"])
            out = attenuation(row)
            self.assertTrue(out["valid"], out["reasons"])
            self.assertAlmostEqual(out["narrow_db"], EXPECTED_NARROW, places=9)
        for point in ("PL", "PR", "P1"):
            self.assertEqual(bench.record("atoms3r_v1b_a166", "#7", point=point)["rows"][0]["测点"], point)

    def complete(self):
        data = bench.precheck("atoms3r_v1b_a166", "#7")
        for item in data["items"] + data["timeline"]:
            item["simulated"] = "SIMULATED_PASS"
            self.assertEqual(item["real"], "待实测")
        self.assertEqual(bench.retest(data), "SIMULATED_PASS")
        return data

    def test_missing_precheck_does_not_hide_failure(self):
        data = bench.precheck("cardputer_adv", "#16")
        del data["items"][0]
        data["items"][0]["real"] = "FAIL"
        report = bench.assess(data)
        self.assertEqual(report["verdict"], "FAIL")
        self.assertIn("items[0].real FAIL", report["failures"])
        self.assertIn("items 数量不符", report["missing"])

    def test_calibration_limits(self):
        data = self.complete()
        for trial, phase, amplitude in zip(data["calibration"], (170, 180, -170), (-2, -1, 0)):
            trial.update(prominence_db=10, phase_deg=phase, amplitude_db=amplitude)
        self.assertEqual(bench.retest(data), "SIMULATED_PASS")
        data["calibration"][0].update(prominence_db=9.99, phase_deg=169.99, amplitude_db=-2.01)
        self.assertEqual(len(bench.assess(data)["failures"]), 3)
        data["calibration"].pop(0)
        self.assertEqual(bench.retest(data), "EVIDENCE_MISSING")
        data["calibration"][0]["phase_deg"] = math.nan
        self.assertEqual(bench.retest(data), "FAIL")

    def test_resource_limits(self):
        data = self.complete()
        data["resources"].update(heap_min_bytes=1, stack_free_bytes=1, cpu_pct=100, max_block_us=7999)
        self.assertEqual(bench.retest(data), "SIMULATED_PASS")
        for key, value in dict(heap_min_bytes=0, stack_free_bytes=0, max_block_us=8000, cpu_pct=101,
                               dropped_blocks=1, allocation_failures=1, deadline_misses=1,
                               overflows=1, queue_peak=-1, blocks=True).items():
            with self.subTest(key=key):
                data = self.complete()
                data["resources"][key] = value
                self.assertEqual(bench.retest(data), "FAIL")
                del data["resources"][key]
                self.assertEqual(bench.retest(data), "EVIDENCE_MISSING")
        data = self.complete()
        data["resources"]["blocks"] -= 1
        self.assertEqual(bench.retest(data), "EVIDENCE_MISSING")

    def test_already_silent_cannot_establish_stop_time(self):
        for kind in ("source", "emergency", "fault"):
            for last in (0, 127, 256, 383, None):
                with self.subTest(kind=kind, last=last):
                    data = self.complete()
                    data["stops"][kind] = dict(trigger=256, last=last, zero=384)
                    result = bench.assess(data)
                    self.assertEqual(result["verdict"], "EVIDENCE_MISSING")
                    self.assertTrue(any(kind in reason for reason in result["missing"]))
                    self.assertEqual(result["gates"]["V5"], "EVIDENCE_MISSING")
                    self.assertEqual(result["gates"]["V10"], "EVIDENCE_MISSING")
                    self.assertEqual(result["gates"]["V6"], "SIMULATED_PASS")
                    self.assertEqual(result["gates"]["V9"], "SIMULATED_PASS")

    def test_stop_activity_window_and_order(self):
        data = self.complete()
        stop = data["stops"]["emergency"] = dict(trigger=256, last=128, zero=256)
        result = bench.assess(data)
        self.assertEqual(result["verdict"], "SIMULATED_PASS")
        check = result["stop_checks"]["emergency"]
        self.assertEqual((check["last_before_offset"], check["last_offset"], check["delay_samples"],
                          check["limit_samples"]), (-128, -128, 0, 1600))
        stop["last_before"] = None
        self.assertEqual(bench.assess(data)["stop_checks"]["emergency"], check)
        stop.update(last=254)  # A zero crossing just before the stop is fine.
        self.assertEqual(bench.retest(data), "SIMULATED_PASS")
        stop.update(last=383, zero=384)
        for prior, expected in ((128, "SIMULATED_PASS"), (255, "SIMULATED_PASS"),
                                (127, "EVIDENCE_MISSING"), (None, "EVIDENCE_MISSING"),
                                (256, "FAIL"), (384, "FAIL"), (-1, "FAIL"), (True, "FAIL"),
                                (255.0, "FAIL"), (2**53, "FAIL"), ("PRIVATE_VALUE", "FAIL")):
            with self.subTest(last_before=prior):
                stop["last_before"] = prior
                result = bench.assess(data)
                self.assertEqual(result["verdict"], expected)
                self.assertNotIn("PRIVATE_VALUE", json.dumps(result))
        stop.update(last_before=253, last=254, zero=256)
        self.assertEqual(bench.retest(data), "FAIL")  # Conflicting final sample before trigger.
        stop.update(last_before=255, last=254)
        self.assertEqual(bench.retest(data), "FAIL")
        data["stops"]["emergency"] = dict(trigger=0, last=0, zero=1)
        self.assertEqual(bench.retest(data), "EVIDENCE_MISSING")

    def test_stop_limits_and_missing_reasons(self):
        for kind, limit in (("source", 32000), ("fault", 1600), ("emergency", 1600)):
            data = self.complete()
            stop = data["stops"][kind]
            stop.update(trigger=10, last_before=9, last=9+limit, zero=10+limit)
            self.assertEqual(bench.retest(data), "SIMULATED_PASS")
            del stop["zero"]
            self.assertEqual(bench.retest(data), "EVIDENCE_MISSING")
            stop["last"] += 1
            report = bench.assess(data)
            self.assertEqual(report["verdict"], "FAIL")
            self.assertIn(kind + ".zero", report["missing"][0])
            stop["zero"] = 10 + limit
            self.assertEqual(bench.retest(data), "FAIL")
            stop["zero"] += 1
            del stop["last"]
            report = bench.assess(data)
            self.assertEqual(report["verdict"], "FAIL")
            self.assertIn(kind, report["failures"][0])
            self.assertIn(kind + ".last", report["missing"][0])
            stop["zero"] = 9
            self.assertEqual(bench.retest(data), "FAIL")
            del stop["zero"]
            self.assertEqual(bench.retest(data), "EVIDENCE_MISSING")

    def test_retest_never_yields_real_pass(self):
        data = self.complete()
        self.assertNotIn("PASS", bench.VERDICTS)
        for status in ("PASS", "SIMULATED_PASS", "实测通过", "通过"):
            data["items"][0]["real"] = status
            with self.assertRaises(bench.Refused):
                bench.retest(data)
        data["items"][0]["real"] = "FAIL"
        self.assertEqual(bench.retest(data), "FAIL")
        del data["mode"]
        with self.assertRaises(ValueError):
            bench.retest(data)

    def test_anonymity_guard(self):
        with self.assertRaises(ValueError):
            bench.assert_anonymous(dict(mode="SIMULATED", config={"设备ID": "x"}))
        with self.assertRaises(ValueError):
            bench.assert_anonymous(dict(mode="SIMULATED", timeline=[{"timestamp": 1}]))
        self.assertTrue(bench.assert_anonymous(dict(mode="SIMULATED", sample=1600)))


class Rehearsal(unittest.TestCase):
    def test_first_run_compares_decisions_with_independent_csv(self):
        p = cli("demo")
        self.assertEqual((p.returncode, p.stderr), (0, ""))
        self.assertLessEqual(len(p.stdout.splitlines()), 20)
        for word in ("合成", "实测", "上板", "发声", "补证", "可能有效", "先停测",
                     "P0", "PL", "PR", "P1", "+6.02 dB", "-6.02 dB", "急停", "触底", "疑似增噪"):
            self.assertIn(word, p.stdout)
        raw = cli("demo", "--json")
        self.assertEqual((raw.returncode, raw.stderr), (0, ""))
        demo = json.loads(raw.stdout)
        self.assertEqual(demo["mode"], "SIMULATED")
        self.assertIn("实测", demo["scope"])
        self.assertTrue(bench.assert_anonymous(demo))

        # Prepare the control batches by hand, through the original CSV path.
        full = []
        for point in ("P0", "PL", "PR", "P1"):
            for n, event in enumerate(("E1", "E1", "E2"), 1):
                powers = (0.25, 0.5) if point == "P0" else (1, 1)
                full.append(qualified(event, n, point, *powers))
        same = [dict(r, 事件代号="E1") for r in full]
        risk = qualified("E2", 4, "PR", 1, 4)
        typo = dict(risk, 宽带衰减_dB="6.02")
        fault = dict(full[0], 组号="4", 保护原因="急停", 开启窄带功率="触底")
        batches = [full[:1], same, full, full+[risk], full+[typo], full+[fault]]
        self.assertEqual(len(demo["cases"]), len(batches))
        for case, rows in zip(demo["cases"], batches):
            with self.subTest(change=case["change"]):
                original = cli("recompute", "-", "--json", stdin=to_csv(rows))
                self.assertEqual(original.returncode, 0, original.stderr)
                report = json.loads(original.stdout)
                for key in ("verdict", "action", "next_step"):
                    self.assertEqual(case[key], report[key])
                counts = {k: v["valid_groups"] for k, v in report["positions"].items()}
                self.assertEqual(case["valid_groups"], counts)
                self.assertEqual(case["target_events"], len(report["positions"]["P0"]["events"]))
                self.assertAlmostEqual(case["target_db"], EXPECTED_NARROW)
        single, one, two, rise, conflict, trip = demo["cases"]
        self.assertEqual([s["target_events"] for s in (single, one, two)], [1, 1, 2])
        self.assertEqual([s["action"] for s in demo["cases"]],
                         ["RECHECK", "RECHECK", "POSSIBLE", "STOP", "STOP", "STOP"])
        self.assertEqual([s["verdict"] for s in (rise, conflict, trip)], ["FAIL", "EVIDENCE_MISSING", "FAIL"])
        for row, valid in ((rise, True), (conflict, False)):
            self.assertAlmostEqual(row["added"]["wide_db"], -EXPECTED_NARROW)
            self.assertEqual(row["added"]["valid"], valid)
        self.assertEqual(conflict["valid_groups"]["PR"], 3)
        self.assertFalse(trip["added"]["valid"])

    def test_frequency_rehearsal(self):
        # Check each target against a hand-prepared CSV, with an ordinary
        # calibration label and the intended frequency supplied separately.
        for variant, board, peak, edge, wrong, key in (
            ("adv", bench.ADV, "93", "93.050", "93.051", "Esc 取消"),
            ("atom", bench.ATOM, "90", "90.050", "90.051", "屏幕键"),
            ("launcher", bench.ADV, "110", "109.950", "109.949", "锁止"),
            ("atom", bench.ATOM, "109.950", "109.900", "109.899", "屏幕键"),
        ):
            opts = ("demo", "--peak-hz", peak, "--variant", variant)
            raw = cli(*opts, "--json")
            self.assertEqual((raw.returncode, raw.stderr), (0, ""))
            lesson = json.loads(raw.stdout)
            self.assertEqual(lesson["mode"], "SIMULATED")
            self.assertTrue(bench.assert_anonymous(lesson))
            self.assertEqual((lesson["variant"], lesson["board"]), (variant, board))
            self.assertEqual(lesson["peak_hz"], f"{float(peak):.3f}")
            prefix = {"adv": "ADV", "atom": "A16", "launcher": "LNC"}[variant]
            self.assertEqual(lesson["calibration"], f"{prefix}-<校准代号>-{float(peak):.3f}Hz")
            self.assertEqual([c["action"] for c in lesson["cases"]], ["POSSIBLE", "POSSIBLE", "RECHECK", "STOP"])
            page = cli(*opts)
            self.assertEqual((page.returncode, page.stderr), (0, ""))
            self.assertLessEqual(len(page.stdout.splitlines()), 20)
            for word in (edge, wrong, key, "补证", "可能有效", "停测", "未授权", "合成", "+6.02", "-6.02"):
                self.assertIn(word, page.stdout)
            for i, hz in enumerate((peak, edge, wrong, wrong)):
                with self.subTest(variant=variant, hz=hz, risk=i == 3):
                    rows = []
                    for point in ("PL", "P0", "P1", "PR"):
                        for group, event in enumerate(("A", "A", "B"), 1):
                            n, w = (.25, .5) if point == "P0" else (1, 1)
                            row = qualified(event, group, point, n, w)
                            rows.append(dict(row, 板型=board, 关前主峰_Hz=hz, 关后主峰_Hz=hz, 中心_Hz=hz))
                    if i == 3:
                        rows[-1]["开启宽带功率"] = "4"
                    replay = cli("recompute", "-", "--peak-hz", peak, "--json", stdin=to_csv(rows))
                    self.assertEqual(replay.returncode, 0, replay.stderr)
                    original = json.loads(replay.stdout)
                    case = lesson["cases"][i]
                    for field in ("action", "verdict", "next_step"):
                        self.assertEqual(case[field], original[field])
                    check = case["peak_check"]
                    self.assertEqual(check["plan_hz"], lesson["peak_hz"])
                    self.assertEqual(check["off_range_hz"], [float(hz)] * 2)
                    self.assertEqual(check["mismatched"], 12 if i >= 2 else 0)
                    self.assertAlmostEqual(case["target_db"], EXPECTED_NARROW)
                    self.assertAlmostEqual(case["right_min_wide_db"], -EXPECTED_NARROW if i == 3 else 0.)
                    self.assertEqual(case["valid_groups"], dict(P0=3, PL=3, PR=3, P1=3))
                    self.assertEqual(case["target_events"], 2)

    def test_demo_target_binding(self):
        raw = cli("demo", "--json", "--peak-hz", "93.051")
        self.assertEqual(raw.returncode, 0, raw.stderr)
        self.assertEqual(json.loads(raw.stdout)["variant"], "adv")
        self.assertEqual(raw.stdout, cli("--json", "demo", "--variant", "adv", "--peak-hz", "93.051").stdout)
        with TemporaryDirectory() as tmp:
            out = Path(tmp) / "PRIVATE.json"
            for opts in (("--variant", "atom"), ("--peak-hz", "89.999"), ("--peak-hz", "110.001"),
                         ("--peak-hz", "93.0001"), ("--peak-hz", "PRIVATE"),
                         ("--peak-hz", "93", "--variant", "PRIVATE"),
                         ("--peak-hz", "93", "--peak-hz", "93"),
                         ("--peak-hz", "93", "--variant", "adv", "--variant", "launcher"),
                         ("--peak-hz", "93", "PRIVATE.csv")):
                p = cli("demo", *opts, "--output", str(out))
                self.assertIn(p.returncode, (1, 2))
                self.assertNotIn("PRIVATE", p.stdout + p.stderr)
                self.assertFalse(out.exists())
            p = cli("demo", "--peak-hz", "93.051", "--json", "--output", str(out), stdin="PRIVATE")
            self.assertEqual((p.returncode, p.stdout), (0, ""))
            self.assertIn("未授权", p.stderr)
            self.assertEqual(json.loads(out.read_text(encoding="utf8")), json.loads(raw.stdout))

    def test_demo_no_sources_or_overwrites(self):
        for extra in (("PRIVATE.csv",), ("-",), ("--retest", "PRIVATE.json"), ("--board", "PRIVATE")):
            refused = cli("demo", *extra)
            self.assertEqual((refused.returncode, refused.stdout), (2, ""))
            self.assertNotIn("PRIVATE", refused.stderr)
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "PRIVATE.json"
            result = cli("--output", str(path), "--json", "demo", stdin="PRIVATE")
            self.assertEqual((result.returncode, result.stdout), (0, ""))
            saved = path.read_text(encoding="utf-8")
            self.assertEqual(json.loads(saved), json.loads(cli("demo", "--json").stdout))
            refused = cli("demo", "--output", str(path))
            self.assertEqual((refused.returncode, refused.stdout), (2, ""))
            self.assertNotIn("PRIVATE", refused.stderr + saved)
            self.assertEqual(path.read_text(encoding="utf-8"), saved)


class CommandLine(unittest.TestCase):
    def test_cross_frequency_witnesses_in_both_formats(self):
        rows = [peaks(r, 93 if r["测点"] == "P0" else 100) for r in qualified_set()]
        witnesses = []
        for ordered in (rows, list(reversed(rows))):
            sample = to_csv(ordered)
            plain = cli("recompute", "-", stdin=sample)
            machine = cli("recompute", "-", "--json", stdin=sample)
            self.assertEqual((plain.returncode, machine.returncode), (0, 0))
            result = json.loads(machine.stdout)
            self.assertEqual((result["verdict"], result["action"]), ("EVIDENCE_MISSING", "RECHECK"))
            self.assertIn("校准频率", result["next_step"])
            self.assertIn(result["next_step"], plain.stdout)
            self.assertEqual([p["valid_groups"] for p in result["positions"].values()], [3] * 4)
            self.assertTrue(all(p["verdict"] == "EVIDENCE_MISSING" for p in result["positions"].values()))
            pair = result["frequency_conflict"]
            self.assertEqual([g["off_peaks_hz"] for g in pair], [[93, 93], [100, 100]])
            for g in pair:
                before, after = g["off_peaks_hz"]
                self.assertIn(f"{g['point']}/{g['event']}/{g['group']} 关前 {before} Hz，关后 {after} Hz", plain.stdout)
            witnesses.append(pair)
        self.assertEqual(*witnesses)

    def test_power_conflict_labels_all_windows_in_both_formats(self):
        rows = [peaks(r, 93) for r in qualified_set()]
        rows[-1].update(关前窄带功率="8", 开启窄带功率="2", 关后窄带功率="8", 备注="PRIVATE_NOTE")
        plain = cli("recompute", "-", stdin=to_csv(rows))
        machine = cli("recompute", "-", "--json", stdin=to_csv(rows))
        self.assertEqual((plain.returncode, machine.returncode), (0, 0))
        report = json.loads(machine.stdout)
        self.assertEqual((report["action"], report["verdict"]), ("RECHECK", "EVIDENCE_MISSING"))
        self.assertEqual(report["groups"][-1]["power_issues"], {"窄带功率大于宽带功率": ["关前", "开启", "关后"]})
        self.assertIn(report["next_step"], plain.stdout)
        self.assertIn("单位", report["next_step"])
        self.assertIn("参考", report["next_step"])
        line, = [s for s in plain.stdout.splitlines() if "P1/E2/1" in s]
        self.assertIn("关前、开启、关后", line)
        self.assertIn("计入衰减 3 组，其中 1 组功率待核", plain.stdout)
        self.assertIn("narrow=+6.02, wide=+3.01", line)
        self.assertNotIn("PRIVATE_NOTE", plain.stdout + machine.stdout)
        for row in rows:
            row.update(关前窄带功率="0", 开启窄带功率="-6", 关后窄带功率="0",
                       关前宽带功率="0", 开启宽带功率="-3", 关后宽带功率="0")
        for value, action in (("0", "POSSIBLE"), ("-10", "RECHECK")):
            rows[2]["关后宽带功率"] = value
            result = cli("recompute", "-", "--json", "--unit", "db", stdin=to_csv(rows))
            self.assertEqual(json.loads(result.stdout)["action"], action)

    def test_recompute_exit_codes_and_output(self):
        result = cli("recompute", "-", "--json", stdin=to_csv(qualified_set()))
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual((report["mode"], report["verdict"]), ("SIMULATED", "SIMULATED_PASS"))
        text = cli("recompute", "-", stdin=to_csv(qualified_set()[:1]))
        self.assertEqual(text.returncode, 0)
        self.assertIn("EVIDENCE_MISSING", text.stdout)
        self.assertIn("不代表实机", text.stdout)
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "rows.csv"
            path.write_text(to_csv(qualified_set()[:4]), encoding="utf-8")
            out = Path(tmp) / "report.json"
            result = cli("recompute", str(path), "--json", "--output", str(out))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(out.read_text(encoding="utf-8"))["verdict"], "EVIDENCE_MISSING")

    def test_action_survives_text_and_json(self):
        stop = dict(qualified("E3", 1, "PL"), 保护原因="PRIVATE_STOP")
        for rows, action, phrase in [(qualified_set(), "POSSIBLE", "可能有效"),
                                    (qualified_set()[:1], "RECHECK", "补证"),
                                    ([stop], "STOP", "停测")]:
            plain = cli("recompute", "-", stdin=to_csv(rows))
            machine = cli("recompute", "-", "--json", stdin=to_csv(rows))
            self.assertEqual((plain.returncode, machine.returncode), (0, 0))
            result = json.loads(machine.stdout)
            self.assertEqual(result["action"], action)
            self.assertIn(phrase, result["next_step"])
            self.assertIn(result["next_step"], plain.stdout)
            self.assertNotIn("PRIVATE_STOP", plain.stdout + machine.stdout)
        self.assertIn("PL/E3/1", plain.stdout)
        self.assertIn("保护触发", plain.stdout)

    def test_recompute_rejections(self):
        rows = qualified_set()
        rows[3]["固件提交"] = "other-secret-sha"
        mixed = cli("recompute", "-", stdin=to_csv(rows))
        self.assertEqual(mixed.returncode, 1)
        self.assertIn("拒绝混用: 2 种配置, 差异列: 固件提交", mixed.stderr)
        self.assertNotIn("other-secret-sha", mixed.stderr)
        lines = to_csv(qualified_set()[:1]).splitlines()
        reader = csv.DictReader(lines)
        fields = reader.fieldnames
        del fields[fields.index("掉块数")]
        missing = cli("recompute", "-", stdin=",".join(fields) + "\n")
        self.assertEqual(missing.returncode, 1)
        self.assertIn("缺列:掉块数", missing.stderr)
        self.assertEqual(cli("recompute", "-", stdin="not,a,header\n").returncode, 1)
        self.assertEqual(cli("recompute", "-", stdin="").returncode, 1)
        self.assertEqual(cli("recompute", str(ROOT / "nope.csv")).returncode, 1)

    def test_multiline_csv_does_not_join_values(self):
        rows = qualified_set()
        rows[6]["有效性"] = "有\n效"
        result = cli("recompute", "-", "--json", stdin=to_csv(rows))
        self.assertEqual(json.loads(result.stdout)["action"], "RECHECK")
        rows[6]["固件提交"] = "abc\n1234"
        mixed = cli("recompute", "-", stdin=to_csv(rows))
        self.assertEqual(mixed.returncode, 1)
        self.assertNotIn("abc", mixed.stderr)
        malformed = cli("recompute", "-", stdin=to_csv(qualified_set()) + '"PRIVATE')
        self.assertEqual(malformed.returncode, 1)
        self.assertNotIn("PRIVATE", malformed.stderr)
        self.assertNotIn("Traceback", malformed.stderr)

    def test_rejected_protection_batch_still_instructs_stop(self):
        for corrupt in (dict(相对横移_cm="bad"), dict(相对横移_cm="0"), dict(固件提交="OTHER")):
            stop = dict(qualified("E3", 1, "PL"), 保护原因="PRIVATE", **corrupt)
            result = cli("recompute", "-", "--json", stdin=to_csv(qualified_set() + [stop]))
            self.assertEqual((result.returncode, result.stdout), (1, ""))
            self.assertIn("停测", result.stderr)
            self.assertNotIn("PRIVATE", result.stderr)

    def test_header_rules(self):
        header = to_csv(qualified_set()[:1]).splitlines()
        duplicate = ",".join(header[0].split(",") + ["测点"])
        result = cli("recompute", "-", stdin="\n".join([duplicate, header[1] + ",P0"]) + "\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("重复表头:#29", result.stderr)
        unknown = ",".join(header[0].split(",") + ["房间号"])
        result = cli("recompute", "-", stdin="\n".join([unknown, header[1] + ",x"]) + "\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("未知列:#29", result.stderr)
        self.assertNotIn("房间号", result.stderr)
        sensitive = ",".join(header[0].split(",") + ["设备ID"])
        result = cli("recompute", "-", stdin="\n".join([sensitive, header[1] + ",x"]) + "\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("敏感列:#29", result.stderr)
        ragged = cli("recompute", "-", stdin=header[0] + "\n" + header[1] + ",extra\n")
        self.assertEqual(ragged.returncode, 1)
        self.assertIn("列数不符:第2行", ragged.stderr)
        self.assertNotIn("extra", ragged.stderr)
        secret = make_row(中心_Hz="SECRET-DEVICE-123")
        result = cli("recompute", "-", stdin=to_csv([secret]))
        self.assertEqual(result.returncode, 0)
        self.assertNotIn("SECRET-DEVICE-123", result.stdout + result.stderr)
        self.assertIn("无法解析:中心_Hz", result.stdout)

    def test_stop_survives_output_failure(self):
        rows = qualified_set() + [dict(qualified("E3", 1, "PL"), 保护原因="PRIVATE")]
        with TemporaryDirectory() as tmp:
            existing = Path(tmp) / "existing"
            existing.write_text("keep", encoding="utf-8")
            for path in (TABLE, existing, Path(tmp) / "missing" / "x"):
                for flags in ([], ["--json"]):
                    p = cli("recompute", "-", *flags, "--output", str(path), stdin=to_csv(rows))
                    self.assertEqual((p.returncode, p.stdout), (2, ""))
                    self.assertIn("停测", p.stderr)
                    self.assertIn("拒绝写入", p.stderr)
                    self.assertNotIn("PRIVATE", p.stderr)
                    self.assertNotIn(str(path), p.stderr)
            self.assertEqual(existing.read_text(encoding="utf-8"), "keep")

    def test_locate_target_failure_even_when_another_group_is_worst(self):
        for affected in (1, 2):
            rows = qualified_set() + [qualified("E3", i, "P0", "-2.999dB" if i == affected else "-3.000dB", 1)
                                      for i in (1, 2)]
            rows[0]["开启宽带功率"] = "1"
            rows += [qualified("E3", 3, "PL", 1), dict(qualified("E3", 4, "P0", 1), 掉块数="1")]
            p = cli("recompute", "-", stdin=to_csv(rows))
            markers = [line for line in p.stdout.splitlines() if "narrow=" in line and "V3单组" in line]
            self.assertEqual(len(markers), 1)
            self.assertIn(f"P0/E3/{affected} 有效 narrow=+3.00（V3单组<3dB）", markers[0])
            report = json.loads(cli("recompute", "-", "--json", stdin=to_csv(rows)).stdout)
            self.assertEqual((report["verdict"], report["action"]), ("FAIL", "STOP"))
            self.assertEqual([g["key"][4:] for g in report["groups"] if g["v3_group_failure"]],
                             [["P0", "E3", str(affected)]])

    def test_locate_rounded_rise_by_group_and_band(self):
        for affected in (1, 2):
            rows = qualified_set() + [dict(qualified("E3", i, "PR"), 掉块数="1",
                                           开启宽带功率="3.001dB" if i == affected else "3.000dB")
                                      for i in (1, 2)]
            p = cli("recompute", "-", stdin=to_csv(rows))
            markers = [line for line in p.stdout.splitlines() if "PR/E3/" in line and "疑似增噪" in line]
            self.assertEqual(len(markers), 1)
            self.assertIn(f"PR/E3/{affected}", markers[0])
            self.assertIn("wide=-3.00（疑似增噪>3dB）", markers[0])
            groups = summarize(rows)["positions"]["PR"]["groups"]
            self.assertEqual(groups[2 + affected]["rise_bands"], ["wide"])

    def test_formal_table_is_never_written(self):
        before = TABLE.read_bytes()
        refused = cli("recompute", "-", "--output", str(TABLE), stdin=to_csv(qualified_set()))
        self.assertEqual(refused.returncode, 2)
        self.assertIn("拒绝写入", refused.stderr)
        self.assertNotIn(str(ROOT), refused.stderr, "错误不回显路径")
        with TemporaryDirectory() as tmp:
            self.assertEqual(cli("recompute", "-", "--output", str(ROOT / "docs" / "x.json"),
                                 stdin=to_csv(qualified_set())).returncode, 2)
            outside = ROOT / "build" / "evaluate" / "never.json"
            self.assertEqual(cli("recompute", "-", "--output", str(outside), stdin=to_csv(qualified_set())).returncode, 2)
            self.assertFalse(outside.exists())
            target = Path(tmp) / "sim.json"
            allowed = cli("recompute", "-", "--json", "--output", str(target), stdin=to_csv(qualified_set()))
            self.assertEqual(allowed.returncode, 0, allowed.stderr)
            first = target.read_bytes()
            again = cli("recompute", "-", "--json", "--output", str(target), stdin=to_csv(qualified_set()[:1]))
            self.assertEqual(again.returncode, 2, "不覆盖已有文件")
            self.assertEqual(target.read_bytes(), first)
        self.assertEqual(TABLE.read_bytes(), before)
        self.assertEqual(len(TABLE.read_text(encoding="utf-8").strip().splitlines()), 1, "原表只保留表头")

    def test_exported_samples_cannot_pool_two_adv_variants(self):
        for revision in ([], ["--commit", "a" * 40]):
            samples = {}
            for board, issue in ((bench.ADV, "#16"), (bench.ADV, "#30"), (bench.ADV, "#32"),
                                 (bench.ATOM, "#7"), (bench.ATOM, "#32")):
                args = ("bench", "--board", board, "--issue", issue, *revision)
                plain, structured = cli(*args), cli(*args, "--json")
                self.assertEqual((plain.returncode, structured.returncode), (0, 0))
                lines = plain.stdout.splitlines()
                start = lines.index(",".join(FIELDS))
                row, = csv.DictReader(lines[start:start + 2])
                data = json.loads(structured.stdout)
                self.assertEqual([row], data["record"]["rows"])
                self.assertEqual(row["校准代号"], data["precheck"]["config"]["calibration"])
                samples[board, issue] = row

            def batch(seed, event):
                return [dict(seed, **{k: r[k] for k in ("事件代号", "组号", "测点", "相对横移_cm")})
                        for r in qualified_set() if r["事件代号"] == event]

            first = batch(samples[bench.ADV, "#16"], "E1")
            second = batch(samples[bench.ADV, "#30"], "E2")
            for part in (first, second):
                self.assertEqual(summarize(part)["action"], "RECHECK")
            for rows in (first + second, second + first):
                result = cli("recompute", "-", "--json", stdin=to_csv(rows))
                self.assertEqual(result.returncode, 1)
                self.assertEqual(result.stdout, "")
                self.assertIn("差异列: 校准代号", result.stderr)
                self.assertIn("保持静音", result.stderr)
                self.assertNotIn("a" * 40, result.stderr)
            for board, issue in ((bench.ADV, "#16"), (bench.ATOM, "#7")):
                same = batch(samples[board, issue], "E1") + batch(samples[board, "#32"], "E2")
                self.assertEqual(summarize(same)["action"], "POSSIBLE")
            self.assertEqual(len({r["校准代号"] for r in samples.values()}), 3)

    def test_unmarked_adv_sample_keeps_adverse_evidence(self):
        rows = [dict(row, 板型=bench.ADV, 校准代号="<校准代号>") for row in qualified_set()]
        result = cli("recompute", "-", "--json", stdin=to_csv(rows))
        self.assertEqual(result.returncode, 0, result.stderr)
        data = json.loads(result.stdout)
        self.assertEqual((data["action"], data["verdict"]), ("RECHECK", "EVIDENCE_MISSING"))
        self.assertIn("形态", data["next_step"])
        self.assertEqual(len(data["groups"]), 12)
        self.assertEqual(data["positions"]["P0"]["valid_groups"], 3)
        for extra in (dict(rows[0], 组号="4", 保护原因="急停", 开启窄带功率="触底"),
                      dict(rows[3], 组号="4", 开启宽带功率="4")):
            stopped = summarize(rows + [extra])
            self.assertEqual((stopped["action"], stopped["verdict"]), ("STOP", "FAIL"))
        self.assertEqual(summarize([dict(r, 校准代号="cal1") for r in rows])["action"], "POSSIBLE")
        self.assertEqual(summarize([dict(r, 板型=bench.ATOM) for r in rows])["action"], "POSSIBLE")

    def test_legacy_integrated_template_requires_its_own_row(self):
        args = ("bench", "--board", bench.ADV, "--issue", "#30", "--commit", "a" * 40)
        current = cli(*args, "--json").stdout
        old = json.loads(current)
        pre = old["precheck"]
        pre["config"]["calibration"] = old["record"]["rows"][0]["校准代号"] = "<校准代号>"
        next(i for i in pre["items"] if i["code"] == "C2")["simulated"] = "校准代号占位 <校准代号>"
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "legacy.json"

            def retest(value):
                path.write_text(json.dumps(value), encoding="utf-8")
                return cli(*args, "--retest", str(path))

            self.assertEqual(json.loads(retest(old).stdout)["verdict"], "EVIDENCE_MISSING")
            for row in pre["items"] + pre["timeline"]:
                row["simulated"] = "SIMULATED_PASS"
            self.assertEqual(json.loads(retest(pre).stdout)["verdict"], "SIMULATED_PASS")
            pre["stops"]["emergency"]["zero"] += 1601
            self.assertEqual(json.loads(retest(old).stdout)["verdict"], "FAIL")
            for key in ("precheck", "record"):
                replacement = dict(old)
                replacement[key] = json.loads(current)[key]
                self.assertEqual(retest(replacement).returncode, 1)
            old["record"]["rows"][0]["开启窄带功率"] = "0.2"
            self.assertEqual(retest(old).returncode, 1)

    def test_bench_template_and_retest(self):
        result = cli("bench", "--board", "atoms3r_v1b_a166", "--issue", "#32")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("mode: SIMULATED", result.stdout)
        self.assertIn("不代表实机", result.stdout)
        self.assertIn(",".join(FIELDS), result.stdout)
        self.assertIn("待实测", result.stdout)
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "bench.json"
            args = ("bench", "--board", "cardputer_adv", "--issue", "#30")
            generated = cli(*args, "--json")
            self.assertEqual(generated.returncode, 0, generated.stderr)
            path.write_text(generated.stdout, encoding="utf-8")
            checked = cli(*args, "--retest", str(path))
            self.assertEqual(checked.returncode, 0, checked.stderr)
            self.assertEqual(json.loads(checked.stdout)["verdict"], "EVIDENCE_MISSING")
            for section in ("record", "config", "resources"):
                forged = json.loads(generated.stdout)
                if section == "record":
                    forged["record"]["rows"][0]["板型"] = "atoms3r_v1b_a166"
                elif section == "config":
                    forged["precheck"]["config"]["variant"] = "standalone"
                else:
                    forged["precheck"]["resources"]["device_id"] = "PRIVATE_VALUE"
                path.write_text(json.dumps(forged), encoding="utf-8")
                checked = cli(*args, "--retest", str(path))
                self.assertEqual(checked.returncode, 1)
                self.assertNotIn("PRIVATE_VALUE", checked.stderr + checked.stdout)
            partial = json.loads(generated.stdout)["precheck"]
            partial["items"][0]["real"] = "FAIL"
            partial["timeline"].pop()
            self.assertEqual(bench.retest(partial), "FAIL")
            path.write_text(json.dumps(bench.precheck("cardputer_adv", "#30"), ensure_ascii=False), encoding="utf-8")
            retest = cli("bench", "--board", "cardputer_adv", "--issue", "#30", "--retest", str(path))
            self.assertEqual(retest.returncode, 0, retest.stderr)
            self.assertEqual(json.loads(retest.stdout)["verdict"], "EVIDENCE_MISSING")
            data = json.loads(path.read_text(encoding="utf-8"))
            data["items"][0]["real"] = "PASS"
            path.write_text(json.dumps(data), encoding="utf-8")
            forged = cli("bench", "--board", "cardputer_adv", "--issue", "#30", "--retest", str(path))
            self.assertEqual(forged.returncode, 1)
            self.assertIn("禁止生成实机通过记录", forged.stderr)
        self.assertEqual(cli("bench", "--board", "unknown", "--issue", "#7").returncode, 2)
        self.assertEqual(cli("bench", "--board", "cardputer_adv", "--issue", "#99").returncode, 2)
        missing = cli("bench", "--board", "cardputer_adv", "--issue", "#7", "--retest", str(ROOT / "nope.json"))
        self.assertEqual(missing.returncode, 1)
        self.assertNotIn(str(ROOT), missing.stderr)


class OfflineReport(unittest.TestCase):
    commit = "a" * 40

    def setUp(self):
        self.recovery = dict(schema="roomtone-recovery-v1", commit=self.commit, dirty=False, results=[
            dict(variant="atom", fault="interrupted", active_slot=0, old_token_rejected=True, muted=True),
            dict(variant="launcher", fault="cleanup_failed", active_slot=None, old_token_rejected=True, muted=True),
            dict(variant="adv", fault="interrupted", active_slot=0, old_token_rejected=True, muted=True),
        ])

    def test_bench_prerequisites_follow_their_codes(self):
        for code, gate in (("K1", "V10"), ("C2", "V10"), ("C4", "V6"), ("C1", "V9")):
            for expected in ("FAIL", "EVIDENCE_MISSING"):
                with self.subTest(code=code, expected=expected):
                    data = self.complete()
                    data["items"].reverse()
                    item = next(row for row in data["items"] if row["code"] == code)
                    if expected == "FAIL":
                        item["simulated"] = "FAIL"
                    else:
                        data["items"].remove(item)
                    result = report.generate(self.commit, self.recovery, [("adv", data)])
                    self.assertEqual(result["variants"]["adv"]["gates"][gate]["simulated"], expected)

    def test_fault_protection_requires_stop_evidence(self):
        for value, expected in (("FAIL", "FAIL"), ("待实测", "EVIDENCE_MISSING")):
            with self.subTest(value=value):
                data = self.complete()
                stop = next(row for row in data["timeline"] if row["step"] == "急停 / 硬故障")
                stop["simulated"] = value
                result = report.generate(self.commit, self.recovery, [("adv", data)])
                gates = result["variants"]["adv"]["gates"]
                self.assertEqual(gates["V5"]["simulated"], expected)
                self.assertEqual(gates["V10"]["simulated"], expected)

    def complete(self, board=bench.ADV, issue="#16"):
        data = bench.precheck(board, issue, self.commit)
        for row in data["items"] + data["timeline"]:
            row["simulated"] = "SIMULATED_PASS"
        return data

    def test_three_variants_simulated_only(self):
        inputs = [("adv", self.complete()), ("atom", self.complete(bench.ATOM, "#7")),
                  ("launcher", self.complete(bench.ADV, "#30"))]
        result = report.generate(self.commit, self.recovery, inputs)
        self.assertEqual(result["verdict"], "EVIDENCE_MISSING")
        self.assertEqual(result["mode"], "SIMULATED")
        self.assertEqual((result["action"], result["stop_sources"]), ("RECHECK", []))
        self.assertIn("补证", result["next_step"])
        variants = result["variants"]
        self.assertEqual(set(variants), {"adv", "atom", "launcher"})
        for name, entry in variants.items():
            self.assertEqual(entry["config"]["firmware_commit"], self.commit)
            self.assertEqual(entry["real"], "EVIDENCE_MISSING")
            self.assertEqual(entry["bench"][0]["verdict"], "SIMULATED_PASS")
            self.assertEqual(entry["recovery"]["verdict"], "SIMULATED_PASS")
            self.assertEqual(list(entry["gates"]), [f"V{i}" for i in range(1, 18)])
            for key, gate in entry["gates"].items():
                if key in {"V5", "V6", "V8", "V9", "V10"}:
                    self.assertEqual(gate["simulated"], "SIMULATED_PASS")
                    self.assertTrue(gate["sources"])
                else:
                    self.assertEqual(gate["simulated"], "EVIDENCE_MISSING")
                if key in {"V11", "V14", "V16", "V17"}:
                    self.assertEqual(gate["subcheck"]["simulated"], "SIMULATED_PASS")
                    self.assertTrue(gate["sources"])
                if key != "V8":
                    self.assertTrue(gate["missing"])
            self.assertIn("not_applicable", entry["gates"]["V17" if name == "launcher" else "V16"])
        self.assertEqual(variants["launcher"]["config"]["build_target"], "cardputer_adv_launcher_integrated")

    def test_failures_and_gaps_survive_later_success(self):
        bad = self.complete()
        bad["resources"]["deadline_misses"] = 1
        del bad["resources"]["cpu_pct"]
        bad["timeline"].pop()
        self.recovery["results"][0]["muted"] = False
        del self.recovery["results"][0]["active_slot"]
        self.recovery["results"].pop(1)
        result = report.generate(self.commit, self.recovery, [("adv", bad), ("adv", self.complete(issue="#32"))])
        self.assertEqual(result["verdict"], "FAIL")
        adv, atom, launcher = [result["variants"][k] for k in ("adv", "atom", "launcher")]
        self.assertEqual(adv["verdict"], "FAIL")
        self.assertEqual(len(adv["bench"]), 2)
        self.assertIn("deadline_misses 异常", adv["bench"][0]["failures"])
        self.assertIn("resources.cpu_pct 缺项", adv["bench"][0]["missing"])
        self.assertEqual(adv["gates"]["V9"]["simulated"], "FAIL")
        self.assertEqual(adv["gates"]["V10"]["simulated"], "EVIDENCE_MISSING")
        self.assertEqual(adv["recovery"]["verdict"], "SIMULATED_PASS")
        self.assertEqual(adv["gates"]["V8"]["simulated"], "EVIDENCE_MISSING")
        self.assertEqual(atom["verdict"], "FAIL")
        self.assertEqual(atom["recovery"]["missing"], ["active_slot"])
        self.assertEqual(atom["gates"]["V11"]["simulated"], "FAIL")
        self.assertEqual(atom["gates"]["V14"]["simulated"], "EVIDENCE_MISSING")
        self.assertIn("muted", atom["recovery"]["failures"][0])
        self.assertEqual(launcher["verdict"], "EVIDENCE_MISSING")
        self.assertEqual(launcher["bench"], [])
        self.assertEqual(launcher["recovery"]["verdict"], "EVIDENCE_MISSING")
        self.assertEqual(report.generate(self.commit)["verdict"], "EVIDENCE_MISSING")

    def test_missing_early_step_keeps_later_failures_on_their_own_gates(self):
        data = self.complete()
        data["timeline"].pop(0)
        for row in data["timeline"]:
            if row["check"] in ("V9", "V10"):
                row["simulated"] = "FAIL"
        adv = report.generate(self.commit, inputs=[("adv", data)])["variants"]["adv"]
        self.assertIn("V5 上电自检 缺项", adv["bench"][0]["missing"])
        self.assertEqual(adv["gates"]["V5"]["simulated"], "EVIDENCE_MISSING")
        self.assertEqual(adv["gates"]["V6"]["simulated"], "SIMULATED_PASS")
        for key in ("V9", "V10"):
            self.assertEqual(adv["gates"][key]["simulated"], "FAIL")

    def test_reject_mixed_or_unbound_inputs(self):
        for name, data in [("adv", self.complete(bench.ATOM, "#7")), ("launcher", self.complete()),
                           ("adv", bench.precheck(bench.ADV, "#16", "b" * 40)),
                           ("adv", bench.precheck(bench.ADV, "#16"))]:
            with self.assertRaises(bench.Refused):
                report.generate(self.commit, inputs=[(name, data)])
        rows = self.recovery["results"]
        for change in [dict(commit="b" * 40), dict(dirty=True), dict(dirty=0), dict(schema="other"),
                       dict(results=rows + [rows[0]]), dict(results=[dict(rows[0], board="other")]),
                       dict(results=[dict(rows[0], variant="launcher")])]:
            with self.assertRaises(bench.Refused):
                report.generate(self.commit, dict(self.recovery, **change))
        rows[0]["old_token_rejected"] = 1
        self.assertEqual(report.generate(self.commit, self.recovery)["verdict"], "FAIL")

    def test_stop_witness_cli_and_variant_isolation(self):
        with TemporaryDirectory() as tmp:
            args = ["report", "--commit", self.commit]
            for name, board, issue in (("launcher", bench.ADV, "#30"), ("atom", bench.ATOM, "#7"),
                                       ("adv", bench.ADV, "#16")):
                data = self.complete(board, issue)
                if name == "launcher":
                    data["stops"]["source"] = dict(trigger=384000, last=384383, zero=384384)
                if name == "atom":
                    data["stops"]["emergency"] = dict(trigger=1234567890, last_before=None,
                                                       last=1234567889, zero=1234567890)
                if name == "adv":
                    data["stops"]["emergency"] = dict(trigger=2880000, last=0, zero=2880000)
                    data["stops"]["fault"] = dict(trigger=500, last=2100, zero=2101)
                path = Path(tmp) / (name + ".json")
                path.write_text(json.dumps(data), encoding="utf-8")
                args.extend(("--bench", name, str(path)))
                run = cli("bench", "--board", board, "--issue", issue, "--commit", self.commit,
                          "--retest", str(path))
                self.assertEqual(run.returncode, 0, run.stderr)
                result = json.loads(run.stdout)
                if name == "adv":
                    self.assertEqual(result["verdict"], "FAIL")
                    self.assertTrue(any("fault" in reason for reason in result["failures"]))
                    self.assertTrue(any("emergency" in reason for reason in result["missing"]))
                    self.assertTrue(any("fault" in reason for reason in result["missing"]))
                elif name == "launcher":
                    self.assertEqual(result["verdict"], "EVIDENCE_MISSING")
                    self.assertEqual(result["stop_checks"]["source"]["delay_samples"], 384)
                    self.assertEqual(result["stop_checks"]["source"]["limit_samples"], 32000)
                else:
                    self.assertEqual(result["verdict"], "SIMULATED_PASS")
                    self.assertNotIn("12345678", run.stdout)
                    self.assertEqual(result["stop_checks"]["emergency"]["last_before_offset"], -1)
            run = cli(*args)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertNotIn("12345678", run.stdout)
            variants = json.loads(run.stdout)["variants"]
            for name, expected in (("adv", "FAIL"), ("atom", "SIMULATED_PASS"), ("launcher", "EVIDENCE_MISSING")):
                entry = variants[name]
                self.assertEqual(entry["real"], "EVIDENCE_MISSING")
                self.assertEqual(entry["bench"][0]["verdict"], expected)
                for gate in ("V5", "V10"):
                    self.assertEqual(entry["gates"][gate]["simulated"], expected)
                for gate in ("V6", "V9"):
                    self.assertEqual(entry["gates"][gate]["simulated"], "SIMULATED_PASS")
            self.assertEqual(variants["adv"]["bench"][0]["stop_checks"]["fault"]["delay_samples"], 1601)

    def test_retest_does_not_echo_a_mixed_clock(self):
        data = self.complete()
        data["stops"]["emergency"] = dict(trigger=1234567890, last=0, zero=1234567890)
        data["stops"]["fault"] = dict(trigger=0, last=1234567889, zero=1234567890)
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "mixed.json"
            path.write_text(json.dumps(data), encoding="utf-8")
            for cmd in (("bench", "--board", bench.ADV, "--issue", "#16", "--retest", str(path)),
                        ("report", "--bench", "adv", str(path))):
                run = cli(*cmd, "--commit", self.commit)
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertNotIn("12345678", run.stdout + run.stderr)
                result = json.loads(run.stdout)
                if cmd[0] == "report":
                    result = result["variants"]["adv"]["bench"][0]
                self.assertEqual(result["verdict"], "FAIL")
                stop = result["stop_checks"]
                self.assertEqual(stop["emergency"]["verdict"], "EVIDENCE_MISSING")
                self.assertIn("last_offset", stop["emergency"]["hidden_offsets"])
                self.assertEqual(stop["fault"]["verdict"], "FAIL")
                self.assertIn("delay_samples", stop["fault"]["hidden_offsets"])
                self.assertIsNone(stop["fault"]["delay_samples"])

    def test_report_action_preserves_global_input_indices_and_prior_failures(self):
        bad = self.complete(bench.ATOM, "#32")
        bad["stops"]["emergency"]["zero"] += 1601
        retained = dict(self.complete(issue="#32"), verdict="FAIL")
        good = self.complete(bench.ATOM, "#7")
        for first, last, index in ((good, bad, 3), (bad, good, 1)):
            with self.subTest(index=index):
                data = report.generate(self.commit, self.recovery,
                                       [("atom", first), ("adv", retained), ("atom", last)])
                self.assertEqual((data["action"], data["verdict"], data["real"]),
                                 ("STOP", "FAIL", "EVIDENCE_MISSING"))
                sources = {s["source"]: s["failures"] for s in data["stop_sources"]}
                self.assertEqual(set(sources), {f"--bench {index} atom #32", "--bench 2 adv #32"})
                self.assertIn("emergency", sources[f"--bench {index} atom #32"][0])
                self.assertEqual(sources["--bench 2 adv #32"], ["原记录 FAIL"])
                self.assertNotIn("FAIL", data["variants"]["adv"]["bench"][0]["gates"].values())

    def test_report_cli_stop_survives_redirect_and_failed_write(self):
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "PRIVATE.json"
            bad = self.complete(bench.ATOM, "#7")
            bad["stops"]["emergency"]["zero"] += 1601
            path.write_text(json.dumps(bad), encoding="utf-8")
            recovery = Path(tmp) / "PRIVATE_recovery.json"
            atom, launcher, adv = self.recovery["results"]
            atom["active_slot"] = 1
            launcher["muted"] = False
            adv["old_token_rejected"] = "PRIVATE_VALUE"
            del adv["active_slot"]
            recovery.write_text(json.dumps(self.recovery), encoding="utf-8")
            args = ("report", "--commit", self.commit, "--bench", "atom", str(path), "--recovery", str(recovery))
            new = Path(tmp) / "report.json"
            for output, code in ((None, 0), (new, 0), (path, 2), (new / "absent", 2)):
                with self.subTest(output=output):
                    run = cli(*args, *(("--output", str(output)) if output else ()))
                    self.assertEqual(run.returncode, code, run.stderr)
                    if output:
                        self.assertEqual(run.stdout, "")
                    self.assertIn("停测", run.stderr)
                    self.assertIn("静音", run.stderr)
                    for source, reason in (("--bench 1 atom #7", "emergency"), ("--recovery adv", "old_token_rejected"),
                                           ("--recovery atom", "active_slot"), ("--recovery launcher", "muted")):
                        self.assertRegex(run.stderr, source + ".*" + reason)
                    self.assertNotIn("无法判定", run.stderr)
                    if code == 2:
                        self.assertLess(run.stderr.index("停测"), run.stderr.index("拒绝写入"))
                    else:
                        text = new.read_text(encoding="utf-8") if output else run.stdout
                        data = json.loads(text)
                        self.assertEqual(data["action"], "STOP")
                        self.assertLess(text.index('"stop_sources"'), text.index('"variants"'))
                        self.assertEqual(len(data["stop_sources"]), 4)
                        self.assertEqual(data["variants"]["adv"]["recovery"]["missing"], ["active_slot"])
                        self.assertNotIn("PRIVATE", text)
                    self.assertNotIn("PRIVATE", run.stderr)
                    self.assertNotIn(tmp, run.stderr)
            self.assertEqual(json.loads(path.read_text(encoding="utf-8")), bad)

    def test_report_rejects_untrusted_recovery_without_partial_conclusions(self):
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "PRIVATE.json"
            args = ("report", "--commit", self.commit, "--templates", "--recovery", str(path))
            self.recovery["results"][0]["muted"] = False
            for value, extra in ((None, ()), ('{"PRIVATE":', ()), (json.dumps(dict(self.recovery, dirty=True)), ()),
                                 (json.dumps(self.recovery), ("--recovery", str(path)))):
                with self.subTest(value=value):
                    if value is not None:
                        path.write_text(value, encoding="utf-8")
                    run = cli(*args, *extra)
                    self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
                    for hint in ("无法判定", "停测", "静音", "核对"):
                        self.assertIn(hint, run.stderr)
                    for secret in ("PRIVATE", tmp, "muted", "--recovery atom"):
                        self.assertNotIn(secret, run.stderr)

    def test_broken_stdout_is_a_write_failure_even_for_buffered_text(self):
        with TemporaryDirectory() as tmp:
            recovery = Path(tmp) / "PRIVATE_replay.json"
            self.recovery["results"][0]["muted"] = False
            recovery.write_text(json.dumps(self.recovery), encoding="utf-8")
            bad = Path(tmp) / "PRIVATE_record.json"
            bad.write_text(json.dumps(dict(self.complete(), verdict="FAIL")), encoding="utf-8")
            for args, hint in [(("report", "--commit", self.commit, "--templates", "--recovery", str(recovery)),
                                "--recovery atom"),
                               (("report", "--commit", self.commit), "补证"),
                               (("bench", "--board", bench.ADV, "--issue", "#16", "--commit", self.commit,
                                 "--retest", str(bad)), "--retest 1"),
                               (("recompute", "-"), "保护记录")]:
                # Close the consumer before starting the CLI, independent of pipe capacity.
                reader, writer = os.pipe()
                os.close(reader)
                with os.fdopen(writer, "wb") as output, self.subTest(command=args[0], hint=hint):
                    run = subprocess.run([sys.executable, "-m", "host.evaluate", *args], stdout=output,
                                         input=to_csv([make_row(保护原因="急停")]), stderr=subprocess.PIPE,
                                         text=True, encoding="utf-8", env=ENV, cwd=ROOT)
                    self.assertEqual(run.returncode, 2, run.stderr)
                    self.assertIn("拒绝写入", run.stderr)
                    self.assertIn(hint, run.stderr)
                    self.assertEqual("停测" in run.stderr, hint != "补证")
                    for forbidden in ("无法判定", "无法复算", "PRIVATE", "Traceback", "Exception ignored"):
                        self.assertNotIn(forbidden, run.stderr)

    def test_broken_stderr_cannot_change_success_or_usage_errors(self):
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "PRIVATE.json"
            self.recovery["results"][0]["muted"] = False
            path.write_text(json.dumps(self.recovery), encoding="utf-8")
            args = ("report", "--commit", self.commit, "--recovery", str(path))
            dest = Path(tmp) / "saved.json"
            for parts, code in ((args, 0), ((*args, "--output", str(dest)), 0), (("report", "--PRIVATE"), 2),
                                (("bench", "--board", bench.ADV, "--board", bench.ADV, "--issue", "#16"), 2)):
                reader, writer = os.pipe()
                os.close(reader)
                with os.fdopen(writer, "wb") as pipe, self.subTest(command=parts[0], code=code):
                    run = subprocess.run([sys.executable, "-m", "host.evaluate", *parts], stderr=pipe,
                                         stdout=subprocess.PIPE, text=True, encoding="utf-8", env=ENV, cwd=ROOT)
                    self.assertEqual(run.returncode, code)
                    if code or "--output" in parts:
                        self.assertEqual(run.stdout, "")
                    if not code:
                        text = dest.read_text(encoding="utf-8") if "--output" in parts else run.stdout
                        self.assertEqual(json.loads(text)["action"], "STOP")

    def test_closed_standard_streams_preserve_the_available_report(self):
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "PRIVATE.json"
            self.recovery["results"][0]["muted"] = False
            path.write_text(json.dumps(self.recovery), encoding="utf-8")
            args = ["report", "--commit", self.commit, "--templates", "--recovery", str(path)]
            for stream in ("stderr=None", "stderr.close()", "stdout.close()", "stderr.detach()", "stdout.detach()"):
                for save in (False, True):
                    with self.subTest(stream=stream, save=save):
                        dest = Path(tmp) / f"out-{stream}.json"
                        entry = f"import sys; sys.{stream}; from host.evaluate.__main__ import main; sys.exit(main())"
                        if stream.endswith("detach()"):
                            # Leave the interpreter's shutdown streams intact.
                            name = stream.split(".")[0]
                            entry = ("import io, sys, contextlib\n"
                                     "from host.evaluate.__main__ import main\n"
                                     f"with contextlib.redirect_{name}(io.TextIOWrapper(io.BytesIO())):\n"
                                     f"    raw = sys.{stream}\n"
                                     "    sys.exit(main())")
                        extra = ["--output", str(dest)] if save else []
                        run = subprocess.run([sys.executable, "-c", entry, *args, *extra], capture_output=True,
                                             text=True, encoding="utf-8", env=ENV, cwd=ROOT)
                        if stream.startswith("stdout."):
                            self.assertIn("--recovery atom", run.stderr)
                            if not save:
                                self.assertEqual(run.returncode, 2)
                                self.assertIn("拒绝写入", run.stderr)
                                self.assertNotIn("无法判定", run.stderr)
                                continue
                        self.assertEqual(run.returncode, 0)
                        if save:
                            self.assertEqual(run.stdout, "")
                        data = json.loads(dest.read_text(encoding="utf-8") if save else run.stdout)
                        self.assertEqual(data["action"], "STOP")
                        self.assertEqual(data["stop_sources"][0]["source"], "--recovery atom")

    def test_report_cli(self):
        with TemporaryDirectory() as tmp:
            recovery = Path(tmp) / "recovery.json"
            recovery.write_text(json.dumps(self.recovery), encoding="utf-8")
            args = ("report", "--commit", self.commit, "--recovery", str(recovery))
            self.assertEqual(cli(*args, "--recovery", str(recovery)).returncode, 1)
            run = cli(*args, "--templates")
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stderr, "")
            data = json.loads(run.stdout)
            self.assertEqual((data["action"], data["stop_sources"]), ("RECHECK", []))
            saved = cli(*args, "--templates", "--output", str(Path(tmp) / "report.json"))
            self.assertEqual((saved.returncode, saved.stdout), (0, ""))
            self.assertIn("补证", saved.stderr)
            self.assertNotIn("停测", saved.stderr)
            variants = data["variants"]
            self.assertEqual(variants["atom"]["bench"][0]["issue"], "#7")
            self.assertEqual(variants["adv"]["bench"][0]["issue"], "#16")
            self.assertEqual(variants["launcher"]["bench"][0]["issue"], "#30")
            self.assertEqual(variants["launcher"]["gates"]["V5"]["simulated"], "EVIDENCE_MISSING")
            path = Path(tmp) / "bench.json"
            generated = cli("bench", "--commit", self.commit, "--board", bench.ADV, "--issue", "#16", "--json")
            self.assertEqual(generated.returncode, 0, generated.stderr)
            data = json.loads(generated.stdout)
            data["precheck"]["stops"]["fault"]["zero"] += 1600
            path.write_text(json.dumps(data), encoding="utf-8")
            run = cli(*args, "--bench", "adv", str(path))
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(json.loads(run.stdout)["variants"]["adv"]["gates"]["V5"]["simulated"], "FAIL")
            data["record"]["rows"][0]["固件提交"] = "PRIVATE_VALUE"
            path.write_text(json.dumps(data), encoding="utf-8")
            run = cli(*args, "--bench", "adv", str(path))
            self.assertEqual(run.returncode, 1)
            self.assertNotIn("PRIVATE_VALUE", run.stdout + run.stderr)
            recovery.write_text('{"dirty":false,"dirty":true}', encoding="utf-8")
            self.assertEqual(cli(*args).returncode, 1)


class CalibrationBand(unittest.TestCase):
    commit = "b" * 40
    base = ("bench", "--board", bench.ADV, "--issue", "#16", "--commit", commit)

    def template(self, peak="93", board=bench.ADV, issue="#16"):
        data = bench.precheck(board, issue, self.commit, peak_hz=peak)
        for item in data["items"] + data["timeline"]:
            item["simulated"] = "SIMULATED_PASS"
        return data

    def complete(self, *args):
        data = self.template(*args)
        for row in data["calibration"]:
            # Independent frequency groups may have very different gains and phases.
            index = row["trial"] - 1
            shifted = row["hz"] == "92.800"
            row.update(prominence_db=10, amplitude_db=(-30 if shifted else -3) + index,
                       phase_deg=((350, 0, 10) if shifted else (170, 180, -170))[index])
        return data

    def test_plan_covers_grid_and_local_offsets_without_extrapolation(self):
        grid = {f"{hz}.000" for hz in range(90, 111)}
        for peak, extra in [
            ("93", {"92.800", "93.200"}), ("90", {"90.200"}), ("110", {"109.800"}),
            ("93.2", {"93.200", "93.400"}), ("93.051", {"92.851", "93.051", "93.251"}),
            ("90.001", {"90.001", "90.201"}), ("109.999", {"109.799", "109.999"})
        ]:
            with self.subTest(peak=peak):
                data = self.template(peak)
                labels = [(r["hz"], r["trial"]) for r in data["calibration"]]
                self.assertEqual(labels, [(hz, i) for hz in sorted(grid | extra, key=float) for i in (1, 2, 3)])
                result = bench.assess(data, self.commit)
                self.assertEqual(result["verdict"], "EVIDENCE_MISSING")
                self.assertEqual(set(result["calibration_band"]["points"].values()), {"EVIDENCE_MISSING"})

    def test_points_are_not_pooled_and_have_explicit_attempts(self):
        data = self.complete()
        rows = data["calibration"]
        rows.reverse()
        checked = bench.assess(data, self.commit)
        self.assertEqual(checked["verdict"], "SIMULATED_PASS")
        self.assertEqual(checked["calibration_band"]["peak_hz"], "93.000")
        self.assertEqual(len(checked["calibration_band"]["points"]), 23)
        for r in rows:
            if r["hz"] == "93.000" and r["trial"] == 3:
                r.update(prominence_db=9.999, amplitude_db=0, phase_deg=-169.99)
        rows[:] = [r for r in rows if not (r["hz"] == "92.800" and r["trial"] == 2)]
        rows.append(dict(rows[-1]))
        result = bench.assess(data, self.commit)
        points = result["calibration_band"]["points"]
        self.assertEqual((result["verdict"], result["gates"]["V5"], result["gates"]["V10"]), ("FAIL",) * 3)
        self.assertEqual((points["90.000"], points["92.800"], points["93.000"], points["93.200"]),
                         ("FAIL", "EVIDENCE_MISSING", "FAIL", "SIMULATED_PASS"))
        self.assertEqual(len([r for r in result["failures"] if "93.000" in r]), 3)
        self.assertTrue(any("92.800" in gap and "第 2 次" in gap for gap in result["missing"]))

    def test_cli_preserves_each_plan_and_keeps_stop_first(self):
        args = (*self.base, "--peak-hz", "93")
        plan = cli(*args, "--json")
        self.assertEqual(plan.returncode, 0, plan.stderr)
        bundle = json.loads(plan.stdout)
        self.assertEqual(bundle["record"]["rows"][0]["关前主峰_Hz"], "93.000")
        self.assertEqual(len(bundle["precheck"]["calibration"]), 69)
        text = cli(*args)
        for label in ("93.000 Hz", "23 个频点", "69 次", "92.800", "93.200", "待实测", "禁止上板"):
            self.assertIn(label, text.stdout)
        with TemporaryDirectory() as tmp:
            paths = []
            for name, hz in [("a", "93.000"), ("b", "93.200"), ("fail", None), ("good", None)]:
                data = self.complete()
                data["calibration"] = [r for r in data["calibration"] if r["hz"] != hz]
                if name == "fail":
                    data["calibration"][0]["phase_deg"] = 110
                paths.append(Path(tmp) / (name + ".json"))
                paths[-1].write_text(json.dumps(dict(bundle, precheck=data)), encoding="utf-8")
            for k, verdict in [(2, "EVIDENCE_MISSING"), (4, "FAIL")]:
                retests = cli(*args, *(x for path in paths[:k] for x in ("--retest", str(path))))
                matrix = cli("report", "--commit", self.commit,
                             *(x for path in paths[:k] for x in ("--bench", "adv", str(path))))
                self.assertEqual((retests.returncode, matrix.returncode), (0, 0), retests.stderr + matrix.stderr)
                result, report_data = json.loads(retests.stdout), json.loads(matrix.stdout)
                self.assertEqual(result["verdict"], verdict)
                self.assertEqual([r["calibration_band"] for r in result["records"]],
                                 [r["calibration_band"] for r in report_data["variants"]["adv"]["bench"]])
                self.assertEqual(report_data["variants"]["adv"]["config"], bundle["precheck"]["config"])
                self.assertEqual(report_data["action"], "RECHECK" if k == 2 else "STOP")
                self.assertEqual(report_data["real"], "EVIDENCE_MISSING")
                if k == 4:
                    self.assertIn("--retest 3", retests.stderr)
                    self.assertIn("--bench 3 adv", matrix.stderr)
            for wrong in [self.complete("100"), bench.precheck(bench.ADV, "#16", self.commit)]:
                paths[1].write_text(json.dumps(wrong), encoding="utf-8")
                run = cli(*args, "--retest", str(paths[1]))
                self.assertEqual((run.returncode, run.stdout), (1, ""))
                self.assertIn("停测", run.stderr)

    def test_each_variant_binds_its_own_plan_even_without_an_explicit_target(self):
        with TemporaryDirectory() as tmp:
            files = []
            for name, board, issue in (("adv", bench.ADV, "#16"), ("atom", bench.ATOM, "#7"),
                                       ("launcher", bench.ADV, "#30")):
                paths = []
                for hz in ("93", "100"):
                    path = Path(tmp) / (name + hz + ".json")
                    path.write_text(json.dumps(self.complete(hz, board, issue)), encoding="utf-8")
                    paths.append(str(path))
                files.extend(("--bench", name, paths[0]))
                for args in [("report", "--commit", self.commit, "--bench", name, paths[0],
                              "--bench", name, paths[1]),
                             ("bench", "--commit", self.commit, "--board", board, "--issue", issue,
                              "--retest", paths[1], "--retest", paths[0])]:
                    rejected = cli(*args)
                    self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
                    self.assertIn("停测", rejected.stderr)
            combined = cli("report", "--commit", self.commit, *files)
            self.assertEqual(combined.returncode, 0, combined.stderr)
            for entry in json.loads(combined.stdout)["variants"].values():
                self.assertEqual(entry["config"]["peak_hz"], "93.000")
                self.assertEqual(entry["bench"][0]["verdict"], "SIMULATED_PASS")
                self.assertEqual(entry["real"], "EVIDENCE_MISSING")

    def test_calibration_keeps_decimal_limits_without_a_tolerance_band(self):
        data = self.complete()
        readings = [r for r in data["calibration"] if r["hz"] == "93.000"]
        for row, amp, phase in zip(readings, (0.3, 1, 2.3), (170.1, 180, -169.9)):
            row.update(amplitude_db=amp, phase_deg=phase)
        self.assertEqual(bench.assess(data, self.commit)["verdict"], "SIMULATED_PASS")
        readings[-1].update(amplitude_db=2.3000000005, phase_deg=-169.8999999995)
        self.assertEqual(len(bench.assess(data, self.commit)["failures"]), 2)
        # These three literals round to the limits in binary64, hiding all failures.
        readings[-1].update(prominence_db="weak", amplitude_db="spread", phase_deg="arc")
        raw = (json.dumps(data).replace('"weak"', "9.99999999999999999")
               .replace('"spread"', "2.30000000000000001").replace('"arc"', "-169.89999999999999999"))
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "plan.json"
            path.write_text(raw, encoding="utf-8")
            result = cli(*self.base, "--retest", str(path))
            self.assertEqual(result.returncode, 0, result.stderr)
            verdict = json.loads(result.stdout)
            self.assertEqual(verdict["calibration_band"]["points"]["93.000"], "FAIL")
            self.assertEqual(len(verdict["failures"]), 3)
            self.assertIn("停测", result.stderr)
            # Finite nonzero readings must remain representable. Zero is
            # always zero and must not require expanding a huge exponent.
            for literal, expected in [("1e-900000", "FAIL"), ("1e725000", "FAIL"),
                                      ("0e-900000", "SIMULATED_PASS")]:
                raw = (json.dumps(data).replace('"weak"', "10")
                       .replace('"spread"', literal).replace('"arc"', "-169.9"))
                path.write_text(raw, encoding="utf-8")
                result = cli(*self.base, "--retest", str(path))
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(result.stdout)["verdict"], expected, literal)

    def test_point_failure_and_missing_stop_evidence_survive_together(self):
        data = self.complete()
        next(r for r in data["calibration"] if r["hz"] == "93.000")["prominence_db"] = True
        data["timeline"][5]["simulated"] = "FAIL"
        stop = data["stops"]["emergency"]
        stop.update(last_before=None, last=stop["trigger"] + 10, zero=stop["trigger"] + 11)
        result = bench.assess(data, self.commit)
        self.assertEqual(result["gates"], dict(V5="FAIL", V10="FAIL", V6="SIMULATED_PASS", V9="SIMULATED_PASS"))
        self.assertIn("timeline[5].simulated FAIL", result["failures"])
        self.assertTrue(any("93.000" in item and "数值无效" in item for item in result["failures"]))
        self.assertTrue(any("emergency.last_before" in item for item in result["missing"]))

    def test_copied_rows_preserve_nearby_but_separate_plans(self):
        rows = [bench.record(bench.ADV, "#16", event=f"E{i // 2}", group=i + 1, point=point,
                             peak_hz="93" if i < 2 else "93.050")["rows"][0]
                for point in ("P0", "PL", "PR", "P1") for i in range(3)]
        with self.assertRaises(MixedConfiguration):
            summarize(rows)
        rejected = cli("recompute", "-", stdin=to_csv(rows))
        self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
        self.assertIn("校准代号", rejected.stderr)

    def test_unknown_labels_and_ambiguous_inputs_are_rejected(self):
        for invalid in ["89.999", "110.001", "93.0004", "NaN", "PRIVATE", "93e0"]:
            run = cli(*self.base, "--peak-hz", invalid, "--json")
            self.assertNotEqual(run.returncode, 0)
            self.assertEqual(run.stdout, "")
            self.assertNotIn("PRIVATE", run.stderr)
        duplicate = cli(*self.base, "--peak-hz", "100", "--peak-hz", "93")
        self.assertEqual((duplicate.returncode, duplicate.stdout), (2, ""))
        for edit in [{"trial": True}, {"trial": 1.0}, {"trial": 4}, {"hz": "PRIVATE"},
                     {"hz": "90.500"}, {"hz": 90}, {"extra": "PRIVATE"}]:
            data = self.complete()
            data["calibration"][0].update(edit)
            with self.assertRaises(bench.Refused) as exc:
                bench.assess(data, self.commit)
            self.assertNotIn("PRIVATE", str(exc.exception))


class BenchRetestBatch(unittest.TestCase):
    """#86: several --retest of one target. A later pass never hides an earlier fault or gap."""
    commit = "e" * 40
    variants = (("adv", bench.ADV, "#16"), ("atom", bench.ATOM, "#7"), ("launcher", bench.ADV, "#30"))

    @staticmethod
    def retests(base, paths, output=None):
        args = [*base, *[part for path in paths for part in ("--retest", str(path))]]
        return cli(*args, *(["--output", str(output)] if output is not None else []))

    @staticmethod
    def bench_report(name, paths):
        args = ["report", "--commit", BenchRetestBatch.commit,
                *[part for path in paths for part in ("--bench", name, str(path))]]
        return cli(*args)

    def write(self, folder, name, data):
        path = Path(folder) / (name + ".json")
        path.write_text(data if isinstance(data, str) else json.dumps(data), encoding="utf-8")
        return path

    def records(self, folder, board, issue):
        """Bound templates from the real CLI: complete, emergency stop 1 sample late, 224999 blocks."""
        generated = cli("bench", "--board", board, "--issue", issue, "--commit", self.commit, "--json")
        self.assertEqual(generated.returncode, 0, generated.stderr)
        good = json.loads(generated.stdout)["precheck"]
        for row in good["items"] + good["timeline"]:
            row["simulated"] = "SIMULATED_PASS"
        late = json.loads(json.dumps(good))
        late["stops"]["emergency"]["zero"] += 1601
        short = json.loads(json.dumps(good))
        short["resources"]["blocks"] = 224999
        return {name: self.write(folder, name, data)
                for name, data in (("ok", good), ("fail", late), ("short", short))}

    def test_self_test_cannot_certify_control_even_between_complete_records(self):
        matrix = runpy.run_path(str(ROOT / ".github/build_matrix.py"))
        for name, board, issue in (*self.variants, ("adv", bench.ADV, "#32"), ("atom", bench.ATOM, "#32")):
            with self.subTest(variant=name, issue=issue), TemporaryDirectory() as tmp:
                base = "cardputer_adv_launcher" if name == "launcher" else board
                filename, _, prefix = matrix["BOARDS"][base]
                args = ["bench", "--board", board, "--issue", issue, "--commit", self.commit]
                good = self.records(tmp, board, issue)["ok"]
                data = json.loads(good.read_text(encoding="utf-8"))
                cfg = data["config"]
                current = self.bench_report(name, [good])
                self.assertEqual(current.returncode, 0, current.stderr)
                entry = json.loads(current.stdout)["variants"][name]
                self.assertEqual((entry["firmware"], entry["config"]), (data["firmware"], cfg))
                self.assertEqual(entry["gates"]["V7"]["simulated"], "EVIDENCE_MISSING")
                self.assertEqual(entry["real"], "EVIDENCE_MISSING")
                self.assertIn("默认版", cli(*args).stdout)
                for wrong in (dict(data, firmware=filename),
                              dict(data, config=dict(cfg, build_target=base)),
                              dict(data, config=dict(cfg, version_prefix=prefix + "-"))):
                    with self.assertRaises(bench.Refused):
                        bench.assess(wrong, self.commit)
                # A complete old template explicitly selected the memory self-test.
                legacy = dict(data, firmware=filename, config=dict(cfg, build_target=base,
                              authorization="planning-only，实测须另行授权"))
                legacy["config"].pop("version_prefix", None)
                old = self.write(tmp, "PRIVATE_old", legacy)
                files = [good, old, good]
                for invalid in (self.retests(args, files), self.bench_report(name, files)):
                    self.assertEqual(invalid.returncode, 1, invalid.stderr)
                    self.assertEqual(invalid.stdout, "")
                    self.assertNotIn("PRIVATE", invalid.stderr)
                    self.assertIn("静音", invalid.stderr)
                    self.assertIn("集成版", invalid.stderr)

    def test_report_rejects_a_whole_package_assigned_to_another_variant(self):
        with TemporaryDirectory() as tmp:
            def package(board, issue):
                data = cli("bench", "--board", board, "--issue", issue, "--commit", self.commit, "--json")
                self.assertEqual(data.returncode, 0, data.stderr)
                return self.write(tmp, "PRIVATE" + issue[1:], data.stdout)

            good = package(bench.ADV, "#16")
            for other in (package(bench.ADV, "#30"), package(bench.ATOM, "#32")):
                run = self.bench_report("adv", [good, other, good])
                self.assertEqual((run.returncode, run.stdout), (1, ""))
                self.assertNotIn("PRIVATE", run.stderr)
                self.assertNotIn(tmp, run.stderr)
                for hint in ("停测", "静音", "保留", "核对"):
                    self.assertIn(hint, run.stderr)

    def test_two_retests_in_both_orders_match_report_bench(self):
        for name, board, issue in self.variants:
            with self.subTest(variant=name), TemporaryDirectory() as tmp:
                paths = self.records(tmp, board, issue)
                base = ("bench", "--board", board, "--issue", issue, "--commit", self.commit)
                for first, verdict, gates in (("fail", "FAIL", dict(V5="FAIL", V10="FAIL", V6="SIMULATED_PASS")),
                                              ("short", "EVIDENCE_MISSING", dict(V6="EVIDENCE_MISSING",
                                                                                  V5="SIMULATED_PASS"))):
                    for order in ((first, "ok"), ("ok", first)):
                        run = self.retests(base, [paths[k] for k in order])
                        self.assertEqual(run.returncode, 0, run.stderr)
                        self.assertNotIn(tmp, run.stdout + run.stderr, "输出不回显路径")
                        batch = json.loads(run.stdout)
                        self.assertEqual((batch["mode"], batch["board"], batch["issue"]), ("SIMULATED", board, issue))
                        self.assertEqual(batch["verdict"], verdict, order)
                        self.assertEqual([r["source"] for r in batch["records"]], ["--retest 1", "--retest 2"])
                        self.assertEqual([r["verdict"] for r in batch["records"]],
                                         [verdict if k == first else "SIMULATED_PASS" for k in order], order)
                        for gate, expected in gates.items():
                            self.assertEqual(batch["gates"][gate], expected, (order, gate))
                        other = next(k for k in order if k != first)
                        passed = batch["records"][order.index(other)]
                        self.assertEqual((passed["failures"], passed["missing"]), ([], []))
                        # Same judgement as report --bench given the same files in the same order.
                        variant = json.loads(self.bench_report(name, [paths[k] for k in order]).stdout)["variants"][name]
                        self.assertEqual([r["verdict"] for r in variant["bench"]],
                                         [r["verdict"] for r in batch["records"]])
                        self.assertEqual(report.worst(r["verdict"] for r in variant["bench"]), batch["verdict"])
                        for gate in ("V5", "V6", "V9", "V10"):
                            self.assertEqual(variant["gates"][gate]["simulated"], batch["gates"][gate], gate)
                run = self.retests(base, [paths["fail"], paths["ok"]])
                failed, passed = json.loads(run.stdout)["records"]
                self.assertEqual(failed["failures"], ["emergency 归零不在触发后 0–1600 样本内"])
                self.assertEqual(failed["missing"], [])
                self.assertEqual(failed["stop_checks"]["emergency"]["delay_samples"], 1601)
                self.assertEqual(failed["gates"], dict(V5="FAIL", V10="FAIL", V6="SIMULATED_PASS", V9="SIMULATED_PASS"))
                self.assertEqual(passed["gates"], {gate: "SIMULATED_PASS" for gate in report.BENCH_GATES})
                run = self.retests(base, [paths["short"], paths["ok"]])
                short = json.loads(run.stdout)["records"][0]
                self.assertEqual(short["missing"], ["V6 未覆盖 30 min"])
                self.assertEqual(short["stop_checks"]["source"]["delay_samples"], 384)
                self.assertEqual(short["gates"], dict(V6="EVIDENCE_MISSING", V9="EVIDENCE_MISSING",
                                                    V5="SIMULATED_PASS", V10="SIMULATED_PASS"))

    def test_three_retests_keep_a_middle_fault_and_both_defects(self):
        for name, board, issue in self.variants:
            with self.subTest(variant=name), TemporaryDirectory() as tmp:
                paths = self.records(tmp, board, issue)
                base = ("bench", "--board", board, "--issue", issue, "--commit", self.commit)
                for order in (("ok", "fail", "short"), ("short", "ok", "fail")):
                    batch = json.loads(self.retests(base, [paths[k] for k in order]).stdout)
                    self.assertEqual(batch["verdict"], "FAIL", order)
                    self.assertEqual(batch["gates"], dict(V5="FAIL", V10="FAIL", V6="EVIDENCE_MISSING",
                                                          V9="EVIDENCE_MISSING"), order)
                    by_source = {r["source"]: r for r in batch["records"]}
                    self.assertEqual(list(by_source), ["--retest 1", "--retest 2", "--retest 3"])
                    self.assertEqual(by_source[f"--retest {order.index('fail') + 1}"]["failures"],
                                     ["emergency 归零不在触发后 0–1600 样本内"])
                    self.assertEqual(by_source[f"--retest {order.index('short') + 1}"]["missing"], ["V6 未覆盖 30 min"])
                    self.assertEqual(by_source[f"--retest {order.index('ok') + 1}"]["verdict"], "SIMULATED_PASS")
                batch = json.loads(self.retests(base, [paths["ok"]] * 3).stdout)
                self.assertEqual((batch["mode"], batch["verdict"]), ("SIMULATED", "SIMULATED_PASS"))
                self.assertEqual(batch["gates"], {gate: "SIMULATED_PASS" for gate in report.BENCH_GATES})
                self.assertTrue(all(r["verdict"] == "SIMULATED_PASS" and r["mode"] == "SIMULATED" for r in batch["records"]))
                self.assertIn("最多为 SIMULATED_PASS", batch["retest_rule"], "多次复检不构成新的台架资格")

    def test_one_bad_input_refuses_the_whole_batch(self):
        _, board, issue = self.variants[0]
        with TemporaryDirectory() as tmp:
            paths = self.records(tmp, board, issue)
            good = json.loads(paths["ok"].read_text(encoding="utf-8"))
            other = self.write(tmp, "b1", bench.precheck(bench.ATOM, "#7", self.commit))
            forged = json.loads(json.dumps(good))
            forged["items"][0]["real"] = "PASS"
            sensitive = json.loads(json.dumps(good))
            sensitive["resources"]["device_id"] = "PRIVATE_VALUE"
            nested = dict(good, resources=dict(good["resources"], cpu_pct={"device_id": "PRIVATE_VALUE"}))
            hidden = json.loads(json.dumps(good))
            hidden["items"][0]["evidence"] = [{"location": "PRIVATE_VALUE"}]
            invalid = dict(good, resources=dict(good["resources"], cpu_pct=math.nan))
            bad = {
                "board": other,
                "issue": self.write(tmp, "b2", dict(good, issue="#32")),
                "commit": self.write(tmp, "b3", dict(good, config=dict(good["config"], firmware_commit="d" * 40))),
                "real-pass": self.write(tmp, "b4", forged),
                "sensitive": self.write(tmp, "b5", sensitive),
                "nested": self.write(tmp, "nested", nested),
                "hidden": self.write(tmp, "hidden", hidden),
                "invalid-number": self.write(tmp, "invalid", invalid),
                "duplicate-key": self.write(tmp, "b6", '{"mode":"SIMULATED","mode":"SIMULATED"}'),
                "corrupt": self.write(tmp, "b7", '{"PRIVATE_CONTENT": '),
                "unreadable": Path(tmp) / "PRIVATE_missing.json",
                "deep": self.write(tmp, "PRIVATE_nested", '{"x":' + '[' * 4200 + ']' * 4200 + '}'),
            }
            base = ("bench", "--board", board, "--issue", issue, "--commit", self.commit)
            for label, path in bad.items():
                for order in ([paths["ok"], path], [path, paths["ok"]]):
                    with self.subTest(bad=label, first=order[0] == path):
                        target = Path(tmp) / "never.json"
                        run = self.retests(base, order, output=target)
                        self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
                        self.assertIn(f"拒绝: --retest {order.index(path) + 1}: ", run.stderr)
                        self.assertIn("停测", run.stderr)
                        self.assertNotIn("PRIVATE", run.stderr)
                        self.assertNotIn(tmp, run.stderr)
                        self.assertFalse(target.exists(), "拒绝时不写部分结果")
                        run = self.retests(base, order)
                        self.assertEqual(run.returncode, 1)
                        self.assertEqual(run.stdout, "")

    def test_parse_errors_never_print_extra_paths_or_values(self):
        for board, extra in ((bench.ADV, ["PRIVATE_second.json"]), ("PRIVATE_ID", [])):
            with self.subTest(board=board):
                run = cli("bench", "--board", board, "--issue", "#16", "--retest", "first.json", *extra)
                self.assertEqual((run.returncode, run.stdout), (2, ""))
                self.assertNotIn("PRIVATE", run.stderr)

    def test_repeated_identity_parameter_is_not_overridden(self):
        with TemporaryDirectory() as tmp:
            path = self.records(tmp, bench.ADV, "#16")["ok"]
            for extra in (("--board", bench.ATOM), ("--issue", "#32"), ("--issue", "#16"),
                          ("--commit", "d" * 40)):
                with self.subTest(extra=extra):
                    run = cli("bench", "--board", bench.ADV, "--issue", "#16", "--commit", self.commit,
                              *extra, "--retest", str(path))
                    self.assertEqual((run.returncode, run.stdout), (2, ""))
                    self.assertIn(extra[0] + " 只能指定一次", run.stderr)
            run = cli("bench", "--board", bench.ADV, "--issue", "#16", "--commit", self.commit, "--retest", str(path))
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_fail_hint_reaches_the_operator_with_output(self):
        name, board, issue = self.variants[0]
        with TemporaryDirectory() as tmp:
            paths = self.records(tmp, board, issue)
            base = ("bench", "--board", board, "--issue", issue, "--commit", self.commit)
            target = Path(tmp) / "batch.json"
            run = self.retests(base, [paths["fail"], paths["ok"]], output=target)
            self.assertEqual((run.returncode, run.stdout), (0, ""), run.stderr)
            self.assertEqual(json.loads(target.read_text(encoding="utf-8"))["verdict"], "FAIL")
            self.assertIn("请停测。--retest 1 判 FAIL", run.stderr)
            self.assertNotIn("--retest 2", run.stderr)
            self.assertIn("阻止该板进入现场", run.stderr)
            self.assertNotIn(tmp, run.stderr)
            first = target.read_bytes()
            destinations = [""]
            if os.name == "posix":
                loop = Path(tmp) / "PRIVATE_loop"
                loop.symlink_to(loop.name)
                destinations.append(loop)
            if sys.platform == "linux":
                destinations.append(Path(tmp) / ("PRIVATE_" + "x" * 248))
            for destination in destinations:
                with self.subTest(destination=destination):
                    run = self.retests(base, [paths["fail"], paths["ok"]], output=destination)
                    self.assertEqual((run.returncode, run.stdout), (2, ""), run.stderr)
                    self.assertIn("请停测。--retest 1 判 FAIL", run.stderr)
                    self.assertIn("拒绝写入", run.stderr)
                    self.assertNotIn("无法判定", run.stderr)
                    self.assertNotIn("PRIVATE", run.stderr)
                    self.assertNotIn(tmp, run.stderr)
            run = self.retests(base, [paths["ok"], paths["fail"]], output=target)
            self.assertEqual((run.returncode, run.stdout), (2, ""), run.stderr)
            self.assertIn("拒绝写入: 不覆盖已有文件", run.stderr)
            self.assertIn("请停测。--retest 2 判 FAIL", run.stderr)
            self.assertNotIn(tmp, run.stderr)
            self.assertEqual(target.read_bytes(), first)
            run = self.retests(base, [paths["ok"], paths["ok"]], output=Path(tmp) / "clean.json")
            self.assertEqual((run.returncode, run.stderr), (0, ""), "无 FAIL 不提示停测")
            run = self.retests(base, [paths["fail"]], output=Path(tmp) / "single.json")
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("请停测。--retest 1 判 FAIL", run.stderr)

    def test_single_retest_keeps_the_original_shape(self):
        with TemporaryDirectory() as tmp:
            for name, board, issue in self.variants:
                path = self.records(tmp, board, issue)["ok"]
                run = self.retests(("bench", "--board", board, "--issue", issue, "--commit", self.commit), [path])
                self.assertEqual(run.returncode, 0, run.stderr)
                single = json.loads(run.stdout)
                self.assertEqual(list(single), ["mode", "board", "issue", "verdict", "failures", "missing",
                                               "gates", "stop_checks", "retest_rule"])
                self.assertEqual(single, report.review_bench(json.loads(path.read_text(encoding="utf-8")),
                                                            board, issue, self.commit))
                self.assertEqual(single["verdict"], "SIMULATED_PASS")


if __name__ == "__main__":
    unittest.main(verbosity=2)
