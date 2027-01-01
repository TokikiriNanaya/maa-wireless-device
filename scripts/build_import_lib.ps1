# Builds opencv_world4_maa.lib (the MSVC import library) from
# opencv_world4_maa.dll so MSVC's linker can resolve our OpenCV references.
# Skips when the existing .lib is newer than the .dll (unless -Force).

[CmdletBinding()]
param(
    [string]$DllPath = (Join-Path $PSScriptRoot '..\externals\opencv_world4_maa.dll'),
    [string]$LibPath = (Join-Path $PSScriptRoot '..\externals\opencv_world4_maa.lib'),
    [string]$DefPath = (Join-Path $PSScriptRoot '..\externals\opencv_world4_maa.def'),
    [switch]$Force = $false
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path $DllPath)) {
    throw "DLL not found: $DllPath. Copy opencv_world4_maa.dll from the MAA client root into externals/ first."
}

$dst = Get-Item $LibPath -ErrorAction SilentlyContinue
if (-not $Force -and $dst -and $dst.LastWriteTime -gt (Get-Item $DllPath).LastWriteTime) {
    Write-Host "Import lib up-to-date, skipping: $LibPath"
    exit 0
}

# Find dumpbin + lib from a recent Visual Studio (version-sort MSVC folders).
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio with the C++ x64 workload was not found." }
$msvcRoot = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory |
    Sort-Object { [version]$_.Name } | Select-Object -Last 1 -ExpandProperty FullName
$vcTools = Join-Path $msvcRoot 'bin\Hostx64\x64'
$dumpbin = Join-Path $vcTools 'dumpbin.exe'
$lib     = Join-Path $vcTools 'lib.exe'
if (-not (Test-Path $dumpbin) -or -not (Test-Path $lib)) {
    throw "Could not find dumpbin.exe / lib.exe under $vcTools"
}

# Keep dumpbin scratch output outside the repo tree.
$tmpRaw = Join-Path ([System.IO.Path]::GetTempPath()) ("maa-wireless-device-exports-{0}.txt" -f [guid]::NewGuid().ToString('N'))
try {
    Write-Host "Exporting symbols from $DllPath..."
    & {
        $ErrorActionPreference = 'Continue'
        & $dumpbin /EXPORTS /NOLOGO $DllPath | Out-File -FilePath $tmpRaw -Encoding ASCII
    }
    if ($LASTEXITCODE -ne 0) { throw "dumpbin failed with exit code $LASTEXITCODE" }

    $symbols = [System.Collections.Generic.List[string]]::new()
    $inTable = $false
    foreach ($line in Get-Content $tmpRaw) {
        if ($line -match '^\s*ordinal\s+hint\s+RVA\s+name\s*$') { $inTable = $true; continue }
        if ($inTable -and $line -match '^\s*Summary\s*=\s*\d+') { break }
        if (-not $inTable -or $line -match '^\s*$') { continue }
        if ($line -match '^\s*([0-9A-Fa-f]+)\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\S+)\s*$') {
            $symbols.Add($Matches[2])
            continue
        }
        if ($line -match '^\s*([0-9A-Fa-f]+)\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s*\(\s*nonexistent\)\s*$') {
            continue
        }
        if ($line -match '^\s*exported name\:\s*(\S+)\s*$') {
            $symbols.Add($Matches[1])
        }
    }

    $unique = $symbols | Sort-Object -Unique
    $def = "LIBRARY opencv_world4_maa`r`nEXPORTS`r`n"
    $def += ($unique | ForEach-Object { "  $_" }) -join "`r`n"
    $def += "`r`n"
    [System.IO.File]::WriteAllText($DefPath, $def, [System.Text.Encoding]::ASCII)
    Write-Host ("Built DEF with {0} symbols" -f $unique.Count)
} finally {
    if (Test-Path $tmpRaw) { [System.IO.File]::Delete($tmpRaw) }
}

# lib.exe overwrites the target import library directly.
& {
    $ErrorActionPreference = 'Continue'
    & $lib /DEF:$DefPath /OUT:$LibPath /MACHINE:X64 /NOLOGO
}
if ($LASTEXITCODE -ne 0) { throw "lib.exe failed with exit code $LASTEXITCODE" }
Write-Host "OK -> $LibPath"
