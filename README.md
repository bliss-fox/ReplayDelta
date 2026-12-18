# ReplayDelta

**两次回放，订单簿最后都空了。第一笔成交给了谁？**

我把四笔同价、等量的合成限价单写入一份 MCAP 文件。买单 A 先写入，记录时间却晚于 B。让同一份 Liquibook 代码从空簿开始跑两次，只换读取顺序。

[![按文件顺序先读 A、再读 B，S1 与 A 成交。按记录时间先读 B、再读 A，S1 与 B 成交。两次终盘均空。](docs/order.svg)](experiments/cross-check/result.txt)

**第 1 条输入**就变了。到**第 3 条输入**，卖单 S1 才让这个变化出现在成交记录里。只验终盘会漏掉它。只验成交，又可能把输入重排误判成撮合器回归。

[读 6 行输出](experiments/cross-check/result.txt) · [查看 C++20 源码](experiments/cross-check/probe.cpp) · [在本机复现](experiments/README.md)

## 这个仓库现在有什么

ReplayDelta 是一个面向复杂系统的**确定性事件回放与行为验证引擎设计**。现有四组可独立运行的功能实验。统一的引擎、命令行和跨项目适配器还在设计阶段。

| 要查的问题 | 记录到的现象 | 源码 |
| --- | --- | --- |
| 同一份文件能保证相同输入吗？ | [第一笔成交的买方从 A 变成 B](experiments/cross-check/result.txt) | [MCAP × Liquibook](experiments/cross-check/probe.cpp) |
| 读到零条消息就是空文件吗？ | [缺索引时，时间序读取返回错误](experiments/smoke/run.log) | [队列与归档](experiments/smoke/probe.cpp) |
| 撤单后对象仍显示余量 6，这 6 还能成交吗？ | [再送一笔卖单，没有新增成交](experiments/liquibook-check/result.txt) | [订单簿](experiments/liquibook-check/probe.cpp) |
| 提交成功，回执丢了，重试会多加一次吗？ | [两个进程退出点，各 5 次重试，B 只生效一次](experiments/sqlite-check/result.txt) | [SQLite 单写者](experiments/sqlite-check/check_sqlite.py) |

## 从实验到引擎

我想让一份差异报告能回答三个递进的问题。

1. **能比较吗？** 固定初态和规则，核对每一侧实际消费的事件。文件名相同远远不够。
2. **最早在哪一步能看见差异？** 把一条输入与它产生的零到多条输出对应起来。把没有输出和记录缺失分开。
3. **哪条规则被破坏了？** 独立核算成交、在簿和撤销量。两个版本可能犯同一个错。

首个场景选用单品种模拟撮合，四条命令就能手算。后续想用 [Genesis](https://github.com/bliss-fox/Genesis) 的仿真事件检验这套方法能否跨领域使用。拟由 [TraceDesk](https://github.com/bliss-fox/TraceDesk) 把差异记录交给开发和验收者，回放本身独立于 AI。

## 设计与取舍

- [工程笔记 · 同一份归档，为什么第一笔成交换了人？](docs/engineering-notes.md)　从四组实测结果推导设计约束。
- [设计提案 · 怎样证明一次改动改变了行为？](docs/design.md)　对照一个输入完全相同、恢复后队列错位的假设案例。
- [开源选型手记 · 40 个仓库，五类问题](docs/research.md)　保留所查源码版本、各自用途与引入条件。

数据全部为合成样本。实验只覆盖列明的功能，不含实盘交易或生产性能结论。
