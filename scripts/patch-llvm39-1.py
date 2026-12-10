"""LLVM 3.9.1 + MSVC 2022 兼容补丁，按编译错误逐个修。

第 1 个：AsmWriterEmitter.cpp 的 AliasPriorityComparator::operator() 不是 const，
新版 MSVC 的 std::sort/xtree 要求比较器可 const 调用。
"""

import io

PATH = r"D:\ll39\llvm-3.9.1.src\utils\TableGen\AsmWriterEmitter.cpp"

with io.open(PATH, encoding="utf-8") as fh:
    text = fh.read()

old = """  bool operator()(const ValueType &LHS, const ValueType &RHS) {"""
new = """  bool operator()(const ValueType &LHS, const ValueType &RHS) const {"""

if old not in text:
    raise SystemExit("comparator anchor not found")
if new in text:
    print("already patched")
else:
    text = text.replace(old, new, 1)
    with io.open(PATH, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    print("patched const comparator")
