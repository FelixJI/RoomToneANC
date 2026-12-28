"""Build and run a bundled offline experiment in a disposable directory."""
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[2]


def run_cpp(main, requests=""):
    sources = [ROOT / main, ROOT / "firmware/runtime/runtime.cpp",
               ROOT / "dsp/control/control.cpp", ROOT / "dsp/tracker/tracker.cpp"]
    with TemporaryDirectory() as folder:
        if os.name == "nt":
            exe = Path(folder) / "plant.exe"
            cmd = ["cl", "/nologo", "/utf-8", "/std:c++17", "/EHsc", "/O2", *sources, "/Fe:plant.exe"]
        else:
            exe = Path(folder) / "plant"
            cmd = [os.getenv("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra",
                   "-Werror", "-pedantic", *sources, "-o", exe]
        subprocess.run(cmd, check=True, cwd=folder, capture_output=True, timeout=120)
        result = subprocess.run([exe], input=requests.encode("ascii"), check=True, cwd=folder,
                                capture_output=True, timeout=120)
        return result.stdout.decode("ascii")
