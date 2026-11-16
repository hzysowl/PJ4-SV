# SPDX-License-Identifier: MPL-2.0
<#
.SYNOPSIS
  Build and package the aircraft product knowledge-base Windows trial.

.DESCRIPTION
  Reuses PlotJuggler's pinned Conan graph, windeployqt staging and Qt Installer
  Framework tools. It first creates a portable ZIP, then the offline installer.
  The package contains PlotJuggler 4.1.0, aircraft-knowledge 0.1.0,
  data_load_apbin 1.2.0, the default layout, templates and synthetic examples.
#>
param(
  [switch]$SkipBuild,
  [switch]$SkipConanInstall,
  [string]$BuildDir = "build",
  [string]$QtDir = "",
  [string]$IfwDir = "",
  [string]$OutDir = "",
  [string]$StageDir = "",
  [switch]$PortableOnly
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version 2.0

function Fail([string]$message) {
  Write-Error "[aircraft-trial] $message"
  exit 1
}

function Invoke-Checked([string]$file, [string[]]$arguments, [string]$label) {
  Write-Host "[aircraft-trial] $label"
  # Piping output makes Windows PowerShell wait for GUI-subsystem executables
  # such as PlotJuggler4.exe and exposes their real exit code.
  & $file @arguments | Out-Default
  if ($LASTEXITCODE -ne 0) {
    Fail "$label failed with exit code $LASTEXITCODE"
  }
}

function Assert-Within([string]$path, [string]$parent, [string]$label) {
  $full = [System.IO.Path]::GetFullPath($path)
  $root = [System.IO.Path]::GetFullPath($parent)
  $prefix = $root.TrimEnd('\', '/') + [System.IO.Path]::DirectorySeparatorChar
  if ($full -eq $root -or -not $full.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
    Fail "$label must be below $root (got $full)"
  }
}

function Resolve-RepoPath([string]$path) {
  if ([System.IO.Path]::IsPathRooted($path)) {
    return [System.IO.Path]::GetFullPath($path)
  }
  return [System.IO.Path]::GetFullPath((Join-Path $repoRoot $path))
}

$packagingRoot = $PSScriptRoot
$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $packagingRoot "..\.."))
$installerScript = Join-Path $repoRoot "packaging\installer\build_windows_installer.ps1"
$portableScript = Join-Path $repoRoot "packaging\installer\build_windows_portable.ps1"
$buildBat = Join-Path $repoRoot "build.bat"
$versionsFile = Join-Path $repoRoot "versions.env"

if (-not $OutDir) {
  $OutDir = Join-Path $repoRoot "dist\aircraft-knowledge-v0.1"
}
if (-not $StageDir) {
  $StageDir = Join-Path $OutDir "stage"
}
$BuildDir = Resolve-RepoPath $BuildDir
$OutDir = Resolve-RepoPath $OutDir
$StageDir = Resolve-RepoPath $StageDir
Assert-Within $StageDir $repoRoot "StageDir"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$appVersionLine = Get-Content -LiteralPath $versionsFile |
  Where-Object { $_ -match '^\s*PJ_APP_VERSION\s*=\s*(.+?)\s*$' } |
  Select-Object -First 1
if (-not $appVersionLine -or $appVersionLine -notmatch '^\s*PJ_APP_VERSION\s*=\s*(.+?)\s*$') {
  Fail "versions.env must define PJ_APP_VERSION and PJ_QT_VERSION"
}
$appVersion = $Matches[1]
$qtVersionLine = Get-Content -LiteralPath $versionsFile |
  Where-Object { $_ -match '^\s*PJ_QT_VERSION\s*=\s*(.+?)\s*$' } |
  Select-Object -First 1
if (-not $qtVersionLine -or $qtVersionLine -notmatch '^\s*PJ_QT_VERSION\s*=\s*(.+?)\s*$') {
  Fail "versions.env must define PJ_APP_VERSION and PJ_QT_VERSION"
}
$qtVersion = $Matches[1]
$sdkLine = Get-Content -LiteralPath (Join-Path $repoRoot "conanfile.txt") |
  Where-Object { $_ -match '^\s*plotjuggler_sdk/([0-9]+\.[0-9]+\.[0-9]+)' } |
  Select-Object -First 1
