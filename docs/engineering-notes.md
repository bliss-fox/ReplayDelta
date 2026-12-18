[ReplayDelta](../README.md) / 工程笔记 · [设计提案](design.md)

# 同一份归档，为什么第一笔成交换了人？

把两笔同价买单 A、B 写进文件，再写两笔卖单 S1、S2。每单价格 100，数量 10。刻意让 A 的记录时间晚于 B，再让两个全新的 Liquibook 订单簿分别消费同一个 MCAP 文件。

| 读取方式 | 实际消费顺序，括号内为记录时间（ns） | S1 命中 | S2 命中 | 最终买卖簿 |
| --- | --- | --- | --- | --- |
| `FileOrder` | A (300) → B (100) → S1 (400) → S2 (500) | A | B | 都为空 |
| `LogTimeOrder` | B (100) → A (300) → S1 (400) → S2 (500) | B | A | 都为空 |

[联合实验记录](../experiments/cross-check/result.txt)里有两个容易混淆的位置。**第 1 条输入**已经不同，**第 3 条输入**才触发第 1 笔成交。两边都遵循了各自收到的顺序。这个实验可以解释读取策略的影响，无法证明撮合器有缺陷。

这组观察直接改变了报告设计。文件摘要用于确认来源，执行轨迹用于确认实际输入，两者都要保存。若要归因到版本变更，下一次对照应固定业务序号，核验双方实际消费顺序后再比较成交。

## 另外三组实验如何影响设计

### 时间排序失败时，调用者看见了什么？

[队列与归档实验](../experiments/smoke/run.log)用一对生产、消费线程传递四个事件。文件顺序读到 `1 2 3 4`，时间顺序读到 `2 3 4 1`。事件 2 和 3 的时间戳相同，本次的先后顺序只代表这次观测。

关闭消息索引后，文件顺序仍可读。时间顺序没有返回事件，读取状态提示缺少消息索引。若调用者只统计循环次数，会把读取失败当成一段空数据。

**取舍**　每次导入都要检查读取状态，并保留读取方式。另用流标识和业务序号表达业务顺位。[MCAP 的消息定义](https://github.com/foxglove/mcap/blob/549a592c16a0c4f5672bc659da9a57eb812c8480/cpp/mcap/include/mcap/types.hpp#L191-L202)与[读取选项](https://github.com/foxglove/mcap/blob/549a592c16a0c4f5672bc659da9a57eb812c8480/cpp/mcap/include/mcap/reader.hpp#L325-L335)分别处理消息字段和遍历顺序，业务层需要明确二者的关系。

### 撤单后还剩 6，能继续成交吗？

[部分成交与撤单实验](../experiments/liquibook-check/result.txt)先买入 10，成交 4，随后撤销剩余数量。[Liquibook](https://github.com/enewhuis/liquibook/blob/891f39d0cfe78f8202535da75af9a6b4480eeeaa/src/book/order_book.h) 的示例订单对象此时仍返回 `open_qty() == 6`。再送入同价卖单 6，新增成交量为 0，卖单留在簿上。

| 时点 | 累计成交 | 未成交数量 | 活跃余量 | 已撤数量 |
| --- | ---: | ---: | ---: | ---: |
| 撤单前 | 4 | 6 | 6 | 0 |
| 撤单后 | 4 | 6 | 0 | 6 |

**取舍**　适配器同时读取订单状态、成交回调和在簿情况。保留原字段以便追溯，再按业务定义计算活跃余量。对照第三方实现时，先手算小案例，确认双方对同一字段的解释一致。

### 写入成功，回执丢了，重试该返回什么？

[SQLite 实验](../experiments/sqlite-check/result.txt)用一个累加器隔离这个问题。先写 A 加 10，再让子进程处理 B 加 7。每个退出点独立重复 5 次，采用单写者、WAL 和 `synchronous=FULL`。

| 子进程退出点 | 重开数据库后的值 | 重试 B 的处理 | 重试结果 |
| --- | ---: | --- | --- |
| 更新后、提交前 | 10 | 重新写入 | 第 2 笔，累计 17 |
| 提交后、回执前 | 17 | 复用原记录 | 第 2 笔，累计 17 |

更有区分度的一次检查发生在写入 C 加 4 之后。此时累计值为 21，重试 B 仍应返回当时的 17。把同一请求 B 改成加 8，则应报告载荷冲突。10 次试验均符合预期。

**取舍**　拟将请求唯一键、载荷、原始结果和恢复进度放入同一事务。提交成功再确认，内存已变更但提交失败时停流重建。MCAP 从已提交记录导出，恢复时只认一份提交进度。这组实验未覆盖提交中断、断电、多写者或外部消息投递。

## 哪些工作已有先例？

从[五类问题的选型手记](research.md)中挑出三个直接相关的实现，逐一对照它们的测试和这里的反例。

| 参考实现 | 值得借鉴的地方 | ReplayDelta 还要回答的问题 |
| --- | --- | --- |
| [Quant Systems Lab 的差分测试](https://github.com/div0rce/quant-systems-lab/blob/5d530a815087ba8d291c5362299b1c6f92502c98/docs/differential_testing.md)和[失败输入缩减](https://github.com/div0rce/quant-systems-lab/blob/5d530a815087ba8d291c5362299b1c6f92502c98/docs/adr/0004-deterministic-shrinker.md) | 用独立实现交叉检查，缩短失败序列 | 如果两边共享了错误的字段映射，哪条独立规则能检出？ |
| [Desync Doctor 的字段比较](https://github.com/KanadeK/desync-doctor/blob/fa27e836d9ea2b282df95f8aad7d433d28ef193c/src/diff.js)和[缩减测试](https://github.com/KanadeK/desync-doctor/blob/fa27e836d9ea2b282df95f8aad7d433d28ef193c/test/shrink.test.js) | 把仿真偏差定位到字段，保留故障 | 缩减后若原来的 FIFO 错误变成了拒单，怎样识别故障已变？ |
| [exchange-core 的恢复测试](https://github.com/exchange-core/exchange-core/blob/3380252a9669896982ef04e8956d93040535a3d5/src/test/java/exchange/core2/tests/util/JournalingTestsModule.java#L51-L96) | 对照原始执行与恢复执行的状态 | 如果终盘相同，成交顺序是否也相同？ |

## 性能数字如何才有可比性？

本页只记录功能实验。C++ 探针使用 Windows x64、MSVC 19.44、C++20 Release 和合成数据。累加器使用 Python 3.13.14 与 SQLite 3.50.4，独立于 C++ 订单簿。

后续拟分开测量两条路径。内存路径从已解码命令计到生成成交记录，用于比较容器和分配策略。可恢复路径从请求入队计到提交后回执，同时报告吞吐、P99 延迟、拒绝数和积压量。每次比较都要固定输入分布、硬件、构建选项和预热条件。只有剖析确认瓶颈后，才考虑增加队列或并行执行独立案例。
