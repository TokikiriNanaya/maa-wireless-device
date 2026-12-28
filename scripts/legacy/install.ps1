[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$ClientDir,
    [string]$AdbExe = "adb"
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$dll      = Join-Path $repoRoot 'out\MaaAdbControlUnit.dll'
$opencv   = Join-Path $repoRoot 'out\opencv_world4_maa.dll'

if (-not (Test-Path $dll))    { throw "Missing $dll - run scripts/build_local.ps1 (or the CI workflow) first." }
if (-not (Test-Path $opencv)) { throw "Missing $opencv - should be next to MaaAdbControlUnit.dll in out/." }

if (-not (Test-Path $ClientDir)) { throw "ClientDir not found: $ClientDir" }

# --- 1. back up the official DLL (first run only) ------------------------
Write-Host "==> Backing up official DLL (first run only)"
$orig = Join-Path $ClientDir 'MaaAdbControlUnit.dll.official.bak'
if (-not (Test-Path $orig)) {
    Copy-Item (Join-Path $ClientDir 'MaaAdbControlUnit.dll') $orig
    Write-Host "  -> $orig"
} else {
    Write-Host "  backup already exists, leaving alone"
}

# --- 2. install the fastcap DLL -----------------------------------------
Write-Host "==> Copying fast DLL into client root"
Copy-Item $dll (Join-Path $ClientDir 'MaaAdbControlUnit.dll') -Force

$opencvDst = Join-Path $ClientDir 'opencv_world4_maa.dll'
if (-not (Test-Path $opencvDst)) {
    Copy-Item $opencv $opencvDst -Force
    Write-Host "  copied opencv_world4_maa.dll (client was missing it)"
} else {
    Write-Host "  opencv_world4_maa.dll already present in client dir"
}

# --- 3. version-tagged source copy (target of the one-click restore) ----
# MAA updates overwrite MaaAdbControlUnit.dll (whole-dir extract), so keep a
# copy that MAA never touches, named MaaAdbControlUnit.dll.fastcap-<ver>.
$ver = 'unknown'
$bytes = [System.IO.File]::ReadAllBytes($dll)
$ascii = [System.Text.Encoding]::ASCII.GetString($bytes)
if ($ascii -match 'MaaFastcap-([0-9]+\.[0-9]+\.[0-9]+)') { $ver = $Matches[1] }
$tagged = Join-Path $ClientDir ("MaaAdbControlUnit.dll.fastcap-{0}" -f $ver)
Copy-Item $dll $tagged -Force
Write-Host "==> Source copy for one-click restore: MaaAdbControlUnit.dll.fastcap-$ver"

# --- 4. put the one-click restore kit next to the client ----------------
foreach ($name in 'fastcap-restore.ps1', 'fastcap-restore.bat') {
    $s = Join-Path $PSScriptRoot $name
    if (Test-Path $s) {
        Copy-Item $s (Join-Path $ClientDir $name) -Force
        Write-Host "  placed $name"
    }
}

Write-Host ""
Write-Host "Done. In the MAA client:"
Write-Host "  Connection settings -> Touch mode -> MaaFwAdb (experimental)"
Write-Host "  Re-connect to take effect (DroidCast / minitouch on device are managed by the DLL)"
Write-Host ""
Write-Host "After a MAA program update overwrites the DLL, run:  fastcap-restore.bat"
Write-Host "To restore the official DLL:"
Write-Host "  Copy-Item '$orig' (Join-Path '$ClientDir' 'MaaAdbControlUnit.dll') -Force"
