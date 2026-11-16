# SPDX-License-Identifier: MPL-2.0
<#
.SYNOPSIS
  Stage a self-contained CPython runtime for offline SmartTune analysis.
.DESCRIPTION
  The build host still needs Python 3.10.7 plus the pinned packages listed in
  analysis-requirements.lock. The staged runtime itself has no dependency on
  PATH, registry Python, WSL, or another machine's site-packages.
#>
param(
  [string]$PythonExe = "python",
  [Parameter(Mandatory = $true)][string]$Destination,
  [string]$SmartTuneRoot = ""
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version 2.0

function Fail([string]$message) {
  Write-Error "[analysis-runtime] $message"
  exit 1
}

$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\.."))
if (-not $SmartTuneRoot) {
  $SmartTuneRoot = Join-Path $repoRoot "extensions\aircraft_knowledge\vendor\smarttune"
}
$SmartTuneRoot = [System.IO.Path]::GetFullPath($SmartTuneRoot)
$Destination = [System.IO.Path]::GetFullPath($Destination)
if (Test-Path -LiteralPath $Destination) {
  Fail "destination already exists: $Destination"
}
if (-not (Test-Path -LiteralPath (Join-Path $SmartTuneRoot "smarttune\__init__.py") -PathType Leaf)) {
  Fail "vendored SmartTune source not found: $SmartTuneRoot"
}

$pythonCommand = Get-Command $PythonExe -ErrorAction SilentlyContinue
if (-not $pythonCommand) {
  Fail "Python executable not found: $PythonExe"
}
$python = $pythonCommand.Source
$probe = & $python -c "import sys,importlib.metadata as m,json; names=['numpy','scipy','pymavlink','pyulog','rich','fastcrc','lxml','markdown-it-py','mdurl','Pygments']; print(json.dumps({'version':f'{sys.version_info.major}.{sys.version_info.minor}.{sys.version_info.micro}','prefix':sys.base_prefix,'packages':{n:m.version(n) for n in names}}))"
if ($LASTEXITCODE -ne 0) {
  Fail "failed to probe analysis Python packages"
}
$info = $probe | ConvertFrom-Json
if ($info.version -ne "3.10.7") {
  Fail "analysis runtime requires CPython 3.10.7, found $($info.version)"
}
$expected = @{
  "numpy" = "2.2.6"
  "scipy" = "1.15.3"
  "pymavlink" = "2.4.49"
  "pyulog" = "1.2.4"
  "rich" = "15.0.0"
  "fastcrc" = "0.5.0"
  "lxml" = "6.1.3"
  "markdown-it-py" = "4.2.0"
  "mdurl" = "0.1.2"
  "Pygments" = "2.21.0"
}
foreach ($name in $expected.Keys) {
  if ([string]$info.packages.$name -ne $expected[$name]) {
    Fail "package $name must be $($expected[$name]), found $($info.packages.$name)"
  }
}

$basePrefix = [System.IO.Path]::GetFullPath([string]$info.prefix)
New-Item -ItemType Directory -Force -Path $Destination | Out-Null

# Copy the release interpreter only. Debug DLLs and PDBs are not part of the
# analysis runtime and would add hundreds of megabytes.
Get-ChildItem -LiteralPath $basePrefix -File |
  Where-Object { $_.Extension -in ".exe", ".dll" -and $_.Name -notmatch "_d\.(exe|dll)$" } |
  Copy-Item -Destination $Destination -Force

$pythonDll = Get-ChildItem -LiteralPath $Destination -Filter "python3*.dll" -File |
  Where-Object { $_.Name -match '^python3[0-9]+\.dll$' } |
  Select-Object -First 1
if (-not $pythonDll) {
  Fail "could not identify the staged CPython DLL"
}

function Copy-TreeFiltered([string]$source, [string]$target, [string[]]$excluded_directories) {
  if (-not (Test-Path -LiteralPath $source -PathType Container)) {
    Fail "missing runtime source directory: $source"
  }
  $source = [System.IO.Path]::GetFullPath($source)
  $target = [System.IO.Path]::GetFullPath($target)
  $longSource = if ($source.StartsWith("\\?\")) { $source } else { "\\?\$source" }
  $longTarget = if ($target.StartsWith("\\?\")) { $target } else { "\\?\$target" }
  [System.IO.Directory]::CreateDirectory($longTarget) | Out-Null
  Get-ChildItem -LiteralPath $source -Force | ForEach-Object {
    if ($_.PSIsContainer) {
      if ($excluded_directories -contains $_.Name) {
        return
      }
      Copy-TreeFiltered $_.FullName (Join-Path $target $_.Name) $excluded_directories
    } elseif ($_.Name -notmatch '^(tcl|tk).*\.dll$' -and $_.Name -ne "_tkinter.pyd") {
      $childSource = if ($_.FullName.StartsWith("\\?\")) { $_.FullName } else { "\\?\$($_.FullName)" }
      $childTarget = "\\?\$(Join-Path $target $_.Name)"
      [System.IO.File]::Copy($childSource, $childTarget, $true)
    }
  }
}

$excluded = @(
  "site-packages", "test", "tests", "__pycache__", "idlelib", "tkinter",
  "turtledemo", "ensurepip", "lib2to3", "venv", "doc", "docs"
)
Copy-TreeFiltered (Join-Path $basePrefix "Lib") (Join-Path $Destination "Lib") $excluded
Copy-TreeFiltered (Join-Path $basePrefix "DLLs") (Join-Path $Destination "DLLs") @()
Copy-Item -LiteralPath (Join-Path $basePrefix "LICENSE.txt") -Destination $Destination -Force

$sitePackages = Join-Path $Destination "Lib\site-packages"
New-Item -ItemType Directory -Force -Path $sitePackages | Out-Null
$sourceSitePackages = Join-Path $basePrefix "Lib\site-packages"
$packages = @(
  "numpy", "numpy.libs", "numpy-2.2.6.dist-info",
  "scipy", "scipy.libs", "scipy-1.15.3.dist-info",
  "pymavlink", "pymavlink-2.4.49.dist-info",
  "pyulog", "pyulog-1.2.4.dist-info",
  "rich", "rich-15.0.0.dist-info",
  "fastcrc", "fastcrc-0.5.0.dist-info",
  "lxml", "lxml-6.1.3.dist-info",
  "markdown_it", "markdown_it_py-4.2.0.dist-info",
  "mdurl", "mdurl-0.1.2.dist-info",
  "pygments", "pygments-2.21.0.dist-info"
)
foreach ($package in $packages) {
  $source = Join-Path $sourceSitePackages $package
  if (-not (Test-Path -LiteralPath $source)) {
    Fail "missing Python package payload: $source"
  }
  Copy-TreeFiltered $source (Join-Path $sitePackages $package) @(
    "__pycache__", "tests", "test", "doc", "docs", "isoschematron"
  )
}
Copy-TreeFiltered (Join-Path $SmartTuneRoot "smarttune") (Join-Path $sitePackages "smarttune") @(
  "__pycache__"
)
Copy-Item -LiteralPath (Join-Path $SmartTuneRoot "LICENSE") -Destination $sitePackages -Force
Copy-Item -LiteralPath (Join-Path $SmartTuneRoot "SMARTTUNE_SOURCE.txt") -Destination $sitePackages -Force

$pthName = [System.IO.Path]::GetFileNameWithoutExtension($pythonDll.Name) + "._pth"
@(".", "Lib", "Lib\site-packages", "DLLs", "import site") |
  Set-Content -LiteralPath (Join-Path $Destination $pthName) -Encoding ASCII

$verify = & (Join-Path $Destination "python.exe") -I -B -c "import smarttune,numpy,scipy,pymavlink,pyulog; print(smarttune.__version__,numpy.__version__,scipy.__version__)"
if ($LASTEXITCODE -ne 0) {
  Fail "staged analysis runtime failed its import verification"
}
if (($verify -join " ") -notmatch '^3\.5\.0 2\.2\.6 1\.15\.3$') {
  Fail "staged analysis runtime returned unexpected versions: $($verify -join ' ')"
}

$fileCount = (Get-ChildItem -LiteralPath $Destination -Recurse -File | Measure-Object).Count
$totalBytes = (Get-ChildItem -LiteralPath $Destination -Recurse -File | Measure-Object -Property Length -Sum).Sum
Write-Host "[analysis-runtime] DONE: $Destination ($fileCount files, $([math]::Round($totalBytes / 1MB, 1)) MiB)"
