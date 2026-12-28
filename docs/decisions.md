# Business decisions · 业务处置

**先看整批结论，再看每单处置。** 对同一检查点的同意与拒绝分支，验收器只给一条整单建议。举例来说，同意分支实收两笔、拒绝分支零笔，流程可能报告成功。请先按业务单号对账，查明两笔的实际状态，再决定是否重试。保留旧版的建议只适用于尚未执行的任务，无法撤销已经产生的业务动作。

Open the offline `report.html` from [independent acceptance](acceptance.md). Filter the work list by next step or search for a public business reference, case ID or reason. Select a reference to open just its related checks. Clear the case filters to return to the complete run. The work list and case filters are independent. Printing includes every page matching each current filter.

## Associate a task without disclosing its original ID

Optionally put a public `business_id` **beside** `id` in a plan case. Add it before pinning the plan. Use an opaque alias, e.g. `CRM-104`, and keep the mapping to a real order in the receiver's private system.

```json
{
  "id": "retry-after-commit",
  "business_id": "CRM-104",
  "input": {"request": "private-value"},
  "checks": [{"id": "one-write", "path": "/writes", "equals": 1}]
}
```

This fragment is a generic plan case. An approval case uses the same public label beside `id` with the [approval input](acceptance.md#approval-profile) and no `checks`. No extra field belongs on an evidence row. Digests bind the alias to the plan. A field inside `input`, even if named `business_id`, remains private to the evidence. Reports already expose plan, run, case and check IDs. Treat all published IDs as shared data.

- Public references are case-sensitive and must match `[A-Za-z0-9][A-Za-z0-9_.-]{0,63}`. Omit the field to display the first case ID instead.
- Each generic case is a separate item with its own optional reference. References must be unique.
- Each approval checkpoint represents one item. Its branches must use the same reference or all omit it. Reusing one reference across checkpoints or supplying inconsistent branch labels is an input error. Use distinct aliases for distinct attempts under separate checkpoints.

## Read the decision

The existing candidate verdict and exit codes still apply. In `rd.acceptance.v1`, `routes` contains one entry per item. An approval route keeps its `cases`, `both_decisions` and `disposition`. Generic routes represent individual cases. A business reference appears only when supplied.

| `next_step` | What to do |
| --- | --- |
| `RECONCILE` | Inspect the receiver ledger before any retry. Resolve missing or extra actions, a write after rejection, or a mismatched destination, content or revision. |
| `RECONFIRM` | Recover the authorization or reconfirm changed inputs. |
| `COLLECT_EVIDENCE` | Obtain missing records or cover the other required approval branch. |
| `KEEP_AND_RETEST` | Retain the passing baseline for this item while repairing and retesting the candidate. |
| `REPAIR_AND_RETEST` | Hold the item. A passing fallback was not established. Rerun the original plan after repair. |
| `REVIEW_SCOPE` | Confirm that the passing scenarios apply before considering migration. |

For approval tasks, `branches` records the case ID, decision, expected and observed effect counts, and baseline count when provided. Counts are per branch. Different branches start from independent copies. A null count means no usable count, whereas zero means a submitted empty action list. For instance, an approval may have `expected_effects: 1`, `observed_effects: 2`, and a successful baseline. The disposition can be `KEEP_BASELINE` while the immediate next step remains `RECONCILE`. An incomplete batch can likewise require reconciliation. The software never issues a delivery or authorizes a retry.

The `reasons` array identifies the candidate findings. `EXTRA_ACTIONS` means more actions were observed than allowed. The evidence alone cannot establish that a particular process ran twice. Routes can have several findings. See the related case checks to trace each finding to its branch and compare the baseline.

## Read the batch

- `triage.total` counts items, `review_required` counts items whose disposition is not `ELIGIBLE`. A plan that includes only the approval branch may return a passing candidate with an item still awaiting rejection evidence.
- `by_disposition` and `by_next_step` each partition the items. `by_reason` counts a finding at most once per item, so its totals can overlap.
- `by_relation` counts individual cases. Check `REGRESSION` and `RECOVERED` separately. An upgrade can repair one requirement and break another with no change to the overall exit code. Omitted counters equal zero.

Generic equality failures include a `difference` with kind `VALUE`, `TYPE`, `ARRAY` or `OBJECT`. For containers the report shows both sizes and the first unequal zero-based index at the checked level. Object positions use sorted keys. A missing tail starts at the shorter size. Use the check ID and original plan to locate that position privately. Deeper contents, field names, JSON Pointers and raw values are not copied. Bound violations give `BELOW_MIN` or `ABOVE_MAX`. The optional raw evidence bundle still contains full inputs and observations. Review sharing permission separately.
