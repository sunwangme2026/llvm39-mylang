// mylang - a tiny language that compiles straight to a Windows exe.

#include "repl.h"

#include "codegen.h"
#include "lexer.h"
#include "parser.h"
#include "jitsyms.h"

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

void RunRepl() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // 不缓冲：JIT 里的 printf 与 prompt 顺序一致
    std::printf("mylang repl  (:vars 看变量, :quit 退出)\n");

    std::vector<long long> cells;
    std::vector<std::string> names;
    std::map<std::string, int> slots;   // 名字 → 槽位，跨行保留

    for (;;) {
        std::printf("> ");
        std::fflush(stdout);

        std::string line;
        if (!std::getline(std::cin, line)) break;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        if (line.empty()) continue;
        if (line == ":quit" || line == ":q" || line == "exit") break;
        if (line == ":vars") {
            for (size_t i = 0; i < names.size(); ++i)
                std::printf("  %s = %lld\n", names[i].c_str(), (long long)cells[i]);
            continue;
        }

        Codegen cg("repl", /*repl=*/true, &names, &slots, /*host_print=*/true);
        try {
            Lexer lexer(line);
            Parser parser(lexer.Scan(), /*lenient=*/true);
            std::vector<StmtPtr> prog = parser.ParseProgram();
            cg.EmitEval(prog);
        } catch (...) {  // Lexer/Parser 失败时会 exit，这里只是兜底
            continue;
        }
        if (!cg.Verify()) continue;

        if (names.size() != cells.size()) cells.resize(names.size(), 0);

        LLVMLinkInMCJIT();
    InstallJitSymbols();   // printf/malloc 等钉到宿主 CRT
        LLVMInitializeNativeTarget();
        LLVMInitializeNativeAsmPrinter();
        LLVMInitializeNativeAsmParser();

        LLVMExecutionEngineRef ee = nullptr;
        char* err = nullptr;
        if (LLVMCreateExecutionEngineForModule(&ee, cg.ReleaseModule(), &err)) {
            std::fprintf(stderr, "mylang: JIT failed: %s\n", err ? err : "?");
            continue;
        }
        auto fn = (long long (*)(long long*))(intptr_t)LLVMGetFunctionAddress(ee, "__eval");
        if (!fn) {
            std::fprintf(stderr, "mylang: cannot find __eval\n");
            LLVMDisposeExecutionEngine(ee);
            continue;
        }
        if (cells.size() < names.size()) cells.resize(names.size(), 0);
        fn(cells.data());
        std::fflush(nullptr);  // 刷所有流：JIT 里的 printf 可能走另一个 FILE 对象
        LLVMDisposeExecutionEngine(ee);
    }
    std::puts("");
}
