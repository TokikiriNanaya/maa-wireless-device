# Downloads a slim subset of OpenCV 4.x headers (core + imgproc + imgcodecs
# modules) so the DLL can #include <opencv2/core/mat.hpp> without needing a
# full OpenCV install on the build host. We link against the runtime DLL the
# MAA client ships; this script only handles the compile-time headers.
#
# Idempotent: skipped if externals/opencv/include/opencv2/core/mat.hpp exists.

[CmdletBinding()]
param(
    [string]$IncludeDest = (Join-Path $PSScriptRoot '..\externals\opencv\include'),
    [string]$Version = "4.10.0"
)

$ErrorActionPreference = 'Stop'

$probe = Join-Path $IncludeDest 'opencv2\core\mat.hpp'
if (Test-Path $probe) {
    Write-Host "OpenCV headers already present at $IncludeDest — skipping."
    exit 0
}

$zipUrl = "https://github.com/opencv/opencv/archive/refs/tags/$Version.zip"
$work   = Join-Path ([System.IO.Path]::GetTempPath()) "maa-fastcap-opencv"
$zip    = Join-Path $work "opencv-$Version.zip"

New-Item -ItemType Directory -Force -Path $work | Out-Null
Write-Host "Downloading OpenCV $Version source from $zipUrl"
Invoke-WebRequest -Uri $zipUrl -OutFile $zip -UseBasicParsing

Add-Type -AssemblyName System.IO.Compression.FileSystem
$zipStream = [System.IO.Compression.ZipFile]::OpenRead($zip)

# We pull opencv2/ headers from core, imgproc, imgcodecs modules. That's all
# the cv::Mat class transitively needs.
$want = @('core', 'imgproc', 'imgcodecs')
$copied = 0
foreach ($e in $zipStream.Entries) {
    if ($e.FullName -like '*/') { continue }
    $matched = $false
    foreach ($mod in $want) {
        $prefix = "opencv-$Version/modules/$mod/include/"
        if ($e.FullName.StartsWith($prefix)) {
            $rel = $e.FullName.Substring($prefix.Length)   # "opencv2/core/mat.hpp"
            $dst = Join-Path $IncludeDest $rel
            New-Item -ItemType Directory -Force -Path (Split-Path $dst) | Out-Null
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($e, $dst, $true) | Out-Null
            $copied++
            $matched = $true
            break
        }
    }
}
$zipStream.Dispose()
Write-Host "Extracted $copied header files into $IncludeDest"

Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
Write-Host "Done."