"""把 lld 3.9 裁成 COFF-only（Windows 用得上就这一个后端）。

参考体积：完整 lld-link.exe 17.5 MB；只留 COFF 后大约一半。

改动：
1. lld/lib/CMakeLists.txt：不再加 ELF / MachO 的源码目录
2. lld/tools/lld/CMakeLists.txt：不再链 lldELF / lldMachO
3. lld/tools/lld/lld.cpp：分派里去掉 elf / mach_o 分支
4. lld/CMakeLists.txt：不再 add_subdirectory(ELF/MachO) 及其测试
"""

import io
import os

ROOT = r"D:\ll39\llvm-3.9.1.src\tools\lld"


def patch(path, pairs, label):
    with io.open(path, encoding="utf-8") as fh:
        text = fh.read()
    changed = False
    for old, new in pairs:
        if old in text:
            text = text.replace(old, new, 1)
            changed = True
    if not changed:
        print("skip (no change):", label)
        return
    with io.open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    print("patched:", label)


# 1. lib 里去掉 ELF / MachO 子目录
patch(
    os.path.join(ROOT, "lib", "CMakeLists.txt"),
    [
        ("add_subdirectory(ELF)\n", ""),
        ("add_subdirectory(MachO)\n", ""),
    ],
    "lib/CMakeLists.txt drops ELF/MachO",
)

# 2. 工具链接库
patch(
    os.path.join(ROOT, "tools", "lld", "CMakeLists.txt"),
    [
        ("  lldELF\n", ""),
    ],
    "tools/lld drops lldELF",
)

# 3. 顶层：不再进 ELF/MachO 目录（含它们自己的 test/utils）
patch(
    os.path.join(ROOT, "CMakeLists.txt"),
    [
        ("add_subdirectory(ELF)\n", ""),
        ("add_subdirectory(MachO)\n", ""),
    ],
    "top CMakeLists drops ELF/MachO",
)

# 4. lld.cpp：只保留 COFF 分支
patch(
    os.path.join(ROOT, "tools", "lld", "lld.cpp"),
    [
        ("""  case Flavor::Gnu:
    return !elf::link(Args);""",
         """  case Flavor::Gnu:
    llvm_unreachable("ELF support is not built into this COFF-only lld");"""),
        ("""  case Flavor::Darwin:
    return !mach_o::link(Args);""",
         """  case Flavor::Darwin:
    llvm_unreachable("MachO support is not built into this COFF-only lld");"""),
    ],
    "lld.cpp keeps COFF only",
)
