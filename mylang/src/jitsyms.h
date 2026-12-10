// 让 JIT 里的外部符号和宿主（以及 runtime）用同一个 CRT。
// 不这样的话，JIT 按名字查到的是 msvcrt.dll 的旧版：printf 各写各的缓冲、
// malloc/free 分属两个堆（跨堆释放会直接崩）。
#pragma once

#include <cstddef>

#include <llvm-c/ExecutionEngine.h>
#include <llvm-c/Support.h>

extern "C" {
int mylang_printf_fwd(const char* fmt, ...);
int mylang_puts_fwd(const char* s);
int mylang_putchar_fwd(int c);
void* mylang_malloc_fwd(std::size_t bytes);
void* mylang_realloc_fwd(void* p, std::size_t bytes);
void* mylang_calloc_fwd(std::size_t n, std::size_t size);
void mylang_free_fwd(void* p);
}

inline void InstallJitSymbols() {
    LLVMAddSymbol("printf", (void*)(void* (*)())mylang_printf_fwd);
    LLVMAddSymbol("puts", (void*)(void* (*)())mylang_puts_fwd);
    LLVMAddSymbol("putchar", (void*)(void* (*)())mylang_putchar_fwd);
    LLVMAddSymbol("malloc", (void*)(void* (*)())mylang_malloc_fwd);
    LLVMAddSymbol("realloc", (void*)(void* (*)())mylang_realloc_fwd);
    LLVMAddSymbol("calloc", (void*)(void* (*)())mylang_calloc_fwd);
    LLVMAddSymbol("free", (void*)(void* (*)())mylang_free_fwd);
}
