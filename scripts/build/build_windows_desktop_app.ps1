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
}
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
  $OutputDir = Join-Path $RepoRoot "dist\MineTeleop-Windows-x64"
}
if ([string]::IsNullOrWhiteSpace($ConfigTemplate)) {
  $ConfigTemplate = Join-Path $RepoRoot "configs\driver-console.dev.yaml"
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

$GstBin = Join-Path $GStreamerRoot "bin"
$GstPlugins = Join-Path $GStreamerRoot "lib\gstreamer-1.0"
$PkgConfig = Join-Path $GstBin "pkg-config.exe"
$env:PATH = "$GstBin;$env:PATH"
$env:PKG_CONFIG_PATH = Join-Path $GStreamerRoot "lib\pkgconfig"

$CmakeArgs = @(
  "-S", $RepoRoot,
  "-B", $BuildDir,
  "-DMINE_TELEOP_BUILD_VEHICLE_RUNTIME=OFF",
  "-DMINE_TELEOP_BUILD_SIGNALING_SERVER=OFF",
  "-DMINE_TELEOP_BUILD_CONTROL_CLIENT=ON",
  "-DMINE_TELEOP_DESKTOP_NATIVE_RECEIVER=ON",
  "-DMINE_TELEOP_REQUIRE_DESKTOP_NATIVE_RECEIVER=ON",
  "-DMINE_TELEOP_FETCH_MISSING_DEPS=ON"
)
if (Test-Path -LiteralPath $PkgConfig -PathType Leaf) {
  $CmakeArgs += "-DPKG_CONFIG_EXECUTABLE=$PkgConfig"
}
if (-not [string]::IsNullOrWhiteSpace($VcpkgRoot)) {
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
New-Item -ItemType Directory -Force -Path `
  $OutputDir, `
  (Join-Path $OutputDir "bin"), `
  (Join-Path $OutputDir "lib\gstreamer-1.0"), `
  (Join-Path $OutputDir "libexec\gstreamer-1.0"), `
  (Join-Path $OutputDir "config") | Out-Null

$AppExe = Join-Path $OutputDir "MineTeleop.exe"
Copy-Item -LiteralPath $BuiltExe -Destination $AppExe -Force
Copy-Item -LiteralPath (Join-Path $RepoRoot "packaging\desktop\MineTeleop.ico") -Destination (Join-Path $OutputDir "MineTeleop.ico") -Force

$BuiltExeDir = Split-Path -Parent $BuiltExe
Get-ChildItem -Path $BuiltExeDir -Filter "*.dll" -File -ErrorAction SilentlyContinue | ForEach-Object {
  Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $OutputDir $_.Name) -Force
}

Get-ChildItem -Path $GstBin -Filter "*.dll" -File | ForEach-Object {
  Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $OutputDir "bin\$($_.Name)") -Force
}

$PluginPatterns = @(
  "*app*", "*coreelements*", "*d3d11*", "*d3d12*", "*dtls*", "*libav*",
  "*nice*", "*nvcodec*", "*opengl*", "*rtp*", "*sctp*", "*srtp*",
  "*typefind*", "*udp*", "*videoconvertscale*", "*videoparsers*",
  "*videotestsrc*", "*webrtc*"
)
foreach ($pat in $PluginPatterns) {
  Get-ChildItem -Path $GstPlugins -Filter "$pat.dll" -File -ErrorAction SilentlyContinue | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $OutputDir "lib\gstreamer-1.0\$($_.Name)") -Force
  }
}

$Scanner = Join-Path $GStreamerRoot "libexec\gstreamer-1.0\gst-plugin-scanner.exe"
if (Test-Path -LiteralPath $Scanner -PathType Leaf) {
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
Set-Content -LiteralPath (Join-Path $OutputDir "Create-Desktop-Shortcut.ps1") -Value $ShortcutScript -Encoding UTF8

Push-Location $env:SystemDrive\
try {
  $SmokeOut = & $AppExe --smoke-test --video-backend=native
  if ($LASTEXITCODE -ne 0 -or ($SmokeOut -join "`n") -notmatch '"event":"desktop_smoke_passed"') {
    throw "Standalone MineTeleop.exe smoke test failed: $SmokeOut"
  }
  Write-Host $SmokeOut
} finally {
  Pop-Location
}

if ($CreateDesktopShortcut) {
  & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $OutputDir "Create-Desktop-Shortcut.ps1")
}

$ZipPath = "$OutputDir.zip"
if (Test-Path -LiteralPath $ZipPath) { Remove-Item -LiteralPath $ZipPath -Force }
Compress-Archive -LiteralPath $OutputDir -DestinationPath $ZipPath -Force
Write-Host "Standalone Windows app ready: $OutputDir (Archive: $ZipPath)"
