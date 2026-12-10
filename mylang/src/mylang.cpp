// mylang —— 一个最小的语言，直接编译成 Windows exe。
//
// 语言特性（够用就行）：
//   let x = 1 + 2 * 3;
//   print(x);
//   if (x > 10) { print(100); } else { print(0); }
//   while (x > 0) { print(x); x = x - 1; }
//   只有一种类型：64 位整数。运算符：+ - * / % 和 < <= > >= == !=，以及一元 -。
//
// 用法：
//   mylang build   hello.my -o hello.exe   # 前端 → IR → obj → lld → exe（全进程内）
//   mylang emit-ir hello.my                # 只打印 LLVM IR，调试用
//   mylang run     hello.my                # 不落盘，JIT 直接跑
//
// 依赖：同一个目录下的 LLVM39ALL.dll（LLVM 3.9.1 x86 + lld COFF，导出 C API + lld_coff_link_main）

#include <cstdio>

#include <iostream>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>

#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/ExecutionEngine.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>

// DLL 里导出的 lld COFF 驱动
extern "C" __declspec(dllimport) int lld_coff_link_main(int argc, const char** argv);

namespace fs = std::filesystem;

// REPL 的 JIT 代码通过这个函数打印，输出走宿主的 stdout（保证与 prompt 顺序一致）
extern "C" __declspec(dllexport) void mylang_print_i64(long long value) {
    std::printf("%lld\n", value);
    std::fflush(stdout);
}


// ============================================================ 词法

enum class Tok {
    End,
    Num,
    Ident,
    KwLet,
    KwPrint,
    KwIf,
    KwElse,
    KwWhile,
    KwFn,
    KwReturn,
    Comma,
    LParen,
    RParen,
    LBrace,
    RBrace,
    Semi,
    Assign,
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Lt,
    Le,
    Gt,
    Ge,
    EqEq,
    NotEq,
};

struct Token {
    Tok kind = Tok::End;
    long long value = 0;
    std::string text;
    int line = 1;
};

class Lexer {
public:
    explicit Lexer(std::string src) : src_(std::move(src)) {}

    std::vector<Token> Scan() {
        std::vector<Token> out;
        while (true) {
            SkipSpaceAndComments();
            if (at_ >= src_.size()) {
                out.push_back({Tok::End, 0, "", line_});
                return out;
            }
            const char c = src_[at_];
            if (isdigit((unsigned char)c)) {
                out.push_back(Number());
                continue;
            }
            if (isalpha((unsigned char)c) || c == '_') {
                out.push_back(Identifier());
                continue;
            }
            out.push_back(Punct());
        }
    }

private:
    void SkipSpaceAndComments() {
        while (at_ < src_.size()) {
            const char c = src_[at_];
            if (c == '\n') {
                ++line_;
                ++at_;
            } else if (isspace((unsigned char)c)) {
                ++at_;
            } else if (c == '/' && at_ + 1 < src_.size() && src_[at_ + 1] == '/') {
                while (at_ < src_.size() && src_[at_] != '\n') ++at_;
            } else {
                return;
            }
        }
    }

    Token Number() {
        Token t;
        t.kind = Tok::Num;
        t.line = line_;
        const size_t start = at_;
        while (at_ < src_.size() && isdigit((unsigned char)src_[at_])) ++at_;
        t.value = std::strtoll(src_.substr(start, at_ - start).c_str(), nullptr, 10);
        return t;
    }

    Token Identifier() {
        Token t;
        t.line = line_;
        const size_t start = at_;
        while (at_ < src_.size() &&
               (isalnum((unsigned char)src_[at_]) || src_[at_] == '_'))
            ++at_;
        t.text = src_.substr(start, at_ - start);
        if (t.text == "let") t.kind = Tok::KwLet;
        else if (t.text == "print") t.kind = Tok::KwPrint;
        else if (t.text == "if") t.kind = Tok::KwIf;
        else if (t.text == "else") t.kind = Tok::KwElse;
        else if (t.text == "while") t.kind = Tok::KwWhile;
        else if (t.text == "fn") t.kind = Tok::KwFn;
        else if (t.text == "return") t.kind = Tok::KwReturn;
        else t.kind = Tok::Ident;
        return t;
    }

