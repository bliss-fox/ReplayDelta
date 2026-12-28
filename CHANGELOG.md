# Changelog

All notable changes to ReplayDelta are documented in this file.

## [v0.10.0] - Unreleased

- Added a portable `rdflow.pyz` when Python 3.10+ is available at install configuration. Native-only builds remain supported.
- Added `start`, `test` and `run` with a single-file adapter, an optional receiver pin, controlled failure and recovery checks, and offline report reproduction.
- Documented [five timed onboarding trials](docs/first-acceptance.md) with pinned upstream examples.

## [v0.9.0] - Untagged

- Added optional standard-library `rdflow` collectors for file changes, archived tool or HTTP receipts and SQLite snapshots, plus a frozen mapping example.
- Added single-action tool approvals and controlled crash recovery to the LangGraph integration.
- Extended `rd.acceptance.v1` with optional public business references, task-level next steps, branch counts and bounded mismatch locations. Existing verifier exit codes are unchanged.
- Published [five workflow trials](examples/workflows/README.md) and [scope and comparison results](docs/workflow-study.md).

## [v0.8.0] - Untagged

- Added `verify` with receiver-pinned plans, exact generic checks, approval decisions, optional baseline analysis and offline re-evaluation of explicit evidence bundles.
- Added a bilingual offline acceptance report with case findings and pending-task recommendations. Existing `rd.report.v2` comparisons and TraceDesk exports retain their contracts.
- Added an optional LangGraph SQLite adapter and a runnable upgrade, process interruption and retry exercise. The native tool can verify the supplied approval and recovery examples on its own.
- Added `reduce --preserve-incident` for external traces with a specific rule violation.

## [v0.7.1] - 2026-12-26

This patch protects replay inputs and preserves exact comparison evidence in JSON and HTML reports.

### Fixed

- Reject input and output path conflicts before launching a command or writing files. The checks cover both sides of `run`, reduced traces, MCAP inputs, rules, reports, TraceDesk destinations and SQLite rollback journals. They also catch file aliases and destinations that would replace an existing directory or block another output.
- Keep high-precision decimals and large integers exact in traces, rules, alignment keys, chunk comparisons, reduced traces, Genesis worlds and report exports. HTML displays the exact values when expanding raw JSON. Inputs beyond the supported decimal limits are rejected.
- Return `NOT_COMPARABLE` when a declared nested input exists on only one side, including when a parent disappears or changes type. Other fields retain their output classification.
- Detect undeclared Genesis configuration changes, including scalar backend and clock values and changes from an object to an array. Limit `--vary` axis aliases to three numeric components, and use a populated trajectory when snapshots are empty. TraceDesk exports each revision's backend and clock.
- Record the effective comparison policy and the SHA-256 digest of the rule file bytes in `rd.report.v2`. Older reports remain readable. A chunk size larger than the trace produces one chunk for a nonempty trace.
- Keep rule violation labels and the HTML Violations filter aligned with the correct records when keyed traces are reordered.

### Installation

Extract the archive for Windows x64, Linux x64 or macOS ARM64 and run the executable in `bin/`. Each package includes example cases and documentation. Use `SHA256SUMS.txt` to verify your download.

The Windows executable requires the Microsoft Visual C++ Redistributable for x64.

## [v0.7.0] - 2026-12-25

Major streamlining and product-completeness release refactoring ReplayDelta from a multi-phase prototype into a cohesive, zero-setup C++20 deterministic replay and differential verification tool.

### Added

