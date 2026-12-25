"""Run after tests/integration/run.py, with its four local host binaries."""
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from unittest.mock import patch

import run


def complete():
    runs = [("replay", ["dual 225000 225000 28800128"])]
    for variant, role in (("adv", "record"), ("atom", "compare"), ("launcher", "compare")):
        traces = [f"trace {variant} {role} {case}" for case in (
            "repeat source_loss 225002", "single source_loss 4501", "single gap 3801", "single stop 3801")]
        band = ["band " + case for case in (
            "90 90 250 0", "110 110 250 0", "93 93 3738 0", "93 93 3749 0",
            "93 93 3750 0", "93 93 3763 1", "100 93 0 0", "93 100 0 0")]
        lifecycle = (["normal null 0 1 300", "cleanup_failed null 1 1 300"] if variant == "launcher"
                     else ["normal 1 0 1 300", "interrupted 0 1 1 300"])
        runs.append((variant, traces + band + [f"reload {variant} {item}" for item in lifecycle]))
    return runs


class Replay(unittest.TestCase):
    def test_wrong_role_before_open(self):
        # Real compiled roles must reject a conflicting invocation before touching the reference.
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "reference"
            path.write_bytes(b"keep")
            for name, args in (("adv", []), ("adv", ["compare"]), ("atom", ["record"]),
                               ("launcher", ["record"])):
                with self.subTest(name=name, args=args):
                    binary = run.build / (name + (".exe" if os.name == "nt" else ""))
                    result = subprocess.run([binary, path, *args], capture_output=True)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(b"wrong trace role", result.stderr)
                    self.assertEqual(path.read_bytes(), b"keep")

    def test_incomplete_or_repeated_execution(self):
        for i, (name, rows) in enumerate(complete()):
            for j, item in enumerate(rows):
                with self.subTest(name=name, item=item):
                    runs = complete()
                    runs[i][1].pop(j)
                    with self.assertRaisesRegex(ValueError, name):
                        run.recovery(runs)
                    runs[i][1].extend([item, item])
                    with self.assertRaisesRegex(ValueError, name):
                        run.recovery(runs)
        for runs in ([], complete()[:-1], complete()[:2] + complete()[1:]):
            with self.assertRaises(ValueError):
                run.recovery(runs)

    def test_no_success_or_file_on_mismatch(self):
        for i, old, new in ((0, "28800128", "28800000"), (1, "record", "compare"),
                            (2, "atom", "adv"), (2, "stop", "gap"), (2, "225002", "0"),
                            (3, "93 93", "90 90"), (3, "cleanup_failed", "interrupted"),
                            (3, "1 1 300", "0 1 300"), (1, "1 1 300", "1 0 300"),
                            (2, "1 1 300", "1 1 299")):
            runs = complete()
            rows = runs[i][1]
            rows[:] = [line.replace(old, new) for line in rows]
            self.assertNotEqual(runs, complete())
            for evidence in (False, True):
                with self.subTest(old=old, new=new, evidence=evidence), tempfile.TemporaryDirectory() as tmp:
                    path = Path(tmp) / "recovery.json"
                    argv = ["run.py"] + (["--evidence", str(path)] if evidence else [])
                    with patch.object(sys, "argv", argv), patch.object(run, "run", side_effect=runs), \
                            patch.object(run, "revision", return_value=("abc1234", False)), \
                            redirect_stdout(io.StringIO()) as output, self.assertRaises(ValueError):
                        run.main()
                    self.assertFalse(path.exists())
                    self.assertNotIn("V8 three", output.getvalue())

    def test_revision_and_exclusive_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "recovery.json"
            rev = ("abc1234", False)
            with patch.object(sys, "argv", ["run.py", "--evidence", str(path)]), \
                    patch.object(run, "revision", side_effect=[rev, (rev[0], True), rev, rev]), \
                    patch.object(run, "run", side_effect=complete() * 2), redirect_stdout(io.StringIO()):
                with self.assertRaisesRegex(RuntimeError, "revision"):
                    run.main()
                self.assertFalse(path.exists())
                run.main()
                data = json.loads(path.read_text())
                self.assertEqual(data["schema"], "roomtone-recovery-v1")
                self.assertEqual([r["variant"] for r in data["results"]], ["adv", "atom", "launcher"])
                with self.assertRaisesRegex(SystemExit, "2"), patch.object(sys, "stderr", io.StringIO()):
                    run.main()
                self.assertEqual(json.loads(path.read_text()), data)


if __name__ == "__main__":
    unittest.main()
