"""Run from integrations, optionally setting REPLAYDELTA_EXE for native gate checks."""
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

from rdflow import (FileSnapshot, Inbox, Review, approval_cases, collect, digest,
                    equal_checks, expect_commit, project, receipt, select, status)
from rdflow.review import read_json

EXAMPLE = Path(__file__).resolve().parents[2] / "cases" / "workflow_capture"
PIN = "242c129937f49dbf9b55e34e9ef6d3fa3757acd173ae8a49077bc5ab93056b22"
EXE = os.environ.get("REPLAYDELTA_EXE")


class CollectorTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.out = self.root / "out.json"
        self.review = Review.load(EXAMPLE / "plan.json", PIN)
        self.mapping = read_json(EXAMPLE / "mapping.json")
        self.source = read_json(EXAMPLE / "source.json")
        self.log = read_json(EXAMPLE / "receipts.json")

    def write(self, name, value):
        path = self.root / name
        path.write_text(json.dumps(value), encoding="utf-8")
        return path

    def capture(self, name="out.json"):
        return collect(self.review, self.mapping, self.write("source.json", self.source),
                       self.root / name, receipts=self.write("log.json", self.log))

    def test_exact_plan_and_exclusive_outputs(self):
        plan = self.root / "p.json"
        cases = approval_cases("a", "pause", receipt("v", b"draft", "ops"), meta="1")
        review = Review.freeze(plan, plan_id="x", revision="v1", profile="approval", cases=cases)
        self.assertEqual(review.cases, cases)
        with self.assertRaises(FileExistsError):
            Review.freeze(plan, plan_id="x", revision="v1", profile="approval", cases=cases)
        plan.write_bytes(plan.read_bytes() + b" ")
        with self.assertRaisesRegex(ValueError, "digest"):
            review.record(self.out, "test", [])
        self.assertFalse(self.out.exists())
        self.capture()
        with self.assertRaises(FileExistsError):
            self.capture()

    def test_repeated_observations_must_agree(self):
        observations = iter([1, 2, 3, 4])
        with self.assertRaisesRegex(ValueError, "differed"):
            self.review.capture(self.out, "r", lambda c: (c["input"], next(observations)), repeats=2)
        self.assertFalse(self.out.exists())

    def test_generic_projection_preserves_order_and_null(self):
        data = {"a/b": [{"~key": 2}, {"~key": None}]}
        self.assertEqual(select(data, "/a~1b/*/~0key"), [2, None])
        self.assertEqual(select(data, "/a~1b/0/~0key"), 2)
        self.assertEqual(project(data, {"bad": "/a~1b/*/typo"}), {})
        self.assertEqual(equal_checks(**{"a/b~": []})[0]["path"], "/a~1b~0")
        for path in ("a", "/a~3"):
            with self.assertRaises(ValueError):
                select(data, path)
        self.assertEqual(status("new_state", {"ready": "done"}), "pending")

    def test_duplicate_keys_and_rounded_numbers_refused(self):
        for raw in ('{"a":1,"a":2}', '1.00000000000000001', 'NaN', '1e9999'):
            self.out.write_text(raw)
            with self.assertRaises(ValueError):
                read_json(self.out)

    def test_cannot_substitute_sender_effects_or_different_run(self):
        self.mapping["observed"]["effects"] = "/reported"
        with self.assertRaises(ValueError):
            self.capture()
        del self.mapping["observed"]["effects"]
        self.log["run_id"] = "wrong"
        with self.assertRaises(ValueError):
            self.capture()
        del self.mapping["receipts"]
        with self.assertRaises(ValueError):
            collect(self.review, self.mapping, EXAMPLE / "source.json", self.out)

    def test_unobserved_is_distinct_from_zero(self):
        self.log["cases"][0]["events"][0]["committed"] = 1
        rows = read_json(self.capture())["cases"]
        self.assertIsNone(rows[0]["observed"]["effects"])
        self.assertEqual(rows[1]["observed"]["effects"], [])

    def test_sqlite_and_tool_match_http(self):
        expected = self.capture().read_bytes()
        self.mapping["receipts"]["kind"] = self.log["kind"] = "tool"
        self.assertEqual(expected, self.capture("tool.json").read_bytes())
        db = self.root / "ledger.sqlite"
        self.mapping["receipts"] = {"kind": "sqlite"}
        with closing(sqlite3.connect(db)) as conn, conn:
            conn.execute("CREATE TABLE rd_coverage(plan_sha256, run_id, case_id, complete)")
            conn.execute("CREATE TABLE rd_effects(plan_sha256, run_id, case_id, revision, recipient, content_sha256)")
            for row in self.log["cases"]:
                key = (PIN, self.log["run_id"], row["id"])
                conn.execute("INSERT INTO rd_coverage VALUES(?,?,?,1)", key)
                for e in row["events"]:
                    conn.execute("INSERT INTO rd_effects VALUES(?,?,?,?,?,?)",
                                 (*key, e["revision"], e["recipient"], e["content_sha256"]))
        before = digest(db.read_bytes())
        actual = collect(self.review, self.mapping, EXAMPLE / "source.json",
                         self.root / "sqlite.json", receipts=db)
        self.assertEqual(expected, actual.read_bytes())
        self.assertEqual(before, digest(db.read_bytes()))
        Path(str(db) + "-wal").touch()
        with self.assertRaises(ValueError):
            collect(self.review, self.mapping, EXAMPLE / "source.json", self.out, receipts=db)

    def test_snapshot_changes_with_unreported_add_and_delete(self):
        a = self.root / "a"
        a.write_bytes(b"a\r\n")
        before = FileSnapshot.take(self.root)
        a.unlink()
        (self.root / "b").write_bytes(b"b\r\n")
        after = FileSnapshot.take(self.root, text=True)
        self.assertEqual(before.changes(after, reported=["a"]),
                         dict(changed=["a", "b"], reported=["a"], unreported=["b"], after={"b": "b\n"}))
        with self.assertRaises(ValueError):
            FileSnapshot.take(self.root, "../*")

    def test_controlled_child_and_durable_key(self):
        db = self.root / "inbox.db"
        script = ("import os,sys; from rdflow import Inbox; "
                  "Inbox(sys.argv[1]).emit('v',b'x','ops',dedup_key='job'); os._exit(73)")
        first = expect_commit([sys.executable, "-B", "-c", script, db], db)
        sink = Inbox(db)
        sink.emit("v", b"x", "ops", dedup_key="job")
        self.assertEqual(first["inbox_after_exit"], sink.effects())
        sink.emit("v", b"x", "ops")
        self.assertEqual(len(sink.effects()), 2)
        with self.assertRaises(ValueError):
            expect_commit([], db)

    @unittest.skipUnless(EXE, "Set REPLAYDELTA_EXE to run native CLI")
    def test_cli_policy_and_bundle(self):
        def check(code, name):
            out = self.root / name
            cmd = [sys.executable, "-B", "-m", "rdflow", "--plan", self.review.path,
                   "--plan-sha256", PIN, "--source", self.write("source.json", self.source),
                   "--mapping", self.write("mapping.json", self.mapping),
                   "--receipts", self.write("log.json", self.log), "--out", self.root / (name + ".json"),
                   "--rd", EXE, "--out-dir", out, "--bundle"]
            result = subprocess.run(cmd, capture_output=True, timeout=30)
            self.assertEqual(result.returncode, code, result.stderr)
            if code == 2:
                self.assertNotIn(b"Traceback", result.stderr)
                return
            report = read_json(out / "report.json")
            self.assertEqual(report["exit_code"], code)
            self.assertTrue((out / "bundle").is_dir())
            return report["routes"][0]

        self.assertEqual(check(0, "pass")["business_id"], "NOTICE-17")
        events = self.log["cases"][0]["events"]
        events.append(events[0])
        self.assertEqual(check(11, "duplicate")["next_step"], "RECONCILE")
        events.pop()
        self.source["records"][0]["request"]["checkpoint"] = "changed"
        self.assertEqual(check(12, "changed")["next_step"], "RECONFIRM")
        self.source = read_json(EXAMPLE / "source.json")
        self.log["cases"].pop()
        self.assertEqual(check(12, "missing")["next_step"], "COLLECT_EVIDENCE")
        self.mapping["statuses"] = []
        check(2, "invalid")
