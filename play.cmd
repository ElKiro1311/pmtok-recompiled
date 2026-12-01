@echo off
rem PMTOK Recomp: starts the program. Its first screen is the start screen, where you pick the folder
rem with your own extracted game files (exefs and romfs of version 1.0.0) and, the first time, the game's
rem code is built for your PC. After that, PLAY starts the game.
rem
rem Controls (Switch style, by the button's position):
rem   move: left stick / d-pad; keyboard W A S D or the arrow keys
rem   A (talk, confirm, attack): right button (Xbox B) / K
rem   B (cancel): bottom button (Xbox A) / J
rem   X (items): top button (Xbox Y) / L      Y (map): left button (Xbox X) / I
rem   + (menu): Start / Enter       - : Back / Backspace      L / R: Q / E      ZL / ZR: 1 / 3
rem   Esc or F1: the program's menu (its Controls tab changes them); F11 or Alt+Enter: full screen
setlocal
if not defined MSYS2_ROOT set "MSYS2_ROOT=C:\msys64"
set "PATH=%MSYS2_ROOT%\ucrt64\bin;%PATH%"
cd /d "%~dp0"

if exist "%~dp0pmtok-recomp.exe" set "EXE=%~dp0pmtok-recomp.exe"
if not defined EXE if exist "%~dp0build\pmtok-recomp.exe" set "EXE=%~dp0build\pmtok-recomp.exe"
if not defined EXE goto missing_exe

start "" /D "%~dp0" "%EXE%"
exit /b 0

:missing_exe
echo pmtok-recomp.exe was not found in this folder or in its build subfolder.
echo Build it first: see "Building" in README.md (or README.es.md).
pause
exit /b 1
