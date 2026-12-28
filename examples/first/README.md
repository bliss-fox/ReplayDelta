# Reproduce five workflow checks

Each adapter deliberately introduces one fault and observes the result of a local workflow. Test inputs, deterministic model responses and a fake API keep these checks independent of production credentials.

[First-run measurements](measurements.json) record stage times and separate adapter digests for the timed originals and LF-normalized Git files. Replaying these prepared scripts verifies behavior. For a new time trial, use the [timing protocol](../../docs/first-acceptance.md) and start with the generated example in a fresh directory.

| Adapter | Upstream checkout | Expected failure in the fault run |
| --- | --- | --- |
| [autogen.py](autogen.py) | [Microsoft AutoGen](https://github.com/microsoft/autogen/tree/8390985108cb1e3881f5f7297765758d8ad2540c) | `refund/responder` · Support answers a billing ticket after a Swarm handoff. |
| [invoice.py](invoice.py) | [LlamaIndex invoice template](https://github.com/run-llama/template-workflow-extract-reconcile-invoice/tree/74792fc12acf525254508def62bf833f9493e8e9) | `retry/records` · Importing the same PDF twice creates two records. |
| [llama.py](llama.py) | [LlamaIndex Workflows](https://github.com/run-llama/llama-agents/tree/cd0e61755737746598a5cfd9a96e055e28a65ad2/packages/llama-index-workflows) | `release-approve/effect_count` · A retry commits two SQLite rows after approval. |
| [smol.py](smol.py) | [Hugging Face smolagents](https://github.com/huggingface/smolagents/tree/e31bf18292d54d7708759a6b026f88f7cf06b6cc) | `over/service` · The tool records a 501 g parcel as a letter. |
| [haystack.py](haystack.py) | [deepset Haystack](https://github.com/deepset-ai/haystack/tree/604d2963c9cbb635af8f9d08dd5cb7aeb965c596) | `refund/prompt` · BM25 surfaces a withdrawn 7-day policy instead of the current 30-day policy. |

## Run one example

Start in this directory on Windows with PowerShell 7.4+, Git and uv. Set `$kit` to the unpacked ReplayDelta kit directory containing `rdflow.pyz` and `replaydelta.exe`. Select a name from the table without the `.py` extension. Rerun the block for each project. Each run gets a fresh checkout, environment and output directory under the system temp folder. Setup needs network access. The upstream commits and invoice SDK pair are pinned. Other dependency versions may change.

```powershell
$name = 'haystack'
$kit = (Resolve-Path 'path/to/kit').Path
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$env:UV_NO_CACHE = '1'
$env:PYTHONUTF8 = '1'
$env:HF_HUB_OFFLINE = '1'
$env:HF_HUB_DISABLE_TELEMETRY = '1'
$env:HF_HUB_DISABLE_IMPLICIT_TOKEN = '1'
$env:HAYSTACK_TELEMETRY_ENABLED = 'false'

$projects = @{
    autogen  = 'microsoft/autogen', '8390985108cb1e3881f5f7297765758d8ad2540c'
    invoice  = 'run-llama/template-workflow-extract-reconcile-invoice', '74792fc12acf525254508def62bf833f9493e8e9'
    llama    = 'run-llama/llama-agents', 'cd0e61755737746598a5cfd9a96e055e28a65ad2'
    smol     = 'huggingface/smolagents', 'e31bf18292d54d7708759a6b026f88f7cf06b6cc'
    haystack = 'deepset-ai/haystack', '604d2963c9cbb635af8f9d08dd5cb7aeb965c596'
}
$repo, $sha = $projects[$name]
$work = [IO.Directory]::CreateTempSubdirectory("rd-$name-").FullName
$py = Join-Path $work '.venv/Scripts/python.exe'
$adapter = Join-Path $work 'accept.py'
$flow = Join-Path $kit 'rdflow.pyz'
Copy-Item -LiteralPath "./$name.py" -Destination $adapter
Write-Output "Working directory $work"
Push-Location $work
try {
    git init -q src
    git -C src fetch --depth 1 "https://github.com/$repo.git" $sha
    git -C src checkout --detach FETCH_HEAD
    if ((git -C src rev-parse HEAD) -ne $sha) { throw 'Unexpected checkout' }
    uv venv --python 3.12.16 .venv
    switch ($name) {
        'autogen' {
            uv pip install --python $py ./src/python/packages/autogen-core ./src/python/packages/autogen-agentchat ./src/python/packages/autogen-ext pytest pytest-asyncio
        }
        'invoice' {
            uv pip install --python $py ./src 'llama-cloud==2.4.1' 'llama-cloud-fake==0.1.1' pytest pytest-asyncio pytest-timeout
            Set-Location src  # The app resolves tests/files/test.pdf and configs/ from here.
        }
        'llama' { uv pip install --python $py ./src/packages/llama-index-workflows }
        default { uv pip install --python $py ./src }
    }
    & $py $flow test $adapter --out "$work/trial"
    & $py $flow run $adapter --out "$work/candidate" --bundle
} finally {
    Pop-Location
}
```

Expect one failing check in `trial/fault/report.html`, all checks passing in `trial/fixed/report.html`, and `VERIFIED` in `trial/proof.json` after two offline rechecks. The single candidate should pass in `candidate/review/report.html`. Keep outputs private because they contain raw inputs and observations.

The invoice adapter uses the upstream fake service. Its import of the SDK's `File` type requires the compatible version pair above. For an optional AutoGen Swarm test, run this immediately after the AutoGen example.

```powershell
Push-Location $work
try {
    uv pip install --python $py asyncio_atexit openai tiktoken aiofiles docker jsonref
    & $py -m pytest -p no:cacheprovider -q src/python/packages/autogen-agentchat/tests/test_group_chat.py -k swarm
} finally {
    Pop-Location
}
```
