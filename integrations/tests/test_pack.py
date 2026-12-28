"""Exercise the portable collector from a directory outside the checkout."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from zipfile import ZipFile

INTEGRATIONS = Path(__file__).resolve().parents[1]


class PortableCollector(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.archive = self.root / "portable kit" / "rdflow.pyz"

    def build(self, folder=INTEGRATIONS):
        subprocess.run([sys.executable, "-I", "-S", "-B", folder / "pack.py", self.archive],
                       cwd=self.root, check=True, timeout=30)

    def test_standalone_cli_and_application_import(self):
        self.build()
        help_text = subprocess.check_output([sys.executable, "-I", "-S", "-B", self.archive, "--help"],
                                            cwd=self.root, timeout=30)
        self.assertIn(b"--help", help_text)
        subprocess.run([sys.executable, "-I", "-S", "-B", self.archive, "start"],
                       cwd=self.root, check=True, capture_output=True, timeout=30)
        self.assertIn("from rdflow import Gate", (self.root / "accept.py").read_text(encoding="utf-8"))
        code = ("import rdflow, sys; from rdflow import Review; "
                "assert rdflow.__spec__.loader.archive == sys.argv[1]; "
                "assert Review.__module__ == 'rdflow.review'")
        subprocess.run([sys.executable, "-S", "-B", "-c", code, self.archive],
                       cwd=self.root, env=dict(os.environ, PYTHONPATH=str(self.archive)),
                       check=True, timeout=30)

    def test_rebuild_tracks_nested_sources_and_ignores_metadata(self):
        self.build()
        original = self.archive.read_bytes()
        shutil.copyfile(INTEGRATIONS / "pack.py", self.root / "pack.py")
        package = self.root / "rdflow"
        shutil.copytree(INTEGRATIONS / "rdflow", package, copy_function=shutil.copyfile,
                        ignore=shutil.ignore_patterns("__pycache__"))
        for name in ("tests/fixture.py", "test_dummy.py", "__pycache__/unused.py", "notes.txt"):
            path = package / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(b"unused")
        self.build(self.root)
        self.assertEqual(original, self.archive.read_bytes())
        (package / "nested").mkdir()
        (package / "nested" / "extra.py").write_bytes(b"value = 42\n")
        self.build(self.root)
        with ZipFile(self.archive) as archive:
            self.assertEqual(b"value = 42\n", archive.read("rdflow/nested/extra.py"))
            for name in archive.namelist():
                self.assertTrue(name == "__main__.py" or name.startswith("rdflow/"))
                self.assertTrue(name.endswith(".py"))
                self.assertNotIn("\\", name)
