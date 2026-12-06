@echo off
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0"
set "PYTHONUTF8=1"
set "BASEPY=%USERPROFILE%\.platformio\penv\Scripts\python.exe"
set "VENV=%LOCALAPPDATA%\FLASHPRO-security-tools\esptool451"
set "EAZYTECH_SECPY=%VENV%\Scripts\python.exe"
if not exist "%BASEPY%" (echo PlatformIO Python missing & exit /b 1)
"%BASEPY%" scripts\eazytech.py init
if errorlevel 1 exit /b 1
"%BASEPY%" -m platformio run -e esp32dev
if errorlevel 1 exit /b 1
"%BASEPY%" scripts\eazytech.py verify

if errorlevel 1 (echo FAILED & pause & exit /b 1)
echo Done.
pause