if (-not $sdkLine) {
  Fail "conanfile.txt does not pin plotjuggler_sdk"
}
$null = $sdkLine -match '^\s*plotjuggler_sdk/([0-9]+\.[0-9]+\.[0-9]+)'
$sdkVersion = $Matches[1]

if (-not $QtDir) {
  $QtDir = Join-Path $repoRoot ".qt\$qtVersion\msvc2022_64"
}
$QtDir = Resolve-RepoPath $QtDir
$windeployqt = Join-Path $QtDir "bin\windeployqt.exe"
if (-not (Test-Path -LiteralPath $windeployqt -PathType Leaf)) {
  Fail "windeployqt.exe not found at $windeployqt"
}

if (-not $SkipBuild) {
  $minimalArgs = @("--minimal")
  if ($SkipConanInstall) {
    $minimalArgs += "--skip-conan-install"
  }
  Invoke-Checked $buildBat $minimalArgs "build PlotJuggler application"
  Invoke-Checked $buildBat @("--skip-conan-install", "--target", "DataLoadAPBinPlugin") "build APBin loader"
  Invoke-Checked $buildBat @("--skip-conan-install", "--target", "AircraftKnowledgePlugin") "build aircraft knowledge plugin"
} else {
  Write-Host "[aircraft-trial] using existing build tree: $BuildDir"
}

