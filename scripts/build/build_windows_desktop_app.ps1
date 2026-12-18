param(
  [string]$GStreamerRoot = $env:GSTREAMER_1_0_ROOT_MSVC_X86_64,
  [string]$VcpkgRoot = $env:VCPKG_ROOT,
  [string]$BuildDir = "",
  [string]$OutputDir = "",
  [string]$ConfigTemplate = "",
  [switch]$CreateDesktopShortcut
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
  $BuildDir = Join-Path $RepoRoot "build\windows-desktop-x64"
} elseif (-not [IO.Path]::IsPathRooted($BuildDir)) {
  $BuildDir = [IO.Path]::GetFullPath((Join-Path (Get-Location).Path $BuildDir))
}
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
  $OutputDir = Join-Path $RepoRoot "dist\MineTeleop-Windows-x64"
} elseif (-not [IO.Path]::IsPathRooted($OutputDir)) {
  $OutputDir = [IO.Path]::GetFullPath((Join-Path (Get-Location).Path $OutputDir))
}
if ([string]::IsNullOrWhiteSpace($ConfigTemplate)) {
  $ConfigTemplate = Join-Path $RepoRoot "configs\driver-console.dev.yaml"
} elseif (-not [IO.Path]::IsPathRooted($ConfigTemplate)) {
  $ConfigTemplate = [IO.Path]::GetFullPath((Join-Path (Get-Location).Path $ConfigTemplate))
}

if ([string]::IsNullOrWhiteSpace($GStreamerRoot)) {
  foreach ($candidate in @(
    $env:GSTREAMER_1_0_ROOT_X86_64,
    "C:\gstreamer\1.0\msvc_x86_64",
    "C:\Program Files\gstreamer\1.0\msvc_x86_64"
  )) {
    if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Container)) {
      $GStreamerRoot = $candidate
      break
    }
  }
}
if ([string]::IsNullOrWhiteSpace($GStreamerRoot) -or -not (Test-Path -LiteralPath $GStreamerRoot -PathType Container)) {
  throw "GStreamer 64-bit MSVC SDK not found; install GStreamer 1.28+ MSVC Runtime & Development or pass -GStreamerRoot"
}
$GStreamerRoot = (Resolve-Path -LiteralPath $GStreamerRoot).Path

$GstBin = Join-Path $GStreamerRoot "bin"
$GstPlugins = Join-Path $GStreamerRoot "lib\gstreamer-1.0"
$PkgConfig = Join-Path $GstBin "pkg-config.exe"
$OriginalPath = $env:PATH
$env:PATH = "$GstBin;$OriginalPath"
$env:PKG_CONFIG_PATH = Join-Path $GStreamerRoot "lib\pkgconfig"

$HasExistingCache = Test-Path -LiteralPath (Join-Path $BuildDir "CMakeCache.txt") -PathType Leaf
$CmakeArgs = @(
  "-S", $RepoRoot,
  "-B", $BuildDir,
  "-DMINE_TELEOP_BUILD_CONTROL_CLIENT=ON",
  "-DMINE_TELEOP_DESKTOP_NATIVE_RECEIVER=ON",
  "-DMINE_TELEOP_REQUIRE_DESKTOP_NATIVE_RECEIVER=ON"
)
if (-not $HasExistingCache) {
  $CmakeArgs += @(
    "-DMINE_TELEOP_BUILD_VEHICLE_RUNTIME=OFF",
    "-DMINE_TELEOP_BUILD_SIGNALING_SERVER=OFF",
    "-DMINE_TELEOP_FETCH_MISSING_DEPS=ON"
  )
}
if (Test-Path -LiteralPath $PkgConfig -PathType Leaf) {
  $CmakeArgs += "-DPKG_CONFIG_EXECUTABLE=$PkgConfig"
}
if (-not $HasExistingCache -and -not [string]::IsNullOrWhiteSpace($VcpkgRoot)) {
  $Toolchain = Join-Path $VcpkgRoot "scripts\buildsystems\vcpkg.cmake"
  if (Test-Path -LiteralPath $Toolchain -PathType Leaf) {
    $CmakeArgs += "-DCMAKE_TOOLCHAIN_FILE=$Toolchain"
    $CmakeArgs += "-DVCPKG_TARGET_TRIPLET=x64-windows"
  }
}

& cmake @CmakeArgs
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }

& cmake --build $BuildDir --config Release --target mine-teleop-desktop --parallel 4
if ($LASTEXITCODE -ne 0) { throw "CMake build failed ($LASTEXITCODE)" }