    Token Punct() {
        Token t;
        t.line = line_;
        const char c = src_[at_++];
        switch (c) {
        case '(': t.kind = Tok::LParen; break;
        case ')': t.kind = Tok::RParen; break;
        case '{': t.kind = Tok::LBrace; break;
        case '}': t.kind = Tok::RBrace; break;
        case ';': t.kind = Tok::Semi; break;
        case ',': t.kind = Tok::Comma; break;
        case '+': t.kind = Tok::Plus; break;
        case '-': t.kind = Tok::Minus; break;
        case '*': t.kind = Tok::Star; break;
        case '/': t.kind = Tok::Slash; break;
        case '%': t.kind = Tok::Percent; break;
        case '=':
            if (Peek('=')) {
                ++at_;
                t.kind = Tok::EqEq;
            } else {
                t.kind = Tok::Assign;
            }
            break;
        case '<':
            if (Peek('=')) {
                ++at_;
                t.kind = Tok::Le;
            } else {
                t.kind = Tok::Lt;
            }
            break;
        case '>':
            if (Peek('=')) {
                ++at_;
                t.kind = Tok::Ge;
            } else {
                t.kind = Tok::Gt;
            }
            break;
        case '!':
            if (Peek('=')) {
                ++at_;
                t.kind = Tok::NotEq;
            } else {
                Fail("expected '=' after '!'");
            }
            break;
        default:
            Fail(std::string("unexpected character '") + c + "'");
        }
        return t;
    }

    bool Peek(char c) const { return at_ < src_.size() && src_[at_] == c; }

    [[noreturn]] void Fail(const std::string& msg) {
        std::fprintf(stderr, "mylang: line %d: %s\n", line_, msg.c_str());
        std::exit(1);
    }

    std::string src_;
    size_t at_ = 0;
    int line_ = 1;
};

// ============================================================ AST

struct Expr;
struct Stmt;
using ExprPtr = std::unique_ptr<Expr>;
using StmtPtr = std::unique_ptr<Stmt>;

struct Expr {
    enum Kind { Num, Var, Binary, Unary, Call } kind = Num;
    long long value = 0;   // Num
    std::string name;      // Var / Call 的函数名
    Tok op = Tok::End;     // Binary / Unary
    ExprPtr lhs, rhs;
    std::vector<ExprPtr> args;   // Call
};

struct FnDecl {
    std::string name;
    std::vector<std::string> params;
    std::vector<StmtPtr> body;
};

struct Stmt {
    enum Kind { Let, Assign, Print, If, While, Block, Empty, Return } kind = Empty;
    std::string name;      // Let / Assign
    ExprPtr expr;          // Let / Assign / Print / If / While 的条件
    std::vector<StmtPtr> body;   // Block
    std::vector<StmtPtr> orelse; // If 的 else 分支
};

// ============================================================ 语法

class Parser {
public:
    explicit Parser(std::vector<Token> toks, bool lenient = false)
        : toks_(std::move(toks)), lenient_(lenient) {}

    std::vector<StmtPtr> ParseProgram() {
        std::vector<StmtPtr> out;
        while (Cur().kind != Tok::End) {
            if (Cur().kind == Tok::KwFn) {
                functions_.push_back(ParseFn());
                continue;
            }
            out.push_back(ParseStmt());
        }
        return out;
    }

    const std::vector<FnDecl>& functions() const { return functions_; }

    FnDecl ParseFn() {
        Expect(Tok::KwFn, "'fn'");
        FnDecl fn;
        fn.name = Expect(Tok::Ident, "a function name").text;
        Expect(Tok::LParen, "'('");
        if (Cur().kind != Tok::RParen) {
            for (;;) {
                fn.params.push_back(Expect(Tok::Ident, "a parameter name").text);
                if (!Accept(Tok::Comma)) break;
            }
        }
        Expect(Tok::RParen, "')'");
        auto body = ParseBlock();
        fn.body = std::move(body->body);
        return fn;
    }

private:
    const Token& Cur() const { return toks_[at_]; }
    const Token& PeekAt(size_t n) const {
        const size_t i = at_ + n;
        return toks_[i < toks_.size() ? i : toks_.size() - 1];
    }
    bool Accept(Tok k) {
        if (Cur().kind == k) {
            ++at_;
            return true;
        }
        return false;
    }
    const Token& Expect(Tok k, const char* what) {
        if (Cur().kind != k) {
            std::fprintf(stderr, "mylang: line %d: expected %s\n", Cur().line, what);
            std::exit(1);
        }
        return toks_[at_++];
    }