$stagePackage = Join-Path $StageDir "packages\io.plotjuggler.application"
$payload = Join-Path $stagePackage "data"
$stageBin = Join-Path $payload "bin"
$stagePlugins = Join-Path $payload "lib\plotjuggler\plugins"
$shareDir = Join-Path $payload "share\aircraft-knowledge"
$stageMeta = Join-Path $stagePackage "meta"
if (Test-Path -LiteralPath $StageDir) {
  Remove-Item -LiteralPath $StageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $stageBin,$stagePlugins,$shareDir,$stageMeta | Out-Null

$appCandidates = @(
  (Join-Path $BuildDir "pj_app\RelWithDebInfo\plotjuggler4.exe"),
  (Join-Path $BuildDir "pj_app\Release\plotjuggler4.exe")
)
$appExe = $appCandidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if (-not $appExe) {
  Fail "plotjuggler4.exe not found under $BuildDir"
}
$stagedExe = Join-Path $stageBin "PlotJuggler4.exe"
Copy-Item -LiteralPath $appExe -Destination $stagedExe -Force

$pluginCheck = Join-Path (Split-Path -Parent $appExe) "pj-plugin-check.exe"
if (-not (Test-Path -LiteralPath $pluginCheck -PathType Leaf)) {
  Fail "pj-plugin-check.exe not found next to $appExe"
}
Copy-Item -LiteralPath $pluginCheck -Destination (Join-Path $stageBin "pj-plugin-check.exe") -Force

function Render-Template([string]$source, [string]$destination) {
  (Get-Content -LiteralPath $source -Raw) `
    -replace '__PJ_VERSION__', $appVersion `
    -replace '__PJ_RELEASE_DATE__', (Get-Date -Format 'yyyy-MM-dd') |
    Set-Content -LiteralPath $destination -Encoding UTF8
}

$installerRoot = Join-Path $repoRoot "packaging\installer"
$metaSource = Join-Path $installerRoot "packages\io.plotjuggler.application\meta"
Render-Template (Join-Path $installerRoot "config.xml") (Join-Path $StageDir "config.xml")
Render-Template (Join-Path $metaSource "package.xml") (Join-Path $stageMeta "package.xml")
Get-ChildItem -LiteralPath $metaSource -File |
  Where-Object { $_.Name -ne "package.xml" -and $_.Name -ne "installscript.qs" } |
  Copy-Item -Destination $stageMeta -Force

# Add a discovery shortcut for the knowledge-base entry while keeping the
# standard PlotJuggler shortcuts and every uninstall operation unchanged.
$installScript = Get-Content -LiteralPath (Join-Path $metaSource "installscript.qs") -Raw
$anchor = "        component.createOperations();"
$shortcut = @"
        component.createOperations();
        if (systemInfo.productType === "windows") {
            component.addOperation("CreateShortcut",
                "@TargetDir@/bin/Launch-Aircraft-Knowledge.cmd",
                "@StartMenuDir@/Aircraft Knowledge v0.1.lnk",
                "workingDirectory=@TargetDir@/bin", "iconId=0",
                "description=Launch PlotJuggler with the aircraft knowledge base");
        }
"@
if (-not $installScript.Contains($anchor)) {
  Fail "installscript.qs no longer contains the expected createOperations anchor"
}
$installScript = $installScript.Replace($anchor, $shortcut.TrimEnd())
Set-Content -LiteralPath (Join-Path $stageMeta "installscript.qs") -Value $installScript -Encoding UTF8

# Keep the installer product identity recognizable while making the trial's
# launcher and installation folder explicit.
$configPath = Join-Path $StageDir "config.xml"
$config = Get-Content -LiteralPath $configPath -Raw
$config = $config.Replace("<Name>PlotJuggler 4</Name>", "<Name>Aircraft Knowledge Trial</Name>")
$config = $config.Replace("<Title>PlotJuggler 4 installer</Title>", "<Title>Aircraft Knowledge v0.1 Trial</Title>")
$config = $config.Replace("<StartMenuDir>PlotJuggler 4</StartMenuDir>", "<StartMenuDir>Aircraft Knowledge</StartMenuDir>")
$config | Set-Content -LiteralPath $configPath -Encoding UTF8

$packagePath = Join-Path $stageMeta "package.xml"
$packageXml = Get-Content -LiteralPath $packagePath -Raw
$packageXml = $packageXml.Replace(
  "<DisplayName>PlotJuggler 4</DisplayName>",
  "<DisplayName>Aircraft Knowledge v0.1 (PlotJuggler 4.1.0)</DisplayName>")
$packageXml | Set-Content -LiteralPath $packagePath -Encoding UTF8

function Install-LocalPlugin(
  [string]$id,
  [string]$sourceDll,
  [string]$sourceManifest,
  [string]$version
) {
  if (-not (Test-Path -LiteralPath $sourceDll -PathType Leaf)) {
    Fail "plugin DLL not found: $sourceDll"
  }
  if (-not (Test-Path -LiteralPath $sourceManifest -PathType Leaf)) {
    Fail "plugin manifest not found: $sourceManifest"
  }
  $destination = Join-Path $stagePlugins $id
  New-Item -ItemType Directory -Force -Path $destination | Out-Null
  Copy-Item -LiteralPath $sourceDll -Destination $destination -Force
  Copy-Item -LiteralPath $sourceManifest -Destination (Join-Path $destination "manifest.json") -Force

  $manifest = Get-Content -LiteralPath (Join-Path $destination "manifest.json") -Raw | ConvertFrom-Json
  if ([string]$manifest.id -ne $id -or [string]$manifest.version -ne $version) {
    Fail "plugin manifest mismatch for $id (wanted $id=$version)"
  }

  & $windeployqt --dir $stageBin --release --no-translations (Join-Path $destination (Split-Path -Leaf $sourceDll))
  if ($LASTEXITCODE -ne 0) {
    Fail "windeployqt failed for $id"
  }
}

Invoke-Checked $windeployqt @(
  "--release", "--no-translations", "--compiler-runtime", $stagedExe
) "deploy Qt runtime"

$runtimeFiles = @(
  (Join-Path $BuildDir "pj_ffmpeg_bin_dirs.txt"),
  (Join-Path $BuildDir "pj_python_bin_dirs.txt")
)
$runtimeDirs = @()
foreach ($runtimeFile in $runtimeFiles) {
  if (Test-Path -LiteralPath $runtimeFile -PathType Leaf) {
    $runtimeDirs += Get-Content -LiteralPath $runtimeFile |
      Where-Object { $_ -and (Test-Path -LiteralPath $_) }
  }
}
$runtimeDirs = @($runtimeDirs | Select-Object -Unique)
foreach ($directory in $runtimeDirs) {
  Get-ChildItem -LiteralPath $directory -Filter "*.dll" -File -ErrorAction SilentlyContinue |
    Copy-Item -Destination $stageBin -Force
}

function Copy-OptionalConanRuntime([string]$pattern, [string]$label) {
  $conanHome = Join-Path $env:USERPROFILE ".conan2"
  if (-not (Test-Path -LiteralPath $conanHome -PathType Container)) {
    return
  }
  $hit = Get-ChildItem -LiteralPath $conanHome -Recurse -Filter $pattern -File -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match '\\p\\(?:b\\)?[^\\]+\\p\\bin\\' } |
    Sort-Object LastWriteTime -Descending |
    Select-Object -First 1
  if ($hit) {
    Get-ChildItem -LiteralPath $hit.Directory.FullName -Filter "*.dll" -File |
      Copy-Item -Destination $stageBin -Force
    Write-Host "[aircraft-trial] staged optional $label runtime from $($hit.Directory.FullName)"
  }
}
Copy-OptionalConanRuntime "dav1d*.dll" "libdav1d"
Copy-OptionalConanRuntime "draco*.dll" "Draco"
Copy-OptionalConanRuntime "zstd*.dll" "zstd"
Copy-OptionalConanRuntime "lz4*.dll" "LZ4"
Copy-OptionalConanRuntime "mcap*.dll" "mcap"

