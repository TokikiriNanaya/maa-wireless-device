# Legacy restore helper for MAA <= v6.23.4 (restores a tagged MaaWirelessDevice copy into
# MaaAdbControlUnit.dll). Copied into the client root by legacy/install.ps1.
[CmdletBinding()]
param(
    [Parameter(Position = 0)] [string]$ClientDir = $PSScriptRoot,
    [string]$SourceName
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path (Join-Path $ClientDir 'MAA.exe'))) {
    Write-Host "[FAIL] $ClientDir does not look like an MAA install directory (MAA.exe missing)." -ForegroundColor Red
    exit 1
}
$target = Join-Path $ClientDir 'MaaAdbControlUnit.dll'

if (-not $SourceName) {
    $cands = @(Get-ChildItem -Path $ClientDir -Filter 'MaaAdbControlUnit.dll.fastcap-*' -File -ErrorAction SilentlyContinue |
        Sort-Object { [version]($_.Name -replace '^MaaAdbControlUnit\.dll\.fastcap-', '') })
    if ($cands.Count -eq 0) {
        Write-Host "[FAIL] No MaaAdbControlUnit.dll.fastcap-* copy found in $ClientDir." -ForegroundColor Red
        Write-Host "       Copy out\MaaAdbControlUnit.dll from the repo into $ClientDir\MaaAdbControlUnit.dll.fastcap-<ver> first."
        exit 1
    }
    $SourceName = $cands[-1].Name
}
$src = Join-Path $ClientDir $SourceName
if (-not (Test-Path $src)) {
    Write-Host "[FAIL] Source DLL not found: $src" -ForegroundColor Red
    exit 1
}

$maa = @(Get-Process -Name 'MAA' -ErrorAction SilentlyContinue)
if ($maa.Count -gt 0) {
    Write-Host "[FAIL] MAA.exe is running. Close MAA completely, then run this again." -ForegroundColor Red
    exit 2
}

Copy-Item $src $target -Force
if ((Get-FileHash $target -Algorithm MD5).Hash -ne (Get-FileHash $src -Algorithm MD5).Hash) {
    Write-Host "[FAIL] MD5 mismatch after copy." -ForegroundColor Red
    exit 3
}
Write-Host "[OK] Restored $SourceName -> MaaAdbControlUnit.dll. In MAA set Touch mode to MaaFwAdb."
exit 0
