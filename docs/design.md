# ReplayDelta v0.10.0 Design & Data Contracts

### Workflow acceptance boundary

The optional [first-run kit](../integrations/rdflow/FIRST.md) creates an adapter for trusted code and freezes its requirements before the first observation. The native verifier remains authoritative. A controlled test must detect precisely the declared fault, keep a passing control and confirm recovery on the same inputs. It rechecks the resulting bundles offline. The local `rd.proof.v1` summary records the plan, adapter and evidence digests. It is neither a signature nor authorization to perform an action. A single candidate run returns the unmodified native exit status.

The receiver owns the plan, its digest and the interpretation of observed data. Optional [rdflow collectors](../integrations/rdflow/README.md) convert exports or trusted callbacks into evidence. The [LangGraph integration](../integrations/langgraph/README.md) can also exercise an interrupted graph. Neither dependency is required to verify a bundle. The native [acceptance layer](acceptance.md) evaluates each side against the same pinned plan and produces [business decisions](decisions.md). No action is performed on the receiver. Trial scope and transfer costs are documented in the [workflow study](workflow-study.md).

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

The six comparison and export commands (`diff`, `run`, `reduce`, `orderbook`, `genesis`, `export-tracedesk`) use `rd.report.v2` and the existing five exit codes. OrderBook (`-DREPLAYDELTA_ENABLE_ORDERBOOK=OFF`) and SQLite WAL recovery (`-DREPLAYDELTA_ENABLE_RECOVERY=OFF`) are optional CMake modules that can be omitted for a lean core binary.

[`verify`](acceptance.md) reads a receiver-owned plan and one or two evidence files. The separate `replaydelta_acceptance` target binds inputs, checks coverage, judges each side and renders `rd.acceptance.v1`. It reuses exact JSON, SHA-256 and single-side bounds from the C++ core. Approval checks and task routing live in `src/adapters/approval`. Python is optional and lives outside the native build. The comparison engine and TraceDesk exporter retain their original data contracts.

Third-party resolution (`cmake/Dependencies.cmake`):
- Vendored headers/sources under `third_party/`: `nlohmann/json` (always), `mcap` + `liquibook` (only when `REPLAYDELTA_ENABLE_ORDERBOOK=ON`).
- `sqlite3` 3.50.4 (only when `REPLAYDELTA_ENABLE_RECOVERY=ON`): local cache, `-DREPLAYDELTA_USE_SYSTEM_SQLITE=ON`, or CMake `FetchContent`.
- `Catch2` v3.16.1 (`BUILD_TESTING=ON` only): local cache or SHA-256-verified CMake `file(DOWNLOAD)`.

---

## 2. Core Principles & Verdict Precedence

Verdicts are determined strictly in the following order:

1. **`ERROR` (exit `2`)**: Invalid flags/tolerances/JSON, file IO failure, missing required policy (e.g., `RoundingPolicyRequired`), or external command launch/non-zero/timeout failure.
2. **`NOT_COMPARABLE` (exit `12`)**:
   - Input stream mismatch (explicit `--input-fields` or auto-detected `input` object differs between baseline and candidate — input fields require exact equality unless an explicit input path tolerance is configured; or OrderBook `FileOrder` vs `LogTimeOrder` sequence differs);
   - Truncation / incomplete stream (missing required `_end` marker, asymmetric `_end` marker, `_end:false`, records after `_end`, `_end.count` mismatch, invalid `_end` fields/status/unvalidated checksum, duplicate/missing/empty keys in `--key` mode, unclosed positional length mismatch or keyed tail truncation, OrderBook missing `CommandEndMarker` / unindexed MCAP);
   - Causal confounding (in `genesis`, any parameter outside `--vary` changed, solver `status != "completed"`, or `brep_valid == false`).
3. **`RULE_VIOLATION` (exit `11`)**: One or both sides violated an independent rule or domain invariant — even when baseline and candidate produced identical outputs (anti-masking).
4. **`DIFF` (exit `10`)**: Comparable, zero rule violations, and at least one field/event diverges beyond configured exact decimal tolerances — or cleanly closed streams differ in emitted output records (`missing_candidate` / `missing_baseline`).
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

The file and CLI readers preserve numeric tokens that cannot round-trip through the standard JSON number representation. `ParseExactJson` keeps those tokens in an internal binary subtype distinct from any JSON string or object. Consumers use `IsJsonNumber` and `BigDecimal::FromJsonNumber`. `DumpExactJson` writes them back as unquoted JSON numbers, including in reduced arrays and reports. The HTML viewer also keeps exact text for values a browser would round. The decimal engine limits significant digits, scale and exponent magnitude to 1,024 each. Invalid or unsupported numbers stop parsing with exit 2.

Explicit input paths are checked through missing and replaced containers. For example, if only one side supplies `ctx.seed`, the first input difference names `ctx.seed` even when the other side omits `ctx`. If neither supplies it, use a `required_fields` rule to enforce presence.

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

An optional [incident selector](incident-reduction.md) requires the same unique rule witness throughout external-command reduction and on the final replay.

The CLI checks declared source and destination paths before running children or writing artifacts. It resolves relative paths, checks existing file identity, rejects dangling destination symlinks and checks that planned files can coexist with their parent directories. The check covers paths controlled by ReplayDelta. External programs are responsible for any additional files they open.

