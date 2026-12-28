# Independent acceptance · 独立验收

**工作流升级时，哪些旧单可以交给新版本？** 由接收方在升级前固定验收要求、必测分支和原审批回执，在私有副本中试跑，验收时只读取实际观测。没有旧版本也能判断候选是否符合要求。旧版和新版相同时，仍可能同时违规。报告中的单项结论只覆盖对应分支，操作人员应按整单分流，并另行确认生产环境的隔离、审批和投递保证。

Start with the [LangGraph exercise](../integrations/langgraph/README.md) to create and resume real local checkpoints. To review captured examples, only the native binary and files below are required.

For existing logs, [rdflow](../integrations/rdflow/README.md) can map actual inputs, workflow status and separate receiver evidence. An optional public `business_id` next to the case `id` associates a task with a receiver-approved reference. Include it **before** freezing the plan. The report exposes a `triage` summary and a `routes` list with reasons and next steps for both profiles. See [business decisions](decisions.md) for privacy and grouping rules. Each generic case is one task. An approval task can cover multiple branches.

## Review a candidate, reproduce the decision, check a repair

Run from the repository root. Use fresh output paths on each run. This example uses synthetic data with an independently recorded digest of [plan.json](../cases/approval/plan.json).

```powershell
$rd = "./build/replaydelta.exe"
$d = "cases/approval"
$pin = "746210ff5d67096d030129ae8fe5f7b74e087f597c7e4c230a8ceb7e374a3c3f"
& $rd verify --plan "$d/plan.json" --plan-sha256 $pin --candidate "$d/candidate.json" --baseline "$d/baseline.json" --out-dir out/review --bundle
& $rd verify --recheck out/review/bundle --plan-sha256 $pin --out-dir out/second
& $rd verify --plan out/review/bundle/plan.json --plan-sha256 $pin --candidate "$d/fixed.json" --baseline out/review/bundle/candidate.json --out-dir out/repair --json
```

On Linux and macOS use `./build/replaydelta` and the same arguments. Expected exits are **11, 11, 0**. Open each `report.html` offline, or consume `report.json` with schema `rd.acceptance.v1`. The first report finds three different outcomes.

| Pending task | What the receiver learns | Next step |
| --- | --- | --- |
| locked | Both decisions satisfy the original receipt. | Consider migration. |
| updated | Only the new code sends R18 when R17 was approved. | Keep the tested baseline for this task if routing is possible. |
| reused | Both builds send different bytes under the approved revision number. | Hold the task, recover the original bytes, then retest. |

The second command recalculates the verdict from captured evidence. It never starts a workflow. The third command uses a **new observation** against the **same plan**. The two failed branches should now show `RECOVERED`. A fresh graph execution needs a trusted backup and a graph factory, both kept outside the evidence bundle. No command publishes, approves or migrates a task.

## What the receiving team controls

1. Before evaluating builds, choose the scenarios and observations, label a plan revision and retain the SHA-256 of the exact UTF-8 file **outside** the delivery. Preserve line endings and the final newline. Labels must be nonempty strings without control characters. Keys are unique, including after JSON escape decoding. Inputs are JSON objects.
2. Observe each side independently. Bind every run to the plan ID, revision and digest. Submit each planned case exactly once with its captured input. Extra, duplicate and absent cases cannot yield a passing batch. Order in the evidence is immaterial. Inputs use exact JSON comparison, including all keys and ordered arrays. JSON numbers are compared by value with the core decimal implementation.
3. Run `verify` against the candidate. A baseline is optional. A well-formed but failing baseline does not veto a passing candidate. Invalid documents, unsupported fields at closed schema levels, or an unreadable supplied baseline are invocation errors.
4. Review the batch, task routes and individual checks. Keep the original plan for a repair. A new requirement or snapshot needs a new review. No baseline result can substitute for the receiver's own requirements.

### Generic profile

This small plan allows changes to fields outside the specified observations. An equality check on a whole object also checks every nested field. For a narrow commitment, name the leaf.

```json
{
  "schema_version": "rd.plan.v1", "id": "dispatch", "revision": "1", "profile": "generic",
  "cases": [{
    "id": "retry", "input": {"request": "r1"},
    "checks": [
      {"id": "destination", "path": "/received/0/to", "equals": "team-A"},
      {"id": "one-write", "path": "/writes", "min": 1, "max": 1}
    ]
  }]
}
```

Each case needs unique check IDs and at least one check. Paths are JSON Pointers rooted at `observed`, starting with `/`. Use `~0` for a tilde and `~1` for a slash. Choose a non-null `equals` value or inclusive numeric `min`, `max` or both. A missing or null observation and a nonnumeric bound measurement are unknown. Numeric strings are never coerced. Empty arrays and zero are observable values. The [recovery example](../cases/acceptance_recovery/README.md) checks fill ownership as well as duplicate delivery.

