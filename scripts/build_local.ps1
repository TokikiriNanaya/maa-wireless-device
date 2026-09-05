[CmdletBinding()]
param(
    [string]$Config = "Release"
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$buildDir = Join-Path $repoRoot 'build'

# 1. Ensure import lib is present (idempotent).
& (Join-Path $PSScriptRoot 'build_import_lib.ps1')

# 2. Configure + build via CMake.
& cmake -S $repoRoot -B $buildDir -G "Visual Studio 17 2022" -A x64 `
       -DCMAKE_BUILD_TYPE=$Config
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }

& cmake --build $buildDir --config $Config --parallel
if ($LASTEXITCODE -ne 0) { throw "Build failed." }

# 3. Stage artefacts into out/.
$out = Join-Path $repoRoot 'out'
New-Item -ItemType Directory -Force -Path $out | Out-Null
Copy-Item (Join-Path $buildDir "$Config\MaaAdbControlUnit.dll") (Join-Path $out 'MaaAdbControlUnit.dll') -Force
Copy-Item (Join-Path $repoRoot 'externals\opencv_world4_maa.dll') (Join-Path $out 'opencv_world4_maa.dll') -Force
Copy-Item (Join-Path $repoRoot 'externals\DroidCast-debug-1.3.0.apk') (Join-Path $out 'DroidCast-debug.apk') -Force
Copy-Item (Join-Path $repoRoot 'externals\minitouch') (Join-Path $out 'minitouch-arm64-v8a') -Force

Write-Host "Artefacts in $out"