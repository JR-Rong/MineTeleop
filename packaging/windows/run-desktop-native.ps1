[CmdletBinding()]
param(
  [Parameter(Mandatory = $true)][string]$GStreamerRoot,
  [string]$DesktopPath = "",
  [string]$ConfigPath = "",
  [string]$SignalingUrl = "",
  [string]$VehicleId = "vehicle-001",
  [switch]$CheckOnly,
  [Parameter(ValueFromRemainingArguments = $true)][string[]]$ExtraArgs
)
$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$gstRoot = (Resolve-Path -LiteralPath $GStreamerRoot).Path
$gstBin = Join-Path $gstRoot 'bin'
$inspector = Join-Path $gstBin 'gst-inspect-1.0.exe'
if (-not (Test-Path -LiteralPath $inspector -PathType Leaf)) {
  throw "GStreamer gst-inspect-1.0.exe is missing under $gstBin (install gstreamer-1.0-msvc-x86_64-*.exe)"
}

$env:PATH = "$gstBin;$env:PATH"
$env:GST_PLUGIN_SYSTEM_PATH = Join-Path $gstRoot 'lib\gstreamer-1.0'
$scanner = Join-Path $gstRoot 'libexec\gstreamer-1.0\gst-plugin-scanner.exe'
if (Test-Path -LiteralPath $scanner -PathType Leaf) {
  $env:GST_PLUGIN_SCANNER = $scanner
}
$env:GST_REGISTRY_FORK = 'no'
$env:NO_PROXY = '127.0.0.1,localhost'
$env:no_proxy = '127.0.0.1,localhost'

foreach ($element in @('webrtcbin', 'nicesrc', 'dtlsenc', 'srtpdec', 'sctpdec', 'rtph264depay', 'h264parse', 'glimagesink')) {
  & $inspector $element *> $null
  if ($LASTEXITCODE -ne 0) {
    throw "Required GStreamer element unavailable: $element"
  }
}

$hasHwDec = $false
foreach ($dec in @('d3d11h264dec', 'd3d12h264dec', 'avdec_h264', 'openh264dec')) {
  & $inspector $dec *> $null
  if ($LASTEXITCODE -eq 0) {
    Write-Host "==> Verified H.264 decoder plugin: $dec"
    $hasHwDec = $true
    break
  }
}
if (-not $hasHwDec) {
  throw "No usable H.264 decoder plugin (d3d11h264dec / avdec_h264) found in $gstRoot"
}

if ([string]::IsNullOrWhiteSpace($DesktopPath)) {
  $candidates = @(
    (Join-Path $PSScriptRoot 'mine-teleop-desktop.exe'),
    (Join-Path $repoRoot 'build\windows-control-x64\Release\mine-teleop-desktop.exe'),
    (Join-Path $repoRoot 'build\Release\mine-teleop-desktop.exe')
  )
  foreach ($c in $candidates) {
    if (Test-Path -LiteralPath $c -PathType Leaf) {
      $DesktopPath = $c
      break
    }
  }
}
if ([string]::IsNullOrWhiteSpace($DesktopPath) -or -not (Test-Path -LiteralPath $DesktopPath -PathType Leaf)) {
  throw "mine-teleop-desktop.exe not found; pass -DesktopPath or build target mine-teleop-desktop"
}
$desktopExe = (Resolve-Path -LiteralPath $DesktopPath).Path

if ($CheckOnly) {
  & $desktopExe --smoke-test --video-backend=native
  if ($LASTEXITCODE -ne 0) {
    throw "mine-teleop-desktop native smoke test failed with exit code $LASTEXITCODE"
  }
  Write-Output "Windows native mine-teleop-desktop and GStreamer plugins verified."
  exit 0
}

$argList = @("--video-backend=native", "--vehicle-id=$VehicleId")
if (-not [string]::IsNullOrWhiteSpace($ConfigPath)) {
  $argList += "--config=$ConfigPath"
}
if (-not [string]::IsNullOrWhiteSpace($SignalingUrl)) {
  $argList += "--signaling-url=$SignalingUrl"
}
if ($ExtraArgs) {
  $argList += $ExtraArgs
}

$proc = Start-Process -FilePath $desktopExe -ArgumentList $argList -PassThru -Wait
exit $proc.ExitCode
