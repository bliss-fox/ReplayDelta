# ReplayDelta

**ReplayDelta** is a lean, self-contained C++20 deterministic replay and differential verification tool.

**ReplayDelta** 是一款精简、开箱即用的 C++20 确定性回放与差分验证工具。

Compare arbitrary JSONL/JSON traces with exact arbitrary-precision tolerances and declarative rules, execute and diff real external commands, minimize failing traces into directly runnable reproductions, inspect interactive single-file HTML diff reports, and verify OrderBook/MCAP/SQLite WAL recovery or Genesis physics revisions through lean plugins on a single unified engine.

---

## Quick Start (Zero-Setup Native CMake)

Lightweight headers/sources (`nlohmann/json`, `mcap`, `liquibook`) are vendored directly under `third_party/`. `sqlite3` (3.50.4) and `Catch2` (v3.16.1, tests only) are resolved automatically via CMake `FetchContent` (or reused from a local cache / `-DREPLAYDELTA_USE_SYSTEM_SQLITE=ON`). No Python scripts or preset wrappers are required.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Install the binary, example cases, and documentation:

```bash
cmake --install build --prefix ./install
```

Check version:

```bash
./build/replaydelta --version
```

---

## Commands (6 Orthogonal Subcommands)

### 1. `diff` — Zero-Boilerplate JSONL / JSON Diff + Declarative Rules

```bash
./build/replaydelta diff \
  cases/generic_jsonl_demo/baseline.jsonl \
  cases/generic_jsonl_demo/candidate.jsonl \
  --rules cases/generic_jsonl_demo/rules.json \
  --out-dir out/demo --html
```

Key options:
- `--key <field>` — align records by scalar key path (e.g. `id`, `time_us`) instead of position
- `--tol <dec>` / `--rel-tol <dec>` — global exact `BigDecimal` absolute/relative tolerances
- `--field-tol <field>=<dec>` / `--field-rel-tol <field>=<dec>` — per-field overrides (repeatable)
- `--ignore <f1,f2,...>` — ignore dotted paths (e.g. `meta.timestamp`)
- `--input-fields <f1,f2,...>` — separate input comparability from output attribution (auto-detects `input`)
- `--rules <rules.json>` — independent dual-side rule checks (`conservation`, `bounds`, `monotonic`, `non_negative`, `required_fields`)
- `--chunk-size <N>` — per-chunk SHA-256 localization for large streams
- `--require-end-marker` — fail closed with `NOT_COMPARABLE` when `{"_end":true}` is missing
- `--out-dir <dir>` / `--html` / `--no-html` / `--html-out <file.html>` / `--export-tracedesk <dir>` / `--json`

### 2. `run` — Execute & Compare Real External Programs

```bash
./build/replaydelta run \
  --input input.jsonl \
  --baseline-cmd "./app_v1 --in {input} --out {output}" \
  --candidate-cmd "./app_v2 --in {input} --out {output}" \
  --tol 0.001 --timeout-ms 30000 --out-dir out/run
```

If `{output}` is omitted, each command's `stdout` is parsed directly as a JSONL/JSON trace. Supports all `diff` options (`--key`, `--tol`, `--rules`, `--ignore`, `--out-dir`, `--html`, etc.).

### 3. `reduce` — Runnable Trace Minimization

Minimizes a failing trace with dependency-aware `ddmin` and writes a **directly runnable minimal trace file** (re-verified before returning):

```bash
# Generic external command trace reduction -> writes runnable minimal.jsonl
./build/replaydelta reduce \
  --input failing.jsonl \
  --baseline-cmd "./app_v1 --in {input}" \
  --candidate-cmd "./app_v2 --in {input}" \
  --dep-key order_id \
  --out out/minimal.jsonl \
  --out-dir out/reduce

# Built-in OrderBook in-process reduction -> writes runnable reduced_case.json + reduced_input.mcap
./build/replaydelta reduce \
  --orderbook-case cases/four_orders_buyer_swap/case.json \
  --out-dir out/ob_reduce
```

### 4. `orderbook` — Built-in OrderBook / MCAP Diff & SQLite WAL Recovery

```bash
# Compare dual engines (liquibook_v2 / reference_book, FIFO & Pro-Rata) in-process
./build/replaydelta orderbook compare \
  --case cases/four_orders_buyer_swap/case.json \
  --out-dir out/ob_compare

# Run 100-equal-price-buys SQLite WAL crash/checkpoint/idempotency recovery suite in-process
./build/replaydelta orderbook recover --out-dir out/ob_recover
```

### 5. `genesis` — Generalized Genesis `world_release` Comparison

Recursively extracts arbitrary parameters (`design`, `geometry`, `simulation`, `backend`, `clock`) and `snapshots`/`trajectory` frames for any mechanism, checks causal isolation against `--vary`, and compares via the unified core engine:

```bash
./build/replaydelta genesis \
  --world cases/genesis_plate_pivot/genesis_world_run.json \
  --baseline-rev 1 --candidate-rev 2 \
  --vary pivot_x_mm \
  --out-dir out/genesis \
  --export-tracedesk out/tracedesk
```

### 6. `export-tracedesk` — Export Any Report to TraceDesk

```bash
./build/replaydelta export-tracedesk \
  --report out/genesis/report.json \
  --out-dir out/tracedesk
```

Writes `Genesis/runs.json` (`schema: 1`, `closed: true`), `ReplayDelta/report.json`, and `ReplayDelta/report.html`.

---

## Exit Codes

| Exit Code | Verdict | Meaning |
| --- | --- | --- |
| `0` | `MATCH` | Comparable outputs match within tolerances; zero rule violations. |
| `10` | `DIFF` | Comparable outputs diverge beyond tolerances; zero rule violations. |
| `11` | `RULE_VIOLATION` | One or both sides violated an invariant or declarative rule (even if outputs match). |
| `12` | `NOT_COMPARABLE` | Inputs differ, undeclared parameters confounded, stream truncated / missing `_end`, or archive unreadable. |
| `2` | `ERROR` | Invalid CLI arguments, IO/parse error, missing required policy, or external command failure/timeout. |

---

## Documentation

- Architecture & Data Contracts: [docs/design.md](docs/design.md)
- Contributor & Verification Guide: [AGENTS.md](AGENTS.md)
- Release History: [CHANGELOG.md](CHANGELOG.md)
