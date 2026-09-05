[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$ClientDir,
    [string]$AdbExe = "adb"
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$dll      = Join-Path $repoRoot 'out\MaaAdbControlUnit.dll'
$opencv   = Join-Path $repoRoot 'out\opencv_world4_maa.dll'

if (-not (Test-Path $dll))    { throw "Missing $dll — run scripts/build_local.ps1 (or the CI workflow) first." }
if (-not (Test-Path $opencv)) { throw "Missing $opencv — should be next to MaaAdbControlUnit.dll in out/." }

if (-not (Test-Path $ClientDir)) { throw "ClientDir not found: $ClientDir" }

Write-Host "==> Backing up official DLL (first run only)"
$orig = Join-Path $ClientDir 'MaaAdbControlUnit.dll.official.bak'
if (-not (Test-Path $orig)) {
    Copy-Item (Join-Path $ClientDir 'MaaAdbControlUnit.dll') $orig
    Write-Host "  -> $orig"
} else {
    Write-Host "  backup already exists, leaving alone"
}

Write-Host "==> Copying fast DLL into client root"
Copy-Item $dll (Join-Path $ClientDir 'MaaAdbControlUnit.dll') -Force

$opencvDst = Join-Path $ClientDir 'opencv_world4_maa.dll'
if (-not (Test-Path $opencvDst)) {
    Copy-Item $opencv $opencvDst -Force
    Write-Host "  copied opencv_world4_maa.dll (client was missing it)"
} else {
    Write-Host "  opencv_world4_maa.dll already present in client dir"
}

Write-Host ""
Write-Host "Done. In the MAA client:"
Write-Host "  连接设置 -> 触控方式 -> MaaFwAdb（实验功能）"
Write-Host "  重新连接即可生效（设备端 DroidCast / minitouch 由 DLL 自动管理）"
Write-Host ""
Write-Host "To restore the official DLL:"
Write-Host "  Copy-Item '$orig' (Join-Path '$ClientDir' 'MaaAdbControlUnit.dll') -Force"