$pythonDll = Get-ChildItem -LiteralPath $stageBin -Filter "python3*.dll" -File -ErrorAction SilentlyContinue |
  Select-Object -First 1
if (-not $pythonDll) {
  Fail "CPython runtime was not staged"
}
$pythonSourceBin = $runtimeDirs |
  Where-Object { Test-Path -LiteralPath (Join-Path $_ $pythonDll.Name) -PathType Leaf } |
  Select-Object -First 1
if (-not $pythonSourceBin) {
  Fail "could not locate the CPython package directory for $($pythonDll.Name)"
}
foreach ($subdirectory in @("Lib", "DLLs")) {
  $source = Join-Path $pythonSourceBin $subdirectory
  if (Test-Path -LiteralPath $source -PathType Container) {
    Copy-Item -LiteralPath $source -Destination $stageBin -Recurse -Force
  } elseif ($subdirectory -eq "Lib") {
    Fail "CPython Lib/ was not found under $pythonSourceBin"
  }
}
$pythonPth = Get-ChildItem -LiteralPath $pythonSourceBin -Filter "python3*._pth" -File -ErrorAction SilentlyContinue |
  Select-Object -First 1
if ($pythonPth) {
  Copy-Item -LiteralPath $pythonPth.FullName -Destination $stageBin -Force
} else {
  $pthName = [System.IO.Path]::GetFileNameWithoutExtension($pythonDll.Name) + "._pth"
  @(".", "Lib", "DLLs", "import site") |
    Set-Content -LiteralPath (Join-Path $stageBin $pthName) -Encoding ASCII
}

$pluginOut = Join-Path $BuildDir "pj4_plugins\RelWithDebInfo"
Install-LocalPlugin "aircraft-knowledge" `
  (Join-Path $pluginOut "aircraft_knowledge.dll") `
  (Join-Path $pluginOut "AircraftKnowledgePlugin.pjmanifest.json") `
  "0.1.0"
Install-LocalPlugin "data_load_apbin" `
  (Join-Path $pluginOut "data_load_apbin.dll") `
  (Join-Path $pluginOut "DataLoadAPBinPlugin.pjmanifest.json") `
  "1.2.0"

Copy-Item -LiteralPath (Join-Path $packagingRoot "default-layout.pj4.xml") -Destination $shareDir -Force
Copy-Item -LiteralPath (Join-Path $packagingRoot "NOTICE.md") -Destination $shareDir -Force
Copy-Item -LiteralPath (Join-Path $repoRoot "extensions\aircraft_knowledge\resources\templates") `
  -Destination $shareDir -Recurse -Force
Copy-Item -LiteralPath (Join-Path $repoRoot "extensions\aircraft_knowledge\resources\examples") `
  -Destination $shareDir -Recurse -Force
