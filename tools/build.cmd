@echo off
rem Builds targets in build\main. Usage: build.cmd [target...]
setlocal
call "%~dp0vsenv.cmd" || exit /b 3
set "ROOT=%~dp0.."
rem Below-normal priority: the game and the desktop stay smooth while it compiles and links.
start "" /b /wait /belownormal cmake --build "%ROOT%\build\main" --target %*
if errorlevel 1 exit /b 1
exit /b 0
