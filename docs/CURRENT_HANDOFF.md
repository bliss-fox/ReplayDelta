# ReplayDelta 当前交接｜四组探针已复现，统一回放引擎处于设计阶段

2026-12-19 · [接手约定](../AGENTS.md) · [愿景](PROJECT_VISION.md) · [设计契约](design.md) · [长期记忆](PROJECT_MEMORY.md) · [换机](PROJECT_MEMORY.md#move)

**本次交接仅更新文档。** 以 `ca8d5f6` 为基线，把[探索另一种设计](design.md#exploration)纳入长期蓝图。比例分配是手算示例，[支点与负载](design.md#integration)是未来联合实验。未改实验目录，沿用 2026-12-18 的复现依据，本轮未重新执行探针。下一项仍是下方的四笔订单报告。

**当前能做的事**　在 Windows x64 上独立重跑三组 C++20 探针和一组 Python 实验，核对输入次序、撤单后行为与重试语义。[实验入口](../experiments/README.md)给出依赖、构建与运行命令。联合实验使用同一个撮合实现，仅改变读取顺序。

**尚未交付**　统一的录制、回放与差分命令，跨构建隔离执行、订单簿快照恢复、自动缩减、性能结论，以及 Genesis 和 TraceDesk 的自动接入。下方建议供下次确定任务范围时使用。

## 受测版本与复现依据

实验目录最后一次变更为 [`9a917c8`](https://github.com/bliss-fox/ReplayDelta/commit/9a917c889697dcc7edbb81d397f71c61f26fb058)。2026-12-18 取 [`d50fee6`](https://github.com/bliss-fox/ReplayDelta/commit/d50fee62fae2b3d66abc500325ab84f41ddbfd96) 的 Git 对象在独立目录离线重建，`experiments` 树为 `b8bb0c7bd52ce7178407a791972c55c4c3d77548`。[`d48c6d4`](https://github.com/bliss-fox/ReplayDelta/commit/d48c6d43afbaff5be0300173326c86954253b8b0) 记录了此前的双语蓝图。接手时先查后续变化。

```powershell
git log --oneline d48c6d4..HEAD
git rev-parse HEAD:experiments
git diff --stat d50fee6 HEAD -- experiments
git status -sb
```

**复现环境**　Windows x64，VS 2022 / MSVC 19.44.35230，Windows SDK 10.0.26100.0，CMake 3.31.6，C++20 Release，Python 3.13.14，SQLite 3.50.4。用 [prepare.py](../experiments/prepare.py) 的 `--local` 模式校验[依赖清单](../experiments/dependencies.json)中 38 份文件。四份运行输出仅统一 CRLF 为 LF 后与受测提交一致，三份新生成的 MCAP 与对应原件逐字节相同。

| 复核对象 | 观察与适用范围 | 可追溯原件 |
| --- | --- | --- |
| MCAP × Liquibook | 第 1 条输入 A/B 已不同，第 3 条输入 S1 才触发不同的买方。终盘均空。 | [输出](../experiments/cross-check/result.txt) · [归档](../experiments/cross-check/cross.mcap) |
| 队列与读取 | 文件序 ABCD，时间序 BCDA。去掉索引后，时间序读取给出预期错误。 | [日志](../experiments/smoke/run.log) · [有索引](../experiments/smoke/example.mcap) · [无索引](../experiments/smoke/noindex.mcap) |
| 部分成交与撤单 | 买 10、成交 4、撤余 6。对象仍显示 6，后续卖单未成交。 | [输出](../experiments/liquibook-check/result.txt) · [源码](../experiments/liquibook-check/probe.cpp) |
| SQLite 单写者 | 提交前退出与提交后回执前退出各 5 次，10 次均通过。B 重试返回原结果 17，最终值 21，异载荷被拒绝。 | [输出](../experiments/sqlite-check/result.txt) · [源码](../experiments/sqlite-check/check_sqlite.py) |

<details>
<summary>2026-12-18 离线复现的来源与摘要</summary>

复核者从受测提交单独取出源码和原始对照文件。三个 C++ 探针分别全新构建，从各自构建目录运行并捕获标准输出。SQLite 脚本在隔离副本生成结果。随后逐一与 Git 中的对照文件比较。下列 SHA-256 对应该次输出原始字节，保留 Windows CRLF。

| 输出 | 字节数 | SHA-256 |
| --- | ---: | --- |
| cross-check | 620 | `d609ad869dfdf23acf0a72733d3ccac888555c8bf61bd1d6f4978b6782ee8977` |
| smoke | 506 | `bb2f2ee2b99f97808bbbc5343d3fdba4627b9f9c589f0c870340f0d4a1985a13` |
| liquibook-check | 367 | `9f9191adecdda356ed0b8614238fea2fdcf5323ca5f44f6298287859234ef119` |
| sqlite-check | 1548 | `47ec202dcfe411307472975ca288b9325d8c4765435c557b77cfb62435b0f1c3` |

“可追溯原件”一栏指向仓库原有对照样本。当时只提交复核摘要，未重复上传本地构建或原始日志。其他机器可按入口重新生成记录，单凭摘要无法复核当时的执行环境。

</details>

合成样本采用未压缩归档。Liquibook 编译提示 C4834，相关默认回调分支未覆盖。临时构建目录产生 MSB8029 增量构建提示，当时使用全新构建。SQLite 只验证指定进程退出点，未覆盖断电、并发写入、外部投递或真实订单簿恢复。该次复现不能代替未来引擎的验收。

## 下一项建议与停点

**先交付一份能区分输入重排与实现错误的报告。** 建议沿用四笔订单，先做三种可手算的对照。当前尚未启动此开发。

1. 保留两种读取顺序，报告第一条输入的差异，暂停撮合器版本归因。
2. 固定两路实际业务序列，重复同一构建。记录零到多条有序输出和结束标记。稳定运行应一致，刻意截断的记录应标为缺证。
3. 在隔离的合成副本中交换两笔成交的买方，输入保持一致。报告应能给出首笔成交、字段、双方取值与违反的优先级规则。这里仅注入输出差异，验证报告能否发现它。愿景中的快照恢复后队列颠倒需要另做恢复实验。

**停点**　另一位工程师只用报告和所附案例，能独立重现这三种判断并定位到原文。再依据使用反馈选择恢复协议、长轨迹优化或领域适配。100 笔同价买单的恢复测试仍是[后续验收目标](PROJECT_VISION.md)。

<a id="update"></a>

## 如何更新本页

阶段或交接发生变化时替换上方快照，保留本节。用 `git log -- docs/CURRENT_HANDOFF.md` 回查历次记录。填写日期、受测提交或工作区差异、依赖和构建、复现入口、实测与推演、证据位置和摘要、未覆盖条件、下一项可操作结果与停止条件。区分开发自验、复核和负责人决定。交接文件自身的版本由 Git 提供。

**给新 Agent 的接手指令**

> 请接手 ReplayDelta。先读根目录 AGENTS.md，按顺序核对 Git、愿景、长期记忆、设计契约、实验记录和当前交接。说明现有探针能证明什么、哪些仍是设计、下一步能试什么及停点。保留未提交改动，只执行本轮授权工作，交接前维护相应记录。
