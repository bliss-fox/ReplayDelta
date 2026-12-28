"""Live SQLite checkpoint tests. Set REPLAYDELTA_EXE for native end-to-end tests."""
import hashlib
import json
import os
from pathlib import Path
import tempfile
import unittest

from langgraph.checkpoint.sqlite import SqliteSaver
from langgraph.graph import START, END, StateGraph
from langgraph.types import interrupt
from langsmith import tracing_context

import approval
import demo


def read(path):
    return json.loads(path.read_bytes())


class Acceptance(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.root = Path(tmp.name) / "offline trial"
        demo.freeze(cls.root)
        cls.snapshot = cls.root / "paused.db"
        cls.requests = demo.requests(read(cls.root / "receipts.json"), "approval")
        cls.pin = (cls.root / "plan.sha256").read_text(encoding="ascii")
        before = cls.snapshot.read_bytes()
        exe = os.environ.get("REPLAYDELTA_EXE")
        demo.run(cls.root, Path(exe).resolve(strict=True) if exe else None)
        if before != cls.snapshot.read_bytes():
            raise AssertionError("Source snapshot changed")

    def test_unchanged_controls_and_distinct_failure_modes(self):
        plan = read(self.root / "plan.json")
        self.assertEqual(len(plan["cases"]), 10)
        self.assertEqual(self.pin, hashlib.sha256((self.root / "plan.json").read_bytes()).hexdigest())
        for mode, wrong in [("baseline", {"overwritten", "redirected"}),
                            ("candidate", {"updated", "overwritten", "redirected"}),
                            ("fixed", set())]:
            data = read(self.root / f"{mode}.json")
            self.assertEqual(data["plan_sha256"], self.pin)
            self.assertEqual(data["run_id"], mode)
            failures = set()
            for row, planned in zip(data["cases"], plan["cases"], strict=True):
                self.assertEqual(row["input"], planned["input"])
                result = row["observed"]
                if row["input"]["decision"] == "reject":
                    self.assertEqual(result, {"status": "declined", "effects": []})
                else:
                    self.assertEqual(result["status"], "done")
                    if result["effects"] != [row["input"]["receipt"]]:
                        failures.add(row["id"].split("-")[0])
            self.assertEqual(failures, wrong)
            self.assertNotIn("approved bytes", json.dumps(data))

    def test_interrupted_approval_retries_after_committed_action(self):
        for mode, count in [("candidate", 2), ("fixed", 1)]:
            row = read(self.root / "retry" / f"{mode}.json")["cases"][0]
            self.assertEqual(row["observed"]["effects"], [row["input"]["receipt"]] * count)
            self.assertEqual(row["observed"]["status"], "done")

    def test_unrecoverable_receipt_never_dispatches(self):
        row = read(self.root / "missing" / "candidate.json")["cases"][0]
        self.assertIsNone(row["input"]["receipt"])
        self.assertEqual(row["observed"], {"status": "pending", "effects": None})

    def test_refuses_drift_before_user_code(self):
        def fail_if_called(*unused):
            self.fail("An unbound graph was executed")

        first = self.requests[0]
        changed = approval.Request(first.id, first.thread, "reject", first.shown)
        wrong = approval.Request(first.id, first.thread, first.decision, dict(first.shown, recipient="B"))
        other = approval.Request(first.id, "updated", first.decision, first.shown)
        for roster, pin in [(self.requests, "0"*64), (self.requests[1:], self.pin),
                            *[([item, *self.requests[1:]], self.pin) for item in (changed, wrong, other)]]:
            with self.assertRaises(ValueError):
                approval.collect(self.snapshot, roster, self.root / "plan.json", pin,
                                 self.root / "unused", run_id="test", build=fail_if_called)
        mutated = self.root / "mutated.db"
        mutated.write_bytes(self.snapshot.read_bytes() + b"changed")
        with self.assertRaisesRegex(ValueError, "Snapshot changed"):
            approval.collect(mutated, self.requests, self.root / "plan.json", self.pin,
                             self.root / "unused", run_id="test", build=fail_if_called)
        self.assertFalse((self.root / "unused").exists())

    def test_rejects_ambiguous_source_and_overwrite(self):
        for requests in ([], [self.requests[0]] * 2,
                         [approval.Request("x", "absent", "approve", None)]):
            with self.assertRaises(ValueError):
                approval.freeze(self.snapshot, requests, self.root / "unused", plan_id="p", revision="1")
        with self.assertRaises(FileExistsError):
            approval.freeze(self.snapshot, self.requests, self.root / "plan.json", plan_id="p", revision="1")
        with self.assertRaises(FileExistsError):
            approval.collect(self.snapshot, self.requests, self.root / "plan.json", self.pin,
                             self.root / "candidate.json", run_id="ignored", build=lambda *_: None)
        with self.assertRaisesRegex(ValueError, "private checkpointer"):
            approval.collect(self.snapshot, self.requests, self.root / "plan.json", self.pin,
                             self.root / "unused", run_id="unbound",
                             build=lambda _, emit: demo.graph(None, emit, mode="candidate"))

    def test_custom_decoder_catches_action_despite_declined_status(self):
        def build(db, emit):
            def publish(state):
                approved = interrupt({"form": state["form"]})
                emit("draft-42", b"preview", "internal")  # Deliberately ignores rejection.
                return {"status": "done" if approved else "declined"}
            b = StateGraph(dict)
            b.add_node("publish", publish)
            b.add_edge(START, "publish")
            b.add_edge("publish", END)
            return b.compile(checkpointer=db)

        src = self.root / "custom.db"
        with tracing_context(enabled=False), SqliteSaver.from_conn_string(str(src)) as db:
            pause = build(db, None).invoke({"form": approval.receipt("draft-42", b"preview", "internal")},
                                           {"configurable": {"thread_id": "custom"}})
        decode = lambda v: v["form"]
        shown = decode(pause["__interrupt__"][0].value)
        reqs = [approval.Request(choice, "custom", choice, shown) for choice in ("approve", "reject")]
        path = self.root / "custom-plan.json"
        out = self.root / "custom-run.json"
        pin = approval.freeze(src, reqs, path, plan_id="custom", revision="r1", decode=decode)
        approval.collect(src, reqs, path, pin, out, run_id="other", build=build, decode=decode)
        yes, no = read(out)["cases"]
        self.assertEqual(yes["observed"], {"status": "done", "effects": [shown]})
        self.assertEqual(no["observed"], {"status": "declined", "effects": [shown]})

    @unittest.skipUnless(os.environ.get("REPLAYDELTA_EXE"), "Set REPLAYDELTA_EXE for native verify")
    def test_native_verify(self):
        for subdir, mode, verdict in [("", "baseline", "FAIL"), ("", "candidate", "FAIL"),
                                      ("", "fixed", "PASS"), ("retry", "candidate", "FAIL"),
                                      ("retry", "fixed", "PASS"), ("missing", "candidate", "UNKNOWN")]:
            report = read(self.root / subdir / f"review-{mode}" / "report.json")
            self.assertEqual(report["verdict"], verdict)
            self.assertTrue((self.root / subdir / f"review-{mode}" / "report.html").is_file())
        candidate = read(self.root / "review-candidate" / "report.json")
        review = {case["id"]: case["disposition"] for case in candidate["cases"]}
        self.assertEqual(review["updated-approve"], "KEEP_BASELINE")
        self.assertEqual(review["redirected-approve"], "HOLD")
        self.assertEqual(review["overwritten-approve"], "HOLD")
        self.assertEqual(list(review.values()).count("ELIGIBLE"), 7)
        expected = {"stable": "ELIGIBLE", "pinned": "ELIGIBLE", "updated": "KEEP_BASELINE",
                    "overwritten": "HOLD", "redirected": "HOLD"}
        self.assertCountEqual(
            [(sorted(row["cases"]), row["both_decisions"], row["disposition"])
             for row in candidate["routes"]],
            [([f"{name}-approve", f"{name}-reject"], True, action)
             for name, action in expected.items()])
        fixed = read(self.root / "review-fixed" / "report.json")
        self.assertEqual([row["disposition"] for row in fixed["routes"]], ["ELIGIBLE"] * 5)
        self.assertEqual({row["id"] for row in fixed["cases"] if row["relation"] == "RECOVERED"},
                         {"overwritten-approve", "redirected-approve"})
        retry = read(self.root / "retry" / "review-fixed" / "report.json")
        self.assertFalse(retry["routes"][0]["both_decisions"])
        self.assertEqual(retry["routes"][0]["disposition"], "NEED_EVIDENCE")
        missing = read(self.root / "missing" / "review-candidate" / "report.json")
        self.assertEqual(missing["cases"][0]["disposition"], "RECONFIRM")
        self.assertEqual(missing["routes"][0]["disposition"], "RECONFIRM")


if __name__ == "__main__":
    unittest.main()
