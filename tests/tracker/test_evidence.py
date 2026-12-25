"""Negative controls for the public V1 host entry point."""
import csv
import io
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import run


def acquiring(hz=93):
    return ([f"{i * 1600},0,0,0,0,0,warmup,0" for i in range(1, 10)]
            + [f"{i * 1600},{hz},{hz},11,.9,0,stabilizing,0" for i in range(10, 50)])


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

    def test_second_replay_incomplete_or_different(self):
        name = "single_93_10"
        case = run.seeded_cases()[name]
        data = run.samples(case)
        rows = acquiring()
        rows += [f"{i * 1600},93,93,11,.9,1,ok,0" for i in range(50, 301)]
        good = "\n".join(rows)
        bad = "\n".join(rows[:-1] + ["480000,93,93,11,.9,1,ok,2"])

        # Isolate one pair of driver calls. Keep actual recipe and window validation.
        variants = [(data, "", "clock"), (data, "\n".join(rows[:-1]), "clock"),
                    (data, bad, "invalid fields"), (data[:-1], good, "sample count"),
                    (data, "\n".join(f"{n * 1600},0,0,0,0,0,silence,0" for n in range(1, 301)), None)]
        for repeat, output, message in variants:
            with self.subTest(message=message), TemporaryDirectory() as tmp:
                with (patch.object(sys, "stdout", io.StringIO()), patch.object(run, "BUILD", Path(tmp)),
                      patch.object(run, "compile_driver"),
                      patch.object(run, "check_cases"), patch.object(run, "publish_status") as publish,
                      patch.object(run, "seeded_cases", return_value={name: case}),
                      patch.object(run, "samples", side_effect=[data, repeat]),
                      patch.object(run.subprocess, "check_output", side_effect=[good, output])):
                    if message is None:
                        run.main()
                        result = publish.call_args.args[0][name]
                        self.assertEqual(result["failures"], ["non-repeatable input or output"])
                        self.assertTrue((Path(tmp) / "summary.json").exists())
                        self.assertEqual(result["post_warmup_valid"], 251)
                        self.assertEqual(result["repeat"]["post_warmup_valid"], 0)
                        self.assertIn("accuracy or availability", result["repeat"]["failures"])
                        with (Path(tmp) / "windows.csv").open(newline="") as f:
                            windows = list(csv.DictReader(f))
                        self.assertEqual(len(windows), 600)
                        self.assertTrue(all(r["case"] == name + "#2" and r["reason"] == "silence"
                                            for r in windows[300:]))
                    else:
                        with self.assertRaisesRegex(ValueError, message):
                            run.main()
                        publish.assert_not_called()
                        self.assertFalse(list(Path(tmp).iterdir()))

    def test_one_bad_window_cannot_hide_in_a_passing_fraction(self):
        rows = acquiring() + [f"{i * 1600},93,93,11,.9,1,ok,0" for i in range(50, 301)]

        def score(line, index=-1):
            altered = rows.copy()
            altered[index] = line
            return run.evaluate("single_93_10", {"hz": 93}, "\n".join(altered), csv.writer(io.StringIO()))

        # A plausible rejection at the end does not by itself fail availability.
        stats, failures = score("480000,93,93,11,.5,0,ambiguous,0")
        self.assertEqual(stats["post_warmup_valid"], 250)
        self.assertFalse(failures)
        for line in ("93,93,11,.9,0,out_of_band", "93,93,11,.9,0,low_prominence",
                     "93,93,11,.1,0,unstable", "93,93,11,.9,0,stabilizing",
                     "95,95,11,.9,1,ok", "1e308,1e308,11,.9,0,out_of_band",
                     "0,0,0,0,0,silence"):
            with self.subTest(line=line):
                self.assertTrue(score("480000," + line + ",0")[1])
        with self.assertRaises(ValueError):
            score("480000,0,0,0,0,0,ambiguous,0")
        self.assertTrue(score("1600,93,93,11,.9,0,stabilizing,0", 0)[1])
        self.assertTrue(score("320000,0,0,0,0,0,warmup,0", 199)[1])
        self.assertTrue(score("320000,93,93,11,.5,0,ambiguous,0", 199)[1])

    def test_peak_check_timing(self):
        # A 5.1 s first clearance and a 100 ms refill both used to score 251/251.
        for start, end, bad in ((50, 51, True), (50, 55, False), (50, 250, False),
                                (50, 251, True), (61, 62, True), (61, 110, True),
                                (61, 111, False), (61, 112, False)):
            with self.subTest(start=start, end=end):
                rows = acquiring() + [f"{i * 1600},93,93,11,.9,1,ok,{int(start <= i < end)}"
                                      for i in range(50, 301)]
                stream = io.StringIO()
                stats, failures = run.evaluate("single_93_10", {"hz": 93}, "\n".join(rows), csv.writer(stream))
                self.assertEqual(stats["valid"], 251)
                self.assertEqual(len(stream.getvalue().splitlines()), 300)
                self.assertEqual(any("peak timing" in f for f in failures), bad)
                self.assertEqual(bool(failures), bad)

    def test_unexpected_fault_is_not_a_valid_rejection(self):
        rows = [f"{i * 1600},0,0,0,0,0,silence,0" for i in range(1, 301)]
        for reason in ("invalid_sample", "gap", "weak_tone"):
            rows[0] = f"1600,0,0,0,0,0,{reason},0"
            stats, failures = run.evaluate("silence", {"hz": 0}, "\n".join(rows), csv.writer(io.StringIO()))
            self.assertEqual(stats["reasons"][reason], 1)
            self.assertTrue(failures)

    def test_p95_inclusive_millihertz_limit(self):
        for name in ("single_99.6_10", "drift"):
            params = run.seeded_cases()[name]
            for offset in (50, 51, -50, -51):
                with self.subTest(name=name, offset=offset):
                    rows = acquiring(98.049 if name == "drift" else 99.6)
                    for i in range(50, 301):
                        mhz = 98000 + i if name == "drift" else 99600
                        f = (mhz + offset) / 1000
                        rows.append(f"{i * 1600},{f},{f},11,.9,1,ok,0")
                    stats, failed = run.evaluate(name, params, "\n".join(rows), csv.writer(io.StringIO()))
                    self.assertEqual(bool(failed), abs(offset) > 50)
                    self.assertEqual(stats["false_locks"], 251 if abs(offset) > 50 else 0)
                    if not failed:
                        self.assertLessEqual(stats["p95_hz"], .05)

    def test_all_windows_valid_but_wrong_lock_quality(self):
        base = acquiring()
        for prominence, confidence, bad in ((10, .85, False), (9.99, 1, True), (11, .849, True)):
            rows = base + [f"{i * 1600},93,93,{prominence},{confidence},1,ok,0" for i in range(50, 301)]
            stats, failures = run.evaluate("single_93_10", {"hz": 93}, "\n".join(rows), csv.writer(io.StringIO()))
            self.assertEqual(stats["valid"], 251)
            self.assertEqual(bool(failures), bad)

    def test_estimate_cannot_replace_the_millihertz_report(self):
        rows = acquiring()
        rows += [f"{i * 1600},93,93.0002,12,1,1,ok,0" for i in range(50, 301)]
        for report, raw, fail in (("93", "93.0002", False), ("93.0002", "93.0002", True),
                                  ("93.05", "93.0505", False), ("93.05", "93.0505000001", True),
                                  ("1e308", "1e308", True)):
            rows[-1] = f"480000,{report},{raw},12,1,1,ok,0"
            stream = io.StringIO()
            stats, failures = run.evaluate("single_93_10", {"hz": 93}, "\n".join(rows), csv.writer(stream))
            self.assertEqual(stats["post_warmup_valid"], 251)
            self.assertEqual(bool(failures), fail)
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

    def test_short_input_before_invalid_sample_injection(self):
        cases = run.seeded_cases()
        bad = cases.pop("invalid")
        ordered = {"invalid": bad, **cases}
        good = run.samples(bad)
        short = good[:bad["invalid"]]
        for pair in ((short, good), (good, short)):
            with (TemporaryDirectory() as tmp, patch.object(run, "BUILD", Path(tmp)),
                  patch.object(run, "compile_driver"), patch.object(run, "seeded_cases", return_value=ordered),
                  patch.object(run, "samples", side_effect=pair)):
                with self.assertRaisesRegex(ValueError, "invalid: wrong sample count"):
                    run.main()
                self.assertFalse(list(Path(tmp).iterdir()))

    def test_failed_import_invalidates_prior_cli_results(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root / "tests/tracker/run.py"
            script.parent.mkdir(parents=True)
            script.write_bytes(Path(run.__file__).read_bytes())
            fixtures = root / "host/fixtures"
            fixtures.mkdir(parents=True)
            build = root / "build/tracker"
            build.mkdir(parents=True)
            for bad in ("def generate(:", "raise SystemExit(0)"):
                (fixtures / "tones.py").write_text(bad, encoding="utf8")
                for name in ("windows.csv", "synthetic.bin", "summary.json"):
                    (build / name).write_bytes(b"old")
                result = subprocess.run([sys.executable, "-I", "-B", script], cwd=root, capture_output=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(b"V1 EVIDENCE_MISSING", result.stderr)
                self.assertFalse(list(build.iterdir()))

    def test_no_estimate_must_have_zero_placeholders(self):
        rows = [f"{i * 1600},0,0,0,0,0,silence,0" for i in range(1, 301)]
        for reason in ("warmup", "silence", "weak_tone", "gap", "invalid_sample"):
            for column in range(1, 5):
                fields = ["1600", "0", "0", "0", "0", "0", reason, "0"]
                fields[column] = "0.5"
                rows[0] = ",".join(fields)
                with self.subTest(reason=reason, column=column), self.assertRaises(ValueError):
                    run.evaluate("silence", {"hz": 0}, "\n".join(rows), csv.writer(io.StringIO()))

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
