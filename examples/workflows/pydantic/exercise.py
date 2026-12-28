"""Run actual Pydantic AI deferred tools against an isolated, durable receiver."""
import json
import os
from pathlib import Path
import sys

from rdflow import (Inbox, Review, approval_cases, digest, expect_commit, receipt,
                    run_stages, status)

REV = "a31ee25702510ceeacffc161a82d9d0e5ebdfadc"
TASKS = ("normal", "restart")


def offline(event, args):
    if event == "socket.connect" and isinstance(args[1], tuple):
        if args[1][0] not in ("127.0.0.1", "::1"):
            raise OSError("No remote services in this trial")


def graph(task, inbox=None, keyed=False, stop=False):
    from pydantic_ai import Agent, DeferredToolRequests
    from pydantic_ai.messages import ModelResponse, TextPart, ToolCallPart
    from pydantic_ai.models.function import FunctionModel

    def respond(messages, info):
        args = dict(job=task, revision="R17", body="Reviewed draft", recipient="ops")
        part = ToolCallPart("publish", args, tool_call_id=task) if len(messages) == 1 else TextPart("finished")
        return ModelResponse(parts=[part])

    agent = Agent(FunctionModel(respond), output_type=[str, DeferredToolRequests])

    @agent.tool_plain(requires_approval=True)
    def publish(job: str, revision: str, body: str, recipient: str) -> str:
        inbox.emit(revision, body.encode(), recipient, dedup_key=job if keyed else None)
        if stop:
            os._exit(73)
        return "delivered"

    return agent


def shown(args):
    return receipt(args["revision"], args["body"].encode(), args["recipient"])


def freeze(root):
    cases = []
    for task in TASKS:
        run = graph(task).run_sync("Publish the approved draft")
        call, = run.output.approvals
        actual = run.output.validated_args[call.tool_call_id]
        if call.tool_name != "publish" or actual["job"] != task or call.tool_call_id != task:
            raise ValueError("Unexpected pending action")
        raw = run.all_messages_json()
        (root / (task+".pending")).write_bytes(raw)
        cases.extend(approval_cases(task, task, shown(actual), business_id="DOC-"+task,
                                    snapshot_sha256=digest(raw), interrupt_after_commit=task=="restart"))
    review = Review.freeze(root/"plan.json", plan_id="pydantic-publish", profile="approval",
                           revision="1", cases=cases)
    (root/"plan.pin").write_text(review.pin, encoding="ascii")


def resume(root, side, task, decision, stop=False):
    from pydantic_ai import DeferredToolResults, ToolApproved, ToolDenied
    from pydantic_ai.messages import ModelMessagesTypeAdapter, ToolCallPart, ToolReturnPart
    raw = (root/(task+".pending")).read_bytes()
    history = ModelMessagesTypeAdapter.validate_json(raw)
    call, = [p for m in history for p in m.parts if isinstance(p, ToolCallPart)]
    args = call.args_as_dict()
    if call.tool_name != "publish" or call.tool_call_id != args["job"]:
        raise ValueError("Unexpected history")
    code = f"{task}-{decision}"
    db = root/f"{side}-{code}.db"
    restart = task == "restart"
    if restart and decision == "approve" and not stop:
        expect_commit([sys.executable, "-B", __file__, "stop", root, side], db)
    sink = Inbox(db)
    choice = ToolApproved() if decision == "approve" else ToolDenied("declined")
    result = graph(task, sink, side == "keyed", stop).run_sync(
        message_history=history, deferred_tool_results=DeferredToolResults(approvals={call.tool_call_id: choice}))
    returned, = [p for m in result.new_messages() for p in m.parts
                 if isinstance(p, ToolReturnPart) and p.tool_call_id == call.tool_call_id]
    terminal = status(returned.content, {"delivered": "done", "declined": "declined"})
    inputs = dict(checkpoint=args["job"], decision=decision, receipt=shown(args),
                  snapshot_sha256=digest(raw), interrupt_after_commit=restart)
    return dict(id=code, input=inputs, observed=dict(status=terminal, effects=sink.effects()))


def main():
    if sys.argv[1] in ("stop", "freeze", "plain", "keyed"):
        os.environ["PYDANTIC_AI_NO_BANNER"] = "1"
        sys.addaudithook(offline)
        stage, root = sys.argv[1], Path(sys.argv[2])
        source = Path((root/"source.path").read_text(encoding="utf8"))
        sys.path[:0] = [str(source/name) for name in ("pydantic_ai_slim","pydantic_graph")]
        import pydantic_ai.models
        pydantic_ai.models.ALLOW_MODEL_REQUESTS = False
        if stage == "freeze":
            freeze(root)
        elif stage == "stop":
            resume(root, sys.argv[3], "restart", "approve", stop=True)
        else:
            review = Review.load(root/"plan.json", (root/"plan.pin").read_text(encoding="ascii"))
            review.record(root/f"{stage}.json", stage,
                          (resume(root, stage, t, d) for t in TASKS for d in ("approve","reject")))
        return
    source, exe, root = map(lambda s: Path(s).resolve(), sys.argv[1:4])
    pins, times = run_stages(__file__, root, sources={"source": (source, REV)},
                             phases=("freeze", "plain", "keyed"), protect=("*.pending","*.json","*.pin"))
    review = Review.load(root/"plan.json", pins["plan.json"])
    for name in ("plain", "keyed"):
        report = review.verify(exe, root/f"{name}.json", root/name, bundle=True,
                               baseline=root/"plain.json" if name=="keyed" else None)
        failures = [r["id"] for r in report["cases"] if r["candidate"]["status"]!="PASS"]
        print(name, report["verdict"], failures, report["triage"])
        if failures != (["restart-approve"] if name=="plain" else []):
            raise RuntimeError("Unexpected workflow result")
        if name == "plain" and report["triage"]["by_next_step"].get("RECONCILE") != 1:
            raise RuntimeError("Duplicate needs reconciliation")
        if name == "keyed" and report["triage"]["by_relation"].get("RECOVERED") != 1:
            raise RuntimeError("Missing repair evidence")
    print(json.dumps(times))


if __name__ == "__main__":
    main()
