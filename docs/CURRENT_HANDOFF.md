# ReplayDelta 当前交接｜Phase 1、Phase 2 与 Phase 3（3A/3B/3C）均已验收并推送主线

2026-12-24 · [接手约定](../AGENTS.md) · [愿景](PROJECT_VISION.md) · [设计契约](design.md) · [长期记忆](PROJECT_MEMORY.md) · [换机](PROJECT_MEMORY.md#move)

**Phase 1（`e8ec78e`）、Phase 2（`02e0589`）与 Phase 3（`3A → 3B → 3C`）均已完成双生成器实测、两轮独立只读复核（`PASS`）并获负责人正式验收与主线提交推送授权。** 全程零重型中间件、未修改任何外部仓库，只读实验目录 `experiments/` 保持零改动（`HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548`）。

**当前能做的事**　在 Windows x64（VS 2022 MSVC `19.44.35230.0`，C++20）上离线核验全部 43 份锁定依赖（含静态编译的 SQLite `3.50.4`），通过 `Ninja` / `VS2022` 双生成器零警告编译 `replaydelta` 与 `replaydelta_tests`，运行 **11 组 `ctest` 套件（38 个用例 / 840 条断言）**，覆盖完整 Phase 1 + Phase 2 + Phase 3 闭环：
- Phase 1：`run` / `verify-repeat` / `compare` / `pipeline`（对照 `1`/`2A`/`2B-i`/`2B-ii`/`3`/`3B` 与 `CE-01..CE-07`）；
- Phase 2A：`recovery-demo`（静态 SQLite `3.50.4` WAL + `synchronous=FULL`、子进程 `_Exit(41)`/`_Exit(42)`、100 笔同价买单 + 卖 37 + 盘口推进后二次重试零增量 + `PayloadConflict` + 不中断对照 + 双路径性能分离）；
- Phase 2B：`chunk-diff`（完整命令边界块摘要定位先分歧后汇合首差）与 `reduce`（单源偏序 DAG 依赖保持缩减 vs 同预算公平谓词 `ddmin` 对照）；
- Phase 2C：独立合成 `cases/pro_rata_exploration/` 比例分配规则探索（手算基准、独立分规则验算拦截 `(2,2)` 均分、缺失舍入策略拒收与外部反馈隔离声明）；
- Phase 3A：`genesis-audit`（`ExactDecimal` 无溢出精确十进制比较与定点算术、四维因果键 `(session_id, run_id, revision, generation)` 离散三态分型、三级资质 `LevelA/B/C` 凭据强制核验、禁止隐式单位换算、`pinned_parameters` 与 `RunHeader` 固定条件核验 `FixedConditionViolated`、单侧缺指标 `IncompleteEvidence` 与“支点移动 vs 负载减轻”多变量混杂拦截 `MultipleDeclaredVariablesChanged` 退出码 `16`）；
- Phase 3B：`bundle-pack` / `bundle-verify`（TraceDesk 五元组与打包即固化 `bundle_core_sha256` 防篡改 `EvidenceBundle`、禁止打包高于源报告资质与构建 ID 冲突、6 项关键条件变更自动降级 `StaleInvalidatedForNewCondition` 退出码 `17`、未签/已签篡改拦截 `TamperedEvidence` 退出码 `18`，以及 AI 非权威假设与人类工程师签署严格分离且拒绝向篡改/失效包写入 `Approved`/`Rejected` 签署）。

**尚未交付**　跨仓库真实联调（对接真实 Genesis / TraceDesk 产物与格式转换）、性能基准对照（内存路径 vs 可恢复路径）与 README/公开说明同步，以及跨平台（Linux/macOS）构建验证。

## 受测基线、工作区与依赖构建

| 项目 | 当前状态与入口 | 说明 |
| --- | --- | --- |
| Git 基线与分支 | `main`（与 `origin/main` 同步，含 Phase 1 + Phase 2 + Phase 3 全部已验收提交） | 本轮提交按功能与文档交接分次落盘并核对远端 `refs/heads/main`；工作区验收收尾后保持干净。 |
| 只读实验树 | `HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548` | `git diff -- experiments/` 为空；[依赖清单](../experiments/dependencies.json) 与四组探针原件零改动。 |
| 依赖锁定 | [lock.json](../third_party/lock.json) · [prepare_deps.py](../scripts/prepare_deps.py) | 锁定 43 份文件并校验 SHA-256（Phase 3 零新增第三方依赖，零重型中间件）。 |
| 构建与测试入口 | [build.ps1](../scripts/build.ps1) · [CMakeLists.txt](../CMakeLists.txt) · [CMakePresets.json](../CMakePresets.json) | VS 2022 MSVC `19.44.35230.0`（Windows SDK `10.0.26100.0`），C/C++20 `/W4 /WX /utf-8 /Zc:__cplusplus`；`ctest --output-on-failure` 运行 11 组套件。 |

```powershell
# 1. 离线核验 43 份锁定依赖（含 SQLite 3.50.4；亦可 --download）
python scripts/prepare_deps.py --local third_party/deps --out-dir build/deps

# 2. 在独立目录配置、编译并运行全部 11 组 CTest（Ninja Release，亦可换 -Generator VS2022）
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Generator Ninja -DepsDir build/deps -BuildDir build/ninja-release -Build -Test

# 3. 端到端实跑 Phase 3A / 3B
.\build\ninja-release\replaydelta.exe genesis-audit --case cases/phase3_protocols/genesis_pivot_load_confounded/case.json --out-dir build/e2e/genesis_confounded
.\build\ninja-release\replaydelta.exe genesis-audit --case cases/phase3_protocols/genesis_pivot_load_isolated/case.json --out-dir build/e2e/genesis_isolated
.\build\ninja-release\replaydelta.exe bundle-pack --case cases/phase3_protocols/genesis_pivot_load_isolated/case.json --report build/e2e/genesis_isolated/genesis_report.json --policy-id policy.genesis.v1 --level LevelB --out build/e2e/bundle.json
```

## 复核分离｜自验、独立复核与负责人决定

### 1. 开发与测试自验（2026-12-24）

- **双生成器编译与 CTest**：`Ninja` Release（49 步 `3.78s`）与 `VS2022` Release（`3.78s`）均以 0 自研警告完成全部目标编译（含新增 `replaydelta_genesis` 与 `replaydelta_tracedesk`）；`ctest --output-on-failure` **11/11 套件全通过**（共 **38 个用例 / 840 条断言**）。
- **Phase 3 端到端实跑结果**：
  - `genesis_cancel_discard`：退出码 `0`（`CleanComparable`，`LevelA_ReadOnlyTraceAudit`，双侧各 1 次迟到丢弃 0 违例）；
  - `genesis_stale_writeback`：退出码 `14`（`StaleWritebackViolated`，检出撤销后 `gen=1` 非法写回）；
  - `genesis_missing_evidence`：退出码 `12`（`IncompleteEvidence`，捕获缺失 `StepEndMarker` 与缺失固定参数 `load_mass`）；
  - `genesis_pivot_load_confounded`：退出码 `16`（`MultipleDeclaredVariablesChanged`，检出 `load_mass` + `pivot_pos` 同变并推荐 `OldPivot+OldLoad` vs `NewPivot+OldLoad` 隔离对照）；
  - `genesis_pivot_load_isolated`：退出码 `0`（`CleanComparable`，`LevelB_FullInitialRerun`，`ExactDecimal` 精确核对 `peak_stress` 差值 `-11.3 MPa` 与 Genesis 容差 `±10 MPa`）；
  - `bundle-pack` / `bundle-verify`：验证五元组防篡改（退出码 `18`）、6 条件逐项变更触发 `StaleInvalidatedForNewCondition`（退出码 `17`）、AI 假设挂载不改结论且拒绝 AI 冒充签署（`HumanSignoffRequired`）。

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
- **Phase 2**：已完成独立只读复核（`PASS`）、获负责人正式接受并推送至 `origin/main`（`02e0589c10188abc9573c7793518472d6d936722`）。
- **Phase 3 独立只读复核与负责人决定**：首轮独立复核（`tokless-reviewer`）检出 5 项阻塞缺陷与 5 项加固建议；全部修复并补齐专项回归单测（升至 38 用例 / 840 断言）后，经同一独立复核员完成二轮全量及对抗 PoC 复验，结论 **`PASS`（0 阻塞缺陷）**；负责人已正式接受 Phase 3 交付并授权提交推送至 `origin/main`，指示验收后继续推进下一阶段。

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
- **跨仓库真实联调**：Phase 3 已在 ReplayDelta 侧完成 Genesis 四维只读轨迹与 TraceDesk 五元组证据包的合成协议闭环，未修改外部 Genesis / TraceDesk 仓库，也未开展跨仓库真机物理仿真联调。
- **平台与输入边界**：压缩 MCAP（Zstd / LZ4 已显式禁用）、部分撤单（`Cancel qty_lots > 0` 拒收）、市价单 / 止损单，以及 Linux / macOS 工具链实际编译与运行（当前仅在 Windows x64 MSVC 完成实测）。

## 下一项可操作结果与停点

1. **规划并推进 Phase 4（真实跨项目对接与工程打磨）**：只读勘察本机 `Genesis` 与 `TraceDesk` 实际产物/接口契约、核对 `README.md` 与性能基准/导出缺口，形成下一阶段克制实施方案后再落地。
2. **跨仓库边界纪律**：严格遵守 `AGENTS.md`，未经各自仓库授权不修改外部仓库；ReplayDelta 侧优先交付无侵入桥接、真实格式摄取、性能基线测量与公开文档同步。

<a id="update"></a>

## 如何更新本页

阶段或交接发生变化时替换上方快照，保留本节。用 `git log -- docs/CURRENT_HANDOFF.md` 回查历次记录。填写日期、受测提交或工作区差异、依赖和构建、复现入口、实测与推演、证据位置和摘要、未覆盖条件、下一项可操作结果与停止条件。区分开发自验、复核和负责人决定。交接文件自身的版本由 Git 提供。

**给新 Agent 的接手指令**

> 请接手 ReplayDelta。先读根目录 AGENTS.md，按顺序核对 Git、愿景、长期记忆、设计契约、实验记录和当前交接。说明现有探针能证明什么、哪些仍是设计、下一步能试什么及停点。保留未提交改动，只执行本轮授权工作，交接前维护相应记录。
