# ReplayDelta 当前交接｜`v0.5.0` 里程碑已发布，三平台 Release 5/5 全绿，Linux Clang ASan+UBSan 实跑通过

2026-12-24 · [接手约定](../AGENTS.md) · [愿景](PROJECT_VISION.md) · [设计契约](design.md) · [长期记忆](PROJECT_MEMORY.md) · [更新日志](../CHANGELOG.md) · [MIT 许可](../LICENSE) · [换机](PROJECT_MEMORY.md#move)

**`v0.5.0` 里程碑已按负责人授权完成收口并发布至 [GitHub Releases (`v0.5.0`)](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.5.0)**：附注标签 `v0.5.0`（tag 对象 `747c0551081711a6335ae2f4e72a0a0eaf21114a`）指向主线提交 [`b22aa66`](https://github.com/bliss-fox/ReplayDelta/commit/b22aa662a631f98dc7782772881cf5bfaa534047)，经 GitHub Actions `ReplayDelta Release`（Run [`51576485651`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51576485651)，**5/5 全绿，`3m42s`**）在 `windows-2022`、`ubuntu-latest` 与 `macos-15` 三平台全部跑通 **15/15 CTest + E2E 烟雾** 后自动打包并发布 `windows-x64.zip`、`linux-x64.tar.gz`、`macos-arm64.tar.gz` 与 `SHA256SUMS.txt`。同步新增根 [LICENSE](../LICENSE)（MIT，版权方 `bliss-fox`）、[CHANGELOG.md](../CHANGELOG.md)、[.github/workflows/release.yml](../.github/workflows/release.yml) 与 Linux Clang `ASan+UBSan` Debug CI 门禁（`CMakeLists.txt` `REPLAYDELTA_ENABLE_SANITIZERS` + `scripts/build.sh --sanitizers`）。全程零新增第三方依赖、零修改外部仓库，`experiments/` 树哈希始终保持 `b8bb0c7bd52ce7178407a791972c55c4c3d77548` 零改动。

**当前能做的事**　直接从 [v0.5.0 Release](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.5.0) 下载带 `cases/` 与 `SHA256SUMS.txt` 的三平台预编译包开箱复跑，或在 **Windows x64（MSVC 19.44 VS2022 & MSVC 19.52 VS2026 / Ninja）**、**Ubuntu 26.04 x64（GCC 15.2.0、Clang 21.1.8 与 Clang `ASan+UBSan` Debug）**、**macOS ARM64（`macos-15` / `macos-26` AppleClang）** 上核验全部 43 份锁定依赖，零自研警告编译 `replaydelta` 与 `replaydelta_tests`，运行 **15 组 `ctest` 套件（45 个用例 / 999 条断言）** 与 E2E 烟雾，覆盖完整 Phase 1–5 与 `v0.5.0` 发布闭环：
- Phase 1：`run` / `verify-repeat` / `compare` / `pipeline`（对照 `1`/`2A`/`2B-i`/`2B-ii`/`3`/`3B` 与 `CE-01..CE-07`）；
- Phase 2A：`recovery-demo`（静态 SQLite `3.50.4` WAL + `synchronous=FULL`、子进程 `_Exit(41)`/`_Exit(42)`、100 笔同价买单 + 卖 37 + 盘口推进后二次重试零增量 + `PayloadConflict` + 不中断对照 + 双路径性能分离）；
- Phase 2B：`chunk-diff`（完整命令边界块摘要定位先分歧后汇合首差）与 `reduce`（单源偏序 DAG 依赖保持缩减 vs 同预算公平谓词 `ddmin` 对照）；
- Phase 2C：独立合成 `cases/pro_rata_exploration/` 比例分配规则探索（手算基准、独立分规则验算拦截 `(2,2)` 均分、缺失舍入策略拒收与外部反馈隔离声明）；
- Phase 3A：`genesis-audit`（`ExactDecimal` 无溢出精确十进制比较与定点算术、四维因果键 `(session_id, run_id, revision, generation)` 离散三态分型、三级资质 `LevelA/B/C` 凭据强制核验、禁止隐式单位换算、`pinned_parameters` 与 `RunHeader` 固定条件核验 `FixedConditionViolated`、单侧缺指标 `IncompleteEvidence` 与“支点移动 vs 负载减轻”多变量混杂拦截 `MultipleDeclaredVariablesChanged` 退出码 `16`）；
- Phase 3B：`bundle-pack` / `bundle-verify`（TraceDesk 五元组与打包即固化 `bundle_core_sha256` 防篡改 `EvidenceBundle`、禁止打包高于源报告资质与构建 ID 冲突、6 项关键条件变更自动降级 `StaleInvalidatedForNewCondition` 退出码 `17`、未签/已签篡改拦截 `TamperedEvidence` 退出码 `18`，以及 AI 非权威假设与人类工程师签署严格分离且拒绝向篡改/失效包写入 `Approved`/`Rejected` 签署）；
- Phase 4A：`genesis-import`（只读摄取真实 Genesis `world_release.exe` JSON 输出并无损展开科学计数法，产出冻结 `rd.genesis.case.v1` + 轨迹供 `genesis-audit` 审计；附 3 组真实 `plate.json` 实跑样本：`genesis_plate_pivot_isolated` 退出码 `0`、`genesis_plate_pivot_density_confounded` 退出码 `16`、`genesis_plate_solver_failed` 退出码 `12`）；
- Phase 4B：`bundle-advise` / `bundle-signoff` / `tracedesk-export`（原子 `.part` → 重命名导出 TraceDesk v0.2 `plan.json`/`target.json`/`runs/`/`reviews/`/`decisions/` 与 `ReplayDelta/matcher.json`，篡改包拒导返回 `18`，失效包降级 `unverified` 且清除 `ownerDecision` 返回 `17`）与 `export-case`（支持订单簿与 Genesis 两种案例的自包含独立复现包 + `package_manifest.json` + `RERUN.md`）；
- Phase 4C：`bench`（严格分离纯内存撮合路径与可恢复 SQLite WAL `synchronous=FULL` 路径的性能基准套件，固定种子 `workload_sha256`、预热与 P50/P95/P99/Max 分位延迟，零异常中止放过）；
- Phase 4D：中英双语 [README.md](../README.md) 实装入口同步与 3 组新 CTest 套件接入；
- Phase 5：`process_runner` 与 `test_helpers` 补齐 POSIX（Linux `/proc/self/exe` + macOS `_NSGetExecutablePath` + `fork`/`execv`/`waitpid`）跨平台子进程层、`tracedesk_exporter.hpp` 显式补全 `<cstdint>`、`CMakeLists.txt` 增加 `Threads::Threads` + `${CMAKE_DL_LIBS}` 与 GCC/Clang `-Wno-unused-result` 隔离、`CMakePresets.json` 覆盖 Windows/Linux/macOS、新增 [scripts/build.sh](../scripts/build.sh) 与三平台 [.github/workflows/ci.yml](../.github/workflows/ci.yml)，并补充 `[phase5]` 跨平台路径/引号/嵌套子进程单测；
- `v0.5.0` 发布收口（`66ac6d9`、`b6838ec`、`b22aa66`）：新增 MIT [LICENSE](../LICENSE)、[CHANGELOG.md](../CHANGELOG.md)、[.github/workflows/release.yml](../.github/workflows/release.yml) 三平台自动打包与 `SHA256SUMS.txt` 发布流程；在 [CMakeLists.txt](../CMakeLists.txt) 与 [scripts/build.sh](../scripts/build.sh) 增加 `REPLAYDELTA_ENABLE_SANITIZERS` / `--sanitizers` 选项，并在 [ci.yml](../.github/workflows/ci.yml) 新增 `Ubuntu x64 (clang ASan+UBSan Debug)` 作业；固定 macOS CI/Release 运行器至 `macos-15` 兼顾排队稳定性与向下部署兼容性，并同步扩展 `[phase5]` 契约测试与 [README.md](../README.md)。

**尚未交付**　当前 Phase 1–5 与 `v0.5.0` 里程碑发布已全部收口。以下超出当前主线范围的工作尚未开工，另需负责人立项授权：外部 `TraceDesk` / `Genesis` 仓库跨仓实机联调与多步时序 `snapshots` 导入拓展、硬件掉电 `fsync` 撕裂 / 多写者并发压测，以及大样本长轨迹缩减收益实测。

## 受测基线、工作区与依赖构建

| 项目 | 当前状态与入口 | 说明 |
| --- | --- | --- |
| Git 基线与标签 | `main`（`v0.5.0` 实测代码提交 [`b22aa66`](https://github.com/bliss-fox/ReplayDelta/commit/b22aa662a631f98dc7782772881cf5bfaa534047)，紧随本交接同步提交）；附注标签 [`v0.5.0`](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.5.0)（tag 对象 `747c0551081711a6335ae2f4e72a0a0eaf21114a`） | 任务分支 `agy/v0.5.0-release-prep` 已快进合入 `main` 且按约定暂不擅删；`v0.5.0` GitHub Release（Run [`51576485651`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51576485651)）5/5 全绿发布，4 项资产均附 `SHA256SUMS.txt`。 |
| 只读实验树 | `HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548` | `experiments/` 零改动；[依赖清单](../experiments/dependencies.json) 与四组探针原件零改动，由 `ci.yml` 与 `release.yml` 双重守卫。 |
| 依赖锁定 | [lock.json](../third_party/lock.json) · [prepare_deps.py](../scripts/prepare_deps.py) | 锁定 43 份文件并校验 SHA-256（全程零新增第三方依赖，零重型中间件）。 |
| 构建、CI 与发布入口 | [build.ps1](../scripts/build.ps1) · [build.sh](../scripts/build.sh) · [CMakeLists.txt](../CMakeLists.txt) · [CMakePresets.json](../CMakePresets.json) · [ci.yml](../.github/workflows/ci.yml) · [release.yml](../.github/workflows/release.yml) | 五套真实编译器 + Linux Clang `ASan+UBSan` Debug 均实测通过 15/15 CTest；三平台 Release 打包已实跑发布。 |

```powershell
# 1. 离线核验 43 份锁定依赖（含 SQLite 3.50.4；亦可 --download）
python scripts/prepare_deps.py --local third_party/deps --out-dir build/deps

# 2. 在独立目录配置、编译并运行全部 15 组 CTest（Ninja Release，亦可换 -Generator VS2022；Linux/macOS 运行 bash scripts/build.sh --build --test）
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

- **`v0.5.0` 发布与 ASan+UBSan 实跑回执（2026-12-24 @ `b22aa66`）**：
  - **独立隔离本地实测**：在 `build/verify-v050/ninja-release` 完成 Ninja Release 全量编译与 **15/15 CTest `PASS`**（`6.66s`），执行 E2E 烟雾及 `replaydelta-v0.5.0-windows-x64.zip` 离线解包自运行验证（`UNPACKED_RUN_OK`）。
  - **Linux Clang `ASan+UBSan` Debug 实跑**：在 GitHub Actions Run [`51565331091`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51565331091)（@`66ac6d9`）与 Run [`51571410996`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51571410996)（@`b22aa66`）中，`Ubuntu x64 (clang ASan+UBSan Debug)` 启用 `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1` 与 `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`，**零内存错误、零未定义行为、零泄漏**一次通过 15/15 CTest 与 E2E 烟雾（`1m46s`）。注：Run `51571410996` 中其余 6/7 作业全绿，仅 `macOS` 作业当时因 GitHub 托管 ARM64 池排队 15 分钟超时被平台取消（`steps: []`）。
  - **`v0.5.0` 三平台 GitHub Release 实跑（Run [`51576485651`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51576485651) @ `v0.5.0` / `b22aa66`，5/5 全绿，`3m42s`）**：
    - `Verify Tag, Version & Hygiene`：`PASS`（校验 `HEAD:experiments`、tag=`v0.5.0` 匹配 `CMakeLists.txt`、`main` 祖先关系、`LICENSE` 与 `CHANGELOG.md`）；
    - `Build & Package (windows-x64)` / `(linux-x64)` / `(macos-arm64 @ macos-15)`：全部 `PASS`（每平台均实跑 15/15 CTest + E2E 烟雾后打包）；
    - `Generate Checksums & Publish GitHub Release`：`PASS`，已正式发布 [ReplayDelta v0.5.0](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.5.0)（`isDraft=false`、`publishedAt=2026-12-24T11:38:09Z`）：
      - `replaydelta-v0.5.0-linux-x64.tar.gz`（`2,132,341 B`）：`a27f29fbc37bd8510933249aceebcba011539690ac30fc286133d605065b03fe`
      - `replaydelta-v0.5.0-macos-arm64.tar.gz`（`1,455,420 B`）：`5fceeb3b6be22469ad3e94d848f87ef083378cea23934e9b8ed035213515f0f0`
      - `replaydelta-v0.5.0-windows-x64.zip`（`1,384,159 B`）：`d96fa2c000c7dbea0106f416a7fe62de606b917e8fcd3688a98e2978ab995a7a`
      - `SHA256SUMS.txt`（`307 B`）：`d157d2db4248a100dbd806129392fcf55867d854a63b3add766854b70c437ecb`
- **双生成器编译与 CTest**（Phase 5 基线）：`Ninja` Release（58 步 `7.39s`）与 `VS2022` Release（`8.15s`）均以 0 自研警告完成全部目标编译；`ctest --output-on-failure` **15/15 套件全通过**（共 **45 个用例 / 992 条断言**）。
- **Phase 5 本地实测与真实三平台 GitHub Actions CI 实跑（Run [`51492292163`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51492292163) @ `c6915bb`）**：
  - 首轮 CI（Run `51489946647` @ `27565ed`）实测暴露两处真问题：① GCC/Clang/AppleClang 均报 `src/core/src/model/json_codecs.cpp:48` 未用辅助函数 `require_bool`（`-Werror=unused-function`）；② `windows-latest` 已升级为 `windows-2025-vs2026`（仅含 VS 2026，不含 VS 17 2022）。在 `c6915bb` 定向删除死函数并将 `VS2022` 固定到 `windows-2022` 后，第二轮 CI **6/6 全绿**：
    - `Hygiene & Experiments Immutability`（`ubuntu-26.04`）：`PASS`（`4s`，全树 `git diff --check` + `HEAD:experiments` 守卫 + JSON 校验）；
    - `Ubuntu x64 (clang)`（`ubuntu-26.04`，**Clang 21.1.8**，`-Wall -Wextra -Werror`）：**15/15 CTest `PASS`**（`1.14s`）+ E2E Smoke `PASS`（总计 `1m20s`）；
    - `Ubuntu x64 (gcc)`（`ubuntu-26.04`，**GNU GCC 15.2.0**，`-Wall -Wextra -Werror`）：**15/15 CTest `PASS`**（`1.43s`）+ E2E Smoke `PASS`（总计 `2m19s`）；
    - `macOS AppleClang (Ninja Release)`（`macos-26-arm64`，**AppleClang 21.0.0**，`-Wall -Wextra -Werror`）：**15/15 CTest `PASS`**（`5.46s`）+ E2E Smoke `PASS`（总计 `1m53s`）；
    - `Windows x64 MSVC (Ninja / windows-latest)`（`windows-2025-vs2026`，**MSVC 19.52.37032.0**，`/W4 /WX`）：**15/15 CTest `PASS`**（`12.49s`）+ E2E Smoke `PASS`（总计 `3m15s`）；
    - `Windows x64 MSVC (VS2022 / windows-2022)`（`windows-2022`，**MSVC 19.44.35230.0**，`/W4 /WX`）：**15/15 CTest `PASS`**（`11.49s`）+ E2E Smoke `PASS`（总计 `5m32s`）。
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
- **Phase 4**：已完成两轮独立只读复核（`PASS`）、获负责人正式接受并推送至 `origin/main`（`73cd2e1` + `300f5ba`）。
- **Phase 5 独立只读复核与负责人决定**：经独立跨平台复核员（`tokless-reviewer`）完成全仓 76 文件静态审计、POSIX 分支逐行审查及隔离构建实跑（15/15 CTest），结论 **`PASS_WITH_NON_BLOCKING_NOTES`（0 阻塞缺陷）**，6 项非阻塞建议已落地复测；**负责人已正式接受 Phase 5 交付并授权提交、推送主线与实跑 CI 闭环修复**；推送后按授权完成 `c6915bb` 定向修复并在 GitHub Actions Run [`51492292163`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51492292163) 上取得 **6/6 三平台全绿实证**。
- **`v0.5.0` 发布准备独立复核与负责人决定**：负责人明确选定 MIT 协议（`bliss-fox`）、`release.yml` + `CHANGELOG.md` + Linux Clang `ASan+UBSan` CI，并一次性授权验证通过后合入推送 `origin/main` 与打 `v0.5.0` 标签发布 GitHub Release。经独立只读复核员（`tokless-reviewer`）两轮审查（首轮检出 2 项阻塞与 4 项建议并全部修复，复审结论 **`PASS`**），随后按授权完成 `66ac6d9`、`b6838ec`、`b22aa66` 推送与 `v0.5.0` 正式发布。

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
- **平台与输入边界**：压缩 MCAP（Zstd / LZ4 已显式禁用）、部分撤单（`Cancel qty_lots > 0` 拒收）、市价单 / 止损单；跨平台实跑已覆盖 Windows x64（VS2022 & VS2026）、Linux x64（GCC 15 & Clang 21）与 macOS ARM64（AppleClang 21），未覆盖 Linux ARM64 或 Windows ARM64 原生运行器。

## 下一项可操作结果与停点

1. **当前阶段已完整收口**：Phase 1–5 代码、测试、文档、Linux Clang `ASan+UBSan` 实跑及 `v0.5.0` 三平台 GitHub Release（含 `SHA256SUMS.txt`）均已完成；无未决阻塞，无未提交改动（本地任务分支 `agy/v0.5.0-release-prep` 保留待另行授权清理）。
2. **后续可选方向（均需负责人另行立项与授权）**：
   - **跨项目实战与净收益检验（推荐）**：用真实 `TraceDesk` 桌面端导入 `tracedesk-export` 目录跑完一轮人审与条件失效闭环；拓展 `genesis-import` 支持多步时序 `snapshots`（如多速率控制时序回归）与 `LevelC` 恢复点续跑；
   - **按真实瓶颈立项深化**：硬件掉电 `fsync` 撕裂 / 多写者并发压测、千级～万级长轨迹 DAG vs `ddmin` 缩减基准，或压缩 MCAP / 更多订单类型支持。

<a id="update"></a>

## 如何更新本页

阶段或交接发生变化时替换上方快照，保留本节。用 `git log -- docs/CURRENT_HANDOFF.md` 回查历次记录。填写日期、受测提交或工作区差异、依赖和构建、复现入口、实测与推演、证据位置和摘要、未覆盖条件、下一项可操作结果与停止条件。区分开发自验、复核和负责人决定。交接文件自身的版本由 Git 提供。

**给新 Agent 的接手指令**

> 请接手 ReplayDelta。先读根目录 AGENTS.md，按顺序核对 Git、愿景、长期记忆、设计契约、实验记录和当前交接。说明现有探针能证明什么、哪些仍是设计、下一步能试什么及停点。保留未提交改动，只执行本轮授权工作，交接前维护相应记录。
