# ReplayDelta

**C++20 确定性事件回放与差分验证引擎 · Deterministic event replay & differential verification**

ReplayDelta 面向订单撮合、物理仿真等有状态系统。给定一份事件轨迹、基准构建和候选构建，目标是交付一份可审阅的行为差异报告，以及一个能独立重现故障的回归用例。

ReplayDelta targets stateful systems such as matching engines and physics simulators. Given an event trace and two builds, it aims to produce a reviewable account of how their behavior diverges and a standalone regression case that reproduces the failure.

[设计契约 / Design](docs/design.md) · [工程取舍 / Engineering notes](docs/engineering-notes.md) · [40 个开源项目 / Systems survey](docs/research.md) · [运行实验 / Run the probes](#run)

## 产品蓝图 · Product blueprint

**从版本差异追到具体事件。** 开发者选定案例和两份构建，在同一时间线上查看实际输入、有序输出和状态变化。选中首个不一致的字段，就能看到两侧取值、前后事件、规则版本及原始记录。报告保留观测盲区，区分输入变化、实现分歧和双方共同违反的规则。

**Trace a regression to an event.** Select a case and two builds. Inspect consumed inputs, ordered outputs, and state transitions on one timeline. Open the first differing field to see both values, nearby events, the governing rule, and the source records. The report identifies gaps in observation, changed inputs, behavioral differences, and violations shared by both builds.

**把一次故障留在测试里。** 工程师指定必须保留的故障条件。引擎沿事件依赖缩短轨迹，输出可重跑的案例、机器可读的比较结果和评审摘要。修复后依次复验缩减案例、原始轨迹和相邻正常案例。

**Turn a failure into a regression test.** Define the failure that must survive reduction. The engine respects event dependencies as it shortens the trace, then exports a runnable case, a machine-readable result, and a review summary. Verify a fix against the reduced case, the original trace, and neighboring cases that should still pass.

## 核心架构 · Target architecture

```mermaid
flowchart LR
    F["冻结案例<br/>Case manifest"] --> A["基准进程<br/>Baseline"]
    F --> B["候选进程<br/>Candidate"]
    A --> D["逐事件对齐<br/>Trace alignment"]
    B --> D
    A --> I["领域规则<br/>Invariants"]
    B --> I
    D --> R["差异报告<br/>Report"]
    I --> R
    R --> T["反例缩减<br/>Reducer"]
    T -.-> F
```

| 阶段 / Stage | 核心机制 | Engineering contract |
| --- | --- | --- |
| 01 · 执行 / Execution | 冻结初态、业务顺序、时钟、种子、配置和规则。两个进程分别记录实际构建与消费序列。先验证每个构建自身能重复。 | Pin the initial state, ordering policy, clock, seed, configuration, and rules. Each process records its build and consumed events. Establish repeatability within each build first. |
| 02 · 对齐 / Alignment | 按输入位置及其内部输出序号对齐。每条命令写结束标记，区分零输出和记录中断。状态注明采样点与可见字段。 | Pair outputs by input position and output ordinal. An end marker distinguishes an empty result from a truncated trace. State samples declare when and what they observe. |
| 03 · 判定 / Verdict | 输入重排时暂停版本归因。可比时报告首个可观测差异，另行逐侧检查业务不变量。 | Suspend attribution when inputs differ. For comparable runs, report the first observable divergence. Evaluate domain invariants independently on each side. |
| 04 · 缩减 / Reduction | 固定故障条件，保留创建、撤销、快照与恢复之间的依赖。每次删减都重跑，验证同一故障仍在。 | Preserve dependencies between creation, cancellation, checkpointing, and recovery. Rerun every reduction against the original failure predicate. |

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

- **自研核心 / Core**　C++20 内核负责执行隔离、顺序契约、比较、恢复校验与反例缩减。领域适配器定义可观测字段和判据。<br>
  The core owns isolation, ordering, comparison, recovery checks, and reduction. Adapters define observables and correctness rules.
- **组件复用 / Reuse**　MCAP 交换轨迹，SQLite 保存提交记录，Liquibook 对照共同支持的撮合规则。SPSCQueue 仅适用于单生产者、单消费者通道。<br>
  MCAP carries traces, SQLite journals commits, and Liquibook provides a cross-check for shared matching rules. SPSCQueue is reserved for single-producer, single-consumer paths.
- **跨项目接口 / Integration**　[Genesis](https://github.com/bliss-fox/Genesis) 先接只读轨迹，保留仿真单位、时间对齐与容差。完整重跑和快照续跑分别验证。[TraceDesk](https://github.com/bliss-fox/TraceDesk) 接收案例、双侧构建、策略和证据，组织修复复验。<br>
  Genesis starts with read-only traces and owns units, time alignment, and tolerances. Full replay and checkpoint recovery require separate qualification. TraceDesk links the case, builds, policy, and evidence to a review round.

联合设计推演 / Integration study · [多速率控制时序回归](https://github.com/bliss-fox/bliss-fox/blob/main/notes/control-timing.md) · [Control timing in multirate simulation](https://github.com/bliss-fox/bliss-fox/blob/main/notes/control-timing.en.md)

<a id="run"></a>

## 当前实现 · Runnable experiments

仓库提供三组 C++20 探针和一组 Python 实验，使用合成数据。统一引擎、命令行、快照恢复、自动缩减和跨项目适配器仍在设计中。<br>
The repository contains three C++20 probes and one Python experiment on synthetic data. The integrated engine, CLI, checkpoint recovery, automated reducer, and project adapters are in design.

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

[项目愿景 / Vision](docs/PROJECT_VISION.md) · [技术取舍与经验 / Engineering memory](docs/PROJECT_MEMORY.md) · [当前交接 / Current handoff](docs/CURRENT_HANDOFF.md) · [换机核对 / Migration](docs/PROJECT_MEMORY.md#move) · [接手约定 / Agent guide](AGENTS.md)
