"""User-facing offline tracker replay, synthetic inputs only."""
from array import array
from contextlib import redirect_stderr, redirect_stdout
import io
import json
import math
from pathlib import Path
import runpy
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
import wave

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from host.evaluate.__main__ import main  # noqa: E402


def cli(*args):
    return subprocess.run([sys.executable, "-B", "-m", "host.evaluate", "track", *args],
                          cwd=ROOT, capture_output=True, encoding="utf-8", timeout=180)


class Replay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        result = cli("--json")
        if result.returncode:
            raise AssertionError(result.stderr)
        cls.examples = {c["name"]: c for c in json.loads(result.stdout)["clips"]}

    def test_close_pair_never_produces_a_confirmed_frequency(self):
        clip = self.examples["pair"]
        self.assertIsNone(clip["first_valid_s"])
        self.assertIsNone(clip["first_confirmed_s"])
        self.assertEqual(clip["events"], [])
        self.assertEqual(clip["last_rejection"]["state"], "ambiguous")
        self.assertTrue(all("hz" not in row for row in clip["reports"]))

    def test_plateau_loses_confirmation_when_speed_changes(self):
        clip = self.examples["sweep"]
        self.assertEqual(clip["at_6s"]["state"], "ambiguous")
        self.assertEqual(clip["events"], [{"s": 12, "state": "confirmed", "hz": 93},
                                          {"s": 18.2, "state": "ambiguous"}])
        self.assertEqual(clip["last"], {"s": 30, "state": "warmup"})
        self.assertEqual(clip["last_rejection"], {"s": 29.2, "state": "low_prominence"})

    def test_six_second_candidate_is_not_a_confirmation(self):
        for name, first in (("single_93_10", 23.5), ("single_93_20", 7.0)):
            clip = self.examples[name]
            self.assertEqual(clip["first_valid_s"], 5)
            self.assertEqual(clip["at_6s"], {"s": 6, "state": "pending"})
            self.assertEqual(clip["first_confirmed_s"], first)
            self.assertEqual(clip["last"]["state"], "confirmed")
            self.assertAlmostEqual(clip["last"]["hz"], 93, delta=.05)


def write_mono(path, samples, rate=16000):
    with wave.open(str(path), "wb") as out:
        out.setparams((1, 2, rate, 0, "NONE", ""))
        out.writeframes(struct.pack(f"<{len(samples)}h", *samples))


def chunk(tag, data):
    return struct.pack("<4sI", tag, len(data)) + data + bytes(len(data) % 2)


def riff(*chunks):
    return chunk(b"RIFF", b"WAVE" + b"".join(chunks))


def stereo_fmt(tag=1):
    return struct.pack("<HHIIHH", tag, 2, 16000, 64000, 4, 16)


EXT = stereo_fmt(0xfffe) + struct.pack("<HHI", 22, 16, 3) + bytes.fromhex("0100000000001000800000aa00389b71")


