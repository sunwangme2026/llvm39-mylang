"""LLVM 3.9.1 + MSVC 2022 兼容补丁（第一批，按真实代码定位）。

1. PDB 头文件用 std::string 却没 include <string>
2. SLPVectorizer 的 ScheduleDataCompare::operator() 要 const
3. DIASession.cpp 只认 VS2013/2015 的 msdia DLL
"""

import io


def patch(path, old, new, label):
    with io.open(path, encoding="utf-8") as fh:
        text = fh.read()
    if old not in text:
        if new in text:
            print("skip (already):", label)
            return
        raise SystemExit("anchor missing: " + label)
    text = text.replace(old, new, 1)
    with io.open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    print("patched:", label)


SRC = r"D:\ll39\llvm-3.9.1.src"

patch(
    SRC + r"\include\llvm\DebugInfo\PDB\IPDBDataStream.h",
    '#include "llvm/ADT/SmallVector.h"',
    '#include "llvm/ADT/SmallVector.h"\n\n#include <string>',
    "IPDBDataStream.h includes <string>",
)

patch(
    SRC + r"\include\llvm\DebugInfo\PDB\DIA\DIADataStream.h",
    '#include "llvm/DebugInfo/PDB/IPDBDataStream.h"',
    '#include "llvm/DebugInfo/PDB/IPDBDataStream.h"\n\n#include <string>',
    "DIADataStream.h includes <string>",
)

patch(
    SRC + r"\lib\Transforms\Vectorize\SLPVectorizer.cpp",
    "    bool operator()(ScheduleData *SD1, ScheduleData *SD2) {",
    "    bool operator()(ScheduleData *SD1, ScheduleData *SD2) const {",
    "SLPVectorizer ScheduleDataCompare const",
)

patch(
    SRC + r"\lib\DebugInfo\PDB\DIA\DIASession.cpp",
    """#if _MSC_VER == 1900
  msdia_dll = L"msdia140.dll"; // VS2015
#elif _MSC_VER == 1800
  msdia_dll = L"msdia120.dll"; // VS2013
#else
#error "Unknown Visual Studio version."
#endif""",
    """#if _MSC_VER >= 1900
  msdia_dll = L"msdia140.dll"; // VS2015 and newer
#elif _MSC_VER == 1800
  msdia_dll = L"msdia120.dll"; // VS2013
#else
#error "Unknown Visual Studio version."
#endif""",
    "DIASession accepts VS2015+",
)
