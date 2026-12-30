"""User-facing offline tracker replay, synthetic inputs only."""
from array import array
from contextlib import redirect_stderr, redirect_stdout
import io
import json
import math
from pathlib import Path
import random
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
        self.assertEqual(clip["waits"], [])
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


def mixed_peak_samples(seconds, ratio, separation):
    # With nonzero separation the 93 Hz carrier splits into a close pair.
    noise = random.Random(2026122971)
    samples = []
    for i in range(seconds*16000):
        t = i/16000
        value = (.12*math.cos(math.tau*93*t + .7)*math.cos(math.pi*separation*(t-11))
                 + .12*ratio*math.cos(math.tau*140.125*t + .28) + .004*noise.uniform(-1, 1))
        samples.append(round(32768*value))
    return samples


class Waits(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "wait.wav"

    def replay(self, samples, *args):
        write_mono(self.path, samples)
        result = cli("--wav", self.path, *args, "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        clip, = json.loads(result.stdout)["clips"]
        return clip

    def test_confirmation_at_25_seconds_is_still_on_time(self):
        reference = runpy.run_path(str(ROOT / "tests/tracker/run.py"))
        cases = reference["seeded_cases"]()
        for case, state, deadline in (("deadline_on_time_93", "confirmed", None),
                                      ("deadline_late_93", "ambiguous", "recent_trend")):
            with self.subTest(case=case):
                data = reference["samples"](cases[case])
                clip = self.replay([round(x*32768) for x in data[:25*16000]])
                self.assertEqual(clip["waits"], [
                    dict(start_s=5, last_pending_s=24.9, next=dict(s=25, state=state), deadline=deadline)
                ])

    def test_two_expirations_and_an_unfinished_wait_with_a_file_offset(self):
        args = ("--start", "0.3")
        clip = self.replay([0]*4800 + mixed_peak_samples(60, .05, 0), *args)
        self.assertEqual(clip["waits"], [
            dict(start_s=5, last_pending_s=24.9, next=dict(s=25, state="ambiguous"),
                 deadline="jitter_and_crest"),
            dict(start_s=30, last_pending_s=49.9, next=dict(s=50, state="ambiguous"),
                 deadline="jitter_and_crest"),
            dict(start_s=55, last_pending_s=60, next=None, deadline=None),
        ])
        text = cli("--wav", self.path, *args)
        self.assertEqual(text.returncode, 0, text.stderr)
        for stamp in ("文件 25.3 秒", "文件 50.3 秒", "文件 55.3 秒"):
            self.assertIn(stamp, text.stdout)
        self.assertEqual(text.stdout.count("复核到期"), 2)

    def test_identical_reports_can_end_a_wait_for_different_reasons(self):
        expired = self.replay(mixed_peak_samples(26, .015, .0015))
        rejected = self.replay(mixed_peak_samples(26, .04, .0035))
        self.assertEqual(expired["reports"], rejected["reports"])
        wait = dict(start_s=5, last_pending_s=24.9, next=dict(s=25, state="ambiguous"))
        self.assertEqual(expired["waits"], [dict(wait, deadline="envelope")])
        self.assertEqual(rejected["waits"], [dict(wait, deadline=None)])


def chunk(tag, data):
    return struct.pack("<4sI", tag, len(data)) + data + bytes(len(data) % 2)


def riff(*chunks):
    return chunk(b"RIFF", b"WAVE" + b"".join(chunks))


def stereo_fmt(tag=1):
    return struct.pack("<HHIIHH", tag, 2, 16000, 64000, 4, 16)


EXT = stereo_fmt(0xfffe) + struct.pack("<HHI", 22, 16, 3) + bytes.fromhex("0100000000001000800000aa00389b71")


class LocalFile(unittest.TestCase):
    def test_exact_interval_ends_before_clipping_without_trimming_the_file(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-event.wav"
            samples = [round(3932.16*math.sin(math.tau*93*n/16000)) for n in range(12*16000)]
            write_mono(path, samples + [32767] + [0]*31999)
            args = ("--wav", path, "--json")
            default = cli(*args)
            self.assertEqual(default.returncode, 1)
            self.assertIn("削波", default.stderr)
            self.assertEqual(default.stdout, "")

            exact = cli(*args, "--duration", "12")
            self.assertEqual(exact.returncode, 0, exact.stderr)
            self.assertNotIn(path.name, exact.stdout + exact.stderr)
            report = json.loads(exact.stdout)
            self.assertEqual(report["selection"], dict(start_s=0, duration_s=12, tail_frames=32000,
                                                       channel="mono", bits=16))
            self.assertEqual(len(report["clips"][0]["reports"]), 120)
            write_mono(path, samples)
            reference = cli(*args)
            self.assertEqual(reference.returncode, 0, reference.stderr)
            self.assertEqual(report["clips"], json.loads(reference.stdout)["clips"])

    def test_exact_six_seconds_read_no_pcm_on_either_side(self):
        from host.evaluate.pcm import read_clip

        with TemporaryDirectory() as folder:
            path = Path(folder) / "window.wav"
            write_mono(path, [32767]*1600 + [1]*96000 + [-32768])
            data = path.read_bytes()
            offset = len(data) - 2*97601
            reads = []

            class ObservedFile(io.BytesIO):
                def read(self, size=-1):
                    pos = self.tell()
                    value = super().read(size)
                    if value and self.tell() > offset:
                        reads.append((max(pos, offset), self.tell()))
                    return value

            with patch.object(Path, "open", return_value=ObservedFile(data)):
                selected, samples = read_clip(path, None, "0.1", duration="6.0")
            self.assertEqual((selected["tail_frames"], len(samples)), (1, 96000))
            self.assertEqual(min(a for a, _ in reads), offset + 2*1600)
            self.assertEqual(max(b for _, b in reads), offset + 2*97600)
            write_mono(path, [1]*97599)
            result = cli("--wav", path, "--start", "0.1", "--duration", "6.0")
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")
            self.assertIn("指定时长", result.stderr)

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
                exact = cli("--wav", path, "--duration", str(seconds), "--json")
                self.assertEqual(exact.returncode, 0, exact.stderr)
                selected = json.loads(exact.stdout)
                self.assertEqual(selected["selection"], report["selection"])
                self.assertEqual(selected["clips"], report["clips"])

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
            self.assertEqual(clip["waits"][-1],
                             dict(start_s=25, last_pending_s=25, next=None, deadline=None))
            text = cli("--wav", path)
            self.assertEqual(text.returncode, 0, text.stderr)
            last = text.stdout.strip().splitlines()[-1]
            self.assertRegex(last, r"末次 25\.0 秒.*待复核")
            self.assertNotIn("Hz", last)

    def test_quiet_beat_crest_keeps_the_frequency_pending(self):
        # Two tones with a 400 s beat period and a maximum at 3.25 s.
        samples = []
        for i in range(6*16000):
            t = i/16000
            carrier = math.tau*93*t + .35
            difference = math.pi*.0025*(t-3.25)
            value = (math.cos(carrier-difference) + .6*math.cos(carrier+difference))/1.6
            samples.append(round(.12*32768*value))
        with TemporaryDirectory() as folder:
            path = Path(folder) / "crest.wav"
            write_mono(path, samples)
            result = cli("--wav", path, "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        clip, = json.loads(result.stdout)["clips"]
        self.assertEqual(clip["first_valid_s"], 5)
        self.assertEqual(clip["at_6s"], {"s": 6, "state": "pending"})
        self.assertIsNone(clip["first_confirmed_s"])
        self.assertTrue(all("hz" not in row for row in clip["reports"]))

    def test_quantized_single_keeps_its_confirmation_time(self):
        # Rounding alone can make the half-second envelope bend slightly.
        with TemporaryDirectory() as folder:
            path = Path(folder) / "single.wav"
            for hz, level, seed, first in [(94.13, .001, 83035, 5), (99.974, .0003, 430058, 6)]:
                with self.subTest(hz=hz):
                    samples = [round(32768*level*math.cos(hz*(i*math.tau/16000) + .81*seed))
                               for i in range(8*16000)]
                    write_mono(path, samples)
                    result = cli("--wav", path, "--json")
                    self.assertEqual(result.returncode, 0, result.stderr)
                    clip, = json.loads(result.stdout)["clips"]
                    self.assertEqual(clip["first_confirmed_s"], first)
                    self.assertAlmostEqual(clip["at_6s"]["hz"], hz, delta=.05)

    def test_single_with_a_shallow_crest_then_constant_level(self):
        # A small gain change can bend down without a competing tone.
        samples = []
        for i in range(12*16000):
            t = i/16000
            gain = 1 + .002*math.cos(math.tau*(min(t, 5)-2.5)/45)
            samples.append(round(32768*.12*gain*math.cos(math.tau*93*t + .35)))
        with TemporaryDirectory() as folder:
            path = Path(folder) / "plateau.wav"
            write_mono(path, samples)
            result = cli("--wav", path, "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        clip, = json.loads(result.stdout)["clips"]
        self.assertEqual(clip["first_confirmed_s"], 5)
        self.assertTrue(all(row["state"] == "confirmed" for row in clip["reports"] if row["s"] >= 5))
        self.assertAlmostEqual(clip["last"]["hz"], 93, delta=.05)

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

            short = cli("--wav", path, "--start", "0.1", "--channel", "right", "--duration", "25", "--json")
            self.assertEqual(short.returncode, 0, short.stderr)
            excerpt, = json.loads(short.stdout)["clips"]
            self.assertEqual(excerpt["reports"], expected[:250])
            self.assertEqual(excerpt["events"], clip["events"][:2])
            self.assertEqual(excerpt["last"], {"s": 25, "state": "pending"})
            text = cli("--wav", path, "--start", "0.1", "--channel", "right")
            self.assertEqual(text.returncode, 0, text.stderr)
            self.assertIn("右声道", text.stdout)
            self.assertRegex(text.stdout, r"25\.0 秒.*文件 25\.1 秒.*撤回.*候选")
            self.assertRegex(text.stdout, r"30\.0 秒.*文件 30\.1 秒.*再次确认")
            self.assertNotIn(path.name, text.stdout + text.stderr)


class Conversion(unittest.TestCase):
    def test_exact_48k_requires_the_last_filter_frame_even_if_six_seconds_fit(self):
        rate = 48000
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-range.wav"
            out = Path(folder) / "private-result.json"
            args = ("--wav", path, "--duration", "6.2")
            samples = [0]*302542  # 0.1 s + 6.2 s + 142 frames
            write_mono(path, samples, rate)
            self.assertEqual(cli(*args).returncode, 1)
            result = cli(*args, "--resample")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("文件 0.1–6.3 秒", result.stdout)
            self.assertIn("只判断指定时段", result.stdout)
            self.assertIn("末次 6.2 秒（文件 6.3 秒）", result.stdout)
            self.assertNotIn("帧未分析", result.stdout)
            for frame in (4656, 4800, 302399, 302541):
                samples[frame] = 32767
                write_mono(path, samples, rate)
                samples[frame] = 0
                bad = cli(*args, "--resample", "--json")
                self.assertEqual(bad.returncode, 1)
                self.assertIn("削波", bad.stderr)
                self.assertEqual(bad.stdout, "")

            write_mono(path, samples[:-1], rate)
            short = cli(*args, "--resample", "--json", "--output", out)
            self.assertEqual(short.returncode, 1)
            self.assertEqual(short.stdout, "")
            self.assertIn("142 帧", short.stderr)
            self.assertNotIn("private", short.stderr)
            self.assertFalse(out.exists())
            default = cli("--wav", path, "--resample", "--json")
            self.assertEqual(default.returncode, 0, default.stderr)
            self.assertEqual(json.loads(default.stdout)["selection"]["duration_s"], 6)

    def test_high_tone_does_not_fold_to_93_or_hide_a_real_peak(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-hum.wav"
            rate = 48000

            # At 16 kHz direct decimation maps 15907 to 93 Hz and 15900 to 100 Hz.
            def sample(i):
                angle = math.tau*i/rate
                left = .75*math.sin(15907*angle)
                right = .12*math.sin(93*angle+.5) + .65*math.sin(15900*angle)
                return struct.pack("<hh", round(32768*left), round(32768*right))

            with wave.open(str(path), "wb") as out:
                out.setparams((2, 2, rate, 0, "NONE", ""))
                out.writeframes(b"".join(sample(i) for i in range(8*rate + rate//5)))
            args = ("--wav", path, "--resample", "--json")
            high = cli(*args)
            self.assertEqual(high.returncode, 0, high.stderr)
            self.assertNotIn(path.name, high.stdout + high.stderr)
            report = json.loads(high.stdout)
            clip, = report["clips"]
            self.assertEqual(len(clip["reports"]), 80)
            self.assertIsNone(clip["first_valid_s"])
            self.assertEqual(clip["events"], [])
            self.assertTrue(all("hz" not in row for row in clip["reports"]))
            mixed = cli(*args, "--channel", "right")
            self.assertEqual(mixed.returncode, 0, mixed.stderr)
            clip, = json.loads(mixed.stdout)["clips"]
            self.assertEqual(clip["events"], [{"s": 5, "state": "confirmed", "hz": 93}])
            self.assertIsNone(clip["warning"])

    def test_right_channel_44100_reports_only_real_context_and_unused_tail(self):
        # Both margins are needed. Every other sample outside them is at a rail.
        rate = 44100
        fmt = struct.pack("<HHIIHHHHI", 0xfffe, 2, rate, 6*rate, 6, 24, 22, 24, 3) + EXT[-16:]
        rail = (-8388608).to_bytes(3, "little", signed=True)
        tone = b"".join(rail + round(1e6*math.sin(math.tau*i/441)).to_bytes(3, "little", signed=True)
                        for i in range(441))
        before, after = 132, 130
        first, count, tail = 3*4410, 62*4410, 441
        pcm = (rail*2*(first-before) + tone[-6*before:] + tone*620 + tone[:6*after] + rail*2*tail)

        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-select.wav"

            def write(data):
                path.write_bytes(riff(chunk(b"fmt ", fmt), chunk(b"data", data)))

            write(pcm)
            args = ("--wav", path, "--channel", "right", "--start", "0.3", "--resample")
            response = cli(*args, "--json")
            self.assertEqual(response.returncode, 0, response.stderr)
            report = json.loads(response.stdout)
            source = report["selection"]
            self.assertEqual((source["start_s"], source["stop_s"], source["duration_s"]), (.3, 6.5, 6.2))
            self.assertEqual((source["source_rate_hz"], source["tracker_rate_hz"]), (44100, 16000))
            self.assertEqual((source["context_before_frames"], source["context_after_frames"]), (132, 130))
            self.assertEqual((source["tail_frames"], source["bits"], source["channel"]), (441, 24, "right"))
            self.assertIn("确认", source["conversion_note"])
            clip, = report["clips"]
            self.assertEqual(len(clip["reports"]), 62)
            self.assertEqual(clip["events"], [{"s": 5, "state": "confirmed", "hz": 100}])
            text = cli(*args)
            self.assertEqual(text.returncode, 0, text.stderr)
            for token in ("文件 0.3–6.5 秒", "右声道", "44.1 kHz", "16 kHz", "132 帧",
                          "130 帧", "441 帧未分析（0.01 秒）", "文件 5.3 秒", source["conversion_note"]):
                self.assertIn(token, text.stdout)
            self.assertNotIn(path.name, text.stdout + response.stdout)

            # One unused frame after the right margin, or a long clipped tail.
            bounded = (*args, "--duration", "6.2", "--json")
            for unused in (1, rate):
                write(pcm[:-tail*6] + rail*2*unused)
                exact = cli(*bounded)
                self.assertEqual(exact.returncode, 0, exact.stderr)
                segment = json.loads(exact.stdout)
                self.assertEqual(segment["selection"], dict(source, tail_frames=unused))
                self.assertEqual(segment["clips"], report["clips"])
            for index in (first-before, first+count+after-1):
                bad = bytearray(pcm)
                bad[index*6+3:index*6+6] = rail
                write(bad)
                for options in ((*args, "--json"), bounded):
                    result = cli(*options)
                    self.assertEqual(result.returncode, 1)
                    self.assertIn("削波", result.stderr)
                    self.assertEqual(result.stdout, "")

    def test_loud_high_frequency_must_not_hide_a_tiny_converted_signal(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-weak.wav"
            rate = 48000

            def sample(i):
                angle = math.tau*i/rate
                return round(2*math.sin(100*angle) + 16384*math.sin(15907*angle+.29))

            write_mono(path, [sample(i) for i in range(-4800, 12*rate+4800)], rate)
            result = cli("--wav", path, "--resample", "--json")
            self.assertEqual(result.returncode, 0, result.stderr)
            clip, = json.loads(result.stdout)["clips"]
            self.assertIsNotNone(clip["first_confirmed_s"])
            self.assertEqual(clip["events"][0]["hz"], 100)
            self.assertIsNotNone(clip["warning"])
            for word in ("转换后", "均方根", "量化步长", "响度"):
                self.assertIn(word, clip["warning"])

    def test_switch_and_complete_margins_are_required_before_any_output(self):
        self.assertEqual(cli("--resample").returncode, 2)
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-input.wav"
            out = Path(folder) / "private-result.json"
            # One frame less than the first full 6 s selection with both margins.
            rate = 48000
            write_mono(path, [0]*(6*rate + 4800 + 141), rate)
            for args, message in [
                    ((), "--resample"),
                    (("--resample", "--start", "0"), "--start 0.1"),
                    (("--resample",), "142 帧")]:
                result = cli("--wav", path, *args, "--json", "--output", out)
                self.assertEqual(result.returncode, 1)
                self.assertEqual(result.stdout, "")
                self.assertIn(message, result.stderr)
                self.assertNotIn("private", result.stderr)
                self.assertFalse(out.exists())
            write_mono(path, [0]*(7*32000), 32000)
            self.assertEqual(cli("--wav", path, "--resample").returncode, 1)

    def test_filter_overshoot_refuses_whole_clip_with_no_gain_adjustment(self):
        rate = 48000
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-step.wav"
            samples = [0]*(3*rate + 4800) + [32276]*(rate//2) + [0]*(3*rate)
            write_mono(path, samples, rate)
            result = cli("--wav", path, "--resample", "--json")
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, "")
            self.assertIn("低通转换后", result.stderr)
            self.assertNotIn(path.name, result.stderr)

    def test_converted_samples_follow_analytic_time_and_remove_out_of_band_components(self):
        from host.evaluate.resample import convert
        for rate, before, after in ((44100, 132, 130), (48000, 144, 142)):
            def wanted(t):
                return (.035 + .12*math.cos(math.tau*90*t+.5) + .1*math.sin(math.tau*110*t)
                        + .15*math.cos(math.tau*6000*t+.7))

            def source(t):
                return (wanted(t) + .12*math.sin(math.tau*8000*t+.33)
                        + .18*math.cos(math.tau*16093*t) + .20*math.cos(math.tau*21000*t))

            pcm = array("f", (source(i/rate) for i in range(-before, rate//5 + after)))
            y = convert(pcm, rate)
            self.assertEqual(len(y), 3200)
            error = max(abs(x-wanted(i/16000)) for i, x in enumerate(y))
            self.assertLess(error, 1e-7)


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
    def test_duration_is_unambiguous_and_never_rounded(self):
        self.assertEqual(cli("--duration", "6").returncode, 2)
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-name.wav"
            out = Path(folder) / "private-result.json"
            write_mono(path, [0]*112000)
            flags = ("--wav", path, "--json", "--output", out, "--duration")
            duplicate = cli(*flags, "6", "--duration", "6")
            self.assertEqual(duplicate.returncode, 2)
            self.assertFalse(out.exists())
            for value in ("5.8", "60.2", "6.1", "6.00", "6.", "-6", "6e0", "private"):
                with self.subTest(duration=value):
                    result = cli(*flags, value)
                    self.assertEqual(result.returncode, 1)
                    self.assertEqual(result.stdout, "")
                    self.assertIn("0.2 秒", result.stderr)
                    self.assertNotIn("private", result.stderr)
                    self.assertFalse(out.exists())

    def test_worker_failure_cannot_publish_a_partial_report(self):
        # Simulate only the external process boundary. A full set of rows with
        # one malformed decision must be rejected just like a truncated stream.
        with TemporaryDirectory() as folder:
            path = Path(folder) / "secret-path.wav"
            write_mono(path, [0] * 96000)
            prefix = "".join(f"0 {1600*i} silence\n" for i in range(1, 60))
            for value in ("confirmed", "confirmed nan", "confirmed 115.000", "wrong", "pending 93",
                          "ambiguous", "ambiguous unknown", "ambiguous none extra",
                          "ambiguous recent_trend", "pending envelope"):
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

    def worker_timeline(self, path, states, *, valid):
        reply = "".join(f"0 {1600*i} {state}\n" for i, state in enumerate(states, 1))
        result = subprocess.CompletedProcess([], 0, stdout=reply.encode())
        stdout, stderr = io.StringIO(), io.StringIO()
        with patch.object(subprocess, "run", return_value=result), \
                redirect_stdout(stdout), redirect_stderr(stderr):
            status = main(["track", "--wav", str(path), "--json"])
        if valid:
            self.assertEqual(status, 0, stderr.getvalue())
            return json.loads(stdout.getvalue())["clips"][0]["waits"]
        self.assertEqual(status, 1)
        self.assertEqual(stdout.getvalue(), "")
        self.assertIn("跟踪报告", stderr.getvalue())
        self.assertNotIn(str(path), stderr.getvalue())

    def test_deadline_must_match_the_kind_of_wait(self):
        # Only the worker knows whether an ambiguous report hit the deadline.
        # A revoked confirmation can restart the five-second refill repeatedly.
        fresh = ["warmup"]*9 + ["stabilizing"]*40
        revoked = fresh + ["confirmed 93.000"]*10
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-wait.wav"
            write_mono(path, [0]*(32*16000))
            for before, count, valid in (
                    (fresh, 202, False), (fresh, 199, False),
                    (["silence"] + fresh[1:], 200, False),
                    (revoked, 200, False), (revoked, 249, False),
                    (revoked, 250, True), (revoked, 257, True)):
                with self.subTest(start=len(before)+1, pending=count):
                    states = before + ["pending"]*count + ["ambiguous envelope"]
                    states += ["silence"]*(320-len(states))
                    waits = self.worker_timeline(path, states, valid=valid)
                    if valid:
                        wait, = waits
                        self.assertEqual(wait["deadline"], "envelope")
                        self.assertEqual(wait["next"], dict(s=6+count/10, state="ambiguous"))

    def test_wait_without_a_tag_cannot_outlive_its_first_deadline(self):
        fresh = ["warmup"]*9 + ["stabilizing"]*40
        confirmed = "confirmed 93.000"
        with TemporaryDirectory() as folder:
            path = Path(folder) / "private-wait.wav"
            write_mono(path, [0]*(25*16000))
            for name, states in (
                    ("unfinished", fresh + ["pending"]*201),
                    ("after reset", ["silence"] + fresh[:-1] + ["pending"]),
                    ("late start", fresh + ["stabilizing", "pending"]),
                    ("no rejection", fresh + ["pending", "warmup"]),
                    ("off cadence", fresh + ["pending", confirmed]),
                    ("short refill", fresh + [confirmed, "pending", confirmed])):
                with self.subTest(case=name):
                    self.worker_timeline(path, states + ["silence"]*(250-len(states)), valid=False)

            normal = fresh + ["pending"]*200 + ["ambiguous none"]
            wait, = self.worker_timeline(path, normal, valid=True)
            self.assertIsNone(wait["deadline"])
            self.assertEqual(wait["next"], dict(s=25, state="ambiguous"))

            # Repeated short trends can keep a revoked peak pending past 25 s.
            write_mono(path, [0]*(32*16000))
            revoked = fresh + [confirmed] + ["pending"]*270
            wait, = self.worker_timeline(path, revoked, valid=True)
            self.assertEqual(wait, dict(start_s=5.1, last_pending_s=32, next=None, deadline=None))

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
