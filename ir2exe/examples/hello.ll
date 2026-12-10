; hello.ll —— 普通控制台程序：printf + 返回值
; 用：ir2exe examples\hello.ll -o hello.exe
@fmt = private unnamed_addr constant [22 x i8] c"hello from ir2exe %d\0A\00"

declare i32 @printf(i8*, ...)

define i32 @main() {
entry:
  %msg = getelementptr inbounds [22 x i8], [22 x i8]* @fmt, i32 0, i32 0
  %r = call i32 (i8*, ...) @printf(i8* %msg, i32 7)
  ret i32 0
}