- **Unified Domain-Agnostic Core (`src/core/`)**:
  - Arbitrary-precision `BigDecimal` engine (fixed & scientific notation with aligned `1024` scale/exponent cap, overflow-free exact arithmetic, symmetric non-negative absolute/relative tolerances).
  - Zero-boilerplate generic JSONL / JSON-array `DiffEngine` (`replaydelta diff`) with positional and type-safe `--key` alignment (`1 == 1.0 == 1e0`, `1 != "1"`), global & prefix/nested per-field tolerances isolated from input fields, dotted `--ignore` paths, strict `_end` marker validation, clean dropped/extra record `DIFF` attribution vs truncation `NOT_COMPARABLE`, single-pass bounded report retention, and built-in `--chunk-size` SHA-256 localization.
  - Declarative `RuleEngine` (`--rules rules.json`) with load-time pre-parsing and validation, evaluated independently on both sides supporting `conservation`, `bounds`, `monotonic`, `non_negative`, and `required_fields` with optional `when` filters and distinct `<missing>` vs `<non-numeric>` diagnostics.
  - Cross-platform `ExternalProcess` runner (`replaydelta run --baseline-cmd ... --candidate-cmd ...`) using Win32 `CreateProcessW` / POSIX `fork`+`execvp` with FD-safe `dup2`, async pipe draining, 64 MiB output capture cap, clamped timeouts, and hard timeout termination.
  - Runnable dependency-aware `ddmin` reducer (`replaydelta reduce`) with `{input}` validation, `--cwd` support, JSON-array format preservation, failure signature pinning, and directly executable minimized traces (`--out minimal.jsonl` or `reduced_case.json` + `reduced_input.mcap`) with automatic re-verification.
  - Unified `rd.report.v2` report model with UTF-8-safe serialization, crisp terminal summary, and zero-dependency single-file interactive HTML diff report (`report.html`) with Domain Metadata panel, debounced search, lazy raw JSON drawers, and strict XSS/`</script>` escaping.
- **Packaging, Optional Module Gating & Zero-Setup Build**:
  - Vendored lightweight `nlohmann/json`, `mcap`, and `liquibook` headers/sources under `third_party/` (~1.22 MiB / 1.28 MB total), CMake `FetchContent` resolution for `sqlite3` (3.50.4, optional, with local cache / system SQLite3 fallback), and CMake `file(DOWNLOAD)` with SHA-256 verification for `Catch2` (v3.16.1 amalgamated header+source, tests only).
  - Added optional build gates `-DREPLAYDELTA_ENABLE_ORDERBOOK=OFF` and `-DREPLAYDELTA_ENABLE_RECOVERY=OFF` to compile a lean core + Genesis + TraceDesk binary with zero Liquibook, MCAP, or SQLite dependencies.
  - Added `--version` / `-V`, `CMake install()` rules, `cases/generic_jsonl_demo/`, and slim 3-OS CI/Release workflows (including lean-core build verification and installed-binary smoke checks).

### Changed

- **CLI & Exit Codes**: Consolidated 19 phase-oriented subcommands into 6 orthogonal commands (`diff`, `run`, `reduce`, `orderbook`, `genesis`, `export-tracedesk`) and 5 clear exit codes (`0` `MATCH`, `10` `DIFF`, `11` `RULE_VIOLATION`, `12` `NOT_COMPARABLE`, `2` `ERROR`).
- **In-Process OrderBook, MCAP & SQLite WAL Recovery**: Moved OrderBook types/MCAP I/O out of `src/core/` into `src/adapters/orderbook/`, unified OrderBook execution loops into `RunnerOrchestrator::RunCommands`, hardened `RestoreFullSnapshot` conservation checks, `McapArchiveReader` index-drop validation, `JournalStore` null guards, and `RecoveryCoordinator` fencing, removed `LegacyCrossTextV1` and dead repeatability/codec paths, split `OrderBookInvariantsEvaluator::Evaluate()`, and eliminated all self-subprocess spawning in favor of fast in-process execution bridged to unified `rd.report.v2` & HTML reports.
- **Generalized Genesis Plugin & Lean TraceDesk Exporter**: Replaced hardcoded falling-plate Genesis importers and dual 1k+ LOC auditors (~4,720 L) with a generalized ~570 L recursive parameter & trajectory plugin compatible with arbitrary mechanisms (with strict parsing, numeric `--vary` guards, and string/numeric solver error bounds); slimmed TraceDesk export (~264 L) to emit truthful `Genesis/runs.json` (`schema: 1`, per-side `complete`/`step`, fail-closed digest validation) + `ReplayDelta/report.{json,html}` from any `rd.report.v2` report.
- **Documentation & Tests**: Collapsed docs into `README.md`, `docs/design.md`, and slim `AGENTS.md`; replaced 18 phase test files (~8.1s) with 7 fast modular CTest suites (35 test cases / 921 assertions in default build, ~1.9s; 6 CTest suites in lean core build).

