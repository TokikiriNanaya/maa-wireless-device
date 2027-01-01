[CmdletBinding()]
param(
    [string]$Config = "Release",
    # Optional MAA install dir: sync externals/opencv_world4_maa.dll from this client
    # (useful when an official OTA updates the bundled OpenCV binary).
    [string]$SyncOpenCVFrom = ""
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$buildDir = Join-Path $repoRoot 'build'

# 0. Optionally sync the link-time OpenCV DLL from an installed MAA client.
if ($SyncOpenCVFrom) {
    $src = Join-Path $SyncOpenCVFrom 'opencv_world4_maa.dll'
    if (-not (Test-Path $src)) { throw "Client OpenCV DLL not found: $src" }
    Copy-Item $src (Join-Path $repoRoot 'externals\opencv_world4_maa.dll') -Force
    Write-Host "Synced opencv_world4_maa.dll from $SyncOpenCVFrom"
}

# 1. Ensure matching OpenCV headers and import lib are present.
& (Join-Path $PSScriptRoot 'install_opencv.ps1')
& (Join-Path $PSScriptRoot 'build_import_lib.ps1')

# 2. Locate CMake (fall back to Visual Studio's bundled CMake) and a VS generator.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vsVer = & $vswhere -latest -products '*' -property installationVersion
$gen = if ([version]$vsVer -ge [version]'18.0') { 'Visual Studio 18 2026' } else { 'Visual Studio 17 2022' }

$cmakeCmd = Get-Command cmake -ErrorAction SilentlyContinue
$cmake = if ($cmakeCmd) { $cmakeCmd.Source } else { Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe' }
if (-not (Test-Path $cmake)) { throw "CMake not found in PATH or Visual Studio installation." }

# Drop stale CMake cache if the checkout directory was moved or renamed.
$cacheFile = Join-Path $buildDir 'CMakeCache.txt'
if (Test-Path $cacheFile) {
    $m = Select-String -Path $cacheFile -Pattern '^CMAKE_HOME_DIRECTORY:INTERNAL=(.+)$' | Select-Object -First 1
    if ($m -and $m.Matches.Count -gt 0) {
        $cachedHome = $m.Matches[0].Groups[1].Value.Trim()
        $curHome = (Resolve-Path $repoRoot).Path -replace '\\', '/'
        $cachedNorm = $cachedHome -replace '\\', '/'
        if ($cachedNorm -ne $curHome) {
            [System.IO.File]::Delete($cacheFile)
        }
    }
}

# 3. Configure + build. Clear proxy env vars (local proxy interferes with CMake/git).
foreach ($p in 'https_proxy', 'http_proxy', 'HTTPS_PROXY', 'HTTP_PROXY') {
    [System.Environment]::SetEnvironmentVariable($p, $null)
}
& {
    $ErrorActionPreference = 'Continue'
    & $cmake -S $repoRoot -B $buildDir -G $gen -A x64 -DCMAKE_BUILD_TYPE=$Config
}
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }

& {
    $ErrorActionPreference = 'Continue'
    & $cmake --build $buildDir --config $Config --parallel
}
if ($LASTEXITCODE -ne 0) { throw "Build failed." }

# 4. Stage only the plugin binaries into out/ (DroidCast + minitouch are embedded;
#    opencv_world4_maa.dll is supplied by the MAA client directory at runtime).
$out = Join-Path $repoRoot 'out'
New-Item -ItemType Directory -Force -Path $out | Out-Null
Copy-Item (Join-Path $buildDir "$Config\MaaAdbControlUnit.dll") (Join-Path $out 'MaaAdbControlUnit.dll') -Force
Copy-Item (Join-Path $buildDir "$Config\MaaLinuxControlUnit.dll") (Join-Path $out 'MaaLinuxControlUnit.dll') -Force
Copy-Item (Join-Path $buildDir "$Config\MaaWirelessDevice.dll") (Join-Path $out 'MaaWirelessDevice.dll') -Force

Write-Host "Plugin DLLs staged in $out"
