@echo off
rem DOSDRV.EXE handles boot drive detection and startup file parsing.
if "%OS%"=="Windows_NT" goto windows
if exist %0\..\DOSDRV.EXE goto adjacent
DOSDRV.EXE %1 %2 %3 %4 %5 %6 %7 %8 %9
goto done
:adjacent
%0\..\DOSDRV.EXE %1 %2 %3 %4 %5 %6 %7 %8 %9
goto done
:windows
echo Run DOS.BAT from a DOS command prompt.
exit /b 1
:done
