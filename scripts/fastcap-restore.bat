@echo off
REM ============================================================
REM  MaaFastcap one-click restore
REM  Run this after an official MAA update overwrote our DLL.
REM  Double-click is enough. Make sure MAA.exe is NOT running.
REM ============================================================
setlocal
set PS1=%~dp0fastcap-restore.ps1

if not exist "%PS1%" (
  echo [FAIL] fastcap-restore.ps1 not found next to this .bat
  pause
  exit /b 1
)

powershell -NoProfile -ExecutionPolicy Bypass -File "%PS1%" %*
set RC=%ERRORLEVEL%
echo.
if "%RC%"=="0" (echo Done.) else (echo Finished with exit code %RC%.)
pause
exit /b %RC%
