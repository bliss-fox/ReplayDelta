"""Exercise publication filtering in a local Haystack retrieval and prompt pipeline."""
import os

os.environ["HAYSTACK_TELEMETRY_ENABLED"] = "false"

from haystack import Document, Pipeline
from haystack.components.builders import PromptBuilder
from haystack.components.retrievers.in_memory import InMemoryBM25Retriever
from haystack.document_stores.in_memory import InMemoryDocumentStore
from rdflow import Gate

gate = Gate("published-help")
gate.expect(
    "refund",
    {"query": "annual refund window"},
    prompt="Query: annual refund window\n[refund-v2] Annual plans allow a refund within 30 days.",
)
gate.expect(
    "invoice",
    {"query": "download invoice"},
    prompt="Query: download invoice\n[invoice-v1] Download each invoice from Billing.",
)
gate.challenge("refund", "prompt")


def observe(case_id, request, fault):
    store = InMemoryDocumentStore()
    try:
        store.write_documents([
            Document(id="refund-v1", content="Annual refund window is 7 days.", meta={"published": False}),
            Document(id="refund-v2", content="Annual plans allow a refund within 30 days.", meta={"published": True}),
            Document(id="invoice-v1", content="Download each invoice from Billing.", meta={"published": True}),
        ])
        published = {"field": "meta.published", "operator": "==", "value": True}
        search = InMemoryBM25Retriever(store, top_k=1, filters=None if fault else published)
        prompt = PromptBuilder(template="Query: {{ query }}\n{% for doc in documents %}[{{ doc.id }}] {{ doc.content }}{% endfor %}")
        pipeline = Pipeline()
        pipeline.add_component("search", search)
        pipeline.add_component("builder", prompt)
        pipeline.connect("search.documents", "builder.documents")
        inputs = {"search": {"query": request["query"]}, "builder": {"query": request["query"]}}
        result = pipeline.run(inputs)
        return inputs["search"], result["builder"]
    finally:
        store.shutdown()
