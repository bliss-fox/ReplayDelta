# Can the new graph finish yesterday's approvals?

**旧审批单升级验收。** 在隔离副本中恢复等待审批的任务，用当时实际展示的版本、内容和接收方核对本地收件记录。拒绝后不应发出，缺少原始回执则重新确认。Python 仅用于这个可选的数据采集适配器，独立验收由 ReplayDelta 原生程序执行。

This adapter handles a single pending human decision in a synchronous LangGraph graph backed by SQLite. The receiving team freezes its cases before the upgrade. Each trial starts with a private checkpoint copy and a new local outbox. The native verifier reads the resulting observations offline, with no model, running graph, Genesis or TraceDesk required.

## Try a full upgrade

Run these commands in this directory with Python 3.13 and a built ReplayDelta. Use a new scratch directory outside any repository. Change the binary path on Linux or macOS.

```powershell
$trial = Join-Path ([IO.Path]::GetTempPath()) ("rd-" + [guid]::NewGuid())
uv venv --python 3.13 "$trial-venv"
$python = "$trial-venv/Scripts/python.exe"
uv pip install --python $python -r requirements.txt
$rd = (Resolve-Path ../../build/replaydelta.exe).Path
& $python -B demo.py freeze $trial
& $python -B demo.py run $trial --rd $rd
```

The first command in the demo pauses actual tasks, stores the displayed receipts and prints the digests of three plans. The second command resumes them in a separate process. For a cross-version trial, run the freeze step using an older environment, then run the second step using the new one. Tested producers include LangGraph 1.0.5 with langgraph-checkpoint-sqlite 3.0.1 and the versions in [requirements.txt](requirements.txt).

The driver checks the following **expected** outcomes and exits successfully only if they match. Omit `--rd` to collect evidence for later verification. The driver uses the adjacent digest files for convenience in this synthetic demonstration. For real reviews, retain each printed plan digest separately under the receiver's control.

| Open this report under the trial directory | Outcome | Decision |
| --- | --- | --- |
| `review-baseline/report.html` | FAIL | Looking up the old revision still allows overwritten bytes and a changed recipient. |
| `review-candidate/report.html` | FAIL | The new logic also selects the latest revision for an old request. Inspect the reject and pinned controls. |
| `review-fixed/report.html` | PASS | The sample uses the retained original bytes and recipient. Old failures remain visible. |
| `retry/review-candidate/report.html` | FAIL | A child exits after one committed write. On restart it repeats the action. |
| `retry/review-fixed/report.html` | PASS | A unique action key prevents the duplicate in this local sink. |
| `missing/review-candidate/report.html` | UNKNOWN | The original receipt is unavailable. The trial skips dispatch. Obtain fresh approval. |

Read `routes` in `report.json` for a decision per pending checkpoint. Test both approve and reject against the same original receipt before moving a task. In the main synthetic trial the ten candidate cases represent five tasks. Two are `ELIGIBLE` (stable and pinned), one should `KEEP_BASELINE` (updated) and two are on `HOLD` (overwritten and redirected). The repaired retry trial passes its approve case but still needs rejection coverage, so its route is `NEED_EVIDENCE`.

For a portable review, run the verifier against the exported plan and run files. Obtain the original pin from the receiver over a trusted channel. The example reads the synthetic pin. This candidate deliberately returns exit 11.

```powershell
$pin = (Get-Content "$trial/plan.sha256" -Raw).Trim()
& $rd verify --plan "$trial/plan.json" --plan-sha256 $pin --baseline "$trial/baseline.json" --candidate "$trial/candidate.json" --out-dir "$trial/portable" --bundle
& $rd verify --recheck "$trial/portable/bundle" --plan-sha256 $pin --out-dir "$trial/rechecked"
```

Share only approved exports. The private database may contain raw state and never belongs in the review bundle. Even hashed evidence can disclose document identity, recipient aliases and workflow metadata. The bundle supports rechecking the observations. Running the graph again also needs the private snapshot and trusted application code.

## Connect a real paused task

Use [approval.py](approval.py) with a closed, trusted, standalone SQLite **backup** and the original receipt held by the receiver. A task must have one pending interrupt in its root thread. Assign each decision branch a separate case ID. The adapter independently validates the source database digest, checkpoint, interrupt, displayed receipt and requested branch. An absent receipt is represented by `None`. Do not reconstruct missing authorization from the latest document.

The following sketch assumes a graph whose interrupt value already contains the displayed receipt. Supply `decode=` to both calls for another payload shape. The decoder must return the canonical receipt. A complete custom graph example is in [test_approval.py](test_approval.py).

