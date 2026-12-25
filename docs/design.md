# ReplayDelta v0.7.0 Design & Data Contracts

## 1. Architecture Overview

ReplayDelta is organized as a strict acyclic CMake library DAG centered on a domain-agnostic C++20 core:

```text
replaydelta_core        (BigDecimal, SHA-256, UTF-8 paths, ExternalProcess,
                         TraceStream, DiffEngine, RuleEngine, TraceReducer,
                         Unified DiffReport rd.report.v2, Single-File HTML Report)
   ├── replaydelta_orderbook  (OrderBook types, MCAP rd_order_mcap_v1 I/O,
   │                           Liquibook + Reference FIFO/Pro-Rata adapters,
   │                           independent invariants, in-process compare & reduce)
   │      └── replaydelta_recovery (SQLite 3.50.4 WAL journal, checkpoint/restore,
   │                                idempotency, conflict rejection, 100-buy recovery suite)
   ├── replaydelta_genesis    (Generalized world_release parameter flattening,
   │                           causal isolation against --vary, trajectory diff bridge)
   └── replaydelta_tracedesk  (Lean exporter: Genesis/runs.json + ReplayDelta/report.{json,html})
```

All commands (`diff`, `run`, `reduce`, `orderbook`, `genesis`, `export-tracedesk`) converge onto one report schema (`rd.report.v2`), one HTML renderer, and one 5-code exit model.

---

## 2. Core Principles & Verdict Precedence

Verdicts are determined strictly in the following order:

1. **`ERROR` (exit `2`)**: Invalid flags/tolerances/JSON, file IO failure, missing required policy (e.g., `RoundingPolicyRequired`), or external command launch/non-zero/timeout failure.
2. **`NOT_COMPARABLE` (exit `12`)**:
   - Input stream mismatch (explicit `--input-fields` or auto-detected `input` object differs between baseline and candidate, or OrderBook `FileOrder` vs `LogTimeOrder` sequence differs);
   - Truncation / incomplete stream (missing required `_end` marker, asymmetric `_end` marker, `_end.count` mismatch, mismatched record count, OrderBook missing `CommandEndMarker` / unindexed MCAP);
   - Causal confounding (in `genesis`, any parameter outside `--vary` changed, solver `status != "completed"`, or `brep_valid == false`).
3. **`RULE_VIOLATION` (exit `11`)**: One or both sides violated an independent rule or domain invariant — even when baseline and candidate produced identical outputs (anti-masking).
4. **`DIFF` (exit `10`)**: Comparable, zero rule violations, and at least one field/event diverges beyond configured exact decimal tolerances.
5. **`MATCH` (exit `0`)**: Comparable, zero rule violations, and all fields/events match within tolerance.

---

## 3. Trace & Tolerance Contracts

### 3.1 JSONL / JSON Array Traces

- Each non-empty line in `.jsonl` (or element of a top-level JSON array) must be a JSON object.
- UTF-8 BOM and `\r\n` line endings are handled transparently.
- Optional end marker: a pure marker object containing `"_end": true` (or `"end_marker": true`) and optional `"count": N` signals clean stream completion and is excluded from data records.

### 3.2 Arbitrary-Precision `BigDecimal`

All numeric comparisons and rule evaluations use `replaydelta::core::BigDecimal` (base-10 arbitrary precision supporting fixed and scientific notation such as `1.4210854715202004e-14`), avoiding `int64_t` overflow and IEEE-754 drift.

Symmetric tolerance predicate:

```text
|a - b| <= max(abs_tol, rel_tol * max(|a|, |b|))
```

When neither `abs_tol` nor `rel_tol` is specified, exact decimal equality (`|a - b| == 0`) is required.

### 3.3 Declarative Rules (`rules.json`)

Evaluated independently on both baseline and candidate streams. Accepts either `{"rules": [...]}` or a top-level JSON array `[...]`:

| `kind` | Required Fields | Semantics |
| --- | --- | --- |
| `conservation` | `lhs: [...]`, `rhs: [...]`, optional `tol` (default `"0"`) | `|\sum lhs - \sum rhs| <= tol` |
| `bounds` | `field`, `min` and/or `max` | `min <= field <= max` |
| `monotonic` | `field`, optional `direction` (`non_decreasing`, `strictly_increasing`, `non_increasing`, `strictly_decreasing`) | Adjacent record monotonicity |
| `non_negative` | `field` | `field >= 0` |
| `required_fields` | `fields: [...]`, optional `types: {field: "number"\|"string"\|"bool"\|"object"\|"array"}` | Non-null presence & type check |

