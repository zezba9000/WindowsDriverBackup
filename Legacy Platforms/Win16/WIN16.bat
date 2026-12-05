echo off
rem Copy or rename this launcher to WIN16.BAT on DOS.
if "%OS%"=="Windows_NT" goto windows
if exist %0\..\DOSDRV.EXE goto adjacent
if exist %0\..\..\DOS\DOSDRV.EXE goto shared
DOSDRV.EXE -win16 %1 %2 %3 %4 %5 %6 %7 %8 %9
goto done
:adjacent
%0\..\DOSDRV.EXE -win16 %1 %2 %3 %4 %5 %6 %7 %8 %9
goto done
:shared
%0\..\..\DOS\DOSDRV.EXE -win16 %1 %2 %3 %4 %5 %6 %7 %8 %9
goto done
:windows
echo Exit Windows and run WIN16.BAT from a DOS command prompt.
exit /b 1
:done