$BuiltExe = Join-Path $BuildDir "Release\mine-teleop-desktop.exe"
if (-not (Test-Path -LiteralPath $BuiltExe -PathType Leaf)) {
  $BuiltExe = Join-Path $BuildDir "mine-teleop-desktop.exe"
}
if (-not (Test-Path -LiteralPath $BuiltExe -PathType Leaf)) {
  throw "Built mine-teleop-desktop.exe not found in $BuildDir"
}

if (Test-Path -LiteralPath $OutputDir) {
  Remove-Item -LiteralPath $OutputDir -Recurse -Force
}
$DirsToCreate = @(
  $OutputDir,
  (Join-Path $OutputDir "lib\gstreamer-1.0"),
  (Join-Path $OutputDir "libexec\gstreamer-1.0"),
  (Join-Path $OutputDir "config")
)
New-Item -ItemType Directory -Force -Path $DirsToCreate | Out-Null

$AppExe = Join-Path $OutputDir "MineTeleop.exe"
Copy-Item -LiteralPath $BuiltExe -Destination $AppExe -Force
Copy-Item -LiteralPath (Join-Path $RepoRoot "packaging\desktop\MineTeleop.ico") -Destination (Join-Path $OutputDir "MineTeleop.ico") -Force

# Place GStreamer and MSVC/vcpkg runtime DLLs directly alongside MineTeleop.exe
# so Windows PE loader resolves all imports on double-click without requiring PATH.
Get-ChildItem -Path $GstBin -Filter "*.dll" -File | ForEach-Object {
  Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $OutputDir $_.Name) -Force
}
$BuiltExeDir = Split-Path -Parent $BuiltExe
Get-ChildItem -Path $BuiltExeDir -Filter "*.dll" -File -ErrorAction SilentlyContinue | ForEach-Object {
  Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $OutputDir $_.Name) -Force
}
if (-not (Test-Path -LiteralPath (Join-Path $OutputDir "WebView2Loader.dll") -PathType Leaf)) {
  throw "WebView2Loader.dll was not staged alongside MineTeleop.exe"
}

$PluginPatterns = @(
  "*app*", "*coreelements*", "*d3d11*", "*d3d12*", "*dtls*", "*libav*",
  "*nice*", "*nvcodec*", "*openh264*", "*opengl*", "*rtp*", "*sctp*", "*srtp*",
  "*typefind*", "*udp*", "*videoconvertscale*", "*videoparsers*",
  "*videotestsrc*", "*webrtc*"
)
foreach ($pat in $PluginPatterns) {
  Get-ChildItem -Path $GstPlugins -Filter "$pat.dll" -File -ErrorAction SilentlyContinue | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $OutputDir "lib\gstreamer-1.0\$($_.Name)") -Force
  }
}

$GioModules = Join-Path $GStreamerRoot "lib\gio\modules"
if (Test-Path -LiteralPath $GioModules -PathType Container) {
  New-Item -ItemType Directory -Force -Path (Join-Path $OutputDir "lib\gio\modules") | Out-Null
  Get-ChildItem -Path $GioModules -Filter "*.dll" -File -ErrorAction SilentlyContinue | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $OutputDir "lib\gio\modules\$($_.Name)") -Force
  }
}

$Scanner = Join-Path $GStreamerRoot "libexec\gstreamer-1.0\gst-plugin-scanner.exe"
if (Test-Path -LiteralPath $Scanner -PathType Leaf) {
  Copy-Item -LiteralPath $Scanner -Destination (Join-Path $OutputDir "gst-plugin-scanner.exe") -Force
  Copy-Item -LiteralPath $Scanner -Destination (Join-Path $OutputDir "libexec\gstreamer-1.0\gst-plugin-scanner.exe") -Force
}

Copy-Item -Path (Join-Path $RepoRoot "cpp\web\assets") -Destination (Join-Path $OutputDir "assets") -Recurse -Force
Copy-Item -LiteralPath $ConfigTemplate -Destination (Join-Path $OutputDir "config\driver-console.yaml") -Force

$ShortcutScript = @'
$WshShell = New-Object -ComObject WScript.Shell
$Desktop = [Environment]::GetFolderPath("Desktop")
$Shortcut = $WshShell.CreateShortcut((Join-Path $Desktop "MineTeleop 控制台.lnk"))
$AppRoot = $PSScriptRoot
$Shortcut.TargetPath = Join-Path $AppRoot "MineTeleop.exe"
$Shortcut.WorkingDirectory = $AppRoot
$Shortcut.IconLocation = "$(Join-Path $AppRoot 'MineTeleop.exe'),0"
$Shortcut.Description = "MineTeleop 原生矿卡遥控驾驶台"
$Shortcut.Save()
Write-Host "已在桌面创建 [MineTeleop 控制台] 双击图标！"
'@
[System.IO.File]::WriteAllText((Join-Path $OutputDir "Create-Desktop-Shortcut.ps1"), $ShortcutScript, (New-Object System.Text.UTF8Encoding($true)))

