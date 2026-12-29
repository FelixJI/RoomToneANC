"""End-to-end resonance checks, observation limits and damaged result streams."""
import json
import math
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from host.evaluate import bench, ramp, reconstruction, resonance
from host.plant.build import run_cpp


def cli(*args):
    return subprocess.run([sys.executable, "-B", "-X", "utf8", "-m", "host.evaluate", "resonance", *args],
                          cwd=ROOT, capture_output=True, encoding="utf-8", timeout=260)


class Replay(unittest.TestCase):
    def test_synthesis_and_fit(self):
        for test in ("modal", "decay", "reconstruction", "ramp"):
            with self.subTest(test=test):
                print(run_cpp(f"tests/plant/{test}.cpp"), end="")

    def test_default_walk(self):
        p = cli()
        self.assertEqual(p.returncode, 0, p.stderr)
        for message in ("仅限主机模拟", "校准拒绝", "未启动", "运行中止", "保持至末尾",
                        "拖尾证据不足", "留出段", "勿加大音量"):
            self.assertIn(message, p.stdout)
        self.assertEqual(p.stdout.count("模拟功率衰减"), 1)

    def test_peak_label_and_refusals(self):
        p = cli("--json", "--peak-hz", "99.123")
        self.assertEqual(p.returncode, 0, p.stderr)
        report = json.loads(p.stdout)
        self.assertEqual(report["peak_hz"], "99.123")
        self.assertEqual({r["hz"] for r in report["cases"]}, {99.123})
        self.assertEqual((report["mode"], report["real"]), ("SIMULATED", "EVIDENCE_MISSING"))
        quiet = report["cases"][1]
        self.assertEqual((quiet["stage"], quiet["control_blocks"], quiet["attenuation_db"]),
                         ("idle", 0, None))
        for arg in ("89.999", "93.1234", "110.001", "PRIVATE", "NaN"):
            p = cli("--peak-hz", arg)
            self.assertEqual(p.returncode, 1)
            self.assertFalse(p.stdout)
            self.assertNotIn(arg, p.stderr)
        for extra in (("--peak-hz", "94"), ("--matrix",), ("--reference",)):
            self.assertEqual(cli("--peak-hz", "93", *extra).returncode, 2)

    def test_matrix(self):
        p = cli("--matrix", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        report = json.loads(p.stdout)
        self.assertTrue(bench.assert_anonymous(report))
        rows = report["cases"]
        self.assertEqual(len(rows), 444)
        self.assertEqual(len({(r["hz"], r["delay_samples"], r["seed"], r["time_ms"],
                               r["mix_percent"], r["detune_hz"]) for r in rows}), 444)
        direct = [r for r in rows if not r["time_ms"]]
        self.assertEqual(len(direct), 12)
        self.assertTrue(all(r["decay"]["time_ms"] is None and r["stage"] != "rejected" for r in direct))
        self.assertGreaterEqual(sum(r["stage"] == "held" for r in direct), 9)
        for ms, fraction, rejects in ((15, 100, 0), (100, 100, 36), (100, 30, 0)):
            group = [r for r in rows if r["time_ms"] == ms and r["mix_percent"] == fraction]
            self.assertEqual(len(group), 36)
            self.assertEqual(sum(r["stage"] == "rejected" for r in group), rejects)
        self.assertIn("合计", resonance.render(report))
        self.assertTrue(any(r["stage"] == "stopped" for r in rows))
        for r in rows:
            fit = r["decay"]
            if r["stage"] == "rejected":
                self.assertIsNone(fit["holdout_db"])
                self.assertEqual(r["peak_command"], 0)
            elif r["time_ms"]:
                self.assertEqual(fit["reason"], "supported")
                self.assertLess(abs(fit["time_ms"]/r["time_ms"]-1), .15)
                self.assertGreater(fit["holdout_db"], 6)
            if r["stage"] == "held":
                self.assertGreater(r["attenuation_db"], 20)
            else:
                self.assertIsNone(r["attenuation_db"])
            self.assertLessEqual(r["peak_command"], .25000001)

        self.check_reconstruction(rows)

    def test_reconstruct_command(self):
        p = cli("--reconstruct", "--peak-hz", "93")
        self.assertEqual(p.returncode, 0, p.stderr)
        for message in ("仅限主机模拟", "93.000 Hz", "校准拒绝", "未启动", "运行中止", "保持至末尾",
                        "事前已退出", "24 ms 后退出", "不能推断扬声器实际停声"):
            self.assertIn(message, p.stdout)
        self.assertEqual(cli("--reconstruct", "--reference").returncode, 2)
        bad = cli("--reconstruct", "--peak-hz", "PRIVATE")
        self.assertEqual(bad.returncode, 1)
        self.assertNotIn("PRIVATE", bad.stderr)

    def check_reconstruction(self, ordinary):
        p = cli("--matrix", "--reconstruct", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        report = json.loads(p.stdout)
        self.assertTrue(bench.assert_anonymous(report))
        self.assertEqual((report["mode"], report["real"]), ("SIMULATED", "EVIDENCE_MISSING"))
        cases = report["cases"]
        steady = [r for r in cases if r["group"] == "steady"]
        self.assertEqual(len(steady), len(ordinary))
        gains = 0
        for r, expected in zip(steady, ordinary):
            # Compare every original result with a separate non-study build.
            base, fit = r["baseline"], r["candidate"]
            self.assertEqual({k: base[k] if k in base else r[k] for k in expected}, expected)
            if r["installed"]:
                self.assertEqual(r["decay"]["reason"], "supported")
                self.assertTrue(base["control_blocks"])
            else:
                self.assertEqual(base, fit)
            if base["stage"] == "held":
                self.assertEqual(fit["stage"], "held")
            if fit["stage"] == "held":
                self.assertGreater(fit["attenuation_db"], 15)
                gains += base["stage"] != "held"
            else:
                self.assertIsNone(fit["attenuation_db"])
            self.assertLessEqual(fit["peak_command"], .25000001)
        self.assertGreater(gains, 120)

        worse = [r for r in cases if r["group"] == "counterexample"]
        self.assertEqual({r["hz"] for r in worse}, {91.779, 98.349})
        for r in worse:
            self.assertEqual(r["baseline"]["stage"], "held")
            self.assertEqual(r["candidate"]["reason"], "lost_lock")
            self.assertIsNone(r["candidate"]["attenuation_db"])

        expected = {"withdraw": ("source_lost", 24), "rival": ("lost_lock", 104),
                    "split": ("lost_lock", 5000), "shift": ("frequency", 1000),
                    "gain": ("lost_lock", 104), "disconnect": ("lost_lock", 104)}
        for name, (reason, limit) in expected.items():
            trials = [r for r in cases if r["event"] == name]
            self.assertEqual(len(trials), 7)
            joint = [r for r in trials if r["group"] == "matched"]
            self.assertEqual({r["detune_hz"] for r in joint}, {-1, 0, 1})
            for r in trials:
                for side in reconstruction.METHODS:
                    result = r[side]
                    self.assertIsNone(result["attenuation_db"])
                    if result["event_state"] == "early":
                        self.assertEqual(r["group"], "disturbed")
                        self.assertLessEqual(result["blocks"], report["event_block"])
                        self.assertIsNone(result["after_event_ms"])
                    else:
                        self.assertEqual(result["event_state"], "stopped")
                        self.assertEqual(result["reason"], reason)
                        self.assertEqual(result["after_event_ms"], (result["blocks"]-2289)*8)
                        if name == "split":
                            self.assertTrue(0 < result["after_event_ms"] <= limit)
                        else:
                            self.assertEqual(result["after_event_ms"], limit)
            if name == "split":
                for r in joint:
                    self.assertGreater(r["candidate"]["after_event_ms"], r["baseline"]["after_event_ms"])
        text = reconstruction.render(report)
        self.assertIn("独立反例", text)
        self.assertIn("最多延后", text)

        self.check_ramp(steady)

    def test_confirmation_on_last_block_cannot_start_a_ramp(self):
        # In this correlated background, confirmation first succeeds
        # after the last block. There is no next ticket for either method.
        plan = (90002, 37, 150, 30, -1, 10, 1, 700, 11657, 0)
        with patch.object(ramp, "_trials", return_value=[("colored", plan, 16, 1)]):
            row, = ramp.compare("90.002")["cases"]
        self.assertEqual(row["decay"]["reason"], "supported")
        self.assertEqual(row["baseline"], row["candidate"])
        self.assertEqual(row["candidate"]["reason"], "not_started")
        self.assertIsNone(row["enable_block"])
        self.assertFalse(row["installed"])
        self.assertEqual(row["decision"], "inactive")

    def test_ramp_command(self):
        p = cli("--ramp-check", "--peak-hz", "93")
        self.assertEqual(p.returncode, 0, p.stderr)
        for message in ("仅限主机模拟", "冻结预测 → 渐入校正", "事前已退出 → 24 ms 后退出",
                        "改善证据不足", "±0.4%", "延后", "不能推断实际停声", "--ramp-check --matrix"):
            self.assertIn(message, p.stdout)
        for bad in ("--reference", "--reconstruct"):
            self.assertEqual(cli("--ramp-check", bad).returncode, 2)
        bad = cli("--ramp-check", "--peak-hz", "PRIVATE")
        self.assertEqual(bad.returncode, 1)
        self.assertNotIn("PRIVATE", bad.stderr)

    def check_ramp(self, previous):
        p = cli("--ramp-check", "--matrix", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        report = json.loads(p.stdout)
        self.assertTrue(bench.assert_anonymous(report))
        self.assertEqual((report["experiment"], report["mode"], report["real"]),
                         ("ramp_check", "SIMULATED", "EVIDENCE_MISSING"))
        cases = report["cases"]
        # The internal drive and fit evidence stays out of the public results.
        for row in cases:
            self.assertIn(row["decision"], ramp.DECISIONS)
            self.assertTrue({"drive", "commands", "excitation"}.isdisjoint(row))
        steady = [r for r in cases if r["group"] == "steady"]
        self.assertEqual(len(steady), 444)
        added = 0
        for row, frozen in zip(steady, previous):
            self.assertEqual(row["baseline"], frozen["candidate"])
            for key in ("decay", "hz", "delay_samples", "time_ms", "mix_percent", "detune_hz", "seed", "installed"):
                self.assertEqual(row[key], frozen[key])
            if row["baseline"]["stage"] == "held":
                self.assertEqual(row["candidate"]["stage"], "held")
            elif row["candidate"]["stage"] == "held":
                added += 1
                self.assertGreater(row["candidate"]["attenuation_db"], 15)
        self.assertGreaterEqual(added, 15)

        for r in cases:
            before, after = r["baseline"], r["candidate"]
            self.assertEqual(before["first_control_block"], after["first_control_block"])
            self.assertLessEqual(abs(r["gain_step"]), .004)
            if r["decision"] == "adjusted":
                self.assertTrue(r["installed"] and r["gain_step"])
                self.assertGreaterEqual(min(before["blocks"], after["blocks"]), r["enable_block"] + 250)
            else:
                self.assertEqual(r["gain_step"], 0)
                self.assertEqual(before, after)
            if r["event_block"] is not None:
                for side in (before, after):
                    self.assertIsNone(side["attenuation_db"])
                    if side["event_state"] == "stopped":
                        self.assertEqual(side["after_event_ms"], (side["blocks"] - r["event_block"])*8)
                    else:
                        self.assertIsNone(side["after_event_ms"])
        worse = [r for r in cases if r["group"] == "regression"]
        self.assertEqual({r["hz"] for r in worse}, {91.779, 92.217, 98.524})
        for r in worse:
            self.assertEqual((r["baseline"]["stage"], r["candidate"]["reason"]), ("held", "lost_lock"))
        colored, = [r for r in cases if r["group"] == "colored"]
        self.assertEqual((colored["decision"], colored["candidate"]["stage"]), ("unstable", "held"))
        # Same path and noise. The fade should veto this particular adjustment.
        ambiguity, = [r for r in cases if r["group"] == "ambiguity"]
        recovery, = [r for r in cases if r["group"] == "previous" and r["hz"] == ambiguity["hz"]]
        self.assertEqual((recovery["decision"], recovery["baseline"]["reason"], recovery["candidate"]["stage"]),
                         ("adjusted", "lost_lock", "held"))
        self.assertEqual((ambiguity["event"], ambiguity["decision"], ambiguity["candidate"]["event_state"]),
                         ("fade", "trend", "still_active"))
        self.assertEqual(ambiguity["event_block"] - ambiguity["enable_block"], 125)
        # Four useful adjustments also get vetoed, including a steady input.
        missed = [r for r in cases if r["group"] == "missed"]
        self.assertEqual([(r["hz"], r["event"], r["candidate"]["blocks"]) for r in missed],
                         [(90, "none", 1314), (102.888, "rise", 1877),
                          (103.492, "fade", 1877), (103.9, "rise", 1902)])
        for r in missed:
            self.assertEqual((r["decision"], r["candidate"]["reason"]), ("trend", "lost_lock"))
        withdraw = [r for r in cases if r["event"] == "withdraw"]
        self.assertEqual(len(withdraw), 6)
        self.assertTrue(any(r["baseline"]["event_state"] == "early" for r in withdraw))
        for r in withdraw:
            self.assertEqual((r["candidate"]["reason"], r["candidate"]["after_event_ms"]), ("source_lost", 24))
            if r["group"] == "startup":
                self.assertEqual(r["decision"], "incomplete")
        slow, = [r for r in cases if r["group"] == "startup" and r["event"] == "split" and r["hz"] == 93]
        self.assertGreater(slow["candidate"]["after_event_ms"], slow["baseline"]["after_event_ms"])
        summary = ramp.render(report)
        for message in ("校正导致提前失锁", "相关背景", "17 秒后仍控制", "延后",
                        "无法排除时间趋势", "错过改善", "102.888 Hz"):
            self.assertIn(message, summary)

    def test_known_response(self):
        p = cli("--reference", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        report = json.loads(p.stdout)
        self.assertTrue(bench.assert_anonymous(report))
        self.assertIn("跳过校准", report["scope"])
        self.assertIn("尾音", resonance.render(report))
        rows = report["cases"]
        self.assertEqual(len(rows), 160)
        for r in rows:
            self.assertGreater(r["peak_command"], 0)
            self.assertIsNotNone(r["digital_zero_sample"])
            if r["time_ms"]:
                self.assertGreater(r["tail_rms"], 0)
                self.assertGreater(r["envelope_100ms"], 0)
            else:
                self.assertEqual((r["tail_rms"], r["envelope_100ms"]), (0, 0))
            if r["after_event_ms"] is not None:
                self.assertEqual(r["scoring_samples"], 160000)
                self.assertLessEqual(r["after_event_ms"], 1000)
                self.assertIsNotNone(r["attenuation_db"])
            else:
                self.assertLessEqual(r["digital_zero_sample"], 30*16000)
                self.assertIsNone(r["attenuation_db"])
        direct = [r for r in rows if r["scenario"] == "direct"]
        self.assertEqual(len(direct), 16)
        self.assertTrue(all(r["attenuation_db"] > 24 for r in direct))
        matched = [r for r in rows if r["scenario"] == "matched"]
        self.assertEqual(len(matched), 16)
        for r in matched:
            if not r["drift_hz"] or r["delay_samples"] == 37:
                self.assertGreater(r["attenuation_db"], 18)
        # The same source in the same plant, with the wrong dynamics.
        for key in ("omitted", "short", "long"):
            group = [r for r in rows if r["scenario"] == key]
            self.assertEqual(len(group), 16)
            self.assertLess(sum(r["attenuation_db"] is not None for r in group),
                            sum(r["attenuation_db"] is not None for r in matched))


class InvalidReply(unittest.TestCase):
    @staticmethod
    def attach_drive(before, after, delay=37):
        # Supply a piecewise-real example at maximum calibrated gain.
        # Ramp by 0.01 per report, taper back to any declared pause.
        if after[2] not in ("trend", "adjusted", "inconclusive", "out_of_range"):
            return
        enabled = int(after[1])
        peak = min(float(before[8]), float(after[8]))
        # A stop on either side can bound the last shared commands.
        history = max((before[6], after[6]), key=lambda s: s.count(","))
        edges = [int(k) for k in history.split(",") if k]
        reports = [289+(125*j+9)//10 for j in range(1, 241)]
        after[2] += ":93,4,1.0001e-6"
        for i in range(0, len(edges), 2):
            if not edges[i]:
                return
            stop = edges[i+1] if i+1 < len(edges) else 3290
            run = [k for k in reports if edges[i] <= k <= stop]
            previous = 0.
            for j, k in enumerate(run):
                start = (k-enabled)*128 + delay
                if start >= 32000:
                    return
                level = min(peak, .01*(j+1), .01*(len(run)-1-j), .001*(k-enabled))
                if level != previous:
                    after[2] += f":{start},{4*level},0"
                    previous = level

    def test_ramp_needs_a_command_inside_the_observation_window(self):
        # [1164, 1414) ends before the first command, or before the
        # known path delay has carried even one commanded sample to the mic.
        for first, delay in ((0, 37), (1414, 37), (1402, 1536), (1402, 1557)):
            plan = (93000, delay, 150, 30, -1, 1, 1, 700, 6000, 0)
            stopped = f"lost_lock 1614 {first} {1614-first} .09 - supported 150 -1 20 20"
            held = f"held 3289 {first} {3289-first} .12 26 supported 150 -1 20 20"
            if not first:
                stopped = held = "lost_lock 1614 0 0 0 - supported 150 -1 20 20"
            base = ("1 1164 inactive 0 " + stopped).split()

            def check(decision, outcome):
                replies = [base, ("1 1164 " + decision + " " + outcome).split()]
                self.attach_drive(*replies, delay)
                with patch.object(ramp, "_trials", return_value=[("steady", plan, 16, 0)]), \
                        patch.object(resonance, "_run", return_value=iter(replies)):
                    return ramp.compare("93")

            self.assertEqual(check("weak_drive 0", stopped)["cases"][0]["decision"], "weak_drive")
            for decision in ("adjusted .002", "inconclusive 0", "out_of_range 0", "trend 0"):
                with self.subTest(first=first, delay=delay, decision=decision), self.assertRaises(bench.Refused):
                    check(decision, held if decision.startswith("adjusted") else stopped)

    @staticmethod
    def pair_commands(left, right, delay=37, decision="adjusted .002", enabled=1164):
        plan = (93000, delay, 150, 30, -1, 1, 1, 700, 6000, 0)
        fit = " supported 150 -1 20 20"
        prefix = f"1 {enabled} "
        before = (prefix + "inactive 0 " + left + fit).split()
        after = (prefix + decision + " " + right + fit).split()
        InvalidReply.attach_drive(before, after, delay)
        return ramp._pair(("steady", plan, 16, 0), before, after)

    def test_ramp_command_history_before_the_split(self):
        held = "held 3289 1177 2112 .12 26"

        def stopped(end, count, peak=".09", changes=""):
            return f"lost_lock {end} 1177{changes} {count} {peak} -"

        # Fitting ends at 1414. The next command can first differ at
        # 1427, 250 blocks after the initial proposal took effect.
        pause = ",1189,1202"
        for left, right in ((stopped(1614, 236), held), (stopped(1415, 237), held),
                            (stopped(1614, 249), held), (stopped(1614, 251), held),
                            (stopped(1415, 238, ".13"), held), (stopped(1415, 238, ".120000000001"), held),
                            (stopped(1415, 225, changes=pause), stopped(1418, 241)),
                            (stopped(1415, 225, changes=pause), stopped(1418, 228, changes=",1214,1227"))):
            for a, b in ((left, right), (right, left)):
                with self.subTest(a=a, b=b), self.assertRaises(ValueError):
                    self.pair_commands(a, b)
        # Exit during the shared interval, or go silent after a valid
        # report. One shared 13-block pause is also possible on both sides.
        for a, b in ((stopped(1415, 238), held), (stopped(1614, 250, changes=",1427"), held),
                     (stopped(1614, 262, changes=",1439"), held),
                     (stopped(1415, 225, changes=pause), stopped(1418, 228, changes=pause))):
            self.pair_commands(a, b)
            self.pair_commands(b, a)

    def test_only_arriving_commands_can_change_a_ramp_outcome(self):
        def stopped(end, changes, count):
            return f"lost_lock {end} 1177{changes} {count} .008 -"

        # Just 12 nonzero blocks, before the fit. Missing or explicitly
        # stopped history cannot explain either change in exit time.
        for changes in ("", ",1189"):
            a, b = (stopped(k, changes, 12) for k in (1614, 1464))
            for left, right in ((a, b), (b, a)):
                with self.subTest(left=left), self.assertRaises(ValueError):
                    self.pair_commands(left, right)
        same = stopped(1614, ",1189", 12)
        self.pair_commands(same, same)
        # After a stop at 1402, a delay of 12 blocks ends exactly at
        # 1414. One extra sample overlaps the correction.
        a, b = (stopped(k, ",1402", 225) for k in (1614, 1464))
        with self.assertRaises(ValueError):
            self.pair_commands(a, b, 1536)
        self.pair_commands(a, b, 1537)
        # Resume at 1427. The delayed signal first arrives in block
        # 1439, too late to affect the command starting in that block.
        resumed = ",1189,1427"
        a = stopped(1452, resumed, 37)
        for bad in (stopped(1439, resumed, 24), stopped(1452, resumed+",1439", 24)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.pair_commands(a, bad, 1537)
        self.pair_commands(a, stopped(1440, resumed, 25), 1537)
        self.pair_commands(a, stopped(1452, resumed+",1439", 24), 37)

    def test_ramp_requires_valid_stop_and_resume_blocks(self):
        row = "lost_lock 1614 1177,1189 12 .008 -"
        for change in ("1177,", "1177,1177", "1177,1188", "1177,1189,1614",
                       "1177,1189,1177", "1177,1189,1639", "1177,1189,1202", "1177,3289"):
            bad = row.replace("1177,1189", change)
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.pair_commands(bad, bad)
        # The same count with different interruption times cannot
        # appear with a rejected correction.
        a = "lost_lock 1614 1177,1439,1452 424 .09 -"
        b = a.replace("1439,1452", "1464,1477")
        for decision in ("inconclusive 0", "trend 0"):
            self.pair_commands(a, a, decision=decision)
            with self.assertRaises(ValueError):
                self.pair_commands(a, b, decision=decision)

    def test_report_slew_bounds_after_shared_history_and_gaps(self):
        held = "held 3289 1177 2112 .12 26"
        # The only update specific to the shorter side starts at 1427.
        for peak in (".13", ".1300001", ".14"):
            stopped = f"lost_lock 1439 1177 262 {peak} -"
            for a, b in ((held, stopped), (stopped, held)):
                if peak == ".13":
                    self.pair_commands(a, b)
                else:
                    with self.subTest(left=a), self.assertRaises(ValueError):
                        self.pair_commands(a, b)
        # Four active intervals, three of them before a return to zero.
        # Of the first three only the middle one can exceed a single step.
        gap = "lost_lock 1439 1177,1214,1427 49 .02 -"
        self.pair_commands(gap, gap)
        with self.assertRaises(ValueError):
            self.pair_commands(gap.replace(".02", ".021"), gap.replace(".02", ".021"))

    def test_fault_clocks_and_last_unobserved_block(self):
        held = "held 3289 1177 2112 .12 26"
        with self.assertRaises(ValueError):
            self.pair_commands("amplification 1415 1177 238 .09 -", held)
        # Even at the next report, no independent proposal has yet
        # reached either microphone. A unilateral energy trip is impossible.
        with self.assertRaises(ValueError):
            self.pair_commands("amplification 1427 1177 250 .09 -", held)
        self.pair_commands("amplification 1439 1177 262 .12 -", held)
        for failure in ("source_lost", "amplification", "lost_lock"):
            stopped = failure + " 1165 0 0 0 -"
            with self.subTest(reason=failure), self.assertRaises(ValueError):
                self.pair_commands(stopped, stopped, decision="incomplete 0")
        for end in range(1165, 1415):
            row = f"amplification {end} 0 0 0 -"
            raw = {1164 + (n*1600+127)//128 for n in range(2, 21)}
            if end in raw:
                self.pair_commands(row, row, decision="incomplete 0")
            else:
                with self.subTest(end=end), self.assertRaises(ValueError):
                    self.pair_commands(row, row, decision="incomplete 0")
        # Raw energy checked before ingest can preempt the final fit sample.
        fit = " supported 150 -1 20 20"
        for reason in ("amplification", "lost_lock"):
            row = f" {reason} 1415 1177 238 .09 -" + fit

            def check(decision):
                plan = (93000, 37, 150, 30, -1, 1, 1, 700, 6000, 0)
                return ramp._pair(("steady", plan, 16, 0), ("1 1165 inactive 0" + row).split(),
                                  ("1 1165 " + decision + " 0" + row).split())

            check("incomplete" if reason == "amplification" else "weak_drive")
            with self.assertRaises(ValueError):
                check("weak_drive" if reason == "amplification" else "incomplete")

    def test_too_little_delayed_signal_cannot_support_a_fit(self):
        left = "lost_lock 1614 1402 212 .09 -"
        right = "held 3289 1402 1887 .12 26"
        self.pair_commands(left, left, 1535, "weak_drive 0")
        for decision in ("adjusted .002", "out_of_range 0", "inconclusive 0", "trend 0"):
            with self.subTest(decision=decision), self.assertRaises(ValueError):
                self.pair_commands(left, right if decision.startswith("adjusted") else left, 1535, decision)
        self.pair_commands(left, right, 1408)
        tiny = "held 3289 1177 2112 .000001 0"
        with self.assertRaises(ValueError):
            self.pair_commands(tiny, tiny, decision="inconclusive 0")

    def test_ramp_rejects_impossible_energy_in_a_single_segment(self):
        # A partial window and one complete window. Both carry too
        # little projection energy even at maximum calibration gain.
        for delay, peak in ((1450, ".0029"), (256, ".000247")):
            row = f"lost_lock 1614 1402 212 {peak} -"
            self.pair_commands(row, row, delay, "weak_drive 0")
            for decision in ("trend 0", "inconclusive 0", "adjusted .002", "out_of_range 0"):
                with self.subTest(delay=delay, decision=decision), self.assertRaises(ValueError):
                    self.pair_commands(row, row, delay, decision)

        for delay, peak in ((1450, ".004"), (256, ".000251")):
            row = f"lost_lock 1614 1402 212 {peak} -"
            self.pair_commands(row, row, delay, "trend 0")

    def test_command_phase_changes_inside_observation_window(self):
        # Two commands 13 blocks apart. The last fit window spans a
        # phase reversal. Use a direct real least squares reference.
        hz, origin = 93.04, (1164-289)*128
        power = 0.
        for start in (29440, 30720):
            cc = ss = cs = yc = ys = 0.
            for i in range(start, start+1280):
                phase = 2*math.pi*hz*(origin+i)/16000
                c, s = math.cos(phase), math.sin(phase)
                sign = 0 if i < 29696 else 1 if i < 31360 else -1
                y = sign*(.0032*c-.0024*s)
                cc += c*c
                ss += s*s
                cs += c*s
                yc += y*c
                ys += y*s
            power += ((ss*yc-cs*ys)**2 + (cc*ys-cs*yc)**2)/(cc*ss-cs*cs)**2

        def check(energy, second="-.0032,-.0024"):
            label = f"trend:{hz},1,{energy}:29696,.0032,.0024:31360,{second} 0"
            row = "lost_lock 1614 1389 225 .004 -"
            self.pair_commands(row, row, 896, label)

        check(power)
        with self.assertRaises(ValueError):
            check(power*1.0001)
        # Same peak and timing but no reversal leave substantially more drive.
        check(power*1.5, ".0032,.002399")
        with self.assertRaises(ValueError):
            check(power*1.5)

    def test_replay_needs_consistent_drive_evidence(self):
        row = "lost_lock 1614 1402 212 .000251 -"

        def check(trace):
            return self.pair_commands(row, row, 256, "trend:" + trace + " 0")

        # One exact window. The available squared projection is .001004**2.
        valid = "93,4,1.008016e-6:30720,.001004,0"
        self.assertEqual(check(valid)["decision"], "trend")
        for bad in ("", "93,4,1.008016e-6", valid.replace("93,", "93.051,"),
                    valid.replace(",4,", ",4.1,"), valid.replace("1.008016", "1.009"),
                    valid.replace("1.008016e-6", "1e-6"), valid.replace(".001004", ".00101"),
                    valid.replace("1.008016e-6", "nan"), valid.replace(".001004", "inf"),
                    valid.replace("30720", "30721"), valid.replace("30720", "32000"),
                    valid + ":30720,.001,0", valid.replace(".001004", "0")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                check(bad)

    def test_quiet_commands_throughout_the_ramp_cannot_support_a_fit(self):
        # Even a full window at 4 times the reported peak cannot
        # sustain the required projection energy across 25 windows.
        for peak in (".00003", ".000045"):
            row = f"lost_lock 1614 1177 437 {peak} -"
            self.pair_commands(row, row, decision="weak_drive 0")
            for decision in ("trend 0", "adjusted .002", "out_of_range 0", "inconclusive 0"):
                with self.subTest(peak=peak, decision=decision), self.assertRaises(ValueError):
                    self.pair_commands(row, row, decision=decision)

    def test_mismatch_requires_an_earlier_reference(self):
        # Alternating 13/12-block reports, including a partial first window.
        for enabled, end in ((1164, 1177), (1176, 1177), (1177, 1189), (1188, 1189)):
            row = f"mismatch {end} 0 0 0 -"
            with self.subTest(enabled=enabled), self.assertRaises(ValueError):
                self.pair_commands(row, row, decision="incomplete 0", enabled=enabled)
        # A first proposal can be followed by a mismatch one report later.
        later = "mismatch 1189 1177 12 .008 -"
        self.pair_commands(later, later, decision="incomplete 0")

    @staticmethod
    def compare_replies(records):
        trials, replies = [], []
        for trial, frozen, candidate in records:
            trials.append(trial)
            replies.extend([frozen.split(), candidate.split()])
        with patch.object(ramp, "_trials", return_value=trials), \
                patch.object(resonance, "_run", return_value=iter(replies)):
            return ramp.compare("93")

    def test_event_peak_respects_observed_commands_before_the_event(self):
        plan = (93000, 37, 150, 30, -1, 1, 1, 700, 6000, 0)
        steady, event = ("steady", plan, 16, 0), ("startup", plan[:-1] + (1,), 8, 0)
        fit = " supported 150 -1 20 20"

        def compare(reverse, peak, commands, interrupted_peak):
            a = f"1 1164 inactive 0 lost_lock 1614 1177 437 {peak} -" + fit
            b = f"1 1164 inactive 0 source_lost 1292 1177 115 {interrupted_peak} -" + fit
            records = [(steady, a, a.replace("inactive", "trend:93,1,1.2e-6:" + commands)),
                       (event, b, b.replace("inactive", "incomplete"))]
            self.compare_replies(records[::-1] if reverse else records)

        # The last command before a stop at 1292 was proposed for block
        # 1289 (the event block); the next report at 1302 is independent.
        constant = "1701,.00025,0"
        change = "1701,.00001,0:"
        for reverse in (True, False):
            compare(reverse, ".00025", constant, ".00025")
            compare(reverse, ".0004", change + "17701,.0004,0", ".00001")
            for peak, commands, reported in ((".00025", constant, ".00001"),
                                             (".0004", change + "16037,.0004,0", ".00001"),
                                             (".0004", change + "17701,.0004,0", ".00025")):
                with self.subTest(reverse=reverse, commands=commands), self.assertRaises(bench.Refused):
                    compare(reverse, peak, commands, reported)

    def test_complete_fit_must_agree_on_shared_window_energy(self):
        plan = (93000, 37, 150, 30, -1, 1, 1, 700, 6000, 0)
        steady, event = ("steady", plan, 16, 0), ("startup", plan[:-1] + (7,), 8, 0)

        def compare(reverse, total, other, enabled=1164):
            start = (1177-enabled)*128 + 37
            base = f"1 {enabled} inactive 0 lost_lock 1614 1177 437 .0004 - supported 150 -1 20 20"

            def reply(value):
                reason = f"trend:93,1,{value}:{start},.0004,0" if value else "weak_drive"
                return base.replace("inactive", reason)

            records = [(steady, base, reply(total)), (event, base, reply(other))]
            self.compare_replies(records[::-1] if reverse else records)

        # At block 1289, 12 whole windows are shared. The event can
        # change the straddling window and the 12 that follow it.
        for reverse in (True, False):
            compare(reverse, 3.6e-6, 3.6e-6)
            compare(reverse, 3.6e-6, 1.52e-6)
            compare(reverse, 3.08e-6, None)
            # Enable at 1169 places the event exactly on a window edge.
            compare(reverse, 3.6e-6, 1.52e-6, 1169)
            for total, other in ((3.6e-6, 1.2e-6), (3.6e-6, None),
                                 (3.6e-6, 1.51999e-6), (3.08001e-6, None)):
                with self.subTest(reverse=reverse, total=total, other=other), self.assertRaises(bench.Refused):
                    compare(reverse, total, other)

    def test_calibration_and_listening_precede_their_boundary_blocks(self):
        pure, quiet = list(ramp._trials("93.000", False))[:2]
        reject = "0 0 inactive 0 weak_path 110 0 0 0 - incomplete 0 0 0 0"
        plan = (93000, 37, 150, 30, -1, 1, 1, 700, 6000, 0)
        steady, event = ("steady", plan, 16, 0), ("startup", plan[:-1] + (1,), 8, 0)
        row = "1 1289 inactive 0 lost_lock 1302 0 0 0 - supported 150 -1 20 20"
        unstable = row.replace("inactive", "unstable")
        waiting = row.replace("inactive", "incomplete")
        self.compare_replies([(pure, reject, reject), (quiet, reject, reject)])
        self.compare_replies([(steady, row, unstable), (event, row, unstable)])
        conflicts = [[(steady, row, unstable), (event, row, waiting)]]
        for bad in ("weak_path 220", "unstable_probe 110", "unstable_probe 220"):
            other = reject.replace("weak_path 110", bad)
            conflicts.append([(pure, reject, reject), (quiet, other, other)])
        for records in conflicts:
            for order in (records, records[::-1]):
                with self.subTest(last=order[-1][2]), self.assertRaises(bench.Refused):
                    self.compare_replies(order)

    def test_event_cannot_rewrite_earlier_results(self):
        plan = (93000, 37, 150, 30, -1, 1, 1, 700, 6000, 0)
        reference = ("steady", plan, 16, 0)
        event = ("late", plan[:-1] + (1,), 16, 0)
        before = "1 1164 inactive 0 lost_lock 1614 1177 437 .09 -"
        held = "1 1164 adjusted .002 held 3289 1177 2112 .12 26"
        after = "1 1164 adjusted .002 source_lost 2292 1177 1115 .12 -"
        fit = " supported 150 -1 20 20"

        def compare(left, right, reverse):
            trials, records = [reference, event], [[before, held], [left, right]]
            if reverse:
                trials.reverse()
                records.reverse()
            replies = [(r + fit).split() for pair in records for r in pair]
            self.attach_drive(replies[0], replies[1])
            self.attach_drive(replies[2], replies[3])
            with patch.object(ramp, "_trials", return_value=trials), \
                    patch.object(resonance, "_run", return_value=iter(replies)):
                return ramp.compare("93")["cases"][int(not reverse)]

        for reverse in (True, False):
            ok = compare(before, after, reverse)
            self.assertEqual(ok["baseline"]["event_state"], "early")
            self.assertEqual(ok["candidate"]["after_event_ms"], 24)
            for left, right in ((after.replace("adjusted .002", "inactive 0"), after),
                                (before.replace("1614 1177 437", "1615 1177 438"), after),
                                (before.replace(".09", ".085"), after),
                                (before, after.replace(".002", ".003")),
                                (before.replace("1164", "1165"), after.replace("1164", "1165")),
                                (before.replace("1177 437", "1189 425"), after.replace("1177 1115", "1189 1103"))):
                with self.subTest(left=left, right=right), self.assertRaises(bench.Refused):
                    compare(left, right, reverse)

    def test_decay_reason_and_score_must_match_the_experiment(self):
        trial = ("steady", (93000, 37, 150, 30, -1, 1, 1, 700, 6000, 0), 16, 0)
        stopped = "0 1164 inactive 0 lost_lock 1614 1177 437 .09 - "

        def no_fit(row):
            return ramp._pair(trial, row.split(), row.split())

        for valid in ("boundary 4 -1 20 20", "inconclusive 150 -1 20 6", "mismatch 150 -1 20 20"):
            no_fit(stopped + valid)
        for bad in ("boundary 150 -1 20 20", "inconclusive 150 -1 20 20", "mismatch 4 -1 20 20",
                    "boundary 4 -1 20 5", "mismatch 150 -1 5 20", "weak 2 -1 20 20"):
            with self.subTest(fit=bad), self.assertRaises(ValueError):
                no_fit(stopped + bad)
        rejected = "0 0 inactive 0 weak_path 110 0 0 0 - incomplete "
        no_fit(rejected + "0 0 0 0")
        with self.assertRaises(ValueError):
            no_fit(rejected + "150 -1 20 20")
        quiet = "held 3289 1177 2112 .001 70"
        with self.assertRaises(ValueError):
            self.pair_commands(quiet, quiet, decision="inconclusive 0")
        for score in (-90, -23):
            row = f"held 3289 1177 2112 .12 {score}"
            with self.subTest(score=score), self.assertRaises(ValueError):
                self.pair_commands(row, row, decision="inconclusive 0")

    def test_ramp_refuses_conflicting_pairs(self):
        plan = (93000, 37, 150, 30, -1, 1, 1, 700, 6000, 0)
        source = "lost_lock 1614 1177 437 .09 - supported 150 -1 20 20"
        ref = "1 1164 inactive 0 " + source
        held = "held 3289 1177 2112 .12 26 supported 150 -1 20 20"
        improved = "1 1164 adjusted .002 " + held
        early = source.replace("1614 1177 437", "1302 1177 125")
        for bad in (improved.replace(".002", ".00401"), improved.replace(".002", "nan"),
                    improved.replace(".002", "0"), improved.replace("1164", "1165"),
                    improved.replace("adjusted", "unknown"), improved.replace("1 1164", "0 1164"),
                    "1 1164 unstable 0 " + held, "1 1164 incomplete 0 " + source,
                    "1 1164 short_history 0 " + source,
                    "1 1164 trend .002 " + source, "1 1164 trend 0 " + held, "1 1164 trend 0 " + early,
                    "1 1164 adjusted .002 " + early, improved[:-3]):
            replies = [ref.split(), bad.split()]
            self.attach_drive(*replies)
            with self.subTest(bad=bad), self.assertRaises(bench.Refused), \
                    patch.object(ramp, "_trials", return_value=[("steady", plan, 16, 0)]), \
                    patch.object(resonance, "_run", return_value=iter(replies)):
                ramp.compare("93")

    def test_reconstruction_refuses_mixed_or_incomplete_pairs(self):
        ok = "held 3289 1177 2112 .12 26 supported 15 0 20 20"
        unsupported = ok.replace("supported", "inconclusive")
        for bad, variant in [
            (ok.replace("15 0", "16 0"), "1"),  # fit must not depend on the variant
            (ok.replace("1177 2112", "1189 2100"), "1"),
            (ok.replace("26", "-"), "1"),
            (ok, "0"), (ok, "2"), (unsupported, "1"), ("", "1")
        ]:
            base = unsupported if bad == unsupported else ok
            plan = (93000, 37, 15, 100, 0, 615, 1, 700, 6000, 0)
            with self.subTest(bad=bad, variant=variant), self.assertRaises(bench.Refused), \
                    patch.object(reconstruction, "_trials", return_value=[("steady", plan)]), \
                    patch.object(resonance, "_run", return_value=iter([
                        ("0 " + base).split(), (variant + " " + bad).split()])):
                reconstruction.compare("93")

    def test_pairs_cannot_bypass_warmup_and_confirmation(self):
        plan = (93000, 37, 15, 100, 0, 615, 1, 700, 6000, 0)
        for k, stop in ((289, 290), (915, 915), (1039, 1039)):
            held = f"held 3289 {k} {3289-k} .12 26 supported 15 0 20 20"
            idle = "not_started 3289 0 0 0 - supported 15 0 20 20"
            for base, candidate in [(held, held), (idle, f"lost_lock {stop} 0 0 0 - supported 15 0 20 20")]:
                with self.subTest(k=k, candidate=candidate), self.assertRaises(bench.Refused), \
                        patch.object(reconstruction, "_trials", return_value=[("steady", plan)]), \
                        patch.object(resonance, "_run", return_value=iter([
                            ("0 " + base).split(), ("1 " + candidate).split()])):
                    reconstruction.compare("93")

        # A fault can still occur after enabling but before the first
        # nonzero command. Supported predictions must already be installed.
        stopped = "lost_lock 1177 0 0 0 - supported 15 0 20 20"
        before = ("0 " + stopped).split()
        with self.assertRaises(ValueError):
            reconstruction._pair("steady", plan, before, before)
        pair = reconstruction._pair("steady", plan, before, ("1 " + stopped).split())
        self.assertTrue(pair["installed"])
        self.assertIsNone(pair["candidate"]["attenuation_db"])

    def test_first_command_follows_a_tracker_report(self):
        plan = (93000, 37, 15, 100, 0, 615, 1, 700, 6000, 0)
        # Step through report samples independently. After 1 s of warmup
        # and 5 s of confirmation the next report can issue a proposal.
        allowed = {289 + (sample+127)//128 for sample in range(6*16000+1600, 24*16000, 1600)}
        accepted = set()
        for k in range(289, 3289):
            score = "26" if k <= 2289 else "-"
            row = f"held 3289 {k} {3289-k} .12 {score} supported 15 0 20 20"
            try:
                pair = reconstruction._pair("steady", plan, ("0 " + row).split(), ("1 " + row).split())
            except ValueError:
                continue
            accepted.add(pair["candidate"]["first_control_block"])
        self.assertEqual(accepted, allowed)

    def test_report_faults_cannot_claim_an_earlier_stop(self):
        plan = (99600, 37, 15, 30, 0, 61, 1, 700, 6000, 4)
        # The first post-event report ends in block count 2302, the tenth
        # at 2414. A one-block error would turn 1000 ms into 992 ms.
        for reason in ("frequency", "mismatch"):
            accepted = {}
            for end in range(2290, 3290):
                reply = f"{reason} {end} 1177 {end-1177} .12 - supported 15 0 20 20"
                try:
                    pair = reconstruction._pair("matched", plan, ("0 " + reply).split(), ("1 " + reply).split())
                except ValueError:
                    continue
                accepted[end] = pair["candidate"]["after_event_ms"]
            offsets = [(n*1600+127)//128 for n in range(1, 81)]
            self.assertEqual(accepted, {2289+offset: 8*offset for offset in offsets})

    def test_intervention_timing_excludes_early_and_never_stopped(self):
        row = dict(first_control_block=1177, reason="lost_lock", blocks=2289,
                   stage="stopped", control_blocks=1112)
        self.assertEqual(reconstruction._event(row), ("early", None))
        row.update(blocks=2290, control_blocks=1113)
        self.assertEqual(reconstruction._event(row), ("stopped", 8))
        row.update(control_blocks=1111)
        self.assertEqual(reconstruction._event(row), ("interrupted", None))
        row.update(stage="held", reason="held", blocks=3289, control_blocks=2112)
        self.assertEqual(reconstruction._event(row), ("still_active", None))
        row.update(first_control_block=None, reason="not_started", stage="idle", control_blocks=0)
        self.assertEqual(reconstruction._event(row), ("inactive", None))

    def test_worker_rejects_missing_or_contradictory_data(self):
        def run(tail):
            def answer(_, requests):
                return "\n".join(f"{req} {tail}" for req in requests.splitlines())
            with patch.object(resonance, "run_cpp", answer):
                resonance.compare()
        for reply in ("held 3289 1177 2112 .12 - supported 15 0 20 20",
                      "lost_lock 1300 1177 123 .02 26 supported 15 0 20 20",
                      "unstable_probe 110 0 0 0 - supported 15 0 20 20",
                      "unstable_probe 109 0 0 0 - incomplete 0 0 0 0",
                      "background 220 0 0 0 - incomplete 0 0 0 0",
                      "held 3289 1177 2112 .12 26 supported nan 0 20 20",
                      "held 3289 1177 2112 .12 26 supported 15 0 20 1"):
            with self.assertRaises(bench.Refused):
                run(reply)
        for response in ("", "wrong 1\n"*5):
            with patch.object(resonance, "run_cpp", return_value=response), self.assertRaises(bench.Refused):
                resonance.compare()

    def test_reference_rejects_scores_after_early_exit(self):
        for tail in ("mismatch 113664 275200 .12 0 26 0 0", "running 113664 275200 .12 0 - 0 0",
                     "lost_lock 113664 481664 .12 159872 26 0 0", "lost_lock 113664 481664 .12 160000 - 0 0",
                     "lost_lock 113664 481664 .12 160000 26 inf 0", "lost_lock 113664 481664 .12 160000 26 - -"):
            def answer(_, requests):
                return "\n".join(f"{req} {tail}" for req in requests.splitlines())
            with patch.object(resonance, "run_cpp", answer), self.assertRaises(bench.Refused):
                resonance.compare(reference=True)


if __name__ == "__main__":
    unittest.main()
