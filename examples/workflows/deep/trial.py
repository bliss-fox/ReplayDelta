"""Receiver-side acceptance probe for Deep Agents' CRM skill approval example."""
import argparse
import hashlib
import importlib.metadata as md
import json
import os
from pathlib import Path
from functools import partial
import subprocess
import sys
import tempfile
from time import perf_counter

SHA = 'e01fa8682445afd1c7a383612f45fb20a25c6f33'
NAME = "create_customer_request"
CONFIG = {"configurable": {"thread_id": "hitl"}}
parser = argparse.ArgumentParser()
parser.add_argument('upstream', type=Path)
parser.add_argument('rd_root', type=Path)
parser.add_argument('exe', type=Path)
parser.add_argument('dest', type=Path)
args = parser.parse_args()
repo = args.upstream.resolve(strict=True)
rd = args.rd_root.resolve(strict=True)
exe = args.exe.resolve(strict=True)
dest = args.dest.resolve()
for var in list(os.environ):
    if var.endswith(('_API_KEY', '_ACCESS_TOKEN')) or var.startswith(('AWS_', 'LANGSMITH_', 'LANGCHAIN_')):
        os.environ.pop(var)
os.environ.update(LANGSMITH_TRACING="false", LANGCHAIN_TRACING_V2="false", AWS_EC2_METADATA_DISABLED="true")


def block_external(event, _):
    if event in ("socket.connect", "socket.getaddrinfo", "socket.sendto"):
        raise RuntimeError("This trial only permits local files")


sys.addaudithook(block_external)
sys.path[:0] = [str(repo / "libs/deepagents"), str(rd / "integrations/langgraph")]
from langgraph.checkpoint.sqlite import SqliteSaver
from langchain.tools import ToolRuntime
from langchain_core.messages import HumanMessage
from langchain_core.tools import tool
from langsmith import tracing_context
from tests.unit_tests.middleware.test_skill_tools import _model
from tests.unit_tests.middleware.skill_tools_support import (
    ai, call, read, skills_agent, write_skill, tool_messages, create_customer_request,
)
import approval
import deepagents