- **`ExternalProcess`** (`replaydelta run` / `reduce`): Tokenizes `--baseline-cmd` and `--candidate-cmd` with quote preservation and single-pass `{input}` / `{output}` placeholder expansion before invoking Win32 `CreateProcessW` or POSIX `fork` + `execvp` directly (avoiding shell injection and space-in-path bugs). Both `stdout` and `stderr` pipes are drained asynchronously on dedicated threads to prevent pipe deadlocks, and timeouts forcefully terminate the entire child process tree (Win32 Job Object `TerminateJobObject` / POSIX process group `kill(-pid, SIGKILL)`).
- **`TraceReducer`** (`replaydelta reduce`): Dependency-aware Zeller `ddmin`. When `--dep-key <field>` is given, records sharing the same scalar key are kept/dropped atomically in chronological order. The minimized trace is written to `--out <minimal.jsonl>` (or `reduced_case.json` + `reduced_input.mcap` for `--orderbook-case`) and re-verified directly on the written file.

---

## 5. Unified Report Schema (`rd.report.v2`) & Single-File HTML

Reports produced by `DiffEngine` include `metadata.comparison_policy`. The object records the resolved alignment `key` (null for position), `input_mode` and resolved `input_fields`, `ignore_fields`, `abs_tol`, `rel_tol`, `field_abs_tols`, `field_rel_tols`, `require_end_marker`, `chunk_size`, `max_records_in_report`, `rule_count` and `rules_sha256`. Tolerances are decimal strings, with null for an unset global value. The CLI hashes the exact bytes it parsed, including line endings. The digest is null without a rule file. Older reports may omit the entire object.

- `report.json` follows `schema_version = "rd.report.v2"` containing `tool_version`, `git_commit`, `mode`, `case_id`, `verdict`, `exit_code`, `summary`, `baseline`/`candidate` stats & digests, `not_comparable_reasons`, `first_input_diff`, `first_output_diff`, optional `chunk_summary`, optional `reduction`, `records`, `violations`, and domain `metadata`.
- **`report.html`**: Zero-dependency single file (inline CSS + Vanilla JS) rendering summary KPIs, Domain Metadata (Genesis parameter diffs, OrderBook engines/rules/exploration scope boundary, Recovery checks), chunk localization, rule violations, and a debounced searchable record timeline with lazy `<details>` raw JSON inspection. Embedded JSON is serialized with UTF-8 replacement and escaped for `<`, `>`, `&`, `U+2028`, and `U+2029` inside `<script id="rd-data" type="application/json">`, and all dynamic DOM nodes use `textContent` to prevent `</script>` breakout or XSS injection.

---

## 6. Domain Plugins

### 6.1 OrderBook, MCAP & SQLite WAL Recovery

- Supports `liquibook_v2` and independent `reference_book` (`price_time_fifo_v1`, `pro_rata_by_resting_v1` with mandatory explicit rounding policy on indivisible remainders).
- Reads/writes `rd_order_mcap_v1` MCAP archives (`FileOrder`, `LogTimeOrder`, `BizSeqOrder`).
- Independently verifies FIFO priority, Pro-Rata allocation formula, limit price crossing, cancel completeness, and exact order conservation (`q_accepted == q_filled + reported_active + q_cancelled`).
- SQLite `3.50.4` WAL (`synchronous=FULL`) recovery executes completely in-process: pre-commit transaction rollback + coordinator fencing, reopen + checkpoint restore + WAL suffix replay, idempotent request-key reuse across state advances, payload conflict rejection, and full comparison against an uninterrupted baseline (OS `SIGKILL` / hardware power-loss tearing remain outside scope).

### 6.2 Generalized Genesis Plugin

- Loads arbitrary `world_release` JSON documents (`records[]` keyed by `revision`) without mechanism-specific field hardcoding.
- Recursively flattens `design`, `geometry`, `simulation`, `backend`, `clock`, `parameters`, and `frame` into dotted parameter paths. Two values in one revision that flatten to the same path cause a parse error (exit 2). An object-to-array change at the same path counts as a parameter change even if the child values match.
- Scalars retain the section name as their path. A change from `"backend":"cpu"` to `"backend":"cuda"` requires `--vary backend`. Per-revision labels are stored in `metadata.genesis` under `backend`, `clock`, `candidate_backend` and `candidate_clock`. TraceDesk falls back to the original labels for older reports.
- Matches `--vary` selectors by exact path (`design.hinge.pivot_mm.0`), prefix (`design.hinge.pivot_mm`), leaf name (`stiffness_n_m`), or axis alias (`pivot_x_mm`) for arrays of three numbers. A top-level section takes precedence over a leaf of the same name. When both `backend` and `geometry.backend` change, varying both requires `--vary backend,geometry.backend`. Undeclared parameter changes suspend comparability (`NOT_COMPARABLE`).
- Uses populated `snapshots` first, then `trajectory` if present. A lone empty frame array still represents zero frames. The adapter detects `time_us`/`step`/`frame_index`/`t` alignment keys and compares through `DiffEngine` + `RuleEngine`.

### 6.3 Lean TraceDesk Export

Exports any `rd.report.v2` report with valid 64-hex lowercase SHA-256 digests to:
- `<out_dir>/Genesis/runs.json` (`schema: 1`, `closed` derived strictly from both streams completing cleanly and comparable verdict, `runs: [baseline, candidate]` with validated safe IDs, real 64-hex lowercase SHA-256 `loaded` digests, per-side violation `step` attribution, and JS-safe integer bounds)
- `<out_dir>/ReplayDelta/report.json`
- `<out_dir>/ReplayDelta/report.html`
