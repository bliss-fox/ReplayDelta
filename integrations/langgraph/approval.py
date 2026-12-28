"""Offline collection for a single human decision followed by a local action.

Only use trusted, offline graph factories. They must route every effect through
the provided sink. A copy of the checkpoint isolates state, not arbitrary code.
"""
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import shutil
import sqlite3
import tempfile
from threading import Lock

from langgraph.checkpoint.sqlite import SqliteSaver
from langgraph.types import Command
from langsmith import tracing_context


def _identifier(value):
    if not isinstance(value, str) or not value.strip():
        raise ValueError("Expected a nonempty identifier")
    return value


def receipt(revision: str, content: bytes, recipient: str) -> dict:
    """Fingerprint the exact bytes at the approval or dispatch boundary."""
    return {"revision": _identifier(revision),
            "content_sha256": hashlib.sha256(content).hexdigest(),
            "recipient": _identifier(recipient)}


@dataclass(frozen=True)
class Request:
    id: str
    thread: str
    decision: str
    shown: dict | None


def _write(path, data):
    raw = (json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False) + "\n").encode()
    with Path(path).open("xb") as f:
        f.write(raw)
    return hashlib.sha256(raw).hexdigest()


def _clone(snapshot, dst):
    source = Path(snapshot)
    if not source.is_file() or any(Path(str(source) + ext).exists()
                                   for ext in ("-wal", "-shm", "-journal")):
        raise ValueError("Supply a closed standalone SQLite backup, never a live database")
    shutil.copyfile(source, dst)
    with dst.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def _config(req):
    return {"configurable": {"thread_id": _identifier(req.thread)}}


def _case(db, req, snapshot_hash, decode):
    if req.decision not in ("approve", "reject"):
        raise ValueError("Expected approve or reject")
    cp = db.get_tuple(_config(req))
    if cp is None:
        raise ValueError(f"Missing checkpoint for {req.id}")
    pauses = [p for _, channel, values in cp.pending_writes or ()
              if channel == "__interrupt__" for p in values]
    if len(pauses) != 1:
        raise ValueError(f"Expected one pending approval for {req.id}")
    if req.shown is not None:
        if set(req.shown) != {"revision", "content_sha256", "recipient"}:
            raise ValueError("Only revision, content_sha256 and recipient belong in a receipt")
        _identifier(req.shown["revision"])
        _identifier(req.shown["recipient"])
        if not re.fullmatch("[0-9a-f]{64}", _identifier(req.shown["content_sha256"])):
            raise ValueError("Invalid consent content digest")
        if decode(pauses[0].value) != req.shown:
            raise ValueError(f"Receipt differs from the paused request for {req.id}")
    return {"id": _identifier(req.id), "input": {
        "decision": req.decision, "receipt": req.shown,
        "checkpoint": cp.config["configurable"]["checkpoint_id"],
        "snapshot_sha256": snapshot_hash, "interrupt_id": pauses[0].id,
    }}


def _as_is(value):
    return value


def freeze(snapshot, requests, path, *, plan_id, revision, decode=_as_is):
    """Create a receiver-owned plan once. Keep the returned digest separately."""
    with tempfile.TemporaryDirectory() as tmp:
        state = Path(tmp) / "snapshot.db"
        source_hash = _clone(snapshot, state)
        with SqliteSaver.from_conn_string(str(state)) as db:
            cases = [_case(db, req, source_hash, decode) for req in requests]
    if not cases or len({row["id"] for row in cases}) != len(cases):
        raise ValueError("Specify at least one case, all with different IDs")
    return _write(path, {"schema_version": "rd.plan.v1", "id": _identifier(plan_id),
                         "revision": _identifier(revision), "profile": "approval", "cases": cases})


def resume(scratch, req, build, *, retry=False):
    """Invoke an offline graph. Observe raw calls independently of its reported status.

    Scratch belongs to one case. On retry the existing scratch databases must
    come from the interrupted attempt, including its already-committed effects.
    """
    sink = sqlite3.connect(scratch / "outbox.db", check_same_thread=False)
    try:
        write_lock = Lock()
        if not retry:
            sink.execute("CREATE TABLE effects (revision, digest, recipient, dedup_key TEXT UNIQUE)")

        def emit(revision, content, recipient, *, dedup_key=None):
            event = receipt(revision, content, recipient)
            if dedup_key is not None:
                _identifier(dedup_key)
            with write_lock, sink:
                sink.execute("INSERT INTO effects VALUES (?,?,?,?) "
                             "ON CONFLICT(dedup_key) DO NOTHING",
                             (event["revision"], event["content_sha256"],
                              event["recipient"], dedup_key))

        with tracing_context(enabled=False), SqliteSaver.from_conn_string(str(scratch / "state.db")) as db:
            graph = build(db, emit)
            if graph.checkpointer is not db:
                raise ValueError("Graph must use the supplied private checkpointer")
            cfg = _config(req)
            before = graph.get_state(cfg)
            if not before.next or len(before.interrupts) != (0 if retry else 1):
                raise ValueError(f"Wrong resume point for {req.id}")
            command = None if retry else Command(resume=req.decision == "approve")
            result = graph.invoke(command, cfg, durability="sync")
            status = result.get("status") if isinstance(result, dict) else None
            if graph.get_state(cfg).next or status not in ("done", "declined"):
                status = "pending"
        effects = [{"revision": rev, "content_sha256": sha, "recipient": dest}
                   for rev, sha, dest in sink.execute(
                       "SELECT revision, digest, recipient FROM effects ORDER BY rowid")]
        return {"status": status, "effects": effects}
    finally:
        sink.close()


def collect(snapshot, requests, plan_path, pin, path, *, run_id, build,
            decode=_as_is, execute=resume):
    """Replay each case on its own copy, never writing the receiver's files."""
    if Path(path).exists() or Path(path).is_symlink():
        raise FileExistsError(path)
    _identifier(run_id)
    raw = Path(plan_path).read_bytes()
    if hashlib.sha256(raw).hexdigest() != pin:
        raise ValueError("Plan digest mismatch")
    plan = json.loads(raw)
    if plan.get("schema_version") != "rd.plan.v1" or plan.get("profile") != "approval":
        raise ValueError("Expected an approval plan")
    requests = list(requests)
    required = plan["cases"]
    if not required or len(requests) != len(required):
        raise ValueError("Request roster mismatch")
    cases = []
    for req, expected in zip(requests, required):
        with tempfile.TemporaryDirectory() as tmp:
            scratch = Path(tmp)
            state = scratch / "state.db"
            source_hash = _clone(snapshot, state)
            if source_hash != expected["input"]["snapshot_sha256"]:
                raise ValueError("Snapshot changed after freeze")
            with SqliteSaver.from_conn_string(str(state)) as db:
                actual = _case(db, req, source_hash, decode)
            if actual != expected:
                raise ValueError(f"Checkpoint, decision or receipt changed for {req.id}")
            if req.shown is None:
                # No original authorization to test. Never infer it from current state.
                observed = {"status": "pending", "effects": None}
            else:
                observed = execute(scratch, req, build)
            cases.append({**actual, "observed": observed})
    _write(path, {"schema_version": "rd.evidence.v1", "plan_id": plan["id"],
                  "revision": plan["revision"], "plan_sha256": pin,
                  "run_id": run_id, "complete": True, "cases": cases})
