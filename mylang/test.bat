@echo off
rem Thin wrapper: real test runner is test.ps1 (batch + nested blocks is too fragile).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0test.ps1"
exit /b %ERRORLEVEL%
