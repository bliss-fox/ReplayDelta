# First workflow check

Use Python 3.10+ and a ReplayDelta kit for your platform (`rdflow.pyz` and `replaydelta` or `replaydelta.exe` in one directory). Use the same Python environment as the workflow. No pip install of ReplayDelta, shell activation or PYTHONPATH is needed. Keep your source and output outside the kit. Run only your own trusted adapters in an isolated test environment. The kit runs Python code with your permissions.

## Generate and edit one file

```sh
python path/to/rdflow.pyz start
```

This writes **accept.py** without overwriting anything. Use `start --approval` for tasks where both approving and declining must be tested. Try `python path/to/rdflow.pyz test --demo` to practice. An untouched example requires this flag and cannot issue a proof.

1. Replace the examples with two or more real inputs. Declare the required outputs before running your project. Use `gate.expect("id", {"input_name": value}, output_name=value)` for exact checks. For approval use `gate.approval("send", "checkpoint", receipt("R1", approved_bytes, "ops"))`. It generates `send-approve` and `send-reject`.
2. Pick a known problem with one visible consequence. Declare its case ID and failing field in `gate.challenge("id", "output_name")`. For an extra write, use `gate.challenge("send-approve", "effect_count")`. Keep a second case unaffected.
3. Implement `observe(case_id, request, fault)`. Run an isolated workflow **for every call**. The first pass sets fault to True for all cases. Use it to change a real setting, input to a dependency, or tool behavior inside the workflow. The second pass sets it to False. Keep the business request and requirements identical. Return two dictionaries containing the actual consumed input and independently observed result. Do not return the expected answer or change captured data to force a failure. For async code, use a synchronous wrapper with `asyncio.run`. Import your application in the adapter or install it in this environment.
4. For approvals, independently observe the terminal state and **committed** receiver actions. Keep duplicates. An empty list means observed zero actions. Use `None` when the observation is unavailable. Never test against production delivery endpoints.

## Run the controlled test

```sh
python path/to/rdflow.pyz test accept.py --out trial
```

Use a fresh output directory. This saves **raw private input and output**. Open `trial/fault/report.html` to see the failing check, then `trial/fixed/report.html` for the recovery. The printed plan digest binds both. Exit 0 and `proof.json` require exactly the declared check to fail, every control to pass, the repaired case to recover and both offline rechecks to reproduce the JSON and HTML. A proof describes this local run. It cannot certify a trustworthy adapter, production delivery, or the business meaning of the test.

## Check a single candidate

```sh
python path/to/rdflow.pyz run accept.py --out candidate --bundle
```

This calls `observe` once per case with fault disabled. It returns the native verdict directly (0 pass, 11 fail, 12 changed or unknown, 2 error). Both modes store raw evidence. The optional bundle makes offline rechecking convenient. Save the printed plan digest in a receiver-controlled location. For an existing independent plan or another team's bundle use native `verify` with the original receiver pin. The quick commands freeze the adapter's requirements anew each invocation.

For later runs, pass `--plan-sha256 DIGEST` to either command to check the plan against a receiver-held digest before calling `observe`. If the executable is elsewhere, add `--rd /path/to/replaydelta` or set `REPLAYDELTA_EXE`. A missing field or unexpected failure should be investigated at the capture point. Fix the adapter or workflow, keep the original diagnostic folder and choose a new output path.
