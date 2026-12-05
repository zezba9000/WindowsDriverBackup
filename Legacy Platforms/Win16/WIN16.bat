echo off
if "%OS%"=="Windows_NT" goto windows
if exist %0\..\WIN16DRV.EXE goto adjacent
WIN16DRV.EXE %1 %2 %3 %4 %5 %6 %7 %8 %9
goto done
:adjacent
%0\..\WIN16DRV.EXE %1 %2 %3 %4 %5 %6 %7 %8 %9
goto done
:windows
echo Exit Windows and run WIN16.BAT from a DOS command prompt.
exit /b 1
:done
