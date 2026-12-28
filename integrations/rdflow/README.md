# rdflow · Import a workflow export

To run a real workflow from a small Python adapter, start with [First workflow check](FIRST.md) or [中文指南](FIRST.zh-CN.md). The commands below import **existing** logs and retain the original CLI flags.

Use a frozen plan, a saved run and an independent receiver log to check what happened after approval. The collector requires only Python 3.10+ and the standard library. It reads local files. The C++ executable makes the acceptance decision.

## Try the frozen example

Run from the repository root with a built CLI. The [synthetic notice](../../cases/workflow_capture/plan.json) has one approval and one rejection for the same checkpoint. The displayed body is the UTF-8 text `Maintenance starts at 09:00 UTC.` without a newline. The example plan uses LF endings and a final newline. Keep the supplied plan digest separate from incoming evidence.

```powershell
$env:PYTHONPATH = (Resolve-Path integrations).Path
$d = "cases/workflow_capture"
$rd = (Resolve-Path build/replaydelta.exe).Path
$out = Join-Path ([IO.Path]::GetTempPath()) ("rd-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out | Out-Null
$pin = "242c129937f49dbf9b55e34e9ef6d3fa3757acd173ae8a49077bc5ab93056b22"
python -B -m rdflow --plan "$d/plan.json" --plan-sha256 $pin --mapping "$d/mapping.json" --source "$d/source.json" --receipts "$d/receipts.json" --out "$out/run.json" --rd $rd --out-dir "$out/review" --bundle
& $rd verify --recheck "$out/review/bundle" --plan-sha256 $pin --out-dir "$out/second"
```

Both commands return **0**. Open `review/report.html` or inspect `review/report.json`. Task `NOTICE-17` is eligible for review with one committed action after approval and zero after refusal. The public `business_id` belongs on both plan cases, outside `input`. Keep private identifiers out of public labels.

For evidence only, omit `--rd`, `--out-dir` and `--bundle`. A zero exit then means conversion succeeded. For verification, specify the executable and a fresh report directory. Optional `--baseline` takes existing evidence. Native exits are 0 for pass, 11 for failed checks, 12 for insufficient evidence or changed conditions, and 2 for errors. Use fresh evidence paths. Export a raw bundle only if the plan and run data can be shared.

## Map existing data

- The [source](../../cases/workflow_capture/source.json) contains `plan_sha256`, `run_id`, `complete` and `records`. The [mapping](../../cases/workflow_capture/mapping.json) selects each record's actual case ID, complete input object and observations. Missing required ID or input paths raise an error. Missing projected fields remain absent. Only a confirmed complete run can pass.
- Use JSON Pointers such as `/result/state`. Escape `~` as `~0` and `/` as `~1`. The extension `/steps/*/name` projects names in array order. Optional `statuses` maps source strings to `done`, `declined` or `pending`. Unmapped statuses are pending.
- Approval requires a **separate** receiver export. Do not map `effects` from the workflow. A [JSON receiver log](../../cases/workflow_capture/receipts.json) uses kind `http` or `tool`, the same run and plan pin, overall completion, and per-case completion with an `events` array. Map `committed`, `revision`, `recipient` and `content_sha256` from each event. Require an explicit boolean true for each commit. HTTP acceptance alone cannot establish delivery. An observed empty array after rejection is meaningful. A missing group is insufficient evidence.
- Generic plans can omit `receipts` and `--receipts` and project only the observations checked by the plan.

### SQLite receiver

Replace the entire mapping's `receipts` value with `{"kind":"sqlite"}` and pass `--receipts` a closed, standalone SQLite snapshot without journal, WAL or SHM sidecars. The collector opens it read-only with two fixed queries. Provide these tables or equivalent views.

```sql
CREATE TABLE rd_coverage (
  plan_sha256 TEXT, run_id TEXT, case_id TEXT, complete INTEGER,
  PRIMARY KEY (plan_sha256, run_id, case_id)
);
CREATE TABLE rd_effects (
  plan_sha256 TEXT, run_id TEXT, case_id TEXT,
  revision TEXT, recipient TEXT, content_sha256 TEXT
);
```

Record coverage for every case, including those with zero actions. Use `complete = 1` only after the observation window closes. Include one row per committed effect. Preserve duplicate rows. Both queries select the requested plan and run.

## Python API

```python
import json
from pathlib import Path
from rdflow import Review, collect

def review_export(folder, receiver_pin, fresh_output, executable):
    src, out = Path(folder), Path(fresh_output)
    review = Review.load(src / "plan.json", receiver_pin)
    mapping = json.loads((src / "mapping.json").read_bytes())
    run = collect(review, mapping, src / "source.json", out / "run.json",
                  receipts=src / "receipts.json")
    return review.verify(executable, run, out / "review")
```

For a new experiment, create cases with `approval_cases` and `receipt`, then call `Review.freeze` **before** running the builds. Store `review.pin` under receiver control. For trusted offline callbacks, `review.capture(path, run_id, observe, repeats=2)` expects `observe(case)` to return the actual input and observed object. Repeated runs must agree. Use `review.record` for precollected rows. `FileSnapshot` compares files before and after a trial. `Inbox` is an isolated test sink with a private table, separate from the receiver export schema above.

**Trust boundary.** A digest binds bytes to a known reference. It cannot authenticate a producer, prove that a collector recorded every action or validate a mapping's business meaning. Retain the original pin, source, receiver log and reviewed mapping independently. A bundle recheck evaluates the projected evidence without rerunning collection. Keep callback code, model calls and production tools isolated from untrusted data.
