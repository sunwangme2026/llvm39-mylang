; tiny.ll —— 不依赖 CRT 的最小程序：int maincc(void) { return 42; }
; 用：ir2exe examples\tiny.ll -o tiny.exe --no-crt --entry maincc
define i32 @maincc() {
entry:
  ret i32 42
}
