# LLVM 3.9.1（X86-only）用 MSVC 2022 编译 + 自造 DLL

2026-12-10 实测。目的：**最小体积的 x86-64 代码生成库**，只产出一个 DLL，不要 clang。

## 结果

| 版本 | 运行时产物 | 大小 | 静态库 | 静态链接增量 | 能否用 MSVC 2022 直接编 |
|---|---|---|---|---|---|
| **3.9.1**（本次） | `LLVM39.dll`（自造） | **17.2 MB** | 50 个 / **139 MB** | ~12 MB（`lli.exe` 12.1 / `llc.exe` 11.8） | 改 4 个文件即可 |
| 21.1.0 | `LLVM-C.dll` | 43.2 MB | 108 个 / 540 MB | 25.4 MB | 直接支持 |
| 9.0.1 | — | — | — | — | ❌ `is_trivially_copyable` static_assert |
| 10.0.1 | — | — | — | — | ❌ 同一个 static_assert（RuntimeDyld） |
| 16.0.6 | — | — | — | — | ❌ MSVC 不支持 `LLVM_BUILD_LLVM_DYLIB`（可改静态） |

**结论：早期版本小很多——DLL 17 MB vs 43 MB，静态库 139 MB vs 540 MB。**
而 9/10 反而难编（它们加的 `is_trivially_copyable` 断言和新版 MSVC 的 `std` 不一致），
3.9.1 没有那个断言，所以更省事。

冒烟测试（MCJIT 现场生成 x86-64 代码并调用）：

```
double_it(21) = 42
LLVM version: ok
```

## 编译步骤

```powershell
# 源码：D:\BaiduNetdiskDownload\llvm-3.9.1.src.tar.xz → 解到 D:\ll39（路径要短）
cmake -G Ninja -S D:\ll39\llvm-3.9.1.src -B D:\ll39\build ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DLLVM_TARGETS_TO_BUILD=X86 ^
  -DLLVM_INCLUDE_TESTS=OFF ^
  -DLLVM_ENABLE_ASSERTIONS=OFF ^
  -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_DOCS=OFF -DLLVM_BUILD_DOCS=OFF ^
  -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_TERMINFO=OFF ^
  -DLLVM_ENABLE_RTTI=ON -DLLVM_ENABLE_EH=ON ^
  -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL
ninja
```

耗时：configure 149 s，build 约 12 分钟（1218 目标，16 线程），构建目录 608 MB。

## 必须打的补丁（4 个文件 / 5 处）

脚本：`D:\mmgame\hft-work\patch-llvm39-1.py`、`patch-llvm39-3.py`

| 文件 | 改什么 | 原因 |
|---|---|---|
| `utils/TableGen/AsmWriterEmitter.cpp` | `AliasPriorityComparator::operator()` 加 `const` | 新版 STL 的 `std::sort` 要求比较器可 const 调用 |
| `lib/Transforms/Vectorize/SLPVectorizer.cpp` | `ScheduleDataCompare::operator()` 加 `const` | 同上（`std::set`） |
| `include/llvm/DebugInfo/PDB/IPDBDataStream.h` | 加 `#include <string>` | 新版 STL 不再间接引入 |
| `include/llvm/DebugInfo/PDB/DIA/DIADataStream.h` | 加 `#include <string>` | 同上 |
| `lib/DebugInfo/PDB/DIA/DIASession.cpp` | `#if _MSC_VER == 1900` → `>= 1900` | 旧代码只认 VS2013/2015，VS2022 直接 `#error` |

## 怎么造出 DLL（3.9 在 MSVC 上不支持 libLLVM）

`LLVM_BUILD_LLVM_DYLIB` 在 3.9 的 MSVC 上直接 `FATAL_ERROR`，所以手工做：

1. 从静态库里抽出 C API 符号（`dumpbin /symbols` 过滤 `External | LLVM*`），
   生成 `.def`：脚本 `D:\mmgame\hft-work\gen-llvm39-def.py` → 813 个符号；
2. 链接成一个 DLL：

