# 选型手记 · 40 个仓库，五类问题

[工程笔记](engineering-notes.md) · [四组实验](../experiments/) · [返回项目](../README.md)

能否定义消息顺序？崩溃恢复后，谁能证明同一条命令只生效一次？这些问题决定了我去看哪些实现。下面的链接固定到调研时的源码版本，方便重新检查当时的判断。

**阅读范围**　这里汇总候选方案和取舍。只有实验目录中列出的组合做过本地功能验证。SQLite 用的是 Python 随附的库，表中的 SQLite 源码链接只作阅读参考。各上游项目的使用条件请查同版本的许可文件。

## 撮合

| 源码快照 | 用途 | 取舍与限制 |
| --- | --- | --- |
| [enewhuis/liquibook](https://github.com/enewhuis/liquibook/tree/891f39d0cfe78f8202535da75af9a6b4480eeeaa) | 先做独立对照 | 头文件实现订单簿和成交回调。用价格时间优先的限价单子集做对照，先统一成交价、撤单与 ID 语义。 |
| [exchange-core/exchange-core](https://github.com/exchange-core/exchange-core/tree/3380252a9669896982ef04e8956d93040535a3d5) | 复用验收思路 | Java 端已有撮合、风控、快照和日志恢复。重点看恢复前后状态哈希与资金守恒，不能照搬核心延迟数字。 |
| [chronoxor/CppTrader](https://github.com/chronoxor/CppTrader/tree/d9625c83e4d592eff65281b00e3e79348d413eeb) | 协议与撮合参考 | 有 NASDAQ ITCH 处理和多种订单类型。CMake 引入额外组件，只有需要 ITCH 语义才值得评估。 |
| [div0rce/quant-systems-lab](https://github.com/div0rce/quant-systems-lab/tree/5d530a815087ba8d291c5362299b1c6f92502c98) | 相邻系统 | C++20 撮合、二进制网关、回放、OCaml 校验和失败样本缩减齐全。独立作者项目，先对照实现和反例。 |
| [aozmekik/orderbook-cpp](https://github.com/aozmekik/orderbook-cpp/tree/01c2cf874f778cbcff405a90809b966286c96634) | 双实现对照 | 用不同容器维护参考簿和优化簿，在请求后检查不变量。两实现仍共享校验逻辑，需另备手算样例。 |
| [mansoor-mamnoon/limit-order-book](https://github.com/mansoor-mamnoon/limit-order-book/tree/78e1fb0e0563388456e5030d858ef43d6407bed3) | 只看测试设计 | 快照往返测试覆盖最优价和同价排队。所查版本未找到根许可文件，不将源码纳入依赖。 |
| [nkaz001/hftbacktest](https://github.com/nkaz001/hftbacktest/tree/5f3ec40b2afb764e0fea112f941ed85523ef4e88) | 市场回放边界 | 研究排队位置、部分成交、延迟模型。历史行情驱动的假设成交和自有撮合簿要分开验证。 |
| [nautechsystems/nautilus_trader](https://github.com/nautechsystems/nautilus_trader/tree/778ffcbbcbfdb9dca65aad4bf4561e4e445f22c1) | 系统分层对照 | Rust 核心，多资产仿真及实盘接口。当前项目只需单标的、合成输入，没必要引入全平台。 |
| [databento/dbn](https://github.com/databento/dbn/tree/41758fb5d499effb63ca1ee578cf0fccd77ba77a) | 外部行情适配 | DBN 对归一化行情编码与存储。可作为输入来源，单独保留来源序号和交易所时间，不把行情深度当委托队列。 |

## 记录与恢复

| 源码快照 | 用途 | 取舍与限制 |
| --- | --- | --- |
| [sqlite/sqlite](https://github.com/sqlite/sqlite/tree/b9aa7cd007d1f14f3fd398f0ca4ac33522e27caa) | 单机正确性基线 | SQLite 管理事务、唯一键和回执。只在已提交后确认。GitHub 为镜像，本机运行版本见实验。 |
| [foxglove/mcap](https://github.com/foxglove/mcap/tree/549a592c16a0c4f5672bc659da9a57eb812c8480) | 归档和交换 | MCAP 保存多通道数据、消息索引与时间信息。C++ 可关压缩。本地试验证实文件顺序与时间顺序可不同。 |
| [meta/rocksdb](https://github.com/meta/rocksdb/tree/5152183df93bbff80ebde7840a405573ff36a20c) | 容量升级时评估 | 嵌入式键值存储。实测单库写入或恢复瓶颈之后再考虑引入，单独验证 WAL 同步与批次语义。 |
| [aeron-io/aeron](https://github.com/aeron-io/aeron/tree/9b8d761813dea02d5643b0443f3163c4f8d4d9ed) | 进程间传输与归档 | Aeron 的 IPC、UDP 与 Archive 适合跨进程录放。C++ 有归档客户端，驱动和归档服务也要部署，Cluster 又是独立层次。 |
| [LMAX-Exchange/disruptor](https://github.com/LMAX-Exchange/disruptor/tree/c871ca49826a6be7ada6957f6fbafcfecf7b1f87) | 学习发布顺序 | Java 线程间消息框架。看序号、容量、发布和等待策略。环形缓冲本身不提供持久恢复。 |
| [OpenHFT/Chronicle-Queue](https://github.com/OpenHFT/Chronicle-Queue/tree/2d1407342e10893ee69a77d92d405e85fa3a02ba) | 学习追加读取 | Java 追加队列，借鉴 appender、tailer 和按索引读取。区分开源版及商业模块，先不引入 JVM。 |
| [aeron-io/simple-binary-encoding](https://github.com/aeron-io/simple-binary-encoding/tree/55f3427ea225c35c0d973b9811b813d1c7dd4d0a) | 固定二进制协议 | SBE 能从 schema 生成 C++ 编解码器，常用代码生成工具需要 Java。协议趋稳、分配成为瓶颈后再引入。 |
| [google/flatbuffers](https://github.com/google/flatbuffers/tree/0eece1ac88cc05b524632552654a9c007227f90b) | 结构化快照 | FlatBuffers 可直接访问序列化数据。适合读多写少的快照候选，避免同一条链路同时维护多套协议。 |
| [ros2/rosbag2](https://github.com/ros2/rosbag2/tree/de2c32d9d06e75375ad8369dd3bf00632473177c) | 跨领域适配参考 | ROS 2 录制和播放支持存储插件。学习不同时间来源及 MCAP 适配，不把 ROS 变成引擎依赖。 |
| [confluentinc/librdkafka](https://github.com/confluentinc/librdkafka/tree/cfaa3fc32a5305cd9f4f055651edf117ab524857) | 有 Kafka 再接 | librdkafka 提供 C/C++ 客户端。单机演示不部署 Kafka，多分区合并顺序仍需业务定义。 |

## 并发

| 源码快照 | 用途 | 取舍与限制 |
| --- | --- | --- |
| [rigtorp/SPSCQueue](https://github.com/rigtorp/SPSCQueue/tree/cd49c7cb430fbb298d981c1793c0d46348c4c9d5) | 单生产者到单消费者 | 头文件有界队列。建议只在确有线程边界时接入，必须规定队满行为，不能直接用作多入口全局排序。 |
| [boostorg/lockfree](https://github.com/boostorg/lockfree/tree/5366341c634a087da5e215485fcdc9f9e319b03f) | 同类队列二选一 | 已有 Boost 时优先评估 spsc_queue，验证容量、元素生命周期、溢出处理，避免叠两层队列。 |
| [cameron314/concurrentqueue](https://github.com/cameron314/concurrentqueue/tree/f8ea55c7e889fe9ba009eee166283ea24a531001) | 并发采集 | 多生产者队列。项目明确不提供全局线性化语义。不同来源的权威顺序须由单独的排序点确定。 |
| [meta/folly](https://github.com/meta/folly/tree/3d7f90ec8676d0fef57f4220b5ab4bb21da3a809) | 按需选组件 | Folly 有高性能容器和并发组件，项目不保证跨提交 ABI 兼容。先避免整套依赖进入 Windows 构建。 |
| [taskflow/taskflow](https://github.com/taskflow/taskflow/tree/4d760c409a49893722b433f1f8230f032bbfb58f) | 并行跑独立样本 | 任务图适合批量回放和参数扫描。单笔命令状态转换保持顺序，不让调度器决定成交顺位。 |
| [scylladb/seastar](https://github.com/scylladb/seastar/tree/683e35c89c6ca6ecdf70e29e887af56f6de38ea8) | 高负载服务架构 | Seastar 可研究按核分片和异步 I/O。在 Linux 网络服务明确需要时再评估接入，先不改运行时。 |

## 验证与测量

| 源码快照 | 用途 | 取舍与限制 |
| --- | --- | --- |
| [catchorg/Catch2](https://github.com/catchorg/Catch2/tree/d516f21139b479f28b4feb20829e8bb77c602bda) | 推荐的测试入口 | Catch2 适合 C++ 断言、参数化场景和测试分组。与 GoogleTest 二选一。 |
| [google/googletest](https://github.com/google/googletest/tree/784e0bed096412f1ce2e623283478ad0019411a8) | 替代测试框架 | GoogleTest 与 gMock 适合已有该体系的项目。无需为一个测试集引入两个框架。 |
| [emil-e/rapidcheck](https://github.com/emil-e/rapidcheck/tree/2c3c4365aca21ef4e612768fdc95b1ce8b39a651) | 随机生成与缩减 | RapidCheck 提供命令式状态测试和失败缩减。自己写合法前置条件、参考状态与失败类别判定。 |
| [google/benchmark](https://github.com/google/benchmark/tree/7a233d1c4d1525c91e81ec05b0928694b146585a) | 核心函数微基准 | Google Benchmark 固定输入、重复试验。端到端延迟另测，别把每次循环均值当 P99。 |
| [HdrHistogram/HdrHistogram_c](https://github.com/HdrHistogram/HdrHistogram_c/tree/13a13ece0cf9246a36d8379698913fd5208e653f) | 端到端延迟分布 | HdrHistogram_c 汇总分位数并提供协调遗漏的校正接口。先定义发压方式和预期到达间隔，再决定是否校正。 |
| [wolfpld/tracy](https://github.com/wolfpld/tracy/tree/2388205c734a67141f124e3c68e8f0eb5793432e) | 找 CPU 热点 | Tracy 适合 C++ 代码区间、采样与帧分析。在诊断构建开启，基准要记录采样和埋点开销。 |
| [google/perfetto](https://github.com/google/perfetto/tree/471fda1b2d195c8577a04de7cb68c93e0a960b56) | 共享时间线 | Perfetto 可记录、分析和查询 trace。先导出现有查看器能读的时间线，观察线程等待和输入积压。 |

## 差异调试

| 源码快照 | 用途 | 取舍与限制 |
| --- | --- | --- |
| [KanadeK/desync-doctor](https://github.com/KanadeK/desync-doctor/tree/fa27e836d9ea2b282df95f8aad7d433d28ef193c) | 相邻调试原型 | 游戏场景已有逐字段差异、定位首个偏离帧与缩减输入。小型原型，借鉴测试和协议，不当成熟 SDK。 |
| [EnderCD/replay-trace-diff](https://github.com/EnderCD/replay-trace-diff/tree/93b519ca65f293034754f9396aecc277a1089abe) | 读懂最小差分器 | C# 示例处理帧缺失、输入差异、子系统状态差异。单提交样本，适合读算法和边界。 |
| [FelixMiddelhoff/ravel](https://github.com/FelixMiddelhoff/ravel/tree/34485f332477392dbb2d013b60b74d5df948ee17) | 故障模拟候选 | C++20 协程驱动确定性模拟、调度轨迹与缩减。作者注明仍处早期，种子和 API 可能变化，独立隔离验证。 |
| [rr-debugger/rr](https://github.com/rr-debugger/rr/tree/bf37051d8b5fb927e7be97d7be148bdc8349f820) | Linux 原生调试 | rr 面向进程执行记录与调试。需适配 Linux 和硬件环境，用于已经缩小的原生故障，Windows 首版无此依赖。 |
| [tigerbeetle/tigerbeetle](https://github.com/tigerbeetle/tigerbeetle/tree/d5d023ae2604145ce32c869dcae6915f3bbe32ec) | 种子化故障复现 | TigerBeetle 的 VOPR 把故障条件和随机种子纳入仿真。借鉴最小故障包，拒绝把重复跑通等同于证明。 |
| [apple/foundationdb](https://github.com/apple/foundationdb/tree/90e41d62949582e0f105406111879cc297c004af) | 虚拟时间与故障模型 | FoundationDB 的 Sim2 和 Buggify 展示可控的网络、存储与时序。只抽取与业务有关的故障边界。 |
| [OpenTTD/OpenTTD](https://github.com/OpenTTD/OpenTTD/tree/9df61d44903c1fba8e4c693da2e4e9e6742ce4f0) | 长期运行失同步 | OpenTTD 介绍失同步复现。可借鉴保存初始状态、命令和版本的排查方法，不移植游戏代码。 |
| [rerun-io/rerun](https://github.com/rerun-io/rerun/tree/803e54b161cdabd36c6cdeb4b1b2067b34758834) | 仿真可视化 | Rerun 可记录和查看多时间轴、多模态数据。适合 Genesis 诊断导出，交易一致性与业务规则仍由适配器判断。 |
