"""Build and run a bundled offline experiment in a disposable directory."""
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[2]


def run_cpp(main, requests="", *, reconstruct=False):
    sources = [ROOT / main, ROOT / "dsp/control/control.cpp", ROOT / "dsp/tracker/tracker.cpp"]
    # Only explicit host experiments have access to the prediction hook.
    reference = main == "host/plant/reference.cpp"
    if reconstruct and main != "host/plant/resonance.cpp":
        raise ValueError("reconstruction requires the resonance replay")
    if reference or reconstruct or main in ("tests/plant/reconstruction.cpp", "tests/plant/ramp.cpp"):
        sources.append(("/D" if os.name == "nt" else "-D") + "ROOMTONE_HOST_ECHO_STUDY")
    if not reference:
        sources.append(ROOT / "firmware/runtime/runtime.cpp")
    return _run(sources, requests.encode("ascii"))


def run_tracker(payload):
    return _run([ROOT / "host/plant/track.cpp", ROOT / "dsp/tracker/tracker.cpp"], payload)


def _run(sources, payload):
    with TemporaryDirectory() as folder:
        if os.name == "nt":
            exe = Path(folder) / "plant.exe"
            cmd = ["cl", "/nologo", "/utf-8", "/std:c++17", "/EHsc", "/O2", *sources, "/Fe:plant.exe"]
        else:
            exe = Path(folder) / "plant"
            cmd = [os.getenv("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra",
                   "-Werror", "-pedantic", *sources, "-o", exe]
        subprocess.run(cmd, check=True, cwd=folder, capture_output=True, timeout=120)
        result = subprocess.run([exe], input=payload, check=True, cwd=folder,
                                capture_output=True, timeout=120)
        return result.stdout.decode("ascii")
