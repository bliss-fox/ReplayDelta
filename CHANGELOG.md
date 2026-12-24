# Changelog

All notable changes to ReplayDelta are documented in this file.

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
