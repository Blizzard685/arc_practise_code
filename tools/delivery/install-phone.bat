@echo off
rem Installs the package that sits in this folder onto a phone connected by USB.
rem Double-click this file. Nothing is downloaded and nothing is deleted.
chcp 65001 >nul 2>&1
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install-phone.ps1"
echo.
echo Press any key to close this window.
pause >nul
