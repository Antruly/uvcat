@echo off
setlocal
rem Start uvcat with the bundled web UI. Extra arguments are passed through.
"%~dp0uvcat.exe" --web-root "%~dp0web" %*
