"""lld COFF-only 第三轮：lldDriver 库在去掉 Darwin 驱动后就空了，整个删掉。"""

import io
import os

ROOT = r"D:\ll39\llvm-3.9.1.src\tools\lld"


def rewrite(path, old, new, label):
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


# 1. lib 里不再构建 Driver 库
rewrite(
    os.path.join(ROOT, "lib", "CMakeLists.txt"),
    "add_subdirectory(Driver)\n",
    "",
    "lib: drop Driver subdir",
)

# 2. 工具不再链接 lldDriver
rewrite(
    os.path.join(ROOT, "tools", "lld", "CMakeLists.txt"),
    """target_link_libraries(lld
  lldDriver
  lldCOFF""",
    """target_link_libraries(lld
  lldCOFF""",
    "tools/lld: drop lldDriver",
)
