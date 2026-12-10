// mylang - a tiny language that compiles straight to a Windows exe.

#include "codegen.h"
#include "diag.h"
#include "lexer.h"
#include "linker.h"
#include "parser.h"
#include "repl.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <llvm-c/Core.h>
#include <llvm-c/ExecutionEngine.h>
#include <llvm-c/Target.h>

namespace fs = std::filesystem;

// JIT 代码通过这个函数打印，输出走宿主自己的 stdout（保证与 prompt 的顺序一致）。
// JIT 里的 printf 会按符号名解析到 msvcrt.dll 的旧版，那套 CRT 有自己的缓冲。
extern "C" __declspec(dllexport) void mylang_print_i64(long long value) {
    std::printf("%lld\n", value);
    std::fflush(stdout);
}

// ============================================================ 驱动

bool ReadFile(const std::string& path, std::string& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

void Usage() {
    std::puts(
        "mylang - a tiny language that compiles straight to a Windows exe\n"
        "\n"
        "  mylang build   <file.my> -o <out.exe>   compile to an executable\n"
        "  mylang emit-ir <file.my>                print the generated LLVM IR\n"
        "  mylang run     <file.my>                JIT and run it, no file written\n"
        "  mylang repl                             interactive JIT (persistent state)\n"
        "\n"
        "  -O0..-O3   optimization level for build/emit-ir/run (default 0)\n"
        "\n"
        "REPL: :vars lists variables, :quit exits. A bare expression prints its value.\n"
        "\n"
        "Language: let / print / if / else / while, int64 only,\n"
        "          + - * / %, < <= > >= == !=, unary minus, // comments\n");
}

// ---------------------------------------------------------------- REPL（增量 JIT）
// 状态放在宿主的 i64 数组里，每行编译成 i64 __eval(i64*)，执行完丢弃模块。
// 之前的行不会重放，所以 print 的副作用不会重复。
int main(int argc, char** argv) {
    if (argc < 2) {
        Usage();
        return 2;
    }
    if (std::string(argv[1]) == "repl") {
        RunRepl();
        return 0;
    }
    if (argc < 3) {
        Usage();
        return 2;
    }
    const std::string cmd = argv[1];
    const std::string input = argv[2];
    std::string output;
    bool verbose = false;
    unsigned opt_level = 1;   // 默认 -O1：mem2reg 等基本优化，循环代码快 1.5 倍左右

    for (int i = 3; i < argc; ++i) {
        const std::string a = argv[i];
        if ((a == "-o" || a == "--output") && i + 1 < argc) {
            output = argv[++i];
        } else if (a == "-v" || a == "--verbose") {
            verbose = true;
        } else if (a.size() == 2 && a[0] == '-' && a[1] >= 'O' && a[1] <= 'O') {
            // 不会走到，留着提醒格式；真正处理在下面 -O
        } else if (a.rfind("-O", 0) == 0 && a.size() == 3 && a[2] >= '0' && a[2] <= '3') {
            opt_level = (unsigned)(a[2] - '0');
        } else {
            std::fprintf(stderr, "mylang: unknown argument %s\n", a.c_str());
            return 2;
        }
    }

    std::string src;
    if (!ReadFile(input, src)) {
        std::fprintf(stderr, "mylang: cannot read %s\n", input.c_str());
        return 1;
    }

    g_diag.SetSource(input, src);

    // 前端
    Lexer lexer(src);
    Parser parser(lexer.Scan());
    std::vector<StmtPtr> program = parser.ParseProgram();

    // IR
    // JIT 用宿主导出函数打印（JIT 里的 printf 会解析到 msvcrt 的旧版，缓冲独立）；
    // AOT / emit-ir 必须用 printf：生成出来的 exe 里没有宿主函数。
    const bool jit_mode = (cmd == "run");
    Codegen cg(input, /*repl=*/false, nullptr, nullptr, /*host_print=*/jit_mode);
    cg.DeclareFunctions(parser.functions());
    for (const FnDecl& fn : parser.functions())
        if (!fn.is_extern) cg.EmitFunction(fn);
    cg.EmitProgram(program);
    if (!cg.Verify()) return 1;

    cg.Optimize(opt_level);

    if (cmd == "emit-ir") {
        std::printf("%s", cg.DumpIR().c_str());
        return 0;
    }

    if (cmd == "build") {
        if (output.empty()) {
            std::fprintf(stderr, "mylang: build needs -o <out.exe>\n");
            return 2;
        }
        const fs::path out_path(output);
        if (out_path.has_parent_path()) {
            std::error_code ec;
            fs::create_directories(out_path.parent_path(), ec);
        }
        const std::string obj = output + ".obj";
        if (!cg.EmitObject(obj)) return 1;
        if (!LinkExe(obj, output, verbose)) {
            std::fprintf(stderr, "mylang: linking failed\n");
            return 1;
        }
        std::remove(obj.c_str());
        long size = 0;
        if (FILE* f = std::fopen(output.c_str(), "rb")) {
            std::fseek(f, 0, SEEK_END);
            size = std::ftell(f);
            std::fclose(f);
        }
        std::printf("built %s (%ld bytes)\n", output.c_str(), size);
        return 0;
    }

    if (cmd == "run") {
        LLVMLinkInMCJIT();
        LLVMInitializeNativeTarget();
        LLVMInitializeNativeAsmPrinter();
        LLVMModuleRef mod = cg.module();
        LLVMExecutionEngineRef ee = nullptr;
        char* err = nullptr;
        if (LLVMCreateExecutionEngineForModule(&ee, mod, &err)) {
            std::fprintf(stderr, "mylang: JIT failed: %s\n", err ? err : "?");
            return 1;
        }
        auto fn = (int (*)())(intptr_t)LLVMGetFunctionAddress(ee, "main");
        if (!fn) {
            std::fprintf(stderr, "mylang: main not found in JIT\n");
            return 1;
        }
        const int rc = fn();
        std::printf("[JIT] main returned %d\n", rc);
        return 0;
    }

    Usage();
    return 2;
}
