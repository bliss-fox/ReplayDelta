"""Reimport the same upstream PDF into the upstream application with its fake API."""
import asyncio
import os
from pathlib import Path
import sys

from rdflow import Gate, digest
from llama_cloud_fake import FakeLlamaCloudServer


def offline(event, args):
    if event == "socket.connect" and isinstance(args[1], tuple):
        if args[1][0] not in ("127.0.0.1", "::1"):
            raise OSError("Trial permits only the fake service")


sys.addaudithook(offline)
os.environ["LLAMA_CLOUD_API_KEY"] = "fake-api-key"
fake = FakeLlamaCloudServer().install()
from extraction_review.process_file import FileEvent, workflow

pdf = Path("tests/files/test.pdf")
identity = digest(pdf.read_bytes())
gate = Gate("invoice-import")
gate.expect("single", {"pdf": identity, "imports": 1}, records=1)
gate.expect("retry", {"pdf": identity, "imports": 2}, records=1)
gate.challenge("retry", "records")


async def ingest(count, fault):
    fake.agent_data.stored.clear()
    file_id = fake.files.preload(path=pdf)
    completed = []
    for _ in range(count):
        # The caller either loses the document key or passes the stable content hash.
        event = FileEvent(file_id=file_id, file_hash=None if fault else digest(pdf.read_bytes()))
        completed.append(await workflow.run(start_event=event))
    rows = [item for item in fake.agent_data.stored if item.collection == "invoices"]
    if not rows or rows[-1].id != completed[-1]:
        raise RuntimeError("Unconfirmed receipt")
    return {"pdf": digest(pdf.read_bytes()), "imports": len(completed)}, {"records": len(rows)}


def observe(case_id, request, fault):
    return asyncio.run(ingest(request["imports"], fault))
