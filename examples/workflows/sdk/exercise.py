"""Run the same pinned SDK approval scenarios through rdflow. Models and inbox are local."""
import argparse
import asyncio
import json
import os
from pathlib import Path
import socket
import sys
import time

from rdflow import (Inbox, Review, approval_cases, digest, equal_checks, expect_commit,
                    receipt, run_stages, status)

OLD = "853434bcd78ca542363ead8504d20cd56a49d011"
NEW = "3c8538c1937d1a5f0455bd96d39e7409d2ed3312"
MODES = ("normal", "restart", "restart-keyed")
DESTINATIONS = ["original", "second"]


def local_only(event, args):
    if event == "socket.connect" and args[0].family in (socket.AF_INET, socket.AF_INET6):
        if args[1][0] not in ("127.0.0.1", "::1"):  # Allow Windows asyncio self-pipe.
            raise RuntimeError("External connection disabled for this exercise")


def agent(inbox=None, *, proposal=None, dedup=False, stop=False):
    from agents import Agent
    from agents.decorators import tool
    from agents.testing import ScriptedModel
    from tests.test_responses import get_function_tool_call, get_text_message

    @tool(needs_approval=True, failure_error_function=None)
    def send_report(revision: str, recipient: str, content: str, job_id: str) -> str:
        """Deliver the approved report into the isolated local inbox."""
        inbox.emit(revision, content.encode(), recipient, dedup_key=job_id if dedup else None)
        if stop:
            os._exit(73)  # Stop after the receiver commits and before the SDK can save the result.
        return "accepted"

    step = (get_function_tool_call("send_report", json.dumps(proposal), proposal["job_id"])
            if proposal else get_text_message("end"))
    return Agent(name="reports", tools=[send_report], model=ScriptedModel([[step]]))


def shown(call):
    return receipt(call["revision"], call["content"].encode(), call["recipient"])


async def freeze(root):
    from agents import Runner, RunState
    cases = []
    for mode in MODES:
        proposal = dict(job_id=f"publish-{mode}", revision="R17", recipient="team-A",
                        content="Third-party workflow rehearsal")
        a = agent(proposal=proposal)
        result = await Runner.run(a, "Send the prepared report")
        item, = result.interruptions
        call = json.loads(item.arguments)
        assert call == proposal and item.name == "send_report"
        pending = result.to_state().to_string()
        (root / f"{mode}.pending").write_bytes(pending.encode())
        for case in approval_cases(mode, call["job_id"], shown(call), snapshot_sha256=digest(pending.encode()),
                                   crash_on_commit=mode != "normal", receiver_dedup=mode == "restart-keyed"):
            state = await RunState.from_string(a, pending)
            interruption, = state.get_interruptions()
            (state.approve if case["input"]["decision"] == "approve" else state.reject)(interruption)
            (root / f"{case['id']}.decided").write_bytes(state.to_string().encode())
            cases.append(case)
    server = []
    for a, b in ((False, False), (True, False), (False, True), (True, True)):
        calls = [dest for flag, dest in zip((a, b), DESTINATIONS) if flag]
        server.append(dict(id=f"server-{int(a)}{int(b)}", input=dict(approved=[a, b], shown=DESTINATIONS),
                           checks=equal_checks(calls=calls, consumed=True, terminal=True)))
    for name, plan_id, profile, rows in [("approval", "sdk-approved-retry", "approval", cases),
                                         ("server", "sdk-server", "generic", server)]:
        review = Review.freeze(root/f"{name}.json", plan_id=plan_id, revision="1", profile=profile, cases=rows)
        (root/f"{name}.pin").write_text(review.pin, encoding="ascii")


