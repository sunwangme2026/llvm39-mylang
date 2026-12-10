// mylang - a tiny language that compiles straight to a Windows exe.
// In-process linking through lld (the DLL exports lld_coff_link_main).

#pragma once

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>
#include <windows.h>

namespace fs = std::filesystem;

// 编进 LLVM39ALL.dll 的 lld COFF 驱动（见 lldc/lld_c_api.cpp）
extern "C" __declspec(dllimport) int lld_coff_link_main(int argc, const char** argv);

std::string Quote(const std::string& s) { return "\"" + s + "\""; }

std::string Capture(const std::string& cmd) {
    std::string out;
    FILE* pipe = _popen(cmd.c_str(), "rt");
    if (!pipe) return out;
    char buf[1024];
    while (std::fgets(buf, sizeof buf, pipe)) out += buf;
    _pclose(pipe);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

// 导入库只在 mylang.exe 旁边的 libs\ 里找，**不回退到系统**的 Windows SDK / MSVC。
// 这样编译器行为只取决于自带的 libs 目录，机器上装没装 VS 都不影响结果。
std::vector<std::string> SystemLibDirs() {
    std::vector<std::string> dirs;
    std::error_code ec;

    char module[MAX_PATH] = {};
    if (::GetModuleFileNameA(nullptr, module, MAX_PATH)) {
        const fs::path beside = fs::path(module).parent_path() / "libs";
        if (fs::is_directory(beside, ec)) dirs.push_back(beside.string());
    }
    return dirs;
}

bool LinkExe(const std::string& obj_path, const std::string& exe_path, bool verbose) {
    // 这样只需要几个小的导入库，不需要 CRT 启动（mainCRTStartup）。
    // msvcrt.lib 里只取 chkstk.obj（大栈帧的 __chkstk），不会拉进启动代码。
    std::vector<std::string> args = {
        "lld-link", "/nologo", "/subsystem:console", "/out:" + exe_path,
        "/entry:main", "/nodefaultlib"};
    const std::vector<std::string> lib_dirs = SystemLibDirs();
    if (lib_dirs.empty()) {
        std::fprintf(stderr,
                     "mylang: cannot find the bundled import libraries.\n"
                     "        expected: %s\\libs\\ (ucrt.lib, legacy_stdio_*.lib, "
                     "kernel32.lib, mylangrt.lib, chkstk.obj)\n",
                     fs::path(_pgmptr ? _pgmptr : "").parent_path().string().c_str());
        return false;
    }
    for (const auto& dir : lib_dirs) args.push_back("/libpath:" + dir);
    args.push_back(obj_path);
    // mylangrt.lib 放在最前面：它依赖 ucrt 的 memcpy/strlen/malloc，
    // 链接器要先看到它引出的未定义符号，再去后面的导入库里解析。
    for (const char* lib : {"mylangrt.lib", "ucrt.lib", "legacy_stdio_definitions.lib",
                            "legacy_stdio_wide_specifiers.lib", "kernel32.lib",
                            "chkstk.obj"})
        args.push_back(lib);

    std::vector<const char*> argv;
    argv.reserve(args.size());
    for (const auto& a : args) argv.push_back(a.c_str());
    if (verbose) {
        std::fprintf(stderr, "+ lld_coff_link_main:");
        for (const auto& a : args) std::fprintf(stderr, " %s", a.c_str());
        std::fprintf(stderr, "\n");
    }
    return lld_coff_link_main((int)argv.size(), argv.data()) == 0;
}
