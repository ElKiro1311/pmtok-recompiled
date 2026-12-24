@echo off
rem PMTOK Recomp: same as play.cmd, but skips the start screen and boots straight into the game,
rem with the settings it already has (the in-game menu changes them). If the game files aren't ready
rem for this version (the first time, after an update with new game code, a setup cut half way), it opens
rem the start screen instead, like play.cmd.
setlocal
if not defined MSYS2_ROOT set "MSYS2_ROOT=C:\msys64"
set "PATH=%MSYS2_ROOT%\ucrt64\bin;%PATH%"
cd /d "%~dp0"

if exist "%~dp0pmtok-recomp.exe" set "EXE=%~dp0pmtok-recomp.exe"
if not defined EXE if exist "%~dp0build\pmtok-recomp.exe" set "EXE=%~dp0build\pmtok-recomp.exe"
if not defined EXE goto missing_exe

"%EXE%" --ready "%~dp0extracted" >nul 2>&1
if errorlevel 1 goto setup
start "" /D "%~dp0" "%EXE%" --play "%~dp0extracted"
exit /b 0

:setup
start "" /D "%~dp0" "%EXE%"
exit /b 0

:missing_exe
echo pmtok-recomp.exe was not found in this folder or in its build subfolder.
echo Build it first: see "Building" in README.md (or README.es.md).
pause
exit /b 1
