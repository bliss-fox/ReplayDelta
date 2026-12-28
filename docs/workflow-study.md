# Workflow integration study · 五个真实工作流的复用边界

**结论**　最适合先用 ReplayDelta 的团队，已经有待审批任务、可以隔离重放的状态和可核对的收件记录。升级时，他们需要知道哪一单可以交给新版，哪一单应当先对账，以及修复后按原条件验收能否通过。

[复跑五个项目](../examples/workflows/README.md) · [只导入现有记录](../integrations/rdflow/README.md) · [阅读处置报告](decisions.md)

## 四个旧项目的同范围对照

在 Windows 本地，以 [e47ace9](https://github.com/bliss-fox/ReplayDelta/tree/e47ace9e65f7c55ebb6fc1dbbbb1d120226e0155) 为旧验收器，运行迁移前后两套实验脚本。用固定的上游版本和离线模型回答，执行真实工作流。按案例 ID 对照验收状态、两侧关系和动作观测。前后相同的 34 个主案例中，22 项通过，12 项违反预先指定的要求。**34/34 表示判断一致**，包含需要拦下来的情形。

| 试验及新脚本 | 旧 → 新，行 | 减少 | 主案例通过 | 保留的关键信号 |
| --- | ---: | ---: | ---: | --- |
| [Aider](../examples/workflows/aider/exercise.py) | 183 → 161 | 12.0% | 4/9 | 空文件编辑或重复匹配时，实际变动可能超出指定文件 |
| [DeerFlow](../examples/workflows/deer/trial.py) | 176 → 157 | 10.8% | 4/9 | 同步与异步结果相同，五组带尖括号的选项仍丢失信息 |
| [Deep Agents](../examples/workflows/deep/trial.py) | 226 → 183 | 19.0% | 5/6 | 接收端提交后中断，恢复可使同一批准产生两次写入 |
| [OpenAI Agents SDK](../examples/workflows/sdk/exercise.py) | 251 → 174 | 30.7% | 9/10 | 两个版本均有相同的重试风险，审批服务端四例均通过 |
| 合计 | 836 → 675 | 19.3% | 22/34 | 12 个失败案例可由少数共同原因触发 |

按完整适配脚本的物理行数计，含空行、注释、试验断言和 Aider 两边相同的 52 行离线辅助文件。旧脚本来自首次独立试验，未包含在历史 ReplayDelta 提交里。排除上游安装命令、依赖锁、对照审计、原生报告代码和公共库。公共维护成本单列，五个 `rdflow` 模块共 492 行，LangGraph 的适配器和演示净增 123 行。仅这四次接入尚未抵消公共层新增代码。没有测量开发人时或真实客户付费意愿。

- **Aider**　[固定主线](https://github.com/Aider-AI/aider/tree/5dc9490bb35f9729ef2c95d00a19ccd30c26339c)的九个裸编辑块各运行三次，先后比较实际文件集合和内容。另测 [#6082](https://github.com/Aider-AI/aider/pull/6082) 和 [#6117](https://github.com/Aider-AI/aider/pull/6117) 的固定快照，各恢复三例，两个相邻文件误改案例仍失败。重复和 PR 样本未加入主分母。
- **DeerFlow**　[澄清中间件](https://github.com/bytedance/deer-flow/blob/326409a7bbeba0035028f7bae45981203e136dfd/backend/packages/harness/deerflow/agents/middlewares/clarification_middleware.py#L136-L171)的两条图路径分别与原始选项比较。普通差分九例全部一致。数量检查发现四例，内容相等断言可发现五例。将模式退化为自由输入解释为零个选项，需要适配器明确判断。
- **Deep Agents**　基于[技能审批用例](https://github.com/langchain-ai/deepagents/blob/e01fa8682445afd1c7a383612f45fb20a25c6f33/libs/deepagents/tests/unit_tests/middleware/test_skill_tools.py#L361-L375)，从同一暂停状态分别同意和拒绝。普通、提交后中断、加业务键三组实收为 1/0、2/0、1/0。共享适配器处理单动作批次、调用 ID、终态与子进程中断。多动作并发不在本次覆盖内。
- **OpenAI Agents SDK**　用 [0.29.0](https://github.com/openai/openai-agents-python/tree/853434bcd78ca542363ead8504d20cd56a49d011) 生成待审批任务，在旧版和 [0.30.0](https://github.com/openai/openai-agents-python/tree/3c8538c1937d1a5f0455bd96d39e7409d2ed3312) 分别恢复。旧版也失败的案例为 `BOTH_FAIL`，不能据此断言发生版本回归。上游[恢复说明](https://github.com/openai/openai-agents-python/blob/3c8538c1937d1a5f0455bd96d39e7409d2ed3312/docs/human_in_the_loop.md#L254-L260)已讨论此类风险。

运行速度没有显示稳定改善。开发构建阶段，DeerFlow 在同一个二进制上交替三轮，整段脚本中位数为 5.124 → 5.120 秒。SDK 三轮为 13.565 → 13.947 秒。Deep Agents 单轮为 17.825 → 18.565 秒。各项目的启动、图执行和磁盘开销不同。这些数据用于观察接入代价，不适合跨项目排性能名次。

## 第五个项目能带走多少

先记录公共模块的文件摘要，再为 [Pydantic AI](https://github.com/pydantic/pydantic-ai/tree/a31ee25702510ceeacffc161a82d9d0e5ebdfadc) 写[新适配器](../examples/workflows/pydantic/exercise.py)。首次跑通时五个模块摘要完全一致。随后统一修复了可变对象、收件来源、缺失投影与阶段文件校验等问题，再跑五个项目。没有为 Pydantic AI 在公共层增加分支。

新适配器仍有 **126 行**。调用的八个公共接口均已用于 SDK 实验，覆盖计划和证据、内容摘要、审批分支、收件表、终态、故障确认和阶段管理。项目侧仍需构造 Agent、提取已验证参数、保存和还原消息、绑定调用 ID、解释工具结果、选择故障位置及业务键。没有同范围的旧适配器，无法给出这个项目的节省比例。

| 业务情形 | 普通收件端实收 | 使用业务键实收 | 第二轮处置 |
| --- | ---: | ---: | --- |
| 常规同意 | 1 | 1 | 保持通过 |
| 常规拒绝 | 0 | 0 | 保持通过 |
| 提交后进程退出，同意后恢复 | 2 | 1 | 从先对账变为修复验证通过 |
| 同一暂停任务拒绝 | 0 | 0 | 保持通过 |

使用真实的延迟工具审批、序列化消息和本地 SQLite 提交。子进程在收件后以 73 退出，父进程确认一条持久记录，再从相同历史恢复。两组唯一业务差异是接收端是否使用稳定业务键。修复组使用新的隔离收件库，原库中的重复写入仍需对账。该风险属于工作流和接收端结合处，试验没有证明上游框架存在缺陷。

### 单独验证配置导入

[同一份映射](../examples/workflows/reimport.py)分别处理 SDK 两个版本的 12 条分支和 Pydantic AI 两个接收策略的 8 条分支。从已运行的脚本保留实际输入和标准化终态，丢弃其动作列表，逐库重新读取提交，再汇总成两张 SQLite 表。**20/20 的收件动作与直接采集一致**，最终验收结论、案例、业务处置及汇总均一致。这是重复读取同一实验的交叉验证，不能再计为 20 个独立案例。

两者都用公共试验收件表，均需额外的共用导出脚本。具备兼容的运行记录和收件表时，可以只配置字段。若缺少可靠的完成标记、业务键或独立收件记录，先补观测。HTTP 和工具日志路径使用本地合成导出测试，未接生产服务。

## 证据与边界

五个固定快照分别运行了相关上游测试，Aider 38、DeerFlow 77、Deep Agents 105、OpenAI SDK 546、Pydantic AI 43，合计 809 项通过。另有 SDK 旧版 510 项、Aider 两个 PR 快照 41 和 39 项，不计入 809。没有跑这五个仓库的完整测试集。定向构造的失败不能估算线上发生率。

适合先试点的是**版本上线前的存量审批恢复验收**。按任务交付实际收件次数、需对账清单和修复复核结果。先选一个有历史任务、可隔离收件且知道业务唯一键的流程，比较接入所需人时、人工复核时间和已知事故检出率。仅有单条规则时，普通断言可能已经足够。跨版本复核、交接和重复验收才是值得继续测量的收益。
