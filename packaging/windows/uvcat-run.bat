@echo off
setlocal
rem When launched with no arguments (Start menu / desktop shortcut) and uvcat
rem is installed as a running Windows service, just open the web UI instead of
rem starting a second console instance that would conflict on port 8730.
if not "%~1"=="" goto run
sc query uvcat >nul 2>&1
if errorlevel 1 goto run
sc query uvcat 2>nul | find "RUNNING" >nul
if not errorlevel 1 (
  start "" "http://127.0.0.1:8730/"
  exit /b 0
)
echo uvcat is installed as a Windows service but is not running.
echo Start the "uvcat" service from services.msc, or from an elevated prompt:
echo     sc start uvcat
exit /b 1

:run
rem Start uvcat with the bundled web UI. Extra arguments are passed through.
"%~dp0uvcat.exe" --web-root "%~dp0web" %*
