"""Time one fresh local integration, including failures and human pauses."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import time


def require(test, message):
    if not test:
        raise ValueError(message)


def verified_proof(root, output):
    part = Path(output)
    dest = (root / part).resolve(strict=True)
    require(not part.anchor and dest.is_relative_to(root), "OUT must be inside NAME")
    proof = json.loads((dest / "proof.json").read_bytes())
    pin = proof["plan_sha256"]
    require(proof["schema_version"] == "rd.proof.v1" and proof["outcome"] == "VERIFIED"
            and re.fullmatch("[a-f0-9]{64}", pin), "Expected a verified proof and plan digest")
    for stage, verdict in (("fault", "FAIL"), ("fixed", "PASS")):
        case = dest / stage
        report = json.loads((case / "report.json").read_bytes())
        require(report["verdict"] == verdict and report["plan"]["sha256"] == pin,
                f"Wrong verdict or plan for {stage}")
        require((case / "bundle").is_dir(), f"Missing {stage} evidence bundle")
        if stage == "fixed":
            relations = {row["relation"] for row in report["cases"]}
            require({"RECOVERED", "BOTH_PASS"} <= relations, "Missing repair or passing control")
    return {"out": dest.relative_to(root).as_posix(), "plan_sha256": pin}


def record(args):
    parent = Path(__file__).resolve().parent
    require(re.fullmatch("[A-Za-z0-9_-][A-Za-z0-9._-]*", args.name), "Use a simple trial name")
    root = parent / args.name
    journal = root / "timing.jsonl"
    entry = {"event": args.event}
    if args.event == "start":
        root.mkdir()
        history = []
    else:
        require(root.resolve(strict=True) == root, "Trial must be a local directory")
        history = [json.loads(line) for line in journal.read_bytes().splitlines()]
        require(history and history[0]["event"] == "start", "Missing start")
        require(history[-1]["event"] != "stop", "Already finished")
        if args.event == "mark":
            entry["text"] = args.text
        else:
            entry.update(verified_proof(root, args.out))
    stamp = time.perf_counter_ns()
    require(not history or stamp >= history[-1]["perf_counter_ns"], "Clock reset")
    elapsed = (stamp - history[0]["perf_counter_ns"]) / 1e9 if history else 0.0
    entry.update(utc=datetime.now(timezone.utc).isoformat(), perf_counter_ns=stamp,
                 elapsed_seconds=elapsed)
    with journal.open("a" if history else "x", encoding="utf-8", newline="\n") as stream:
        stream.write(json.dumps(entry, ensure_ascii=False) + "\n")
    print(json.dumps(entry))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name")
    commands = parser.add_subparsers(required=True, dest="event")
    commands.add_parser("start")
    commands.add_parser("mark").add_argument("text")
    commands.add_parser("stop").add_argument("out")
    try:
        record(parser.parse_args())
    except (OSError, KeyError, TypeError, ValueError) as exc:
        parser.error(str(exc))
