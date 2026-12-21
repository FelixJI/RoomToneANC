"""Exercise the repository guard in disposable Git indexes with synthetic data."""
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

CHECKER = Path(__file__).resolve().with_name("check_repository.py")
FIELDS = "测点,窄带衰减_dB,宽带衰减_dB,有效性,无效原因"


class RepositoryChecks(unittest.TestCase):
    def setUp(self):
        workspace = TemporaryDirectory()
        self.addCleanup(workspace.cleanup)
        self.root = Path(workspace.name)
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.env["GIT_CONFIG_NOSYSTEM"] = "1"
        self.env["GIT_CONFIG_GLOBAL"] = os.devnull
        self.git("init", "--quiet")
        self.write("README.md", "# Demo\n[Guide](docs/requirements.md)\n")
        self.write("AGENTS.md", "# Rules\n")
        self.write("docs/requirements.md", "# Requirements\n[Plan](implementation.md)\n")
        self.write("docs/implementation.md", "# Plan\n")
        self.write("docs/measurements.csv", FIELDS + "\n")

    def git(self, *args):
        subprocess.run(["git", *args], cwd=self.root, env=self.env, check=True)

    def write(self, name, content):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")

    def check(self, expected_error=None):
        self.git("add", "-f", "--", ".")
        result = subprocess.run(
            [sys.executable, str(CHECKER)], cwd=self.root, env=self.env,
            capture_output=True, text=True, encoding="utf-8",
        )
        if expected_error is None:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(expected_error, result.stderr)

    def test_valid_documents_and_bom(self):
        self.write("docs/measurements.csv", "\ufeff" + FIELDS + "\n")
        self.check()

    def test_missing_link_target(self):
        self.write("README.md", "# Demo\n[Missing](missing.md)\n")
        self.check("broken link in README.md: missing.md")

    def test_missing_column(self):
        self.write("docs/measurements.csv", FIELDS.rsplit(",", 1)[0] + "\n")
        self.check("missing or duplicate field: 无效原因")

    def test_duplicate_column(self):
        self.write("docs/measurements.csv", FIELDS + ",测点\n")
        self.check("missing or duplicate field: 测点")

    def test_prohibited_tracked_file(self):
        for path in ("sample.WAV", ".env.local", "recordings/note.txt", "test.key"):
            with self.subTest(path=path):
                self.write(path, "synthetic placeholder\n")
                self.check("private file in public repository: " + path)
                (self.root / path).unlink()


if __name__ == "__main__":
    unittest.main()
