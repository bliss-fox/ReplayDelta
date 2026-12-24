# ReplayDelta 当前交接｜Phase 1–4 均已验收并推送主线

2026-12-24 · [接手约定](../AGENTS.md) · [愿景](PROJECT_VISION.md) · [设计契约](design.md) · [长期记忆](PROJECT_MEMORY.md) · [换机](PROJECT_MEMORY.md#move)

**Phase 1（`e8ec78e`）、Phase 2（`02e0589`）、Phase 3（`f70ae8c`）与 Phase 4（`4A → 4B → 4C → 4D`）均已完成双生成器实测、两轮独立只读复核（`PASS`）并获负责人正式验收与主线提交推送授权。** 全程零新增第三方依赖、零修改外部仓库（外部 Genesis / TraceDesk 仓库仅只读核对），`experiments/`（`HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548`）与 `src/core/` 均保持零改动。

**当前能做的事**　在 Windows x64（VS 2022 MSVC `19.44.35230.0`，C++20）上离线核验全部 43 份锁定依赖，通过 `Ninja` / `VS2022` 双生成器零警告编译 `replaydelta` 与 `replaydelta_tests`，运行 **14 组 `ctest` 套件（43 个用例 / 971 条断言）**，覆盖完整 Phase 1 + Phase 2 + Phase 3 + Phase 4 闭环：
- Phase 1：`run` / `verify-repeat` / `compare` / `pipeline`（对照 `1`/`2A`/`2B-i`/`2B-ii`/`3`/`3B` 与 `CE-01..CE-07`）；
- Phase 2A：`recovery-demo`（静态 SQLite `3.50.4` WAL + `synchronous=FULL`、子进程 `_Exit(41)`/`_Exit(42)`、100 笔同价买单 + 卖 37 + 盘口推进后二次重试零增量 + `PayloadConflict` + 不中断对照 + 双路径性能分离）；
- Phase 2B：`chunk-diff`（完整命令边界块摘要定位先分歧后汇合首差）与 `reduce`（单源偏序 DAG 依赖保持缩减 vs 同预算公平谓词 `ddmin` 对照）；
- Phase 2C：独立合成 `cases/pro_rata_exploration/` 比例分配规则探索（手算基准、独立分规则验算拦截 `(2,2)` 均分、缺失舍入策略拒收与外部反馈隔离声明）；
- Phase 3A：`genesis-audit`（`ExactDecimal` 无溢出精确十进制比较与定点算术、四维因果键 `(session_id, run_id, revision, generation)` 离散三态分型、三级资质 `LevelA/B/C` 凭据强制核验、禁止隐式单位换算、`pinned_parameters` 与 `RunHeader` 固定条件核验 `FixedConditionViolated`、单侧缺指标 `IncompleteEvidence` 与“支点移动 vs 负载减轻”多变量混杂拦截 `MultipleDeclaredVariablesChanged` 退出码 `16`）；
- Phase 3B：`bundle-pack` / `bundle-verify`（TraceDesk 五元组与打包即固化 `bundle_core_sha256` 防篡改 `EvidenceBundle`、禁止打包高于源报告资质与构建 ID 冲突、6 项关键条件变更自动降级 `StaleInvalidatedForNewCondition` 退出码 `17`、未签/已签篡改拦截 `TamperedEvidence` 退出码 `18`，以及 AI 非权威假设与人类工程师签署严格分离且拒绝向篡改/失效包写入 `Approved`/`Rejected` 签署）；
- Phase 4A：`genesis-import`（只读摄取真实 Genesis `world_release.exe` JSON 输出并无损展开科学计数法，产出冻结 `rd.genesis.case.v1` + 轨迹供 `genesis-audit` 审计；附 3 组真实 `plate.json` 实跑样本：`genesis_plate_pivot_isolated` 退出码 `0`、`genesis_plate_pivot_density_confounded` 退出码 `16`、`genesis_plate_solver_failed` 退出码 `12`）；
- Phase 4B：`bundle-advise` / `bundle-signoff` / `tracedesk-export`（原子 `.part` → 重命名导出 TraceDesk v0.2 `plan.json`/`target.json`/`runs/`/`reviews/`/`decisions/` 与 `ReplayDelta/matcher.json`，篡改包拒导返回 `18`，失效包降级 `unverified` 且清除 `ownerDecision` 返回 `17`）与 `export-case`（支持订单簿与 Genesis 两种案例的自包含独立复现包 + `package_manifest.json` + `RERUN.md`）；
- Phase 4C：`bench`（严格分离纯内存撮合路径与可恢复 SQLite WAL `synchronous=FULL` 路径的性能基准套件，固定种子 `workload_sha256`、预热与 P50/P95/P99/Max 分位延迟，零异常中止放过）；
- Phase 4D：中英双语 [README.md](../README.md) 实装入口同步与 3 组新 CTest 套件接入。

**尚未交付**　跨平台（Linux / macOS）POSIX 移植与 GitHub Actions 三平台自动化 CI（Phase 5 推进目标）；以及范围之外的硬件掉电/多写者并发测试与外部仓库跨仓源码协同。

## 受测基线、工作区与依赖构建

| 项目 | 当前状态与入口 | 说明 |
| --- | --- | --- |
| Git 基线与分支 | `main`（与 `origin/main` 同步，含 Phase 1–4 全部已验收提交） | 本轮提交按功能与文档交接分次落盘并核对远端 `refs/heads/main`；工作区验收收尾后保持干净。 |
| 只读实验树 | `HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548` | `git diff -- experiments/` 与 `git diff -- src/core/` 均为空；[依赖清单](../experiments/dependencies.json) 与四组探针原件零改动。 |
| 依赖锁定 | [lock.json](../third_party/lock.json) · [prepare_deps.py](../scripts/prepare_deps.py) | 锁定 43 份文件并校验 SHA-256（Phase 4 零新增第三方依赖，零重型中间件）。 |
| 构建与测试入口 | [build.ps1](../scripts/build.ps1) · [CMakeLists.txt](../CMakeLists.txt) · [CMakePresets.json](../CMakePresets.json) | VS 2022 MSVC `19.44.35230.0`（Windows SDK `10.0.26100.0`），C/C++20 `/W4 /WX /utf-8 /Zc:__cplusplus`；`ctest --output-on-failure` 运行 14 组套件。 |

```powershell
# 1. 离线核验 43 份锁定依赖（含 SQLite 3.50.4；亦可 --download）
python scripts/prepare_deps.py --local third_party/deps --out-dir build/deps

# 2. 在独立目录配置、编译并运行全部 14 组 CTest（Ninja Release，亦可换 -Generator VS2022）
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Generator Ninja -DepsDir build/deps -BuildDir build/ninja-release -Build -Test

# 3. 端到端实跑 Phase 4A / 4B / 4C
.\build\ninja-release\replaydelta.exe genesis-import --world cases/phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json --baseline-rev 1 --candidate-rev 2 --expected-varied pivot_x_mm --out-dir build/e2e/plate_case
.\build\ninja-release\replaydelta.exe genesis-audit --case build/e2e/plate_case/case.json --out-dir build/e2e/plate_audit
.\build\ninja-release\replaydelta.exe bundle-pack --case build/e2e/plate_case/case.json --report build/e2e/plate_audit/genesis_report.json --policy-id policy.genesis.world.v1 --level LevelB --out build/e2e/bundle.json
.\build\ninja-release\replaydelta.exe bundle-signoff --bundle build/e2e/bundle.json --signer-kind human_engineer --signer-id eng_owner --decision Approved --note "Verified" --timestamp 2026-12-24T09:20:00Z
.\build\ninja-release\replaydelta.exe tracedesk-export --bundle build/e2e/bundle.json --case build/e2e/plate_case/case.json --report build/e2e/plate_audit/genesis_report.json --out-dir build/e2e/tracedesk_v02
.\build\ninja-release\replaydelta.exe bench --orders 2000 --warmup 200 --recoverable-orders 200 --out-dir build/e2e/bench
```

## 复核分离｜自验、独立复核与负责人决定

### 1. 开发与测试自验（2026-12-24）

- **双生成器编译与 CTest**：`Ninja` Release（57 步 `7.32s`）与 `VS2022` Release（`7.80s`）均以 0 自研警告完成全部目标编译；`ctest --output-on-failure` **14/14 套件全通过**（共 **43 个用例 / 971 条断言**）。
- **Phase 4 端到端实跑结果**：
  - `genesis-import` + `genesis-audit`（真实 Genesis `world_release.exe` 输出）：`genesis_plate_pivot_isolated` 退出码 `0`（`CleanComparable`，`LevelB`，仅 `pivot_x_mm` 变化，`initial_alpha_abs_error <= 0.01 rad/s^2`）；`genesis_plate_pivot_density_confounded` 退出码 `16`（`MultipleDeclaredVariablesChanged`）；`genesis_plate_solver_failed`（`computation_failed`）退出码 `12`（`IncompleteEvidence`）；
  - `bundle-advise` / `bundle-signoff` / `tracedesk-export` / `export-case`：验证 AI 假说隔离、非人类签署拒收（退出码 `2`）、已签包导出 `decisions/decision-1.json`、失效包降级（退出码 `17` 且 `ownerDecision=null`）、篡改包拒导（退出码 `18`）以及订单簿与 Genesis 独立包重跑；
  - `bench`（MSVC Release，24 核，`seed=20261224`，`2000` 内存单 / `200` WAL FULL 单）：纯内存路径 `reference_book(FIFO)` `3.43M ops/s`（`P50 200ns / P99 2.30us`）、`reference_book(ProRata)` `1.39M ops/s`（`2735 fills`）、`liquibook_v2(FIFO)` `1.76M ops/s`（`1344 fills` 与参考书一致）；可恢复 SQLite `3.50.4` WAL `FULL` 路径 `1654.66 ops/s`（`P50 612.50us / P99 950.80us`，`5/5` 幂等复用、`1/1` 冲突拦截、`integrity_check=ok`）。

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
- **Phase 3**：已完成两轮独立只读复核（`PASS`）、获负责人正式接受并推送至 `origin/main`（`5db469a` + `f70ae8c`）。
- **Phase 4 独立只读复核与负责人决定**：首轮独立复核（`tokless-reviewer`）检出 3 项阻塞缺陷与 4 项加固建议；全部修复并补齐专项回归单测（升至 43 用例 / 971 断言）后，经同一独立复核员完成二轮全量隔离构建与逐项对抗复验，结论 **`PASS`（0 阻塞缺陷、0 非阻塞残留、0 本机私密路径、0 断链）**；负责人已正式接受 Phase 4 交付并授权提交推送至 `origin/main`，指示继续推进 Phase 5（跨平台 POSIX 移植 + GitHub Actions 三平台 CI）。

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
- **跨仓库真实联调**：Phase 4 已在 ReplayDelta 侧无侵入接入真实 Genesis `world_release.exe` JSON 输出并导出符合 TraceDesk v0.2 契约的原子审查目录，未修改外部 Genesis / TraceDesk 仓库，也未运行跨仓桌面端端到端集成测试。
- **平台与输入边界**：压缩 MCAP（Zstd / LZ4 已显式禁用）、部分撤单（`Cancel qty_lots > 0` 拒收）、市价单 / 止损单，以及 Linux / macOS 工具链实际编译与运行（当前仅在 Windows x64 MSVC 完成实测）。

## 下一项可操作结果与停点

1. **推进 Phase 5（跨平台移植 + GitHub Actions 三平台 CI）**：补齐 `src/cli/process_runner.cpp` 与 `tests/test_helpers.hpp` 的 POSIX（Linux / macOS）跨平台实现、完善 CMake Linux/macOS 链接与 `CMakePresets.json` / `scripts/build.sh`、新增 `.github/workflows/ci.yml` 三平台自动化构建与测试矩阵。
2. **停点（Gate 6）**：完成 Phase 5 本地可验证编译器构建、全量测试与独立复核后，停在未提交/未推送状态等待负责人验收与推送授权（推送后可在 GitHub Actions 上核实三平台真实 CI 绿灯）。

<a id="update"></a>

## 如何更新本页

阶段或交接发生变化时替换上方快照，保留本节。用 `git log -- docs/CURRENT_HANDOFF.md` 回查历次记录。填写日期、受测提交或工作区差异、依赖和构建、复现入口、实测与推演、证据位置和摘要、未覆盖条件、下一项可操作结果与停止条件。区分开发自验、复核和负责人决定。交接文件自身的版本由 Git 提供。

**给新 Agent 的接手指令**

> 请接手 ReplayDelta。先读根目录 AGENTS.md，按顺序核对 Git、愿景、长期记忆、设计契约、实验记录和当前交接。说明现有探针能证明什么、哪些仍是设计、下一步能试什么及停点。保留未提交改动，只执行本轮授权工作，交接前维护相应记录。
