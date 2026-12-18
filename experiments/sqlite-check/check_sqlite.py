"""运行 python -B check_sqlite.py。在脚本目录生成 result.txt，并清理临时数据库。"""

import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parent
REPEATS = 5
EXIT_CODE = {"before": 41, "after": 42}


def expect(actual, expected):
    if actual != expected:
        raise AssertionError(f"{actual!r} != {expected!r}")


def connect(path):
    db = sqlite3.connect(path, isolation_level=None)
    expect(db.execute("PRAGMA journal_mode=WAL").fetchone(), ("wal",))
    db.execute("PRAGMA synchronous=FULL")
    expect(db.execute("PRAGMA synchronous").fetchone(), (2,))
    return db


class PayloadConflict(Exception):
    pass


def submit(db, request_id, delta, crash=None):
    """载荷只有一个整数 delta。返回首次提交的序号、当时的累计值、是否复用。"""
    db.execute("BEGIN IMMEDIATE")
    try:
        old = db.execute("SELECT seq, delta, result FROM events WHERE request_id=?",
                         (request_id,)).fetchone()
        if old:
            seq, saved_delta, result = old
            if delta != saved_delta:
                raise PayloadConflict(request_id)
        else:
            db.execute("UPDATE state SET total=total+?", (delta,))
            result = db.execute("SELECT total FROM state").fetchone()[0]
            seq = db.execute("INSERT INTO events(request_id, delta, result) VALUES(?,?,?)",
                             (request_id, delta, result)).lastrowid
            if crash == "before":
                os._exit(EXIT_CODE[crash])  # 两处写入都已执行，尚未提交
        db.execute("COMMIT")
        if crash == "after" and not old:
            os._exit(EXIT_CODE[crash])  # 已提交，调用者尚未拿到结果
        return seq, result, old is not None
    except Exception:
        if db.in_transaction:
            db.execute("ROLLBACK")
        raise


def verify(db, count):
    expected = [(1, "A", 10, 10), (2, "B", 7, 17), (3, "C", 4, 21)]
    rows = db.execute("SELECT seq, request_id, delta, result FROM events ORDER BY seq").fetchall()
    expect(rows, expected[:count])
    total = db.execute("SELECT total FROM state").fetchone()[0]
    expect(total, expected[count - 1][3])
    return total


def trial(path, point):
    db = connect(path)
    db.executescript("""
        CREATE TABLE state(total INTEGER NOT NULL);
        INSERT INTO state VALUES(0);
        CREATE TABLE events(seq INTEGER PRIMARY KEY, request_id TEXT UNIQUE NOT NULL,
                            delta INTEGER NOT NULL, result INTEGER NOT NULL);
    """)
    expect(submit(db, "A", 10), (1, 10, False))
    db.close()  # 子进程退出时没有父进程持有的数据库连接

    child = subprocess.run([sys.executable, "-I", "-B", __file__, point, str(path)])
    expect(child.returncode, EXIT_CODE[point])

    db = connect(path)
    try:
        committed = point == "after"
        recovered = verify(db, 2 if committed else 1)
        expect(submit(db, "B", 7), (2, 17, committed))
        verify(db, 2)
        expect(submit(db, "C", 4), (3, 21, False))
        expect(submit(db, "B", 7), (2, 17, True))  # 当前值已是 21，仍应返回 17
        try:
            submit(db, "B", 8)
        except PayloadConflict:
            pass
        else:
            raise AssertionError("同一请求 ID 的不同载荷未被拒绝")
        final = verify(db, 3)
        expect(db.execute("PRAGMA integrity_check").fetchall(), [("ok",)])
        return f"退出码 {child.returncode}，恢复值 {recovered}，重试{'复用' if committed else '新写'}，最终值 {final}"
    finally:
        db.close()


def main():
    lines = [
        f"Python {sys.version.split()[0]} / SQLite {sqlite3.sqlite_version} / {sys.platform}",
        "每次独立建库，每个连接均核验 journal_mode=WAL 与 synchronous=FULL。",
        "先写 A(+10)，子进程处理 B(+7) 时退出。重开库重试 B，再写 C(+4)，重试 B，最后尝试 B(+8)。",
    ]
    with TemporaryDirectory(dir=ROOT) as folder:
        for point, label in [("before", "提交前退出"), ("after", "提交后回执前退出")]:
            for i in range(1, REPEATS + 1):
                detail = trial(Path(folder) / f"{point}-{i}.db", point)
                lines.append(f"通过 | {label} #{i} | {detail}")
    lines.extend([
        f"通过 {2 * REPEATS}/{2 * REPEATS}。逐条核验序号、请求、载荷、结果与累计值，integrity_check 均为 ok。",
        "B 只更新一次，首次重试后累计值 17。C 提交后重试 B 仍返回 (2, 17)，B(+8) 均被拒绝。",
        "范围仅含单写者、两个指定进程退出点与单库事务。未测试断电、提交过程中断、并发、外部副作用或 C++ 性能。",
    ])
    report = "\n".join(lines) + "\n"
    (ROOT / "result.txt").write_text(report, encoding="utf-8")
    print(report, end="")


if __name__ == "__main__":
    if len(sys.argv) == 1:
        main()
    elif len(sys.argv) == 3 and sys.argv[1] in EXIT_CODE:
        submit(connect(sys.argv[2]), "B", 7, crash=sys.argv[1])
    else:
        raise SystemExit("运行 python -B check_sqlite.py")
