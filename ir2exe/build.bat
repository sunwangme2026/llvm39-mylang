@echo off
rem Build ir2exe.exe (links against the minimal LLVM 3.9.1 DLL).
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
set SRC=D:\ll39\llvm-3.9.1.src
set BLD=D:\ll39\build
set OUT=D:\ll39\bin

if not exist "%OUT%" mkdir "%OUT%"

cl /nologo /O2 /MD /EHsc /std:c++17 /utf-8 ^
   D:\ll39\ir2exe\src\ir2exe.cpp ^
   /I %SRC%\include /I %BLD%\include ^
   /Fe:"%OUT%\ir2exe.exe" ^
   /link /LIBPATH:%BLD% LLVM39ALL.lib || exit /b 1

copy /y "%BLD%\LLVM39ALL.dll" "%OUT%" >nul
echo built %OUT%\ir2exe.exe



