"""Read-only collectors. No requests are sent and no tool commands are evaluated."""
from __future__ import annotations

from contextlib import closing
from dataclasses import dataclass
from pathlib import Path
import re
import sqlite3

from .review import digest, label, read_json, status


@dataclass(frozen=True)
class FileSnapshot:
    """Capture file digests under an isolated root. Literal text is opt-in."""
    hashes: dict
    texts: dict | None

    @classmethod
    def take(cls, root, pattern="**/*", *, text=False):
        root = Path(root).resolve(strict=True)
        if not root.is_dir() or ".." in Path(pattern).parts or Path(pattern).anchor:
            raise ValueError("Expected a directory and a relative glob")
        hashes, texts = {}, {} if text else None
        for file in sorted(root.glob(pattern)):
            if file.is_symlink() or not file.resolve().is_relative_to(root):
                raise ValueError("Follow only regular files inside the observation root")
            if file.is_dir():
                continue
            if not file.is_file():
                raise ValueError("Non-regular file in observation scope")
            name = file.relative_to(root).as_posix()
            raw = file.read_bytes()
            hashes[name] = digest(raw)
            if text:
                texts[name] = raw.decode("utf-8").replace("\r\n", "\n").replace("\r", "\n")
        return cls(hashes, texts)

    def changes(self, after, *, reported=None):
        changed = {k for k in self.hashes.keys() | after.hashes.keys()
                   if self.hashes.get(k) != after.hashes.get(k)}
        result = {"changed": sorted(changed)}
        if reported is not None:
            claimed = {Path(name).as_posix() for name in reported}
            result.update(reported=sorted(claimed), unreported=sorted(changed - claimed))
        if after.texts is not None:
            result["after"] = after.texts
        return result


def select(value, path):
    """JSON Pointer with /* for arrays. A missing path raises KeyError, even in a list."""
    if not isinstance(path, str) or not path.startswith("/") or re.search(r"~(?![01])", path):
        raise ValueError("Expected a pointer starting with /")
    tokens = [s.replace("~1", "/").replace("~0", "~") for s in path[1:].split("/")]

    def walk(item, pos):
        if pos == len(tokens):
            return item
        token = tokens[pos]
        if isinstance(item, list):
            if token == "*":
                return [walk(row, pos + 1) for row in item]
            if not re.fullmatch(r"0|[1-9][0-9]*", token) or len(token) > 18 or int(token) >= len(item):
                raise KeyError(path)
            return walk(item[int(token)], pos + 1)
        if isinstance(item, dict) and token in item:
            return walk(item[token], pos + 1)
        raise KeyError(path)
    return walk(value, 0)


def project(value, fields):
    if not isinstance(fields, dict) or not fields:
        raise ValueError("Declare at least one observed field")
    result = {}
    for name, path in fields.items():
        try:
            result[label(name)] = select(value, path)
        except KeyError:
            # An incomplete projection is missing, never a list of invented nulls.
            continue
    return result


def _only(obj, names):
    if not isinstance(obj, dict) or obj.keys() - set(names):
        raise ValueError("Unexpected mapping fields")


def _scope(document, pin, run_id):
    if document["plan_sha256"] != pin or document["run_id"] != run_id:
        raise ValueError("Wrong plan or run in capture")


def _event_log(path, spec, pin, run_id):
    """Read a completed receiver export, never treating an HTTP 202 as delivery."""
    doc = read_json(path)
    _scope(doc, pin, run_id)
    if doc["kind"] != spec["kind"] or not isinstance(doc["cases"], list):
        raise ValueError("Wrong receipt type or case list")
    fields = spec["fields"]
    if not isinstance(fields, dict) or set(fields) != {"revision", "recipient", "content_sha256", "committed"}:
        raise ValueError("Map committed, revision, recipient, content_sha256")
    ledger = {}
    for row in doc["cases"]:
        key = label(row["id"])
        if key in ledger:
            raise ValueError("Duplicate receipt group")
        events = row.get("events")
        if not isinstance(events, list) or row.get("complete") is not True:
            ledger[key] = None
            continue
        effects = [project(event, fields) for event in events]
        confirmed = all(len(e) == len(fields) and e.pop("committed") is True for e in effects)
        ledger[key] = effects if confirmed else None
    return ledger, doc.get("complete") is True


