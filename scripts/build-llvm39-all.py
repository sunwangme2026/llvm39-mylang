"""把 lld 的 COFF 驱动编进 LLVM 的 DLL，导出一个 C 函数 lld_coff_link_main。

产物：
  D:\\ll39\\build\\LLVM39ALL.dll   LLVM（X86 + core/codegen）+ lld COFF + C API
  D:\\ll39\\build\\LLVM39ALL.lib   导入库
导出表只有：813 个 C API 符号 + lld_coff_link_main。
"""

import os
import subprocess
import sys

BUILD = r"D:\ll39\build"
DEF = os.path.join(BUILD, "LLVM39ALL.def")
DLL = os.path.join(BUILD, "LLVM39ALL.dll")
IMPLIB = os.path.join(BUILD, "LLVM39ALL.lib")
VCVARS = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
DIA = r"C:\Program Files\Microsoft Visual Studio\2022\Community\DIA SDK\lib\amd64\diaguids.lib"
C_API_FILE = r"D:\mmgame\hft-work\llvm39-symbols.txt"
LLD_C_API_OBJ = r"D:\ll39\lldc\lld_c_api.obj"

SYS_LIBS = ("ntdll.lib psapi.lib shell32.lib ole32.lib advapi32.lib user32.lib "
            "gdi32.lib uuid.lib oleaut32.lib")

c_api = [line.strip() for line in open(C_API_FILE, encoding="utf-8") if line.strip()]
exports = sorted(set(c_api) | {"lld_coff_link_main"})

with open(DEF, "w", encoding="utf-8", newline="\r\n") as fh:
    fh.write("LIBRARY LLVM39ALL\nEXPORTS\n")
    for name in exports:
        fh.write("    %s\n" % name)
print("导出:", len(exports))

libdir = os.path.join(BUILD, "lib")
llvm_libs = [os.path.join(libdir, f) for f in sorted(os.listdir(libdir))
             if f.startswith("LLVM") and f.endswith(".lib")
             and not f.startswith(("LLVM39MIN", "LLVM39CXX", "LLVM39ALL"))]
lld_libs = [os.path.join(libdir, f) for f in
            ("lldCOFF.lib", "lldConfig.lib", "lldCore.lib", "lldReaderWriter.lib",
             "lldYAML.lib")]

cmd = ('link /nologo /DLL /DEF:"%s" /OUT:"%s" /IMPLIB:"%s" "%s" "%s" %s %s %s'
       % (DEF, DLL, IMPLIB, DIA, LLD_C_API_OBJ,
          " ".join('"%s"' % l for l in llvm_libs),
          " ".join('"%s"' % l for l in lld_libs), SYS_LIBS))
full = '"%s" >nul 2>&1 && %s' % (VCVARS, cmd)
p = subprocess.run(full, shell=True, capture_output=True, text=True,
                   encoding="mbcs", errors="replace")
if p.returncode != 0:
    print((p.stdout or "") + (p.stderr or ""))
    sys.exit(1)

print("DLL %.2f MB  %s" % (os.path.getsize(DLL) / 1048576, DLL))
print("导入库 %.2f MB" % (os.path.getsize(IMPLIB) / 1048576))