### Evidence for either profile

Replace the digest placeholder with the lowercase SHA-256 of the exact plan bytes. Each side has its own file. Set `complete` to true only after collection has finished.

```json
{
  "schema_version": "rd.evidence.v1", "plan_id": "dispatch", "revision": "1",
  "plan_sha256": "<64 lowercase hex digits>", "run_id": "new-build", "complete": true,
  "cases": [{
    "id": "retry", "input": {"request": "r1"},
    "observed": {"received": [{"to": "team-A"}], "writes": 1}
  }]
}
```

The native verifier accepts a fixed schema for envelopes, case rows and check definitions. Domain-specific input and observed fields belong inside their respective objects. It does not accept a producer's top-level verdict. Extra observed fields do not relax checks.

### Approval profile

Use `profile: "approval"` and omit `checks`. See the complete [plan](../cases/approval/plan.json) and [evidence](../cases/approval/candidate.json). For each paused job freeze the checkpoint identifier, decision (`approve` or `reject`) and original receipt with the revision, SHA-256 of the exact displayed content bytes and recipient. Use explicit `receipt: null` for an unrecoverable original. Never rebuild consent from the current draft. The LangGraph adapter additionally binds the backup digest and interrupt ID.

| Planned decision | Terminal status | Independently observed `effects` |
| --- | --- | --- |
| approve | done | Exactly one action matching all three receipt fields |
| reject | declined | An observed empty array |

Pending work, missing effects, missing identity fields and an unavailable receipt leave evidence gaps. A completed approval with an observed empty array fails. A rejection with any delivery fails. A successful status cannot hide a duplicate, rewritten content or a recipient change.

`cases` gives branch results. `routes` groups the case IDs for a pending checkpoint. All fields except the planned decision must agree within that checkpoint. An approval-only retry check may pass its own plan, while its route still requests the missing rejection test. Require both branches **in the plan** when gating migration. No verifier can discover an omitted requirement on the receiver's behalf.

| Route | Action |
| --- | --- |
| ELIGIBLE | Both decisions are covered and all planned candidate checks for this task passed. |
| KEEP_BASELINE | The candidate failed and the baseline passed all required branches for this task. |
| HOLD | The candidate failed and no fully passing baseline was proved for the task. |
| RECONFIRM | Recover the original authorization or reconfirm changed conditions. |
| NEED_EVIDENCE | Complete the observations or decision coverage before choosing a build. |

A route is a review recommendation. If the deployment cannot split tasks, keep the batch blocked until all required tasks are resolved.

## Automation and handoff

| Exit | Candidate verdict | Meaning |
| --- | --- | --- |
| 0 | PASS | Every required observation meets the plan. |
| 11 | FAIL | At least one check failed with no outstanding binding or evidence gap. |
| 12 | UNKNOWN or CHANGED | Required evidence is incomplete, or the requirement, digest or input changed. |
| 2 | Error | Invalid invocation, malformed contract, invalid bundle or I/O failure. |

Only zero is a passing gate. In a mixed batch `CHANGED` takes precedence over `UNKNOWN`, then `FAIL`, then `PASS`. Check-level failures stay visible. Review run-level issues in addition to the per-case counts. Baseline relationships are `BOTH_PASS`, `BOTH_FAIL`, `REGRESSION`, `RECOVERED`, `UNRESOLVED` or `CANDIDATE_ONLY`. Comparison commands retain [their own verdict model](design.md).

- **Default** produces a summary JSON and bilingual offline HTML. They retain IDs, labels, digests and findings. Choose nonsensitive identifiers. They exclude raw inputs and observations and cannot be replayed alone. `--json` also writes the summary to stdout.
- **Explicit export** with `--bundle` copies complete inputs into `bundle/` with fixed names `plan.json`, `candidate.json`, optional `baseline.json`, and `manifest.json` (`rd.bundle.v1`). Share only if all of that material is authorized. Keep reports outside the bundle. The destination must be new or empty. Check the command exit before reading a report.
- **Recheck** verifies file membership and bytes, then runs the native policy again. A saved pin is retained when provided in the manifest, reported as `recorded_pin_only` if no independent pin was supplied. Supply `--plan-sha256` separately to check the receiver's copy. A conflicting recorded pin is an error. Hashes detect changes relative to a trusted reference. Anyone who can replace the whole bundle can rewrite its manifest. A plan digest cannot establish that a producer observed the real external effects.
- **Scope** covers only the declared cases and observations. A trusted collector and separately controlled evidence remain necessary. For external-command trace minimization, see [preserving one incident](incident-reduction.md). Acceptance summaries cannot be exported as TraceDesk comparison reports.
