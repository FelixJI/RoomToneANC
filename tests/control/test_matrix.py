"""Fault injection against the synthetic output of tests/control/run.py."""
from contextlib import redirect_stdout
import csv
from io import StringIO
import json
from pathlib import Path
import statistics
import struct
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import run


class Matrix(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = run.BUILD
        result = json.loads((cls.source / "summary.json").read_text(encoding="utf-8"))
        if result["verdict"] != "SIMULATED_PASS":
            raise ValueError("run tests/control/run.py successfully first")
        with (cls.source / "cases.csv").open(newline="") as stream:
            cls.rows = list(csv.DictReader(stream))

    def test_coverage(self):
        self.assertEqual(len(self.rows), 46)
        self.assertEqual(run.check_cases(reversed(self.rows)), run.check_cases(self.rows))
        original = next(row for row in self.rows if row["case"] == "steady5100")
        with self.assertRaisesRegex(ValueError, "duplicate"):
            run.check_cases([original] * 8)
        for name in ("steady93_5100", "steady110_5107", "self", "stale_cal"):
            rows = [row for row in self.rows if row["case"] != name]
            with self.subTest(missing=name), self.assertRaisesRegex(ValueError, name):
                run.check_cases(rows)
            with self.subTest(replaced=name), self.assertRaisesRegex(ValueError, "duplicate"):
                run.check_cases([*rows, original])

    def test_wrong_recipe(self):
        for key, value in (("hz", "100"), ("seed", "5101"), ("delay", "1557"),
                           ("gain", "1"), ("degrees", "135"), ("path_id", "2"), ("locked_hz", "nan"),
                           ("last_nonzero", "-1"), ("h_error", "1e-9")):
            rows = [dict(row) for row in self.rows]
            next(row for row in rows if row["case"] == "steady93_5100")[key] = value
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "steady93_5100"):
                run.check_cases(rows)

    def test_inclusive_lock_boundary(self):
        rows = [dict(row) for row in self.rows]
        case = next(row for row in rows if row["case"] == "steady5101")
        case["locked_hz"] = "99.65"
        run.check_cases(rows)
        for hz in ("99.651", "99.6501"):
            case["locked_hz"] = hz
            with self.subTest(hz=hz), self.assertRaisesRegex(ValueError, "steady5101"):
                run.check_cases(rows)

    def test_no_reuse_on_missing_short_or_misplaced_pairs(self):
        def incomplete(folder):
            for field in ("cases.csv", "windows.csv"):
                (folder / field).write_bytes((self.source / field).read_bytes())
            if replacement is not None:
                (folder / name).write_bytes(replacement)

        name = "steady5100.bin"
        data = (self.source / name).read_bytes()
        for fault, replacement in (("missing", None), ("short", data[:-8]),
                                   ("wrong delay", (self.source / "steady5104.bin").read_bytes()),
                                   ("wrong frequency", (self.source / "steady93_5100.bin").read_bytes())):
            with self.subTest(fault=fault), TemporaryDirectory() as tmp, patch.object(run, "BUILD", Path(tmp)):
                old = run.BUILD / "summary.json"
                old.write_bytes((self.source / old.name).read_bytes())
                (run.BUILD / name).write_bytes(data)
                with patch.object(run, "run_driver", incomplete), self.assertRaisesRegex(
                        FileNotFoundError if replacement is None else ValueError, "steady5100"):
                    run.main()
                result = json.loads(old.read_text(encoding="utf-8"))
                self.assertEqual(result["verdict"], "EVIDENCE_MISSING")
                self.assertNotIn("median_db", result)

    def test_missing_or_duplicate_command(self):
        with (self.source / "windows.csv").open(newline="") as stream:
            header = stream.readline()
            rows = stream.readlines()
        for prefix in ("steady93_5100,288000,", "gap,224128,", "listen,352000,"):
            target = next(i for i, row in enumerate(rows) if row.startswith(prefix))
            for copies in (0, 2):
                with self.subTest(prefix=prefix, copies=copies), TemporaryDirectory() as tmp:
                    changed = rows[:target] + [rows[target]] * copies + rows[target+1:]
                    (Path(tmp) / "windows.csv").write_text(header + "".join(changed), newline="")
                    with self.assertRaisesRegex(ValueError, prefix.split(",")[0]):
                        run.read_windows(Path(tmp), run.check_cases(self.rows))

    def test_bad_command_or_truncated_record(self):
        with (self.source / "windows.csv").open(newline="") as stream:
            header, *rows = csv.reader(stream)
        cases = run.check_cases(self.rows)
        last = cases["stale_cal"]["trip"]
        for case, end, key, replacement in (
                ("steady93_5104", "288000", "active", "0"),
                ("steady93_5104", "288000", "next_i", "0"),
                ("steady93_5104", "352000", "u_q", "0.01"),
                ("gap", "224000", "next_i", "0"),
                ("stale_cal", last, "e_q", "nan"),
                ("stale_cal", last, "fault", None)):
            with self.subTest(case=case, key=key), TemporaryDirectory() as tmp:
                changed = rows.copy()
                i = next(i for i, row in enumerate(rows) if row[:2] == [case, end])
                changed[i] = rows[i].copy()
                column = header.index(key)
                if replacement is None:
                    del changed[i][column+1:]
                else:
                    changed[i][column] = replacement
                with (Path(tmp) / "windows.csv").open("w", newline="") as stream:
                    out = csv.writer(stream)
                    out.writerow(header)
                    out.writerows(changed)
                with self.assertRaisesRegex(ValueError, case if replacement else "incomplete"):
                    run.read_windows(Path(tmp), cases)

    def test_command_and_echo_intervals_are_different(self):
        name = "steady93_5104"
        cases = run.check_cases(self.rows)
        records = run.read_windows(self.source, cases)[name]
        # The final command must still be nonzero even when its echo arrives after 22 s.
        records[352000].update(u_i="0", u_q="0")
        with self.assertRaisesRegex(ValueError, "352000"):
            run.verified_pairs(self.source, cases[name], records)
        # A zero before 18 s affects 21 scored samples through the 1557-sample delay.
        records = run.read_windows(self.source, cases)[name]
        records[286464].update(u_i="0", u_q="0")
        records[284800].update(next_i="0", next_q="0")
        with TemporaryDirectory() as tmp:
            path = name + ".bin"
            data = (self.source / path).read_bytes()
            quiet = b"".join(data[i:i+4] * 2 for i in range(0, 21 * 8, 8))
            (Path(tmp) / path).write_bytes(quiet + data[21*8:])
            run.verified_pairs(Path(tmp), cases[name], records)

    def test_failed_93_is_not_hidden_by_other_frequencies(self):
        def weak_response(folder):
            # Halve both the applied commands and their delayed effect for 93 Hz.
            # The pairs are still consistent with the recorded input and path.
            (folder / "cases.csv").write_bytes((self.source / "cases.csv").read_bytes())
            with (self.source / "windows.csv").open(newline="") as src, (folder / "windows.csv").open(
                    "w", newline="") as dst:
                rows = csv.DictReader(src)
                writer = csv.DictWriter(dst, rows.fieldnames)
                writer.writeheader()
                for row in rows:
                    if row["case"].startswith("steady93_"):
                        for k in ("u_i", "u_q", "next_i", "next_q"):
                            row[k] = float(row[k]) / 2
                    writer.writerow(row)
            for row in self.rows:
                if not row["case"].startswith("steady"):
                    continue
                name = row["case"] + ".bin"
                data = (self.source / name).read_bytes()
                if float(row["hz"]) == 93:
                    data = b"".join(struct.pack("=ff", x, (x + y) / 2)
                                    for x, y in struct.iter_unpack("=ff", data))
                (folder / name).write_bytes(data)

        with TemporaryDirectory() as tmp, patch.object(run, "BUILD", Path(tmp)):
            with patch.object(run, "run_driver", weak_response), redirect_stdout(StringIO()) as output:
                with self.assertRaisesRegex(SystemExit, "93"):
                    run.main()
            result = json.loads((run.BUILD / "summary.json").read_text(encoding="utf-8"))
        self.assertIn("93 Hz median", output.getvalue())
        self.assertLess(result["targets"]["93"]["median_db"], 10)
        self.assertEqual((result["verdict"], result["failed"], result["real"]),
                         ("FAIL", ["93"], "EVIDENCE_MISSING"))
        groups = [result, *result["targets"].values()]
        self.assertEqual(set(result["targets"]), {"90", "93", "110"})
        self.assertTrue(all(len(g["scores"]) == 8 for g in groups))
        self.assertGreater(statistics.median(s["db"] for g in groups for s in g["scores"]), 10)


if __name__ == "__main__":
    unittest.main()
