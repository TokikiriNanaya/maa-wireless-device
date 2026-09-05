# Builds opencv_world4_maa.lib (the MSVC import library) from
# opencv_world4_maa.dll. The DLL ships only the runtime side — Microsoft
# requires us to ship a matching .lib so MSVC's linker can resolve the C++
# symbols our DLL references.
#
# Idempotent: skipped if the .lib is newer than the .dll.

[CmdletBinding()]
param(
    [string]$DllPath = (Join-Path $PSScriptRoot '..\externals\opencv_world4_maa.dll'),
    [string]$LibPath = (Join-Path $PSScriptRoot '..\externals\opencv_world4_maa.lib'),
    [string]$DefPath = (Join-Path $PSScriptRoot '..\externals\opencv_world4_maa.def'),
    [switch]$Force = $false
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path $DllPath)) {
    throw "DLL not found: $DllPath. Copy opencv_world4_maa.dll from the MAA client root (e.g. E:\MAA\Arknights\opencv_world4_maa.dll) into externals/ first."
}

# Skip if already up-to-date (unless -Force).
$dst = Get-Item $LibPath -ErrorAction SilentlyContinue
if (-not $Force -and $dst -and $dst.LastWriteTime -gt (Get-Item $DllPath).LastWriteTime) {
    Write-Host "Import lib up-to-date, skipping: $LibPath"
    exit 0
}
if ($Force) {
    Write-Host "-Force set: regenerating import lib regardless of mtime."
    Remove-Item $LibPath -ErrorAction SilentlyContinue
    Remove-Item $DefPath -ErrorAction SilentlyContinue
}

# Find dumpbin + lib from a recent Visual Studio.
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio with the C++ x64 workload not not found." }
$msvcRoot = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Select-Object -Last 1 -ExpandProperty FullName
$vcTools  = Join-Path $msvcRoot 'bin\Hostx64\x64'
$dumpbin  = Join-Path $vcTools 'dumpbin.exe'
$lib      = Join-Path $vcTools 'lib.exe'
if (-not (Test-Path $dumpbin) -or -not (Test-Path $lib)) {
    throw "Could not find dumpbin.exe / lib.exe under $vcTools"
}

Write-Host "Exporting symbols from $DllPath..."
& $dumpbin /EXPORTS /NOLOGO $DllPath > (Join-Path $PSScriptRoot '..\externals\_exports_raw.txt')

# Keep only the "name" column of "ordinal hint RVA name" rows, plus "exported name" rows
# emitted when the symbol name differs from the decorated one. Skip header/footer noise.
$symbols = @()
$inTable = $false
foreach ($line in Get-Content (Join-Path $PSScriptRoot '..\externals\_exports_raw.txt')) {
    if ($line -match '^\s*ordinal\s+hint\s+RVA\s+name\s*$') { $inTable = $true; continue }
    if ($inTable -and $line -match '^\s*Summary\s*=\s*\d+') { break }
    if (-not $inTable) { continue }
    if ($line -match '^\s*$') { continue }
    # Two rows per symbol — first the ordinal line (where col 4 is the symbol name).
    # dumpbin may emit a second "  exported name:" continuation.
    if ($line -match '^\s*([0-9A-Fa-f]+)\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\S+)\s*$') {
        $sym = $Matches[2]
        if ($sym -notmatch '^\s*$') { $symbols += $sym }
        continue
    }
    if ($line -match '^\s*([0-9A-Fa-f]+)\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s*\(\s*nonexistent\)\s*$') {
        continue
    }
    if ($line -match '^\s*exported name\:\s*(\S+)\s*$') {
        $symbols += $Matches[1]
        continue
    }
}

# Def-file format: dumpbin emits both "name" and "name = <alias>" forms; MSVC's
# lib wants the decorated (= mangled) name. We keep decorated, dedupe.
$symbols = $symbols | Sort-Object -Unique

$def = "LIBRARY opencv_world4_maa`r`nEXPORTS`r`n"
$def += ($symbols | ForEach-Object { "  $_" }) -join "`r`n"
$def += "`r`n"
Set-Content -Path $DefPath -Value $def -Encoding ASCII

Write-Host ("Built DEF with {0} symbols" -f $symbols.Count)

# Build the import library.
& $lib /DEF:$DefPath /OUT:$LibPath /MACHINE:X64 /NOLOGO
if ($LASTEXITCODE -ne 0) { throw "lib.exe failed with exit code $LASTEXITCODE" }

Remove-Item (Join-Path $PSScriptRoot '..\externals\_exports_raw.txt') -ErrorAction SilentlyContinue
Write-Host "OK -> $LibPath"