```powershell
link /DLL /DEF:LLVM39.def /OUT:LLVM39.dll /IMPLIB:LLVM39.lib `
     lib\LLVM*.lib ntdll.lib psapi.lib shell32.lib ole32.lib advapi32.lib user32.lib gdi32.lib
```

产物：`D:\ll39\build\LLVM39.dll`（17.2 MB，813 个导出）+ `LLVM39.lib`（0.18 MB 导入库）。

## 使用

```powershell
cl /MD app.c /I D:\ll39\llvm-3.9.1.src\include /I D:\ll39\build\include `
   /link /LIBPATH:D:\ll39\build LLVM39.lib
# LLVM39.dll 放到 exe 旁边
```

冒烟测试：`D:\ll39\smoke\jit_smoke.c` → `jit_smoke.exe`。

## 3.9.1 的代价（选它前先看清）

- **IR/API 很老**：只有类型化指针（没有 opaque pointer），`LLVMOrcCreateLLJIT`（LLVM 10 才有）没有，
  ORC v2 在 3.9 里还是早期状态；NewPM 存在但不完整。要写 JIT 的话基本只有 MCJIT + 老 PassManager。
- **x86 代码生成**：支持到 AVX-512（部分），没有 AMX/APX，寄存器分配与现代版本差距明显，优化也少。
- **9 年的 bug/安全修复都没有**。
- 好处是：C API 813 个符号足够做 IR→x86-64 代码生成，体积只有现代版的一半以下。

## 建议

| 需求 | 选 |
|---|---|
| 只要小、能生成 x86-64 | **3.9.1**（17 MB DLL / ~12 MB 静态） |
| 要 ORC LLJIT / opaque pointer / C++17 | 15.x–18.x（MSVC 造 DLL 得用上面同样的 .def 手法） |
| 不想改源码、要官方 dylib | 20+（43 MB，21.1.0 实测） |
| 想再压 9/10 系 | 把 `Support/type_traits.h` 里那段 static_assert 删掉即可（行为和现代 std 一致） |

## 在项目里怎么用

需要的东西只有三样：`LLVM39.dll`、`LLVM39.lib`（导入库）、头文件（源码 `include/` + 构建 `include/`）。

### 1. CMake（推荐）

```cmake
add_library(llvm39 SHARED IMPORTED)
set_target_properties(llvm39 PROPERTIES
    IMPORTED_LOCATION "D:/ll39/build/LLVM39.dll"
    IMPORTED_IMPLIB   "D:/ll39/build/LLVM39.lib"
    INTERFACE_INCLUDE_DIRECTORIES
        "D:/ll39/llvm-3.9.1.src/include;D:/ll39/build/include")

add_executable(app main.c)
target_link_libraries(app PRIVATE llvm39)
```

可跑的完整工程：`D:\ll39\demo\CMakeLists.txt`。

### 2. 直接 cl

```powershell
cl /MD /utf-8 app.c /I D:\ll39\llvm-3.9.1.src\include /I D:\ll39\build\include `
   /link /LIBPATH:D:\ll39\build LLVM39.lib
