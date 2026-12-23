# ReplayDelta 当前交接｜Phase 1 四笔订单报告原型已验收并同步主线，进入 Phase 2 规划与推进

2026-12-23 · [接手约定](../AGENTS.md) · [愿景](PROJECT_VISION.md) · [设计契约](design.md) · [长期记忆](PROJECT_MEMORY.md) · [换机](PROJECT_MEMORY.md#move)

**本轮已完成 Phase 1（“四笔订单报告”原型）实现、自动化双门控独立复核与负责人验收。** 基于干净 `main` 基线 [`274f723`](https://github.com/bliss-fox/ReplayDelta/commit/274f723b83fda557b2339cc22bd7bdafbd1cd0fd) 直接在 `main` 推进；负责人已正式接受 Phase 1 交付、授权本地提交并推送至 `origin/main`，并授权按默认顺序（`2A → 2B → 2C`）先规划后推进 Phase 2 开发。只读实验目录 `experiments/` 保持零改动（`HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548`）。

**当前能做的事**　在 Windows x64（VS 2022 MSVC `19.44.35230.0`，C++20）上使用锁定依赖离线校验、独立编译 C++20 命令行工具 `replaydelta` 与 Catch2 测试套件，运行 6 组 `ctest` 用例，并端到端实跑对照 `1` / `2A` / `2B-i` / `2B-ii` / `3` / `3B`，同步产出共享同一 `ReportModel` 与 `raw_locator` 的 `report.json` 与 `report.md`。现有四组[独立实验](../experiments/README.md)仍可按原入口重跑。

**尚未交付**　Phase 2A SQLite WAL 单写者订单簿恢复与 100 笔同价买单验收、Phase 2B 长轨迹连续事件块摘要与依赖保持 DAG 缩减、Phase 2C 按余量比例分配（Pro-Rata）规则探索实验，以及远期 Genesis 与 TraceDesk 跨进程适配器。

## 受测基线、工作区与依赖构建

| 项目 | 当前状态与入口 | 说明 |
| --- | --- | --- |
| Git 基线与分支 | `main`（从 `274f723b83fda557b2339cc22bd7bdafbd1cd0fd` 推进） | Phase 1 源码、案例、脚本、测试与文档已获负责人接受并按授权提交推送至 `origin/main`。 |
| 只读实验树 | `HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548` | `git diff -- experiments/` 为空；[依赖清单](../experiments/dependencies.json) 与四组探针原件零改动。 |
| 依赖锁定 | [lock.json](../third_party/lock.json) · [prepare_deps.py](../scripts/prepare_deps.py) | 锁定 41 份文件并校验 SHA-256（`s0` MCAP 2.2.0 14 份、`s6` Liquibook 2.0.0 22 份、`nlohmann/json` v3.12.0 2 份、`Catch2` v3.16.1 amalgamated 3 份），支持 `--download` 与 `--local`。 |
| 构建与测试入口 | [build.ps1](../scripts/build.ps1) · [CMakeLists.txt](../CMakeLists.txt) · [CMakePresets.json](../CMakePresets.json) | 激活 VS 2022 MSVC `19.44.35230.0`（Windows SDK `10.0.26100.0`），C++20 `/W4 /WX /utf-8 /Zc:__cplusplus`，支持 `Ninja` 与 `VS2022` 生成器；第三方警告隔离；`ctest --output-on-failure` 运行 6 组套件。 |

```powershell
# 1. 离线核验并准备 41 份锁定依赖（可改为 --download，或使用已有本地镜像 --local）
python scripts/prepare_deps.py --local third_party/deps --out-dir build/deps

# 2. 在独立目录配置、编译并运行 CTest（Ninja Release，亦可换 -Generator VS2022）
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Generator Ninja -DepsDir build/deps -BuildDir build/ninja-release -Build -Test

# 3. 端到端实跑单入口 CLI（以对照 1 为例，输出到隔离目录）
.\build\ninja-release\replaydelta.exe pipeline --case cases/four_orders_reordered/case.json --out-dir build/e2e/case1
```

## 复核分离｜自验、独立复核与负责人决定

### 1. 开发与测试自验（Gate 1 实证，2026-12-23）

- **依赖校验**：`prepare_deps.py --local` 在隔离目录校验全部 41 份锁定文件 SHA-256 通过（`Verified 41 locked files`）。
- **双生成器编译与 CTest**：`Ninja` Release 与 `VS2022` Release 均以 0 警告完成全部自研目标（`replaydelta_core`、`replaydelta_mcap_io`、`replaydelta_orderbook`、`replaydelta_cli`、`replaydelta_tests`）编译；`ctest --output-on-failure` 6 组套件（`replaydelta.sha256`、`replaydelta.alignment`、`replaydelta.invariants`、`replaydelta.baseline`、`replaydelta.counterexamples`、`replaydelta.all`，共 21 个用例 / 472 条断言，覆盖对照 `1`/`2A`/`2B-i`/`2B-ii`/`3`/`3B` 与 `CE-01..CE-07`）全部通过。
- **关键修复确认**：自验期间已修复并验证两项核心一致性缺陷——（1）`reference_adapter.cpp` 同价位队列改为按进入引擎的实际到达顺序（`input_pos` 升序）维护 FIFO，消除 `FileOrder`/`LogTimeOrder` 下的假阳性分歧；（2）`verdict_engine.cpp` 显式规范化各侧越界/不变量结果的 `run_side`，确保双侧独立归因字段与退出码一致。上述最终文件树已完成隔离目录回归重跑与 `git diff --check` 零告警校验。
- **端到端 `replaydelta.exe pipeline` 实跑结果（与规划第 2.6 节手算规格一致；`report.md` 字节数随 `--out-dir` 内嵌 `exec_path` 长度略有变化）**：

| 对照 | 案例文件 | 退出码 | `comparability_verdict` | `attribution_status` | 关键差异 / 未知区间 / 不变量发现 | 报告产物 |
| --- | --- | ---: | --- | --- | --- | --- |
| **1** | [case.json](../cases/four_orders_reordered/case.json) | `11` | `InputOrderMismatch` | `SuspendedInputMismatch` | `pos=1` 输入已不同（`A` vs `B`），`pos=3` 成交买方分歧；无假阳性不变量违规 | `report.json` + `report.md` |
| **2A** | [case_2a.json](../cases/four_orders_repeat_trunc/case_2a.json) | `0` | `Comparable` | `ComparableMatch` | 消费前缀 `[1..4]` 全匹配，双侧自重复性均 `Passed` | `report.json` + `report.md` |
| **2B-i** | [case_2b_trunc.json](../cases/four_orders_repeat_trunc/case_2b_trunc.json) | `12` | `IncompleteEvidence` | `InsufficientEvidence` | `Candidate[3..4]:MissingEndMarker`，`queue_order_comparison_status=NotSampled`，未完结订单会计标 `Indeterminate` | `report.json` + `report.md` |
| **2B-ii** | [case_2b_noindex.json](../cases/four_orders_repeat_trunc/case_2b_noindex.json) | `12` | `IncompleteEvidence` | `InsufficientEvidence` | `Candidate[1..4]:NoMessageIndex`，`prefix_input_status=UnreadableInput` | `report.json` + `report.md` |
| **3** | [case.json](../cases/four_orders_buyer_swap/case.json) | `10` | `Comparable` | `ComparableDivergence` | `pos=3` 成交 `counterparty_order_id`（`A` vs `B`）；`Candidate` 报 `INV-C-001:FifoPriorityViolation(B)` | `report.json` + `report.md` |
| **3B** | [case.json](../cases/partial_cancel_both_wrong/case.json) | `14` | `Comparable` | `BothBuildsViolatedInvariant` | 事件流零差异，双侧均报订单 `A` `ConservationViolation`（`4+6+6=16 != 10`，`independent_active_qty=0`） | `report.json` + `report.md` |

> 全部 6 组端到端运行中，双侧 `repeatability_status` 均为 `Passed`；`report.json` 与 `report.md` 共享同一 `ReportModel` 与不变 `raw_locator`。

### 2. 独立复核（自动化复核已通过 / 人类线下接手停点待确认）

- **自动化独立复核（已通过，2026-12-23）**：
  - 非编写者代码评审双分片均 `PASS`，实证对抗挑战（Empirical Challenger）结论为 `CHALLENGER_PASS`；
  - 主会话在完全隔离临时目录重新执行 `prepare_deps.py --local`（41 份锁定文件校验通过）、`build.ps1 -Config Release -Generator Ninja -Build -Test`（`/W4 /WX` 零警告、`ctest` 6/6 通过、`replaydelta_tests.exe` 472 assertions in 21 test cases 全通过）及 6 组端到端 `replaydelta.exe pipeline` 实跑，实测退出码与裁决字段与上表 100% 一致，并已逐份审阅 `report.md` 内容；`git diff -- experiments/` 为空且 `git diff --check` 退出码 `0`。
- **人类工程师线下接手复核（产品停点 Gate 2：待执行）**：需由另一位未参与本次会话的人类工程师在离线隔离目录中，仅凭 `cases/` 与导出的 `report.json` / `report.md` 独立复现上述判断并定位至原文。

### 3. 负责人决定

- **状态：已接受并授权推进（2026-12-23）。** 负责人正式接受 Phase 1 交付，授权本地提交并推送至 `origin/main`，并授权按默认顺序（`2A → 2B → 2C`）先完成 Phase 2 详细规划再直接展开开发；Phase 2 完成后仍须独立复核并另行等待负责人验收与推送授权。

## 四组只读对照探针（2026-12-18 基线，未修改）

`experiments/` 目录保持 [`9a917c8`](https://github.com/bliss-fox/ReplayDelta/commit/9a917c889697dcc7edbb81d397f71c61f26fb058) 原样（`HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548`）。[实验入口](../experiments/README.md)与[依赖清单](../experiments/dependencies.json)（38 份文件）仍可独立重跑四组原始探针：

| 探针 | 观察与适用范围 | 可追溯原件 |
| --- | --- | --- |
| MCAP × Liquibook | 第 1 条输入 A/B 已不同，第 3 条输入 S1 才触发不同买方，终盘均空。 | [输出](../experiments/cross-check/result.txt) · [归档](../experiments/cross-check/cross.mcap) |
| 队列与读取 | 文件序 ABCD，时间序 BCDA；去索引后时间序读取报预期错误。 | [日志](../experiments/smoke/run.log) · [有索引](../experiments/smoke/example.mcap) · [无索引](../experiments/smoke/noindex.mcap) |
| 部分成交与撤单 | 买 10、成 4、撤余 6；对象 `open_qty()` 仍显示 6，后续卖单未成交。 | [输出](../experiments/liquibook-check/result.txt) · [源码](../experiments/liquibook-check/probe.cpp) |
| SQLite 单写者 | 提交前与提交后回执前两个进程退出点各测 5 次均通过；B 重试返回 17，异载荷冲突。 | [输出](../experiments/sqlite-check/result.txt) · [源码](../experiments/sqlite-check/check_sqlite.py) |

## 未覆盖条件

- **Phase 2 恢复与缩减**：SQLite WAL 事务恢复协议与[100 笔同价买单恢复验收案例](PROJECT_VISION.md)、长轨迹连续事件块摘要与跨命令依赖 DAG 自动缩减尚未实现。
- **规则探索与领域扩展**：[按余量比例分配](design.md#exploration)等反事实探索规则，以及 [Genesis](https://github.com/bliss-fox/Genesis) / [TraceDesk](https://github.com/bliss-fox/TraceDesk) 适配器尚未接入。
- **Phase 1 故意限制的输入与平台边界**：压缩 MCAP（Zstd / LZ4 已显式禁用）、部分撤单（`Cancel qty_lots > 0` 退出码 `2` 拒收）、市价单 / 止损单、`SnapshotRef` 初态恢复（退出码 `2` 拒收），以及 Linux / macOS 工具链实际编译与运行（当前仅在 Windows x64 MSVC 完成实测）。

## 下一项可操作结果与停点

1. **Phase 2（`2A → 2B → 2C`）详细规划与顺序实现**：先完成 Phase 2 编码级架构规划，再依次实现与验收 `2A`（静态锁定 SQLite 源码、单写者 WAL 订单簿快照恢复与 100 笔同价买单验收）、`2B`（长轨迹事件块摘要与依赖保持 DAG 缩减 + 同预算 `ddmin` 对照）与 `2C`（按余量比例分配 Pro-Rata 规则探索实验、`(2,2)` 均分反例拦截与显式舍入策略校验）。
2. **停点**：Phase 2 全部实测、回归与独立复核完成后停止，等待负责人验收及是否提交推送的决定，不自动推送未验收改动，也不启动远期 Phase 3。

<a id="update"></a>

## 如何更新本页

阶段或交接发生变化时替换上方快照，保留本节。用 `git log -- docs/CURRENT_HANDOFF.md` 回查历次记录。填写日期、受测提交或工作区差异、依赖和构建、复现入口、实测与推演、证据位置和摘要、未覆盖条件、下一项可操作结果与停止条件。区分开发自验、复核和负责人决定。交接文件自身的版本由 Git 提供。

**给新 Agent 的接手指令**

> 请接手 ReplayDelta。先读根目录 AGENTS.md，按顺序核对 Git、愿景、长期记忆、设计契约、实验记录和当前交接。说明现有探针能证明什么、哪些仍是设计、下一步能试什么及停点。保留未提交改动，只执行本轮授权工作，交接前维护相应记录。
