"""Negative controls for the public V1 host entry point."""
import csv
import io
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import run


class Evidence(unittest.TestCase):
    def test_required_matrix_and_recipe(self):
        cases = run.seeded_cases()
        run.check_cases(dict(reversed(cases.items())))
        for key in ("single_93_10", "single_90_20", "single_110_20", "outside_89.999_10",
                    "pair_close_93", "gap", "deadline_revoke_93", "noise"):
            with self.subTest(key=key):
                missing = cases.copy()
                del missing[key]
                with self.assertRaisesRegex(ValueError, key):
                    run.check_cases(missing)
                with self.assertRaisesRegex(ValueError, key):
                    run.check_cases(dict(missing, **{key: cases["single_100_10"]}))
        for override in (dict(hz=99.6), dict(seed=4201), dict(snr_db=20)):
            bad = dict(cases, single_93_10=dict(cases["single_93_10"], **override))
            with self.assertRaisesRegex(ValueError, "single_93_10"):
                run.check_cases(bad)

    def test_same_label_wrong_input(self):
        name = "single_93_10"
        case = run.seeded_cases()[name]
        data = run.samples(case)
        run.check_input(name, case, data)
        # Even two identical runs would not make these the specified trial.
        for inputs in (dict(hz=93, seed=4200), dict(case, hz=93.001),
                       dict(case, snr_db=20), dict(case, seed=4201)):
            with self.subTest(inputs=inputs), self.assertRaisesRegex(ValueError, name):
                run.check_input(name, case, run.samples(inputs))
        with self.assertRaisesRegex(ValueError, name):
            run.check_input(name, case, data[:-1])
        for value in (0., float("nan")):
            data[-1] = value
            with self.assertRaisesRegex(ValueError, "479999"):
                run.check_input(name, case, data)

    def test_rejected_driver_does_not_publish_scores(self):
        with TemporaryDirectory() as tmp, patch.object(run, "BUILD", Path(tmp)):
            with patch.object(run, "compile_driver"), patch.object(run.subprocess, "check_output", return_value=""):
                with self.assertRaisesRegex(ValueError, "clock"):
                    run.main()
            self.assertFalse((Path(tmp) / "summary.json").exists())
            self.assertFalse((Path(tmp) / "windows.csv").exists())

    def test_all_windows_valid_but_wrong_lock_quality(self):
        base = [f"{i * 1600},0,0,0,0,0,warmup,0" for i in range(1, 50)]
        for prominence, confidence, bad in ((10, .85, False), (9.99, 1, True), (11, .849, True)):
            rows = base + [f"{i * 1600},93,93,{prominence},{confidence},1,ok,0" for i in range(50, 301)]
            stats, failures = run.evaluate("single_93_10", {"hz": 93}, "\n".join(rows), csv.writer(io.StringIO()))
            self.assertEqual(stats["valid"], 251)
            self.assertEqual(bool(failures), bad)

    def test_estimate_cannot_replace_the_millihertz_report(self):
        rows = [f"{i * 1600},0,0,0,0,0,warmup,0" for i in range(1, 50)]
        rows += [f"{i * 1600},93,93.0002,12,1,1,ok,0" for i in range(50, 301)]
        for report in ("93", "93.0002"):
            rows[-1] = f"480000,{report},93.0002,12,1,1,ok,0"
            stream = io.StringIO()
            stats, failures = run.evaluate("single_93_10", {"hz": 93}, "\n".join(rows), csv.writer(stream))
            self.assertEqual(stats["post_warmup_valid"], 251)
            self.assertEqual(bool(failures), report != "93")
            self.assertEqual(len(stream.getvalue().splitlines()), 300)

    def test_failure_keeps_rejected_windows(self):
        stream = io.StringIO()
        lines = "\n".join(f"{n * 1600},0,0,0,0,0,silence,0" for n in range(1, 301))
        case = run.seeded_cases()["single_93_10"]
        stats, failures = run.evaluate("single_93_10", case, lines, csv.writer(stream))
        self.assertIn("accuracy or availability", failures)
        self.assertIn("single tone never cleared peak check in 25 s", failures)
        self.assertEqual(stats["post_warmup_windows"], 251)
        self.assertEqual(stats["valid"], 0)
        self.assertEqual(len(stream.getvalue().splitlines()), 300)

    def test_invalidate_old_evidence_before_build(self):
        with TemporaryDirectory() as tmp, patch.object(run, "BUILD", Path(tmp)):
            artifacts = [Path(tmp) / f for f in ("summary.json", "windows.csv", "synthetic.bin")]
            for path in artifacts:
                path.write_bytes(b"old")
            with patch.object(run, "compile_driver", side_effect=subprocess.CalledProcessError(1, "c++")):
                with self.assertRaises(subprocess.CalledProcessError):
                    run.main()
            for path in artifacts:
                self.assertFalse(path.exists(), path.name)

    def test_incomplete_windows_cannot_look_like_rejection(self):
        rows = [f"{i * 1600},0,0,0,0,0,silence,0" for i in range(1, 301)]
        writer = csv.writer(io.StringIO())

        def score(lines):
            return run.evaluate("silence", {"hz": 0}, "\n".join(lines), writer)[1]

        self.assertFalse(score(rows))
        for record in ("0,0,0,0,0,0,silence,0", "1600,0,0,0,0,2,silence,0",
                       "1600,0,0,0,0,0,unknown,0", "1600,0,0,0,0,0,silence,0,extra",
                       "1600,0,0,0,0,0,silence", "1600,0,0,0,0,0,silence,2",
                       "1600,0,0,0,0,0,silence,1", "1600,0,0,nan,0,0,silence,0", ""):
            with self.subTest(record=record), self.assertRaises(ValueError):
                score([record] + rows[1:])
        with self.assertRaises(ValueError):
            score(rows[:-1])


if __name__ == "__main__":
    unittest.main()
