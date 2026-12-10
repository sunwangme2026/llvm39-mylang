# llvm39-mylang

A **17.6 MB, self-contained LLVM 3.9.1 toolchain** for Windows x64 — code generator *and*
linker in a single DLL — plus **mylang**, a small AOT language whose compiler is built on it.

No clang, no Visual Studio, no Windows SDK required at run time: the whole thing is one DLL
plus two small executables and a handful of import libraries.

```
mylang.exe   70 KB    small language compiler (build / run / emit-ir / repl)
ir2exe.exe   70 KB    LLVM IR text (.ll) -> .exe
LLVM39ALL.dll 17.6 MB  LLVM 3.9.1 (X86 backend only) + lld COFF, 814 exported symbols
libs\        1.06 MB   ucrt.lib, legacy_stdio_*.lib, kernel32.lib, chkstk.obj
```

Prebuilt bundle: [`dist/llvm39-toolchain.zip`](dist/llvm39-toolchain.zip) (7.3 MB zipped,
18.7 MB unpacked). Unzip it anywhere and run `mylang.exe` — no Visual Studio, no Windows SDK.

---

## mylang

```powershell
mylang.exe build   examples\hello.my -o hello.exe     # AOT: source -> exe (4 KB)
mylang.exe run     examples\fib.my                    # JIT, nothing written to disk
mylang.exe emit-ir examples\fib.my                    # dump the generated LLVM IR
mylang.exe repl                                       # interactive JIT, state persists
```

```
struct Point {
    x: i64,
    y: i64,
}

fn fib(n) {
    if (n < 2) {
        return n;
    }
    return fib(n - 1) + fib(n - 2);
}

let p: Point;
p.x = 3;
p.y = 4;

let a: [10]i64;
for (let i = 0; i < 10; i = i + 1) {
    a[i] = i * i;
}

print(fib(35));      // 9227465
print(p.x + p.y);    // 7
print(a[3]);         // 9
```

A program is **either** a script (top-level statements) **or** has `fn main() -> i64`; mixing
them is rejected, because a top-level `let` is a local of the synthesised entry and is not
visible to functions. The return value of `main` becomes the process exit code.

```
fn main() -> i64 {
    print(6 * 7);
    return 3;          // exit code 3
}
```

```
print(6 * 7);          // script form: no main
```

Language: `let` / `print` / `if` / `else` / `while` / `fn` / `return`, four types
(`i64`, `i32`, `f64`, `bool`), `+ - * / %`, `< <= > >= == !=`, unary `-`, `//` comments.
Type annotations: `let x: i32 = 5;` and `fn half(x: f64) -> f64`. Integer literals adapt to
the expected type (constant folding), but there are no implicit conversions between named
types — `i32 + f64` is an error.

Strings and C interop:

```
extern fn printf(fmt: str, ...) -> i32;      // varargs, resolved by the linker
printf("hello from %s\n", "mylang");
```

`str` is an `i8*`; `extern fn` declares a function without a body, so anything in the CRT
(`printf`, `puts`, `malloc`, ...) can be called directly. Control flow: `if`/`else`, `while`,
`for (init; cond; step)`, `break`, `continue`.

Arrays are fixed-size, zero-initialised, and bounds-checked through the runtime:

```
let a: [10]i64;                 // zeroed, length is part of the type
a[i] = i * i;
print(a[3]);                    // 9
```

```
$ mylang build oob.my -o oob.exe && oob.exe
mylang: runtime error: index 4 out of bounds [0, 4)
`

Structs are named, field-typed records; fields must be scalars for now, and a struct cannot
yet be passed to a function or returned from one:

`
struct Point { x: i64, y: i64 }

let p: Point;      // zero-initialised
p.x = 3;
p.y = 4;
print(p.x * p.y);  // 12
```

Pointers work for locals and struct fields:

`
let x: i64 = 41;
let p: ptr<i64>;
p = &x;
*p = 42;            // writes through the pointer
print(x);           // 42

struct Point { x: i64, y: i64 }
let pt: Point;
let q: ptr<Point>;
q = &pt;
q.x = 3;            // auto-dereferenced field write
`