    // 分号：REPL 里可省（行尾即结束），文件模式仍然必须写
    void Semi() {
        if (Accept(Tok::Semi)) return;
        if (lenient_ && (Cur().kind == Tok::End || Cur().kind == Tok::RBrace ||
                          Cur().kind == Tok::KwElse))
            return;
        std::fprintf(stderr, "mylang: line %d: expected ';'\n", Cur().line);
        std::exit(1);
    }

    StmtPtr ParseStmt() {
        switch (Cur().kind) {
        case Tok::KwLet: return ParseLet();
        case Tok::KwPrint: return ParsePrint();
        case Tok::KwIf: return ParseIf();
        case Tok::KwWhile: return ParseWhile();
        case Tok::KwReturn: return ParseReturn();
        case Tok::LBrace: return ParseBlock();
        case Tok::Semi: {
            ++at_;
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Empty;
            return s;
        }
        default: return ParseAssignOrExpr();
        }
    }

    StmtPtr ParseLet() {
        Expect(Tok::KwLet, "'let'");
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Let;
        s->name = Expect(Tok::Ident, "a variable name").text;
        Expect(Tok::Assign, "'='");
        s->expr = ParseExpr();
        Semi();
        return s;
    }

    StmtPtr ParsePrint() {
        Expect(Tok::KwPrint, "'print'");
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Print;
        Expect(Tok::LParen, "'('");
        s->expr = ParseExpr();
        Expect(Tok::RParen, "')'");
        Semi();
        return s;
    }

    StmtPtr ParseIf() {
        Expect(Tok::KwIf, "'if'");
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::If;
        Expect(Tok::LParen, "'('");
        s->expr = ParseExpr();
        Expect(Tok::RParen, "')'");
        auto then_stmt = ParseStmt();
        if (then_stmt->kind == Stmt::Block) {
            s->body = std::move(then_stmt->body);
        } else {
            s->body.push_back(std::move(then_stmt));
        }
        if (Accept(Tok::KwElse)) {
            auto else_stmt = ParseStmt();
            if (else_stmt->kind == Stmt::Block) {
                s->orelse = std::move(else_stmt->body);
            } else {
                s->orelse.push_back(std::move(else_stmt));
            }
        }
        return s;
    }

    StmtPtr ParseWhile() {
        Expect(Tok::KwWhile, "'while'");
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::While;
        Expect(Tok::LParen, "'('");
        s->expr = ParseExpr();
        Expect(Tok::RParen, "')'");
        auto body_stmt = ParseStmt();
        if (body_stmt->kind == Stmt::Block) {
            s->body = std::move(body_stmt->body);
        } else {
            s->body.push_back(std::move(body_stmt));
        }
        return s;
    }

    StmtPtr ParseReturn() {
        Expect(Tok::KwReturn, "'return'");
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Return;
        s->expr = ParseExpr();
        Semi();
        return s;
    }

    StmtPtr ParseBlock() {
        Expect(Tok::LBrace, "'{'");
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Block;
        while (Cur().kind != Tok::RBrace) {
            if (Cur().kind == Tok::End) {
                std::fprintf(stderr, "mylang: line %d: unexpected end of file in block\n",
                             Cur().line);
                std::exit(1);
            }
            s->body.push_back(ParseStmt());
        }
        Expect(Tok::RBrace, "'}'");
        return s;
    }

    StmtPtr ParseAssignOrExpr() {
        // 只有「标识符 = 表达式」当赋值，其它当表达式语句（目前没有副作用，所以忽略结果）
        if (Cur().kind == Tok::Ident && PeekAt(1).kind == Tok::Assign) {
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Assign;
            s->name = toks_[at_++].text;
            ++at_;  // '='
            s->expr = ParseExpr();
            Semi();
            return s;
        }
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Print;  // 表达式语句：算出值丢掉（用 print 的 codegen 但丢弃值）
        s->expr = ParseExpr();
        Semi();
        s->name = "__expr__";  // 裸表达式：结果直接打印（计算器行为）
        return s;
    }

    ExprPtr ParseExpr() { return ParseComparison(); }

    ExprPtr ParseComparison() {
        ExprPtr lhs = ParseAddSub();
        while (true) {
            const Tok k = Cur().kind;
            if (k != Tok::Lt && k != Tok::Le && k != Tok::Gt && k != Tok::Ge &&
                k != Tok::EqEq && k != Tok::NotEq)
                return lhs;
            ++at_;
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Binary;
            e->op = k;
            e->lhs = std::move(lhs);
            e->rhs = ParseAddSub();
            lhs = std::move(e);
        }
    }

