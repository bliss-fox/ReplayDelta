"""First acceptance for a trusted, local workflow. All verdicts come from native verify."""
from __future__ import annotations

import argparse
from copy import deepcopy
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory, mkdtemp

from .review import Review, approval_cases, digest, equal_checks, label

_GENERIC = '''"""Local example. Replace the cases and observe() with your isolated workflow."""
from rdflow import Gate

gate = Gate("routing")
gate.expect("billing", {"topic": "invoice"}, queue="finance")
gate.expect("help", {"topic": "access"}, queue="support")
gate.challenge("billing", "queue")  # The one check that must fail in the fault run.


def observe(case_id, request, fault):
    # Use this flag to change workflow behavior, never to rewrite captured results.
    routes = {"invoice": "support" if fault else "finance", "access": "support"}
    topic = request["topic"]
    return {"topic": topic}, {"queue": routes[topic]}
'''

_APPROVAL = '''"""Local example. Replace delivery with your isolated workflow and trusted receiver."""
from rdflow import Gate, receipt

gate = Gate("notice")
gate.approval("send", "pause-1", receipt("R1", b"notice", "ops"), business_id="DOC-1")
gate.challenge("send-approve", "effect_count")


def observe(case_id, request, fault):
    # Read the actual checkpoint, decision and displayed receipt from your application.
    action = receipt("R1", b"notice", "ops")
    decision = request["decision"]
    inbox = []
    if decision == "approve":
        inbox.append(action)
        if fault:
            inbox.append(action)  # Simulated retry at the receiver.
    actual = {"checkpoint": "pause-1", "decision": decision, "receipt": action}
    return actual, {"status": "done" if decision == "approve" else "declined", "effects": inbox}
'''


class Gate:
    """Describe requirements before observing any output."""

    def __init__(self, name, *, revision="1"):
        self.name = label(name)
        self.revision = label(revision)
        self._profile = None
        self._cases = []
        self._challenge = None

    def _add(self, profile, rows):
        if self._profile and self._profile != profile:
            raise ValueError("Use separate gates for generic checks and approvals")
        self._profile = profile
        self._cases.extend(deepcopy(rows))

    def expect(self, case_id, inputs, **expected):
        if not isinstance(inputs, dict) or not expected or any(v is None for v in expected.values()):
            raise ValueError("Provide input fields and at least one non-null expectation")
        self._add("generic", [dict(id=label(case_id), input=inputs, checks=equal_checks(**expected))])

    def approval(self, key, checkpoint, shown, *, business_id=None, **context):
        self._add("approval", approval_cases(key, checkpoint, shown, business_id=business_id, **context))

    def challenge(self, case_id, check_id):
        if self._challenge is not None:
            raise ValueError("Choose one failing case and check for the first test")
        self._challenge = label(case_id), label(check_id)

    def freeze(self, path, *, challenge=False):
        if challenge:
            if not self._challenge or len(self._cases) < 2:
                raise ValueError("test needs gate.challenge(case_id, check_id) and at least one other case")
            case, check = self._challenge
            target = next((row for row in self._cases if row["id"] == case), None)
            if not target:
                raise ValueError(f"Unknown challenge case {case}")
            if self._profile == "approval":
                checks = {"completion", "effect_count"}
                if target["input"]["decision"] == "approve":
                    checks.update(("revision", "recipient", "content_sha256"))
            else:
                checks = {c["id"] for c in target["checks"]}
            if check not in checks:
                raise ValueError(f"Unknown challenge check {check} in {case}")
        return Review.freeze(path, plan_id=self.name, revision=self.revision,
                             profile=self._profile, cases=self._cases)


def _binary(path):
    name = "replaydelta.exe" if os.name == "nt" else "replaydelta"
    chosen = path or os.environ.get("REPLAYDELTA_EXE")
    if not chosen:
        archive = getattr(__loader__, "archive", None)
        sibling = Path(archive).resolve().with_name(name) if archive else None
        chosen = sibling if sibling and sibling.is_file() else shutil.which(name)
    if not chosen or not Path(chosen).is_file():
        raise ValueError(f"Cannot find {name}. Put it beside rdflow.pyz or supply --rd PATH")
    return Path(chosen).resolve()


