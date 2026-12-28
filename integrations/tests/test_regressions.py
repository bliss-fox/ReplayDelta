"""Collection must not turn missing, stale or mutated facts into a passing result."""
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile
import unittest

from rdflow import Review, approval_cases, collect, equal_checks, project, receipt, run_stages, select


RD = os.environ.get("REPLAYDELTA_EXE")


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.mapping = dict(schema_version="rd.mapping.v1", id="/id", input="/input")

    def write(self, name, doc):
        path = self.root / name
        path.write_text(json.dumps(doc), encoding="utf-8")
        return path

    def freeze(self, cases, profile="generic"):
        return Review.freeze(self.root / "plan.json", plan_id="plan", revision="r1",
                             profile=profile, cases=cases)

    def evidence(self, review, path, verdict):
        if RD:
            report = review.verify(RD, path, path.with_suffix(".report"))
            self.assertEqual(verdict, report["verdict"])
        return json.loads(path.read_bytes())["cases"]

    def test_missing_projection_is_not_an_explicit_null(self):
        review = self.freeze([dict(id="a", input={}, checks=equal_checks(errors=[None]))])
        fields = {"errors": "/results/*/error"}
        self.mapping["observed"] = fields
        record = dict(id="a", input={}, results=[{"error_code": "failed"}])
        with self.assertRaises(KeyError):
            select(record, fields["errors"])
        self.assertNotIn("errors", project(record, fields))
        for verdict, result in (("UNKNOWN", {"error_code": "failed"}), ("PASS", {"error": None})):
            with self.subTest(verdict=verdict):
                record["results"] = [result]
                source = self.write("source.json", dict(plan_sha256=review.pin, run_id="run",
                                                        complete=True, records=[record]))
                path = collect(review, self.mapping, source, self.root / (verdict + ".json"))
                row, = self.evidence(review, path, verdict)
                self.assertEqual({"errors": [None]} if verdict == "PASS" else {}, row["observed"])

    def test_freeze_copies_each_yielded_input(self):
        def cases():
            context = {}
            for key in "ab":
                context["key"] = key
                yield dict(id=key, input=context, checks=equal_checks(ok=True))
        review = self.freeze(cases())
        self.assertEqual(["a", "b"], [case["input"]["key"] for case in review.cases])

    def test_capture_and_record_snapshot_reused_objects(self):
        review = self.freeze([dict(id=k, input={}, checks=equal_checks(ok=True)) for k in "ab"])
        shared = {}

        def observe(case):
            shared["ok"] = case["id"] == "b"
            return {}, shared

        def rows():
            for case in review.cases:
                actual, observed = observe(case)
                yield dict(id=case["id"], input=actual, observed=observed)

        capture = review.capture(self.root / "capture.json", "c", observe, repeats=2)
        record = review.record(self.root / "record.json", "r", rows())
        for path in (capture, record):
            with self.subTest(path=path.name):
                items = self.evidence(review, path, "FAIL")
                self.assertEqual([False, True], [row["observed"]["ok"] for row in items])

    @unittest.skipUnless(RD, "Set REPLAYDELTA_EXE for native verification")
    def test_candidate_cannot_be_its_own_baseline(self):
        review = self.freeze([dict(id="a", input={}, checks=equal_checks(ok=True))])
        path = review.capture(self.root / "run.json", "run", lambda case: ({}, {"ok": True}))
        with self.assertRaises(ValueError):
            review.verify(RD, path, self.root / "report", baseline=path)

    def approval(self):
        self.shown = receipt("r1", b"delivery", "recipient")
        cases = approval_cases("x", "checkpoint", self.shown)
        review = self.freeze(cases, "approval")
        self.mapping.update(observed={"status": "/status"}, receipts={"kind": "sqlite"})
        records = [dict(id=c["id"], input=c["input"], status=status)
                   for c, status in zip(cases, ("done", "declined"))]
        return review, dict(plan_sha256=review.pin, complete=True, run_id="001", records=records)

    def test_sqlite_scope_is_exact_text_even_with_column_coercion(self):
        review, raw = self.approval()
        for name, column, pin, run, requested in (
                ("exact", "TEXT", review.pin, "001", "001"),
                ("integer", "INTEGER", review.pin, 1, "001"),
                ("digest", "TEXT", review.pin.upper(), "001", "001"),
                ("casefold", "TEXT COLLATE NOCASE", review.pin, "RUN", "run")):
            with self.subTest(name=name):
                source = self.write("source.json", dict(raw, run_id=requested))
                db_path = self.root / (name + ".db")
                scope = f"plan_sha256 TEXT COLLATE NOCASE, run_id {column}, case_id TEXT"
                with closing(sqlite3.connect(db_path)) as db, db:
                    db.execute(f"CREATE TABLE rd_coverage({scope}, complete INTEGER)")
                    db.execute(f"CREATE TABLE rd_effects({scope}, revision, recipient, content_sha256)")
                    for case in raw["records"]:
                        db.execute("INSERT INTO rd_coverage VALUES (?,?,?,1)", (pin, run, case["id"]))
                    db.execute("INSERT INTO rd_effects VALUES (?,?,?,?,?,?)",
                               (pin, run, "x-approve", "r1", "recipient", self.shown["content_sha256"]))
                path = collect(review, self.mapping, source, self.root / (name + ".json"), receipts=db_path)
                exact = name == "exact"
                rows = self.evidence(review, path, "PASS" if exact else "UNKNOWN")
                effects = [row["observed"]["effects"] for row in rows]
                self.assertEqual([[self.shown], []] if exact else [None, None], effects)

    def test_receiver_must_be_separate_and_have_complete_fields(self):
        review, raw = self.approval()
        event = dict(self.shown, committed=True)
        self.mapping["receipts"] = dict(kind="http", fields={key: "/" + key for key in event})
        log = dict(kind="http", cases=[dict(id="x-approve", complete=True, events=[event]),
                                      dict(id="x-reject", complete=True, events=[])])
        combined = self.write("combined.json", dict(raw, **log))
        with self.assertRaises(ValueError):
            collect(review, self.mapping, combined, self.root / "same.json", receipts=combined)
        source = self.write("source.json", raw)
        log.update(plan_sha256=review.pin, complete=True, run_id=raw["run_id"])
        for key in (None, "recipient", "committed"):
            with self.subTest(omitted=key):
                log["cases"][0]["events"] = [{k: v for k, v in event.items() if k != key}]
                path = collect(review, self.mapping, source, self.root / f"{key}.json",
                               receipts=self.write("receiver.json", log))
                rows = self.evidence(review, path, "UNKNOWN" if key else "PASS")
                self.assertEqual(None if key else [self.shown], rows[0]["observed"]["effects"])


class TrialTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.script = self.root / "driver.py"
        self.script.write_text("""
from pathlib import Path
import sys
stage, root = sys.argv[1], Path(sys.argv[2])
if stage == "freeze":
    (root / "plan.json").write_text("{}")
elif stage == "old":
    (root / "baseline.json").write_text('{"ok":false}')
elif stage == "new":
    (root / "candidate.json").write_text('{"ok":true}')
    if root.name == "rewrite":
        (root / "baseline.json").write_text('{"ok":true}')
    if root.name == "redirect":
        (root / "upstream.path").write_text("another source")
    if root.name == "dirty":
        source = Path((root / "upstream.path").read_text(encoding="utf-8"))
        (source / "modified.py").write_text("changed = True")
""", encoding="utf-8")

    def test_candidate_cannot_rewrite_baseline(self):
        pins, _ = run_stages(self.script, self.root / "clean", sources={})
        self.assertIn("baseline.json", pins)
        with self.assertRaisesRegex(ValueError, "artifacts changed"):
            run_stages(self.script, self.root / "rewrite", sources={})

    def test_source_alias_and_checkout_are_both_pinned(self):
        source = self.root / "source"
        source.mkdir()
        subprocess.run(["git", "init", "-q"], cwd=source, check=True)
        subprocess.run(["git", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
                        "commit", "--no-gpg-sign", "--allow-empty", "-qm", "Fixture"],
                       cwd=source, check=True)
        pin = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=source, text=True).strip()
        sources = {"upstream": (source, pin)}
        with self.assertRaisesRegex(ValueError, "alias changed"):
            run_stages(self.script, self.root / "redirect", sources=sources)
        with self.assertRaisesRegex(ValueError, "clean pinned source"):
            run_stages(self.script, self.root / "dirty", sources=sources)
