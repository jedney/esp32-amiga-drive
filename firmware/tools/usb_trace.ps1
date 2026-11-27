# Capture USB transfer metadata around usb_check.ps1, stopping on its first mismatch.
# Run in an elevated PowerShell 7. Captures transfer/device metadata, not transfer payloads.
# Issue #1 is resolved in default 63-byte mode; full-64 can still reproduce the Windows bug.
# Record "get usb.packet" before reproducing with "usb packet 64", then "usb pace 0".
# Packet selection is persistent from 0.52: restore the recorded selection after testing
# (normally "usb packet 63"). Pacing remains temporary. See docs/usb-packet-loss.md.
# The ETL can distinguish bytes completed by the host stack from bytes returned to ReadFile.
# -SourcePauseMs 100 exercises host queue pressure, as in the L3-S checker; 1000 is stronger.
[CmdletBinding()]
param(
  [string]$Port = "COM25",
  [ValidateRange(1, 7200)][int]$Seconds = 600,
  [ValidateRange(0, 1000)][int]$SourcePauseMs = 0,
  [string]$OutputDirectory = (Join-Path $PSScriptRoot "../../temp")
)

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = [Security.Principal.WindowsPrincipal]::new($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  Write-Error "USB kernel tracing requires an elevated PowerShell. No trace was started."
  exit 2
}

$ErrorActionPreference = "Stop"
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
[IO.Directory]::CreateDirectory($OutputDirectory) | Out-Null
$session = "AmigaDriveIssue1-" + [Guid]::NewGuid().ToString("N").Substring(0, 8)
$tracePath = Join-Path $OutputDirectory "$session.etl"
$dumpPath = Join-Path $OutputDirectory "$session-dumps"
$created = $false
$started = $false
$checkerExit = 2
try {
  logman create trace $session -o $tracePath -f bincirc -max 64 -nb 16 64 -bs 64
  if ($LASTEXITCODE) { throw "Could not create USB trace $session." }
  $created = $true
  foreach ($provider in @("Microsoft-Windows-USB-USBXHCI", "Microsoft-Windows-USB-UCX", "Microsoft-Windows-USB-USBHUB3")) {
    # Headers include transfer lengths/status, not bus payloads. Default includes device rundown.
    logman update trace $session -p $provider "(Default,HeadersBusTrace)" 5
    if ($LASTEXITCODE) { throw "Could not enable $provider." }
  }
  logman start $session
  if ($LASTEXITCODE) { throw "Could not start USB trace $session." }
  $started = $true
  # A child PowerShell keeps the checker's exit from bypassing this script's cleanup.
  pwsh -NoProfile -File (Join-Path $PSScriptRoot "usb_check.ps1") -Port $Port -Seconds $Seconds -Dump $dumpPath -StopOnError -ProgressSeconds 60 -SourcePauseMs $SourcePauseMs
  $checkerExit = $LASTEXITCODE
} finally {
  if ($started) { logman stop $session }
  if ($created) { logman delete $session }
}

Write-Output "Trace files (transfer metadata only):"
Get-ChildItem -LiteralPath $OutputDirectory -Filter "$session*.etl" | Select-Object -ExpandProperty FullName
Write-Output "Failure dumps: $dumpPath"
Write-Output "Decode ETL with tracerpt -of XML, then match the drive's bulk IN completions to the dump timestamp."
exit $checkerExit
