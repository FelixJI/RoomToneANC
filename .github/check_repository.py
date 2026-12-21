"""Offline checks for the public planning repository. Run at its root."""
import csv
from pathlib import Path
import re
import subprocess
import sys

root = Path.cwd().resolve()
errors = []
for name in ("README.md", "AGENTS.md", "docs/requirements.md", "docs/implementation.md"):
    file = root / name
    source = file.read_text(encoding="utf-8")
    if not source.strip().startswith("# "):
        errors.append(f"missing heading in {name}")
    for target in re.findall(r"\]\(([^)]+)\)", source):
        if target.startswith(("https://", "http://", "#")):
            continue
        path = (file.parent / target.split("#")[0]).resolve()
        if root not in path.parents or not path.is_file():
            errors.append(f"broken link in {name}: {target}")
with open("docs/measurements.csv", encoding="utf-8-sig", newline="") as stream:
    fields = next(csv.reader(stream))
    for key in ("测点", "窄带衰减_dB", "宽带衰减_dB", "有效性", "无效原因"):
        if fields.count(key) != 1:
            errors.append(f"missing or duplicate field: {key}")
files = subprocess.check_output(["git", "ls-files", "-z"]).decode().split("\0")
for name in filter(None, files):
    path = Path(name.lower())
    if (path.suffix in {".wav", ".flac", ".pcm", ".m4a", ".mp3", ".ogg", ".aac", ".raw", ".pem", ".key"}
            or path.name == ".env" or path.name.startswith(".env.")
            or {"captures", "recordings", "private", ".local"} & set(path.parts)):
        errors.append(f"private file in public repository: {name}")
if errors:
    sys.exit("\n".join(errors))
print("Repository checks passed. Hardware and acoustic performance are outside this check.")
