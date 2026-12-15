"""Run release gates on synthetic data, with one fault per case."""
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "build"))
from verify_payload import check_archive, check_tree


class PackageTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / "dist"
        self.archive = Path(tmp.name) / "package.zip"
        for name, text in {
            "PAYLOAD-VERSION": "0.4.0", "WHATSNEW.txt": "v0.4.0",
            "RELEASE-NOTES.md": "# XC2 v0.4.0",
            "README.txt": "Release 0.4.0\nXC2-package-dist-0.4.0.zip\nxc2-launcher-0.4.0-src.zip",
            "tools/report.py": "report", "tools/pbr/workbench_server.py": "workbench",
            "engine/xc2_setup.py": "setup",
            "xc2-launcher.exe": "launcher", "runtime/xc2_rt.dll": "runtime",
        }.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
        check_tree(self.root, "0.4.0")

    def test_mismatches(self):
        for name, value in [("PAYLOAD-VERSION", "0.0.1"), ("PAYLOAD-VERSION", "0.4.01"),
                            ("RELEASE-NOTES.md", "v0.4.01"), ("README.txt", "Release 0.4.0")]:
            path = self.root / name
            original = path.read_bytes()
            path.write_text(value)
            with self.assertRaisesRegex(ValueError, name):
                check_tree(self.root, "0.4.0")
            path.write_bytes(original)

    def test_missing_tool(self):
        (self.root / "tools/report.py").unlink()
        with self.assertRaisesRegex(ValueError, "report.py"):
            check_tree(self.root, "0.4.0")

    def test_bytecode(self):
        (self.root / "tools/test.pyc").touch()
        with self.assertRaisesRegex(ValueError, "pyc"):
            check_tree(self.root, "0.4.0")

    def test_final_zip(self):
        with zipfile.ZipFile(self.archive, "w") as z:
            for path in self.root.rglob("*"):
                z.write(path, path.relative_to(self.root))
        check_archive(self.root, self.archive)
        (self.root / "tools/report.py").write_text("change")
        with self.assertRaisesRegex(ValueError, "ZIP mismatch"):
            check_archive(self.root, self.archive)
