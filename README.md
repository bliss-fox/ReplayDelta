# ReplayDelta

[![CI](https://github.com/bliss-fox/ReplayDelta/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/bliss-fox/ReplayDelta/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

**如果今晚让 AI 重写撮合器，明早我凭什么决定要不要换掉旧版？**<br>
*If AI rewrote my matching engine overnight, what evidence would I want before switching to it in the morning?*

我希望一个人即使面对早已超出自己直觉的复杂系统，依然有能力质疑它、拆解它，并有依据地改变它。ReplayDelta 的目标是成为一套 **C++20 可复现行为实验与差分验证引擎**。从四笔订单开始，把一次分歧变成别人能重跑的实验，也给下一种设计留下试错的余地。

I want people to feel free to question, take apart and change systems that have grown beyond what one person can hold in mind. I’m designing **a C++20 engine for reproducible experiments and differential verification of stateful systems**. The starting point is four orders. The goal is an experiment someone else can rerun, challenge and adapt to a new idea.

> **最终，我希望自己能够创造出那些让别人也成为创造者的工具。**<br>
> **Ultimately, I want to make tools that help other people become creators too.**<br>
> [三个项目的共同愿景 / Our shared vision](docs/PROJECT_VISION.md#shared-vision)

**现在可以试什么？**　完整的 **C++20 命令行引擎 `replaydelta`（Phase 1–5，已发布 [`v0.5.0`](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.5.0) 三平台预编译包）** 与[四组独立原始探针](#run)均可在本地离线构建与复跑：涵盖四笔订单差分报告（区分输入重排、顺位/守恒违例与缺证未知）、静态 SQLite `3.50.4` WAL 单写者快照恢复（100 笔同价买单验收）、分块摘要与 DAG 缩减、按余量比例分配规则探索、真实 [Genesis](https://github.com/bliss-fox/Genesis) `world_release` JSON 只读摄取与因果隔离审计、[TraceDesk](https://github.com/bliss-fox/TraceDesk) 五元组证据包与 v0.2 原子审查导出、独立复现案例打包、双路径性能基准，以及跨平台 POSIX 移植与已在 Windows（MSVC 19.44/19.52）、Ubuntu（GCC 15 / Clang 21 / Clang `ASan+UBSan` Debug）与 macOS ARM64（AppleClang）实跑验证的 GitHub Actions CI 与 Release 工作流。真实硬件掉电、多写者并发与跨仓库源码改动仍在待验或范围之外。

**What can I try today?**　Both the **C++20 `replaydelta` engine/CLI (Phases 1–5, with prebuilt 3-OS [`v0.5.0`](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.5.0) binaries)** and the [four standalone original probes](#run) can be built and reproduced offline: four-order differential reporting (separating input reordering, priority/conservation violations, and missing evidence), static SQLite `3.50.4` WAL single-writer checkpoint recovery (100 same-price bids acceptance), chunked digests & DAG reduction, pro-rata rule exploration, read-only ingestion & causal isolation audit of real [Genesis](https://github.com/bliss-fox/Genesis) `world_release` JSON runs, [TraceDesk](https://github.com/bliss-fox/TraceDesk) 5-tuple evidence bundles & v0.2 atomic exports, standalone case packaging, dual-path benchmarking, and POSIX portability verified on live 3-OS GitHub Actions CI and Release workflows across Windows (MSVC 19.44/19.52), Ubuntu (GCC 15 / Clang 21 / Clang `ASan+UBSan` Debug), and macOS ARM64 (AppleClang). Hardware power-loss testing, multi-writer concurrency, and cross-repo code changes remain pending or outside current scope.

[项目愿景 / Vision](docs/PROJECT_VISION.md) · [设计契约 / Design](docs/design.md) · [工程取舍 / Engineering notes](docs/engineering-notes.md) · [40 个开源项目 / Systems survey](docs/research.md) · [更新日志 / Changelog](CHANGELOG.md) · [MIT 许可 / License](LICENSE)

## 产品蓝图 · Product blueprint

### 复现过去 · What happened?

同一份文件，同一个撮合器。把[按文件顺序读改为按记录时间读](experiments/cross-check/result.txt)，第一笔成交的买方就从 A 变成了 B。两次回放结束时，订单簿都空了。第 3 条输入才触发成交，第 1 条输入就已经不同。**最早看见分歧的地方，可能离真正的原因还很远。**

Same file, same matching engine. [Switching from file order to timestamp order](experiments/cross-check/result.txt) changes the first buyer from A to B. Both books end empty. The first trade occurs at event three, but the inputs already differ at event one. **The first visible difference may be a long way from the cause.**

### 检验判断 · Which rule did we break?

第一份报告要让另一位工程师从差异字段回到原始记录，分清输入重排、顺位违规与证据不足。往后还要独立核算每笔订单的数量。即使两版都把已撤的 6 手算进活跃余量，也应能指出这笔重复计算。

The first report should let another engineer trace a differing field to the raw records and distinguish reordered inputs, a priority violation and missing evidence. Later, an independent check should catch six cancelled lots counted again as active, even if both builds make that mistake.

### 探索另一种设计 · What if we meant to change the behavior?

[手算推演](docs/design.md#exploration)里，同价买单 A、B 依次挂入 6 手和 2 手，再卖两次，每次 4 手。按业务序号优先，B 得等到第二次。若按在簿余量分配，B 第一次就能拿到 1 手。两种规则下最终都是 A 成交 6 手、B 成交 2 手。未来希望让人固定外部订单，只换分配规则，检验预测，保留能区分两种设计的短案例。

In this [pencil-and-paper example](docs/design.md#exploration), A bids for six lots and B for two at the same price. Two sell orders of four lots each follow. Under FIFO, B waits for the second sale. Under proportional allocation, B gets one lot on the first. Both rules end with six lots for A and two for B. A future experiment would hold the orders fixed, change just the allocation rule and keep a short case that distinguishes the two designs.

## 核心架构 · Target architecture

```mermaid
flowchart LR
    F["问题与控制条件<br/>Experiment plan"] --> A["基准进程<br/>Baseline"]
    F --> B["候选进程<br/>Candidate"]
    A --> D["逐事件对齐<br/>Trace alignment"]
    B --> D
    A --> I["领域规则<br/>Invariants"]
    B --> I
    D --> R["差异报告<br/>Report"]
    I --> R
    R --> T["保留关键行为<br/>Trace reduction"]
    T -.-> F
```

| 阶段 / Stage | 核心机制 | Engineering contract |
| --- | --- | --- |
| 01 · 执行 / Execution | 指定实验变量，冻结其余条件，包括初态、业务顺序、时钟、种子、配置和规则。两个进程分别记录实际构建与消费序列。先验证每个构建自身能重复。 | Declare what may change. Pin all other conditions, including initial state, ordering, clock, seed, configuration and rules. Each process records its build and consumed events. Establish repeatability within each build first. |
| 02 · 对齐 / Alignment | 按输入位置及其内部输出序号对齐。每条命令写结束标记，区分零输出和记录中断。状态注明采样点与可见字段。 | Pair outputs by input position and output ordinal. An end marker distinguishes an empty result from a truncated trace. State samples declare when and what they observe. |
| 03 · 判定 / Verdict | 输入重排时暂停版本归因。可比时报告首个可观测差异，另行逐侧检查业务不变量。 | Suspend attribution when inputs differ. For comparable runs, report the first observable divergence. Evaluate domain invariants independently on each side. |
| 04 · 缩减 / Reduction | 指定要保留的故障或设计差别。维护创建、撤销、快照与恢复之间的依赖，每次删减都重跑。 | Preserve dependencies between creation, cancellation, checkpointing, and recovery. Rerun each reduction to check that the original failure or intended difference survives. |

**从报告到实验。** 导出可重跑的案例、结构化结果、评审摘要与原始记录定位。修复后重跑短案例、原题和相邻正常案例。

**From a report to an experiment.** Export a runnable case, machine-readable findings, a review summary and pointers to the original records. Check a fix against the reduced case, the full trace and nearby cases that should still pass.

**长轨迹定位。** 先比较连续事件块的摘要，再展开首个不一致的块核对原文。两个状态可能先分歧后汇合，单个时刻的状态哈希不具备二分查找需要的单调性。

**Long traces.** Compare digests of ordered event blocks, then inspect the original records in the first differing block. Two runs can diverge and later reconverge, so equality of point-in-time state hashes is not a monotonic predicate for binary search.

### 首个应用 · Order matching and recovery

单品种模拟订单簿按价格优先、同价按业务序号 FIFO，在簿方确定成交价。时间戳可以相同。独立校验器按已接受的订单逐笔检查数量守恒，拒单单列。

The first adapter models one instrument with price priority, FIFO by business sequence at each price, and execution at the resting price. Timestamps can tie. An independent checker accounts for every accepted order and tracks rejections separately.

$$
Q_{\mathrm{accepted}} = Q_{\mathrm{filled}} + Q_{\mathrm{resting}} + Q_{\mathrm{cancelled}}
$$

**恢复协议。** 单写者在同一 SQLite 事务里提交命令、去重键、结果与进度，提交后再确认。从已提交记录导出 MCAP。恢复时校验快照版本，重建同价队列、余量、去重状态与末序号，再重放后续命令。库外副作用需要各自的交付协议。

**Recovery protocol.** A single writer commits the command, deduplication key, result, and progress in one SQLite transaction before acknowledging it. Export committed records to MCAP. On recovery, validate snapshot compatibility, restore queue order, remaining quantities, deduplication state, and sequence position, then replay the suffix. External effects require their own delivery guarantees.

> **目标验收案例 / Proposed acceptance test**<br>
> 100 笔同价、同时间戳的买单各 1 手。取快照后卖出 37 手，提交成功但回执丢失。恢复并重试同一请求。对照全量执行，买方顺序应为 1–37，队列应保留 38–100，重试新增成交为零。
>
> Queue 100 one-lot bids with the same price and timestamp. Take a checkpoint, sell 37 lots, and drop the acknowledgment after commit. Recover and retry the same request. Match uninterrupted execution trade by trade. Buyers 1–37 must fill in order, orders 38–100 must remain queued, and the retry must produce no additional fills.

### 复用与扩展 · Dependencies and adapters

- **自研核心 / Core**　C++20 内核负责执行隔离、顺序契约、比较、恢复校验与案例缩减。领域适配器定义可观测字段和判据。<br>
  The core owns isolation, ordering, comparison, recovery checks, and reduction. Adapters define observables and correctness rules.
- **组件复用 / Reuse**　MCAP 交换轨迹，SQLite 保存提交记录，Liquibook 对照共同支持的撮合规则。SPSCQueue 仅适用于单生产者、单消费者通道。<br>
  MCAP carries traces, SQLite journals commits, and Liquibook provides a cross-check for shared matching rules. SPSCQueue is reserved for single-producer, single-consumer paths.
- **跨项目接口 / Integration**　[Genesis](https://github.com/bliss-fox/Genesis) 先接只读轨迹，保留仿真单位、时间对齐与容差。完整重跑和快照续跑分别验证。[TraceDesk](https://github.com/bliss-fox/TraceDesk) 接收案例、双侧构建、策略和证据，组织修复复验。<br>
  Genesis starts with read-only traces and owns units, time alignment, and tolerances. Full replay and checkpoint recovery require separate qualification. TraceDesk links the case, builds, policy, and evidence to a review round.

联合设计推演 / Integration studies · [支点与负载 / Pivot and load](docs/design.md#integration) · [多速率控制时序回归](https://github.com/bliss-fox/bliss-fox/blob/main/notes/control-timing.md) · [Control timing in multirate simulation](https://github.com/bliss-fox/bliss-fox/blob/main/notes/control-timing.en.md)

<a id="run"></a>

## 当前实现 · Engine CLI & Runnable experiments

仓库同时提供 **C++20 引擎与命令行工具 `replaydelta`**（离线锁定 43 份依赖，含 MCAP `2.2.0`、Liquibook `2.0.0`、SQLite `3.50.4`、`nlohmann/json` 与 `Catch2 v3`）以及保持零改动的**四组原始对照探针**。<br>
The repository provides both the **C++20 `replaydelta` engine & CLI** (43 SHA-256-locked offline dependencies including MCAP `2.2.0`, Liquibook `2.0.0`, SQLite `3.50.4`, `nlohmann/json`, and `Catch2 v3`) and the unmodified **four standalone baseline probes**.

### 快速构建与运行引擎 · Build & run `replaydelta` (Windows / Linux / macOS)

预编译三平台发行包（含 `replaydelta` 二进制、`cases/`、`LICENSE` 与 `SHA256SUMS.txt`）见 [GitHub Releases](https://github.com/bliss-fox/ReplayDelta/releases)；也可按下方步骤离线自编译。

Windows x64 (PowerShell + VS 2022 MSVC):

```powershell
# 1. 准备并校验 43 份锁定依赖（支持 --download 在线拉取或 --local 离线镜像）
python scripts/prepare_deps.py --download --out-dir third_party/deps

# 2. 独立目录构建并运行全部 CTest 套件（Ninja Release；亦可换 -Generator VS2022）
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Generator Ninja -DepsDir third_party/deps -BuildDir build/ninja-release -Build -Test

# 3. 典型端到端命令：四笔订单差分 / 百单恢复 / 缩减 / Genesis 真实产物审计 / TraceDesk 签署与导出 / 双路径基准
.\build\ninja-release\replaydelta.exe pipeline --case cases/four_orders_reordered/case.json --out-dir build/e2e/reordered
.\build\ninja-release\replaydelta.exe recovery-demo --out-dir build/e2e/recovery
.\build\ninja-release\replaydelta.exe reduce --case cases/four_orders_buyer_swap/case.json --out-dir build/e2e/reduce
.\build\ninja-release\replaydelta.exe genesis-import --world cases/phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json --baseline-rev 1 --candidate-rev 2 --expected-varied pivot_x_mm --out-dir build/e2e/plate_case
.\build\ninja-release\replaydelta.exe genesis-audit --case build/e2e/plate_case/case.json --out-dir build/e2e/plate_audit
.\build\ninja-release\replaydelta.exe bundle-pack --case build/e2e/plate_case/case.json --report build/e2e/plate_audit/genesis_report.json --policy-id policy.genesis.v1 --level LevelB --out build/e2e/bundle.json
.\build\ninja-release\replaydelta.exe tracedesk-export --bundle build/e2e/bundle.json --case build/e2e/plate_case/case.json --report build/e2e/plate_audit/genesis_report.json --out-dir build/e2e/tracedesk_out
.\build\ninja-release\replaydelta.exe bench --orders 2000 --warmup 200 --recoverable-orders 200 --out-dir build/e2e/bench
```

Linux / macOS (Bash + Ninja + GCC / Clang, CI workflow in [.github/workflows/ci.yml](.github/workflows/ci.yml)):

```bash
python3 scripts/prepare_deps.py --download --out-dir third_party/deps
bash scripts/build.sh --config Release --deps-dir third_party/deps --build --test
# 可选：在 Linux/macOS Clang 或 GCC 下启用 ASan + UBSan 调试构建
# CC=clang CXX=clang++ bash scripts/build.sh --config Debug --sanitizers --deps-dir third_party/deps --build --test
```

### 四组原始对照探针 · Standalone baseline probes (`experiments/`, unmodified)

| 源码 / Source | 实验观察 | Recorded evidence |
| --- | --- | --- |
| [MCAP × Liquibook](experiments/cross-check/probe.cpp) | 第一个输入已重排，第三个输入触发不同成交，终盘相同。 | [Different first input and first fill, identical final books](experiments/cross-check/result.txt) |
| [MCAP × SPSCQueue](experiments/smoke/probe.cpp) | 关闭消息索引后，按时间读取报告错误。 | [Time-ordered reads require message indexes in this probe](experiments/smoke/run.log) |
| [Liquibook](experiments/liquibook-check/probe.cpp) | 撤单后对象仍显示余量 6，后续卖单成交量为零。 | [The cancelled balance is no longer executable](experiments/liquibook-check/result.txt) |
| [SQLite](experiments/sqlite-check/check_sqlite.py) | 两个进程退出点各测五次，重试只生效一次。 | [Ten single-writer trials across two process exit points](experiments/sqlite-check/result.txt) |

<details>
<summary>读取顺序如何改变成交 · How read order changes the first fill</summary>

[![同一份 MCAP 的文件序与时间序产生不同买方 / File order and log-time order select different buyers](docs/order.svg)](experiments/cross-check/result.txt)

两次执行使用同一份 Liquibook 代码。买方变更可以追溯到输入顺序，因此无法据此认定撮合器发生版本回归。<br>
Both runs use the same Liquibook code. The buyer changes with input order, so this result cannot establish a matching-engine regression.

</details>

### 本机复现 · Reproduce locally

在仓库根目录使用 PowerShell。C++ 实验环境为 Windows x64、Visual Studio 2022、CMake 和 Python。准备脚本按[固定清单](experiments/dependencies.json)下载并校验依赖。<br>
Run from the repository root in PowerShell on Windows x64 with Visual Studio 2022, CMake, and Python. The [setup script](experiments/prepare.py) downloads and verifies pinned dependencies.

```powershell
Set-Location -LiteralPath experiments
python prepare.py --download
cmake -S cross-check -B build/cross -G "Visual Studio 17 2022" -A x64
cmake --build build/cross --config Release
Push-Location -LiteralPath build/cross
try {
    & .\Release\probe.exe
} finally {
    Pop-Location
}
```

仅使用 Python 时，在 `experiments` 下运行 `python -B sqlite-check/check_sqlite.py`。脚本会重写同目录的 `result.txt`，可先复制脚本到空目录再运行。<br>
For the Python-only experiment, run `python -B sqlite-check/check_sqlite.py` from `experiments`. It regenerates the adjacent `result.txt`. To preserve the checked-in record, run a copy of the script in an empty directory.

[完整环境与四组复现方法 / Reproduction guide](experiments/README.md) · [归档样本 / Sample trace](experiments/cross-check/cross.mcap) · [原始输出 / Expected output](experiments/cross-check/result.txt)

## 维护与交接 · Project handoff

[项目愿景 / Vision](docs/PROJECT_VISION.md) · [技术取舍与经验 / Engineering memory](docs/PROJECT_MEMORY.md) · [当前交接 / Current handoff](docs/CURRENT_HANDOFF.md) · [更新日志 / Changelog](CHANGELOG.md) · [换机核对 / Migration](docs/PROJECT_MEMORY.md#move) · [接手约定 / Agent guide](AGENTS.md) · [MIT License](LICENSE)
