# Replaying five open-source AI workflows

These optional probes use pinned upstream code, scripted model responses and local files or SQLite inboxes. They cover a specific workflow in each project. They do not measure model quality or real network delivery. A successful Python process can produce a **FAIL** report when a deliberately exercised condition violates the plan.

## Setup

Use Git, uv, PowerShell 7.3+ and a Release build of ReplayDelta 0.9 from this checkout. Start at the repository root in a fresh shell without service credentials. The commands use platform-specific path separators and Python locations. The probes were tested on Windows x64. Other platforms need compatible wheels and may require system libraries. Fetches and dependency installs need network access. Run only trusted code in an isolated environment. Python hooks are not a sandbox.

Run this block once, then choose any section below. To repeat a trial, use a fresh scratch directory. Keep the output outside the source trees. The trials use assertions and some intentionally stop a child process after a local commit.

```powershell
$ErrorActionPreference = "Stop"
$PSNativeCommandUseErrorActionPreference = $true
$repo = (Get-Location).Path
$examples = "$repo/examples/workflows"
$rd = if ($IsWindows) { "$repo/build/replaydelta.exe" } else { "$repo/build/replaydelta" }
$lab = (New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ("rd-" + [guid]::NewGuid()))).FullName
$env:PYTHONUTF8 = "1"
$env:LANGSMITH_TRACING = "false"
$env:LANGCHAIN_TRACING_V2 = "false"
$env:PYTHONPATH = "$repo/integrations"
& $rd --version
function Get-TrialSource($name, $project, $sha) {
    $dir = "$lab/$name"
    git init -q $dir
    git -C $dir fetch -q --depth=1 "https://github.com/$project.git" $sha
    git -C $dir -c core.longpaths=true checkout -q --detach FETCH_HEAD
    if ((git -C $dir rev-parse HEAD) -ne $sha) { throw "Wrong upstream revision" }
}
function New-TrialPython($name, $version = "3.13") {
    $dir = "$lab/env-$name"
    uv venv --python $version $dir | Out-Null
    if ($IsWindows) { "$dir/Scripts/python.exe" } else { "$dir/bin/python" }
}
```

### [DeerFlow](https://github.com/bytedance/deer-flow/tree/326409a7bbeba0035028f7bae45981203e136dfd) · clarification cards

Use the backend lockfile and the pinned source packages. The synchronous and asynchronous graphs agree on all nine rows. Inspect `deer-run/paired/report.html` for five cases where literal choices lose information on both paths.

```powershell
Get-TrialSource deer bytedance/deer-flow 326409a7bbeba0035028f7bae45981203e136dfd
$py = New-TrialPython deer
$src = "$lab/deer/backend"
$savedEnv = $env:UV_PROJECT_ENVIRONMENT
Push-Location $src
try {
    $env:UV_PROJECT_ENVIRONMENT = "$lab/env-deer"
    uv sync --frozen --no-default-groups --no-install-workspace --python 3.13
    uv pip install --python $py pytest==9.0.3 pytest-asyncio==1.3.0
    $env:PYTHONPATH = @("$repo/integrations", "$src/packages/harness", "$src/packages/extension-api", $src) -join [IO.Path]::PathSeparator
    & $py -B "$examples/deer/trial.py" "$lab/deer-run" --rd $rd
} finally {
    Pop-Location
    $env:UV_PROJECT_ENVIRONMENT = $savedEnv
    $env:PYTHONPATH = "$repo/integrations"
}
```

### [Deep Agents](https://github.com/langchain-ai/deepagents/tree/e01fa8682445afd1c7a383612f45fb20a25c6f33) · CRM skill approval

This uses the upstream test factory, provider dependencies and LangGraph SQLite saver. Compare the `review` reports under `deep-run/clean`, `at-least-once` and `idempotent`. Only the unkeyed retry should deliver twice.

```powershell
Get-TrialSource deep langchain-ai/deepagents e01fa8682445afd1c7a383612f45fb20a25c6f33
$py = New-TrialPython deep
uv pip install --python $py -r "$examples/deep/requirements.txt"
& $py -B "$examples/deep/trial.py" "$lab/deep" $repo $rd "$lab/deep-run"
```