### Removed

- Removed frozen `experiments/`, `src/bench/`, `scripts/` (`prepare_deps.py`, `build.ps1`, `build.sh`), `third_party/lock.json`, `CMakePresets.json`, self-subprocess isolation (`verify-repeat`, `recovery-worker`, `pipeline`), `EvidenceBundle` / `td.review.*.v0.2` ceremony, legacy phase fixtures (`cases/phase3_protocols/`, `cases/phase6_timing/`), and redundant historical docs (preserved in Git history).

## [v0.6.1] - 2026-12-25

Security, anti-masking, and cross-file integrity hardening release closing all 26 findings (`P0-1`–`P0-9`, `P1-1`–`P1-11`, `P2-1`–`P2-6`) from the v0.6.0 independent read-only audit — with zero new third-party dependencies and zero modifications to `experiments/` or external repositories.

### Fixed & Hardened

- **UTF-8 Path Fidelity & Fatal Exception Guard (`P0-1`)**: Promoted C++20 `std::u8string`-based `PathFromUtf8` / `PathToUtf8` / `PathFilenameUtf8` (with empty-view UBSan guard) into `replaydelta_core` and replaced all narrow `path(std::string)` / `.string()` path conversions and error strings across `core`, `mcap_io`, `genesis`, and `tracedesk`, plus added top-level exception catching in `main()`.
- **Cross-File Evidence Chain Binding & Integrity Boundary (`P0-2`, `P0-3`, `P1-9`, `P1-10`)**: `compare` / `VerdictEngine` now verify `case_id` and `input_sha256` match `CaseManifest`; `EvidenceBundleManager` requires and enforces cross-file `case_sha256`, `case_id`, and `input_sha256` binding on both pack and verify, mandatory `case`/`report_json` locators, same-binary dual-engine orderbook build IDs, explicit `integrity_model = "keyless_sha256_content_addressing"` with mandatory `signoff_record_sha256` validation on signed bundles (rejecting missing/empty/tampered digests with exit `18`), and contract exit codes `18`/`17` from `bundle-signoff`.
- **Control-Timing & TraceDesk Interop (`P0-4`, `P0-5`, `P1-5`, `P1-6`, `P1-9`)**: Eliminated all three energy bypasses in `ControlTimingAuditor` (both-missing now returns `IncompleteEvidence` / `NOT_OBSERVED`, one-sided missing still evaluates the present side, mismatched energy budget/target/window fails with exit `16`); enforced `LevelB`/`LevelC` credential gates, `> 0` step/scan periods, strict non-negative integer JSON parsing, mid-file corrupted JSONL rejection, and deterministic `<= 48`-char global unique TraceDesk ID allocation (verified against real `TraceDesk` `domain.js` decoding with `collisions=[]`); prevented stale bundles from emitting `"closed": true` `Genesis/runs.json`.
- **Genesis Trajectory & World Importer (`P0-6`, `P0-7`, `P1-1`, `P1-2`, `P2-3`, `P2-4`)**: Made `PhysicsToleranceExceeded` symmetric across Baseline and Candidate on zero-varied regression cases (`expected_varied_parameter` empty) while preserving `baseline_within_tolerance` reporting on isolated design-improvement sweeps; rejected same-step duplicate metric overwrites and relaxed tolerances; introduced `TrajectoryDiverged` (exit `10`) for fixed-parameter multi-step drift; required explicit `--allow-synthetic-checkpoint-slice` for synthetic `t=0` `LevelC` slicing (and blocked formal `LevelC` bundle packing); imported 3D snapshot components (`z`, quaternion `x`/`y`, `omega_body`); switched `JsonNumberToFixedDecimal` and `declared_parameters` to bounded arbitrary-scale `DecimalNormalize` (supporting `1e20` and Chrono 3D small exponents such as `-1.977e-41` while capping `exp_mag <= 350` and BigDecimal scale at 1024 digits).
- **OrderBook Invariants, Snapshots, Alignment & Recovery (`P0-8`, `P0-9`, `P1-3`, `P1-4`, `P1-6`, `P1-7`, `P1-8`, `P1-11`)**: Added overflow-safe accounting & 128-bit Pro-Rata math, FIFO crossed-book missed-matching detection, `Trade.subject_order_id == cmd.order_id` and non-zero `Cancel` enforcement, `StateSample` `UINT64_MAX` guard, full `RestoreFullSnapshot` bijection and non-negative sequence checks, `emitted_event_count` verification in `TraceAligner`, duplicate `RunHeader`/post-`EndOfRun`/duplicate `CommandEndMarker` rejection, `RecoveryCoordinator` `Aborted` rollback + replay event verification + `last_checkpoint_seq` checks + `NotChecked` export default, and checked SQLite `sqlite3_bind_*` & `seq` bounds.
- **CLI, Workflows, Tests & Docs (`P2-1`, `P2-2`, `P2-5`, `P2-6`)**: Replaced hardcoded `"MSVC"` metadata with `DetectCompilerVersion()`, checked all previously ignored CLI file writes/recovery calls, aligned `chunk-diff` `detail` semantics and sparse `input_pos` iteration, enforced `input_sha256` & `read_order` in `reduce`, enforced `engine_id`/`rule_version` compatibility on `run --engine`, switched `steady_now_ns()` to `steady_clock`, removed duplicate `replaydelta.all` double-run and added `replaydelta.v061` (18 non-duplicate CTest suites, 58 test cases / 1388 assertions), pinned all GitHub Actions in CI/Release to verified 40-char Commit SHAs, added Phase 6 E2E smoke to CI/Release, and completed the all-phase exit-code table in `docs/design.md`.

