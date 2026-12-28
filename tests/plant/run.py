"""Real offline calibration command, measured boundaries and broken replies."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from host.evaluate import bench, probe
from host.plant.build import run_cpp


def cli(*args):
    return subprocess.run([sys.executable, "-B", "-X", "utf8", "-m", "host.evaluate", *args],
                          cwd=ROOT, capture_output=True, encoding="utf-8", timeout=260)


class Replay(unittest.TestCase):
    def test_legacy_and_worker(self):
        for main in ("legacy", "worker"):
            with self.subTest(main=main):
                print(run_cpp(f"tests/plant/{main}.cpp"), end="")

    def test_walkthrough(self):
        run = cli("probe", "--json")
        self.assertEqual(run.returncode, 0, run.stderr)
        report = json.loads(run.stdout)
        self.assertTrue(bench.assert_anonymous(report))
        self.assertEqual((report["mode"], report["real"]), ("SIMULATED", "EVIDENCE_MISSING"))
        self.assertEqual(report["peak_hz"], "99.100")
        scenes = report["scenes"]
        ref = scenes["reference"]
        self.assertEqual(ref["verdict"], "SIMULATED_PASS")
        self.assertEqual(len(ref["readings"]), 72)
        self.assertTrue(all(x["blocks"] == 289 and x["prominence_db"] > 22 for x in ref["readings"]))
        for key, cause in (("silent", "weak_path"), ("beats", "weak_path"),
                           ("moving", "unstable_probe"), ("background", "background")):
            rows = scenes[key]["readings"]
            self.assertEqual([r["result"] for r in rows], [cause] * 3)
            self.assertEqual(scenes[key]["verdict"], "FAIL")
            self.assertTrue(scenes[key]["reasons"])
            self.assertTrue(all("amplitude_db" not in r for r in rows))
        for key, reason in (("masked", "10 dB"), ("gain", "2 dB"), ("phase", "20°")):
            self.assertEqual(scenes[key]["verdict"], "FAIL")
            self.assertIn(reason, scenes[key]["reasons"][0])
            self.assertEqual([r["result"] for r in scenes[key]["readings"]], ["ok"] * 3)
        self.assertEqual(scenes["wrap"]["verdict"], "SIMULATED_PASS")
        self.assertEqual(scenes["stop"]["verdict"], "EVIDENCE_MISSING")
        self.assertEqual(scenes["stop"]["readings"][2]["result"], "cancelled")
        self.assertEqual(scenes["stop"]["readings"][2]["blocks"], 110)
        view = probe.render(report)
        for phrase in ("实机待测", "不授权控制", "72/72", "9.76 dB", "2.61 dB", "2/3", "勿加大音量"):
            self.assertIn(phrase, view)
        # Run the suggested next step. Its real calibration cells must stay empty.
        args = shlex.split(view.splitlines()[-1])
        self.assertEqual(args[:3], ["python" if os.name == "nt" else "python3", "-m", "host.evaluate"])
        follow = subprocess.run([*args, "--json"], cwd=ROOT, capture_output=True, timeout=60)
        self.assertEqual(follow.returncode, 0, follow.stderr)
        blank = json.loads(follow.stdout)["precheck"]["calibration"]
        self.assertEqual([(r["hz"], r["trial"]) for r in blank],
                         [(r["hz"], r["trial"]) for r in ref["readings"]])
        self.assertTrue(all(r["prominence_db"] is None for r in blank))

    def test_input(self):
        for arg in ("89.999", "110.001", "090", "99.1000", "private-input", "NaN"):
            run = cli("probe", "--peak-hz", arg)
            self.assertEqual(run.returncode, 1)
            self.assertFalse(run.stdout)
            self.assertNotIn(arg, run.stderr)
        self.assertEqual(cli("probe", "--peak-hz", "90", "--peak-hz", "90").returncode, 2)


def fixture(peak="93", *, change=lambda lines: lines):
    """All readings exactly at the inclusive limits, even for adverse labels."""
    def answer(main, requests):
        lines = []
        for request in requests.splitlines():
            index = int(request.split()[2]) - 1
            fields = ("10 -1 179", "10 0 -180", "10 1 -161")[index]
            lines.append(f"{request} 1 1 289 ok {fields}")
        return "\n".join(change(lines))
    with patch.object(probe, "run_cpp", answer):
        return probe.rehearse(peak)["scenes"]


class Evidence(unittest.TestCase):
    def test_grid_and_equalities(self):
        for peak, size in (("90", 22), ("90.001", 23), ("93", 23), ("99.1", 24), ("110", 22)):
            scenes = fixture(peak)
            rows = scenes["reference"]["readings"]
            self.assertEqual(len(rows), size*3)
            self.assertEqual((rows[0]["hz"], rows[-1]["hz"]), ("90.000", "110.000"))
            self.assertTrue(all(s["verdict"] == "SIMULATED_PASS" for s in scenes.values()))

    def test_single_bad_reading_at_non_target(self):
        for value, status in (("289 ok 9.999 1 -161", "FAIL"), ("289 ok 10 1.001 -161", "FAIL"),
                              ("289 ok 10 1 -160.999", "FAIL"), ("110 weak_path", "FAIL"),
                              ("110 cancelled", "EVIDENCE_MISSING")):
            def replace(lines):
                lines[2] = f"reference 90000 3 1 1 {value}"
                return lines
            scenes = fixture(change=replace)
            self.assertEqual(scenes["reference"]["verdict"], status)
            self.assertIn("90.000 Hz", scenes["reference"]["reasons"][0])
            self.assertEqual(scenes["silent"]["verdict"], "SIMULATED_PASS")

    def test_reject_unbound_or_broken_answers(self):
        for change in (lambda a: a[:-1], lambda a: a + [a[0]], lambda a: [a[1], *a[1:]],
                       lambda a: [a[3], *a[1:]], lambda a: a[::-1]):
            with self.assertRaises(bench.Refused):
                fixture(change=change)
        for tail in ("2 1 289 ok 10 0 0", "1 2 289 ok 10 0 0", "1 1 288 ok 10 0 0",
                     "1 1 289 ok NaN 1 0", "1 1 289 ok 10 inf 0", "1 1 289 ok 10 0 181",
                     "1 1 289 ok 10 1", "1 1 289 changed", "1 1 289 cancelled", "1 1 110 cancelled 10 0 0"):
            with self.assertRaises(bench.Refused):
                fixture(change=lambda a: ["reference 90000 1 " + tail, *a[1:]])

    def test_unavailable_compiler(self):
        with patch.object(probe, "run_cpp", side_effect=OSError("private-path")):
            with self.assertRaises(bench.Refused) as refused:
                probe.rehearse()
        self.assertNotIn("private-path", str(refused.exception))


if __name__ == "__main__":
    unittest.main()
