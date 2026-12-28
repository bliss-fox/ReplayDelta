# ReplayDelta Development & Maintenance Guide

Guidelines for working on `bliss-fox/ReplayDelta` (C++20, default branch `main`).

## Repository Baseline Check

Before editing, confirm repository state without overwriting existing work:

```bash
git status -sb
git log -5 --oneline
```

Create a focused feature branch from `main` for substantive changes; keep diffs scoped and verify `git diff --check` before committing.

## Architecture & Build Rules

- Read [README.md](README.md) and [docs/design.md](docs/design.md) for current CLI commands, exit codes, and `rd.report.v2` contracts.
- Keep `src/core/` strictly domain-agnostic. Domain logic belongs in `src/adapters/orderbook/`, `src/recovery/`, `src/adapters/genesis/`, or `src/protocols/tracedesk/`.
- Keep independent acceptance in `src/acceptance/`, approval policy in `src/adapters/approval/` and optional collection in `integrations/rdflow/` and `integrations/langgraph/`. See [the acceptance contract](docs/acceptance.md). Include `independent_acceptance` and exercise the optional adapters when changing workflow behavior. Set `REPLAYDELTA_EXE` to the absolute built binary, run `python -B -m unittest discover -s tests -v` from `integrations/` and run the [LangGraph tests](integrations/langgraph/README.md) with their dependencies.
- Build natively with standard CMake (no Python wrapper scripts required):

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

- All first-party targets build with `/W4 /WX` (MSVC) and `-Wall -Wextra -Werror` (GCC/Clang). Optional sanitizers on GCC/Clang: `-DREPLAYDELTA_ENABLE_SANITIZERS=ON`.
- Lightweight third-party headers/sources (`nlohmann/json`, `mcap`, `liquibook`) live in `third_party/`; `sqlite3` and `Catch2` are managed via `cmake/Dependencies.cmake`.

## Verification Expectations

- **Keep comparability and rule checks distinct**: input mismatches, confounded parameters, and missing `_end` markers return `NOT_COMPARABLE` (exit `12`); independent rule/invariant failures return `RULE_VIOLATION` (exit `11`) even when baseline and candidate outputs match.
- **Test real behavior, not mocks**: run all CTest suites (`decimal_and_util`, `diff_and_rules`, `external_process_and_reduce`, `html_and_report`, `orderbook_and_recovery`, `genesis_and_tracedesk`, `cli_smoke`) and exercise CLI smoke commands after modifying execution paths.
- **Do not commit build outputs or transient artifacts**: keep `build/`, `out/`, `dist/`, `third_party/deps/`, and `*.db*` untracked.
