# Reproduce a specific rule violation

One trace can contain several failures of the same rule. A smaller input might
reproduce a retry, a different request, or a fallback that ran after a required
event disappeared. Use `reduce --preserve-incident incident.json` to name the
specific failure you want to investigate. This option applies to the generic
external-command reducer.

## Example

Suppose a local workflow replay emits this candidate record. The user approved
revision 17 of request A. Resuming the request published revision 18.

```json
{"eid":"4","input":{"request":"A","event":"publish","shown":17},"route":"resume","actual":18,"wrong":1}
```

The example `rules.json` requires the replay's `wrong` flag to stay at zero.

```json
[{"id":"only_shown_revision","kind":"bounds","field":"wrong","min":0,"max":0}]
```

Save the following selector as `incident.json`. Include a stable event ID and
the facts that distinguish this occurrence from a different failure.

```json
{
  "side": "candidate",
  "rule_id": "only_shown_revision",
  "fields": {
    "eid": "4",
    "input.request": "A",
    "input.event": "publish",
    "input.shown": 17,
    "route": "resume",
    "actual": 18
  }
}
```

Replace the two example commands with your own deterministic, side-effect-free
replays. Each receives a trace and emits JSONL on stdout. The reducer runs
them many times, so keep real publishing and other external actions disabled.

```sh
replaydelta reduce --input events.jsonl --key eid --rules rules.json \
  --baseline-cmd "baseline-replay {input}" \
  --candidate-cmd "candidate-replay {input}" \
  --preserve-incident incident.json --out reduced.jsonl --out-dir evidence
```

## What the check guarantees

- The selector must have exactly the three keys shown above. The side is
  `baseline` or `candidate`, and its command must use `{input}`. The rule ID
  must identify one loaded rule. Duplicate selector keys are rejected.
- Each field path resolves on the **same violating output record**. Paths
  follow the core rule engine, including array indices such as `steps.0.id`
  and precedence for a literal top-level key containing dots. Use nonempty
  strings, booleans or numbers. Exact decimal equality permits `18.0` for
  `18`. The string `"18"` differs from both. Diff tolerances and ignored fields
  never weaken these comparisons.
- The full replay, each accepted reduction and the replay of the written
  `--out` file must all produce `RULE_VIOLATION` with exactly one matching
  violation and the same violating field. Other failures may coexist.
  Matching reads the complete side stream, even if the report omits rows.
  Unrelated, missing or ambiguous matches cannot replace the selected failure.
- Exit **11** means the selected violation reproduced. Check
  `report.json` for `reduction.reduced_verified`, `reduction.kept_original_lines`
  and `metadata.preserved_incident`. This metadata gives the original selector
  file's SHA-256, side, rule ID, violating field and one-based record index
  in the final output of that side. Keep the selector alongside the report.
  Exit **2** signals an error. A trace written before a failed final replay
  remains unverified.

## Limits

Use trusted replay programs and traces with unique JSON object keys. The
generic trace reader retains its existing parsing conventions. The check
preserves the declared evidence. It cannot prove hidden causes or the truth
of a self-reported flag. Use `--require-end-marker` to require explicit
completion from both replays, and `--dep-key` to keep related input records
together. A limited evaluation budget can leave extra records in the result.

Without this option, generic reduction keeps its existing failure signature
behavior. `--match-verdict-only` and `--orderbook-case` are incompatible with
incident selection. The native [incident tests](../tests/test_incident_reduction.cpp)
exercise the command using the local test target.