def dump(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf8")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def shown(value):
    [action] = value["action_requests"]
    assert action["name"] == NAME and set(action["args"]) == {"title"}
    # Tool contract version, title bytes, tool name. No actual email address in this fixture.
    return approval.receipt("crm-contract-v1", action["args"]["title"].encode(), action["name"])


def graph_for(root, db, model, action):
    write_skill(root, "crm", NAME)
    return skills_agent(root, model, skill_tools=[action], interrupt_on={NAME: True}, checkpointer=db)


def open_request(directory):
    # Use the same model turns, arguments and skill as the focused upstream test.
    model = _model(ai(read("r1")), ai(call(NAME, "c1", title="x")))
    with SqliteSaver.from_conn_string(str(directory / "paused.db")) as db:
        graph = graph_for(directory, db, model, create_customer_request)
        result = graph.invoke({"messages": [HumanMessage("go")]}, CONFIG, durability="sync")
        [pause] = result["__interrupt__"]
        assert not tool_messages(result, NAME)
        return pause.value


def build(scratch, log, unique, db, emit):
    @tool(NAME, description="Create a customer request.")
    def observed(title: str, runtime: ToolRuntime) -> str:
        text = create_customer_request.func(title, runtime)
        key = "hitl:" + runtime.tool_call_id if unique else None
        first = scratch / "initial-call.json"
        if not first.exists():
            dump(first, {"id": runtime.tool_call_id})
        emit("crm-contract-v1", title.encode(), NAME, dedup_key=key)
        log["tool_execution_id"] = runtime.tool_call_id
        return text

    return graph_for(scratch, db, _model(), observed)


def trial():
    assert subprocess.check_output(["git", "-C", repo, "rev-parse", "HEAD"], text=True).strip() == SHA
    assert Path(deepagents.__file__).resolve().is_relative_to(repo)
    dest.mkdir(parents=True, exist_ok=False)
    regular, fault = dest/"plan.json", dest/"fault-plan.json"
    summary = {"commit": SHA, "sdk": deepagents.__version__,
               "verifier": subprocess.check_output([exe, "--version"], text=True).strip(),
               "python": sys.version.split()[0], "langgraph": md.version("langgraph"),
               "sqlite_saver": md.version("langgraph-checkpoint-sqlite"), "modes": {}}
    start = perf_counter()
    with tempfile.TemporaryDirectory() as tmp:
        scratch = Path(tmp)
        snapshot = scratch/"paused.db"
        payload = open_request(scratch)
        dump(dest/"reviewed.json", payload)
        snap_hash = digest(snapshot)
        tool_call = approval.ToolApproval(NAME, "c1")
        def roster(path):
            context = {"on_approve": "exit-after-commit" if path == fault else "normal"}
            return [approval.Request(k, "hitl", k, shown(payload), tool=tool_call,
                                     context=context, business_id="CRM-01")
                    for k in ("approve", "reject")]

        plans = {regular: "deep-crm-clean", fault: "deep-crm-approve-exit-after-commit"}
        pins = {p: approval.freeze(snapshot, roster(p), p, plan_id=name, revision="1", decode=shown)
                for p, name in plans.items()}
        summary["freeze_s"] = round(perf_counter() - start, 3)
        summary["snapshot_bytes"] = snapshot.stat().st_size
        summary["plan_sha256"] = {p.name: pin for p, pin in pins.items()}

        # Same stock wire probe as the legacy harness, now with ToolApproval.
        def direct(folder, req, _build):
            return approval.resume(folder, req, partial(build, folder, {}, False))

        approval.collect(snapshot, roster(regular), regular, pins[regular], scratch/"native.json",
                         run_id="stock", build=None, decode=shown, execute=direct)
        summary["stock"] = [x["observed"]["status"]
                            for x in json.loads((scratch/"native.json").read_bytes())["cases"]]

        for mode in ("clean", "at-least-once", "idempotent"):
            begin = perf_counter()
            plan = regular if mode == "clean" else fault
            pin = pins[plan]
            folder = dest/mode
            folder.mkdir()
            logs = {}
            def execute(work, req, _build):
                log = logs[req.id] = {}
                factory = partial(build, work, log, mode == "idempotent")
                run = approval.crash_and_resume if req.context["on_approve"] == "exit-after-commit" else approval.resume
                result = run(work, req, factory, audit=log)
                if "first_process_exit" in log:
                    log["initial_tool_execution_id"] = json.loads((work/"initial-call.json").read_bytes())["id"]
                return result

            evidence = folder/"run.json"
            approval.collect(snapshot, roster(plan), plan, pin, evidence, run_id=mode, build=None,
                             decode=shown, execute=execute)
            assert snap_hash == digest(snapshot)
            [ran] = logs["approve"]["tool_messages"]
            logs["approve"]["upstream_post_resume_assertion"] = ran["content"] == "created x (c1)"
            dump(folder/"observations.json", logs)
            cmd = [exe, "verify", "--plan", plan, "--plan-sha256", pin, "--candidate", evidence,
                   "--out-dir", folder/"review", "--bundle"]
            if mode == "idempotent":
                cmd += ["--baseline", dest/"at-least-once"/"run.json"]
            before = perf_counter()
            result = subprocess.run(cmd, timeout=20)
            after = perf_counter()
            report = json.loads((folder/"review"/"report.json").read_bytes())
            summary["modes"][mode] = {"exit": result.returncode, "verdict": report["verdict"],
                                       "collection_s": round(before - begin, 3),
                                       "verify_ms": round((after - before)*1000, 2)}
            assert result.returncode == report["exit_code"] and result.returncode in (0, 11, 12)
            assert logs["approve"]["upstream_post_resume_assertion"]
            assert logs["reject"]["committed_at_end"] == 0
            if mode != "clean":
                assert logs["approve"]["initial_tool_execution_id"] == logs["approve"]["tool_execution_id"]
    dump(dest/"summary.json", summary)
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    with tracing_context(enabled=False):
        trial()
