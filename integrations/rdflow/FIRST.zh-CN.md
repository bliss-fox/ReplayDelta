# 用自己的工作流做第一次验收

准备好 Python 3.10 或更新版本，将工具包中的 `rdflow.pyz` 和平台对应的 `replaydelta` 可执行文件放在一起。请使用能运行项目的同一个 Python 环境。无需单独安装 ReplayDelta 的 Python 依赖，也不用设置 PYTHONPATH。

从源码准备工具包时，先在仓库根目录运行以下命令。配置时若未找到 Python 3.10+，仍可单独使用原生验收器。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
cmake --install build --prefix build/install
```

下文用 PowerShell 演示。把路径换成刚解压的目录或构建后的 `build/install/bin`。进入独立的试验目录，避免覆盖已有文件。适配器会在当前用户权限下执行真实 Python 代码，务必只运行可信脚本。用本地替身隔离生产投递、付款、通知等动作。

## 第一步　生成一个文件

```powershell
$kit = (Resolve-Path "C:/path/to/rdflow.pyz").Path
python $kit start
```

默认生成 `accept.py`，已有同名文件时停止。若要验证审批和拒绝，改用 `python $kit start --approval`。先体验样例可用 `python $kit test --demo`。演示只验证工具是否正常工作，不生成有效验收记录。

## 第二步　编辑 accept.py

- 选一个具体业务错误和一个不受影响的对照。示例可用“旧退款条款被检索到”和“正常查询发票下载方法”。在 `gate.expect` 写下业务输入与必须达到的输出。保持要求与当前程序的回答相互独立。
- 用 `gate.challenge("refund", "prompt")` 声明故障应该影响哪个案例的哪个字段。首次验收一次只测一个明确故障。
- 修改 `observe(case_id, request, fault)`。在隔离环境运行工作流，返回两个字典，分别为实际使用的业务输入、实际观测到的结果。第一次所有案例的 `fault` 都为真，第二次都为假。用它切换真实配置、工具行为或依赖响应。不要把期望值填回观测，也不要事后修改结果制造失败。
- 对审批，`gate.approval("send", ...)` 自动生成 `send-approve` 和 `send-reject`。以提交后重试为例，声明 `gate.challenge("send-approve", "effect_count")`，再从独立的测试收件端读取全部提交记录，保留重复行。明确观察到零次用空列表，没有可靠证据用 `None`。缺失证据不能算作没有发生动作。

## 第三步　故障与修复都跑一遍

```powershell
python $kit test accept.py --out trial
```

只在新目录写入。终端先显示故障被拦截，再显示修复通过。打开 `trial/fixed/report.html` 可直接对照两次检查。只有指定检查单独失败、对照始终通过、修复项恢复通过，两次独立离线复核又能逐字节生成相同 JSON 和 HTML，才会输出 `VERIFIED` 并写入 `trial/proof.json`。如果判断不符，保留诊断文件，先查终端给出的案例和检查项，再换一个新输出目录复测。

## 以后只验收一个版本

```powershell
$pin = (Get-Content trial/plan.sha256 -Raw).Trim()
python $kit run accept.py --out candidate --plan-sha256 $pin --bundle
```

这里从本地可信试验读取摘要。对外验收时应让接收方独立保存原始计划摘要。程序会在调用 `observe` 前核对计划。单次验收禁用故障注入，返回原生退出码，0 表示通过，11 表示违约，12 表示证据不足或条件变化，2 表示执行出错。报告位于 `candidate/review/report.html`。

**隐私和信任边界**　输出目录保留真实输入和观测。按敏感数据保管，也不要运行别人交付的适配器来代替独立验收。接收已有证据包时建议使用原生 `verify --recheck`。工具可以复核判定，无法自动证明采集者可信、故障有代表性、生产操作可安全执行。
