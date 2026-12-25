# ReplayDelta 长期记忆｜哪些证据改变了设计

[愿景与验收](PROJECT_VISION.md) · [当前交接](CURRENT_HANDOFF.md) · [协作约定](../AGENTS.md) · [换机核对](#move) · [维护本页](#record)

这里保留会影响下一次实现选择的观察、取舍和重审条件。[四组实验](../experiments/README.md)各自独立。由实验推导的架构仍属[设计提案](design.md)，实施范围查当前交接。

## 2026-12-24 · Phase 6（多步物理时序、多速率控制时序与 TraceDesk 真机桥接）工程取舍

在 `v0.5.0` 基线 [`adfeca2`](https://github.com/bliss-fox/ReplayDelta/commit/adfeca25afd4c1aaf94cd1a53b6e7364fe9d3f02) 上落地 Phase 6（本地任务分支 `agy/phase6-genesis-tracedesk-interop`）并经两轮独立对抗复核与真实 `TraceDesk/client/dist/core/domain.js` 实测后，保留以下关键反例与设计取舍：

1. **Chrono 多步 `snapshots` 的无溢出标度差与“绝不编造容差”边界**
   - **观察**：真实 `plate.json` 81 帧 Chrono 快照的 `rotation_wxyz` 与 `omega_rad_s` 标度差可达 22 位，直接用 `int64_t` 对齐减法会溢出；同时原始运动状态分量在 `world_release` 输出中并不附带 Genesis 声明容差，不能由 ReplayDelta 臆造容差阈值；且若仅按指标名覆盖 `final_metrics` 或仅遍历带 `time_us` 步骤，会导致“无时间戳第 1 步超容差被后续有时间戳第 2 步掩盖”的漏洞。
   - **取舍**：[exact_decimal.cpp](../src/adapters/genesis/src/exact_decimal.cpp) 新增任意标度无溢出十进制字符串运算（保留原 `int64` `Parse` 边界不破坏既有回归）；[genesis_trace_auditor.cpp](../src/adapters/genesis/src/genesis_trace_auditor.cpp) 在第 4.2 节逐条核验全部 `PhysicsMetricSample` 的合法十进制与声明容差，并要求 `LevelC_CheckpointResume` 时序轨迹强制携带 `checkpoint_time_us`，在边界 `k==0` 对任何分歧（时间戳/缺指标/数值差）均置 `checkpoint_boundary_matched=false`。
2. **多速率控制时序与独立功/能核算的反掩盖与步号安全上限**
   - **观察**：在 `control-timing.md` 反例中，执行器提前 1 步（`step=16` vs `17`）仍可保持终态均为 `idle` 且功/能残差 $r_E$ 落在预算内；同时单侧丢命令、同 `command_key` 重复记录、以及 `uint64_t` 步号回绕或有符号 `int64_t` 差值溢出均可能把真实缺陷掩盖为退出码 `0` 或触发 UBSan。
   - **取舍**：[control_timing_auditor.cpp](../src/adapters/genesis/src/control_timing_auditor.cpp) 强制双向命令存在性与 `issued_step` 一致性检查，拒绝重复 `RunHeader`/`EnergyBalanceSample`/命令键，采用与 JS `Number.isSafeInteger` 对齐的步号上限 `2^53 - 1` 与无符号幅值差计算，并以 `std::optional<uint64_t>` 消除 `-1` 哨兵碰撞。
3. **TraceDesk 客户端 `domain.ts:decode()` 真实桥接边界**
   - **观察**：实测对接真实 `TraceDesk/client/dist/core/domain.js` 暴露两处微妙契约：① 单条轨迹含多命令时若复用同一 `run_id`，`TraceDesk` 会将其判为同 ID 异文碰撞（`collisions`）；② `issued`/`step` 超过 `Number.MAX_SAFE_INTEGER`（`2^53 - 1`）会被 `decode()` 拒收，且若校验放在落盘之后会残留半写目录。
   - **取舍**：[control_timing_auditor.cpp](../src/adapters/genesis/src/control_timing_auditor.cpp) 在多命令或双侧同 `run_id` 时在 48 字符内确定性消歧 `td_obs.id`（单命令异 ID 保持原 `run_id` 不变）；[tracedesk_exporter.cpp](../src/protocols/tracedesk/src/tracedesk_exporter.cpp) 将 `Genesis/runs.json` 全量校验（含 `<= 9007199254740991`）前置到写入任何合同文件之前，杜绝半写污染。

## 2026-12-24 · `v0.5.0` 发布工程、Sanitizer 隔离与跨平台 CI 运行器观察

在 Phase 5 基线 [`8fabc4b`](https://github.com/bliss-fox/ReplayDelta/commit/8fabc4b49fbabe8d8482617b426f4fd2f453b545) 上完成 `v0.5.0` 发布工程（`66ac6d9`、`b6838ec`、`b22aa66`）并实跑 GitHub Actions CI 与 Release 工作流（Run [`51576485651`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51576485651)）后，保留以下工程取舍与防坑观察：

1. **Sanitizer 隔离边界与 C/C++ 编译器一致门禁**
   - **取舍**：[CMakeLists.txt](../CMakeLists.txt) 的 `REPLAYDELTA_ENABLE_SANITIZERS` 对三份第三方静态库（`liquibook_simple`、`Catch2WithMain`、`sqlite3_amalgamation`）启用 `-fsanitize=address -fno-omit-frame-pointer` 以避免 C++ STL 容器溢出误报并屏蔽第三方 C/C++ 源码的 UBSan 噪音，而对全部 9 个自研目标强制 `-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all`；遇到 `MSVC` 或 `CMAKE_C_COMPILER_ID != CMAKE_CXX_COMPILER_ID` 直接 `FATAL_ERROR` 显式失败。[scripts/build.sh](../scripts/build.sh) 始终显式传 `ON`/`OFF` 并将 `--sanitizers` 默认隔离到 `build/<preset>-san` 防止缓存粘性。实跑 `Ubuntu x64 (clang ASan+UBSan Debug)`（`detect_leaks=1:halt_on_error=1:strict_string_checks=1`）15/15 CTest 与 E2E 烟雾零报错、零泄漏通过。
2. **PowerShell 7 原生命令失败静默陷阱与 Release 产物前缀隔离**
   - **观察**：在 `pwsh` 默认 `$PSNativeCommandUseErrorActionPreference = False` 下，`$ErrorActionPreference = "Stop"` 不会拦截 `pwsh -File scripts/build.ps1 ... -Build -Test` 的非零退出码；另在 `release.yml` 中若打包与合集产物共享 `release-*` 前缀，失败重跑会造成产物互相污染。
   - **取舍**：[ci.yml](../.github/workflows/ci.yml) 与 [release.yml](../.github/workflows/release.yml) 每次调用原生命令后均显式校验 `if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }`；Release 产物严格分流为 `pkg-<platform>` 与 `audit-bundle-<version>`（`overwrite: true`），打包脚本增加 `COPYFILE_DISABLE=1` 与前置 `export LC_ALL=C`。
3. **GitHub Actions `macos-latest` 容量拥堵与部署目标取舍**
   - **观察**：`macos-latest`（指向 `macos-26-arm64`）在托管池高峰频繁出现 15 分钟未分配 runner 自动取消（`steps: []`），且使用最新主版本编译会限制旧版 macOS 用户运行发行二进制。
   - **取舍**：在 `b6838ec` 将 [ci.yml](../.github/workflows/ci.yml) 与 [release.yml](../.github/workflows/release.yml) 固定到 `macos-15`（同时保留 [test_phase5_portability.cpp](../tests/test_phase5_portability.cpp) 兼容 `macos-15` / `macos-latest`），兼顾发行二进制向下兼容性与运行器池可用性；在 Run [`51576485651`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51576485651) 中 3 分 42 秒完成三平台 5/5 全绿发布。

## 2026-12-24 · Phase 5（跨平台 POSIX 移植与三平台 GitHub Actions CI）工程取舍

在 Phase 4 推送基线 [`300f5ba`](https://github.com/bliss-fox/ReplayDelta/commit/300f5ba8669303a2d4fe24102c992a7d27ad5d94) 上补齐 POSIX 跨平台支持与三平台 CI 后，保留以下移植边界与取舍：

1. **零 Shell 注入的 POSIX 子进程模型与 `fork()` 前缓冲冲洗**
   - **取舍**：[process_runner.cpp](../src/cli/process_runner.cpp) 与 [test_helpers.hpp](../tests/test_helpers.hpp) 在 POSIX 平台采用预分配参数数组 + `std::fflush(nullptr)` + `fork()` + `execv()` + `EINTR` 安全 `waitpid()`，严禁使用 `system()`/`popen()` 拼接 Shell 字符串；macOS 使用 `_NSGetExecutablePath` + `weakly_canonical`，Linux 使用动态扩容 `readlink("/proc/self/exe")`；Windows 保持 `CommandLineToArgvW` + `CreateProcessW` 全路径 Unicode 支持零退化。
2. **GCC/Clang 严苛头文件与静态 SQLite 链接边界**
   - **观察**：MSVC 会传递包含部分标准头（如 `<cstdint>`），且 Windows 链接静态 `sqlite3.c` 无需额外库，而 Linux GCC 13/14 要求显式 `#include <cstdint>` 且链接 `Threads::Threads` 与 `${CMAKE_DL_LIBS}`（`-lpthread -ldl`）。
   - **取舍**：在 [CMakeLists.txt](../CMakeLists.txt) 显式启用 `find_package(Threads REQUIRED)` 并链接 `sqlite3_amalgamation`，对 `liquibook_adapter.cpp` 在非 MSVC 对称隔离 `-Wno-unused-result`，全自研目标继续强制 `-Wall -Wextra -Werror`；同时在测试中引入 C++20 `std::u8string` 路径桥接（`path_from_utf8`/`path_to_utf8`）规避 Windows ANSI 代码页下的非 ASCII 路径乱码。
3. **三平台真实 GitHub Actions 运行器暴露的编译与镜像边界（Run `51489946647` → `51492292163`）**
   - **观察**：① 静态审计虽覆盖头文件与多数规则，但在真实 `ubuntu-26.04`（GCC 15.2.0 / Clang 21.1.8）与 `macos-26-arm64`（AppleClang 21.0.0）下，`-Wall -Wextra -Werror` 命中了 MSVC `/W4` 未报错的 `src/core/src/model/json_codecs.cpp:48` 匿名命名空间未使用辅助函数 `require_bool`（`-Werror=unused-function`）；② GitHub Actions 的 `windows-latest` 已迁移至 `windows-2025-vs2026`（MSVC 19.52），不再预装 `Visual Studio 17 2022`，导致 `-Generator VS2022` 配置失败。
   - **取舍**：提交 [`c6915bb`](https://github.com/bliss-fox/ReplayDelta/commit/c6915bbdde2855abdf5088b712e7a1a6157716ab) 删除未被引用的 `require_bool`（零语义变更），并将 CI 的 `VS2022` 矩阵固定到 `windows-2022`（同时保留 `Ninja` 运行在 `windows-latest` / VS2026），在 Run [`51492292163`](https://github.com/bliss-fox/ReplayDelta/actions/runs/51492292163) 上实现五套编译器（MSVC 19.44/19.52、GCC 15.2、Clang 21.1.8、AppleClang 21.0.0）与 `Hygiene` 共 6/6 全绿实测。**教训**：跨平台零警告声明必须以真实非 Windows 编译器实跑为最终证据，静态审查只能作前置防线。

## 2026-12-24 · Phase 4（真实 Genesis 产物桥接、TraceDesk v0.2 导出与双路径性能基线）实证观察

在 Phase 3 推送基线 [`f70ae8c`](https://github.com/bliss-fox/ReplayDelta/commit/f70ae8caf298ceb71628074a9c89c702f1412863) 上落地 Phase 4（4A/4B/4C/4D）后，新增以下关键实证与取舍记录：

1. **真实 Genesis `world_release` 输出摄取必须保留无损定点展开与失败状态语义**
   - **观察**：真实 `world_release.exe` 对 `plate.json` 输出科学计数法小数（如 `1.4210854715202004e-14`、`7.200000000000001e-17`），且在密度 `1e-12` 数值压力测试下退出码 `1`、`status="computation_failed"`、缺失 `absolute_error_rad_s2`。
   - **取舍**：[genesis_world_importer.cpp](../src/adapters/genesis/src/genesis_world_importer.cpp) 通过确定性十进制展开将 IEEE-754 最短往返小数（至多 17 位有效数字）无损投影为 `ExactDecimal` 兼容定点串，并将非 `completed` / `!brep_valid` 记录忠实映射为 `StepEndMarker(Aborted)`，进入 `genesis-audit` 自动落入 `IncompleteEvidence`（退出码 `12`），绝不静默跳过失败或自动升格为 `LevelC`。

2. **TraceDesk v0.2 原子导出与自包含案例包须保护五元组原件摘要**
   - **取舍**：[tracedesk_exporter.cpp](../src/protocols/tracedesk/src/tracedesk_exporter.cpp) 导出前必先运行 `EvidenceBundleManager::Verify` 拦截 `TamperedEvidence`（退出码 `18`），失效包导出时强制置 `status="unverified"` 与 `ownerDecision=null` 且不产出 `decisions/` 文件（退出码 `17`）；`export-case` 对平坦相对路径的 `case.json` 逐字节原样复制以保住 `case_sha256`，仅在输入引用跨越父目录时重写路径并额外留存 `original_case.json`。

3. **双路径性能基准实证“纯内存 vs 持久化”相差三个数量级，严禁混比**
   - **观察**：在 Windows x64 MSVC 19.44 Release（24 核，`seed=20261224`）上实测 [dual_path_benchmark.cpp](../src/bench/src/dual_path_benchmark.cpp)：纯内存路径 `reference_book(FIFO)` `3.43M ops/s`（`P50 200ns`）、`reference_book(ProRata)` `1.39M ops/s`、`liquibook_v2` `1.76M ops/s`；可恢复单写者 SQLite `3.50.4` WAL `synchronous=FULL` 路径受逐事务落盘主导为 `1654.66 ops/s`（`P50 612.50us / P99 950.80us`）。
   - **取舍**：在基准代码与报告内强制分离双路径并拦截任何 `CommandEndStatus::Aborted` 异常中止（防止错误规则策略名导致假高吞吐），落实 `docs/engineering-notes.md` 性能可比性原则。

## 2026-12-24 · Phase 3（Genesis 只读轨迹与 TraceDesk 证据包）克制落地与设计取舍

在 Phase 2 推送基线 [`02e0589`](https://github.com/bliss-fox/ReplayDelta/commit/02e0589c10188abc9573c7793518472d6d936722) 上落地 Phase 3（`replaydelta_genesis` 与 `replaydelta_tracedesk`）后，保留以下核心克制边界与实现取舍：

1. **拒绝重型通用插件层与外部中间件，坚持纯版本化文件协议**
   - **观察**：第二领域（Genesis 离散四维因果 + 物理指标）与订单簿共享的是“条件冻结、缺证标记、防篡改报告与五元组交接”，而非撮合内部数据结构。
   - **取舍**：`replaydelta_core` 零修改、零领域业务公式；新增 [replaydelta_genesis](../src/adapters/genesis/src/genesis_trace_auditor.cpp) 与 [replaydelta_tracedesk](../src/protocols/tracedesk/src/evidence_bundle.cpp) 仅依赖 `replaydelta_core`（零新增第三方依赖），通过 `rd.genesis.case.v1` / `rd.genesis.trace.v1` / `rd.tracedesk.bundle.v1` 文件契约跨进程协作。
   - **重审条件**：仅当真实外部项目接入并实证“准备案例 + 维护适配 + 复核总耗时”显著优于临时脚本时，才继续扩展协议字段；否则收敛维持当前最小边界。

2. **物理容差采用精确十进制定点算术，严禁隐式单位换算、缺证放过与资质混同**
   - **取舍**：[exact_decimal.cpp](../src/adapters/genesis/src/exact_decimal.cpp) 以 `(int64_t mantissa, uint32_t scale)` 与无溢出数量级比较精确计算 `|actual - target| <= tolerance_abs`，避免 `100.3 - 100.1 > 0.2` 的浮点漂移与高标度对齐溢出误报；两侧单位不同（如 `kg` vs `g`）直接以 `PhysicalUnitMismatch`（退出码 `2`）拒绝；三级验证资质（`LevelA`/`LevelB`/`LevelC`）严格校验初态与 `checkpoint_ref` 凭据，禁止无凭据自报升格；`pinned_parameters`、`RunHeader` 固定条件（`initial_state_id`/`drive_profile`/`solver_settings`/`checkpoint_ref`）与 `expected_varied_parameter` 被破坏即报 `FixedConditionViolated`（退出码 `16`），单侧缺失 `PhysicsMetricSample` 或空轨迹即报 `IncompleteEvidence`（退出码 `12`）。

3. **TraceDesk 五元组证据包：打包即固化核心摘要、6 条件自动失效与 AI/人签署不可越界**
   - **取舍**：[evidence_bundle.cpp](../src/protocols/tracedesk/src/evidence_bundle.cpp) 在 `PackFromFiles` 阶段即校验不得高于源报告 `effective_qualification_level` 且拒绝构建 ID 冲突，同时持久化覆盖五元组、资质、源裁决、条件与定位器的 `bundle_core_sha256`（未签署阶段篡改亦触发 `TamperedEvidence` 退出码 `18`）；AI `AdvisoryHypothesis` 固定隔离在非权威数组；`RecordHumanSignoff` 强制拦截 `signer_kind != "human_engineer"` 且对已篡改或已失效证据包无条件拒绝 `Approved` 与 `Rejected` 签署；任何 1 项关键条件变更均自动降级为 `StaleInvalidatedForNewCondition`（退出码 `17`）。

## 2026-12-23 · Phase 2（2A / 2B / 2C）实现实证与关键取舍

在 Phase 1 推送基线 [`e8ec78e`](https://github.com/bliss-fox/ReplayDelta/commit/e8ec78efd911e31dd705b234d6dad4a87834e148) 上顺序落地 Phase 2A（SQLite 单写者恢复）、Phase 2B（分块摘要与 DAG 缩减）与 Phase 2C（Pro-Rata 规则探索）后，以下实证观察记录为长期取舍：

1. **静态锁定 SQLite `3.50.4` amalgamation（拒绝动态 `winsqlite3.dll` 漂移）**
   - **观察**：本机 Windows SDK `10.0.26100.0` `winsqlite3.h` 标定 `"3.51.1"`，而系统 `System32\winsqlite3.dll` 已漂移至 `"3.53.4"`；动态链接会破坏跨机可复现性。
   - **取舍**：在 [lock.json](../third_party/lock.json) 中按压缩包与单文件双 SHA-256 锁定官方 `sqlite-amalgamation-3500400.zip`（`3.50.4`，与本机 Python 3.13.14 内置 SQLite 版本完全一致），以独立静态 C 目标 `sqlite3_amalgamation`（`/w` 隔离）编入 [replaydelta_recovery](../src/recovery/src/journal_store.cpp)。
   - **重审条件**：升级 SQLite 小版本时同步更新 `lock.json` 并重跑 100 笔同价买单恢复回归。

2. **DAG 多语义边保留与终盘汇合判定**
   - **观察**：同一对命令 `(u, v)` 可能同时拥有 `maker_to_taker` 与 `checkpoint_active_subset` 两种因果语义；若按 `(u, v)` 粗去重会丢弃跨检查点精细子集标签。另在判断缩减是否“保留终盘汇合证据”时，仅比较终盘总量不足以区分“队列剩余不同但总量相同”，必须同时核对 `queue_order_comparison_status == Matched` 与每笔存活订单的累计成交量一致。
   - **取舍**：[case_reducer.cpp](../src/core/src/analysis/case_reducer.cpp) 邻接表按 `(u, v)` 去重，边列表按 `(u, v, kind)` 保留全部因果语义；实测在 `pro_rata_fifo_vs_prorata` 上 DAG 缩减仅需 `5` / `3` 次重跑（同预算公平谓词 `ddmin` 需 `19` / `13` 次）。
   - **重审条件**：后续在更大规模长轨迹（千级以上命令）上若 DAG 缩减收益低于 `ddmin`，按停点原则收敛自研缩减器。

3. **Pro-Rata 引擎与独立规则验算器零代码共享 + 零头舍入拒绝静默默认**
   - **观察**：在 `A6/B2/S1(4)/S2(4)` 上若错误实现为均分 `(2,2)`，B 依然提前成交且总量 `(6,2)` 完全守恒；且在不可整除例 `A5/B2/S1(4)` 上不同舍入策略会直接改变成交分配。
   - **取舍**：[reference_adapter.cpp](../src/adapters/orderbook/src/reference_adapter.cpp) 与 [orderbook_invariants.cpp](../src/adapters/orderbook/src/orderbook_invariants.cpp) 分别独立实现按在簿余量比例分配公式（绝不共享分配 helper）；遇到不可整除零头而未显式声明 `pro_rata_rounding_policy` 时，在变更盘口前直接中止并以退出码 `2` 报 `RoundingPolicyRequired`。
   - **重审条件**：引入新分配制度（如按时间加权或最小成交单位门槛）时沿用独立规则验算器分派模式。

## 2026-12-23 · Phase 1 原型实现实证与关键取舍

在 `main` 基线 [`274f723`](https://github.com/bliss-fox/ReplayDelta/commit/274f723b83fda557b2339cc22bd7bdafbd1cd0fd) 上完成 Phase 1（“四笔订单报告”原型）C++20 引擎、MCAP I/O、双适配器与 6 组 CTest / 端到端对照后，以下实证观察直接修正了原设计假设与实现边界：

1. **到达顺序 FIFO vs `biz_seq`（跨模块反例）**
   - **观察与反例**：在 Case 1（`four_orders_reordered`，`FileOrder` vs `LogTimeOrder`）以及 `CE-01`/`CE-02` 中，订单 `B`（`biz_seq=2`）可能在 `A`（`biz_seq=1`）之前进入撮合器。初期 `ReferenceBookAdapter` 在引擎内部按 `biz_seq` 排序同价位队列，导致其在输入乱序到达时与 `liquibook_v2` 的真实撮合队列分歧，并被 `OrderBookInvariantsEvaluator` 误报 `FifoPriorityViolation`。
   - **取舍**：`ReferenceBookAdapter` 与 `OrderBookInvariantsEvaluator` 必须统一按进入撮合引擎的**实际到达顺序**（`input_pos` 升序）维护同价位 FIFO 队列，绝不在撮合器内部按 `biz_seq` 隐式重排；当读取策略为 `BizSeqOrder` 时，`McapArchiveReader` 已在读取阶段按 `biz_seq` 排序后再赋予 `input_pos`，两种视角自然一致。
   - **证据与代价**：见 [reference_adapter.cpp](../src/adapters/orderbook/src/reference_adapter.cpp) 与 [orderbook_invariants.cpp](../src/adapters/orderbook/src/orderbook_invariants.cpp)。代价是若未来引入“引擎内独立按业务序号重排缓冲”的规则变体，必须在 `rule_version` 中显式声明。
   - **重审条件**：Phase 2 引入显式乱序重排缓冲区、多通道聚合或非 FIFO 分配规则（如 Pro-Rata）时重审。

2. **`NewLimit` 不发射 `OrderAccepted` 事件**
   - **观察**：原直觉常把“每笔接纳限价单发射一条 `OrderAccepted`”当作基准，但在四笔订单与截断对照中，`A`、`B` 静默挂单零输出（`emitted_event_count == 0`）才对应“正常零输出（`ValidZeroOutput`）与中断缺证（`MissingEndMarker`）”的清晰区分；同时首笔成交可保持 `output_ordinal == 0`。
   - **取舍**：保留 `TraceEventKind::OrderAccepted` 枚举定义但不发射，接纳语义统一由 `CommandEndMarker(Completed)` 承载（见 [types.hpp](../src/core/include/replaydelta/core/model/types.hpp) 与 [liquibook_adapter.cpp](../src/adapters/orderbook/src/liquibook_adapter.cpp)）。
   - **代价与重审条件**：Phase 1 下游无法仅凭事件流（不看 `end_markers`）区分“静默挂单”与“空执行”；若 Phase 2 需要跨适配器统一接纳时间戳或外部回执事件流，需重新评估是否补充显式 `OrderAccepted` 开关。

3. **三类错误严格分流，互不掩盖**
   - **观察**：将读档失败与载荷违规或过程截断混在一起，会丢失“不可读归档”“输入违规拒绝”与“运行中途中断”之间的可追责边界。
   - **取舍**：在 [i_input_archive_reader.hpp](../src/core/include/replaydelta/core/interfaces/i_input_archive_reader.hpp) 与 [verdict_engine.cpp](../src/core/src/pipeline/verdict_engine.cpp) 中强制三路分流——
     - MCAP 容器/索引错误（`!reader.open()` 或 `!view.status().ok()`，如 `NoMessageIndex`）：置 `mcap_read_ok=false` 交由 `verdict_engine` 判为 `UnreadableInput` / `InsufficientEvidence`（退出码 `12`）；
     - 载荷解码、业务字段越界或 Phase 1 不支持命令（如 `SnapshotRef`、`Cancel qty_lots > 0`、`Checkpoint`/`Restore`）：归为 `ValidationError` 直接在预检阶段失败（退出码 `2`）；
     - 双方正常结束但消费长度不等（`has_clean_eof_summary == true`）：判为 `SuspendedInputMismatch`（退出码 `11`）；末尾半截截断或缺少结束标记（`!has_clean_eof_summary` 或 `MissingEndMarker`）：判为 `InsufficientEvidence`（退出码 `12`）或与输入不一致叠加时的 `InputMismatchAndInsufficientEvidence`（退出码 `13`）。
   - **代价与重审条件**：要求调用方与下游脚本严格按退出码语义处理；若后续接入多通道容错读取，需在不掩盖任何单通道缺失的前提下扩展诊断结构体。

4. **工程边界与编译链接隔离**
   - **观察与约束处理**：
     - 同一静态库 `replaydelta_mcap_io` 中同时包含 `mcap_archive_reader.cpp`（定义 `MCAP_IMPLEMENTATION`）与 `mcap_fixture_writer.cpp` 时，Windows MSVC 默认宏会触发 `LNK4217` 符号导出/导入告警，在 `mcap_archive_reader.cpp` 定义 `MCAP_PUBLIC` 为空可消除该告警；
     - `mcap::FileReader` 配合 RAII C 文件打开（`_wfopen_s` / `std::fopen`）规避了 `mcap::FileStreamReader` 在部分 EOF 路径下的 `failbit` 误判（见 [mcap_archive_reader.cpp](../src/io/mcap/src/mcap_archive_reader.cpp)）；
     - Liquibook 撤单回调中 `cb.quantity` 在部分路径可能已置 `0`，`cb_order_cancel` 需在调用 `book_.cancel(...)` 前捕获 `pre_cancel_open_qty` 以准确计算已撤量；
     - 仅对 [liquibook_adapter.cpp](../src/adapters/orderbook/src/liquibook_adapter.cpp) 单翻译单元隔离 `/wd4834`，所有自研代码保持 `/W4 /WX` 零警告；`replaydelta_core` 严禁依赖 `s0`/`s6`。
   - **重审条件**：升级 Foxglove MCAP（> 2.2.0）或开启 Zstd/LZ4 压缩、迁移到 Linux/Clang/GCC 时，需重新核验 `MCAP_PUBLIC` 与文件打开封装以及跨平台编译器警告基线。

## 2026-12-19 · 为什么把主动探索写进愿景

在 `ca8d5f6` 的[联合实验](../experiments/cross-check/result.txt)中，读取次序改变了谁先成交。若要验证撮合器重构，两路输入已不可比。若恰好想研究读取策略，这两份记录又成了有价值的对照。**同一份证据能支持什么，取决于我们提出了什么问题。**

在讨论[创造自由](PROJECT_VISION.md#shared-vision)时，负责人确认了新的长期方向。ReplayDelta 既要支持可复现的行为实验，也要让人能用差分验证检验假设。原有的故障复现、恢复校验和回归测试全部保留。一个人借助 AI 提出更大胆的设计时，还应能有意识地改变一条规则，观察后果，让别人试着推翻自己的解释。

- **先分清验证和探索。** 版本回归仍先核对实际消费序列。主动试验提前声明唯一变化、共同约束和允许变化的响应。最早可见的差异只能指引下一次补验。固定外部输入的结果不能代替对反馈行为的研究。
- **保留原题。** [按余量分配的例子](design.md#exploration)是手算推演。让 B 提前成交并不能证明比例算对了。各侧要按各自规则验算，旧 FIFO 失败仍按旧规则保留。删去末笔卖单能保留首次差别，却丢失了终盘汇合的证据。缩减前先写明要保留什么。
- **计算使用者付出的时间。** 记录变量和独立规则要花时间。先用四笔订单检验别人能否凭报告排除错误归因。等有人确实需要同时比较两种设计，再对照脚本计算准备、重跑、复核与维护的总成本，观察是否更少漏掉关键变化。没有净收益就保留简明报告，暂缓自动化探索和通用适配。

这次调整只改变产品愿景与设计提案。第一份报告仍可脱离 AI、Genesis 和 TraceDesk 交付。没有新增受测实现或性能结论。

## 四次实验留下的判断

| 观察与出处 | 下次设计时要保留什么 |
| --- | --- |
| [相同文件，两种成交](../experiments/cross-check/result.txt)　同一份 MCAP 交给相同的 Liquibook 代码，第一笔成交的买方从 A 变成 B，终盘仍相同。 | 文件摘要只能确认归档字节。另存读取策略、流标识、业务序号和实际消费顺序。两个 `position=1` 分别指首条输入和首笔成交，后者由第 3 条输入触发。 |
| [读取失败也会得到零条事件](../experiments/smoke/run.log)　关闭消息索引后，文件序仍可读，时间序报告错误。 | 检查读取状态，保留诊断。每条命令另记处理结束标记，区分正常零输出和记录中断。同时间戳的遍历顺序不能直接当作业务优先级。 |
| [撤掉的 6 手](../experiments/liquibook-check/result.txt)　买 10、成交 4、撤余 6。示例对象仍返回 `open_qty() == 6`，下一笔同价卖单成交为零。 | 适配器保留原字段，再结合状态、回调和在簿情况计算活跃余量。此例应为成交 4、活跃 0、已撤 6。先用手算案例核对映射，再把第三方实现用作对照。 |
| [重试要找回原回执](../experiments/sqlite-check/result.txt)　B 生效时累计为 17，后来 C 把总值改为 21。重试 B 仍返回 17，同键更换载荷则冲突。 | 拟把请求键、载荷、原结果和进度放进同一事务。提交前退出可以重做，提交后丢回执应复用结果。这里只测了 Python 单写者累加器的两个进程退出点，各五次。断电、多写者、外部投递和订单簿恢复另验。 |

## 哪些复杂度值得承担

**先让错误可见。** 小案例逐条对齐，长轨迹确有成本后再给连续事件块计算摘要，展开首个不同块核对原文。瞬时盘口可能先分歧再相同，直接对盘口哈希二分会跳过故障。增加队列快照能提前看到顺位变化，也会增加记录量。按要回答的问题选字段，未记录的区间保留未知。

**只保留一个提交依据。** 拟以 SQLite 已提交记录决定恢复进度，MCAP 用于导出与交换。内存先变、事务失败时停流重建。重放关闭外部副作用。代价是提交耗时和恢复成本都要测量。内存撮合只测解码后到形成成交，可恢复路径要计入排队、提交和回执。两组数字分开报告。

**给自研设停点。** [选型调研](research.md)记录了撮合对照、轨迹比较与案例缩减的开源方案，[工程笔记](engineering-notes.md)说明哪些假设已经做过实验。先用独立进程和版本化文件交换证据。没有性能分析数据时，保留单写者串行路径。只有真实的一对一线程通道才考虑 SPSCQueue。用相同预算比较现成缩减方法与业务约束缩减，记录原故障复现率、重跑次数、剩余步骤和耗时。把 FIFO 错误缩成拒单算失败。收益不稳定就沿用现成方案。

**2026-12-25 独立全景审计加固（`v0.6.1` 准备）**：独立对抗审计实证暴露了 26 项跨文件绑定、反掩盖边界与溢出缺陷，已建立以下长期守卫并固化回归（`[v061]`）：
- **UTF-8 路径必须下沉到核心层**：Windows 非 UTF-8 代码页（CP936/GBK）下，`std::filesystem::path(std::string)` 与 `.filename().string()` 会把 ANSI 字节带入 JSON 引发 `nlohmann::json::dump()` 崩溃；全仓统一使用 `replaydelta::core::PathFromUtf8` / `PathToUtf8` / `PathFilenameUtf8`（基于 C++20 `std::u8string`），`main()` 顶层加异常兜底。
- **跨文件身份强绑定与无密钥摘要边界**：`compare`/`VerdictEngine` 强制核对执行流与清单的 `case_id`/`input_sha256`；`EvidenceBundle` 强制核对 `report.json` 内 `case_sha256`、`input_sha256` 与必需 `case`/`report_json` 定位器；文档明确无密钥 SHA-256 仅提供内容寻址完整性而非抗抵赖数字签名。
- **零掩盖与双侧对称**：`timing-audit` 禁止将双侧缺能量判 `PASS`、单侧缺能量必须继续核算另一侧并冻结双侧预算/目标/窗口；`genesis-audit` 双侧对称检出超容差并拒收同步骤重复指标覆盖，固定参数无变化下的轨迹偏离显式报 `TrajectoryDiverged`（退出码 `10`）；TraceDesk 客户端观测 `id` 强制跨侧全局 48 字符确定性消歧防碰撞。
- **原生断点凭据与无溢出算术**：实证 `Genesis/native/world` 尚无原生断点元数据，`genesis-import` 默认拒收 `--level LevelC`，合成切片须显式 `--allow-synthetic-checkpoint-slice` 并禁止打包为正式 `LevelC` 证据包；订单簿会计/Pro-Rata/快照恢复与 SQLite `seq` 全部采用防溢出边界校验。

<a id="move"></a>

## 换机时核对三样东西

1. **源码版本。** 在仓库根目录用 `git status -sb`、`git rev-parse HEAD` 和 `git remote -v` 核对工作区、提交与仓库。交接写明受测提交和未推送的必要材料。新机核对同一提交后再复现。构建目录、依赖缓存与临时数据库不随 Git 交付。
2. **原始证据。** 对照交接记录，分别核对依赖清单、归档和输出。下面是实验提交 [`9a917c8`](https://github.com/bliss-fox/ReplayDelta/commit/9a917c889697dcc7edbb81d397f71c61f26fb058) 的三个文件，适用于该版原件。文本采用 LF。在仓库根目录执行以下 PowerShell 命令。

   ```powershell
   Get-FileHash -Algorithm SHA256 -LiteralPath experiments/dependencies.json, experiments/cross-check/cross.mcap, experiments/cross-check/result.txt |
       Select-Object Path, Hash | Format-List
   ```

   | 文件 | SHA-256 |
   | --- | --- |
   | [dependencies.json](../experiments/dependencies.json) | `f863abcc0980abc244209ee9f67fbb9e7df5d0d8ba80729f6d4d31b720dd6fad` |
   | [cross.mcap](../experiments/cross-check/cross.mcap) | `a908055fb47a615166816c48e720aa96778039e18e8f7e2b85a751684ad62a1b` |
   | [result.txt](../experiments/cross-check/result.txt) | `91e4bafca4e79ff444c0ea06593f347eea09ca998b4d21f7b055538eb069be0d` |

3. **新机复现。** 按[复现说明](../experiments/README.md)校验固定依赖，在独立构建目录运行各探针。SQLite 脚本会改写同目录的结果，先复制脚本到空目录。另记工具链、构建选项、产物摘要和新输出，逐项核对消费顺序、成交与终盘。缺原件或摘要不符时，保留两份材料，查版本、换行和来源，注明尚不能复核的结论。新输出单独保存。

<a id="record"></a>

## 何时维护本页

当反例推翻假设、取舍改变、依赖升级影响语义，或实测证明某项自研值得继续或停止时，补一条长期记录。写明受测版本、观察、证据链接、放弃的方案、代价和重审条件。结论被替代时保留旧范围并链接新证据。临时阻塞、下一步和未决提案放入[当前交接](CURRENT_HANDOFF.md)。只公开可分享的合成案例和必要记录。
