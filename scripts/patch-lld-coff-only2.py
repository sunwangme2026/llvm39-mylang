"""lld 3.9 裁成 COFF-only，第二轮：真正去掉 ELF / MachO 依赖。

1. tools/lld/lld.cpp：分派只留 WinLink
2. lib/Driver/CMakeLists.txt：去掉 DarwinLdDriver.cpp / lldMachO / Darwin tablegen
"""

import io
import os

ROOT = r"D:\ll39\llvm-3.9.1.src\tools\lld"


def rewrite(path, old, new, label):
    with io.open(path, encoding="utf-8") as fh:
        text = fh.read()
    if old not in text:
        raise SystemExit("anchor missing: " + label)
    text = text.replace(old, new, 1)
    with io.open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    print("patched:", label)


# 1. lld.cpp：只留 COFF 分支
rewrite(
    os.path.join(ROOT, "tools", "lld", "lld.cpp"),
    """  switch (parseFlavor(Args)) {
  case Gnu:
    return !elf::link(Args);
  case WinLink:
    return !coff::link(Args);
  case Darwin:
    return !mach_o::link(Args);
  default:""",
    """  switch (parseFlavor(Args)) {
  case Gnu:
    die("this lld is built COFF-only (no ELF support)");
  case WinLink:
    return !coff::link(Args);
  case Darwin:
    die("this lld is built COFF-only (no MachO support)");
  default:""",
    "lld.cpp: COFF-only dispatch",
)

# 2. lib/Driver：去掉 MachO 驱动和它的 tablegen
rewrite(
    os.path.join(ROOT, "lib", "Driver", "CMakeLists.txt"),
    """set(LLVM_TARGET_DEFINITIONS DarwinLdOptions.td)
tablegen(LLVM DarwinLdOptions.inc -gen-opt-parser-defs)
add_public_tablegen_target(DriverOptionsTableGen)

add_lld_library(lldDriver
  DarwinLdDriver.cpp

  ADDITIONAL_HEADER_DIRS
  ${LLD_INCLUDE_DIR}/lld/Driver

  LINK_LIBS
    lldConfig
    lldMachO
    lldCore
    lldReaderWriter
    lldYAML
    LLVMObject
    LLVMOption
    LLVMSupport
  )

add_dependencies(lldDriver DriverOptionsTableGen)""",
    """add_lld_library(lldDriver

  ADDITIONAL_HEADER_DIRS
  ${LLD_INCLUDE_DIR}/lld/Driver

  LINK_LIBS
    lldConfig
    lldCore
    lldReaderWriter
    lldYAML
    LLVMObject
    LLVMOption
    LLVMSupport
  )""",
    "lib/Driver: drop Darwin driver",
)
