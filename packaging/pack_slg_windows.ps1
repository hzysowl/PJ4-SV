# SPDX-License-Identifier: MPL-2.0
param(
  [string]$BuildDir = "build",
  [string]$OutDir = "dist/slg-plugin",
  [string]$QtBin = ".qt/6.12.0/msvc2022_64/bin"
)

$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
function RepoPath([string]$path) {
  if ([IO.Path]::IsPathRooted($path)) { return $path }
  return Join-Path $repo $path
}
$pluginDir = Join-Path (RepoPath $BuildDir) "pj4_plugins/RelWithDebInfo"
$dll = Get-Item -LiteralPath (Join-Path $pluginDir "data_load_slg.dll")
$qtCore = Get-Item -LiteralPath (Join-Path (RepoPath $QtBin) "Qt6Core.dll")
$qtLicense = Get-Item -LiteralPath (Join-Path $repo "packaging/installer/packages/io.plotjuggler.application/meta/license_lgpl.txt")
$manifest = Get-Content -LiteralPath (Join-Path $pluginDir "DataLoadSLGPlugin.pjmanifest.json") -Raw | ConvertFrom-Json
if ($manifest.id -ne "data_load_slg" -or $manifest.version -notmatch '^\d+\.\d+\.\d+$') {
  throw "Unexpected SLG plugin manifest"
}
$destination = (New-Item -Path (RepoPath $OutDir) -ItemType Directory -Force).FullName
$zip = Join-Path $destination "data_load_slg-$($manifest.version)-windows-x64.zip"
if (Test-Path -LiteralPath $zip) {
  Remove-Item -LiteralPath $zip -Force
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.IO.Compression
$archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Create)
try {
  [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
    $archive, $dll.FullName, "data_load_slg/data_load_slg.dll")
  # The Marketplace admission helper is a separate Qt-free process. Installed
  # applications have Qt6Core beside the helper; development builds do not.
  # Keeping the matching Qt runtime in the extension root lets the helper
  # inspect this archive in both environments. Once PJ4 is running, Windows
  # reuses the host's already-loaded Qt6Core module.
  [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
    $archive, $qtCore.FullName, "data_load_slg/Qt6Core.dll")
  [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
    $archive, $qtLicense.FullName, "data_load_slg/LICENSE-Qt-LGPL.txt")
} finally {
  $archive.Dispose()
}
Get-FileHash -LiteralPath $zip -Algorithm SHA256
