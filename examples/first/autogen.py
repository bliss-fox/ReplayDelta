"""Check the actual responding specialist after a Swarm transfer."""
import asyncio

from autogen_agentchat.agents import AssistantAgent
from autogen_agentchat.base import Handoff
from autogen_agentchat.messages import HandoffMessage, TextMessage
from autogen_agentchat.teams import Swarm
from autogen_core import FunctionCall
from autogen_core.models import CreateResult, RequestUsage
from autogen_ext.models.replay import ReplayChatCompletionClient
from rdflow import Gate

gate = Gate("swarm-routing")
gate.expect("refund", {"ticket": "Refund my order"}, responder="billing", replies=1)
gate.expect("access", {"ticket": "Reset login"}, responder="support", replies=1)
gate.challenge("refund", "responder")


async def dispatch(ticket, fault):
    # Replay the same model decision. Change only the binding in the handoff registry.
    tool = "route_refund" if ticket.startswith("Refund") else "route_access"
    decision = CreateResult(
        finish_reason="function_calls", content=[FunctionCall(id="route", name=tool, arguments="{}")],
        usage=RequestUsage(prompt_tokens=0, completion_tokens=0), cached=False)
    client = ReplayChatCompletionClient([decision], model_info={
        "family": "unknown", "function_calling": True, "json_output": True,
        "vision": False, "structured_output": False})
    lead = AssistantAgent("triage", model_client=client, handoffs=[
        Handoff(name="route_refund", target="support" if fault else "billing"),
        Handoff(name="route_access", target="support")])
    staff = [AssistantAgent(name, model_client=ReplayChatCompletionClient(["Accepted"]))
             for name in ("billing", "support")]
    result = await Swarm([lead, *staff], max_turns=2).run(task=ticket)
    request, *events = result.messages
    transfer, = [m for m in events if isinstance(m, HandoffMessage)]
    replies = [m for m in events if isinstance(m, TextMessage)]
    if not replies or replies[-1].source != transfer.target:
        raise RuntimeError("Handoff and final speaker disagree")
    return {"ticket": request.content}, {"responder": replies[-1].source, "replies": len(replies)}


def observe(case_id, request, fault):
    return asyncio.run(dispatch(request["ticket"], fault))
