param(
  [ValidateSet("Release", "Debug")][string]$Config = "Release",
  [ValidateSet("Ninja", "VS2022")][string]$Generator = "Ninja",
  [string]$Preset = "",
  [string]$DepsDir = "",
  [string]$BuildDir = "",
  [switch]$ConfigureOnly,
  [switch]$Build,
  [switch]$Test
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

if ([string]::IsNullOrWhiteSpace($DepsDir)) {
  $DepsDir = Join-Path $RepoRoot "third_party\deps"
} elseif (-not [System.IO.Path]::IsPathRooted($DepsDir)) {
  $DepsDir = [System.IO.Path]::GetFullPath((Join-Path (Get-Location).Path $DepsDir))
}
$DepsDirCmake = $DepsDir.Replace('\', '/')

function Find-VsWhere {
  $defaultPath = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
  if (Test-Path -LiteralPath $defaultPath) {
    return $defaultPath
  }
  $cmd = Get-Command vswhere.exe -ErrorAction SilentlyContinue
  if ($null -ne $cmd) {
    return $cmd.Source
  }
  throw "找不到 vswhere.exe / Could not locate vswhere.exe at '$defaultPath' or on PATH."
}

function Import-VcVars64 {
  $vswhere = Find-VsWhere
  $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($vsPath)) {
    throw "未找到包含 VC++ x64 工具链的 Visual Studio 安装 / Failed to locate Visual Studio installation with VC.Tools.x86.x64."
  }
  $vsPath = ($vsPath | Select-Object -First 1).Trim()
  $vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
  if (-not (Test-Path -LiteralPath $vcvars)) {
    throw "vcvars64.bat 不存在 / vcvars64.bat not found at '$vcvars'."
  }

  $envLines = & cmd.exe /d /c "call `"$vcvars`" >nul && set"
  if ($LASTEXITCODE -ne 0) {
    throw "执行 vcvars64.bat 失败 / Failed to activate vcvars64.bat at '$vcvars' (exit code $LASTEXITCODE)."
  }
  foreach ($line in $envLines) {
    $eqIdx = $line.IndexOf('=')
    if ($eqIdx -gt 0) {
      $name = $line.Substring(0, $eqIdx)
      $value = $line.Substring($eqIdx + 1)
      [System.Environment]::SetEnvironmentVariable($name, $value, 'Process')
    }
  }
}

Import-VcVars64

if ([string]::IsNullOrWhiteSpace($Preset)) {
  if ($Generator -eq "Ninja") {
    $Preset = if ($Config -eq "Debug") { "win-x64-ninja-debug" } else { "win-x64-ninja-release" }
  } else {
    $Preset = "win-x64-vs2022"
  }
}

$effectiveBuildDir = $BuildDir
if ([string]::IsNullOrWhiteSpace($effectiveBuildDir)) {
  $presetsJsonPath = Join-Path $RepoRoot "CMakePresets.json"
  if (Test-Path -LiteralPath $presetsJsonPath) {
    $presetsObj = Get-Content -LiteralPath $presetsJsonPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $matchedPreset = $presetsObj.configurePresets | Where-Object { $_.name -eq $Preset } | Select-Object -First 1
    if ($null -ne $matchedPreset -and -not [string]::IsNullOrWhiteSpace($matchedPreset.binaryDir)) {
      $effectiveBuildDir = $matchedPreset.binaryDir.Replace('${sourceDir}', $RepoRoot).Replace('/', '\')
    }
  }
  if ([string]::IsNullOrWhiteSpace($effectiveBuildDir)) {
    $effectiveBuildDir = Join-Path $RepoRoot ("build\" + $Preset)
  }
} elseif (-not [System.IO.Path]::IsPathRooted($effectiveBuildDir)) {
  $effectiveBuildDir = [System.IO.Path]::GetFullPath((Join-Path (Get-Location).Path $effectiveBuildDir))
}

$isMultiConfig = ($Generator -eq "VS2022") -or ($Preset -match "vs2022")

Push-Location $RepoRoot
try {
  $cmakeArgs = @("--preset", $Preset, "-DREPLAYDELTA_DEPS_DIR=$DepsDirCmake")
  if (-not [string]::IsNullOrWhiteSpace($BuildDir)) {
    $cmakeArgs += @("-B", $effectiveBuildDir)
  }
  & cmake @cmakeArgs
  if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
  }

  if ($ConfigureOnly -and (-not $Build)) {
    exit 0
  }

  $buildArgs = @("--build", $effectiveBuildDir)
  if ($isMultiConfig) {
    $buildArgs += @("--config", $Config)
  }
  & cmake @buildArgs
  if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
  }

  if ($Test) {
    $ctestArgs = @("--test-dir", $effectiveBuildDir, "--output-on-failure")
    if ($isMultiConfig) {
      $ctestArgs += @("-C", $Config)
    }
    & ctest @ctestArgs
    if ($LASTEXITCODE -ne 0) {
      exit $LASTEXITCODE
    }
  }
}
finally {
  Pop-Location
}