    ExprPtr ParseAddSub() {
        ExprPtr lhs = ParseMulDiv();
        while (Cur().kind == Tok::Plus || Cur().kind == Tok::Minus) {
            const Tok k = toks_[at_++].kind;
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Binary;
            e->op = k;
            e->lhs = std::move(lhs);
            e->rhs = ParseMulDiv();
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr ParseMulDiv() {
        ExprPtr lhs = ParseUnary();
        while (Cur().kind == Tok::Star || Cur().kind == Tok::Slash ||
               Cur().kind == Tok::Percent) {
            const Tok k = toks_[at_++].kind;
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Binary;
            e->op = k;
            e->lhs = std::move(lhs);
            e->rhs = ParseUnary();
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr ParseUnary() {
        if (Cur().kind == Tok::Minus) {
            ++at_;
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Unary;
            e->op = Tok::Minus;
            e->lhs = ParseUnary();
            return e;
        }
        return ParsePrimary();
    }

    ExprPtr ParsePrimary() {
        if (Cur().kind == Tok::Num) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Num;
            e->value = toks_[at_++].value;
            return e;
        }
        if (Cur().kind == Tok::Ident) {
            auto e = std::make_unique<Expr>();
            e->name = toks_[at_++].text;
            if (Accept(Tok::LParen)) {          // 函数调用
                e->kind = Expr::Call;
                if (Cur().kind != Tok::RParen) {
                    for (;;) {
                        e->args.push_back(ParseExpr());
                        if (!Accept(Tok::Comma)) break;
                    }
                }
                Expect(Tok::RParen, "')'");
                return e;
            }
            e->kind = Expr::Var;
            return e;
        }
        if (Accept(Tok::LParen)) {
            ExprPtr e = ParseExpr();
            Expect(Tok::RParen, "')'");
            return e;
        }
        std::fprintf(stderr, "mylang: line %d: expected an expression\n", Cur().line);
        std::exit(1);
    }

    std::vector<Token> toks_;
    size_t at_ = 0;
    bool lenient_ = false;
    std::vector<FnDecl> functions_;
};

// ============================================================ IR 生成

class Codegen {
public:
    explicit Codegen(const std::string& module_name, bool repl = false,
                     std::vector<std::string>* slot_names = nullptr,
                     std::map<std::string, int>* slot_index = nullptr,
                     bool host_print = false)
        : repl_(repl), host_print_mode_(host_print), slot_names_ext_(slot_names),
          slot_index_ext_(slot_index) {
        ctx_ = LLVMContextCreate();
        mod_ = LLVMModuleCreateWithNameInContext(module_name.c_str(), ctx_);
        builder_ = LLVMCreateBuilderInContext(ctx_);
        i64_ = LLVMInt64TypeInContext(ctx_);
        i32_ = LLVMInt32TypeInContext(ctx_);
        i8_ = LLVMInt8TypeInContext(ctx_);
        i8ptr_ = LLVMPointerType(i8_, 0);

        // i32 printf(const char* fmt, ...)
        LLVMTypeRef params[1] = {i8ptr_};
        LLVMTypeRef printf_type = LLVMFunctionType(i32_, params, 1, 1);
        printf_ = LLVMAddFunction(mod_, "printf", printf_type);

        // 打印用的格式串 "%lld\n"
        const char* fmt = "%lld\n";
        LLVMValueRef str = LLVMConstStringInContext(
            ctx_, fmt, (unsigned)std::strlen(fmt) + 1, 1);
        fmt_ = LLVMAddGlobal(mod_, LLVMArrayType(i8_, (unsigned)std::strlen(fmt) + 1),
                             ".fmt.i64");
        LLVMSetInitializer(fmt_, str);
        LLVMSetGlobalConstant(fmt_, 1);
        LLVMSetLinkage(fmt_, LLVMPrivateLinkage);
        LLVMSetUnnamedAddr(fmt_, 1);

        if (repl_ || host_print_mode_) {
            // 打印走宿主导出函数，避免 JIT 里的 printf 用到别的 CRT 缓冲
            LLVMTypeRef params[1] = {i64_};
            host_print_ = LLVMAddFunction(
                mod_, "mylang_print_i64", LLVMFunctionType(LLVMVoidTypeInContext(ctx_),
                                                          params, 1, 0));
        }
    }

    ~Codegen() {
        LLVMDisposeBuilder(builder_);
        if (mod_) LLVMDisposeModule(mod_);
        LLVMContextDispose(ctx_);
    }

    // 生成 main 函数
    LLVMValueRef EmitProgram(const std::vector<StmtPtr>& prog) {
        LLVMTypeRef main_type = LLVMFunctionType(i32_, nullptr, 0, 0);
        LLVMValueRef main_fn = LLVMAddFunction(mod_, "main", main_type);
        cur_fn_ = main_fn;
        LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ctx_, main_fn, "entry");
        LLVMPositionBuilderAtEnd(builder_, entry);

        terminated_ = false;
        for (const auto& s : prog) EmitStmt(s.get());
        LLVMBuildRet(builder_, LLVMConstInt(i32_, 0, 0));

        // lld 3.9 不会合成 MSVC 的 CFG 表符号，自己定义成空表（link.exe 会自动合成，lld 不会）
        AddGuardStubs();
        return main_fn;
    }

    // 先把所有函数声明好（这样递归调用 / 前向调用都没问题）
    void DeclareFunctions(const std::vector<FnDecl>& fns) {
        for (const FnDecl& fn : fns) {
            std::vector<LLVMTypeRef> params(fn.params.size(), i64_);
            LLVMTypeRef fn_type =
                LLVMFunctionType(i64_, params.empty() ? nullptr : params.data(),
                                 (unsigned)params.size(), 0);
            fn_values_[fn.name] = LLVMAddFunction(mod_, fn.name.c_str(), fn_type);
        }
    }

    void EmitFunction(const FnDecl& fn) {
        LLVMValueRef f = fn_values_[fn.name];
        cur_fn_ = f;

        // 每个函数一份新的变量表
        std::map<std::string, LLVMValueRef> saved_vars;
        saved_vars.swap(vars_);

        LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ctx_, f, "entry");
        LLVMPositionBuilderAtEnd(builder_, entry);
        terminated_ = false;
        for (size_t i = 0; i < fn.params.size(); ++i) {
            LLVMValueRef slot =
                LLVMBuildAlloca(builder_, i64_, fn.params[i].c_str());
            LLVMBuildStore(builder_, LLVMGetParam(f, (unsigned)i), slot);
            vars_[fn.params[i]] = slot;
        }
        for (const auto& s : fn.body) EmitStmt(s.get());
        if (!terminated_) LLVMBuildRet(builder_, LLVMConstInt(i64_, 0, 0));

        vars_.swap(saved_vars);
    }

    void AddGuardStubs() {
        for (const char* name : {"__guard_iat_table", "__guard_longjmp_table",
                                 "__enclave_config", "__guard_eh_cont_table"}) {
            LLVMValueRef g = LLVMAddGlobal(mod_, i8ptr_, name);
            LLVMSetInitializer(g, LLVMConstNull(i8ptr_));
            LLVMSetLinkage(g, LLVMExternalLinkage);
        }
        for (const char* name : {"__guard_iat_count", "__guard_longjmp_count",
                                 "__guard_eh_cont_count"}) {
            LLVMValueRef g = LLVMAddGlobal(mod_, i64_, name);
            LLVMSetInitializer(g, LLVMConstInt(i64_, 0, 0));
            LLVMSetLinkage(g, LLVMExternalLinkage);
        }
    }

    bool Verify() {
        char* err = nullptr;
        if (LLVMVerifyModule(mod_, LLVMReturnStatusAction, &err)) {
            std::fprintf(stderr, "mylang: IR verification failed: %s\n", err);
            return false;
        }
        return true;
    }

    std::string DumpIR() {
        char* text = LLVMPrintModuleToString(mod_);
        std::string out = text ? text : "";
        LLVMDisposeMessage(text);
        return out;
    }

    bool EmitObject(const std::string& path) {
        LLVMInitializeX86TargetInfo();
        LLVMInitializeX86Target();
        LLVMInitializeX86TargetMC();
        LLVMInitializeX86AsmPrinter();

        char* triple = LLVMGetDefaultTargetTriple();
        LLVMTargetRef target = nullptr;
        char* err = nullptr;
        if (LLVMGetTargetFromTriple(triple, &target, &err)) {
            std::fprintf(stderr, "mylang: %s\n", err ? err : "bad target");
            return false;
        }
        LLVMSetTarget(mod_, triple);
        LLVMTargetMachineRef tm = LLVMCreateTargetMachine(
            target, triple, "x86-64", "", LLVMCodeGenLevelDefault, LLVMRelocDefault,
            LLVMCodeModelDefault);
        const bool ok = !LLVMTargetMachineEmitToFile(tm, mod_, (char*)path.c_str(),
                                                     LLVMObjectFile, &err);
        if (!ok) std::fprintf(stderr, "mylang: emit failed: %s\n", err ? err : "?");
        LLVMDisposeTargetMachine(tm);
        LLVMDisposeMessage(triple);
        return ok;
    }

    LLVMModuleRef module() { return mod_; }
    LLVMContextRef context() { return ctx_; }

    // REPL 用：生成 i64 @__eval(i64* vars)，变量都住在外面的 vars 数组里，
    // 这样每行只执行自己那一句，之前的状态由宿主保留，不会被重放。
    LLVMValueRef EmitEval(const std::vector<StmtPtr>& prog) {
        LLVMTypeRef params[1] = {LLVMPointerType(i64_, 0)};
        LLVMTypeRef fn_type = LLVMFunctionType(i64_, params, 1, 0);
        LLVMValueRef fn = LLVMAddFunction(mod_, "__eval", fn_type);
        cur_fn_ = fn;
        vars_arg_ = LLVMGetParam(fn, 0);
        LLVMPositionBuilderAtEnd(builder_,
                                 LLVMAppendBasicBlockInContext(ctx_, fn, "entry"));
        for (const auto& s : prog) EmitStmt(s.get());
        LLVMBuildRet(builder_, LLVMConstInt(i64_, 0, 0));
        return fn;
    }

    int SlotCount() const {
        return (int)(slot_names_ext_ ? slot_names_ext_->size()
                                     : slot_names_own_.size());
    }
    const std::vector<std::string>& SlotNames() const {
        return slot_names_ext_ ? *slot_names_ext_ : slot_names_own_;
    }

    // 把 module 交给 ExecutionEngine 之后，析构时不能再 dispose
    LLVMModuleRef ReleaseModule() {
        LLVMModuleRef m = mod_;
        mod_ = nullptr;
        return m;
    }

private:
    bool repl_ = false;
    bool host_print_mode_ = false;   // JIT: print 走宿主，避开 msvcrt 的 printf 缓冲
    LLVMValueRef vars_arg_ = nullptr;                   // REPL: i64* 参数
    std::vector<std::string>* slot_names_ext_ = nullptr;  // 宿主持有的槽位表
    std::map<std::string, int>* slot_index_ext_ = nullptr;
    std::vector<std::string> slot_names_own_;           // 没传外部表时的后备
    std::map<std::string, int> slot_index_own_;

    std::vector<std::string>& slots() {
        return slot_names_ext_ ? *slot_names_ext_ : slot_names_own_;
    }
    std::map<std::string, int>& slot_map() {
        return slot_index_ext_ ? *slot_index_ext_ : slot_index_own_;
    }

    // --- 变量：默认 alloca + load/store（赋值不需要 phi）；
    //     REPL 模式下改成宿主提供的 i64 数组槽位。
    std::map<std::string, LLVMValueRef> vars_;

    LLVMValueRef SlotPtr(const std::string& name, bool create, int line) {
        auto& map = slot_map();
        auto& list = slots();
        auto it = map.find(name);
        int idx;
        if (it == map.end()) {
            if (!create) {
                std::fprintf(stderr, "mylang: undefined variable '%s'\n", name.c_str());
                std::exit(1);
            }
            idx = (int)list.size();
            list.push_back(name);
            map[name] = idx;
        } else {
            idx = it->second;
        }
        LLVMValueRef index = LLVMConstInt(i32_, idx, 0);
        return LLVMBuildGEP(builder_, vars_arg_, &index, 1, name.c_str());
    }

    LLVMValueRef LookupVar(const std::string& name, int line) {
        auto it = vars_.find(name);
        if (it == vars_.end()) {
            std::fprintf(stderr, "mylang: line %d: undefined variable '%s'\n", line,
                         name.c_str());
            std::exit(1);
        }
        return it->second;
    }

    void EmitStmt(const Stmt* s) {
        switch (s->kind) {
        case Stmt::Empty:
            break;
        case Stmt::Let: {
            LLVMValueRef val = EmitExpr(s->expr.get());
            if (repl_) {
                LLVMBuildStore(builder_, val, SlotPtr(s->name, true, 0));
            } else {
                LLVMValueRef slot = LLVMBuildAlloca(builder_, i64_, s->name.c_str());
                LLVMBuildStore(builder_, val, slot);
                vars_[s->name] = slot;
            }
            break;
        }
        case Stmt::Assign: {
            LLVMValueRef val = EmitExpr(s->expr.get());
            if (repl_) {
                LLVMBuildStore(builder_, val, SlotPtr(s->name, false, 0));
            } else {
                LLVMBuildStore(builder_, val, LookupVar(s->name, 0));
            }
            break;
        }
        case Stmt::Print: {
            LLVMValueRef val = EmitExpr(s->expr.get());
            if (s->name == "__expr__") {
                // 裸表达式：值需要打印出来
            }
            if (repl_ || host_print_mode_) {
                LLVMValueRef call_args[1] = {val};
                LLVMBuildCall(builder_, host_print_, call_args, 1, "");
                break;
            }
            LLVMValueRef idx[2] = {LLVMConstInt(i32_, 0, 0), LLVMConstInt(i32_, 0, 0)};
            LLVMValueRef fmt = LLVMBuildGEP(builder_, fmt_, idx, 2, "");
            LLVMValueRef call_args[2] = {fmt, val};
            LLVMBuildCall(builder_, printf_, call_args, 2, "");
            break;
        }
        case Stmt::Return:
            LLVMBuildRet(builder_, EmitExpr(s->expr.get()));
            terminated_ = true;
            break;
        case Stmt::Block:
            for (const auto& st : s->body) EmitStmt(st.get());
            break;
        case Stmt::If: {
            LLVMValueRef cond = EmitCond(s->expr.get());
            LLVMBasicBlockRef then_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "if.then");
            LLVMBasicBlockRef else_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "if.else");
            LLVMBasicBlockRef end_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "if.end");
            LLVMBuildCondBr(builder_, cond, then_bb, else_bb);

            LLVMPositionBuilderAtEnd(builder_, then_bb);
            terminated_ = false;
            for (const auto& st : s->body) EmitStmt(st.get());
            if (!terminated_) LLVMBuildBr(builder_, end_bb);

            LLVMPositionBuilderAtEnd(builder_, else_bb);
            terminated_ = false;
            for (const auto& st : s->orelse) EmitStmt(st.get());
            if (!terminated_) LLVMBuildBr(builder_, end_bb);

            LLVMPositionBuilderAtEnd(builder_, end_bb);
            terminated_ = false;
            break;
        }
        case Stmt::While: {
            LLVMBasicBlockRef cond_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "while.cond");
            LLVMBasicBlockRef body_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "while.body");
            LLVMBasicBlockRef end_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "while.end");
            LLVMBuildBr(builder_, cond_bb);

            LLVMPositionBuilderAtEnd(builder_, cond_bb);
            terminated_ = false;
            LLVMValueRef cond = EmitCond(s->expr.get());
            LLVMBuildCondBr(builder_, cond, body_bb, end_bb);

            LLVMPositionBuilderAtEnd(builder_, body_bb);
            terminated_ = false;
            for (const auto& st : s->body) EmitStmt(st.get());
            if (!terminated_) LLVMBuildBr(builder_, cond_bb);

            LLVMPositionBuilderAtEnd(builder_, end_bb);
            terminated_ = false;
            break;
        }
        }
    }

    // 条件：非 0 为真
    LLVMValueRef EmitCond(const Expr* e) {
        LLVMValueRef v = EmitExpr(e);
        return LLVMBuildICmp(builder_, LLVMIntNE, v, LLVMConstInt(i64_, 0, 0), "cond");
    }

    LLVMValueRef EmitExpr(const Expr* e) {
        switch (e->kind) {
        case Expr::Num: return LLVMConstInt(i64_, (unsigned long long)e->value, 0);
        case Expr::Var:
            if (repl_)
                return LLVMBuildLoad(builder_, SlotPtr(e->name, false, 0), e->name.c_str());
            return LLVMBuildLoad(builder_, LookupVar(e->name, 0), e->name.c_str());
        case Expr::Call: {
            auto it = fn_values_.find(e->name);
            if (it == fn_values_.end()) {
                std::fprintf(stderr, "mylang: unknown function '%s'\n", e->name.c_str());
                std::exit(1);
            }
            std::vector<LLVMValueRef> args;
            args.reserve(e->args.size());
            for (const auto& a : e->args) args.push_back(EmitExpr(a.get()));
            return LLVMBuildCall(builder_, it->second,
                                 args.empty() ? nullptr : args.data(),
                                 (unsigned)args.size(), e->name.c_str());
        }
        case Expr::Unary: {
            LLVMValueRef v = EmitExpr(e->lhs.get());
            return LLVMBuildNeg(builder_, v, "neg");
        }
        case Expr::Binary: {
            LLVMValueRef l = EmitExpr(e->lhs.get());
            LLVMValueRef r = EmitExpr(e->rhs.get());
            switch (e->op) {
            case Tok::Plus: return LLVMBuildAdd(builder_, l, r, "add");
            case Tok::Minus: return LLVMBuildSub(builder_, l, r, "sub");
            case Tok::Star: return LLVMBuildMul(builder_, l, r, "mul");
            case Tok::Slash: return LLVMBuildSDiv(builder_, l, r, "div");
            case Tok::Percent: return LLVMBuildSRem(builder_, l, r, "rem");
            case Tok::Lt: return BoolToInt(LLVMBuildICmp(builder_, LLVMIntSLT, l, r, "lt"));
            case Tok::Le: return BoolToInt(LLVMBuildICmp(builder_, LLVMIntSLE, l, r, "le"));
            case Tok::Gt: return BoolToInt(LLVMBuildICmp(builder_, LLVMIntSGT, l, r, "gt"));
            case Tok::Ge: return BoolToInt(LLVMBuildICmp(builder_, LLVMIntSGE, l, r, "ge"));
            case Tok::EqEq: return BoolToInt(LLVMBuildICmp(builder_, LLVMIntEQ, l, r, "eq"));
            case Tok::NotEq: return BoolToInt(LLVMBuildICmp(builder_, LLVMIntNE, l, r, "ne"));
            default: break;
            }
            break;
        }
        }
        return LLVMConstInt(i64_, 0, 0);
    }

    LLVMValueRef BoolToInt(LLVMValueRef b) {
        return LLVMBuildZExt(builder_, b, i64_, "bool2int");
    }

    LLVMContextRef ctx_ = nullptr;
    LLVMModuleRef mod_ = nullptr;
    LLVMBuilderRef builder_ = nullptr;
    LLVMTypeRef i64_ = nullptr, i32_ = nullptr, i8_ = nullptr, i8ptr_ = nullptr;
    LLVMValueRef printf_ = nullptr, fmt_ = nullptr;
    LLVMValueRef host_print_ = nullptr;   // REPL: 宿主导出的打印函数
    std::map<std::string, LLVMValueRef> fn_values_;   // 函数名 → LLVM 函数
    bool terminated_ = false;   // 当前基本块是否已有终结指令（return）
    LLVMValueRef cur_fn_ = nullptr;
};

