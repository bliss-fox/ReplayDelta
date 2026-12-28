"""Freeze pending approvals, then exercise candidate builds in an offline process."""
import argparse
from functools import partial
import json
import multiprocessing
import os
from pathlib import Path
import subprocess
from typing import TypedDict

import approval
from langgraph.checkpoint.sqlite import SqliteSaver
from langgraph.graph import END, START, StateGraph
from langgraph.types import interrupt
from langsmith import tracing_context


class Ticket(TypedDict, total=False):
    key: str
    revision: str
    pinned: list
    approved: bool
    status: str


# Separate the original archive from the mutable catalog visible after the upgrade.
SCENARIOS = ("stable", "updated", "overwritten", "redirected", "pinned")
ARCHIVE = {name: ("R17", f"approved bytes for {name}".encode(), "team-A") for name in SCENARIOS}
CATALOG = {(name, item[0]): item for name, item in ARCHIVE.items()}
CATALOG["overwritten", "R17"] = ("R17", b"changed bytes", "team-A")
CATALOG["redirected", "R17"] = ("R17", ARCHIVE["redirected"][1], "team-B")
LATEST = {name: item[0] for name, item in ARCHIVE.items()}
for name in ("updated", "pinned"):
    CATALOG[name, "R18"] = ("R18", b"new bytes", "team-A")
    LATEST[name] = "R18"


def graph(db, emit, *, mode, stop=False):
    def review(state):
        return {"approved": interrupt(approval.receipt(*ARCHIVE[state["key"]]))}

    def issue(state):
        if not state["approved"]:
            return {"status": "declined"}
        key = state["key"]
        if state.get("pinned"):
            payload = state["pinned"]
        elif mode == "fixed":
            payload = ARCHIVE[key]
        else:
            revision = state["revision"] if mode == "baseline" else LATEST[key]
            payload = CATALOG[key, revision]
        emit(*payload, dedup_key=key if mode == "fixed" else None)
        if stop:
            os._exit(73)  # Isolated child only. Local sink committed, graph not committed.
        return {"status": "done"}

    builder = StateGraph(Ticket)
    builder.add_node("review", review)
    builder.add_node("issue", issue)
    builder.add_edge(START, "review")
    builder.add_edge("review", "issue")
    builder.add_edge("issue", END)
    return builder.compile(checkpointer=db)


def requests(receipts, kind):
    if kind == "retry":
        return [approval.Request("retry", "stable", "approve", receipts["stable"])]
    if kind == "missing":
        return [approval.Request("missing", "stable", "approve", None)]
    return [approval.Request(f"{name}-{decision}", name, decision, receipts[name])
            for name in SCENARIOS for decision in ("approve", "reject")]


def freeze(root):
    root.mkdir(parents=True, exist_ok=False)
    snapshot = root / "paused.db"
    receipts = {}

    def no_action(*_, **__):
        raise RuntimeError("Unexpected action before approval")

    with tracing_context(enabled=False), SqliteSaver.from_conn_string(str(snapshot)) as db:
        old = graph(db, no_action, mode="baseline")
        for name in SCENARIOS:
            cfg = {"configurable": {"thread_id": name}}
            initial = {"key": name, "revision": ARCHIVE[name][0]}
            if name == "pinned":
                initial["pinned"] = list(ARCHIVE[name])
            response = old.invoke(initial, cfg, durability="sync")
            receipts[name] = response["__interrupt__"][0].value
    (root / "receipts.json").write_text(json.dumps(receipts, indent=2), encoding="utf8")
    for kind in ("approval", "retry", "missing"):
        d = root if kind == "approval" else root / kind
        d.mkdir(exist_ok=True)
        pin = approval.freeze(snapshot, requests(receipts, kind), d / "plan.json",
                              plan_id=f"publish-{kind}", revision="1")
        (d / "plan.sha256").write_text(pin, encoding="ascii")
        print(f"{kind} plan SHA-256 {pin}")


def crash_and_resume(scratch, req, build):
    process = multiprocessing.get_context("spawn").Process(
        target=approval.resume, args=(scratch, req, partial(build, stop=True)))
    process.start()
    process.join(60)
    if process.is_alive():
        process.kill()
        process.join()
        raise TimeoutError("Test worker failed to stop")
    if process.exitcode != 73:
        raise RuntimeError(f"Unexpected child exit {process.exitcode}")
    return approval.resume(scratch, req, build, retry=True)


def run(root, rd=None):
    receipts = json.loads((root / "receipts.json").read_text(encoding="utf8"))
    for kind, builds in [("approval", {"baseline": 11, "candidate": 11, "fixed": 0}),
                         ("retry", {"candidate": 11, "fixed": 0}),
                         ("missing", {"candidate": 12})]:
        d = root if kind == "approval" else root / kind
        pin = (d / "plan.sha256").read_text(encoding="ascii")
        for mode, expected in builds.items():
            path = d / f"{mode}.json"
            approval.collect(root / "paused.db", requests(receipts, kind), d / "plan.json",
                             pin, path, run_id=mode, build=partial(graph, mode=mode),
                             execute=crash_and_resume if kind == "retry" else approval.resume)
            if rd is None:
                print(f"Wrote {path}")
                continue
            cmd = [rd, "verify", "--plan", d / "plan.json", "--plan-sha256", pin,
                   "--candidate", path, "--out-dir", d / ("review-" + mode)]
            if mode != "baseline" and "baseline" in builds:
                cmd.extend(["--baseline", d / "baseline.json"])
            result = subprocess.run(cmd, timeout=60)
            if result.returncode != expected:
                raise RuntimeError(f"{kind}/{mode}: exit {result.returncode}, expected {expected}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    stages = parser.add_subparsers(dest="stage", required=True)
    stages.add_parser("freeze").add_argument("directory", type=Path)
    trial = stages.add_parser("run")
    trial.add_argument("directory", type=Path)
    trial.add_argument("--rd", type=Path, help="Also run the native verifier on every build")
    args = parser.parse_args()
    if args.stage == "freeze":
        freeze(args.directory)
    else:
        run(args.directory, args.rd.resolve(strict=True) if args.rd else None)