def _sqlite_log(path, pin, run_id):
    """Two fixed tables or views in a closed receiver snapshot. No caller SQL."""
    source = Path(path).resolve(strict=True)
    if not source.is_file() or any(Path(str(source) + suffix).exists()
                                   for suffix in ("-wal", "-shm", "-journal")):
        raise ValueError("Provide a closed standalone SQLite snapshot")
    scope = (pin, run_id)
    # A view may inherit NOCASE or numeric affinity. Match literal text only.
    where = (" WHERE typeof(plan_sha256)='text' AND +plan_sha256 COLLATE BINARY=?"
             " AND typeof(run_id)='text' AND +run_id COLLATE BINARY=?")
    ledger = {}
    with closing(sqlite3.connect(source.as_uri() + "?mode=ro&immutable=1", uri=True)) as db:
        db.execute("PRAGMA trusted_schema=OFF")
        for key, complete in db.execute(
                "SELECT case_id, complete FROM rd_coverage" + where, scope):
            if label(key) in ledger:
                raise ValueError("Duplicate coverage")
            ledger[key] = [] if complete == 1 else None
        for key, rev, recipient, sha in db.execute(
                "SELECT case_id, revision, recipient, content_sha256 FROM rd_effects" + where +
                " ORDER BY case_id, revision, recipient, content_sha256",
                scope):
            if key not in ledger:
                raise ValueError("Effect has no coverage record")
            if ledger[key] is not None:
                ledger[key].append(dict(revision=rev, recipient=recipient, content_sha256=sha))
    return ledger, bool(ledger)


def collect(review, mapping, source, out, *, receipts=None):
    """Map actual inputs and observations. Unconfirmed coverage cannot clear a gate."""
    _only(mapping, ("schema_version", "id", "input", "observed", "statuses", "receipts"))
    if mapping["schema_version"] != "rd.mapping.v1":
        raise ValueError("Expected rd.mapping.v1")
    raw = read_json(source)
    run_id = label(raw["run_id"])
    _scope(raw, review.pin, run_id)
    complete = raw.get("complete") is True
    if not isinstance(raw["records"], list):
        raise ValueError("Expected a records array")
    spec = mapping.get("receipts")
    fields = mapping["observed"]
    ledger = None
    if spec is not None:
        if receipts is None or "effects" in fields or Path(source).samefile(receipts):
            raise ValueError("Specify a separate receipt source, without effects in the run mapping")
        if spec["kind"] == "sqlite":
            _only(spec, ("kind",))
            ledger, closed = _sqlite_log(receipts, review.pin, run_id)
        elif spec["kind"] in ("http", "tool"):
            _only(spec, ("kind", "fields"))
            ledger, closed = _event_log(receipts, spec, review.pin, run_id)
        else:
            raise ValueError("Unsupported receipt source")
        complete = complete and closed
    elif receipts is not None or review._plan()["profile"] == "approval":
        raise ValueError("Approval capture needs a receiver mapping and separate receipts")
    rows = []
    for record in raw["records"]:
        key = label(select(record, mapping["id"]))
        inputs = select(record, mapping["input"])
        observed = project(record, fields)
        if "statuses" in mapping:
            observed["status"] = status(observed.get("status"), mapping["statuses"])
        if ledger is not None:
            observed["effects"] = ledger.get(key)
        rows.append(dict(id=key, input=inputs, observed=observed))
    if ledger is not None and ledger.keys() - {row["id"] for row in rows}:
        complete = False
    return review.record(out, run_id, rows, complete=complete)