class LocalFile(unittest.TestCase):
    def test_desktop_pcm_headers_left_by_default_limit_to_one_minute(self):
        cycle = b"".join(struct.pack("<hh", round(3000*math.sin(math.tau*n/160)), -32768)
                         for n in range(160))
        with TemporaryDirectory() as folder:
            path = Path(folder) / "desktop.wav"
            for fmt, seconds, tail in [(EXT, 60, 1600), (stereo_fmt()+bytes(2), 6, 0)]:
                data = cycle*(100*seconds) + struct.pack("<hh", -32768, -32768)*tail
                path.write_bytes(riff(chunk(b"JUNK", b"odd"), chunk(b"fmt ", fmt),
                                      chunk(b"data", data)))
                result = cli("--wav", path, "--json")
                self.assertEqual(result.returncode, 0, result.stderr)
                report = json.loads(result.stdout)
                self.assertEqual(report["selection"], dict(start_s=0, duration_s=seconds,
                                                            tail_frames=tail, channel="left", bits=16))
                clip, = report["clips"]
                self.assertEqual(clip["last"], {"s": seconds, "state": "confirmed", "hz": 100})
                self.assertIsNone(clip["warning"])

    def test_selected_clip_rejects_both_rails_instead_of_returning_partial_results(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "personal-name.wav"
            for rail in (32767, -32768):
                with self.subTest(rail=rail):
                    write_mono(path, [0]*95999 + [rail])
                    result = cli("--wav", path, "--json")
                    self.assertEqual(result.returncode, 1)
                    self.assertEqual(result.stdout, "")
                    self.assertIn("削波", result.stderr)
                    self.assertNotIn(path.name, result.stderr)

    def test_ending_pending_has_no_frequency_even_after_a_confirmation(self):
        reference = runpy.run_path(str(ROOT / "tests/tracker/run.py"))
        data = reference["samples"](reference["seeded_cases"]()["deadline_revoke_93"])
        with TemporaryDirectory() as folder:
            path = Path(folder) / "pending.wav"
            write_mono(path, [round(x*32768) for x in data[:25*16000]])
            result = cli("--wav", path, "--json")
            self.assertEqual(result.returncode, 0, result.stderr)
            clip, = json.loads(result.stdout)["clips"]
            self.assertEqual(clip["first_confirmed_s"], 24.5)
            self.assertEqual(clip["last"], {"s": 25, "state": "pending"})
            self.assertEqual(clip["events"][-1], clip["last"])
            text = cli("--wav", path)
            self.assertEqual(text.returncode, 0, text.stderr)
            last = text.stdout.strip().splitlines()[-1]
            self.assertRegex(last, r"末次 25\.0 秒.*待复核")
            self.assertNotIn("Hz", last)

    def test_one_code_step_can_confirm_but_is_flagged(self):
        samples = [round(math.sin(math.tau * 100 * n / 16000)) for n in range(99200)]
        with TemporaryDirectory() as folder:
            path = Path(folder) / "quiet.wav"
            write_mono(path, samples)
            result = cli("--wav", path, "--start", "0.1")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn(path.name, result.stdout + result.stderr)
        self.assertIn("单声道", result.stdout)
        self.assertIn("0.1–6.1 秒", result.stdout)
        self.assertIn("1600 帧未分析", result.stdout)
        self.assertIn("确认 100.000 Hz", result.stdout)
        self.assertRegex(result.stdout, r"5\.0 秒.*量化步长.*响度")

    def test_right_channel_replays_every_decision_including_two_revocations(self):
        # Pack the existing deadline case as 24-bit stereo. Both the ignored
        # channel and the samples outside the selected range are clipped.
        reference = runpy.run_path(str(ROOT / "tests/tracker/run.py"))
        data = reference["samples"](reference["seeded_cases"]()["deadline_noise_29.9"])
        scale = 1 << 23
        codes = [round(x*scale) for x in data]
        rail = (-scale).to_bytes(3, "little", signed=True)
        pcm = bytearray(rail * 2 * 1600)
        for x in codes:
            pcm.extend(rail)
            pcm.extend(x.to_bytes(3, "little", signed=True))
        pcm.extend(rail * 2 * 2000)

        with TemporaryDirectory() as folder:
            temp = Path(folder)
            path = temp / "private-name.wav"
            with wave.open(str(path), "wb") as out:
                out.setparams((2, 3, 16000, 0, "NONE", ""))
                out.writeframes(pcm)
            result = cli("--wav", path, "--start", "0.1", "--channel", "right", "--json")
            self.assertNotIn(path.name, result.stdout + result.stderr)
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads(result.stdout)
            self.assertEqual(report["selection"], dict(start_s=.1, duration_s=31,
                                                        tail_frames=2000, channel="right", bits=24))
            clip, = report["clips"]
            self.assertEqual([(r["s"], r["state"]) for r in clip["events"]],
                             [(24.5, "confirmed"), (25, "pending"),
                              (30, "confirmed"), (30.1, "ambiguous")])
            self.assertEqual(clip["last"]["state"], "warmup")

            # Compare with the separate V1 driver, fed exactly this channel and range.
            reference["compile_driver"](temp)
            raw = temp / "synthetic.bin"
            raw.write_bytes(array("f", (x/scale for x in codes)).tobytes())
            output = subprocess.check_output([temp / reference["DRIVER"], raw, "-1"], cwd=temp)
            expected = []
            for line in output.decode("ascii").splitlines():
                end, hz, _, _, _, valid, reason, pending = line.split(",")
                row = dict(s=int(end)/16000, state=reason)
                if valid == "1":
                    if pending == "1":
                        row["state"] = "pending"
                    else:
                        row.update(state="confirmed", hz=float(hz))
                expected.append(row)
            self.assertEqual(len(expected), 310)
            self.assertEqual(clip["reports"], expected)
            text = cli("--wav", path, "--start", "0.1", "--channel", "right")
            self.assertEqual(text.returncode, 0, text.stderr)
            self.assertIn("右声道", text.stdout)
            self.assertRegex(text.stdout, r"25\.0 秒.*文件 25\.1 秒.*撤回.*候选")
            self.assertRegex(text.stdout, r"30\.0 秒.*文件 30\.1 秒.*再次确认")
            self.assertNotIn(path.name, text.stdout + text.stderr)


class Reading(unittest.TestCase):
    def test_plain_report_keeps_revocation_and_latest_status(self):
        result = cli()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("保持静音", result.stdout)
        self.assertIn("23.5 秒", result.stdout)
        self.assertIn("未确认单峰", result.stdout)
        self.assertRegex(result.stdout, r"(?s)变速.*12\.0 秒.*确认 93\.000 Hz.*18\.2 秒.*撤回.*末次.*重新积累")
        self.assertNotIn(str(ROOT), result.stdout + result.stderr)


class Refusals(unittest.TestCase):
    def test_worker_failure_cannot_publish_a_partial_report(self):
        # Simulate only the external process boundary. A full set of rows with
        # one malformed decision must be rejected just like a truncated stream.
        with TemporaryDirectory() as folder:
            path = Path(folder) / "secret-path.wav"
            write_mono(path, [0] * 96000)
            prefix = "".join(f"0 {1600*i} silence\n" for i in range(1, 60))
            for value in ("confirmed", "confirmed nan", "confirmed 115.000", "wrong", "pending 93"):
                with self.subTest(row=value):
                    stdout, stderr = io.StringIO(), io.StringIO()
                    reply = f"{prefix}0 96000 {value}\n".encode()
                    complete = subprocess.CompletedProcess([], 0, stdout=reply)
                    with patch.object(subprocess, "run", return_value=complete), \
                            redirect_stdout(stdout), redirect_stderr(stderr):
                        status = main(["track", "--wav", str(path), "--json"])
                    self.assertEqual(status, 1)
                    self.assertEqual(stdout.getvalue(), "")
                    self.assertIn("跟踪报告", stderr.getvalue())
                    self.assertNotIn(str(path), stderr.getvalue())

    def test_invalid_inputs_emit_no_results_or_file_details(self):
        fmt = chunk(b"fmt ", stereo_fmt())
        data = chunk(b"data", bytes(4*96000))
        meta = chunk(b"LIST", b"private metadata")
        valid = riff(fmt, meta, data)
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-path.wav"
            for label, content in [
                    ("incomplete", valid[:-1]), ("partial frame", riff(fmt, chunk(b"data", b"x"))),
                    ("empty", riff(fmt)), ("duplicate", riff(fmt, data, data)),
                    ("order", riff(data, fmt)), ("alignment", riff(fmt[:-4]+b"\x02\0\x10\0", data)),
                    ("speaker map", riff(chunk(b"fmt ", EXT[:20]+bytes(3)+b"\x08"+EXT[24:]), data)),
                    ("float", riff(chunk(b"fmt ", EXT[:24]+b"\x03"+EXT[25:]), data))]:
                with self.subTest(case=label):
                    path.write_bytes(content)
                    result = cli("--wav", path, "--json")
                    self.assertEqual(result.returncode, 1)
                    self.assertEqual(result.stdout, "")
                    self.assertIn("拒绝", result.stderr)
                    self.assertNotIn("private", result.stderr)
                    self.assertNotIn(str(path.parent), result.stderr)
            write_mono(path, [0]*288000, rate=48000)
            unsupported = cli("--wav", path)
            self.assertEqual(unsupported.returncode, 1)
            self.assertIn("16 kHz", unsupported.stderr)
            self.assertIn("tools/hum.html", unsupported.stderr)
            self.assertEqual(unsupported.stdout, "")

    def test_ambiguous_options_short_ranges_and_invalid_offsets(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-choice.wav"
            write_mono(path, [0]*96000)
            for status, args in [
                    (1, ("--start", "0.1")), (1, ("--channel", "right")),
                    (1, ("--start", "0.01")), (1, ("--start", "-1")),
                    (2, ("--wav", path)), (2, ("--start", "0", "--start", "1"))]:
                with self.subTest(options=args[0], status=status):
                    result = cli("--wav", path, *args)
                    self.assertEqual(result.returncode, status)
                    self.assertEqual(result.stdout, "")
                    self.assertNotIn(str(path), result.stderr)
                    self.assertNotIn(path.name, result.stderr)
            self.assertEqual(cli("--channel", "left").returncode, 2)
            self.assertEqual(cli("--start", "0").returncode, 2)


if __name__ == "__main__":
    unittest.main()