Copy-Item -LiteralPath (Join-Path $repoRoot "extensions\aircraft_knowledge\README.md") `
  -Destination $shareDir -Force
Copy-Item -LiteralPath (Join-Path $repoRoot "conan.lock") -Destination $shareDir -Force
Copy-Item -LiteralPath (Join-Path $packagingRoot "Launch-Aircraft-Knowledge.cmd") -Destination $stageBin -Force

$lockHash = (Get-FileHash -LiteralPath (Join-Path $repoRoot "conan.lock") -Algorithm SHA256).Hash.ToLowerInvariant()
$commit = (& git -C $repoRoot rev-parse HEAD).Trim()
$buildInfo = @(
  "Aircraft Product Knowledge Base v0.1.0",
  "PlotJuggler=$appVersion",
  "target_sdk=$sdkVersion",
  "minimum_sdk=0.39.0",
  "Qt=$qtVersion msvc2022_64",
  "aircraft-knowledge=0.1.0",
  "data_load_apbin=1.2.0",
  "configuration=RelWithDebInfo",
  "conan_lock_sha256=$lockHash",
  "git_commit=$commit",
  "packaged_at=$((Get-Date).ToString('o'))"
)
$buildInfo | Set-Content -LiteralPath (Join-Path $shareDir "BUILD-INFO.txt") -Encoding UTF8

$stagedExe = Join-Path $stageBin "PlotJuggler4.exe"
$validationArgs = @("--validate-plugins", $stagePlugins)
Get-ChildItem -LiteralPath $stagePlugins -Recurse -Filter manifest.json | ForEach-Object {
  $manifest = Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json
  $validationArgs += "--expect-plugin"
  $validationArgs += "$($manifest.id)=$($manifest.version)"
}
Invoke-Checked $stagedExe $validationArgs "validate staged plugins"

$oldPath = $env:PATH
$smokeDiagnostics = Join-Path $StageDir "smoke-diagnostics.json"
try {
  $env:PATH = "$env:SystemRoot\System32"
  $env:QT_FORCE_STDERR_LOGGING = "1"
  $env:QT_LOGGING_RULES = "qt.qpa.mime=false"
  Invoke-Checked $stagedExe @(
    "--plugin-dir", $stagePlugins,
    "--test-data",
    "--layout", (Join-Path $shareDir "default-layout.pj4.xml"),
    "--dump-diagnostics", $smokeDiagnostics,
    "--exit-after-layout",
    "--exit-after-layout-timeout", "60"
  ) "restore packaged knowledge layout"

  if (Test-Path -LiteralPath $smokeDiagnostics -PathType Leaf) {
    $diagnostics = Get-Content -LiteralPath $smokeDiagnostics -Raw
    if ($diagnostics -match "Could not scan bundled plugins") {
      Fail "bundled plugin discovery failed in the isolated smoke profile"
    }
  }
} finally {
  $env:PATH = $oldPath
  Remove-Item Env:\QT_FORCE_STDERR_LOGGING -ErrorAction SilentlyContinue
  Remove-Item Env:\QT_LOGGING_RULES -ErrorAction SilentlyContinue
}

$portable = Join-Path $OutDir "PlotJuggler-$appVersion-Aircraft-Knowledge-v0.1.0-Windows-x64-portable.zip"
Invoke-Checked "powershell.exe" @(
  "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $portableScript,
  "-StageDir", $StageDir,
  "-OutFile", $portable
) "create portable ZIP"

$portableHash = (Get-FileHash -LiteralPath $portable -Algorithm SHA256).Hash
if ($PortableOnly) {
  Write-Host ""
  Write-Host "[aircraft-trial] portable ZIP: $portable"
  Write-Host "[aircraft-trial] portable SHA256: $portableHash"
  Write-Host "[aircraft-trial] installer skipped by -PortableOnly"
  exit 0
}

$binarycreator = $null
if ($IfwDir) {
  $candidate = Join-Path (Resolve-RepoPath $IfwDir) "binarycreator.exe"
  if (Test-Path -LiteralPath $candidate -PathType Leaf) {
    $binarycreator = $candidate
  }
}
if (-not $binarycreator) {
  $candidate = Get-ChildItem -LiteralPath $repoRoot -Recurse -Filter binarycreator.exe -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime -Descending |
    Select-Object -First 1
  if ($candidate) {
    $binarycreator = $candidate.FullName
  }
}
if (-not $binarycreator) {
  Fail "binarycreator.exe not found. Install Qt Installer Framework or pass -IfwDir."
}

$installer = Join-Path $OutDir "PlotJuggler-$appVersion-Aircraft-Knowledge-v0.1.0-Windows-x64.exe"
if (Test-Path -LiteralPath $installer) {
  Remove-Item -LiteralPath $installer -Force
}
Invoke-Checked $binarycreator @(
  "--offline-only",
  "-c", (Join-Path $StageDir "config.xml"),
  "-p", (Join-Path $StageDir "packages"),
  $installer
) "create offline installer"

$installerHash = (Get-FileHash -LiteralPath $installer -Algorithm SHA256).Hash
Write-Host ""
Write-Host "[aircraft-trial] portable ZIP: $portable"
Write-Host "[aircraft-trial] installer:    $installer"
Write-Host "[aircraft-trial] portable SHA256: $portableHash"
Write-Host "[aircraft-trial] installer SHA256: $installerHash"
