# Changelog

All notable changes to ReplayDelta are documented in this file.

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