## [v0.6.0] - 2026-12-24

Cross-project interoperability milestone (Phase 6 / Tier B), adding multi-step physical trajectory auditing & `LevelC` checkpoint-resume verification for authentic Genesis Chrono snapshots, a multirate control-timing & exact work-energy residual auditor, a real `TraceDesk` client `Genesis/runs.json` decode bridge, and one-command `genesis-pipeline` orchestration — with zero new third-party dependencies and zero modifications to `experiments/`.

### Added

- **Phase 6A — Overflow-Free Exact Decimal, Multi-Step Chrono Snapshots & `LevelC` Checkpoint-Resume Audit**
  - Arbitrary-scale exact base-10 string arithmetic (`DecimalNormalize`, `DecimalCompare`, `DecimalAdd`, `DecimalSubtract`, `DecimalAbsDiff`) in `ExactDecimal`, handling 22+ digit scale differences in Chrono snapshots without `int64` overflow.
  - Opt-in `genesis-import --include-snapshots` ingesting authentic 81-frame `world_release` Chrono snapshots (`time_us`, `omega_rad_s`, `com_m`, `velocity_m_s`, `rotation_wxyz`) without fabricating Genesis tolerances, plus credential-gated `--level LevelC --checkpoint-ref <id> --checkpoint-time-us <T>`.
  - Full-sample tolerance validation across all `PhysicsMetricSample` records (preventing mid-trajectory or mixed untimed/timed tolerance masking), step-boundary chunk digests, earliest physical divergence localization (`first_divergent_step` at `time_us=250 us` on authentic `plate.json`), and strict `LevelC` checkpoint boundary and suffix drift auditing.
