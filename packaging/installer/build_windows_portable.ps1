# SPDX-License-Identifier: MPL-2.0
<#
.SYNOPSIS
  Create an installation-free ZIP from the Windows installer's staged payload.
.PARAMETER StageDir
  The scratch tree produced by build_windows_installer.ps1 -StageDir.
.PARAMETER OutFile
  Destination ZIP path. Its contents extract directly to bin/, lib/ and licenses/.
#>
param(
  [Parameter(Mandatory = $true)][string]$StageDir,
  [Parameter(Mandatory = $true)][string]$OutFile
)

$ErrorActionPreference = "Stop"
# Windows PowerShell 5.1 does not load the ZIP assembly by default. PowerShell
# 7 does, so this is harmless there and keeps the documented script reusable
# from either shell.
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.IO.Compression
$payload = Join-Path $StageDir "packages/io.plotjuggler.application/data"
if (-not (Test-Path -LiteralPath (Join-Path $payload "bin/PlotJuggler4.exe") -PathType Leaf)) {
  throw "No staged bin/PlotJuggler4.exe under $StageDir. Run build_windows_installer.ps1 first."
}
$payload = (Resolve-Path -LiteralPath $payload).ProviderPath

$zip = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutFile)
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $zip) | Out-Null
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
# ZipFile.CreateFromDirectory uses .NET Framework path APIs that stop at MAX_PATH.
# Enumerate with the long-path prefix and stream every file into a regular ZIP
# whose entry names remain relative to bin/, lib/ and licenses/.
$long_payload = if ($payload.StartsWith("\\?\")) { $payload } else { "\\?\$payload" }
$archive_stream = [System.IO.File]::Open(
  $zip, [System.IO.FileMode]::Create, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
$archive = [System.IO.Compression.ZipArchive]::new(
  $archive_stream, [System.IO.Compression.ZipArchiveMode]::Create, $false)
try {
  $prefix_length = $long_payload.TrimEnd('\').Length + 1
  foreach ($source in [System.IO.Directory]::EnumerateFiles(
      $long_payload, "*", [System.IO.SearchOption]::AllDirectories)) {
    $relative = $source.Substring($prefix_length).Replace('\', '/')
    $entry = $archive.CreateEntry(
      $relative, [System.IO.Compression.CompressionLevel]::Optimal)
    $entry_stream = $entry.Open()
    $source_stream = [System.IO.File]::OpenRead($source)
    try {
      $source_stream.CopyTo($entry_stream)
    } finally {
      $source_stream.Dispose()
      $entry_stream.Dispose()
    }
  }
} finally {
  $archive.Dispose()
  $archive_stream.Dispose()
}
Write-Host "[portable] DONE: $zip"