```python
from approval import Request, receipt, freeze, collect

# Capture from the trusted approval UI at the time of the original request.
shown = receipt("R17", displayed_bytes, "team-A")
cases = [Request("order-7-yes", thread_id, "approve", shown),
         Request("order-7-no", thread_id, "reject", shown)]
pin = freeze("backup.db", cases, "plan.json", plan_id="release", revision="1")

# In the candidate environment, load the receiver's original pin and cases.
def build(checkpointer, emit):
    # Route every external action to emit(revision, bytes, recipient).
    return build_offline_graph(checkpointer=checkpointer, publish=emit)

collect("backup.db", cases, "plan.json", pin, "candidate.json",
        run_id="release-2", build=build)
```

Repeat `collect` with another trusted factory and a fresh file for each baseline or repair. Case order must match the plan. The default graph expects a Boolean resume value and returns a terminal `status` of `done` or `declined`. Unfinished work stays pending. The sink computes a content digest from the bytes supplied to the action. Optional `dedup_key=` models a receiver supporting a unique key per logical effect. Use it only when that guarantee exists downstream. The test cannot prove delivery or exactly-once behavior on a real network.

The adapter disables tracing during replay. It does **not** sandbox Python code or guarantee that a factory routes every action through the test sink. Only use trusted snapshots and offline factories with live model calls, network tools, credentials and other effects removed. Run in an isolated environment. If independent observation is unavailable, withhold acceptance. Copies are per case, suitable for selected approvals rather than a large production database.

## Review one tool call in a decisions batch

`ToolApproval` supports the single-action LangChain interrupt used by Deep Agents. The adapter sends `{"decisions":[{"type":"approve"}]}` or its rejection equivalent. Use the original call ID, name and receipt from the approval boundary. This example uses a CRM tool with a single title argument. Here the destination is the tool and the revision is its contract version. Adapt the receipt to include all business-critical arguments in your workflow.

```python
from approval import Request, ToolApproval, collect, freeze, receipt

def decode(payload):
    [action] = payload["action_requests"]
    return receipt("crm-v1", action["args"]["title"].encode(), action["name"])

tool = ToolApproval("create_customer_request", original_call_id)
cases = [Request("crm-" + decision, thread_id, decision, original_receipt,
                 tool=tool, context={"on_approve": "normal"}, business_id="CRM-01")
         for decision in ("approve", "reject")]
pin = freeze("backup.db", cases, "plan.json", plan_id="crm", revision="1", decode=decode)
collect("backup.db", cases, "plan.json", pin, "candidate.json",
        run_id="candidate", build=build, decode=decode)
```

- The tool name, call ID and optional JSON `context` are frozen in the case input. On delta checkpoints the raw SQLite tuple may omit messages. Before dispatch the adapter checks the reconstructed graph state for one matching pending call. Multi-action batches, edits and direct responses are outside this profile.
- One matching successful `ToolMessage` signals completion. A structured LangChain rejection notification signals refusal. Other errors, ambiguous results and missing messages remain pending. The verifier still checks the independently committed actions. The adapter imports no Deep Agents code. Run collection inside the graph's own compatible environment. The demo pins are only for the demo.
- Optional `business_id` is **public** and goes in the plan only. Use an opaque alias beginning with an ASCII letter or digit, up to 64 characters with letters, digits, dots, underscores and hyphens. All branches at one checkpoint need the same alias, tool, receipt and context.

## Test restart after a committed action

Freeze a separate plan for the fault condition, e.g. `context={"on_approve":"exit-after-commit"}` on both branches. Pass `execute=approval.crash_and_resume` to `collect` for that plan. On approval a spawned worker exits immediately after one committed observation. The adapter checks the committed count, then resumes the same private checkpoint without submitting the decision again. Rejection runs normally. Compare two builds under the same condition. Context binds the declaration, while the experimenter is responsible for exercising that condition.

Use an importable, picklable factory and a guarded `if __name__ == "__main__":` entry point for the process trial. See [demo.py](demo.py). The graph must checkpoint approval separately before entering the action. The optional `audit={}` argument to `resume` or `crash_and_resume` records diagnostics in that dictionary. It can contain private tool responses. Keep it local. These diagnostics are omitted from exported evidence by default.

## Tests

The suite creates isolated databases and cleans them up. It includes a controlled process exit, drift checks and a custom approval graph. Set the executable path to include native verification.

```powershell
$env:REPLAYDELTA_EXE = $rd
& $python -B -m unittest -v
```
