# ReplayDelta

**ReplayDelta** is a C++20 tool for independent acceptance, deterministic replay and differential verification.

**ReplayDelta** 是一款支持独立验收、确定性回放与差分验证的 C++20 工具。

**Can you reproduce the decision without ReplayDelta?** [Compare the verifier with plain scripts](docs/experiment-study.md) or [read the product direction](docs/PROJECT_VISION.md#independence).

**把 ReplayDelta 拿走，还能得出相同的判断吗？** [复算工位仿真与斜面实测的结果](docs/experiment-study.md#recount) · [为什么保留独立工具，暂缓独立商业化](docs/PROJECT_VISION.md#independence)

**First workflow check** · [Quick start](integrations/rdflow/FIRST.md) · [Five timed trials](docs/first-acceptance.md) · [Reproduce the trials](examples/first/README.md)

**第一次接入** · [中文操作指南](integrations/rdflow/FIRST.zh-CN.md) · [五个新项目的实测耗时](docs/first-acceptance.md) · [复跑代码](examples/first/README.md)

With Python 3.10+ and the installed executable beside `rdflow.pyz`, generate a small adapter and connect your isolated workflow. The test freezes one requirement set, checks a declared fault and its repair, and rechecks both reports offline.

安装时如果检测到 Python 3.10 及以上版本，`bin` 下会同时生成原生程序和 `rdflow.pyz`。在独立目录生成适配器，接入自己的隔离工作流后运行验收。只想练习时使用 `test --demo`，不会签发验收记录。

```sh
python /path/to/rdflow.pyz start
# Edit accept.py to call the workflow.
python /path/to/rdflow.pyz test accept.py --out trial
```

**Can an upgraded workflow finish yesterday's approvals?** Freeze what the reviewer saw, try approval and rejection on private copies, then check what reached the local sink. [Try the LangGraph upgrade](integrations/langgraph/README.md) or [review captured evidence with the native CLI](docs/acceptance.md).

**升级后，昨天的审批单还能交给新版处理吗？** 保存审批人当时看到的内容，在隔离副本上分别试跑同意和拒绝，再核对本地实际收件记录。可直接使用仓库内的示例验证分流结果，无需 Genesis、模型或在线服务。

Have a run export already? [Map fields and receiver records](integrations/rdflow/README.md) with Python's standard library, then [review cases by business reference](docs/decisions.md). See the [five-project comparison](docs/workflow-study.md) and [runnable probes](examples/workflows/README.md).

已有运行记录时，可以[配置字段与收件记录](integrations/rdflow/README.md)，再[按业务单查看处理建议](docs/decisions.md)。参阅[五个项目的接入对照](docs/workflow-study.md)与[复跑指南](examples/workflows/README.md)。

Compare arbitrary JSONL/JSON traces with exact arbitrary-precision tolerances and declarative rules, execute and diff real external commands, minimize failing traces into directly runnable reproductions, inspect interactive single-file HTML diff reports, and verify OrderBook/MCAP/SQLite WAL recovery or Genesis physics revisions through lean plugins on a single unified engine.

---

## Quick Start (Zero-Setup Native CMake)

Lightweight headers/sources (`nlohmann/json`, `mcap`, `liquibook`) are vendored directly under `third_party/`. `sqlite3` (3.50.4, when recovery is enabled) is fetched via CMake `FetchContent` (or reused from a local cache / `-DREPLAYDELTA_USE_SYSTEM_SQLITE=ON`), and `Catch2` (v3.16.1, tests only) is downloaded via CMake `file(DOWNLOAD)` with SHA-256 verification. No Python scripts or preset wrappers are required.

```bash
# Single-config generator (Linux / macOS / Windows Developer Prompt with Ninja)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

On Windows with the default Visual Studio multi-config generator (without Ninja):

```powershell
cmake -B build
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

Optional lean core build (omits Liquibook, MCAP, and SQLite3 completely):

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DREPLAYDELTA_ENABLE_ORDERBOOK=OFF \
  -DREPLAYDELTA_ENABLE_RECOVERY=OFF
```

Install the binary, example cases, and documentation:

```bash
cmake --install build --prefix ./install
```

> **Windows runtime note**: Prebuilt Windows binaries compiled with MSVC use the dynamic C++ runtime (`/MD`) and require the Microsoft Visual C++ Redistributable (`vcruntime140.dll` / `msvcp140.dll`).

Check version:

```bash
./build/replaydelta --version
```

### Verify a Published Package

The **ReplayDelta Release** workflow runs package verification automatically after publishing the GitHub Release. To verify an existing release, run **Verify Published Release** on `main` with its tag.

```bash
gh workflow run verify-release.yml --ref main -f release_tag=v0.7.1
```

You can also exercise the same job from **ReplayDelta Release**. Supply `verify_release_tag` to skip the build and publish jobs.

```bash
gh workflow run release.yml --ref main -f verify_release_tag=v0.7.1
```

The workflow downloads the archive and `SHA256SUMS.txt` on each native runner. It verifies the archive before extraction, checks the installed executable's version and build commit against the tag, and runs the bundled example with an expected `RULE_VIOLATION` (exit `11`).

---

## Commands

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

Reports from the generic comparison engine record alignment, input fields, tolerances, ignored fields, completion checks and the rules file digest in `metadata.comparison_policy`. A missing declared input on one side returns exit 12 even if the whole parent object is absent.

### 2. `run` — Execute & Compare Real External Programs

```bash
./build/replaydelta run \
  --input input.jsonl \
  --baseline-cmd "./app_v1 --in {input} --out {output}" \
  --candidate-cmd "./app_v2 --in {input} --out {output}" \
  --tol 0.001 --timeout-ms 30000 --out-dir out/run
```

If `{output}` is omitted, each command's `stdout` is parsed directly as a JSONL/JSON trace. Supports all `diff` options (`--key`, `--tol`, `--rules`, `--ignore`, `--out-dir`, `--html`, etc.).

Keep source files separate from generated outputs. With `--out-dir`, a command using `{output}` writes to `baseline_output.jsonl` or `candidate_output.jsonl` in that directory. ReplayDelta checks both destinations before starting either program and returns exit 2 on a conflict.

### 3. `reduce` — Runnable Trace Minimization

Use [`--preserve-incident`](docs/incident-reduction.md) to keep the same side, rule, request and triggering event when minimizing an external-command trace.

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

# Run 100-equal-price-buys SQLite WAL rollback/reopen/checkpoint/idempotency/conflict recovery suite in-process
./build/replaydelta orderbook recover --out-dir out/ob_recover
```

> **Recovery scope note**: `orderbook recover` verifies in-process SQLite WAL (`synchronous=FULL`) transaction rollback, coordinator fencing, checkpoint restore, WAL suffix replay, idempotent request-key reuse, and payload-conflict rejection against an uninterrupted baseline (it does not simulate OS `SIGKILL` or hardware power-loss `fsync` tearing). Both `orderbook` and `recover` can be omitted at configure time via `-DREPLAYDELTA_ENABLE_ORDERBOOK=OFF` and `-DREPLAYDELTA_ENABLE_RECOVERY=OFF`.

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

### 6. `export-tracedesk` — Export an `rd.report.v2` Comparison to TraceDesk

```bash
./build/replaydelta export-tracedesk \
  --report out/genesis/report.json \
  --out-dir out/tracedesk
```

Writes `Genesis/runs.json` (schema 1), `ReplayDelta/report.json`, and `ReplayDelta/report.html`. The manifest sets `closed` to true only for complete, comparable runs.

### 7. `verify` — Independent acceptance

Run from the repository root with fresh output directories. The first example intentionally exits 11. Open `out/review/report.html` to see one regression and one defect shared by both builds. The second example verifies the repair without a baseline and exits 0.

```bash
./build/replaydelta verify --plan cases/approval/plan.json --baseline cases/approval/baseline.json --candidate cases/approval/candidate.json --out-dir out/review --bundle
./build/replaydelta verify --plan cases/approval/plan.json --candidate cases/approval/fixed.json --out-dir out/repair
```

The receiver sets the plan. `verify` returns 0 for `PASS`, 11 for `FAIL`, 12 for `UNKNOWN` or `CHANGED` and 2 for an error. Its [acceptance report](docs/acceptance.md) uses `rd.acceptance.v1`. The optional [LangGraph integration](integrations/langgraph/README.md) collects observations. The [order recovery example](cases/acceptance_recovery/README.md) uses the same verifier with generic checks.

---

## Comparison Exit Codes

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