// ============================================================ 链接（进程内 lld）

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
                     "kernel32.lib, chkstk.obj)\n",
                     fs::path(_pgmptr ? _pgmptr : "").parent_path().string().c_str());
        return false;
    }
    for (const auto& dir : lib_dirs) args.push_back("/libpath:" + dir);
    args.push_back(obj_path);
    for (const char* lib : {"ucrt.lib", "legacy_stdio_definitions.lib",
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
        "REPL: :vars lists variables, :quit exits. A bare expression prints its value.\n"
        "\n"
        "Language: let / print / if / else / while, int64 only,\n"
        "          + - * / %, < <= > >= == !=, unary minus, // comments\n");
}

// ---------------------------------------------------------------- REPL（增量 JIT）
// 状态放在宿主的 i64 数组里，每行编译成 i64 __eval(i64*)，执行完丢弃模块。
// 之前的行不会重放，所以 print 的副作用不会重复。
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

    for (int i = 3; i < argc; ++i) {
        const std::string a = argv[i];
        if ((a == "-o" || a == "--output") && i + 1 < argc) {
            output = argv[++i];
        } else if (a == "-v" || a == "--verbose") {
            verbose = true;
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
    for (const FnDecl& fn : parser.functions()) cg.EmitFunction(fn);
    cg.EmitProgram(program);
    if (!cg.Verify()) return 1;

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
