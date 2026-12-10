// ir2exe —— LLVM IR（.ll 文本）→ Windows exe，全程只用 LLVM：
//   LLVM 解析 IR → X86 后端生成 .obj → lld-link（LLVM 自己的链接器）出 exe。
// 不调用 MSVC 的 link.exe。
//
//   ir2exe hello.ll -o hello.exe                 控制台程序（链 UCRT/Windows SDK 的导入库）
//   ir2exe tiny.ll -o tiny.exe --no-crt --entry maincc
//                                                不链任何运行库的最小 exe
//
// 注意：CRT 模式仍要用 Windows SDK 的 ucrt.lib/kernel32.lib 和 MSVC 的 vcruntime.lib
// 这些**导入库**（它们描述的是系统 DLL，不是编译器代码），但链接器始终是 lld-link。

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <filesystem>

#include <windows.h>
#include <string>
#include <vector>

#include <llvm-c/Core.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>

namespace fs = std::filesystem;

// DLL 里（LLVM39ALL.dll）导出的 lld COFF 驱动：一个 C 函数就够了
extern "C" __declspec(dllimport) int lld_coff_link_main(int argc,
                                                        const char** argv);

namespace {

struct Options {
    std::string input;
    std::string output;
    std::string entry = "main";
    std::string subsystem = "console";
    std::string linker;                  // 空 = 自动找 lld-link
    std::vector<std::string> extra_libs;
    bool no_crt = false;
    bool keep_obj = false;
    bool verbose = false;
};

void Usage() {
    std::puts(
        "ir2exe - build a Windows exe from LLVM IR text (.ll), using only LLVM\n"
        "         (LLVM codegen + lld-link; MSVC's link.exe is never used)\n"
        "\n"
        "Usage: ir2exe <input.ll> -o <output.exe> [options]\n"
        "\n"
        "Options:\n"
        "  -o, --output <path>     output executable (required)\n"
        "  --entry <name>          entry point; default main\n"
        "                          (with --no-crt this is the raw entry, e.g. maincc)\n"
        "  --no-crt                link with /nodefaultlib, no runtime libraries at all\n"
        "  --subsystem <name>      console | windows (default console)\n"
        "  --lib <name>            extra library to link (repeatable)\n"
        "  --linker <path|name>    linker to use; default: lld-link.exe\n"
        "  --keep-obj              keep the intermediate .obj\n"
        "  -v, --verbose           print the commands being run\n"
        "  -h, --help              this text\n");
}

bool Run(const std::string& cmd, bool verbose) {
    if (verbose) std::fprintf(stderr, "+ %s\n", cmd.c_str());
    return std::system(cmd.c_str()) == 0;
}

std::string Capture(const std::string& cmd) {
    std::string out;
    FILE* pipe = _popen(cmd.c_str(), "rt");
    if (!pipe) return out;
    char buffer[1024];
    while (std::fgets(buffer, sizeof buffer, pipe)) out += buffer;
    _pclose(pipe);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

std::string Quote(const std::string& s) { return "\"" + s + "\""; }

std::vector<fs::path> SubdirsNewestFirst(const fs::path& dir) {
    std::vector<fs::path> found;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return found;
    for (const auto& entry : fs::directory_iterator(dir, ec))
        if (entry.is_directory()) found.push_back(entry.path());
    std::sort(found.begin(), found.end());
    std::reverse(found.begin(), found.end());
    return found;
}

// lld-link 在哪儿：先看 ir2exe 旁边，再看 PATH
std::string FindLldLink() {
    char module[MAX_PATH] = {};
    if (::GetModuleFileNameA(nullptr, module, MAX_PATH)) {
        const fs::path beside = fs::path(module).parent_path() / "lld-link.exe";
        std::error_code ec;
        if (fs::exists(beside, ec)) return beside.string();
    }
    const std::string on_path = Capture("where lld-link.exe");
    if (!on_path.empty()) return on_path.substr(0, on_path.find('\n'));
    return {};
}

// CRT 模式需要的导入库目录：工具旁的 libs\ 优先，其次 Windows SDK（ucrt/um）+ MSVC。
std::vector<std::string> SystemLibDirs() {
    std::vector<std::string> dirs;
    std::error_code ec;

    char module[MAX_PATH] = {};
    if (::GetModuleFileNameA(nullptr, module, MAX_PATH)) {
        const fs::path beside = fs::path(module).parent_path() / "libs";
        if (fs::is_directory(beside, ec)) dirs.push_back(beside.string());
    }

    if (const char* pf86 = std::getenv("ProgramFiles(x86)")) {
        const auto kits = SubdirsNewestFirst(fs::path(pf86) / "Windows Kits" / "10" / "Lib");
        if (!kits.empty()) {
            dirs.push_back((kits.front() / "ucrt" / "x64").string());
            dirs.push_back((kits.front() / "um" / "x64").string());
        }
    }

    std::string install;
    if (const char* pf86 = std::getenv("ProgramFiles(x86)")) {
        const fs::path vswhere =
            fs::path(pf86) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
        if (fs::exists(vswhere, ec))
            install = Capture(Quote(vswhere.string()) +
                              " -latest -products * -property installationPath");
    }
    if (!install.empty()) {
        const auto msvc = SubdirsNewestFirst(fs::path(install) / "VC" / "Tools" / "MSVC");
        if (!msvc.empty()) dirs.push_back((msvc.front() / "lib" / "x64").string());
    }
    return dirs;
}

// lld 3.9 不会合成 MSVC 的 CFG 表符号，用一段 IR 自己补上（LLVM 编译它）。
const char* kGuardIR = R"IR(
target triple = "x86_64-pc-windows-msvc"
@__guard_iat_table = global i8* null
@__guard_iat_count = global i64 0
@__guard_longjmp_table = global i8* null
@__guard_longjmp_count = global i64 0
@__enclave_config = global i8* null
@__guard_eh_cont_table = global i8* null
@__guard_eh_cont_count = global i64 0
)IR";

bool ReadFile(const std::string& path, std::string& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

// IR 文本 → .obj（LLVM 的 X86 后端）
bool EmitObject(const std::string& ir_text, const std::string& obj_path, bool verbose) {
    LLVMContextRef context = LLVMContextCreate();
    LLVMMemoryBufferRef buffer = LLVMCreateMemoryBufferWithMemoryRangeCopy(
        ir_text.c_str(), ir_text.size(), "ir2exe");
    LLVMModuleRef module = nullptr;
    char* error = nullptr;
    if (LLVMParseIRInContext(context, buffer, &module, &error)) {
        std::fprintf(stderr, "ir2exe: cannot parse IR: %s\n", error ? error : "?");
        return false;
    }

    LLVMInitializeX86TargetInfo();
    LLVMInitializeX86Target();
    LLVMInitializeX86TargetMC();
    LLVMInitializeX86AsmPrinter();

    char* triple = LLVMGetDefaultTargetTriple();
    LLVMTargetRef target = nullptr;
    if (LLVMGetTargetFromTriple(triple, &target, &error)) {
        std::fprintf(stderr, "ir2exe: target: %s\n", error ? error : "?");
        return false;
    }
    LLVMSetTarget(module, triple);

    LLVMTargetMachineRef tm = LLVMCreateTargetMachine(
        target, triple, "x86-64", "", LLVMCodeGenLevelDefault, LLVMRelocDefault,
        LLVMCodeModelDefault);
    if (!tm) {
        std::fprintf(stderr, "ir2exe: cannot create target machine\n");
        return false;
    }

    const bool ok = !LLVMTargetMachineEmitToFile(tm, module, (char*)obj_path.c_str(),
                                                 LLVMObjectFile, &error);
    if (!ok)
        std::fprintf(stderr, "ir2exe: emit failed: %s\n", error ? error : "?");
    else if (verbose)
        std::fprintf(stderr, "+ wrote %s (triple %s)\n", obj_path.c_str(), triple);

    LLVMDisposeTargetMachine(tm);
    LLVMDisposeMessage(triple);
    LLVMDisposeModule(module);
    LLVMContextDispose(context);
    return ok;
}

// .obj → .exe：调用 DLL 里的 lld COFF 驱动（进程内，不起外部进程）
bool Link(const Options& opt, const std::string& obj_path,
          const std::string& guard_obj) {
    std::vector<std::string> args;
    args.push_back("lld-link");                 // argv[0]，flavor 由入口决定
    args.push_back("/nologo");
    args.push_back("/subsystem:" + opt.subsystem);
    args.push_back("/out:" + opt.output);
    if (opt.no_crt) {
        args.push_back("/entry:" + opt.entry);
        args.push_back("/nodefaultlib");
    } else {
        args.push_back("/entry:" + opt.entry);   // 默认 main，避开 CRT 启动
        args.push_back("/nodefaultlib");
        for (const auto& dir : SystemLibDirs()) args.push_back("/libpath:" + dir);
    }
    args.push_back(obj_path);
    if (!opt.no_crt) {
        // 不走 CRT 启动：入口用 --entry（默认 main），返回即退出进程。
        // msvcrt.lib 里只取 chkstk.obj（给大栈帧的 __chkstk 用），不拉启动代码。
        (void)guard_obj;
        for (const char* lib : {"ucrt.lib", "legacy_stdio_definitions.lib",
                                "legacy_stdio_wide_specifiers.lib", "kernel32.lib",
                                "chkstk.obj"})
            args.push_back(lib);
    }
    for (const auto& lib : opt.extra_libs) args.push_back(lib);

    std::vector<const char*> argv;
    argv.reserve(args.size());
    for (const auto& a : args) argv.push_back(a.c_str());

    if (opt.verbose) {
        std::fprintf(stderr, "+ lld_coff_link_main:");
        for (const auto& a : args) std::fprintf(stderr, " %s", a.c_str());
        std::fprintf(stderr, "\n");
    }
    return lld_coff_link_main((int)argv.size(), argv.data()) == 0;
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&](const char* what) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "ir2exe: %s needs a value\n", what);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "-h" || arg == "--help") {
            Usage();
            return 0;
        } else if (arg == "-o" || arg == "--output") {
            opt.output = next("--output");
        } else if (arg == "--entry") {
            opt.entry = next("--entry");
        } else if (arg == "--subsystem") {
            opt.subsystem = next("--subsystem");
        } else if (arg == "--lib") {
            opt.extra_libs.push_back(next("--lib"));
        } else if (arg == "--linker") {
            opt.linker = next("--linker");
        } else if (arg == "--no-crt") {
            opt.no_crt = true;
        } else if (arg == "--keep-obj") {
            opt.keep_obj = true;
        } else if (arg == "-v" || arg == "--verbose") {
            opt.verbose = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "ir2exe: unknown option %s\n", arg.c_str());
            return 2;
        } else if (opt.input.empty()) {
            opt.input = arg;
        } else {
            std::fprintf(stderr, "ir2exe: more than one input file\n");
            return 2;
        }
    }

    if (opt.input.empty() || opt.output.empty()) {
        Usage();
        return 2;
    }

    std::string ir;
    if (!ReadFile(opt.input, ir)) {
        std::fprintf(stderr, "ir2exe: cannot read %s\n", opt.input.c_str());
        return 1;
    }

    const fs::path out_path(opt.output);
    if (out_path.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(out_path.parent_path(), ec);
    }

    const size_t dot = opt.output.find_last_of('.');
    const std::string obj =
        (dot == std::string::npos ? opt.output : opt.output.substr(0, dot)) + ".obj";

    if (!EmitObject(ir, obj, opt.verbose)) return 1;

    // CRT 模式要给 lld 3.9 补 CFG 桩：同样用 LLVM 从 IR 生成
    const std::string guard_obj = obj + ".guard.obj";
    if (!opt.no_crt && !EmitObject(kGuardIR, guard_obj, opt.verbose)) return 1;

    if (!Link(opt, obj, guard_obj)) {
        std::fprintf(stderr, "ir2exe: linking failed\n");
        return 1;
    }
    if (!opt.keep_obj) {
        std::remove(obj.c_str());
        if (!opt.no_crt) std::remove(guard_obj.c_str());
    }

    long size = 0;
    if (FILE* f = std::fopen(opt.output.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        size = std::ftell(f);
        std::fclose(f);
    }
    std::printf("built %s (%ld bytes)\n", opt.output.c_str(), size);
    return 0;
}
