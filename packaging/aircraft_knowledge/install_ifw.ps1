# SPDX-License-Identifier: MPL-2.0
<#
.SYNOPSIS
  Install the pinned Qt Installer Framework used by the aircraft trial package.
.DESCRIPTION
  Downloads Qt Installer Framework 4.7 from Qt's official online repository
  through curl.exe, verifies the mirror's published SHA-1, and extracts it under
  .qt/Tools/QtInstallerFramework/4.7. No Python packages are required.
#>
param(
  [string]$OutputDir = ""
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version 2.0

function Fail([string]$message) {
  Write-Error "[aircraft-ifw] $message"
  exit 1
}

$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\.."))
if (-not $OutputDir) {
  $OutputDir = Join-Path $repoRoot ".qt\Tools\QtInstallerFramework"
}
$OutputDir = [System.IO.Path]::GetFullPath($OutputDir)
$binarycreator = Get-ChildItem -LiteralPath $OutputDir -Recurse -Filter binarycreator.exe -File -ErrorAction SilentlyContinue |
  Select-Object -First 1
if ($binarycreator) {
  Write-Host "[aircraft-ifw] already installed: $($binarycreator.FullName)"
  exit 0
}

$archiveUrl = "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/tools_ifw/qt.tools.ifw.47/4.7.0-0-202402150941ifw-win-x86.7z"
$archiveSha1 = "823ca3275b6582f91ef0900fd0abb5c7e30e1452"
$sevenZipUrl = "https://www.7-zip.org/a/7zr.exe"
$tempRoot = Join-Path $env:TEMP "aircraft-knowledge-ifw"
New-Item -ItemType Directory -Force -Path $tempRoot | Out-Null
$archive = Join-Path $tempRoot "qt-ifw-4.7.0-win-x86.7z"
$sevenZip = Join-Path $tempRoot "7zr.exe"

function Download([string]$url, [string]$destination) {
  if (Test-Path -LiteralPath $destination -PathType Leaf) {
    return
  }
  & curl.exe --ssl-no-revoke -sSL --fail --max-time 300 $url -o $destination
  if ($LASTEXITCODE -ne 0) {
    Fail "download failed: $url"
  }
}

Download $sevenZipUrl $sevenZip
Download $archiveUrl $archive

$actualSha1 = (Get-FileHash -LiteralPath $archive -Algorithm SHA1).Hash.ToLowerInvariant()
if ($actualSha1 -ne $archiveSha1) {
  Fail "IFW archive SHA-1 mismatch: expected $archiveSha1, got $actualSha1"
}

$destination = Join-Path $OutputDir "4.7"
if (Test-Path -LiteralPath $destination) {
  Fail "destination exists but contains no binarycreator.exe: $destination"
}
New-Item -ItemType Directory -Force -Path $destination | Out-Null
& $sevenZip x $archive "-o$destination" -y
if ($LASTEXITCODE -ne 0) {
  Fail "7-Zip extraction failed"
}

$binarycreator = Get-ChildItem -LiteralPath $destination -Recurse -Filter binarycreator.exe -File -ErrorAction SilentlyContinue |
  Select-Object -First 1
if (-not $binarycreator) {
  Fail "binarycreator.exe is missing after extraction"
}
Write-Host "[aircraft-ifw] DONE: $($binarycreator.FullName)"
