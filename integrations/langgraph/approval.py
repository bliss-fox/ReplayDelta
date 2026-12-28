"""Offline collection for a single human decision followed by a local action.

Only use trusted, offline graph factories. They must route every effect through
the provided sink. A copy of the checkpoint isolates state, not arbitrary code.
"""
from dataclasses import asdict, dataclass
import hashlib
import json
import multiprocessing
import os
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
class ToolApproval:
    """A one-action decisions batch with one matching ToolMessage."""
    name: str
    call_id: str

    def validate(self, pause, messages, decision):
        _identifier(self.name)
        _identifier(self.call_id)
        actions = pause.get("action_requests") if isinstance(pause, dict) else None
        if (not isinstance(actions, list) or len(actions) != 1 or not isinstance(actions[0], dict)
                or actions[0].get("name") != self.name or not isinstance(actions[0].get("args"), dict)):
            raise ValueError("Expected one matching action request")
        configs = pause.get("review_configs")
        if configs is not None and (not isinstance(configs, list) or len(configs) != 1
                                    or not isinstance(configs[0], dict)
                                    or configs[0].get("action_name") != self.name
                                    or decision not in configs[0].get("allowed_decisions", [])):
            raise ValueError("Decision unavailable for this action")
        # Delta checkpoints may omit messages from the raw channel snapshot.
        # In that case resume() checks the reconstructed graph before invoking it.
        if messages is not None:
            self.check_turn(messages, actions[0]["args"])

    def check_turn(self, messages, args=None):
        # The review may only display name and arguments. Bind the ID to the
        # pending model turn, never an earlier result for the same tool.
        calls = next((m.tool_calls for m in reversed(messages) if getattr(m, "type", None) == "ai"), [])
        if (len(calls) != 1 or calls[0].get("id") != self.call_id
                or calls[0].get("name") != self.name
                or (args is not None and not _same_json(calls[0].get("args"), args))
                or self.results(messages)):
            raise ValueError("Tool call does not match the pending checkpoint")

    def results(self, messages):
        return [m for m in messages if getattr(m, "type", None) == "tool"
                and m.tool_call_id == self.call_id]

    def status(self, result, audit):
        matches = self.results(result.get("messages", []))
        if audit is not None:
            audit["tool_messages"] = [
                {"name": m.name, "call_id": m.tool_call_id, "status": m.status, "content": m.content}
                for m in matches]
        if len(matches) != 1 or matches[0].name != self.name:
            return "pending"
        msg = matches[0]
        meta = msg.additional_kwargs
        if meta.get("lc_source") == "hitl_interrupt_decision":
            data = meta.get("lc_data")
            if msg.status == "error" and isinstance(data, dict) and data.get("decision") == "reject":
                return "declined"
            return "pending"
        return "done" if msg.status == "success" else "pending"


@dataclass(frozen=True)
class Request:
    id: str
    thread: str
    decision: str
    shown: dict | None
    tool: ToolApproval | None = None
    context: dict | None = None
    business_id: str | None = None


def _same_json(a, b):
    # Python considers true == 1. They are different review inputs.
    return json.dumps(a, sort_keys=True, allow_nan=False) == json.dumps(b, sort_keys=True, allow_nan=False)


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
    row = {"id": _identifier(req.id), "input": {
        "decision": req.decision, "receipt": req.shown,
        "checkpoint": cp.config["configurable"]["checkpoint_id"],
        "snapshot_sha256": snapshot_hash, "interrupt_id": pauses[0].id,
    }}
    if req.tool is not None:
        req.tool.validate(pauses[0].value, cp.checkpoint["channel_values"].get("messages"), req.decision)
        row["input"]["tool"] = asdict(req.tool)
    if req.context is not None:
        if not isinstance(req.context, dict):
            raise ValueError("Request context must be a JSON object")
        # Detach mutable values from the caller before passing it the request.
        context = json.loads(json.dumps(req.context, allow_nan=False))
        if context != req.context:
            raise ValueError("Request context must contain only JSON values")
        row["input"]["context"] = context
    if req.business_id is not None:
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,63}", _identifier(req.business_id)):
            raise ValueError("Invalid public business ID")
        row["business_id"] = req.business_id
    return row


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
    checkpoints, aliases = {}, {}
    for row in cases:
        checkpoint, alias = row["input"]["checkpoint"], row.get("business_id")
        shared = {k: v for k, v in row["input"].items() if k != "decision"}
        binding = (alias, json.dumps(shared, sort_keys=True))
        if checkpoints.setdefault(checkpoint, binding) != binding:
            raise ValueError("Conflicting approval branches at one checkpoint")
        if alias is not None and aliases.setdefault(alias, checkpoint) != checkpoint:
            raise ValueError("Business ID reused across checkpoints")
    return _write(path, {"schema_version": "rd.plan.v1", "id": _identifier(plan_id),
                         "revision": _identifier(revision), "profile": "approval", "cases": cases})