```

### 3. 不要 DLL（静态链接）

```powershell
link app.obj lib\LLVM*.lib ntdll.lib psapi.lib shell32.lib ole32.lib advapi32.lib user32.lib gdi32.lib
```

exe 大约 +12 MB，不用部署 DLL。CRT 必须一致：LLVM 是 `/MD` 编的，调用方也用 `/MD`。

### 两种用法（都有能跑的例子）

| 用法 | 例子 | 实测输出 |
|---|---|---|
| **JIT**：运行时生成机器码并直接调用 | `demo/jit_demo.c` | `mix(6, 7) = 49` |
| **AOT**：模块写成 `.obj` 再链进程序 | `demo/aot_demo.c` + `demo/use_double.c` | `double_it(21) = 42` |

JIT 必须的初始化：

```c
LLVMLinkInMCJIT();
LLVMInitializeNativeTarget();       /* 只有 X86 → 就是 x86-64 */
LLVMInitializeNativeAsmPrinter();
LLVMInitializeNativeAsmParser();
```

AOT 没有 native 那一套，要显式点 X86：

```c
LLVMInitializeX86TargetInfo();
LLVMInitializeX86Target();
LLVMInitializeX86TargetMC();
LLVMInitializeX86AsmPrinter();
```

产物：`jit_demo.exe` 56 KB + `LLVM39.dll` 17.2 MB。

### 坑

- **DLL 只导出 C API**（813 个 `LLVM*` 符号）。C++ API（`llvm/IR/*.h`）只能静态链接，或者另编一个导出全部符号的 DLL。
- `/MD` 必须一致，否则一堆 `LNK2019 __imp_*`。
- 源文件有中文注释就要加 `/utf-8`，否则 MSVC 按 GBK 解析会吃掉行尾（症状是莫名其妙的语法错误）。
- 3.9 的 `LLVMTargetMachineEmitToFile` 参数是 `char*`，传 `const char*` 要强转。
- `.c` 文件里变量声明放函数开头（老 C 规则，否则 C2065）。

## 怎么造出 exe（不只是 .obj）

LLVM 只负责 **IR → 目标文件**，最后一步「目标文件 → exe」得靠链接器。两条 exe 路线都验证过，
脚本 `demo\build-exe.bat` 一键跑：

| 产物 | 怎么链 | 大小 | 实测 |
|---|---|---|---|
| `tiny.exe`（完全不用 CRT） | `link /SUBSYSTEM:CONSOLE /ENTRY:maincc /NODEFAULTLIB /OUT:tiny.exe tiny.obj` | **2,560 字节** | 退出码 42 |
| `hello.exe`（调用 CRT 的 printf） | `link /SUBSYSTEM:CONSOLE /OUT:hello.exe hello.obj msvcrt.lib vcruntime.lib ucrt.lib legacy_stdio_definitions.lib kernel32.lib` | **10,240 字节** | 打印 `hello from LLVM codegen` |

生成这两个 obj 的是 `demo\emit_obj.c`：

```c
/* tiny: int maincc(void) { return 42; } —— 自己当入口点，不跟 CRT 的 main 冲突 */
LLVMValueRef fn = LLVMAddFunction(mod, "maincc", LLVMFunctionType(i32, NULL, 0, 0));
LLVMBuildRet(b, LLVMConstInt(i32, 42, 0));
LLVMTargetMachineEmitToFile(tm, mod, "tiny.obj", LLVMObjectFile, &err);

