"""Offline application boundary probe. See README.md for setup and commands."""
import argparse
import asyncio
import copy
import json
import os
import subprocess
from pathlib import Path

from rdflow import Review, equal_checks, project, select

PIN = "326409a7bbeba0035028f7bae45981203e136dfd"
os.environ.update(LANGSMITH_TRACING="false", LANGCHAIN_TRACING_V2="false")

# Inputs are valid parameters for the public clarification tool. Distinct, trimmed
# literal values need to survive in the card and the fallback shown over IM.
def requirements():
    controls = [
        ("deployment", "Which environment?", ["staging", "production"], "choice"),
        ("cpp-plain", "Which container?", ["std::vector", "std::list"], "select"),
        ("python", "Which list?", ["list[int]", "list[float]"], "choice"),
        ("zh-multi", "选择交付地区", ["华东", "华南"], "multi_select"),
    ]
    probes = [
        ("cpp-choice", "Which C++ value type?", ["std::vector<int>", "std::vector<double>"], "choice"),
        ("cpp-select", "Which C++ value type?", ["std::vector<int>", "std::vector<double>"], "select"),
        ("html-choice", "Which semantic HTML element?", ["<article>", "<section>"], "choice"),
        ("html-multi", "Which semantic HTML elements?", ["<article>", "<section>"], "multi_select"),
        ("java-distinct", "Which return type?", ["List<String>", "Set<String>"], "choice"),
    ]
    for name, question, choices, kind in controls + probes:
        args = {"clarification_type": "approach_choice", "question": question}
        if kind == "choice":
            args["options"] = choices
        else:
            args["fields"] = [{"name": "preferred", "label": "Choice", "type": kind,
                               "required": True, "options": choices}]
        expected = {
            "mode": "choice_with_other" if kind == "choice" else "form",
            "labels": choices, "values": choices, "fallback_contains": [True] * len(choices),
            "model_calls": 1, "question_count": 1,
        }
        if kind != "choice":
            expected["field_type"] = kind
        yield {"id": name, "input": args, "checks": equal_checks(**expected)}


async def collect(cases, mode):
    from langchain.agents import create_agent
    from langchain_core.language_models import BaseChatModel
    from langchain_core.messages import AIMessage, HumanMessage, ToolMessage
    from langchain_core.outputs import ChatGeneration, ChatResult
    from deerflow.agents.middlewares.clarification_middleware import ClarificationMiddleware
    from deerflow.agents.middlewares.dangling_tool_call_middleware import DanglingToolCallMiddleware
    from deerflow.agents.middlewares.terminal_response_middleware import TerminalResponseMiddleware
    from deerflow.tools.builtins.clarification_tool import ask_clarification_tool

    class LocalModel(BaseChatModel):
        payload: dict
        calls: int = 0

        @property
        def _llm_type(self):
            return "local-choice-probe"

        def bind_tools(self, tools, **kwargs):
            return self

        def _generate(self, messages, stop=None, run_manager=None, **kwargs):
            self.calls += 1
            action = {"id": "ask-1", "name": "ask_clarification", "args": self.payload}
            message = AIMessage(id="turn-1", content="", tool_calls=[action])
            return ChatResult(generations=[ChatGeneration(message=message)])

        async def _agenerate(self, messages, stop=None, run_manager=None, **kwargs):
            return self._generate(messages)

    rows = []
    for case in cases:
        ask_clarification_tool.args_schema.model_validate(case["input"])
        model = LocalModel(payload=copy.deepcopy(case["input"]))
        agent = create_agent(model=model, tools=[ask_clarification_tool], middleware=[
            DanglingToolCallMiddleware(), TerminalResponseMiddleware(), ClarificationMiddleware()
        ])
        messages = {"messages": [HumanMessage(content="Ask me to choose a preference.")]}
        config = {"recursion_limit": 8}
        result = (await agent.ainvoke(messages, config)) if mode == "async" else agent.invoke(messages, config)
        emitted = next(m for m in result["messages"] if isinstance(m, AIMessage)).tool_calls[0]["args"]
        replies = [m for m in result["messages"] if isinstance(m, ToolMessage)]
        response = replies[0]
        payload = response.artifact["human_input"]
        is_form = "fields" in emitted
        prefix = "/fields/0" if is_form else ""
        choices = select(emitted, prefix + "/options")
        observed = project(payload, {"mode": "/input_mode", "labels": prefix + "/options/*/label",
                                     "values": prefix + "/options/*/value"})
        observed.update(fallback_contains=[x in response.content for x in choices],
                        model_calls=model.calls, question_count=len(replies),
                        raw_card=payload, raw_fallback=response.content)
        if is_form:
            observed["field_type"] = select(payload, prefix + "/type")
        # Explicit free-text fallback means zero choices. Leave genuinely missing
        # observations missing if the workflow did not declare that fallback.
        if observed.get("mode") == "free_text" or observed.get("field_type") == "text":
            if observed.get("values") is None and observed.get("labels") is None:
                observed.update(labels=[], values=[])
        rows.append({"id": case["id"], "input": emitted, "observed": observed})
    return rows


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("out", type=Path)
    parser.add_argument("--rd", required=True, type=Path)
    args = parser.parse_args()
    sha = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    if sha != PIN or subprocess.check_output(["git", "status", "--porcelain"]):
        raise SystemExit("Run in a clean pinned upstream backend directory")
    args.out.mkdir(parents=True, exist_ok=False)
    review = Review.freeze(args.out / "plan.json", plan_id="deerflow-choice-fidelity",
                           revision="1", profile="generic", cases=requirements())
    print("Plan digest", review.pin, flush=True)
    rd = args.rd.resolve(strict=True)
    for mode in ("sync", "async"):
        rows = asyncio.run(collect(review.cases, mode))
        with (args.out / (mode + "-cases.json")).open("x", encoding="utf-8", newline="\n") as stream:
            json.dump(rows, stream, indent=2, ensure_ascii=False, allow_nan=False)
            stream.write("\n")
        run = review.record(args.out / (mode + ".json"), sha + "-" + mode, rows)
        report = review.verify(rd, run, args.out / mode, bundle=True)
        print(mode, report["candidate"]["counts"])
        for row in report["cases"]:
            print(row["id"], row["candidate"]["status"],
                  [check["id"] for check in row["candidate"]["checks"] if check["status"] != "PASS"])
        # An ordinary assertion would also detect option loss once someone
        # thought to write it. Count-only comparison misses type erasure.
        for exact in (False, True):
            mismatches = []
            for row in rows:
                original = row["input"]
                choices = original["fields"][0]["options"] if "fields" in original else original["options"]
                observed = row["observed"]["values"]
                if (choices != observed if exact else len(choices) != len(observed)):
                    mismatches.append(row["id"])
            print("Exact values" if exact else "Count only", mismatches)
    # Same upstream commit and requirements, two execution paths. Compare full
    # case rows (including raw artifacts), without envelope run names.
    subprocess.run([rd, "diff", "sync-cases.json", "async-cases.json", "--key", "id",
                    "--input-fields", "input", "--out-dir", "comparison", "--no-html"],
                   cwd=args.out, timeout=60, check=True)
    report = review.verify(rd, args.out / "async.json", args.out / "paired",
                           baseline=args.out / "sync.json", bundle=True)
    print("Paired", report["verdict"], report["exit_code"])


if __name__ == "__main__":
    main()
