@echo off
rem Build mylang.exe (links against LLVM39ALL.dll: LLVM 3.9.1 x86 + lld COFF).
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
set LLVM=D:\ll39
set OUT=D:\ll39\bin

if not exist "%OUT%" mkdir "%OUT%"

cl /nologo /O2 /MD /EHsc /std:c++17 /utf-8 ^
   D:\ll39\mylang\src\main.cpp D:\ll39\mylang\src\repl.cpp ^
   D:\ll39\mylang\runtime\rt.c /DML_RT_EXPORT /GS- ^
   /I %LLVM%\llvm-3.9.1.src\include /I %LLVM%\build\include ^
   /Fe:"%OUT%\mylang.exe" ^
   /link /LIBPATH:%LLVM%\build LLVM39ALL.lib || exit /b 1

copy /y "%LLVM%\build\LLVM39ALL.dll" "%OUT%" >nul
echo built %OUT%\mylang.exe