- **Phase 6B — Multirate Control-Timing & Independent Work-Energy Residual Auditor (`timing-audit`)**
  - New `ControlTimingAuditor` (`rd.timing.case.v1` / `rd.timing.trace.v1` / `rd.timing.report.v1`) and 5 frozen cases under `cases/phase6_timing/` implementing the joint architecture from `control-timing.md` and `TraceDesk/examples/timing.md`.
  - Independent non-masking evaluation of discrete actuator effective steps and exact work-energy residual ($r_E = W_{\text{drive}} - W_{\text{load}} - \Delta E_{\text{mech}}$): early actuation (`step=16` vs `17`) with identical terminal state and clean energy still fails with `TimingViolated` (exit `14`); compliant timing with exceeded energy residual fails with `EnergyBalanceViolated` (exit `14`); omitted commands or `step=null` observations fail with `IncompleteEvidence` (exit `12`); reordered external inputs suspend version attribution (exit `11`) while preserving single-side timing violations; `command` vs `command+step` comparator sensitivity is explicitly surfaced; step bounds strictly enforce `<= 2^53 - 1` (`Number.MAX_SAFE_INTEGER`) with zero signed-overflow UB.
- **Phase 6C — Real `TraceDesk` Client `Genesis/runs.json` Bridge & One-Command `genesis-pipeline`**
  - `tracedesk-export` now atomically emits `Genesis/runs.json` (`schema: 1`, `closed: true`, disambiguated observation IDs, preflight-validated against `TraceDesk/client/src/core/domain.ts:decode()` before writing any files) alongside `ReplayDelta/matcher.json` and v0.2 review-contract artifacts, verified directly against `TraceDesk/client/dist/core/domain.js`.
  - `export-case` now packages `rd.timing.case.v1` standalone cases cleanly.
  - New `genesis-pipeline` CLI command orchestrating `genesis-import` → `genesis-audit` → `bundle-pack` → optional `advise`/`signoff` → `tracedesk-export` → optional `export-case` with exact exit-code propagation and `pipeline_summary.json`.
- **Testing**: Added 3 new CTest suites (`replaydelta.phase6a`, `replaydelta.phase6b`, `replaydelta.phase6c`), bringing total verified coverage to **18 CTest suites (52 test cases / 1250 assertions)**.

### Known Scope Boundaries

- Hardware power-loss `fsync` tearing, multi-writer concurrency, and external side-effect delivery protocols remain outside v0.6.0 scope.
- Compressed MCAP (Zstd/LZ4), partial cancels (`Cancel qty_lots > 0`), market/stop orders, and cross-repository source changes to external `Genesis` / `TraceDesk` repositories remain outside v0.6.0 scope.

## [v0.5.0] - 2026-12-24

First cross-platform milestone release of the C++20 `replaydelta` engine and CLI (Phases 1–5), verified across Windows x64, Ubuntu x64, and macOS ARM64 with 43 SHA-256-locked offline dependencies and zero modifications to the original `experiments/` baseline probes.

### Added

- **Phase 1 — Reproducible Replay & Differential Reporting (`run`, `verify-repeat`, `compare`, `pipeline`)**
  - Deterministic isolated subprocess execution, input consumption tracking (`FileOrder`, `LogTimeOrder`, `BizSeqOrder`), per-command `CommandEndMarker` truncation detection, and dual order-book adapters (`liquibook_v2` and independent `reference_book`).
  - Independent order accounting invariant checks (`Q_accepted = Q_filled + Q_resting + Q_cancelled`) that catch shared two-sided bugs even when event streams match.
  - Machine-readable `report.json` and human-readable `report.md` rendered from a single `ReportModel` with traceable `raw_locator` pointers.
