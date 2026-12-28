"""Offline dispatch through a smolagents tool, with readback of committed manifest entries."""
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from rdflow import Gate
from smolagents import ToolCallingAgent, tool
from smolagents.models import ChatMessage, ChatMessageToolCall, ChatMessageToolCallFunction, MessageRole, Model
from smolagents.monitoring import LogLevel

gate = Gate("parcel")
gate.expect("limit", {"parcel": "A", "grams": 500}, service="letter", writes=1, receipt="filed-A")
gate.expect("over", {"parcel": "B", "grams": 501}, service="parcel", writes=1, receipt="filed-B")
gate.expect("heavy", {"parcel": "C", "grams": 1200}, service="parcel", writes=1, receipt="filed-C")
gate.challenge("over", "service")


class DispatchModel(Model):
    """Forward the incoming task as tool arguments, then relay the tool's receipt."""

    def generate(self, messages, **kwargs):
        message = messages[-1]
        text = message.content[0]["text"]
        if message.role == MessageRole.USER:
            name = "dispatch"
            args = json.loads(text.removeprefix("New task:\n"))
        elif message.role == MessageRole.TOOL_RESPONSE:
            name = "final_answer"
            args = {"answer": text.removeprefix("Observation:\n")}
        else:
            raise ValueError(message.role)
        call = ChatMessageToolCall(
            id=name, type="function", function=ChatMessageToolCallFunction(name=name, arguments=args)
        )
        return ChatMessage(role=MessageRole.ASSISTANT, content="", tool_calls=[call])


def observe(case_id, request, fault):
    letter_limit = 1000 if fault else 500
    with TemporaryDirectory() as folder:
        manifest = Path(folder) / "manifest.jsonl"

        @tool
        def dispatch(parcel: str, grams: int) -> str:
            """Append a shipping record and return its receipt.

            Args:
                parcel: Parcel identifier.
                grams: Shipping weight in grams.
            """
            service = "letter" if grams <= letter_limit else "parcel"
            with manifest.open("a", encoding="utf-8") as out:
                out.write(json.dumps({"parcel": parcel, "grams": grams, "service": service}) + "\n")
            return f"filed-{parcel}"

        agent = ToolCallingAgent(tools=[dispatch], model=DispatchModel(), max_steps=2, verbosity_level=LogLevel.OFF)
        answer = agent.run(json.dumps(request))
        records = [json.loads(line) for line in manifest.read_text(encoding="utf-8").splitlines()]
        first = records[0]
        consumed = {"parcel": first["parcel"], "grams": first["grams"]}
        return consumed, {"service": first["service"], "writes": len(records), "receipt": str(answer)}
