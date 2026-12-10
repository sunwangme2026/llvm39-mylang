// mylang 的静态运行时（无 GC、无托管语义）。
//
// 编译成 mylangrt.lib，链接进 mylang 生成的 exe；
// 同一份源码也会编进 mylang.exe（带 ML_RT_EXPORT），
// 这样 JIT 里能按名字从宿主导出表找到同一批函数——
// AOT 和 JIT 走的是完全相同的符号。
//
// 约定：所有函数都是 C ABI，名字就是 IR 里声明的名字（x64 上 C 符号不加下划线前缀）。
//
// 注意：这里刻意不调用 memcpy/strlen/strcmp —— 生成的 exe 只带最小导入库，
// 这些符号不保证能解析，所以字符串操作自己写循环。

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef ML_RT_EXPORT
#define ML_API __declspec(dllexport)
#else
#define ML_API
#endif

// 前置声明：输入/拼接这两个函数在下面定义，但前面的代码要用
static void* arena_alloc(size_t bytes);
ML_API void mylang_panic(const char* msg);

// ---------------------------------------------------------------- 编译器内建
// MSVC 把这些当内部函数，定义前先取消内部函数标记
#pragma function(memcpy, memset, memmove)
// 生成的 exe 不链接 vcruntime，但 MSVC 会把复制/清零循环优化成 memcpy/memset 调用，
// 于是符号没人提供。这里自己实现一份；用 volatile 写，避免又被识别成对自身的调用。
void* memcpy(void* dst, const void* src, size_t n) {
    volatile unsigned char* d = (volatile unsigned char*)dst;
    const volatile unsigned char* s = (const volatile unsigned char*)src;
    while (n--) *d++ = *s++;
    return dst;
}

void* memset(void* dst, int value, size_t n) {
    volatile unsigned char* d = (volatile unsigned char*)dst;
    while (n--) *d++ = (unsigned char)value;
    return dst;
}

void* memmove(void* dst, const void* src, size_t n) {
    volatile unsigned char* d = (volatile unsigned char*)dst;
    const volatile unsigned char* s = (const volatile unsigned char*)src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

// ---------------------------------------------------------------- 输出
ML_API void mylang_print_i64(long long v) {
    printf("%lld\n", v);
    fflush(stdout);
}

ML_API void mylang_print_i32(int v) {
    printf("%d\n", v);
    fflush(stdout);
}

ML_API void mylang_print_f64(double v) {
    printf("%g\n", v);
    fflush(stdout);
}

ML_API void mylang_print_bool(int v) {
    printf("%s\n", v ? "true" : "false");
    fflush(stdout);
}

ML_API void mylang_print_str(const char* s) {
    printf("%s\n", s ? s : "(null)");
    fflush(stdout);
}

// ---------------------------------------------------------------- 输入
// 读一行（不含行尾），EOF 返回空串。缓冲区在 arena 里，和字符串统一管理。
ML_API const char* mylang_read_line(void) {
    static char buf[4096];
    size_t len = 0;
    int c = getchar();
    if (c == EOF) return "";
    while (c != EOF && c != '\n') {
        if (len + 1 < sizeof(buf)) buf[len++] = (char)c;
        c = getchar();
    }
    if (len > 0 && buf[len - 1] == '\r') --len;
    char* out = (char*)arena_alloc(len + 1);
    for (size_t i = 0; i < len; ++i) out[i] = buf[i];
    out[len] = '\0';
    return out;
}

// 十进制解析；失败直接报运行时错误
ML_API long long mylang_to_i64(const char* s) {
    if (!s) mylang_panic("to_i64: null string");
    long long v = 0;
    int sign = 1;
    int digits = 0;
    while (*s == ' ' || *s == '\t') ++s;
    if (*s == '-' || *s == '+') {
        if (*s == '-') sign = -1;
        ++s;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        ++s;
        ++digits;
    }
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    if (digits == 0 || *s != '\0') mylang_panic("to_i64: not an integer");
    return sign * v;
}

// ---------------------------------------------------------------- 数字 -> 字符串
// 结果都放在 arena 里（字符串统一由运行时管理）
static const char* arena_copy(const char* src, size_t n) {
    char* out = (char*)arena_alloc(n + 1);
    for (size_t i = 0; i < n; ++i) out[i] = src[i];
    out[n] = '\0';
    return out;
}

ML_API const char* mylang_to_str_i64(long long v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%lld", v);
    if (n < 0) n = 0;
    if (n > (int)sizeof(tmp) - 1) n = (int)sizeof(tmp) - 1;
    return arena_copy(tmp, (size_t)n);
}

ML_API const char* mylang_to_str_f64(double v) {
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "%g", v);
    if (n < 0) n = 0;
    if (n > (int)sizeof(tmp) - 1) n = (int)sizeof(tmp) - 1;
    return arena_copy(tmp, (size_t)n);
}