- **Phase 2 — SQLite WAL Recovery, Chunked Diffing, DAG Reduction & Pro-Rata Exploration (`recovery-demo`, `chunk-diff`, `reduce`)**
  - Statically linked SQLite `3.50.4` WAL (`synchronous=FULL`) single-writer commit journal and checkpoint recovery, verified against the 100 same-price bids + 37-lot sell crash/retry acceptance scenario across pre-commit and post-commit process exits (`_Exit(41)` / `_Exit(42)`).
  - Command-boundary `chunk-diff` digest scanning for non-monotonic diverge-then-reconverge traces, and single-source partial-order DAG dependency-preserving reducer benchmarked against equal-budget `ddmin`.
  - Counterfactual `pro_rata` allocation rule exploration with independent per-rule verification and fail-closed rejection when an indivisible remainder lacks an explicit rounding policy.
- **Phase 3 — Genesis 4D Causal Audit & TraceDesk Evidence Bundles (`genesis-audit`, `bundle-pack`, `bundle-verify`)**
  - Overflow-safe `ExactDecimal` fixed-point tolerance checks, 4D causal key `(session_id, run_id, revision, generation)` auditing (late-discard vs stale-writeback vs unknown), explicit qualification levels (`LevelA`/`LevelB`/`LevelC`), unit-mismatch rejection, and single-variable isolation enforcement (`MultipleDeclaredVariablesChanged`, exit code `16`).
  - Cryptographic 5-tuple `EvidenceBundle` with pack-time `bundle_core_sha256` tamper protection (exit code `18`), automatic invalidation when any of 6 tracked conditions change (exit code `17`), and strict separation between non-authoritative AI advisory hypotheses and `human_engineer` signoffs.
- **Phase 4 — Authentic Genesis Import, TraceDesk v0.2 Export, Case Packaging & Dual-Path Benchmark (`genesis-import`, `bundle-advise`, `bundle-signoff`, `tracedesk-export`, `export-case`, `bench`)**
  - Read-only `genesis-import` projecting authentic Genesis `world_release` JSON runs (including lossless scientific-notation expansion and failed-solver `Aborted` preservation) into frozen `rd.genesis.case.v1` cases, shipped with 3 verified `plate.json` samples.
  - Atomic `.part` -> rename TraceDesk v0.2 review-contract export (`plan.json`, `target.json`, `runs/`, `reviews/`, `decisions/`, `ReplayDelta/matcher.json`) and self-contained rerunnable case packaging (`export-case`).
  - Strictly separated dual-path benchmark (`bench`) reporting pure in-memory matching and recoverable SQLite WAL `FULL` throughput and latency percentiles independently.
- **Phase 5 & Release Engineering — Cross-Platform Portability, CI, Sanitizers & Packaging**
  - POSIX subprocess (`fork`/`execv`/`waitpid`) and executable-path portability (`_NSGetExecutablePath` / `/proc/self/exe`), `CMakePresets.json` for Windows/Linux/macOS, `scripts/build.sh`, and 3-OS GitHub Actions CI (`MSVC 19.44/19.52`, `GCC 15`, `Clang 21`, `AppleClang 21`, plus Linux Clang `ASan + UBSan`).
  - Root MIT `LICENSE` and tag-driven cross-platform GitHub Release packaging workflow (`.github/workflows/release.yml`) publishing `windows-x64`, `linux-x64`, and `macos-arm64` archives with `SHA256SUMS.txt`.

### Known Scope Boundaries

- Hardware power-loss `fsync` tearing, multi-writer concurrency, and external side-effect delivery protocols are not covered.
- Compressed MCAP (Zstd/LZ4), partial cancels (`Cancel qty_lots > 0`), and market/stop orders remain outside v0.5.0 scope.
- Cross-repository source changes and live desktop integration against external `Genesis` / `TraceDesk` repositories are governed separately under each repository's authorization.
