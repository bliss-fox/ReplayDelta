"""Exercise LlamaIndex Workflows human review, retries and a local recipient."""
import asyncio
import sqlite3
from contextlib import closing
from pathlib import Path
from tempfile import TemporaryDirectory

from rdflow import Gate, receipt
from workflows import Context, Workflow, step
from workflows.events import Event, HumanResponseEvent, InputRequiredEvent, StartEvent, StopEvent
from workflows.retry_policy import retry_if_exception_type, retry_policy, stop_after_attempt, wait_fixed


gate = Gate("invoice-review")
gate.approval(
    "release", "review-284", receipt("INV-284", b"INV-284: USD 735.80", "accounts"),
    business_id="INV-284",
)
gate.challenge("release-approve", "effect_count")


class Invoice(Event):
    ref: str
    body: bytes
    destination: str


class ReleaseInvoice(Workflow):
    def __init__(self, inbox: Path, keyed: bool):
        super().__init__(timeout=10)
        self.inbox = inbox
        self.keyed = keyed
        self.consumed = None

    @step
    async def review(self, ctx: Context, ev: StartEvent) -> Invoice | StopEvent:
        invoice = Invoice(
            ref=f"INV-{ev.number}",
            body=f"INV-{ev.number}: USD {ev.cents // 100}.{ev.cents % 100:02d}".encode(),
            destination="accounts",
        )
        reply = await ctx.wait_for_event(
            HumanResponseEvent,
            waiter_event=InputRequiredEvent(checkpoint=f"review-{ev.number}", draft=invoice),
        )
        self.consumed = reply.response
        if reply.response == "approve":
            return invoice
        return StopEvent(result="declined")

    @step(retry_policy=retry_policy(
        retry=retry_if_exception_type(TimeoutError),
        wait=wait_fixed(0),
        stop=stop_after_attempt(2),
    ))
    async def deliver(self, ctx: Context, ev: Invoice) -> StopEvent:
        key = ev.ref if self.keyed else None
        with closing(sqlite3.connect(self.inbox)) as db, db:
            db.execute(
                "INSERT INTO inbox VALUES (?, ?, ?, ?) ON CONFLICT(token) DO NOTHING",
                (key, ev.ref, ev.body, ev.destination),
            )
        # Both variants lose the first acknowledgement after the transaction commits.
        if ctx.retry_info().retry_number == 0:
            raise TimeoutError("acknowledgement lost")
        return StopEvent(result="done")


async def exercise(path: Path, decision: str, fault: bool):
    workflow = ReleaseInvoice(path, keyed=not fault)
    handle = workflow.run(number=284, cents=73580)
    async for event in handle.stream_events():
        if isinstance(event, InputRequiredEvent):
            checkpoint = event.checkpoint
            draft = event.draft
            displayed = receipt(draft.ref, draft.body, draft.destination)
            handle.ctx.send_event(HumanResponseEvent(response=decision))
    terminal = await handle
    return {"checkpoint": checkpoint, "decision": workflow.consumed, "receipt": displayed}, terminal


def observe(case_id, request, fault):
    with TemporaryDirectory(dir=".") as folder:
        path = Path(folder) / "recipient.sqlite"
        with closing(sqlite3.connect(path)) as db:
            db.execute("CREATE TABLE inbox(token TEXT UNIQUE, ref TEXT, body BLOB, destination TEXT)")
        actual, status = asyncio.run(exercise(path, request["decision"], fault))
        with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)) as reader:
            rows = reader.execute("SELECT ref, body, destination FROM inbox ORDER BY rowid")
            effects = [receipt(*row) for row in rows]
        return actual, {"status": status, "effects": effects}
