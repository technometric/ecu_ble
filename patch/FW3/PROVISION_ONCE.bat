@echo off
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0"
set "PYTHONUTF8=1"
set "BASEPY=%USERPROFILE%\.platformio\penv\Scripts\python.exe"
set "VENV=%LOCALAPPDATA%\FLASHPRO-security-tools\esptool451"
set "EAZYTECH_SECPY=%VENV%\Scripts\python.exe"
if not exist "%BASEPY%" (echo PlatformIO Python missing & exit /b 1)
set "PORT=COM5"
set /p "PORT=Serial port [COM5]: "
"%BASEPY%" scripts\eazytech.py provision --port "%PORT%"

if errorlevel 1 (echo FAILED & pause & exit /b 1)
echo Done.
pause