def _capture(review, observe, folder, stage):
    def one(case):
        try:
            actual, observed = observe(case["id"], case["input"], stage == "fault")
            if not isinstance(actual, dict) or not isinstance(observed, dict):
                raise TypeError("Return two dictionaries, actual input and observed result")
            return actual, observed
        except (Exception, SystemExit) as error:
            raise RuntimeError(f"{stage} / {case['id']} failed in observe(): {error}") from error

    return review.capture(folder / (stage + ".json"), stage, one)


def _recheck(rd, folder, review, report):
    with TemporaryDirectory() as scratch:
        result = subprocess.run([rd, "verify", "--recheck", folder / "bundle",
                                 "--plan-sha256", review.pin, "--out-dir", scratch, "--bundle"],
                                capture_output=True, timeout=120)
        if result.returncode != report["exit_code"]:
            raise RuntimeError("Offline verification disagreed: " +
                               result.stderr.decode("utf-8", errors="replace").strip())
        for name in ("report.json", "report.html"):
            if (Path(scratch) / name).read_bytes() != (folder / name).read_bytes():
                raise RuntimeError(f"Offline verification produced different {name}")


def _show(stage, folder, report):
    print(f"{stage}: {report['verdict']} | {folder / 'report.html'}")
    for row in report["cases"]:
        side = row["candidate"]
        if side["status"] != "PASS":
            details = [f"{c['id']} ({c['reason']})" for c in side["checks"] if c["status"] != "PASS"]
            print(f"  {row['id']} {side['status']}: {', '.join(details or side['issues'])}")


def _check_fault(report, challenge):
    case, check = challenge
    failures = []
    for row in report["cases"]:
        side = row["candidate"]
        if side["status"] != ("FAIL" if row["id"] == case else "PASS"):
            raise ValueError(f"Expected only {case}/{check} to fail. See {row['id']} above")
        failures.extend((row["id"], item["id"]) for item in side["checks"] if item["status"] != "PASS")
    if report["exit_code"] != 11 or failures != [challenge]:
        raise ValueError(f"Expected only {case}/{check} to fail, observed {failures}")


def _execute(args):
    rd = _binary(args.rd)
    script = args.script.resolve(strict=True)
    if script.suffix != ".py":
        raise ValueError("Provide a trusted local .py adapter")
    if args.out and (args.out.exists() or args.out.is_symlink()):
        raise ValueError(f"{args.out} exists. Choose a fresh --out or omit it")
    source = script.read_bytes()
    if not args.demo and source.decode("utf-8-sig").replace("\r\n", "\n").strip() in (
            _GENERIC.strip(), _APPROVAL.strip()):
        raise ValueError("Unedited example. Connect your workflow first or add --demo for a practice run")
    # An adapter can import helpers next to it. Keep the kit and installed
    # packages ahead of local files such as an adapter named haystack.py.
    previous_path, previous_argv = sys.path[:], sys.argv
    sys.path.append(str(script.parent))
    sys.argv = [str(script)]
    try:
        return _drive(args, rd, script, digest(source))
    finally:
        sys.path[:] = previous_path
        sys.argv = previous_argv


