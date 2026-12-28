"""Live LangGraph checkpoints and tool decisions without a provider SDK."""
from dataclasses import replace
import json
from pathlib import Path
import tempfile
from typing import TypedDict
import unittest

from langchain_core.messages import AIMessage, ToolMessage
from langgraph.checkpoint.sqlite import SqliteSaver
from langgraph.graph import START, END, StateGraph
from langgraph.types import interrupt
from langsmith import tracing_context

import approval


class State(TypedDict):
    messages: list


ACTION = {"name": "create", "args": {"title": "v1"}}
PAYLOAD = {"action_requests": [ACTION], "review_configs": [
    {"action_name": "create", "allowed_decisions": ["approve", "reject"]}]}
CALL = approval.ToolApproval("create", "c1")
TURN = AIMessage(content="", tool_calls=[{**ACTION, "id": "c1"}])
REJECTION = {"lc_source": "hitl_interrupt_decision", "lc_data": {"decision": "reject"}}


def decode(value):
    [action] = value["action_requests"]
    return approval.receipt("r1", action["args"]["title"].encode(), action["name"])


def answer(status="success", call_id="c1", **kwargs):
    return ToolMessage(content="private response", tool_call_id=call_id,
                       name="create", status=status, additional_kwargs=kwargs)


def graph(db, emit):
    def review(state):
        [decision] = interrupt(PAYLOAD)["decisions"]
        if decision["type"] == "approve":
            emit("r1", b"v1", "create")
            result = answer()
        else:
            result = answer("error", **REJECTION)
        return {"messages": [*state["messages"], result]}
    builder = StateGraph(State)
    builder.add_node("review", review)
    builder.add_edge(START, "review")
    builder.add_edge("review", END)
    return builder.compile(checkpointer=db)


class ToolDecisions(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        root = Path(work.name)
        self.snapshot, self.plan, self.output = root/"paused.db", root/"plan.json", root/"run.json"
        with tracing_context(enabled=False), SqliteSaver.from_conn_string(str(self.snapshot)) as db:
            paused = graph(db, None).invoke({"messages": [TURN]}, {"configurable": {"thread_id": "t"}})
        shown = decode(paused["__interrupt__"][0].value)
        self.reqs = [approval.Request(k, "t", k, shown, tool=CALL, context={"trial": 1},
                                      business_id="JOB-01") for k in ("approve", "reject")]

    def freeze(self, requests):
        return approval.freeze(self.snapshot, requests, self.plan, plan_id="trial", revision="1",
                               decode=decode)

    def test_batch_decision_and_observation(self):
        pin = self.freeze(self.reqs)
        approval.collect(self.snapshot, self.reqs, self.plan, pin, self.output, run_id="new",
                         build=graph, decode=decode)
        first, second = json.loads(self.output.read_bytes())["cases"]
        self.assertEqual(first["observed"], {"status": "done", "effects": [decode(PAYLOAD)]})
        self.assertEqual(second["observed"], {"status": "declined", "effects": []})
        self.assertEqual(first["input"]["context"], {"trial": 1})
        self.assertEqual(first["input"]["tool"], {"name": "create", "call_id": "c1"})
        self.assertEqual(json.loads(self.plan.read_bytes())["cases"][0]["business_id"], "JOB-01")
        self.assertNotIn("business_id", first)
        self.assertNotIn(b"private response", self.output.read_bytes())

    def test_context_and_alias_are_pinned(self):
        pin = self.freeze(self.reqs)
        for change in ({"context": {"trial": True}}, {"context": {"trial": 2}},
                       {"context": None}, {"business_id": "B"}, {"tool": None}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                approval.collect(self.snapshot, [replace(self.reqs[0], **change), self.reqs[1]],
                                 self.plan, pin, self.output, run_id="other", build=None, decode=decode)
        self.assertFalse(self.output.exists())

    def test_inconsistent_or_invalid_case_rejected(self):
        for change in ({"tool": approval.ToolApproval("create", "old")},
                       {"business_id": "B"}, {"business_id": "not public"}, {"context": {}},
                       {"context": {"invalid": float("nan")}}, {"context": {42: "invalid"}}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.freeze([replace(self.reqs[0], **change), self.reqs[1]])
        self.assertFalse(self.plan.exists())

    def test_only_current_single_action_supported(self):
        for payload, history in [({**PAYLOAD, "action_requests": [ACTION, ACTION]}, [TURN]),
                                 (PAYLOAD, [TURN, answer()]), (PAYLOAD, []),
                                 ({**PAYLOAD, "review_configs": []}, [TURN])]:
            with self.assertRaises(ValueError):
                CALL.validate(payload, history, "approve")

    def test_delta_snapshot_defers_turn_check_until_reconstruction(self):
        CALL.validate(PAYLOAD, None, "approve")
        CALL.validate(PAYLOAD, [TURN], "approve")
        with self.assertRaises(ValueError):
            CALL.validate(PAYLOAD, [AIMessage(content="no request")], "approve")
        numeric = AIMessage(content="", tool_calls=[{**ACTION, "id": "c1", "args": {"title": 1}}])
        with self.assertRaises(ValueError):
            CALL.check_turn([numeric], {"title": True})

    def test_ambiguous_or_failed_tool_is_not_rejection(self):
        for messages in ([], [answer(call_id="previous")], [answer(), answer()],
                         [answer("error")], [answer("success", **REJECTION)],
                         [answer("error", lc_source="hitl_interrupt_decision", lc_data=None)]):
            self.assertEqual(CALL.status({"messages": messages}, None), "pending")
        audit = {}
        self.assertEqual(CALL.status({"messages": [answer("error", **REJECTION)]}, audit), "declined")
        self.assertEqual(len(audit["tool_messages"]), 1)


if __name__ == "__main__":
    unittest.main()
