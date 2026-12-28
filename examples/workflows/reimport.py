"""Cross-check a finished SDK or Pydantic AI trial from its closed per-case inboxes.

The original file supplies only case IDs, actual inputs and terminal statuses to
the mapper. Read every action again from the corresponding SQLite file. Only
the driver knows when a case is closed. Never apply this assumption to live data.
"""
import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3

from rdflow import Review, collect

MAPPING = {"schema_version": "rd.mapping.v1", "id": "/id", "input": "/input",
           "observed": {"status": "/state"}, "receipts": {"kind": "sqlite"}}


def reimport(review, trace, out):
    side = trace["run_id"]
    source = {key: trace[key] for key in ("run_id", "plan_sha256", "complete")}
    source["records"] = []
    db_path = out / f"{side}.sqlite"
    with closing(sqlite3.connect(db_path)) as db, db:
        db.execute("CREATE TABLE rd_coverage(plan_sha256, run_id, case_id, complete)")
        db.execute("CREATE TABLE rd_effects(plan_sha256, run_id, case_id, revision, recipient, content_sha256)")
        for row in trace["cases"]:
            case = row["id"]
            source["records"].append(dict(id=case, input=row["input"], state=row["observed"]["status"]))
            inbox = review.path.parent / f"{side}-{case}.db"
            if inbox.parent != review.path.parent or not inbox.is_file() or inbox.is_symlink():
                raise ValueError("Expected a closed local inbox for each case")
            scope = (review.pin, side, case)
            with closing(sqlite3.connect(inbox.as_uri() + "?mode=ro", uri=True)) as sink:
                for effect in sink.execute("SELECT revision, recipient, digest FROM effects"):
                    db.execute("INSERT INTO rd_effects VALUES (?,?,?,?,?,?)", (*scope, *effect))
                db.execute("INSERT INTO rd_coverage VALUES (?,?,?,1)", scope)
    sender = out / f"{side}.source.json"
    sender.write_text(json.dumps(source), encoding="utf-8")
    evidence = collect(review, MAPPING, sender, out / f"{side}.json", receipts=db_path)
    rows = json.loads(evidence.read_bytes())["cases"]
    for original, actual in zip(trace["cases"], rows, strict=True):
        if original["observed"]["effects"] != actual["observed"]["effects"]:
            raise ValueError(f"Receipt mismatch for {actual['id']}")
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trial", type=Path)
    parser.add_argument("kind", choices=["sdk", "pydantic"])
    parser.add_argument("rd", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    args.out.mkdir(parents=True)
    sdk = args.kind == "sdk"
    stem = "approval" if sdk else "plan"
    sides = ("old", "new") if sdk else ("plain", "keyed")
    review = Review.load(args.trial / f"{stem}.json", (args.trial / f"{stem}.pin").read_text().strip())
    baseline = None
    for side in sides:
        trace = json.loads((args.trial / (("approval-" if sdk else "") + side + ".json")).read_bytes())
        if trace["run_id"] != side:
            raise ValueError("Unexpected run ID")
        candidate = reimport(review, trace, args.out)
        result = review.verify(args.rd, candidate, args.out / side, baseline=baseline, bundle=True)
        if not sdk or baseline:
            folder = "approval" if sdk else side
            direct = json.loads((args.trial / folder / "report.json").read_bytes())
            for key in ("verdict", "cases", "routes", "triage"):
                if result[key] != direct[key]:
                    raise ValueError(f"Report differs at {key}")
        print(args.kind, side, len(result["cases"]), result["verdict"])
        baseline = candidate


if __name__ == "__main__":
    main()