# Strip SDK GStreamer from PATH to verify MineTeleop.exe is self-contained on clean PCs.
$env:PATH = $OriginalPath
Remove-Item Env:\PKG_CONFIG_PATH -ErrorAction SilentlyContinue
Remove-Item Env:\GST_PLUGIN_PATH -ErrorAction SilentlyContinue
Remove-Item Env:\GST_PLUGIN_PATH_1_0 -ErrorAction SilentlyContinue
Remove-Item Env:\GST_PLUGIN_SYSTEM_PATH -ErrorAction SilentlyContinue
Remove-Item Env:\GST_PLUGIN_SYSTEM_PATH_1_0 -ErrorAction SilentlyContinue

$Inspector = Join-Path $GstBin "gst-inspect-1.0.exe"
if (Test-Path -LiteralPath $Inspector -PathType Leaf) {
  $TempInspect = Join-Path $OutputDir "_gst-inspect-check.exe"
  Copy-Item -LiteralPath $Inspector -Destination $TempInspect -Force
  $env:GST_PLUGIN_SYSTEM_PATH_1_0 = Join-Path $OutputDir "lib\gstreamer-1.0"
  $env:GST_PLUGIN_PATH_1_0 = Join-Path $OutputDir "lib\gstreamer-1.0"
  if (Test-Path -LiteralPath (Join-Path $OutputDir "gst-plugin-scanner.exe") -PathType Leaf) {
    $env:GST_PLUGIN_SCANNER = Join-Path $OutputDir "gst-plugin-scanner.exe"
  }
  try {
    foreach ($elem in @("webrtcbin", "nicesrc", "dtlssrtpenc", "sctpenc", "rtph264depay", "h264parse", "avdec_h264", "d3d11upload", "d3d11videosink", "glimagesink")) {
      & $TempInspect $elem *> $null
      if ($LASTEXITCODE -ne 0) {
        throw "Bundled GStreamer plugin check failed for element: $elem"
      }
    }
  } finally {
    Remove-Item -LiteralPath $TempInspect -Force -ErrorAction SilentlyContinue
    Remove-Item Env:\GST_PLUGIN_SYSTEM_PATH_1_0 -ErrorAction SilentlyContinue
    Remove-Item Env:\GST_PLUGIN_PATH_1_0 -ErrorAction SilentlyContinue
  }
}

$SmokeStdout = Join-Path $env:TEMP "mine-teleop-smoke-stdout-$PID.log"
$SmokeStderr = Join-Path $env:TEMP "mine-teleop-smoke-stderr-$PID.log"
try {
  $SmokeProc = Start-Process -FilePath $AppExe -ArgumentList @("--smoke-test", "--video-backend=native") -WorkingDirectory "$env:SystemDrive\" -RedirectStandardOutput $SmokeStdout -RedirectStandardError $SmokeStderr -Wait -PassThru
  $SmokeOut = if (Test-Path -LiteralPath $SmokeStdout) { Get-Content -LiteralPath $SmokeStdout -Raw } else { "" }
  $SmokeErr = if (Test-Path -LiteralPath $SmokeStderr) { Get-Content -LiteralPath $SmokeStderr -Raw } else { "" }
  if ($SmokeProc.ExitCode -ne 0 -or $SmokeOut -notmatch '"event":"desktop_smoke_passed"') {
    throw "Standalone MineTeleop.exe smoke test failed (exit=$($SmokeProc.ExitCode)): stdout=$SmokeOut stderr=$SmokeErr"
  }
  Write-Host $SmokeOut.Trim()
} finally {
  Remove-Item -LiteralPath $SmokeStdout, $SmokeStderr -Force -ErrorAction SilentlyContinue
}

if ($CreateDesktopShortcut) {
  & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $OutputDir "Create-Desktop-Shortcut.ps1")
}

$ZipPath = "$OutputDir.zip"
if (Test-Path -LiteralPath $ZipPath) { Remove-Item -LiteralPath $ZipPath -Force }
Compress-Archive -LiteralPath $OutputDir -DestinationPath $ZipPath -Force
Write-Host "Standalone Windows app ready: $OutputDir (Archive: $ZipPath)"
