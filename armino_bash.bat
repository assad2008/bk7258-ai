@echo off
rem Launch Armino Bash for the YeeESP32AI BK7258 project
set "ARMINO_BASH_PATH=%~dp0Armino-Bash"
set "WINPTY=1"
set "HOME=%ARMINO_BASH_PATH%"
"%ARMINO_BASH_PATH%\Tools\Git\2.55.0\bin\bash.exe" --login -i