async def resume(root, run, key, stop=False):
    from agents import RunState, Runner
    mode, decision = key.rsplit("-", 1)
    db = root / f"{run}-{key}.db"
    store = Inbox(db)
    first = {}
    if not stop and mode != "normal" and decision == "approve":
        first = expect_commit([sys.executable, "-B", __file__, "stop", str(root), run, key], db)
    a = agent(store, dedup=mode == "restart-keyed", stop=stop)
    raw = (root / f"{key}.decided").read_bytes()
    result = await Runner.run(a, await RunState.from_string(a, raw.decode()))
    output, = [i.output for i in result.new_items if i.type == "tool_call_output_item"]
    state = status(output, {"accepted": "done", "Tool execution was not approved.": "declined"})
    obs = dict(status="pending" if result.interruptions else state, effects=store.effects(), sdk_output=output,
               final_output=result.final_output, decided_state_sha256=digest(raw), **first)
    # Recover what the worker actually resumed, independently of the requested decision.
    checkpoint = json.loads(raw)
    proposal, = checkpoint["model_responses"][0]["output"]
    call = json.loads(proposal["arguments"])
    assert proposal["call_id"] == call["job_id"]
    auth, = checkpoint["context"]["function_tool_approvals"]
    choice, = [s for s in ("approved", "rejected") if auth["decision"][s] == [call["job_id"]]]
    actual = dict(checkpoint=call["job_id"], decision="approve" if choice == "approved" else "reject",
                  snapshot_sha256=digest((root/f"{mode}.pending").read_bytes()), receipt=shown(call),
                  crash_on_commit=mode != "normal", receiver_dedup=mode == "restart-keyed")
    return dict(id=key, input=actual, observed=obs)


async def serve(case):
    from tests.test_human_in_the_loop_server_example import make_server, pending
    from agents import RunResult
    calls = []
    service = make_server(calls, multiple=True)
    request = await pending(service)
    first, second = request.prompts
    a, b = case["input"]["approved"]
    decisions = {second.decision_id: b, first.decision_id: a}
    result = await service.decide("owner", request.request_id, decisions)
    try:
        await service.decide("owner", request.request_id, decisions)
        consumed = False
    except ValueError as exc:
        consumed = "unavailable" in str(exc)
    actual = dict(approved=[a, b], shown=[json.loads(p.arguments)["destination"] for p in request.prompts])
    return dict(id=case["id"], input=actual,
                observed=dict(calls=sorted(calls), consumed=consumed, terminal=isinstance(result, RunResult)))


async def worker(stage, root, *args):
    run = args[0] if stage == "stop" else ("old" if stage == "freeze" else stage)
    src = Path((root/f"{run}.path").read_text(encoding="utf8").strip())
    sys.path[:0] = [str(src / "src"), str(src)]
    os.environ.update(OPENAI_API_KEY="", OPENAI_AGENTS_DISABLE_TRACING="1")
    sys.addaudithook(local_only)
    from agents import set_tracing_disabled
    set_tracing_disabled(True)
    if stage == "freeze":
        return await freeze(root)
    if stage == "stop":
        return await resume(root, run, args[1], stop=True)
    for name in ("approval", "server"):
        review = Review.load(root/f"{name}.json", (root/f"{name}.pin").read_text(encoding="ascii"))
        rows = [await serve(c) if name == "server" else await resume(root, run, c["id"]) for c in review.cases]
        review.record(root/f"{name}-{run}.json", run, rows)


def main():
    if not __debug__:
        raise RuntimeError("Run Python with assertions enabled")
    if len(sys.argv) > 1 and sys.argv[1] in ("old", "new", "freeze", "stop"):
        return asyncio.run(worker(sys.argv[1], Path(sys.argv[2]), *sys.argv[3:]))
    p = argparse.ArgumentParser(description=__doc__)
    for flag in ("old", "new", "rd", "out"):
        p.add_argument("--" + flag, type=Path, required=True)
    args = p.parse_args()
    root = args.out.resolve()
    pins, timings = run_stages(__file__, root, sources={"old": (args.old, OLD), "new": (args.new, NEW)},
                               protect=("*.pending", "*.decided", "*.json", "*.pin"))
    for name, code in [("approval", 11), ("server", 0)]:
        plan = f"{name}.json"
        review = Review.load(root/plan, pins[plan])
        start = time.perf_counter()
        report = review.verify(args.rd, root/f"{name}-new.json", root/name,
                               baseline=root/f"{name}-old.json", bundle=True)
        timings[name+"_verify"] = round(time.perf_counter() - start, 4)
        assert report["exit_code"] == code
        failures = [r["id"] for r in report["cases"] if r["relation"] != "BOTH_PASS"]
        assert failures == (["restart-approve"] if code else []), failures
        assert all(r["relation"] in {"BOTH_PASS", "BOTH_FAIL"} for r in report["cases"])
    (root/"timing.json").write_text(json.dumps(dict(seconds=timings, old=OLD, new=NEW)), encoding="utf8")
    print(timings)


if __name__ == "__main__":
    main()
