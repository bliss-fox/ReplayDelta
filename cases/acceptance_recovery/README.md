# Do fills still belong to the right orders after restart? · 重启后成交还属于原订单吗？

This synthetic example uses `verify` with the `generic` profile. The plan records simulated execution receipts and the expected ledger state. Each evidence file represents a separate observer reading the ledger and journal after restart. All observations are hand-written fixtures. The example runs offline without a database or exchange.

本示例使用 `generic` 计划和 `verify` 命令。计划列出模拟成交回报及预期账本结果，每份证据模拟独立观察方在重启后读取账本和记账流水。所有观测均为手写样例，全程离线，无需数据库或交易所。

| Check / 核对项 | Baseline / 旧版 | Candidate / 候选 | Fixed / 修复后 |
| --- | --- | --- | --- |
| A and B each fill 3 units. Who owns a1 and b1? / A、B 各成交 3，成交号归谁？ | a1 → B, b1 → A | a1 → B, b1 → A | a1 → A, b1 → B |
| C receives c1 twice across restart. How many postings? / C 的同一笔 c1 在重启后重送，共记几次？ | 1 × 2 | 2 × 2 | 1 × 2 |

Both versions show the right totals for A and B. The nested equality check on `/ledger/fills` catches the shared ownership error. For C, the plan bounds the journal count at exactly one and checks that the ledger contains two units.

旧版与候选的 A、B 成交总量均正确。对 `/ledger/fills` 进行嵌套对象相等检查，能发现两版都记错了成交归属。对于 C，计划把流水条数上下界都设为 1，并核对账本成交量等于 2。

## Run from this directory · 在本目录运行

Use the CLI on your PATH and fresh output directories. The digest covers the exact UTF-8 bytes of [plan.json](plan.json), including LF line endings.

将命令行程序放入 PATH，使用全新的输出目录。摘要覆盖 [plan.json](plan.json) 的完整 UTF-8 字节，包括 LF 换行。

```sh
replaydelta verify --plan plan.json --plan-sha256 e3739efd5d72f64347db00ad4f9966268ef1f6a40b5bc043c53108050f9b0e98 --baseline baseline.json --candidate candidate.json --out-dir out/broken
replaydelta verify --plan plan.json --baseline candidate.json --candidate fixed.json --out-dir out/fixed
```

1. Expect `FAIL` (11). Open `out/broken/report.html` to see both versions fail ownership and only the candidate fail redelivery. Omitting the baseline still yields `FAIL`.<br>
   预期 `FAIL`（11）。打开 `out/broken/report.html`，成交归属为两侧违规，重送记账为新增违规。省略基线仍会验收失败。
2. Expect `PASS` (0). With the broken candidate as baseline, both cases show `RECOVERED` in `out/fixed/report.json`.<br>
   预期 `PASS`（0）。以出错的候选为基线，两个案例均已修复。

The verdict covers these recorded observations only. In a real trial, collect the receipts and post-restart observations independently and retain the plan digest separately.

结论仅覆盖样例中的观测。实际验证时，应独立采集成交回报和重启后的观测，另行保存计划摘要。
