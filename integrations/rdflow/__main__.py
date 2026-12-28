"""Convert an existing export to evidence. Does not run a graph or contact any service."""
import argparse
import sqlite3
import subprocess
import sys
from pathlib import Path

from .collectors import collect
from .review import Review, read_json
from .quick import quick


def main():
    if len(sys.argv) > 1 and sys.argv[1] in {"start", "test", "run"}:
        return quick(sys.argv[1:])
    p = argparse.ArgumentParser(description=__doc__, epilog=(
        "New workflow? Use start [--approval] to create accept.py, test to exercise a "
        "known fault and repair, or run for one real candidate. Each has --help."))
    for key in ("plan", "mapping", "source", "out"):
        p.add_argument("--" + key, type=Path, required=True)
    p.add_argument("--plan-sha256", required=True, help="Receiver's pinned digest")
    p.add_argument("--receipts", type=Path, help="Separate receiver JSON or SQLite snapshot")
    p.add_argument("--rd", type=Path, help="Also run the native verifier")
    p.add_argument("--out-dir", type=Path, help="Fresh report directory")
    p.add_argument("--baseline", type=Path)
    p.add_argument("--bundle", action="store_true", help="Include raw evidence")
    args = p.parse_args()
    if bool(args.rd) != bool(args.out_dir) or ((args.baseline or args.bundle) and not args.rd):
        p.error("Use --rd and --out-dir together for verification")
    try:
        review = Review.load(args.plan, args.plan_sha256)
        path = collect(review, read_json(args.mapping), args.source, args.out, receipts=args.receipts)
        if args.rd is None:
            print(f"Evidence only (not verified): {path}")
            return 0
        report = review.verify(args.rd, path, args.out_dir, baseline=args.baseline, bundle=args.bundle)
        print(f"{report['verdict']} | {args.out_dir / 'report.html'}")
        return report["exit_code"]
    except (OSError, ValueError, KeyError, TypeError, RuntimeError, sqlite3.Error, subprocess.TimeoutExpired) as error:
        p.error(str(error))


if __name__ == "__main__":
    raise SystemExit(main())