### OpenAI Agents SDK · [0.29.0](https://github.com/openai/openai-agents-python/tree/853434bcd78ca542363ead8504d20cd56a49d011) to [0.30.0](https://github.com/openai/openai-agents-python/tree/3c8538c1937d1a5f0455bd96d39e7409d2ed3312)

Resume decisions created by the older SDK on both versions. `sdk-run/approval` should flag the same unkeyed retry twice across the two builds. `sdk-run/server` checks the sample approval server's decision mapping and repeated submissions.

```powershell
Get-TrialSource old openai/openai-agents-python 853434bcd78ca542363ead8504d20cd56a49d011
Get-TrialSource new openai/openai-agents-python 3c8538c1937d1a5f0455bd96d39e7409d2ed3312
$py = New-TrialPython sdk
uv pip install --python $py -r "$examples/sdk/requirements.txt"
& $py -B "$examples/sdk/exercise.py" --old "$lab/old" --new "$lab/new" --rd $rd --out "$lab/sdk-run"
```

### [Aider](https://github.com/Aider-AI/aider/tree/5dc9490bb35f9729ef2c95d00a19ccd30c26339c) · edit scope

Use CPython 3.12 with the project's requirements. The local `offline.py` helper sets an isolated home and uses installed LiteLLM metadata. The probe uses Aider's diff coder on temporary text files. Inspect `aider-run/review` for edits outside the requested file. Pass `--fenced` with a fresh output directory to test fenced replies separately.

```powershell
Get-TrialSource aider Aider-AI/aider 5dc9490bb35f9729ef2c95d00a19ccd30c26339c
$py = New-TrialPython aider 3.12
uv pip install --python $py --only-binary :all: -r "$lab/aider/requirements.txt" pytest==9.2.0
& $py -B "$examples/aider/exercise.py" "$lab/aider" $rd "$lab/aider-run"
```

### [Pydantic AI](https://github.com/pydantic/pydantic-ai/tree/a31ee25702510ceeacffc161a82d9d0e5ebdfadc) · deferred tools

Export runtime dependencies from the upstream lockfile and install the two local packages for their distribution metadata. Compare `pydantic-run/plain` with `pydantic-run/keyed` to see the effect of receiver-side deduplication.

```powershell
Get-TrialSource pydantic pydantic/pydantic-ai a31ee25702510ceeacffc161a82d9d0e5ebdfadc
$py = New-TrialPython pydantic
Push-Location "$lab/pydantic"
try {
    uv export --frozen --package pydantic-ai-slim --no-emit-workspace --no-dev --no-hashes --output-file "$lab/runtime.txt" | Out-Null
    uv pip install --python $py -r "$lab/runtime.txt"
    uv pip install --python $py --no-deps ./pydantic_graph ./pydantic_ai_slim
} finally { Pop-Location }
& $py -B "$examples/pydantic/exercise.py" "$lab/pydantic" $rd "$lab/pydantic-run"
```

### Check the same receiver mapping with two projects

After running both trials, [reimport.py](reimport.py) extracts the already-normalized statuses and actual inputs, rereads the closed per-case SQLite inboxes, then imports them through a single mapping. It compares every effect to the direct run and checks the final business reports. Keep the trial directory intact. These are trusted synthetic receivers with a known observation window. Production users need their own source of completed coverage, including branches with zero actions.

```powershell
& $py -B "$examples/reimport.py" "$lab/sdk-run" sdk $rd "$lab/sdk-import"
& $py -B "$examples/reimport.py" "$lab/pydantic-run" pydantic $rd "$lab/pydantic-import"
```

## Reviewing evidence

Each report directory contains `report.json`, `report.html` and a `bundle` of raw synthetic evidence. Keep scratch databases and state files private. For independent rechecks, preserve the plan digest separately and follow the [acceptance guide](../../docs/acceptance.md). The examples import the separately fetched upstream projects under their own licenses. No upstream implementation or captured run is bundled here.
