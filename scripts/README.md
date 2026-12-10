# scripts

Everything needed to rebuild the toolchain from published sources on Windows x64 with
MSVC 2022 + CMake + Ninja + Python 3. This is the exact sequence that produced the DLL in
Releases; see [`../docs/BUILD.md`](../docs/BUILD.md) for the measurements behind it.

## 1. LLVM 3.9.1 (X86 backend only)

```powershell
# download llvm-3.9.1.src.tar.xz from https://releases.llvm.org/3.9.1/ and extract to D:\ll39
# the patched tree must sit next to two helper directories taken from the monorepo:
#   D:\ll39\cmake          (sparse checkout of llvm-project/cmake at llvmorg-3.9.1)
#   D:\ll39\third-party    (sparse checkout of llvm-project/third-party, has siphash)
python scripts\patch-llvm39-1.py    # const comparators, <string> includes
python scripts\patch-llvm39-2.py    # (superseded by -3, kept for the record)
python scripts\patch-llvm39-3.py    # _MSC_VER >= 1900 for the DIA DLL name
scripts\llvm39-config.bat           # configure: -DLLVM_TARGETS_TO_BUILD=X86, no tests/tools/docs
scripts\llvm39-build.bat            # ninja
```

## 2. lld 3.9.0, trimmed to COFF only

```powershell
# place lld-3.9.0.src at llvm-3.9.1.src\tools\lld
python scripts\patch-lld-coff-only.py     # drop ELF/MachO subdirectories
python scripts\patch-lld-coff-only2.py    # drop the Darwin driver
python scripts\patch-lld-coff-only3.py    # drop the now-empty lldDriver library
# lld ends a successful link with exit(0) ("Call exit to avoid calling destructors").
# Compiled into a DLL and called as a library that kills the caller, so patch it:
python scripts\patch-lld-no-exit.py
# reconfigure, then: ninja lld      -> 15.5 MB lld.exe (vs 17.5 MB untrimmed)
```

## 3. One DLL: LLVM + lld + C API

```powershell
python scripts\gen-llvm39-def.py    # C API export list from the static libs
python scripts\build-llvm39-all.py  # links LLVM libs + lld libs + lldc\lld_c_api.cpp
                                    #   -> LLVM39ALL.dll (17.55 MB, 814 exports)
```

`lldc/lld_c_api.cpp` is the only piece that has to be compiled by hand:

```c
extern "C" __declspec(dllexport) int lld_coff_link_main(int argc, const char** argv);
```

## 4. The two tools

```powershell
mylang\build.bat
ir2exe\build.bat
```

Both link against `LLVM39ALL.lib` and expect `LLVM39ALL.dll` plus `libs\` next to the
executable. `libs\` holds five files (1.06 MB total): `ucrt.lib`,
`legacy_stdio_definitions.lib`, `legacy_stdio_wide_specifiers.lib`, `kernel32.lib` and
`chkstk.obj` (extracted from MSVC's `msvcrt.lib`, which is 7.66 MB and only needed for that
single 2 KB stack-probe object).
