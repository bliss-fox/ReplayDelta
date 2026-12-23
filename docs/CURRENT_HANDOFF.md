# ReplayDelta 当前交接｜Phase 2（2A/2B/2C）已验收并推送主线，进入 Phase 3 推进

2026-12-24 · [接手约定](../AGENTS.md) · [愿景](PROJECT_VISION.md) · [设计契约](design.md) · [长期记忆](PROJECT_MEMORY.md) · [换机](PROJECT_MEMORY.md#move)

**Phase 1（`e8ec78e`）与 Phase 2（`2A → 2B → 2C`）均已完成实现、双生成器验证、独立只读复核（`PASS`）并获负责人正式接受。** 负责人已授权将 Phase 2 提交推送至 `origin/main`，并授权按克制边界推进 Phase 3（Genesis 只读四维轨迹与条件隔离审计、TraceDesk 五元组证据包与条件失效护栏）。只读实验目录 `experiments/` 保持零改动（`HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548`）。

**当前能做的事**　在 Windows x64（VS 2022 MSVC `19.44.35230.0`，C++20）上离线核验全部 43 份锁定依赖（含静态编译的 SQLite `3.50.4` amalgamation 源码），通过 `Ninja` / `VS2022` 双生成器零警告编译 `replaydelta` 与 `replaydelta_tests`，运行 9 组 `ctest` 套件（32 个用例 / 671 条断言），并端到端执行：
- Phase 1：`run` / `verify-repeat` / `compare` / `pipeline`（对照 `1`/`2A`/`2B-i`/`2B-ii`/`3`/`3B` 与 `CE-01..CE-07`）；
- Phase 2A：`recovery-demo`（静态 SQLite `3.50.4` WAL + `synchronous=FULL`、提交前 `_Exit(41)` 与提交后回执前 `_Exit(42)` 真实子进程崩溃、100 笔同价买单 + 卖 37 + 盘口推进后二次重试零增量 + `PayloadConflict` + 与不中断连续运行 `VerdictEngine` 逐笔一致 + 双路径性能分离报告）；
- Phase 2B：`chunk-diff`（完整命令边界块摘要跳过一致前缀并定位先分歧后汇合轨迹首差）与 `reduce`（单源偏序 DAG 依赖保持缩减 vs 同预算公平谓词 `ddmin` 对照）；
- Phase 2C：独立合成 `cases/pro_rata_exploration/` 比例分配规则探索对照（`A6/B2/S1(4)/S2(4)` 手算基准、独立分规则验算拦截 `(2,2)` 均分掩盖、不可整除强制声明 `pro_rata_rounding_policy` 与外部反馈隔离声明）。

**尚未交付**　Phase 3 远期跨进程协议（Genesis 只读四维轨迹适配与“支点 vs 负载”因果隔离审计、TraceDesk 五元组证据包与 `StaleEvidence` 自动失效护栏及 Gate 4 克制边界检验）。

## 受测基线、工作区与依赖构建

| 项目 | 当前状态与入口 | 说明 |
| --- | --- | --- |
| Git 基线与分支 | `main`（从 `e8ec78efd911e31dd705b234d6dad4a87834e148` 推进） | Phase 2 源码、案例、脚本、测试与文档已获负责人正式接受并授权提交推送至 `origin/main`。 |
| 只读实验树 | `HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548` | `git diff -- experiments/` 为空；[依赖清单](../experiments/dependencies.json) 与四组探针原件零改动。 |
| 依赖锁定 | [lock.json](../third_party/lock.json) · [prepare_deps.py](../scripts/prepare_deps.py) | 锁定 43 份文件并校验 SHA-256（原 41 份 + 官方 SQLite `3.50.4` amalgamation `sqlite3.c`/`sqlite3.h` 2 份，支持压缩包与单文件双 SHA-256 校验，兼容 `--download` 与 `--local`）。 |
| 构建与测试入口 | [build.ps1](../scripts/build.ps1) · [CMakeLists.txt](../CMakeLists.txt) · [CMakePresets.json](../CMakePresets.json) | 激活 VS 2022 MSVC `19.44.35230.0`（Windows SDK `10.0.26100.0`），C/C++20 `/W4 /WX /utf-8 /Zc:__cplusplus`，`sqlite3_amalgamation` 静态 C 目标 `/w` 隔离；`ctest --output-on-failure` 运行 9 组套件。 |

```powershell
# 1. 离线核验并准备 43 份锁定依赖（含 SQLite 3.50.4；亦可 --download）
python scripts/prepare_deps.py --local third_party/deps --out-dir build/deps

# 2. 在独立目录配置、编译并运行全部 9 组 CTest（Ninja Release，亦可换 -Generator VS2022）
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Generator Ninja -DepsDir build/deps -BuildDir build/ninja-release -Build -Test

# 3. 端到端实跑 Phase 2A / 2B / 2C
.\build\ninja-release\replaydelta.exe recovery-demo --out-dir build/e2e/recovery_demo
.\build\ninja-release\replaydelta.exe pipeline --case cases/pro_rata_exploration/case_fifo_vs_prorata.json --out-dir build/e2e/pro_rata
.\build\ninja-release\replaydelta.exe reduce --case cases/pro_rata_exploration/case_fifo_vs_prorata.json --preserve-convergence --out-dir build/e2e/reduce_conv
```

## 复核分离｜自验、独立复核与负责人决定

### 1. 开发与测试自验（2026-12-23）

- **依赖校验**：`prepare_deps.py --local` 在隔离目录核验全部 43 份锁定文件 SHA-256 通过（`Verified 43 locked files`）。
- **双生成器编译与 CTest**：`Ninja` Release（`3.25s`）与 `VS2022` Release（`3.17s`）均以 0 自研警告完成全部目标编译（含 `replaydelta_recovery` 与 `sqlite3_amalgamation`）；`ctest --output-on-failure` **9/9 套件全通过**（`sha256`、`alignment`、`invariants`、`baseline`、`counterexamples`、`phase2a`、`phase2b`、`phase2c`、`all`，共 **32 个用例 / 671 条断言**）。
- **Phase 2 端到端实跑结果**：
  - **Phase 2A (`recovery-demo`)**：静态 SQLite `3.50.4`（`WAL` + `synchronous=FULL`），提交前崩溃子进程 `_Exit(41)` 恢复 `seq=100` 后重试成交 `37` 笔；提交后回执前崩溃子进程 `_Exit(42)` 恢复快照 `seq=100` + 后缀 `1` 条，买方 `B001..B037` 严格按序成交、余量 `B038..B100` 严格保留，首次重试与推进盘口（`B101`/`S_post`）后的二次重试均 `ReusedExisting`（零新增成交），异载荷 `S_37(38)` 触发 `PayloadConflict`，`integrity_check=ok`，与不中断运行走 `VerdictEngine` 对比为 `ComparableMatch`（退出码 `0`）；双路径分开度量（纯内存 `0.02 ms` / P99 `2.60 us` vs 可恢复 WAL `FULL` `36.81 ms` / P99 `623.50 us`）。
  - **Phase 2B (`chunk-diff` & `reduce`)**：40 命令先分歧后汇合长轨迹上证明点状态二分漏检而 `BlockDiffLocator` 跳过 2 个一致前缀块后精确命中 `input_pos=11`；单源偏序 DAG 缩减与同预算公平谓词 `ddmin` 在 `pro_rata_fifo_vs_prorata` 上对比：无终盘锁定均缩至 `[A,B,S1]`（DAG `5` 次重跑 vs `ddmin` `19` 次），开启 `--preserve-convergence` 均锁定 `[A,B,S1,S2]`（DAG `3` 次重跑 vs `ddmin` `13` 次），且拒单漂移与删 `A` 破坏性缩减均被 100% 拦截。
  - **Phase 2C (`pro_rata_exploration`)**：`case_fifo_vs_prorata.json` 退出码 `10`（FIFO `S1=(4,0), S2=(2,2)` vs Pro-Rata `S1=(3,1), S2=(3,1)`，累计 `(6,2)`，零违例，附外部反馈隔离声明）；`case_prorata_equal_split_bug.json` 退出码 `10` 且独立验算器拦截 `INV-C-001:ProRataFormulaViolation (expected={A:3, B:1}, actual={A:2, B:2})`；`case_prorata_rounding_missing.json` 退出码 `2`（`RoundingPolicyRequired`，拒绝静默四舍五入）；`case_prorata_rounding_explicit.json` 退出码 `10` 且零违例。

### 2. Phase 1 既有 6 组端到端对照（全部已回归保持一致）

| 对照 | 案例文件 | 退出码 | `comparability_verdict` | `attribution_status` | 关键差异 / 未知区间 / 不变量发现 | 报告产物 |
| --- | --- | ---: | --- | --- | --- | --- |
| **1** | [case.json](../cases/four_orders_reordered/case.json) | `11` | `InputOrderMismatch` | `SuspendedInputMismatch` | `pos=1` 输入已不同（`A` vs `B`），`pos=3` 成交买方分歧；无假阳性不变量违规 | `report.json` + `report.md` |
| **2A** | [case_2a.json](../cases/four_orders_repeat_trunc/case_2a.json) | `0` | `Comparable` | `ComparableMatch` | 消费前缀 `[1..4]` 全匹配，双侧自重复性均 `Passed` | `report.json` + `report.md` |
| **2B-i** | [case_2b_trunc.json](../cases/four_orders_repeat_trunc/case_2b_trunc.json) | `12` | `IncompleteEvidence` | `InsufficientEvidence` | `Candidate[3..4]:MissingEndMarker`，`queue_order_comparison_status=NotSampled`，未完结订单会计标 `Indeterminate` | `report.json` + `report.md` |
| **2B-ii** | [case_2b_noindex.json](../cases/four_orders_repeat_trunc/case_2b_noindex.json) | `12` | `IncompleteEvidence` | `InsufficientEvidence` | `Candidate[1..4]:NoMessageIndex`，`prefix_input_status=UnreadableInput` | `report.json` + `report.md` |
| **3** | [case.json](../cases/four_orders_buyer_swap/case.json) | `10` | `Comparable` | `ComparableDivergence` | `pos=3` 成交 `counterparty_order_id`（`A` vs `B`）；`Candidate` 报 `INV-C-001:FifoPriorityViolation(B)` | `report.json` + `report.md` |
| **3B** | [case.json](../cases/partial_cancel_both_wrong/case.json) | `14` | `Comparable` | `BothBuildsViolatedInvariant` | 事件流零差异，双侧均报订单 `A` `ConservationViolation`（`4+6+6=16 != 10`，`independent_active_qty=0`） | `report.json` + `report.md` |

> 全部 6 组端到端运行中，双侧 `repeatability_status` 均为 `Passed`；`report.json` 与 `report.md` 共享同一 `ReportModel` 与不变 `raw_locator`。

### 3. 独立复核与负责人决定

- **Phase 1**：已完成双门控独立复核、获负责人正式接受并推送至 `origin/main`（`e8ec78efd911e31dd705b234d6dad4a87834e148`）。
- **Phase 2 独立只读复核与负责人决定（已验收并授权推送，2026-12-24）**：只读复核子代理（`tokless-reviewer`）在独立隔离目录核查全部 37 个修改/新增文件、43 份依赖校验、0 警告编译与 `ctest` 9/9（671 项断言）给出 **`PASS`**，并已将复核提出的 3 项非阻塞加固落地通过最终回归；负责人已正式接受 Phase 2 交付、授权提交推送至 `origin/main`，并授权进入 Phase 3 规划与实现（Phase 3 完成后另行等待负责人验收与推送授权）。

## 四组只读对照探针（2026-12-18 基线，未修改）

`experiments/` 目录保持 [`9a917c8`](https://github.com/bliss-fox/ReplayDelta/commit/9a917c889697dcc7edbb81d397f71c61f26fb058) 原样（`HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548`）。[实验入口](../experiments/README.md)与[依赖清单](../experiments/dependencies.json)（38 份文件）仍可独立重跑四组原始探针：

| 探针 | 观察与适用范围 | 可追溯原件 |
| --- | --- | --- |
| MCAP × Liquibook | 第 1 条输入 A/B 已不同，第 3 条输入 S1 才触发不同买方，终盘均空。 | [输出](../experiments/cross-check/result.txt) · [归档](../experiments/cross-check/cross.mcap) |
| 队列与读取 | 文件序 ABCD，时间序 BCDA；去索引后时间序读取报预期错误。 | [日志](../experiments/smoke/run.log) · [有索引](../experiments/smoke/example.mcap) · [无索引](../experiments/smoke/noindex.mcap) |
| 部分成交与撤单 | 买 10、成 4、撤余 6；对象 `open_qty()` 仍显示 6，后续卖单未成交。 | [输出](../experiments/liquibook-check/result.txt) · [源码](../experiments/liquibook-check/probe.cpp) |
| SQLite 单写者 | 提交前与提交后回执前两个进程退出点各测 5 次均通过；B 重试返回 17，异载荷冲突。 | [输出](../experiments/sqlite-check/result.txt) · [源码](../experiments/sqlite-check/check_sqlite.py) |

## 未覆盖条件

- **真实物理断电与并发写者**：Phase 2A 实测覆盖单写者进程提交前 `_Exit(41)`、提交后回执前 `_Exit(42)` 与提交失败停流围栏重建，未覆盖硬件掉电 fsync 撕裂、多写者竞争或跨进程外部消息投递协议。
- **远期 Phase 3**：第二领域适配器（受“总时间净收益”停点约束）以及 [Genesis](https://github.com/bliss-fox/Genesis) / [TraceDesk](https://github.com/bliss-fox/TraceDesk) 跨进程证据协议尚未实现。
- **平台与输入边界**：压缩 MCAP（Zstd / LZ4 已显式禁用）、部分撤单（`Cancel qty_lots > 0` 拒收）、市价单 / 止损单，以及 Linux / macOS 工具链实际编译与运行（当前仅在 Windows x64 MSVC 完成实测）。

## 下一项可操作结果与停点

1. **Phase 3 规划与克制落地（`3A → 3B → 3C`）**：在不引入重型中间件、不跨仓修改外部仓库、严守 Gate 4 净收益克制边界的前提下，落地 Genesis 只读四维轨迹适配与“支点 vs 负载”隔离审计、TraceDesk 五元组证据包与 6 条件自动失效护栏、AI 假设与人类签署分离，以及完整测试与独立复核。
2. **停点**：Phase 3 完成实测、回归与独立复核后停在本地工作区，等待负责人验收与是否提交/推送的明确决定。

<a id="update"></a>

## 如何更新本页

阶段或交接发生变化时替换上方快照，保留本节。用 `git log -- docs/CURRENT_HANDOFF.md` 回查历次记录。填写日期、受测提交或工作区差异、依赖和构建、复现入口、实测与推演、证据位置和摘要、未覆盖条件、下一项可操作结果与停止条件。区分开发自验、复核和负责人决定。交接文件自身的版本由 Git 提供。

**给新 Agent 的接手指令**

> 请接手 ReplayDelta。先读根目录 AGENTS.md，按顺序核对 Git、愿景、长期记忆、设计契约、实验记录和当前交接。说明现有探针能证明什么、哪些仍是设计、下一步能试什么及停点。保留未提交改动，只执行本轮授权工作，交接前维护相应记录。
