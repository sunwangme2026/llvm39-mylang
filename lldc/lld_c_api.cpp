// 把 lld 的 COFF 驱动编进 LLVM 的 DLL 里，导出一个 C 函数给外面用。
//
//   int lld_coff_link_main(int argc, const char** argv);   // 0 = 成功
//
// argv 和命令行一样：argv[0] 是程序名，后面是 lld-link 的选项。
// 这样调用方（ir2exe 等）不需要单独的 lld-link.exe，直接进程内链接。

#include <vector>

#include "lld/Driver/Driver.h"

extern "C" __declspec(dllexport) int lld_coff_link_main(int argc,
                                                        const char** argv) {
    if (argc <= 0 || !argv) return 2;
    std::vector<const char*> args(argv, argv + argc);
    return lld::coff::link(args) ? 0 : 1;
}
