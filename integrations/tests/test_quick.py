"""Exercise the portable entry point, including proof refusal and ordinary verdicts."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

from pack import pack
from rdflow import Gate, receipt

RD = os.environ.get("REPLAYDELTA_EXE")
ADAPTER = '''from rdflow import Gate
gate = Gate("inbox")
gate.expect("first", {"id": 1}, count=1, accepted=True)
gate.expect("other", {"id": 2}, count=1, accepted=True)
gate.challenge("first", "count")

def observe(key, request, fault):
    duplicate = key == "first" and fault
    return {"id": request["id"]}, {"count": 2 if duplicate else 1, "accepted": True}
'''


class Requirements(unittest.TestCase):
    def test_invalid_requirements(self):
        g = Gate("one")
        for values in ({}, {"field": None}):
            with self.assertRaises(ValueError):
                g.expect("x", {}, **values)
        g.expect("first", {}, ok=True)
        with self.assertRaisesRegex(ValueError, "separate gates"):
            g.approval("a", "p", receipt("v", b"body", "to"))
        with self.assertRaisesRegex(ValueError, "other case"):
            g.freeze("unused", challenge=True)
        g.challenge("first", "not-observed")
        with self.assertRaises(ValueError):
            g.challenge("first", "ok")
        g.expect("second", {}, ok=True)
        with self.assertRaisesRegex(ValueError, "Unknown challenge check"):
            g.freeze("unused", challenge=True)

    def test_reject_has_no_delivery_fields(self):
        g = Gate("test")
        g.approval("job", "pause", receipt("v", b"draft", "to"))
        g.challenge("job-reject", "recipient")
        with self.assertRaisesRegex(ValueError, "Unknown challenge check"):
            g.freeze("unused", challenge=True)


@unittest.skipUnless(RD, "Set REPLAYDELTA_EXE for workflow smoke tests")
class QuickEntry(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.kit = self.root / "kit 试用" / "rdflow.pyz"
        pack(self.kit)
        target = self.kit.with_name("replaydelta.exe" if os.name == "nt" else "replaydelta")
        shutil.copy2(RD, target)
        self.adapter = self.root / "accept.py"

    def write(self, source):
        self.adapter.write_text(source, encoding="utf-8")

    def invoke(self, rc, *args):
        env = os.environ.copy()
        env.pop("REPLAYDELTA_EXE", None)
        result = subprocess.run([sys.executable, "-I", "-S", "-B", "-X", "utf8", self.kit, *args],
                                env=env, cwd=self.root, capture_output=True, timeout=45)
        log = (result.stdout + result.stderr).decode("utf-8", errors="replace")
        self.assertEqual(result.returncode, rc, log)
        self.assertNotIn("Traceback", log)
        return log

    def test_unedited_examples_are_practice_only(self):
        for flag, name in (([], "generic"), (["--approval"], "approval")):
            self.invoke(0, "start", *flag)
            self.invoke(2, "start")
            self.assertIn("--demo", self.invoke(2, "test"))
            demo = self.invoke(0, "test", "--demo", "--out", name)
            self.assertIn("DEMO", demo)
            self.assertFalse((self.root / name / "proof.json").exists())
            self.adapter.unlink()

    def test_verified_and_pinned_repair(self):
        self.write(ADAPTER)
        self.assertIn("VERIFIED", self.invoke(0, "test", "--out", "proof"))
        root = self.root / "proof"
        proof = json.loads((root / "proof.json").read_bytes())
        self.assertEqual(proof["offline_rechecks"], 2)
        self.assertEqual(proof["challenge"], {"case": "first", "check": "count"})
        for stage, code in (("fault", 11), ("fixed", 0)):
            report = json.loads((root / stage / "report.json").read_bytes())
            self.assertEqual(report["exit_code"], code)
            self.assertEqual(report["plan"]["sha256"], proof["plan_sha256"])
        self.invoke(0, "run", "--out", "production", "--bundle", "--plan-sha256", proof["plan_sha256"])
        self.assertTrue((self.root / "production/review/bundle").is_dir())
        self.assertFalse((self.root / "production/proof.json").exists())

    def test_sibling_import_and_no_leaked_arguments(self):
        folder = self.root / "local project"
        folder.mkdir()
        (folder / "helper.py").write_text("import sys\nassert len(sys.argv) == 1\n", encoding="utf-8")
        f = folder / "probe.py"
        f.write_text("import helper\n" + ADAPTER, encoding="utf-8")
        self.invoke(0, "test", f)

    def test_early_rejections_do_not_execute_callback(self):
        self.write("raise RuntimeError('imported')\n")
        self.assertIn("fresh --out", self.invoke(2, "run", "--out", "."))
        self.write(ADAPTER.replace("    duplicate =", "    raise AssertionError()\n    duplicate ="))
        self.assertIn("receiver pin", self.invoke(2, "test", "--plan-sha256", "0" * 64))

    def test_application_exit_zero_is_an_error(self):
        for script in ("raise SystemExit(0)", ADAPTER.replace("    duplicate =", "    raise SystemExit(0)\n    duplicate =")):
            self.write(script)
            self.invoke(2, "test")
        self.assertFalse(list(self.root.rglob("proof.json")))

    def test_single_mode_preserves_fail_unknown_changed(self):
        for edit, code in [('{"count": 9, "accepted": True}', 11), ('{"accepted": True}', 12),
                           ('{"count": 1, "accepted": True}', 0)]:
            self.write(ADAPTER.split('{"count":')[0] + edit)
            self.invoke(code, "run")
        self.write(ADAPTER.replace('request["id"]', '42'))
        self.assertIn("CHANGED", self.invoke(12, "run"))

    def test_absent_wrong_extra_and_unrepaired_faults_issue_no_proof(self):
        for script in (
            ADAPTER.replace("and fault", "and False"),
            ADAPTER.replace('key == "first" and fault', "fault"),
            ADAPTER.replace("and fault", "and True"),
            ADAPTER.replace("2 if duplicate else 1", "None if duplicate else 1"),
            ADAPTER.replace('gate.challenge("first", "count")', 'gate.challenge("first", "accepted")'),
            ADAPTER.replace('"accepted": True', '"accepted": not duplicate'),
        ):
            self.write(script)
            self.invoke(2, "test")
        self.assertFalse(list(self.root.rglob("proof.json")))

    def test_adapter_rewriting_first_run_is_rejected(self):
        self.write(ADAPTER.replace("    duplicate =", """    if not fault:
        from pathlib import Path
        Path("trial/fault.json").write_text("{}")
    duplicate ="""))
        self.assertIn("changed", self.invoke(2, "test", "--out", "trial"))
        self.assertFalse((self.root / "trial/proof.json").exists())
