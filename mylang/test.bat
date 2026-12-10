@echo off
rem mylang 冒烟测试：把每个例子编成 exe 并运行。
setlocal
set ML=D:\ll39\bin\mylang.exe
if not exist "%ML%" (
  echo mylang.exe not found, run build.bat first
  exit /b 1
)
cd /d %~dp0
if not exist out mkdir out

for %%f in (examples\*.my) do (
  echo === %%~nf
  "%ML%" build "%%f" -o "out\%%~nf.exe" || exit /b 1
  out\%%~nf.exe
  if errorlevel 1 exit /b 1
  echo.
)

echo all examples built and ran.