Every dereference is null-checked (mylang: runtime error: null pointer dereference,
exit status 1).

Structs are passed **by reference** (the ABI passes a pointer), so a function can mutate the
caller's struct; pointers and scalars pass by value. Pointer returns work:

`
fn bump(p: Point, delta: i64) -> i64 {
    p.x = p.x + delta;      // mutates the caller's Point
    return p.x;
}

fn pick(a: ptr<i64>, b: ptr<i64>) -> ptr<i64> {
    if (*a > *b) { return a; }
    return b;
}
`

Literals and heap allocation:

`
struct Point { x: i64, y: i64 }

let p: Point = Point { x: 3, y: 4 };
let a: [4]i64 = [1, 2, 3, 4];

let h: ptr<Point> = alloc(1);   // element size computed by the compiler
h.x = 5;
free(h);
`

lloc(n) allocates 
 elements of the pointee type; the type comes from context, so
there are no casts. ree(p) releases it. Pointer arithmetic is not implemented yet.

Arrays can hold structs, and fields are reachable through an index:

`
struct Node { value: i64, weight: i64 }

let pool: [8]Node;
pool[0].value = 1;
pool[1].weight = 20;

for (let i = 0; i < 3; i = i + 1) {
    total = total + pool[i].value;   // bounds-checked element, then field
}
`

Still missing: general pointers (`&x` / `*p`), array parameters/returns, a standard
library, and a module system. Default optimization is `-O1`; `-O0`..`-O3` selectable.

### Conversions

`to_<type>(x)` converts between the built-in types:

```
let a: i32 = 7;
print(to_i64(a) + 1);       // 8
print(to_i64(3.9));         // 3            (toward zero)
print(to_i32(5000000000));  // 705032704    (low 32 bits)
print(to_f64(3) / 2.0);     // 1.5
print(to_str(123) + "!");   // 123!
print(to_bool(0));          // false
```

`f64 -> integer` saturates: values outside the integer range clamp to its bounds and NaN
becomes 0, instead of invoking the undefined behaviour that `fptosi` alone would.

### String memory

Strings are **arena-allocated and never freed by the program**: concatenation takes its bytes
from a bump allocator (`rt.c`, 64 KB chunks, 16-byte aligned), and everything is released by
the OS when the process exits. `str` stays a plain `i8*`, so `printf("%s", s)` and `extern fn`
interop need no conversion, and there is no `free(str)` — the compiler rejects it:

```
free("abc");                 // error: strings are managed by the runtime (arena)
let s: str = "a" + "b";
free(s);                     // error: same
let h: ptr<Point> = alloc(1);
free(h);                     // fine: alloc() results are yours to free
```

The trade-off is unbounded growth for programs that build strings in a long loop; a builder
API (`sb_new` / `sb_add` / `sb_finish`) is the natural next step if that ever matters.

`test.bat` (a thin wrapper over `test.ps1`) compiles every example, runs it, and diffs the
output against `examples\*.expected`.

## The runtime

`print`, division checks and (soon) array bounds go through a tiny **static runtime**,
[`mylang/runtime/rt.c`](mylang/runtime/rt.c), built into `libs\mylangrt.lib` (14 KB) and
linked into every generated exe:

```
mylang_print_i64 / _i32 / _f64 / _bool / _str
mylang_panic / mylang_panic_at / mylang_bounds_fail / mylang_div_fail
mylang_alloc / mylang_free / mylang_realloc
mylang_str_len / mylang_str_eq / mylang_str_concat
```

No GC, no type metadata, no startup code — just a few C functions. The same `rt.c` is also
compiled into `mylang.exe` with `ML_RT_EXPORT`, so the JIT resolves the *identical* symbol
names from the host's export table: AOT and JIT run the same code path.

The JIT also pins `printf`, `puts`, `malloc`, `realloc`, `calloc` and `free` to the host CRT
through `LLVMAddSymbol` (`src/jitsyms.h`). Without that, MCJIT would resolve a user-declared
`extern fn printf` to `msvcrt.dll` — a second stdout buffer, and a second heap that makes
`extern malloc` + builtin `free` crash.

