@echo off
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0"
set "PYTHONUTF8=1"
set "BASEPY=%USERPROFILE%\.platformio\penv\Scripts\python.exe"
set "VENV=%LOCALAPPDATA%\FLASHPRO-security-tools\esptool451"
set "EAZYTECH_SECPY=%VENV%\Scripts\python.exe"
if not exist "%BASEPY%" (echo PlatformIO Python missing & exit /b 1)
if not exist "%EAZYTECH_SECPY%" "%BASEPY%" -m venv "%VENV%"
if errorlevel 1 exit /b 1
"%EAZYTECH_SECPY%" -m pip install "esptool==4.5.1" "bitstring==3.1.9"

if errorlevel 1 (echo FAILED & pause & exit /b 1)
echo Done.
pause
