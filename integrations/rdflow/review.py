"""Build evidence in a trusted collector, then delegate all verdicts to ReplayDelta."""
from __future__ import annotations

from copy import deepcopy
from dataclasses import dataclass
from decimal import Decimal
import hashlib
import json
import math
from pathlib import Path
import subprocess


def digest(raw: bytes) -> str:
    return hashlib.sha256(raw).hexdigest()


def _unique(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError("Duplicate JSON key")
        obj[key] = value
    return obj


def _number(text):
    value = float(text)
    if not math.isfinite(value) or Decimal(text) != Decimal(str(value)):
        raise ValueError("Use native verify for numbers outside the collector's precision")
    return value


def read_json(path):
    return json.loads(Path(path).read_bytes().decode("utf-8"), object_pairs_hook=_unique,
                      parse_float=_number, parse_constant=_number)


def _write(path, doc):
    raw = (json.dumps(doc, ensure_ascii=False, indent=2, allow_nan=False) + "\n").encode()
    with Path(path).open("xb") as f:
        f.write(raw)
    return digest(raw)


def label(value):
    if not isinstance(value, str) or not value.strip() or any(ord(c) < 32 or ord(c) == 127 for c in value):
        raise ValueError("Expected a nonempty label")
    return value


def receipt(revision, content: bytes, recipient):
    return {"revision": label(revision), "content_sha256": digest(content),
            "recipient": label(recipient)}


def status(value, mapping):
    if not isinstance(mapping, dict) or any(v not in ("done", "declined", "pending") for v in mapping.values()):
        raise ValueError("Statuses map to done, declined or pending")
    return mapping.get(value, "pending") if isinstance(value, str) else "pending"


def approval_cases(key, checkpoint, shown, *, business_id=None, **context):
    if {"decision", "receipt"} & context.keys():
        raise ValueError("Context cannot override approval fields")
    cases = []
    for decision in ("approve", "reject"):
        inputs = dict(checkpoint=label(checkpoint), receipt=shown, decision=decision, **context)
        row = {"id": f"{label(key)}-{decision}", "input": inputs}
        if business_id is not None:
            row["business_id"] = label(business_id)
        cases.append(row)
    return cases


def equal_checks(**fields):
    return [{"id": label(k), "path": "/" + k.replace("~", "~0").replace("/", "~1"),
             "equals": v} for k, v in fields.items()]


@dataclass(frozen=True)
class Review:
    path: Path
    pin: str

    @classmethod
    def freeze(cls, path, *, plan_id, revision, profile, cases):
        rows = [deepcopy(row) for row in cases]
        if profile not in ("approval", "generic") or not rows:
            raise ValueError("Expected an approval or generic plan with cases")
        if len({label(row["id"]) for row in rows}) != len(rows):
            raise ValueError("Duplicate case ID")
        doc = dict(schema_version="rd.plan.v1", id=label(plan_id), revision=label(revision),
                   profile=profile, cases=rows)
        return cls(Path(path).resolve(), _write(path, doc))

    @classmethod
    def load(cls, path, pin):
        review = cls(Path(path).resolve(strict=True), pin)
        review._plan()
        return review

    def _plan(self):
        raw = self.path.read_bytes()
        if digest(raw) != self.pin:
            raise ValueError("Plan digest mismatch")
        plan = json.loads(raw.decode("utf-8"), object_pairs_hook=_unique,
                          parse_float=_number, parse_constant=_number)
        if not isinstance(plan, dict) or plan.get("schema_version") != "rd.plan.v1":
            raise ValueError("Unsupported plan")
        return plan

    @property
    def cases(self):
        return self._plan()["cases"]

    def capture(self, path, run_id, observe, *, repeats=1):
        """Invoke a trusted callback(case) -> (actual_input, observed) per case.

        Repetitions are a deterministic control. Persist nothing on disagreement.
        """
        if type(repeats) is not int or repeats < 1:
            raise ValueError("Expected a positive repeat count")
        if Path(path).exists() or Path(path).is_symlink():
            raise FileExistsError(path)
        original = None
        for _ in range(repeats):
            rows = []
            for case in self.cases:
                key = case["id"]
                actual, observed = deepcopy(observe(case))
                rows.append(dict(id=key, input=actual, observed=observed))
            raw = json.dumps(rows, sort_keys=True, allow_nan=False)
            if original is not None and raw != original:
                raise ValueError("Observations differed between repetitions")
            original = raw
        return self.record(path, run_id, rows)

    def record(self, path, run_id, rows, *, complete=True):
        # Caller supplies observed inputs. Do not fill missing rows or inputs from
        # the plan. The verifier needs to distinguish coverage gaps from changes.
        items = [deepcopy(row) for row in rows]
        plan = self._plan()
        if not isinstance(complete, bool):
            raise ValueError("Completion must be a boolean")
        _write(path, dict(schema_version="rd.evidence.v1", plan_id=plan["id"],
                          revision=plan["revision"], plan_sha256=self.pin,
                          run_id=label(run_id), complete=complete, cases=items))
        return Path(path)

    def verify(self, rd, candidate, out_dir, *, baseline=None, bundle=False):
        self._plan()
        cmd = [rd, "verify", "--plan", self.path, "--plan-sha256", self.pin,
               "--candidate", candidate, "--out-dir", out_dir]
        if baseline is not None:
            if Path(candidate).samefile(baseline):
                raise ValueError("Use distinct baseline and candidate files")
            cmd.extend(["--baseline", baseline])
        if bundle:
            cmd.append("--bundle")
        proc = subprocess.run(cmd, capture_output=True, timeout=120)
        if proc.returncode not in (0, 11, 12):
            raise RuntimeError(proc.stderr.decode("utf-8", errors="replace").strip())
        report = read_json(Path(out_dir) / "report.json")
        if report["exit_code"] != proc.returncode or report["plan"]["sha256"] != self.pin:
            raise RuntimeError("Output disagrees with the native verifier")
        return report
