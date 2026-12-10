// mylang - a tiny language that compiles straight to a Windows exe.
// AST -> LLVM IR -> object file.

#pragma once

#include "ast.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/ExecutionEngine.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Transforms/PassManagerBuilder.h>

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

    // 跑 LLVM 的优化流水线（legacy PassManager）
    void Optimize(unsigned level) {
        if (level == 0) return;
        LLVMPassManagerBuilderRef pmb = LLVMPassManagerBuilderCreate();
        LLVMPassManagerBuilderSetOptLevel(pmb, level);
        LLVMPassManagerBuilderSetSizeLevel(pmb, 0);
        LLVMPassManagerRef pm = LLVMCreatePassManager();
        LLVMPassManagerBuilderPopulateModulePassManager(pmb, pm);
        LLVMRunPassManager(pm, mod_);
        LLVMDisposePassManager(pm);
        LLVMPassManagerBuilderDispose(pmb);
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
