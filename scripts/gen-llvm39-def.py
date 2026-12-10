"""从 LLVM 3.9.1 的静态库里抽出 C API 符号，生成 DLL 用的 .def。

LLVM 3.9 在 MSVC 上不支持 LLVM_BUILD_LLVM_DYLIB，所以自己造一个 DLL：
把所有静态库链成一个 LLVM39.dll，导出 llvm-c 那套 C 接口。
"""

import glob
import os
import re
import subprocess

BUILD = r"D:\ll39\build"
VCVARS = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
OUT_DEF = r"D:\ll39\build\LLVM39.def"
OUT_SYMS = r"D:\mmgame\hft-work\llvm39-symbols.txt"

libs = sorted(glob.glob(os.path.join(BUILD, "lib", "LLVM*.lib")))
print("静态库:", len(libs))

symbols = set()
for i, lib in enumerate(libs, 1):
    cmd = '"%s" >nul 2>&1 && dumpbin /symbols "%s"' % (VCVARS, lib)
    try:
        out = subprocess.run(cmd, shell=True, capture_output=True, text=True,
                             encoding="mbcs", errors="replace").stdout
    except Exception as exc:  # noqa: BLE001
        print("skip", lib, exc)
        continue
    for line in out.splitlines():
        m = re.search(r"External\s+\|\s+(LLVM[A-Za-z0-9_]+)\s*$", line)
        if m:
            symbols.add(m.group(1))
    if i % 10 == 0:
        print("  %d/%d libs, %d symbols" % (i, len(libs), len(symbols)))

print("C API 符号:", len(symbols))

defs = sorted(symbols)
with open(OUT_SYMS, "w", encoding="utf-8", newline="\n") as fh:
    fh.write("\n".join(defs) + "\n")

with open(OUT_DEF, "w", encoding="utf-8", newline="\r\n") as fh:
    fh.write("LIBRARY LLVM39\nEXPORTS\n")
    for s in defs:
        fh.write("    %s\n" % s)
print("写入", OUT_DEF)
