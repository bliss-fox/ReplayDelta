# ReplayDelta 长期记忆｜哪些证据改变了设计

[愿景与验收](PROJECT_VISION.md) · [当前交接](CURRENT_HANDOFF.md) · [协作约定](../AGENTS.md) · [换机核对](#move) · [维护本页](#record)

这里保留会影响下一次实现选择的观察、取舍和重审条件。[四组实验](../experiments/README.md)各自独立。由实验推导的架构仍属[设计提案](design.md)，实施范围查当前交接。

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
