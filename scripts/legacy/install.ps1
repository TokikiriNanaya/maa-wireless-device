# Legacy installer for official MAA <= v6.23.4 ONLY (uses MaaAdbControlUnit.dll).
# For MAA >= v6.23.5 use scripts/install_maafw.py instead.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$ClientDir
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$dll      = Join-Path $repoRoot 'out\MaaAdbControlUnit.dll'
$opencv   = Join-Path $repoRoot 'externals\opencv_world4_maa.dll'

if (-not (Test-Path $dll))    { throw "Missing $dll - run scripts/build_local.ps1 first." }
if (-not (Test-Path $opencv)) { throw "Missing $opencv - run scripts/install_opencv.ps1 / check externals." }
if (-not (Test-Path (Join-Path $ClientDir 'MAA.exe'))) { throw "Not an MAA client directory (MAA.exe missing): $ClientDir" }
if (@(Get-Process -Name 'MAA' -ErrorAction SilentlyContinue).Count -gt 0) { throw "Close MAA completely before installing." }

$orig = Join-Path $ClientDir 'MaaAdbControlUnit.dll.official.bak'
$target = Join-Path $ClientDir 'MaaAdbControlUnit.dll'
if (-not (Test-Path $orig) -and (Test-Path $target)) {
    Copy-Item $target $orig
    Write-Host "Backed up official DLL -> $orig"
}

Copy-Item $dll $target -Force
$opencvDst = Join-Path $ClientDir 'opencv_world4_maa.dll'
if (-not (Test-Path $opencvDst)) { Copy-Item $opencv $opencvDst -Force }

# Version-tagged source copy used by fastcap-restore.ps1.
$bytes = [System.IO.File]::ReadAllBytes($dll)
$ascii = [System.Text.Encoding]::ASCII.GetString($bytes)
$ver = '0.0.0'
if ($ascii -match 'MaaFastcap-([0-9]+\.[0-9]+\.[0-9]+)') { $ver = $Matches[1] }
$tagged = Join-Path $ClientDir ("MaaAdbControlUnit.dll.fastcap-{0}" -f $ver)
Copy-Item $dll $tagged -Force

foreach ($name in 'fastcap-restore.ps1', 'fastcap-restore.bat') {
    Copy-Item (Join-Path $PSScriptRoot $name) (Join-Path $ClientDir $name) -Force
}

Write-Host "Installed MaaFastcap $ver. In MAA: Settings -> Touch mode -> MaaFwAdb."
Write-Host "After a MAA update overwrites the DLL, run fastcap-restore.bat in $ClientDir (with MAA closed)."
