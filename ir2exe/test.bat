@echo off
rem ir2exe smoke test: LLVM 3.9 codegen + lld 3.9 link, no MSVC linker involved.
setlocal
set TOOL=D:\ll39\bin\ir2exe.exe
if not exist "%TOOL%" (
  echo ir2exe.exe not found, run build.bat first
  exit /b 1
)
cd /d %~dp0

echo === hello: console app, lld-link + UCRT import libs ===
"%TOOL%" examples\hello.ll -o out\hello.exe || exit /b 1
out\hello.exe
echo     exit code = %ERRORLEVEL%   (expected 0)

echo.
echo === tiny: no CRT at all, raw entry maincc ===
"%TOOL%" examples\tiny.ll -o out\tiny.exe --no-crt --entry maincc || exit /b 1
out\tiny.exe
echo     exit code = %ERRORLEVEL%   (expected 42)

echo.
echo === sizes ===
for %%f in (out\hello.exe out\tiny.exe) do echo     %%~zf bytes  %%f
