"""迭代式裁剪（v2）：导出集合 = 「lld/ir2exe 需要的外部符号」∩「LLVM 静态库里定义的符号」。

v1 的坑：用 `@llvm@@` 过滤会把 lld 自己的符号（参数里有 llvm::StringRef）也带进来。
改成用「这条符号在 LLVM 静态库里有定义」来判定，准确。
"""

import os
import re
import subprocess
import sys

BUILD = r"D:\ll39\build"
DEF = os.path.join(BUILD, "LLVM39MIN.def")
DLL = os.path.join(BUILD, "LLVM39MIN.dll")
IMPLIB = os.path.join(BUILD, "LLVM39MIN.lib")
VCVARS = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
DIA = r"C:\Program Files\Microsoft Visual Studio\2022\Community\DIA SDK\lib\amd64\diaguids.lib"
NM = os.path.join(BUILD, "bin", "llvm-nm.exe")
C_API_FILE = r"D:\mmgame\hft-work\llvm39-symbols.txt"
DEFINED_FILE = os.path.join(BUILD, "LLVM39CXX.syms.txt")

SYS_LIBS = ("ntdll.lib psapi.lib shell32.lib ole32.lib advapi32.lib user32.lib "
            "gdi32.lib uuid.lib oleaut32.lib")

LLD_OBJ = os.path.join(BUILD, r"tools\lld\tools\lld\CMakeFiles\lld.dir\lld.cpp.obj")
LLD_LIB_NAMES = ("lldCOFF.lib", "lldConfig.lib", "lldCore.lib",
                 "lldReaderWriter.lib", "lldYAML.lib")
LLD_LIBS = " ".join(os.path.join(BUILD, "lib", x) for x in LLD_LIB_NAMES)
LLD_OUT = os.path.join(BUILD, "bin", "lld-link-min.exe")
IR2EXE_OBJ = r"D:\ll39\ir2exe\src\ir2exe.obj"
IR2EXE_OUT = os.path.join(BUILD, "bin", "ir2exe-min.exe")


def run(cmd):
    full = '"%s" >nul 2>&1 && %s' % (VCVARS, cmd)
    p = subprocess.run(full, shell=True, capture_output=True, text=True,
                       encoding="mbcs", errors="replace")
    return p.returncode, (p.stdout or "") + (p.stderr or "")


def undefined(paths):
    syms = set()
    for path in paths:
        if not os.path.exists(path):
            continue
        out = subprocess.run([NM, "--undefined-only", path], capture_output=True,
                             text=True, encoding="mbcs", errors="replace").stdout
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 2 and parts[-2] == "U":
                syms.add(parts[-1])
    return syms


def llvm_defined():
    if not os.path.exists(DEFINED_FILE):
        sys.exit("缺少符号清单，先跑 gen-llvm39-cxx-def.py")
    return {line.strip() for line in open(DEFINED_FILE, encoding="utf-8") if line.strip()}


def initial_exports(defined):
    needed = undefined([LLD_OBJ] + [os.path.join(BUILD, "lib", x) for x in LLD_LIB_NAMES])
    needed |= undefined([IR2EXE_OBJ])
    c_api = {line.strip() for line in open(C_API_FILE, encoding="utf-8") if line.strip()}
    return (needed & defined) | c_api


def write_def(names):
    with open(DEF, "w", encoding="utf-8", newline="\r\n") as fh:
        fh.write("LIBRARY LLVM39MIN\nEXPORTS\n")
        for s in sorted(set(names)):
            fh.write("    %s\n" % s)


def link_dll():
    libs = " ".join(os.path.join(BUILD, "lib", f)
                    for f in sorted(os.listdir(os.path.join(BUILD, "lib")))
                    if f.startswith("LLVM") and f.endswith(".lib")
                    and not f.startswith(("LLVM39MIN", "LLVM39CXX")))
    return run('link /nologo /DLL /DEF:"%s" /OUT:"%s" /IMPLIB:"%s" "%s" %s %s'
               % (DEF, DLL, IMPLIB, DIA, libs, SYS_LIBS))


def link_lld():
    res = ""
    for root, _, files in os.walk(os.path.join(BUILD, "tools", "lld", "tools", "lld")):
        for f in files:
            if f.endswith(".res"):
                res = os.path.join(root, f)
    return run('link /nologo /SUBSYSTEM:CONSOLE /INCREMENTAL:NO /OUT:"%s" "%s" "%s" %s "%s" '
               'psapi.lib shell32.lib ole32.lib uuid.lib kernel32.lib user32.lib gdi32.lib '
               'advapi32.lib oleaut32.lib'
               % (LLD_OUT, LLD_OBJ, res, LLD_LIBS, IMPLIB))


def link_ir2exe():
    return run('link /nologo /SUBSYSTEM:CONSOLE /INCREMENTAL:NO /OUT:"%s" "%s" "%s" '
               'psapi.lib shell32.lib ole32.lib kernel32.lib advapi32.lib'
               % (IR2EXE_OUT, IR2EXE_OBJ, IMPLIB))


def missing_from(log):
    names = set()
    for line in log.splitlines():
        if "LNK2019" in line or "LNK2001" in line:
            for m in re.finditer(r'"(\?[^"]+)"', line):
                names.add(m.group(1))
    return names


defined = llvm_defined()
names = initial_exports(defined)
print("初始导出:", len(names))

for round_no in range(1, 10):
    write_def(names)
    rc, log = link_dll()
    if rc != 0:
        miss = missing_from(log) & defined
        print("round %d: DLL 链接失败，缺 %d 个" % (round_no, len(miss)))
        if not miss:
            print(log[-1500:])
            sys.exit(1)
        names |= miss
        continue

    rc_l, log_l = link_lld()
    rc_i, log_i = link_ir2exe()
    miss = (missing_from(log_l) | missing_from(log_i)) & defined
    if not miss:
        print("round %d: 全部链通，导出 %d 个符号" % (round_no, len(names)))
        break
    print("round %d: 工具缺 %d 个符号，继续" % (round_no, len(miss)))
    names |= miss
else:
    sys.exit("轮数超限")

for label, path in (("DLL", DLL), ("lld-link", LLD_OUT), ("ir2exe", IR2EXE_OUT)):
    print("%-9s %7.2f MB  %s" % (label, os.path.getsize(path) / 1048576, path))