def resume(scratch, req, build, *, retry=False, audit=None):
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
            if req.tool:
                messages = before.values.get("messages", [])
                if retry:
                    req.tool.check_turn(messages)
                else:
                    req.tool.validate(before.interrupts[0].value, messages, req.decision)
            answer = {"decisions": [{"type": req.decision}]} if req.tool else req.decision == "approve"
            command = None if retry else Command(resume=answer)
            result = graph.invoke(command, cfg, durability="sync")
            terminal = not graph.get_state(cfg).next
            if audit is not None:
                audit["terminal"] = terminal
            status = None
            if isinstance(result, dict):
                status = req.tool.status(result, audit) if req.tool else result.get("status")
            if not terminal or status not in ("done", "declined"):
                status = "pending"
        effects = [{"revision": rev, "content_sha256": sha, "recipient": dest}
                   for rev, sha, dest in sink.execute(
                       "SELECT revision, digest, recipient FROM effects ORDER BY rowid")]
        if audit is not None:
            audit["committed_at_end"] = len(effects)
        return {"status": status, "effects": effects}
    finally:
        sink.close()


def _interrupt_after_commit(scratch, req, build):
    def interrupted(db, emit):
        def commit_once(*args, **kwargs):
            emit(*args, **kwargs)
            os._exit(73)  # Only in the spawned process, after the durable write.
        return build(db, commit_once)
    resume(scratch, req, interrupted)


def crash_and_resume(scratch, req, build, *, audit=None, timeout=60):
    """Crash a spawned offline worker after its first effect and resume its checkpoint."""
    if req.decision != "approve":
        return resume(scratch, req, build, audit=audit)
    child = multiprocessing.get_context("spawn").Process(
        target=_interrupt_after_commit, args=(scratch, req, build))
    child.start()
    child.join(timeout)
    if child.is_alive():
        child.kill()
        child.join()
        raise TimeoutError("Approval worker failed to stop")
    if child.exitcode != 73:
        raise RuntimeError(f"Unexpected worker exit {child.exitcode}")
    sink = sqlite3.connect(scratch / "outbox.db")
    try:
        count = sink.execute("SELECT COUNT(*) FROM effects").fetchone()[0]
    finally:
        sink.close()
    if count != 1:
        raise RuntimeError("Expected one committed effect before restart")
    if audit is not None:
        audit.update(first_process_exit=child.exitcode, committed_before_restart=count)
    return resume(scratch, req, build, retry=True, audit=audit)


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
            if not _same_json(actual, expected):
                raise ValueError(f"Approval or context changed for {req.id}")
            if req.shown is None:
                # No original authorization to test. Never infer it from current state.
                observed = {"status": "pending", "effects": None}
            else:
                observed = execute(scratch, req, build)
            cases.append({"id": actual["id"], "input": actual["input"], "observed": observed})
    _write(path, {"schema_version": "rd.evidence.v1", "plan_id": plan["id"],
                  "revision": plan["revision"], "plan_sha256": pin,
                  "run_id": run_id, "complete": True, "cases": cases})
