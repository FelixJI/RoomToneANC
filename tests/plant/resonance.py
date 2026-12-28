"""End-to-end resonance checks, observation limits and damaged result streams."""
import json
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from host.evaluate import bench, resonance
from host.plant.build import run_cpp


def cli(*args):
    return subprocess.run([sys.executable, "-B", "-X", "utf8", "-m", "host.evaluate", "resonance", *args],
                          cwd=ROOT, capture_output=True, encoding="utf-8", timeout=260)


class Replay(unittest.TestCase):
    def test_synthesis_and_fit(self):
        for test in ("modal", "decay"):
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
    def test_worker_rejects_missing_or_contradictory_data(self):
        def run(tail):
            def answer(_, requests):
                return "\n".join(f"{req} {tail}" for req in requests.splitlines())
            with patch.object(resonance, "run_cpp", answer):
                resonance.compare()
        for reply in ("held 3289 1177 2112 .12 - supported 15 0 20 20",
                      "lost_lock 1300 1177 123 .02 26 supported 15 0 20 20",
                      "unstable_probe 110 0 0 0 - supported 15 0 20 20",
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
