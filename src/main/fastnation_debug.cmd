@echo off
rem Starts fastnation.exe with its diagnostics on (see Reporting bugs in the README). Arguments are passed on.
start "" "%~dp0fastnation.exe" --debug %*
