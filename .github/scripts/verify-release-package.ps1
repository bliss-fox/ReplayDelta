#Requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidatePattern('^[a-zA-Z0-9_.-]+/[a-zA-Z0-9_.-]+$')]
    [string] $Repository,

    [Parameter(Mandatory)]
    [ValidatePattern('^v[0-9]+\.[0-9]+\.[0-9]+$')]
    [string] $ReleaseTag,

    [Parameter(Mandatory)]
    [ValidateSet('windows-x64', 'linux-x64', 'macos-arm64')]
    [string] $Platform,

    [Parameter(Mandatory)]
    [string] $WorkDirectory
)

$ErrorActionPreference = 'Stop'
# The bundled demo intentionally returns 11. Check every native exit code explicitly.
$PSNativeCommandUseErrorActionPreference = $false
$work = (New-Item -ItemType Directory -Path $WorkDirectory).FullName
$package = "replaydelta-$ReleaseTag-$Platform"
$windowsPackage = $Platform -eq 'windows-x64'
$archive = $windowsPackage ? "$package.zip" : "$package.tar.gz"
$archivePath = Join-Path $work $archive

# The commits API peels annotated tags to the same commit used at build time.
$commit = gh api "repos/$Repository/commits/refs/tags/$ReleaseTag" --jq '.sha'
if ($LASTEXITCODE -ne 0 -or $commit -cnotmatch '^[a-f0-9]{40}$') {
    throw "Could not resolve $Repository tag $ReleaseTag to a commit"
}
gh release download $ReleaseTag --repo $Repository --dir $work --pattern $archive --pattern SHA256SUMS.txt
if ($LASTEXITCODE -ne 0) { throw "Failed to download $archive and SHA256SUMS.txt" }

$digests = @(foreach ($line in Get-Content -LiteralPath (Join-Path $work 'SHA256SUMS.txt')) {
    if ($line -cnotmatch '^([a-fA-F0-9]{64}) [ *](.+)$') { throw 'Malformed SHA256SUMS.txt entry' }
    if ($Matches[2] -ceq $archive) { $Matches[1] }
})
if ($digests.Count -ne 1) { throw "Expected exactly one SHA256SUMS.txt entry for $archive" }
$actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $archivePath).Hash
if ($actual -ne $digests[0]) { throw "SHA-256 mismatch for $archive" }
Write-Host "Verified $archive SHA-256 $actual"

if ($windowsPackage) {
    Expand-Archive -LiteralPath $archivePath -DestinationPath $work
} else {
    tar -xzf $archivePath -C $work
    if ($LASTEXITCODE -ne 0) { throw "Failed to extract $archive" }
}

$root = Join-Path $work $package
$cli = Join-Path $root ($windowsPackage ? 'bin/replaydelta.exe' : 'bin/replaydelta')
$version = $ReleaseTag.Substring(1)
$banner = & $cli --version
if ($LASTEXITCODE -ne 0 -or $banner -cne "ReplayDelta $version ($($commit.Substring(0, 12)))") {
    throw "Unexpected version for $ReleaseTag at $commit, got '$banner'"
}
Write-Host $banner

$demo = Join-Path $root 'share/replaydelta/cases/generic_jsonl_demo'
$output = Join-Path $work 'smoke'
& $cli diff "$demo/baseline.jsonl" "$demo/candidate.jsonl" --rules "$demo/rules.json" --out-dir $output
if ($LASTEXITCODE -ne 11) { throw "Expected demo exit 11, got $LASTEXITCODE" }
$report = Get-Content -LiteralPath (Join-Path $output 'report.json') -Raw | ConvertFrom-Json
if ($report.verdict -cne 'RULE_VIOLATION' -or $report.exit_code -ne 11 -or
    $report.tool_version -cne $version -or $report.git_commit -cne $commit) {
    throw "Unexpected demo verdict or build identity in $output/report.json"
}
Write-Host "Verified $Platform release $ReleaseTag at $commit"
exit 0
