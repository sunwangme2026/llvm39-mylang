; guard.ll —— 给 lld 3.9 补上 MSVC CRT 期望的 CFG（控制流保护）符号。
; MSVC 的 link.exe 会自动合成这些；lld 3.9 不合成，所以显式定义成空表。
; 用 llc 编译成 .obj 后一起链进去。

target triple = "x86_64-pc-windows-msvc"

@__guard_iat_table = global i8* null
@__guard_iat_count = global i64 0
@__guard_longjmp_table = global i8* null
@__guard_longjmp_count = global i64 0
@__enclave_config = global i8* null
@__guard_eh_cont_table = global i8* null
@__guard_eh_cont_count = global i64 0
