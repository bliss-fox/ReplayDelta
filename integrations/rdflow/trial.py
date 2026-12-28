"""Opt-in helpers for trusted, offline workflow exercises. Never execute data from bundles."""
from contextlib import closing
from pathlib import Path
import sqlite3
import subprocess
import sys
from time import perf_counter

from .review import digest, label, receipt


class Inbox:
    """An isolated SQLite receiver. Call emit inside the tool, inspect effects outside."""

    def __init__(self, path):
        self.path = Path(path).absolute()
        with closing(sqlite3.connect(self.path)) as db:
            db.execute("CREATE TABLE IF NOT EXISTS effects "
                       "(revision TEXT, digest TEXT, recipient TEXT, dedup_key TEXT UNIQUE)")

    def emit(self, revision, content, recipient, *, dedup_key=None):
        item = receipt(revision, content, recipient)
        if dedup_key is not None:
            label(dedup_key)
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("INSERT INTO effects VALUES (?,?,?,?) ON CONFLICT(dedup_key) DO NOTHING",
                       (revision, item["content_sha256"], recipient, dedup_key))

    def effects(self):
        with closing(sqlite3.connect(self.path.as_uri() + "?mode=ro", uri=True)) as db:
            return [dict(revision=rev, content_sha256=sha, recipient=to)
                    for rev, sha, to in db.execute(
                        "SELECT revision, digest, recipient FROM effects ORDER BY rowid")]


def expect_commit(command, db, timeout=60):
    """Confirm a controlled child exit and one new durable effect before a retry."""
    sink = Inbox(db)
    if sink.effects():
        raise ValueError("Expected an empty case-specific inbox")
    proc = subprocess.run(command, timeout=timeout)
    if proc.returncode != 73:
        raise RuntimeError(f"Expected controlled exit 73, got {proc.returncode}")
    first = sink.effects()
    if len(first) != 1:
        raise RuntimeError("Child did not leave exactly one committed action")
    return dict(first_exit=proc.returncode, inbox_after_exit=first)


def _check_source(source, sha):
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=source, text=True).strip()
    if head != sha or subprocess.check_output(["git", "status", "--porcelain"], cwd=source):
        raise ValueError(f"Expected clean pinned source at {source}")


def run_stages(script, root, *, sources, phases=("freeze", "old", "new"),
               protect=("*.pending", "*.decided", "*.json"), timeout=150):
    """Run a trusted driver in separate processes against pinned, clean source trees."""
    root = Path(root).resolve()
    root.mkdir(parents=True, exist_ok=True)
    if any(root.iterdir()):
        raise ValueError("Use a new or empty trial directory")
    if not phases or phases[0] != "freeze":
        raise ValueError("First stage must be freeze")
    aliases = {}
    for name, (source, sha) in sources.items():
        if not name.isidentifier():
            raise ValueError("Use a simple source alias")
        source = Path(source).resolve(strict=True)
        _check_source(source, sha)
        alias = root / (name + ".path")
        aliases[alias] = (source, sha)
        with alias.open("x", encoding="utf-8") as stream:
            stream.write(str(source))
    pins, timings = {}, {}
    for stage in phases:
        start = perf_counter()
        subprocess.run([sys.executable, "-B", script, stage, root], check=True, timeout=timeout)
        timings[stage] = round(perf_counter() - start, 4)
        for alias, (source, sha) in aliases.items():
            if alias.is_symlink() or alias.read_text(encoding="utf-8") != str(source):
                raise ValueError("Source alias changed during replay")
            _check_source(source, sha)
        current = {file.relative_to(root).as_posix(): digest(file.read_bytes())
                   for pattern in protect for file in root.glob(pattern) if file.is_file()}
        if not current:
            raise ValueError("No frozen artifacts to protect")
        if not pins.items() <= current.items():
            raise ValueError("Frozen artifacts changed during replay")
        pins = current
    return pins, timings
