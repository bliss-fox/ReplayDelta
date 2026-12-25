# ReplayDelta 当前交接｜`v0.6.1` 深度审计 26 项全量加固已合入主线并正式发布三平台 Release

2026-12-25 · [接手约定](../AGENTS.md) · [愿景](PROJECT_VISION.md) · [设计契约](design.md) · [长期记忆](PROJECT_MEMORY.md) · [更新日志](../CHANGELOG.md) · [MIT 许可](../LICENSE) · [换机](PROJECT_MEMORY.md#move)

**主线与已发布里程碑**：
- **`v0.6.1`（当前最新正式发行版）**：附注标签 `v0.6.1`（tag 对象 `1ffd55d09263d67a9ca0b0054bcc61d1f6f61f6c`）指向主线提交 [`b41a049`](https://github.com/bliss-fox/ReplayDelta/commit/b41a049be5ca7e7fd5c71f5b5d149b0749d2413b)，三平台自动打包发布工作流 Run [`51719110664`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51719110664) **5/5 全绿**，[ReplayDelta v0.6.1](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.6.1) 已正式对外发布（Windows x64 / Linux x64 / macOS ARM64 全部实跑 18/18 CTest + E2E 后打包，4 项资产与 `SHA256SUMS.txt` 校验和逐一核验一致）。合入提交 [`eadf7cc`](https://github.com/bliss-fox/ReplayDelta/commit/eadf7cc036c7ea3bad60e77fedbb805a1c9053eb) 的主线三平台 CI Run [`51717373016`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51717373016) 取得 **7/7 全绿**（含 Linux GCC 15、Linux Clang 21、Linux Clang `ASan+UBSan` Debug、Windows Ninja/VS2022、macOS ARM64 `macos-15` 与 Hygiene 守卫）。
- **历史里程碑与只读基线**：历史 [`v0.6.0`](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.6.0)（tag `f4361e22` @ `5f6d842`，Release Run `51610174777` 5/5 全绿）与 [`v0.5.0`](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.5.0)（@ `b22aa66`，Release Run `51576485651` 5/5 全绿）保持不变；全程零新增第三方依赖（仍为 43 份 SHA-256 锁定文件）、零修改外部仓库（`Genesis` / `TraceDesk`），`HEAD:experiments` 严格保持 `b8bb0c7bd52ce7178407a791972c55c4c3d77548` 零改动；已合入本地分支 `agy/phase6-genesis-tracedesk-interop` / `agy/v0.6.1-audit-hardening` 与临时构建目录 `build/phase6/` / `build/v061/` 已按负责人授权核查无独有提交与原件后清理。

**本轮 `v0.6.1` 深度审计加固要点（`P0` + `P1` + `P2` 全量落地）**：
- **核心与 UTF-8 路径/证据链绑定（`P0-1`、`P0-2`、`P0-3`、`P1-6`、`P1-7`、`P2-2`、`P2-3`）**：将 C++20 `std::u8string` 的 `PathFromUtf8`/`PathToUtf8`/`PathFilenameUtf8` 与 `DetectCompilerVersion` 提升至 `replaydelta_core` 并消除跨层窄字符串路径构造，`main()` 增加顶层异常兜底返回 `2`；`compare` 与 `VerdictEngine::Evaluate` 双向强制校验 `case_id`/`input_sha256` 匹配 `CaseManifest`（防跨案嫁接，库调用层 fail-closed `UNK-ID-001`）；`execution_stream` 拒收重复 `RunHeader` / 重复 `CommandEndMarker` / `EndOfRun` 后置记录；`TraceAligner` 强制校验 `marker.emitted_event_count == actual_ev_count` 与零输出标志一致；`chunk_digest` 对齐 `TraceAligner` 的 `detail` 排除语义、纳入全部 chunk 内 `StateSample` 与完整性标志并改用稀疏真实 `observed_positions` 遍历（含 `UINT64_MAX` 安全不卡死）。
- **订单簿不变量、快照与 SQLite WAL 恢复（`P0-8`、`P0-9`、`P1-8`、`P1-11`、`P2-1`、`P2-5`）**：新增 `checked_add_i64` 与可移植 128 位 Pro-Rata 整除取模、`Completed NewLimit` 非正/超限数量拒收、FIFO 交叉盘口漏撮合检测、`Trade.subject_order_id == cmd.order_id` 与已关闭订单零量 `Cancel` 拦截、`StateSample` 拒收 `UINT64_MAX > INT64_MAX` 回绕、非 MCAP 路径干净 `Rejected` 重号订单消除假阳性；`ReferenceBookAdapter::RestoreFullSnapshot` 校验边界、队列去重与双向映射；`JournalStore` 全面校验 `sqlite3_bind_*`/`size_t <= INT_MAX`/`seq` 边界；`RecoveryCoordinator` 移除死缓存与冗余全表扫描、拦截 `Aborted` 命令回滚并置停流围栏、回放校验事件与 `checkpoint_seq == last_checkpoint_seq`、导出 `repeatability_status` 默认 `NotChecked`、`steady_now_ns()` 改为 `steady_clock`。
- **Genesis 时序/世界导入与控制时序（`P0-4`、`P0-5`、`P0-6`、`P0-7`、`P1-1`、`P1-2`、`P1-5`、`P1-6`、`P2-3`、`P2-4`）**：`ControlTimingAuditor` 彻底堵死 3 处功/能残差绕过（双侧缺失报 `IncompleteEvidence` 与 `NOT_OBSERVED`，单侧缺失仍核算有数据侧，能量预算/目标/窗口不一致报 `16`），补齐 `LevelB`/`LevelC` 凭据与正步长/扫描周期检查、严格非负整数解析、文件中间坏行拒收与全局无冲突 `<= 48` 字符 TraceDesk ID 分配；`GenesisTraceAuditor` 在零变量回归（`expected_varied_parameter` 为空）中对 Baseline/Candidate 对称强制 `PhysicsToleranceExceeded`（单变量设计改进案例仍忠实记录 `baseline_within_tolerance`）、拒收同步重复指标覆盖与跨样本容差松弛、新增固定参数多步偏离终判 `TrajectoryDiverged`（退出码 `10`）；`GenesisWorldImporter` 默认拒绝在 `t=0` `world_release.json` 上签发正式 `LevelC`（仅显式 `--allow-synthetic-checkpoint-slice` 允许演示并写 `"synthetic_checkpoint_slice": true` 禁打正式包）、补齐 3D 快照字段（`com_z_m`/`velocity_z_m_s`/`rotation_x`/`rotation_y`/`omega_body_*`）、将 `JsonNumberToFixedDecimal` 与 `declared_parameters` 统一升级为有界任意标度 `DecimalNormalize`（支持 `1e20` 与真实 Chrono 3D 极小指数 `-1.977e-41`，上限 `exp_mag <= 350`、BigDecimal `<= 1024` 位）。
- **TraceDesk 证据包、导出器、CLI 与供应链（`P0-2`、`P0-3`、`P1-3`、`P1-4`、`P1-9`、`P1-10`、`P2-1`、`P2-6`）**：`EvidenceBundleManager` 强制跨文件 `case_sha256`/`input_sha256` 一致、强制 `case`/`report_json` 定位器、拒绝将合成切片打包为正式 `LevelC`、支持同二进制双引擎复合构建 ID、显式标注 `integrity_model = "keyless_sha256_content_addressing"` 与 `signoff_record_sha256`、`bundle-signoff` 透传契约退出码 `18`/`17`；`TraceDeskExporter` 校验非空与 `runs[].id` 去重、失效/非时序导出不残留 `"closed": true` 的 `Genesis/runs.json` 并登记 `RERUN.md`；CLI 修复 8 处忽略错误码的写盘/恢复调用、`run --engine` 拦截 `liquibook_v2` + `pro_rata` 不兼容、`reduce` 核验 `input_sha256`/`read_order`/`fault_profile`、`chunk-diff` 读错退出 `12`、`genesis-pipeline` 禁止对非 `CleanComparable` 案例签 `Approved`（除非显式 `--allow-nonclean-signoff`）；移除重复 `replaydelta.all` CTest 并新增 `replaydelta.v061` 套件（保持 18 组不重复套件）；`ci.yml` 与 `release.yml` 全部 14 处 Actions 引用固定至已核实 40 位 Commit SHA 并新增 Phase 6 `genesis-pipeline` + `timing-audit` 烟雾；补全 `docs/design.md` 全阶段退出码表与威胁模型声明。

**当前能做的事**　可直接下载 [v0.6.1 Release](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.6.1) 预编译三平台包（Windows x64 / Linux x64 / macOS ARM64），或在 `main` 上离线编译运行 **18 组不重复 `ctest` 套件（58 个用例 / 1388 条断言）** 与全套 Phase 1–6 命令（包含新增 `replaydelta.v061` 审计加固回归套件）：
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
- `v0.5.0` 发布收口（`66ac6d9`、`b6838ec`、`b22aa66`、`adfeca2`）：新增 MIT [LICENSE](../LICENSE)、[CHANGELOG.md](../CHANGELOG.md)、[.github/workflows/release.yml](../.github/workflows/release.yml) 三平台自动打包与 `SHA256SUMS.txt` 发布流程；在 [CMakeLists.txt](../CMakeLists.txt) 与 [scripts/build.sh](../scripts/build.sh) 增加 `REPLAYDELTA_ENABLE_SANITIZERS` / `--sanitizers` 选项，并在 [ci.yml](../.github/workflows/ci.yml) 新增 `Ubuntu x64 (clang ASan+UBSan Debug)` 作业；固定 macOS CI/Release 运行器至 `macos-15`，在 `adfeca2` 取得 **7/7 全绿 CI**（Run `51577356995`）与 `v0.5.0` **5/5 全绿 Release**（Run `51576485651`）；
- **Phase 6 & `v0.6.0`（`010e940`、`84bfbdd`、`5f6d842`，已发布 [v0.6.0 Release](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.6.0)）**：
  - **6A**：[exact_decimal.cpp](../src/adapters/genesis/src/exact_decimal.cpp) 新增无溢出任意标度十进制运算（`DecimalNormalize`/`Compare`/`Add`/`Subtract`/`AbsDiff`）；`genesis-import` 支持 `--include-snapshots`（摄取真实 81 帧 Chrono 时序 `snapshots` 且绝不编造容差）与带显式凭据的 `--level LevelC --checkpoint-ref <id> --checkpoint-time-us <T>`；[genesis_trace_auditor.cpp](../src/adapters/genesis/src/genesis_trace_auditor.cpp) 实现全样本容差检查（拦截混排无时间戳/中途违例）、步边界分块摘要、首个物理偏离步定位（真实 `plate.json` 精准定位于 `time_us=250 us`）及 `LevelC` 边界/后缀一致性验证；
  - **6B**：新增 [control_timing_auditor.cpp](../src/adapters/genesis/src/control_timing_auditor.cpp) 与 `timing-audit` 子命令及 5 组冷冻案例（[cases/phase6_timing/](../cases/phase6_timing/)），完整实现 `control-timing.md` 与 `TraceDesk/examples/timing.md` 全部独立不掩盖判据：提前生效（`step=16` vs `17`）即使终态相同且能量残差达标仍报 `TimingViolated`（退出码 `14`）、时序合规但功/能残差 $r_E$ 超预算报 `EnergyBalanceViolated`（退出码 `14`）、缺生效观测 `step=null` 或丢命令报 `IncompleteEvidence`（退出码 `12`）、输入重排暂停跨版本归因（退出码 `11`）同时保留单侧时序违例、`command` vs `command+step` 匹配键敏感性对照，以及 `<= 2^53-1` 安全步号上限防溢出；
  - **6C**：[tracedesk_exporter.cpp](../src/protocols/tracedesk/src/tracedesk_exporter.cpp) 补齐 `TraceDesk/client/src/core/domain.ts:decode()` 原生可解码的 `Genesis/runs.json`（含前置 JS 安全整数校验防半写、多命令与同 `run_id` 无冲突消歧）及 `export-case` 对 `rd.timing.case.v1` 支持；[phase6_commands.cpp](../src/cli/phase6_commands.cpp) 新增一键编排 `genesis-pipeline`（串联 `import → audit → bundle-pack → advise/signoff → tracedesk-export → export-case` 且零掩盖透传真实退出码）。

**尚未交付**　跨外部仓库源码改动（修改 `TraceDesk` / `Genesis` 仓本身）、硬件掉电 `fsync` 撕裂 / 多写者并发压测及千级长轨迹缩减基准仍在范围之外，另需独立授权。

## 受测基线、工作区与依赖构建

| 项目 | 当前状态与入口 | 说明 |
| --- | --- | --- |
| 主线与已发标签 | 标签 [`v0.6.1`](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.6.1)（tag 对象 `1ffd55d0`）@ [`b41a049`](https://github.com/bliss-fox/ReplayDelta/commit/b41a049be5ca7e7fd5c71f5b5d149b0749d2413b)（Release Run [`51719110664`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51719110664) 5/5 全绿）；本交接回执紧随其后落于 `main`（不移动 `v0.6.1` 标签） | 历史 [`v0.6.0`](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.6.0) @ `5f6d842` 与 [`v0.5.0`](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.5.0) @ `b22aa66` 保留；旧分支 `agy/phase6-genesis-tracedesk-interop` / `agy/v0.6.1-audit-hardening` 与 `build/phase6/` / `build/v061/` 已按授权清理。 |
| 只读实验树 | `HEAD:experiments` = `b8bb0c7bd52ce7178407a791972c55c4c3d77548` | `experiments/` 零改动；[依赖清单](../experiments/dependencies.json) 与四组探针原件零改动，由 `ci.yml` 与 `release.yml` 双重守卫。 |
| 依赖锁定 | [lock.json](../third_party/lock.json) · [prepare_deps.py](../scripts/prepare_deps.py) | 锁定 43 份文件并校验 SHA-256（全程零新增第三方依赖，零重型中间件）。 |
| 构建、CI 与发布入口 | [build.ps1](../scripts/build.ps1) · [build.sh](../scripts/build.sh) · [CMakeLists.txt](../CMakeLists.txt) · [CMakePresets.json](../CMakePresets.json) · [ci.yml](../.github/workflows/ci.yml) · [release.yml](../.github/workflows/release.yml) | 已在 Windows x64（MSVC VS2022/VS2026）、Linux x64（GCC 15 / Clang 21 / Clang `ASan+UBSan` Debug）与 macOS ARM64（`macos-15` AppleClang）全部实跑 18/18 CTest + E2E 通过。 |

```powershell
# 1. 离线核验 43 份锁定依赖（含 SQLite 3.50.4；亦可 --download）
python scripts/prepare_deps.py --local third_party/deps --out-dir build/deps

# 2. 在独立目录配置、编译并运行全部 18 组 CTest（Ninja Release，亦可换 -Generator VS2022；Linux/macOS 运行 bash scripts/build.sh --build --test）
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Generator Ninja -DepsDir build/deps -BuildDir build/ninja-release -Build -Test

# 3. 端到端实跑 Phase 4 / Phase 6 新入口（多步时序一键编排 + 控制时序独立审计 + 性能分离基准）
.\build\ninja-release\replaydelta.exe genesis-pipeline --world cases/phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json --baseline-rev 1 --candidate-rev 2 --expected-varied pivot_x_mm --include-snapshots --policy-id policy.genesis.world.v1 --level LevelB --export-case --out-dir build/e2e/plate_pipeline
.\build\ninja-release\replaydelta.exe timing-audit --case cases/phase6_timing/timing_early_step16_energy_ok/case.json --out-dir build/e2e/timing_early16
.\build\ninja-release\replaydelta.exe bench --orders 2000 --warmup 200 --recoverable-orders 200 --out-dir build/e2e/bench
```

## 复核分离｜自验、独立复核与负责人决定

### 1. 开发与测试自验（2026-12-25 `v0.6.1` 三平台 CI & Release + 历史基线）

- **`v0.6.1` 三平台 CI、ASan+UBSan 与 GitHub Release 实跑回执（2026-12-25 @ `eadf7cc` / `b41a049` / `v0.6.1`）**：
  - **主线三平台 CI（Run [`51717373016`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51717373016) @ `eadf7cc`，7/7 全绿）**：
    - `Hygiene & Experiments Immutability`：`PASS`（`4s`，全树 `git diff --check` + `HEAD:experiments` 守卫）；
    - `Ubuntu x64 (gcc)`（GCC 15，`-Wall -Wextra -Werror`）：`PASS`（`2m25s`，18/18 CTest + Phase 6 E2E 烟雾）；
    - `Ubuntu x64 (clang)`（Clang 21，`-Wall -Wextra -Werror`）：`PASS`（`2m11s`，18/18 CTest + Phase 6 E2E 烟雾）；
    - `Ubuntu x64 (clang ASan+UBSan Debug)`：`PASS`（`2m21s`，18/18 CTest + E2E 零内存错误、零 UB、零泄漏）；
    - `macOS AppleClang (macos-15 / Ninja Release)`：`PASS`（`1m37s`，18/18 CTest + Phase 6 E2E 烟雾）；
    - `Windows x64 MSVC (VS2022 / windows-2022)`：`PASS`（`5m54s`，`/W4 /WX` 零警告，18/18 CTest + E2E）；
    - `Windows x64 MSVC (Ninja / windows-latest)`：`PASS`（`3m9s`，首轮因 `raw.githubusercontent.com` 瞬态 `HTTP 503: Backend.max_conn reached` 失败，重跑失败作业一次通过，18/18 CTest + E2E）。
  - **`v0.6.1` 三平台 GitHub Release 实跑（Run [`51719110664`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51719110664) @ `v0.6.1` / `b41a049`，5/5 全绿）**：
    - `Verify Tag, Version & Hygiene`：`PASS`（`5s`）；
    - `Build & Package (linux-x64)`：`PASS`（`2m15s`，18/18 CTest + E2E）；
    - `Build & Package (macos-arm64 @ macos-15)`：`PASS`（`1m39s`，18/18 CTest + E2E）；
    - `Build & Package (windows-x64)`：`PASS`（`3m56s`，18/18 CTest + E2E）；
    - `Generate Checksums & Publish GitHub Release`：`PASS`（`13s`），正式发布 [ReplayDelta v0.6.1](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.6.1)（`isDraft=false`、`isPrerelease=false`、`publishedAt=2026-12-25T03:48:33Z`）：
      - `replaydelta-v0.6.1-linux-x64.tar.gz`（`2,367,715 B`）：`18f54e641612c728c6a1323805ef01e854f7d4fc892ce1da1a250b4e80b31727`
      - `replaydelta-v0.6.1-macos-arm64.tar.gz`（`1,598,634 B`）：`58fba52552b5a1bd494bdd7a64bf28d399a516813a567d390192686016b03936`
      - `replaydelta-v0.6.1-windows-x64.zip`（`1,517,083 B`）：`44dccd4557ee731abce16a36ee34d88fd0531722db0aef04da242010058f0c53`
      - `SHA256SUMS.txt`（`307 B`）：`64bbd1c46252c5132879aab8145a9fe331c70c54334dbe9e84b66a2ee0f960e9`
- **`v0.6.1` 本地双生成器隔离自验与真实 `TraceDesk` 客户端解码验证（2026-12-25 @ `2114413` / `b41a049`）**：
  - **依赖离线核验**：`python scripts/prepare_deps.py --local third_party/deps --out-dir build/v061/deps` 校验 43/43 份 SHA-256 锁定依赖通过。
  - **Ninja Release（`build/v061/ninja-release`，MSVC 19.44 `/W4 /WX` 零自研警告）**：**18/18 CTest 套件全绿**（`1.34s` 并行，`replaydelta_tests.exe --reporter compact` 实跑 **58 个用例 / 1388 条断言全部通过**，含新增 `[v061]` 套件）。
  - **VS2022 Release（`build/v061/vs2022-release`，MSBuild 17.14 / MSVC 19.44 `/W4 /WX` 零自研警告）**：**18/18 CTest 套件全绿**（`1.42s` 并行，`replaydelta_tests.exe --reporter compact` **58 个用例 / 1388 条断言全部通过**）。
  - **真实 `TraceDesk/client/dist/core/domain.js` 跨仓只读实测与 E2E 烟雾**：
    - 48 字符同前缀多命令提前生效（`r*46 + "b1"` / `r*46 + "c2"`，`step=16` vs `17`）：`timing-audit` 退出 `14` → `bundle-pack` → `tracedesk-export` → `domain.decode()` 与 `domain.evaluate()` 实测 `DECODE=OK`、`4/4` 唯一 ID（`maxLen=48`）、`collisions=[]`、`timing="violation"`、`deltas=[{"steps":-1}]`；
    - `run`（双命令）vs `run_1`（双命令/单命令）命名空间冲突探针：`DECODE=OK`、`unique=4/4` 与 `unique=3/3`（自动后缀哈希 `run_1_6975b737`）、`collisions=[]`；
    - CI 新增 Phase 6 精确烟雾命令 `genesis-pipeline --include-snapshots`（真实 81 帧 `plate.json`）退出 `0`、`timing-audit`（`timing_early_step16_energy_ok`）退出 `14`。
  - **卫生与供应链守卫**：`git diff --check` 零错误、全仓零 CRLF 文本文件、`HEAD:experiments == b8bb0c7bd52ce7178407a791972c55c4c3d77548`、24 份 JSON 夹具全部合法、`src/` 零残留 Windows 窄路径 `.string()` 报错串、`ci.yml`（7/7）与 `release.yml`（7/7）全部 Actions 均已固定至已核实 40 位 Commit SHA。
- **`v0.6.0` 三平台 CI、ASan+UBSan 与 GitHub Release 实跑回执（2026-12-24 @ `5f6d842` / `v0.6.0`）**：
  - **主线 CI（Run [`51607605280`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51607605280) @ `5f6d842`，6/7 通过，1 项 macOS 排队取消）**：
    - `Hygiene & Experiments Immutability`：`PASS`（`6s`，全树 `git diff --check` + `HEAD:experiments` 守卫）；
    - `Ubuntu x64 (gcc)`（GCC 15）：`PASS`（`1m55s`，18/18 CTest + E2E）；
    - `Ubuntu x64 (clang)`（Clang 21）：`PASS`（`2m00s`，18/18 CTest + E2E）；
    - `Ubuntu x64 (clang ASan+UBSan Debug)`：`PASS`（`2m18s`，18/18 CTest + E2E 零内存错误、零 UB、零泄漏）；
    - `Windows x64 MSVC (Ninja / windows-latest)`：`PASS`（`2m53s`，18/18 CTest + E2E）；
    - `Windows x64 MSVC (VS2022 / windows-2022)`：`PASS`（`3m50s`，18/18 CTest + E2E）；
    - `macOS AppleClang (macos-15 / Ninja Release)`：`cancelled`（托管池排队 15 分钟平台超时、`steps: []`，非代码错误；同提交 `5f6d842` 的 `macos-15` 全量编译与 18/18 CTest + E2E 已于下述 Release Run `51610174777` 实跑通过）。
  - **`v0.6.0` 三平台 GitHub Release 实跑（Run [`51610174777`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51610174777) @ `v0.6.0` / `5f6d842`，5/5 全绿）**：
    - `Verify Tag, Version & Hygiene`：`PASS`（`6s`）；
    - `Build & Package (windows-x64)`：`PASS`（`3m54s`，18/18 CTest + E2E）；
    - `Build & Package (linux-x64)`：`PASS`（`2m36s`，18/18 CTest + E2E）；
    - `Build & Package (macos-arm64 @ macos-15)`：`PASS`（执行 `1m49s`，18/18 CTest + E2E）；
    - `Generate Checksums & Publish GitHub Release`：`PASS`（`12s`），正式发布 [ReplayDelta v0.6.0](https://github.com/bliss-fox/ReplayDelta/releases/tag/v0.6.0)（`isDraft=false`、`publishedAt=2026-12-24T15:13:15Z`）：
      - `replaydelta-v0.6.0-linux-x64.tar.gz`（`2,305,168 B`）：`a9fe59417658faa2a09470baf7953f116c77baa1117d41e44282ad58b5ae3c85`
      - `replaydelta-v0.6.0-macos-arm64.tar.gz`（`1,561,731 B`）：`2083d3d41dccf8c0a71cb9348cf5b67b564c79bda7bfb0cb7fed345b5306f4ec`
      - `replaydelta-v0.6.0-windows-x64.zip`（`1,485,905 B`）：`d24d24a3fb3814578cb4f5711d5d86193c4c38392aa45c9b843e60a48751e62b`
      - `SHA256SUMS.txt`（`307 B`）：`dc5bc90e4ba4e94b2bd20bd800edb5604e4cdbeb6c92bc1a3ccb83759aae5657`
- **Phase 6 本地隔离自验与真实 `TraceDesk` 客户端解码验证（2026-12-24 @ `010e940` / `5f6d842`）**：
  - 在 `build/phase6/ninja-release` 完成 MSVC 19.44 Ninja Release 63 步零警告编译，运行 **18/18 CTest 套件（52 个用例 / 1250 条断言）全部 `PASS`**（`10.06s`）。
  - 实跑 `timing-audit` + `bundle-pack` + `tracedesk-export` 产出 `Genesis/runs.json` 与 `ReplayDelta/matcher.json`，经 Node.js 与真实 `TraceDesk/client/dist/core/domain.js` 实测解码通过（`clean` -> `decode=OK timing=supported collisions=[]`，`early16` -> `decode=OK timing=violation collisions=[]`，多命令 `rb_1,rb_2` -> `collisions=[]`）。
  - 实跑 `genesis-pipeline --include-snapshots --export-case` 处理真实 81 帧 `plate.json`，一次完成导入、多步对齐（定位首个物理偏离步 `time_us=250 us`）、打包、人工签署、TraceDesk v0.2 导出与独立案例打包；混杂案例透传退出码 `16` 且导出 `status="unverified"`。
- **`v0.5.0` 发布与 ASan+UBSan 实跑回执（2026-12-24 @ `b22aa66` / `adfeca2`）**：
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
- **`v0.5.0` 发布准备独立复核与负责人决定**：负责人明确选定 MIT 协议（`bliss-fox`）、`release.yml` + `CHANGELOG.md` + Linux Clang `ASan+UBSan` CI，并一次性授权验证通过后合入推送 `origin/main` 与打 `v0.5.0` 标签发布 GitHub Release。经独立只读复核员（`tokless-reviewer`）两轮审查（首轮检出 2 项阻塞与 4 项建议并全部修复，复审结论 **`PASS`**），随后按授权完成 `66ac6d9`、`b6838ec`、`b22aa66`、`adfeca2` 推送、7/7 全绿 CI（Run `51577356995`）与 `v0.5.0` 正式发布。
- **Phase 6（梯队 B）独立只读复核与负责人决定**：负责人先授权清理 `v0.5.0` 旧分支并转入梯队 B；经独立只读复核员（`tokless-reviewer`）两轮对抗复核（首轮实跑暴露 5 项阻塞缺陷 B1–B5 与 2 项中级缺陷 M1–M2，全部修复并补充永久回归用例后，第二轮 14 项实测对抗探针 + 真实 `TraceDesk/client/dist/core/domain.js` + 18/18 CTest 复核结论 **`PASS_WITH_NON_BLOCKING_NOTES`**，且其中 2 项跨架构/去重非阻塞建议亦已落地复测）。**负责人已正式接受 Phase 6 交付并一次性授权升版 `0.6.0`、同步文档、快进合入 `main`、推送远端并打 `v0.6.0` 标签发布三平台 GitHub Release**；上述全部步骤及 Release Run `51610174777`（5/5 全绿）均已完成并回读核实。
- **`v0.6.1` 深度审计加固（`agy/v0.6.1-audit-hardening`）独立复核与负责人决定**：
  - **独立只读复核（`tokless-reviewer`，两轮对抗复核）**：
    - **首轮（@ `10f9573`，结论 `BLOCKED`）**：独立静态审计与 22 项实跑对抗探针揪出 3 项阻塞缺陷（`B1` `phase6_commands.cpp` 缺失 `#include <sstream>`、`B2` 删除 `report.json` 的 `case_sha256` 可绕过 `EvidenceBundleManager` 跨文件绑定、`B3` 清空/删除 `signoff_record_sha256` 可跳过签署篡改校验）及 `N1`（`PathFromUtf8` 空 `string_view` UBSan 防护）、`N2`（残留报错路径 `.string()`）、`N4a`（快照 `biz_seq`/`at_seq` 非负整数检查）；
    - **第二轮（@ [`2114413`](https://github.com/bliss-fox/ReplayDelta/commit/2114413c593ce7bd8ff66af8bad619f1e3e11463)，结论 `PASS_WITH_NON_BLOCKING_NOTES`，0 阻塞缺陷）**：全部 3 项阻塞（`B1`–`B3`）与 3 项定向加固（`N1`/`N2`/`N4a`）及永久回归测试均已关闭验证；实跑 18/18 CTest（58 用例 / 1388 断言，Ninja + VS2022）、9/9 二轮对抗探针与真实 `TraceDesk/client/dist/core/domain.js` 互操作全部通过，且实测核验全部 4 个 GitHub Actions Commit SHA；保留 3 项非阻塞记录（`ComputeBookDigest` 仍复用完整快照序列化、Phase 2/4/6 重复 CLI 标志保持后者覆盖、`UNK-ID-001` 暂复用 `NoMessageIndex`；Linux GCC/Clang/`ASan+UBSan` 与 macOS AppleClang 实跑待获权推送后由 GitHub Actions CI 实证）。
  - **负责人决定**：**负责人已正式验收 `agy/v0.6.1-audit-hardening`（`eadf7cc`），并一次性授权快进合入 `main`、推送 `origin/main` 实跑三平台 CI、CI 全绿后升版 `0.6.1` / 归档 `CHANGELOG.md` / 打 `v0.6.1` 标签发布三平台 GitHub Release，以及清理本地旧分支与构建目录**；上述全部步骤、CI Run `51717373016`（7/7 全绿）与 Release Run `51719110664`（5/5 全绿）均已完成并读回核实。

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
- **跨仓库真实联调**：Phase 4 / Phase 6 已在 ReplayDelta 侧无侵入接入真实 Genesis `world_release.exe` JSON 输出（含 81 帧 Chrono 时序快照），并经真实 `TraceDesk/client/dist/core/domain.js` 只读实测 `Genesis/runs.json` + `ReplayDelta/matcher.json` 解码通过；未修改外部 Genesis / TraceDesk 仓库，也未运行跨仓桌面端端到端 UI 集成测试。
- **平台与输入边界**：压缩 MCAP（Zstd / LZ4 已显式禁用）、部分撤单（`Cancel qty_lots > 0` 拒收）、市价单 / 止损单；跨平台实跑已覆盖 Windows x64（VS2022 & VS2026）、Linux x64（GCC 15 & Clang 21）与 macOS ARM64（AppleClang 21），未覆盖 Linux ARM64 或 Windows ARM64 原生运行器。

## 下一项可操作结果与停点

1. **当前停点**：`v0.6.1`（覆盖 `v0.6.0` 深度只读审计全部 26 项 `P0`/`P1`/`P2` 加固 + 两轮独立复核闭环）已完成三平台 CI（Run [`51717373016`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51717373016) 7/7 全绿）、三平台 GitHub Release（Run [`51719110664`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51719110664) 5/5 全绿）、本页交接回执更新与已授权本地分支/构建目录清理，停在下一阶段授权之前。
2. **下一步可选范围（均需负责人另行授权，默认不自动启动开发）**：
   - 外部 `TraceDesk` / `Genesis` 跨仓自动化端到端联调（含各自仓库侧契约对齐）；
   - 千级长轨迹依赖保持缩减基准测试或更严苛持久化断电模拟；
   - 将 `v0.6.1` 复核记录中的 3 项非阻塞小优化（`ComputeBookDigest` 增量哈希、Phase 2/4/6 重复 CLI 标志拒收、`UNK-ID-001` 独立 `UnknownReason` 枚举值）纳入下一次维护迭代。

<a id="update"></a>

## 如何更新本页

阶段或交接发生变化时替换上方快照，保留本节。用 `git log -- docs/CURRENT_HANDOFF.md` 回查历次记录。填写日期、受测提交或工作区差异、依赖和构建、复现入口、实测与推演、证据位置和摘要、未覆盖条件、下一项可操作结果与停止条件。区分开发自验、复核和负责人决定。交接文件自身的版本由 Git 提供。

**给新 Agent 的接手指令**

> 请接手 ReplayDelta。先读根目录 AGENTS.md，按顺序核对 Git、愿景、长期记忆、设计契约、实验记录和当前交接。说明现有探针能证明什么、哪些仍是设计、下一步能试什么及停点。保留未提交改动，只执行本轮授权工作，交接前维护相应记录。
