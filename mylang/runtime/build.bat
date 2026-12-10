@echo off
rem Build mylangrt.lib (the static runtime linked into every generated exe).
rem Same rt.c is also compiled into mylang.exe with ML_RT_EXPORT so the JIT can
rem resolve the very same symbol names from the host's export table.
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
set LIBDIR=D:\ll39\bin\libs
if not exist "%LIBDIR%" mkdir "%LIBDIR%"

cd /d %~dp0
cl /nologo /c /O2 /MD /W3 /utf-8 /GS- rt.c /Fo:rt.obj || exit /b 1
lib /nologo /out:mylangrt.lib rt.obj || exit /b 1
copy /y mylangrt.lib "%LIBDIR%" >nul
del /q rt.obj
echo built %LIBDIR%\mylangrt.lib