ML_API const char* mylang_to_str_bool(int v) { return v ? "true" : "false"; }

// ---------------------------------------------------------------- 运行时错误
ML_API void mylang_panic(const char* msg) {
    fprintf(stderr, "mylang: runtime error: %s\n", msg ? msg : "panic");
    fflush(stderr);
    exit(1);
}

ML_API void mylang_panic_at(const char* msg, const char* file, int line, int col) {
    fprintf(stderr, "%s:%d:%d: runtime error: %s\n", file ? file : "<input>", line, col,
            msg ? msg : "panic");
    fflush(stderr);
    exit(1);
}

ML_API void mylang_bounds_fail(long long index, long long length) {
    fprintf(stderr, "mylang: runtime error: index %lld out of bounds [0, %lld)\n", index,
            length);
    fflush(stderr);
    exit(1);
}

ML_API void mylang_null_fail(void) {
    fprintf(stderr, "mylang: runtime error: null pointer dereference\n");
    fflush(stderr);
    exit(1);
}

ML_API void mylang_div_fail(void) {
    fprintf(stderr, "mylang: runtime error: division by zero\n");
    fflush(stderr);
    exit(1);
}

// ---------------------------------------------------------------- 内存（不托管）
ML_API void* mylang_alloc(long long bytes) {
    if (bytes <= 0) return 0;
    void* p = malloc((size_t)bytes);
    if (!p) {
        fprintf(stderr, "mylang: runtime error: out of memory (%lld bytes)\n", bytes);
        exit(1);
    }
    return p;
}

ML_API void mylang_free(void* p) { free(p); }

ML_API void* mylang_realloc(void* p, long long bytes) {
    if (bytes <= 0) {
        free(p);
        return 0;
    }
    void* q = realloc(p, (size_t)bytes);
    if (!q) {
        fprintf(stderr, "mylang: runtime error: out of memory (%lld bytes)\n", bytes);
        exit(1);
    }
    return q;
}

// ---------------------------------------------------------------- 字符串 arena
// 所有字符串分配都从 arena 里切（bump allocator）：不单独释放，进程结束时由系统回收。
// 这样语言里就不需要（也不允许）对 str 调 free。
#define ARENA_CHUNK_BYTES (64 * 1024)

typedef struct ArenaChunk {
    struct ArenaChunk* next;
    size_t used;
    size_t cap;
} ArenaChunk;

static ArenaChunk* g_arena = 0;

static void* arena_alloc(size_t bytes) {
    const size_t need = (bytes + 15u) & ~(size_t)15u;
    if (!g_arena || g_arena->used + need > g_arena->cap) {
        size_t cap = ARENA_CHUNK_BYTES;
        if (need > cap) cap = need;
        ArenaChunk* c = (ArenaChunk*)malloc(cap + sizeof(ArenaChunk));
        if (!c) {
            fprintf(stderr, "mylang: runtime error: out of memory (strings)\n");
            exit(1);
        }
        c->next = g_arena;
        c->used = 0;
        c->cap = cap;
        g_arena = c;
    }
    char* p = (char*)(g_arena + 1) + g_arena->used;
    g_arena->used += need;
    return p;
}

// 供诊断/测试：当前从 arena 切出去的总字节数
ML_API long long mylang_arena_used(void) {
    long long total = 0;
    for (ArenaChunk* c = g_arena; c; c = c->next) total += (long long)c->used;
    return total;
}

// ---------------------------------------------------------------- 字符串
ML_API long long mylang_str_len(const char* s) {
    if (!s) return 0;
    long long n = 0;
    while (s[n]) ++n;
    return n;
}

ML_API int mylang_str_eq(const char* a, const char* b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

ML_API const char* mylang_str_concat(const char* a, const char* b) {
    const long long la = mylang_str_len(a);
    const long long lb = mylang_str_len(b);
    char* out = (char*)arena_alloc((size_t)(la + lb + 1));
    long long i = 0;
    for (long long k = 0; k < la; ++k) out[i++] = a[k];
    for (long long k = 0; k < lb; ++k) out[i++] = b[k];
    out[i] = '\0';
    return out;
}

// ---------------------------------------------------------------- JIT 符号转发
// JIT 按名字查 printf/malloc 时会落到 msvcrt.dll 的旧版：printf 缓冲不同、malloc 堆不同
// （跨堆 free 会崩）。这里转发到宿主自己的 CRT，供 InstallJitSymbols() 注册。
int mylang_printf_fwd(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}

int mylang_scanf_fwd(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vscanf(fmt, ap);
    va_end(ap);
    return r;
}

void* mylang_malloc_fwd(size_t bytes) { return malloc(bytes); }
void* mylang_realloc_fwd(void* p, size_t bytes) { return realloc(p, bytes); }
void* mylang_calloc_fwd(size_t n, size_t size) { return calloc(n, size); }
void mylang_free_fwd(void* p) { free(p); }