def _drive(args, rd, script, script_pin):
    try:
        namespace = runpy.run_path(str(script))
    except (Exception, SystemExit) as error:
        raise RuntimeError(f"Cannot load {script}: {error}") from error
    gate, observe = namespace.get("gate"), namespace.get("observe")
    if not isinstance(gate, Gate) or not callable(observe):
        raise ValueError("Define gate = Gate(...) and observe(case_id, request, fault). Try rdflow start")
    root = args.out.resolve() if args.out else Path(mkdtemp(prefix="accept-", dir=Path.cwd())).resolve()
    if args.out:
        root.mkdir(parents=True, exist_ok=False)
    test = args.command == "test"
    challenge = gate._challenge
    review = gate.freeze(root / "plan.json", challenge=test)
    if args.plan_sha256 is not None and args.plan_sha256 != review.pin:
        raise ValueError("Plan digest differs from the receiver pin. No observations were requested")
    (root / "plan.sha256").write_text(review.pin + "\n", encoding="ascii")
    print(f"Local evidence: {root}\nPlan SHA-256: {review.pin}", flush=True)
    if not test:
        candidate = _capture(review, observe, root, "candidate")
        report = review.verify(rd, candidate, root / "review", bundle=args.bundle)
        _show("DEMO" if args.demo else "candidate", root / "review", report)
        return report["exit_code"]

    fault = _capture(review, observe, root, "fault")
    fault_pin = digest(fault.read_bytes())
    before = review.verify(rd, fault, root / "fault", bundle=True)
    _show("fault", root / "fault", before)
    _check_fault(before, challenge)
    fixed = _capture(review, observe, root, "fixed")
    if digest(fault.read_bytes()) != fault_pin or digest(script.read_bytes()) != script_pin:
        raise ValueError("Fault evidence or adapter changed during test")
    after = review.verify(rd, fixed, root / "fixed", baseline=fault, bundle=True)
    _show("fixed", root / "fixed", after)
    if after["exit_code"] != 0 or any(
            row["relation"] != ("RECOVERED" if row["id"] == challenge[0] else "BOTH_PASS")
            for row in after["cases"]):
        raise ValueError("Repair must recover the declared check and preserve all other cases")
    for stage, result in (("fault", before), ("fixed", after)):
        _recheck(rd, root / stage, review, result)
    if (digest(review.path.read_bytes()) != review.pin or
            (root / "plan.sha256").read_text(encoding="ascii").strip() != review.pin or
            before["candidate"]["sha256"] != fault_pin or
            after["baseline"]["sha256"] != fault_pin or
            after["candidate"]["sha256"] != digest(fixed.read_bytes())):
        raise ValueError("Captured evidence or plan binding changed during test")
    if args.demo:
        print("DEMO | Practice run completed. No proof issued. Connect a real workflow next.")
        return 0
    proof = dict(schema_version="rd.proof.v1", outcome="VERIFIED", plan_sha256=review.pin,
                 adapter_sha256=script_pin, challenge=dict(case=challenge[0], check=challenge[1]),
                 cases=len(after["cases"]), offline_rechecks=2,
                 fault_sha256=fault_pin, fixed_sha256=digest(fixed.read_bytes()))
    with (root / "proof.json").open("x", encoding="utf-8") as f:
        json.dump(proof, f, indent=2)
    print(f"VERIFIED | {challenge[0]}/{challenge[1]} recovered | 2 offline rechecks | {root / 'proof.json'}")
    return 0


def quick(argv):
    command = argv[0]
    parser = argparse.ArgumentParser(prog=f"rdflow {command}", description={
        "start": "Create a small editable workflow adapter.",
        "run": "Run a trusted local adapter once and return the native verdict. Stores raw local evidence.",
        "test": "Check one declared fault, repair and offline replays. Runs trusted code and saves raw bundles.",
    }[command])
    parser.add_argument("script", nargs="?", type=Path, default=Path("accept.py"))
    if command == "start":
        parser.add_argument("--approval", action="store_true", help="Create paired approval and rejection cases")
    else:
        parser.add_argument("--rd", type=Path, help="Path to the native executable")
        parser.add_argument("--out", type=Path, help="New private output directory (default: accept-*)")
        parser.add_argument("--plan-sha256", help="Require a previously recorded receiver plan digest")
        parser.add_argument("--demo", action="store_true", help="Practice only. Never issue a proof")
        if command == "run":
            parser.add_argument("--bundle", action="store_true", help="Save an offline evidence bundle")
    args = parser.parse_args(argv[1:])
    try:
        if command == "start":
            with args.script.open("x", encoding="utf-8", newline="\n") as f:
                f.write(_APPROVAL if args.approval else _GENERIC)
            print(f"Created {args.script}. Replace the example with your isolated workflow, then use test.")
            return 0
        args.command = command
        return _execute(args)
    except (OSError, ValueError, TypeError, KeyError, RuntimeError, ImportError, SyntaxError,
            subprocess.TimeoutExpired) as error:
        parser.error(str(error))