Because printing moved out of the code generator, generated exes got **smaller**: a
`hello`/`fib` exe is 4,096 bytes, `types.my` 4,608 bytes (was 6,656 before the runtime).

Division by zero now reports through the runtime and exits with status 1:

```
$ mylang build div0.my -o div0.exe && div0.exe
mylang: runtime error: division by zero
```

The benchmark numbers below were measured before the runtime existed; the optimization
comparison still holds, but absolute times moved by a few percent.

### fib(35) on an i5-13500H

| implementation | execution time | per recursive call |
|---|---|---|
| C `/O2` (MSVC) | ~28 ms | ~0.95 ns |
| mylang AOT, `-O0` (6 KB exe) | ~36 ms | ~1.2 ns |
| mylang AOT, `-O2` | ~35 ms | ~1.2 ns |
| mylang JIT, `-O0` | ~45 ms | ~1.5 ns |
| mylang JIT, `-O2` | ~43 ms | ~1.4 ns |
| CPython 3.14 | ~857 ms | ~28.8 ns |

fib is call-heavy and has no loops, so optimization barely matters there (recursion is not
inlined). A loop-heavy benchmark shows what `-O2` actually buys — 30M iterations of
`s = s + i * i % 7` (`examples\bench.my`):

| | `-O0` | `-O2` | speedup |
|---|---|---|---|
| AOT | 66 ms | 38 ms | 1.7x |
| JIT | 72 ms | 46 ms | 1.6x |

At `-O0` every variable is an `alloca` with load/store around it (no mem2reg), which is why
the loop case improves while fib does not. The JIT is consistently slower than AOT because
MCJIT routes intra-module calls through stubs.

## ir2exe

```powershell
ir2exe.exe hello.ll -o hello.exe                  # console app, links UCRT import libs
ir2exe.exe tiny.ll -o tiny.exe --no-crt --entry maincc   # 2,560-byte exe with no imports
```

Emits the object file with LLVM and links it in-process through `lld_coff_link_main`,
a C entry point compiled into the same DLL:

```c
int lld_coff_link_main(int argc, const char** argv);   /* the lld COFF driver as a function */
```

## Why LLVM 3.9.1

| build | size |
|---|---|
| LLVM 21.1.0 dylib (X86 only, C API) | 43.2 MB |
| LLVM 3.9.1 + lld, one DLL (this project) | **17.6 MB** |
| LLVM 9 / 10 with MSVC 2022 | does not build (`is_trivially_copyable` static_assert) |

LLVM 3.9.1 needs five small patches to compile with MSVC 2022 (two `const` comparators, two
missing `<string>` includes, one `_MSC_VER` check) and lld needs its ELF/MachO backends
removed to shrink from 17.5 MB to 15.5 MB — after which it is compiled *into* the LLVM DLL
behind one exported C function. All of that is scripted in [`scripts/`](scripts) and
documented in [`docs/BUILD.md`](docs/BUILD.md).

## Layout

```
mylang/    the language, split into focused files:
           src/token.h    Tok + Token                    (~45 lines)
           src/lexer.h    text -> tokens                 (~150)
           src/ast.h      Expr / Stmt / FnDecl            (~35)
           src/parser.h   recursive-descent parser       (~300)
           src/codegen.h  AST -> LLVM IR -> .obj         (~425)
           src/linker.h   in-process lld linking         (~70)
           src/repl.cpp   interactive JIT                (~75)
           src/main.cpp   CLI + the exported print hook  (~170)
ir2exe/    .ll -> exe front end (uses the same back end)
lldc/      lld_c_api.cpp - the C entry point compiled into the DLL
scripts/   patches + build steps for LLVM 3.9.1 and lld (Windows x64)
docs/      how the toolchain was built and how the sizes were measured
```

## License

Our code (`mylang/`, `ir2exe/`, `lldc/`, `scripts/`) is MIT — see [LICENSE](LICENSE).
LLVM and lld are Apache-2.0 with LLVM exceptions; they are **not** vendored here, only
downloaded and patched by the scripts, and the prebuilt DLL in Releases is derived from them
under the same license.
