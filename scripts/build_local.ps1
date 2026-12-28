[CmdletBinding()]
param(
    [string]$Config = "Release"
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$buildDir = Join-Path $repoRoot 'build'

# 1. Ensure OpenCV import lib is present (idempotent).
& (Join-Path $PSScriptRoot 'build_import_lib.ps1')

# 2. Locate CMake (fall back to Visual Studio's bundled CMake) and a VS generator.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vsVer = & $vswhere -latest -products '*' -property installationVersion
$gen = if ([version]$vsVer -ge [version]'18.0') { 'Visual Studio 18 2026' } else { 'Visual Studio 17 2022' }

$cmakeCmd = Get-Command cmake -ErrorAction SilentlyContinue
$cmake = if ($cmakeCmd) { $cmakeCmd.Source } else { Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe' }
if (-not (Test-Path $cmake)) { throw "CMake not found in PATH or Visual Studio installation." }

# 3. Configure + build (clear duplicate-case proxy vars: MSBuild rejects them).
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

# 4. Stage artefacts into out/ (dual export binary staged under both names).
$out = Join-Path $repoRoot 'out'
New-Item -ItemType Directory -Force -Path $out | Out-Null
Copy-Item (Join-Path $buildDir "$Config\MaaAdbControlUnit.dll") (Join-Path $out 'MaaAdbControlUnit.dll') -Force
Copy-Item (Join-Path $buildDir "$Config\MaaLinuxControlUnit.dll") (Join-Path $out 'MaaLinuxControlUnit.dll') -Force
Copy-Item (Join-Path $repoRoot 'externals\opencv_world4_maa.dll') (Join-Path $out 'opencv_world4_maa.dll') -Force

Write-Host "Artefacts staged in $out"