/* hello: int main(void) { printf("hello from LLVM codegen\n"); return 0; } */
LLVMValueRef g = LLVMAddGlobal(mod, LLVMArrayType(i8, len + 1), "msg");
LLVMSetInitializer(g, LLVMConstString(text, len, 1));
LLVMSetGlobalConstant(g, 1);
LLVMSetLinkage(g, LLVMPrivateLinkage);
LLVMValueRef ptr = LLVMBuildGEP(b, g, idx, 2, "msgptr");
LLVMBuildCall(b, printf_fn, &ptr, 1, "");
```

要点：

- **入口点**：不链 CRT 时用 `/ENTRY:` 指定自己的函数（这里是 `maincc`）+ `/NODEFAULTLIB`；
  链 CRT 时入口是 `mainCRTStartup`（由 `vcruntime.lib` 提供），它再去调你的 `main`。
- **`printf` 在现代 MSVC 里需要 `legacy_stdio_definitions.lib`**：UCRT 把 `printf` 变成了内联包装，
  直接引用符号的 obj（LLVM 生成的）会找不到，补这个库就好。
- **对外部函数的声明**要和 CRT 一致：`printf` 是可变参数，`LLVMFunctionType(i32, {i8*}, 1, /*isVarArg=*/1)`。
- 想要完全不用 MSVC 链接器：编 `lld`（`llvm-project/lld`），用 `lld-link /subsystem:console /entry:maincc tiny.obj`
  就能出 exe；代价是多带一个 lld（十几 MB），或者把它当构建期工具而不随产品发布。

## ir2exe：IR 文本 → exe（全程 LLVM 3.9）

`D:\ll39\ir2exe` 是把这条链路包成的一个命令行工具：**LLVM 3.9.1 生成 .obj + lld 3.9.1 链接**，
不调用 MSVC 的 `link.exe`。

```powershell
D:\ll39\bin\ir2exe.exe examples\hello.ll -o out\hello.exe
D:\ll39\bin\ir2exe.exe examples\tiny.ll  -o out\tiny.exe --no-crt --entry maincc
```

| 产物 | 大小 | 实测 |
|---|---|---|
| `hello.exe`（printf，链 UCRT 导入库） | 12,800 字节 | 打印 `hello from ir2exe 7`，退出码 0 |
| `tiny.exe`（不链任何运行库） | 2,560 字节 | 退出码 42 |

### lld 3.9 的两个坑

1. **`link.exe` 会自动合成的 CFG 符号，lld 3.9 不合成**：
   `msvcrt.lib(loadcfg.obj)` 引用 `__guard_iat_table / __guard_iat_count /
   __guard_longjmp_table / __guard_longjmp_count / __enclave_config /
   __guard_eh_cont_table / __guard_eh_cont_count`，直接链会 `undefined symbol`。
   ir2exe 的做法：用一段 IR（`examples/guard.ll` 同款内容）让 LLVM 自己编成 `guard.obj` 一起链，
   全程不碰 MSVC —— 这也是「只用 LLVM」的正确姿势。
2. **`cmd /c` 会吃掉命令开头的引号**：路径含空格时才加引号，命令以引号开头时补一层。

### 构建

```
D:\ll39\build\bin\lld-link.exe      lld 3.9.1（由 lld-3.9.0 源码 + LLVM 3.9.1 编出）
D:\ll39\bin\ir2exe.exe              工具本体
D:\ll39\bin\llvm39.dll              17.2 MB
```

`ir2exe\build.bat` 编工具，`ir2exe\test.bat` 跑两个例子。

## lld 动态链接 LLVM（lld-link 从 15.5 MB 降到 0.28 MB）

lld 默认把 LLVM 整套静态链进去。改成动态链接后，两个工具共享**一个** DLL：

| 文件 | 大小 | 作用 |
|---|---|---|
| `LLVM39CXX.dll` | **26.57 MB** | 导出**全部 63,591 个符号**（C API + C++ API） |
| `lld-link.exe` | **0.28 MB** | 只含 lld 自己的代码，LLVM 全从 DLL 里来 |
| `ir2exe.exe` | 0.07 MB | 同上，codegen 也走这个 DLL |
| 合计 | **26.9 MB** | 之前是 17.2(C API DLL) + 15.5(静态 lld) = 32.8 MB |

做法：

1. 用 `llvm-nm --defined-only --extern-only` 扫全部 50 个静态库，收集 63,591 个外部符号，
   生成 `.def`（`D:\ll39\build\LLVM39CXX.def`，6.2 MB）；
2. `link /DLL /DEF:LLVM39CXX.def` 把所有静态库链成一个 DLL（补 `diaguids.lib` 解决 DIA 的 3 个符号）；
3. 用这个 DLL 的导入库 `LLVM39CXX.lib` 手工重链 lld：
   `link lld.cpp.obj lldCOFF.lib lldConfig.lib lldCore.lib lldReaderWriter.lib lldYAML.lib LLVM39CXX.lib ...`
   → `lld-link.exe` 280 KB；
4. ir2exe 也改成链 `LLVM39CXX.lib`，于是旧的 `LLVM39.dll`（C API 专用）可以删掉。

注意：`lld-link` 的名字决定了它的 flavor（COFF），改名成 `lld-dyn.exe` 会报 “lld is a generic driver”。

## 最终形态：LLVM + lld 合成一个 DLL，导出 C 函数（17.6 MB 全套）

把 lld 的 COFF 驱动**编进** LLVM 的 DLL，只导出一个 C 函数，调用方在进程内链接：

```c
int lld_coff_link_main(int argc, const char** argv);   /* 0 = 成功 */
```

| 文件 | 大小 | 内容 |
|---|---|---|
| `LLVM39ALL.dll` | **17.55 MB** | LLVM（X86 后端 + core/codegen）+ lld COFF 驱动 |
| `ir2exe.exe` | 0.07 MB | 解析 .ll → 生成 .obj → **进程内**调 lld |
| 合计 | **17.62 MB** | 不需要 lld-link.exe，也不起子进程 |

导出表只有 **814 个符号**（813 个 C API + `lld_coff_link_main`），所以导出目录只有 0.04 MB。

演进过程（都是实测）：

| 方案 | 体积 |
|---|---|
| lld 静态链 LLVM（lld-link.exe 15.52 MB + C API DLL 17.22 MB） | 32.8 MB |
| lld 动态链 LLVM（0.28 MB + 全符号 DLL 26.57 MB） | 26.9 MB |
| 只导出用到的符号（DLL 17.35 MB + 0.28 + 0.07） | 17.7 MB |
| **lld 编进 DLL + 导出 C 函数（本方案）** | **17.62 MB** |
| 对照：LLVM 21.1 官方 dylib（C API，无 lld） | 43.2 MB |

用法：

```powershell
D:\ll39\bin\ir2exe.exe examples\hello.ll -o out\hello.exe
D:\ll39\bin\ir2exe.exe examples\tiny.ll  -o out\tiny.exe --no-crt --entry maincc
```

`hello.exe` 12,800 字节（打印 `hello from ir2exe 7`，退出码 0）；
`tiny.exe` 2,560 字节（无 CRT，退出码 42）。

### 实现要点

1. `lldc/lld_c_api.cpp`：`extern "C" __declspec(dllexport) int lld_coff_link_main(...)`
   内部调 `lld::coff::link(args)`；编成 obj 后和所有 LLVM 静态库 + lld 静态库一起链成 DLL
   （`D:\mmgame\hft-work\build-llvm39-all.py`）。
2. ir2exe 里 `__declspec(dllimport)` 声明同一个函数，链接 `LLVM39ALL.lib`，
   拼好参数数组直接调用 —— 没有进程创建、没有临时命令行、没有 lld-link.exe。
3. 调用方不再需要关心 lld 的"文件名决定 flavor"问题（直接进 COFF 驱动）。

## mylang：一个最小语言，直接编成 exe

`D:\ll39\mylang` 是一个玩具语言的完整编译器，前端自己写，后端复用上面这套 LLVM + lld。

```
源码 .my ──词法/语法/AST──► LLVM IR ──LLVM 3.9 x86──► .obj ──lld──► .exe
```

三种模式（一个进程内完成，`mylang.exe` 只有 80 KB）：

```powershell
mylang emit-ir hello.my                 # 打印 LLVM IR，调试用
mylang build   hello.my -o hello.exe    # 出 exe
mylang run     hello.my                 # JIT 直接跑，不落盘
```

语言长相：

```
let a = 1 + 2 * 3;
print(a);