Every rule supports an optional `"when": {"field": "...", "equals": ...}` filter and dotted field paths (including array indices like `com_m.0`).

---

## 4. External Process Runner & Runnable Reduction

- **`ExternalProcess`** (`replaydelta run` / `reduce`): Tokenizes `--baseline-cmd` and `--candidate-cmd` with quote preservation and single-pass `{input}` / `{output}` placeholder expansion before invoking Win32 `CreateProcessW` or POSIX `fork` + `execvp` directly (avoiding shell injection and space-in-path bugs). Both `stdout` and `stderr` pipes are drained asynchronously on dedicated threads to prevent pipe deadlocks, and timeouts forcefully terminate the entire child process tree (Win32 Job Object `TerminateJobObject` / POSIX process group `kill(-pid, SIGKILL)`).
- **`TraceReducer`** (`replaydelta reduce`): Dependency-aware Zeller `ddmin`. When `--dep-key <field>` is given, records sharing the same scalar key are kept/dropped atomically in chronological order. The minimized trace is written to `--out <minimal.jsonl>` (or `reduced_case.json` + `reduced_input.mcap` for `--orderbook-case`) and re-verified directly on the written file.

---

## 5. Unified Report Schema (`rd.report.v2`) & Single-File HTML

- `report.json` follows `schema_version = "rd.report.v2"` containing `tool_version`, `git_commit`, `mode`, `case_id`, `verdict`, `exit_code`, `summary`, `baseline`/`candidate` stats & digests, `not_comparable_reasons`, `first_input_diff`, `first_output_diff`, optional `chunk_summary`, optional `reduction`, `records`, `violations`, and domain `metadata`.
- `report.html` is a zero-dependency single file (inline CSS + Vanilla JS). Embedded JSON is escaped for `<`, `>`, `&`, `U+2028`, and `U+2029` inside `<script id="rd-data" type="application/json">`, and all dynamic DOM nodes use `textContent` to prevent `</script>` breakout or XSS injection.

---

## 6. Domain Plugins

### 6.1 OrderBook, MCAP & SQLite WAL Recovery

- Supports `liquibook_v2` and independent `reference_book` (`price_time_fifo_v1`, `pro_rata_by_resting_v1` with mandatory explicit rounding policy on indivisible remainders).
- Reads/writes `rd_order_mcap_v1` MCAP archives (`FileOrder`, `LogTimeOrder`, `BizSeqOrder`).
- Independently verifies FIFO priority, Pro-Rata allocation formula, limit price crossing, cancel completeness, and exact order conservation (`q_accepted == q_filled + reported_active + q_cancelled`).
- SQLite `3.50.4` WAL (`synchronous=FULL`) recovery executes completely in-process: pre-commit rollback + coordinator fencing, post-commit lost-receipt recovery from snapshot + WAL suffix replay, idempotent request-key reuse across state advances, payload conflict rejection, and full comparison against an uninterrupted baseline.

### 6.2 Generalized Genesis Plugin

- Loads arbitrary `world_release` JSON documents (`records[]` keyed by `revision`) without mechanism-specific field hardcoding.
- Recursively flattens `design`, `geometry`, `simulation`, `backend`, `clock`, `parameters`, and `frame` into dotted parameter paths.
- Matches `--vary` selectors by exact path (`design.hinge.pivot_mm.0`), prefix (`design.hinge.pivot_mm`), leaf name (`stiffness_n_m`), or 3D vector axis alias (`pivot_x_mm`). Undeclared parameter changes suspend comparability (`NOT_COMPARABLE`).
- Extracts `snapshots` or `trajectory` frames (auto-detecting `time_us`/`step`/`frame_index`/`t` alignment keys) and compares through `DiffEngine` + `RuleEngine`.

### 6.3 Lean TraceDesk Export

Exports any `rd.report.v2` report to:
- `<out_dir>/Genesis/runs.json` (`schema: 1`, `closed: true`, `runs: [baseline, candidate]` with validated safe IDs, 64-hex lowercase SHA-256 `loaded` digests, and JS-safe integer bounds)
- `<out_dir>/ReplayDelta/report.json`
- `<out_dir>/ReplayDelta/report.html`
