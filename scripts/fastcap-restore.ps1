# fastcap-restore.ps1
# Purpose: after an official MAA update overwrote our self-built controller DLL,
#          put MaaFastcap back in place (keeping a timestamped copy of the official one).
#
# How the "source of truth" is found:
#   any file named  MaaAdbControlUnit.dll.fastcap-*  in the client dir.
#   (install.ps1 drops one there on every deploy, so it is version-independent)
#
# Usage:
#   double-click fastcap-restore.bat
#   or: powershell -ExecutionPolicy Bypass -File fastcap-restore.ps1
[CmdletBinding()]
param(
    [string]$ClientDir = $PSScriptRoot,
    [string]$SourceName
)

$ErrorActionPreference = 'Stop'

$target = Join-Path $ClientDir 'MaaAdbControlUnit.dll'
Write-Host "MaaFastcap restore" -ForegroundColor Cyan
Write-Host "  client dir : $ClientDir"

# --- locate the fastcap source copy -------------------------------------
if (-not $SourceName) {
    $cands = @(Get-ChildItem -Path $ClientDir -Filter 'MaaAdbControlUnit.dll.fastcap-*' -File -ErrorAction SilentlyContinue |
               Sort-Object Name)
    if ($cands.Count -eq 0) {
        Write-Host "[FAIL] no source DLL found (expected MaaAdbControlUnit.dll.fastcap-* in $ClientDir)" -ForegroundColor Red
        Write-Host "       re-copy it from maa_fastcap/dist_vXXX/MaaAdbControlUnit.dll and rename it."
        exit 1
    }
    $SourceName = $cands[-1].Name   # newest by name (version suffix sorts naturally)
}
$src = Join-Path $ClientDir $SourceName
if (-not (Test-Path $src)) {
    Write-Host "[FAIL] source DLL not found: $src" -ForegroundColor Red
    exit 1
}
$expectedMd5 = (Get-FileHash $src -Algorithm MD5).Hash
Write-Host "  source     : $SourceName ($expectedMd5)"

# --- MAA must be closed (it holds a lock on the DLL) --------------------
$maa = @(Get-Process -Name 'MAA' -ErrorAction SilentlyContinue)
if ($maa.Count -gt 0) {
    Write-Host ("[FAIL] MAA.exe is running (PID {0}). Close MAA completely, then run this again." -f (($maa | ForEach-Object { $_.Id }) -join ',')) -ForegroundColor Red
    exit 2
}

# --- already ours? ------------------------------------------------------
if (Test-Path $target) {
    $cur = (Get-FileHash $target -Algorithm MD5).Hash
    if ($cur -eq $expectedMd5) {
        Write-Host "[OK]   already MaaFastcap ($SourceName) - nothing to do." -ForegroundColor Green
        exit 0
    }
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $bak = Join-Path $ClientDir ("MaaAdbControlUnit.dll.official-{0}.bak" -f $stamp)
    Copy-Item $target $bak -Force
    Write-Host "[i]    current DLL was NOT ours (official build) - backed up to:" -ForegroundColor Yellow
    Write-Host "       $bak"
}

# --- restore + verify ---------------------------------------------------
Copy-Item $src $target -Force
$new = (Get-FileHash $target -Algorithm MD5).Hash
if ($new -ne $expectedMd5) {
    Write-Host "[FAIL] verify failed after copy, got $new" -ForegroundColor Red
    exit 3
}

Write-Host "[OK]   MaaFastcap restored ($SourceName)." -ForegroundColor Green
Write-Host "       remember: MAA -> connection settings -> touch mode -> MaaFwAdb"
exit 0