let n = 5;
let fact = 1;
while (n > 1) {
    fact = fact * n;
    n = n - 1;
}
print(fact);

if (fact > 100) { print(1); } else { print(0); }
```

特性：`let` / `print` / `if` / `else` / `while` / 块、`//` 注释、一种类型（int64）、
`+ - * / %`、`< <= > >= == !=`、一元 `-`、括号。没有函数、数组、字符串。

| 文件 | 说明 |
|---|---|
| `mylang/src/mylang.cpp` | 词法 + 递归下降语法 + AST + IR 生成 + 链接驱动，约 800 行 |
| `mylang/examples/hello.my` | 表达式、循环、if/else |
| `mylang/examples/loop.my` | 1..100 求和、嵌套 while、if 链 |
| `mylang/examples/primes.my` | 30 以内素数 |
| `mylang/build.bat` | 用 `LLVM39ALL.lib` 编 `mylang.exe` |
| `mylang/test.bat` | 编译并运行全部例子 |

实测（`test.bat` 退出码 0）：

```
hello   7 / 120 / 1
loop    5050 / 35 / 3
primes  2 3 5 7 11 13 17 19 23 29
```

生成的 exe 12,800 字节。变量用 `alloca` + `load/store` 表示，所以 `if`/`while` 不需要 phi 节点 ——
这是写玩具编译器最省事、也是最不容易错的做法。

## 可拷走的自包含包（`D:\ll39\bin`，38.4 MB）

不用装 Visual Studio / Windows SDK，整个目录拷到别的机器就能用：

```
D:\ll39\bin\
├─ mylang.exe          0.08 MB   小语言编译器
├─ ir2exe.exe          0.07 MB   .ll → exe
├─ LLVM39ALL.dll      17.55 MB   LLVM 3.9.1 x86 + lld COFF
├─ libs\              19.4 MB    26 个导入库（链接用户 exe 用）
│    ucrt.lib vcruntime.lib msvcrt.lib legacy_stdio_definitions.lib
│    kernel32.lib user32.lib gdi32.lib advapi32.lib ole32.lib shell32.lib …
└─ *.dll（VC 运行库：msvcp140 / vcruntime140 / concrt140）
```

两个工具找库的顺序：**先 `<工具目录>\libs`**，找不到再退回已安装的 Windows SDK / MSVC。
所以把 `ProgramFiles(x86)` 清掉（模拟没装 VS/SDK）后实测仍然正常：

```
set "ProgramFiles(x86)=" && mylang build examples\hello.my -o out\hello.exe
  → 7 / 120 / 1，退出码 0
set "ProgramFiles(x86)=" && mylang test.bat      → 全部例子通过
set "ProgramFiles(x86)=" && ir2exe examples\hello.ll -o out\hello.exe
  → hello from ir2exe 7
```

导入库只留了动态链接（/MD）真正需要的 26 个；`libucrt.lib`(40 MB)、`libcpmt.lib`(21 MB)、
`msvcprt.lib`、`libvcruntime.lib`、`vccorlib.lib` 这些静态 CRT 用不到，已删。

### REPL（增量 JIT）

```powershell
D:\ll39\bin\mylang.exe repl
```

实测会话：

```
mylang repl  (:vars 看变量, :quit 退出)
> let a = 1 + 2
> a * 10
30
> let b = a + 5
> b
8
> while (a < 100) { a = a * 2; print(a) }
6 12 24 48 96 192
> :vars
  a = 192
  b = 8
> 1 + 2 * 3 < 8
1
```

实现要点：

- **状态在宿主**：变量不放进 JIT 模块的 `alloca`，而是编成一个 `i64*` 参数指向宿主里的
  `std::vector<long long>`；每行编译成 `i64 @__eval(i64* vars)`，跑完丢掉模块。
  所以之前行的 `print` 副作用不会重放。
- **REPL 里分号可省**（行尾 / `}` / `else` 前），文件模式仍然必须写——少写就报 `expected ';'`。
- **print 走宿主导出的 `mylang_print_i64`**：JIT 里的 `printf` 会解析到 `msvcrt.dll` 的老 printf，
  它有独立的 stdout 缓冲，会和 prompt 乱序；改调宿主导出函数后顺序正常。
- 裸表达式（`a * 10`）直接打印结果，当计算器用。

## 目录

```
D:\ll39\llvm-3.9.1.src     源码（含 5 处补丁）
D:\ll39\build               构建目录；LLVM39.dll / LLVM39.def / bin\*.exe
D:\ll39\smoke\jit_smoke.c   最小冒烟测试
D:\ll39\demo\               JIT + AOT + CMake 集成示例（build.bat 一键跑）
D:\ll\                      21.1.0 的那套（43 MB DLL，见 D:\ll\README.md）
D:\ll9 D:\ll10 D:\ll16      对照实验（9/10 编不过，16 不能出 DLL）
```
