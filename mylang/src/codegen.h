// mylang - a tiny language that compiles straight to a Windows exe.
// AST -> LLVM IR -> object file.

#pragma once

#include "ast.h"
#include "diag.h"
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

        // 静态运行时（mylangrt.lib）：AOT 由链接器解析，JIT 由宿主导出表解析
        LLVMTypeRef void_ty = LLVMVoidTypeInContext(ctx_);
        LLVMTypeRef dbl_ty = LLVMDoubleTypeInContext(ctx_);
        LLVMTypeRef params2[2] = {i64_, i64_};
        LLVMTypeRef panic_params[1] = {i8ptr_};
        auto decl = [&](const char* name, LLVMTypeRef param) {
            LLVMTypeRef params[1] = {param};
            return LLVMAddFunction(mod_, name, LLVMFunctionType(void_ty, params, 1, 0));
        };
        print_i64_ = decl("mylang_print_i64", i64_);
        print_i32_ = decl("mylang_print_i32", i32_);
        print_f64_ = decl("mylang_print_f64", dbl_ty);
        print_bool_ = decl("mylang_print_bool", i32_);   // bool 零扩展成 i32 传入
        print_str_ = decl("mylang_print_str", i8ptr_);

        // 字符串：len / eq / concat
        LLVMTypeRef one_ptr[1] = {i8ptr_};
        LLVMTypeRef one_i64[1] = {i64_};
        LLVMTypeRef one_i32[1] = {i32_};
        LLVMTypeRef one_dbl[1] = {LLVMDoubleTypeInContext(ctx_)};
        LLVMTypeRef two_ptr[2] = {i8ptr_, i8ptr_};
        str_len_ = LLVMAddFunction(
            mod_, "mylang_str_len", LLVMFunctionType(i64_, one_ptr, 1, 0));
        str_eq_ = LLVMAddFunction(
            mod_, "mylang_str_eq", LLVMFunctionType(i32_, two_ptr, 2, 0));
        to_str_i64_ = LLVMAddFunction(
            mod_, "mylang_to_str_i64", LLVMFunctionType(i8ptr_, one_i64, 1, 0));
        to_str_f64_ = LLVMAddFunction(
            mod_, "mylang_to_str_f64", LLVMFunctionType(i8ptr_, one_dbl, 1, 0));
        to_str_bool_ = LLVMAddFunction(
            mod_, "mylang_to_str_bool", LLVMFunctionType(i8ptr_, one_i32, 1, 0));

        str_concat_ = LLVMAddFunction(
            mod_, "mylang_str_concat", LLVMFunctionType(i8ptr_, two_ptr, 2, 0));

        // 输入：const char* mylang_read_line() / long long mylang_to_i64(const char*)
        read_line_ = LLVMAddFunction(
            mod_, "mylang_read_line", LLVMFunctionType(i8ptr_, nullptr, 0, 0));
        to_i64_ = LLVMAddFunction(
            mod_, "mylang_to_i64", LLVMFunctionType(i64_, one_ptr, 1, 0));


        // 内存：i8* mylang_alloc(i64) / void mylang_free(i8*)
        LLVMTypeRef alloc_params[1] = {i64_};
        alloc_ = LLVMAddFunction(mod_, "mylang_alloc",
                                 LLVMFunctionType(i8ptr_, alloc_params, 1, 0));
        LLVMTypeRef free_params[1] = {i8ptr_};
        free_ = LLVMAddFunction(mod_, "mylang_free",
                                LLVMFunctionType(void_ty, free_params, 1, 0));

        // 计算元素大小用（x86-64 Windows）
        const char* dl = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-"
                         "n8:16:32:64-S128";
        LLVMSetDataLayout(mod_, dl);
        target_data_ = LLVMCreateTargetData(dl);
        null_fail_ = LLVMAddFunction(
            mod_, "mylang_null_fail",
            LLVMFunctionType(LLVMVoidTypeInContext(ctx_), nullptr, 0, 0));
        panic_ = LLVMAddFunction(
            mod_, "mylang_panic",
            LLVMFunctionType(LLVMVoidTypeInContext(ctx_), panic_params, 1, 0));
        bounds_fail_ = LLVMAddFunction(
            mod_, "mylang_bounds_fail",
            LLVMFunctionType(LLVMVoidTypeInContext(ctx_), params2, 2, 0));
        div_fail_ = LLVMAddFunction(
            mod_, "mylang_div_fail",
            LLVMFunctionType(LLVMVoidTypeInContext(ctx_), nullptr, 0, 0));
    }

    LLVMValueRef FmtGlobal(const char* name, const char* fmt) {
        const unsigned len = (unsigned)std::strlen(fmt) + 1;
        LLVMValueRef str = LLVMConstStringInContext(ctx_, fmt, len, 1);
        LLVMValueRef g = LLVMAddGlobal(mod_, LLVMArrayType(i8_, len), name);
        LLVMSetInitializer(g, str);
        LLVMSetGlobalConstant(g, 1);
        LLVMSetLinkage(g, LLVMPrivateLinkage);
        LLVMSetUnnamedAddr(g, 1);
        return g;
    }

    ~Codegen() {
        LLVMDisposeBuilder(builder_);
        if (mod_) LLVMDisposeModule(mod_);
        LLVMContextDispose(ctx_);
    }

    // 生成 main 函数
    LLVMValueRef EmitProgram(const std::vector<StmtPtr>& prog) {
        // 用户自己写了 fn main 吗（此时 fn_params_/fn_ret_ 里还是它的签名）
        const bool has_user_main = fn_values_.count("main") > 0;
        Ty user_main_ret = Ty::I64;
        if (has_user_main && !prog.empty())
            g_diag.Fail(1, 1,
                        "'fn main' cannot be combined with top-level statements; "
                        "move them inside main (or drop main to keep a script)");
        if (has_user_main) {
            if (!fn_params_["main"].empty())
                g_diag.Fail(1, 1, "'main' must not take parameters");
            user_main_ret = fn_ret_["main"].ty;
            if (user_main_ret != Ty::I32 && user_main_ret != Ty::I64)
                g_diag.Fail(1, 1, "'main' must return i32 or i64");
        }

        LLVMTypeRef main_type = LLVMFunctionType(i32_, nullptr, 0, 0);
        LLVMValueRef main_fn = LLVMAddFunction(mod_, "main", main_type);
        cur_fn_ = main_fn;
        cur_fn_name_ = "main";
        TypeInfo main_ret;
        main_ret.ty = Ty::I32;
        fn_ret_["main"] = main_ret;
        fn_params_["main"] = {};
        LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ctx_, main_fn, "entry");
        LLVMPositionBuilderAtEnd(builder_, entry);

        terminated_ = false;
        EnterScope();
        for (const auto& s : prog) EmitStmt(s.get());
        LeaveScope();

        if (has_user_main) {
            LLVMValueRef rc = LLVMBuildCall(builder_, fn_values_["main"], nullptr, 0,
                                            "rc");
            if (user_main_ret == Ty::I64)
                rc = LLVMBuildTrunc(builder_, rc, i32_, "exit");
            LLVMBuildRet(builder_, rc);
        } else {
            LLVMBuildRet(builder_, LLVMConstInt(i32_, 0, 0));
        }

        // lld 3.9 不会合成 MSVC 的 CFG 表符号，自己定义成空表（link.exe 会自动合成，lld 不会）
        AddGuardStubs();
        return main_fn;
    }

    // 声明所有结构体（字段目前只支持标量）
    void DeclareStructs(const std::vector<StructDecl>& decls) {
        for (const StructDecl& sd : decls) {
            LLVMTypeRef ty = LLVMStructCreateNamed(ctx_, sd.name.c_str());
            struct_types_[sd.name] = ty;
            std::vector<LLVMTypeRef> elements;
            std::map<std::string, int> index;
            for (size_t i = 0; i < sd.fields.size(); ++i) {
                const FieldDecl& f = sd.fields[i];
                if (f.ty == Ty::Struct || f.ty == Ty::Arr)
                    g_diag.Fail(1, 1, "struct field '" + f.name +
                                          "' must be a scalar type for now");
                elements.push_back(LlvmTy(f.ty));
                index[f.name] = (int)i;
                field_types_[sd.name + "." + f.name] = f.ty;
            }
            LLVMStructSetBody(ty, elements.data(), (unsigned)elements.size(), 0);
            struct_fields_[sd.name] = index;
        }
    }

    // 先把所有函数声明好（这样递归调用 / 前向调用都没问题）
    void DeclareFunctions(const std::vector<FnDecl>& fns) {
        for (const FnDecl& fn : fns) {
            std::vector<TypeInfo> pinfo;
            pinfo.reserve(fn.params.size());
            for (size_t i = 0; i < fn.params.size(); ++i) {
                TypeInfo t;
                t.ty = i < fn.param_types.size() ? fn.param_types[i] : Ty::I64;
                t.elem = i < fn.param_elems.size() ? fn.param_elems[i] : Ty::I64;
                t.name = i < fn.param_names.size() ? fn.param_names[i] : std::string();
                if (t.ty == Ty::Arr)
                    g_diag.Fail(1, 1, "arrays cannot be parameters yet");
                if (t.ty == Ty::Struct && !struct_types_.count(t.name))
                    g_diag.Fail(1, 1, "unknown struct '" + t.name + "'");
                pinfo.push_back(t);
            }
            TypeInfo ret;
            ret.ty = fn.ret;
            ret.elem = fn.ret_elem;
            ret.name = fn.ret_name;
            if (ret.ty == Ty::Struct)
                g_diag.Fail(1, 1, "structs cannot be returned yet: '" + fn.name + "'");
            if (ret.ty == Ty::Arr)
                g_diag.Fail(1, 1, "arrays cannot be returned yet: '" + fn.name + "'");
            std::vector<LLVMTypeRef> params;
            params.reserve(pinfo.size());
            for (const TypeInfo& t : pinfo) params.push_back(LlvmTyOf(t));
            LLVMTypeRef fn_type = LLVMFunctionType(
                LlvmTyOf(ret), params.empty() ? nullptr : params.data(),
                (unsigned)params.size(), fn.variadic ? 1 : 0);
            // 用户的 main 用 mylang_main 作符号名，避免和 C 入口的 main 冲突
            const std::string symbol = (fn.name == "main") ? "mylang_main" : fn.name;
            // 模块里可能已经有同名声明（例如内置的 printf），复用它避免 printf.1
            LLVMValueRef fnv = LLVMGetNamedFunction(mod_, symbol.c_str());
            if (!fnv) fnv = LLVMAddFunction(mod_, symbol.c_str(), fn_type);
            fn_values_[fn.name] = fnv;
            fn_params_[fn.name] = pinfo;
            fn_ret_[fn.name] = ret;
            fn_variadic_[fn.name] = fn.variadic;
        }
    }

    void EmitFunction(const FnDecl& fn) {
        LLVMValueRef f = fn_values_[fn.name];
        cur_fn_ = f;
        cur_fn_name_ = fn.name;

        // 每个函数一份新的作用域栈
        auto saved_scopes = std::move(scopes_);
        scopes_.clear();
        EnterScope();

        LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ctx_, f, "entry");
        LLVMPositionBuilderAtEnd(builder_, entry);
        terminated_ = false;
        const std::vector<TypeInfo>& pinfo = fn_params_[fn.name];
        for (size_t i = 0; i < fn.params.size(); ++i) {
            const TypeInfo& t = pinfo[i];
            LLVMValueRef pv = LLVMGetParam(f, (unsigned)i);
            LLVMValueRef slot = LLVMBuildAlloca(builder_, LLVMTypeOf(pv),
                                                fn.params[i].c_str());
            LLVMBuildStore(builder_, pv, slot);
            if (t.ty == Ty::Struct)
                BindVar(fn.params[i], slot, Ty::Ptr, Ty::Struct, 0, t.name);
            else
                BindVar(fn.params[i], slot, t.ty, t.elem, 0, t.name);
        }
        for (const auto& s : fn.body) EmitStmt(s.get());
        if (!terminated_) {
            const TypeInfo& rt = fn_ret_[fn.name];
            LLVMValueRef zero;
            if (rt.ty == Ty::F64) zero = LLVMConstReal(LlvmTy(Ty::F64), 0.0);
            else if (rt.ty == Ty::Ptr) zero = LLVMConstNull(LlvmTyOf(rt));
            else zero = LLVMConstInt(LlvmTy(rt.ty), 0, 0);
            LLVMBuildRet(builder_, zero);
        }

        LeaveScope();
        scopes_ = std::move(saved_scopes);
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

        // 用到浮点数时，MSVC 的链接器要求存在 _fltused（一般由 CRT 启动对象提供）。
        // 我们不走 CRT 启动，就自己定义它。
        LLVMValueRef flt = LLVMAddGlobal(mod_, i32_, "_fltused");
        LLVMSetInitializer(flt, LLVMConstInt(i32_, 1, 0));
        LLVMSetLinkage(flt, LLVMExternalLinkage);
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

    // ---------------------------------------------------------------- 类型
    LLVMTypeRef LlvmTy(Ty t) const {
        switch (t) {
        case Ty::I32: return LLVMInt32TypeInContext(ctx_);
        case Ty::F64: return LLVMDoubleTypeInContext(ctx_);
        case Ty::Bool: return LLVMInt1TypeInContext(ctx_);
        case Ty::Str: return i8ptr_;
        case Ty::I64:
        default: return i64_;
        }
    }

    struct TypeInfo {
        Ty ty = Ty::I64;
        Ty elem = Ty::I64;   // ptr 的 pointee
        std::string name;    // 结构体名
    };

    LLVMTypeRef LlvmTyOf(const TypeInfo& t) {
        if (t.ty == Ty::Ptr) return PtrTyFor(t.elem, t.name);
        if (t.ty == Ty::Struct) return LLVMPointerType(struct_types_.at(t.name), 0);
        return LlvmTy(t.ty);
    }

    struct VarInfo {
        LLVMValueRef slot = nullptr;
        Ty ty = Ty::I64;
        Ty elem = Ty::I64;      // ty == Ty::Arr 时的元素类型
        long long len = 0;      // ty == Ty::Arr 时的长度
        std::string type_name;  // ty == Ty::Struct 时的结构体名
    };

    // 变量表：作用域栈。REPL 模式走宿主槽位，不用这个。
    std::vector<std::map<std::string, VarInfo>> scopes_;

    void EnterScope() { scopes_.emplace_back(); }
    void LeaveScope() {
        if (!scopes_.empty()) scopes_.pop_back();
    }
    void BindVar(const std::string& name, LLVMValueRef slot, Ty ty, Ty elem = Ty::I64,
                 long long len = 0, const std::string& type_name = "") {
        if (scopes_.empty()) EnterScope();
        scopes_.back()[name] = VarInfo{slot, ty, elem, len, type_name};
    }
    const VarInfo* FindVar(const std::string& name) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            auto found = it->find(name);
            if (found != it->end()) return &found->second;
        }
        return nullptr;
    }
    const VarInfo& RequireVar(const std::string& name, const Expr* at) {
        if (const VarInfo* v = FindVar(name)) return *v;
        g_diag.Fail(at ? at->line : 1, at ? at->col : 1,
                    "undefined variable '" + name + "'");
    }

    // REPL：变量住在外面的 i64 数组里（宿主持有的 std::vector<long long>）
    LLVMValueRef SlotPtr(const std::string& name, bool create, int line) {
        (void)line;
        auto& map = slot_map();
        auto& list = slots();
        auto it = map.find(name);
        int idx;
        if (it == map.end()) {
            if (!create)
                g_diag.Fail(1, 1, "undefined variable '" + name + "'");
            idx = (int)list.size();
            list.push_back(name);
            map[name] = idx;
        } else {
            idx = it->second;
        }
        LLVMValueRef index = LLVMConstInt(i32_, idx, 0);
        return LLVMBuildGEP(builder_, vars_arg_, &index, 1, name.c_str());
    }

    static bool IsComparison(Tok op) {
        return op == Tok::Lt || op == Tok::Le || op == Tok::Gt || op == Tok::Ge ||
               op == Tok::EqEq || op == Tok::NotEq;
    }

    static LLVMIntPredicate IcmpPred(Tok op) {
        switch (op) {
        case Tok::Lt: return LLVMIntSLT;
        case Tok::Le: return LLVMIntSLE;
        case Tok::Gt: return LLVMIntSGT;
        case Tok::Ge: return LLVMIntSGE;
        case Tok::EqEq: return LLVMIntEQ;
        default: return LLVMIntNE;
        }
    }

    static LLVMRealPredicate FcmpPred(Tok op) {
        switch (op) {
        case Tok::Lt: return LLVMRealOLT;
        case Tok::Le: return LLVMRealOLE;
        case Tok::Gt: return LLVMRealOGT;
        case Tok::Ge: return LLVMRealOGE;
        case Tok::EqEq: return LLVMRealOEQ;
        default: return LLVMRealONE;
        }
    }

    // 结构体字段类型（base 是结构体变量名，field 是字段名）
    Ty FieldType(const std::string& base, const std::string& field, const Expr* at) {
        const VarInfo& v = RequireVar(base, at);
        if (v.ty == Ty::Ptr && v.elem == Ty::Struct) {
            auto it = field_types_.find(v.type_name + "." + field);
            if (it == field_types_.end())
                TypeError(at, "struct '" + v.type_name + "' has no field '" + field + "'");
            return it->second;
        }
        if (v.ty != Ty::Struct)
            TypeError(at, "'" + base + "' is not a struct");
        auto it = field_types_.find(v.type_name + "." + field);
        if (it == field_types_.end())
            TypeError(at, "struct '" + v.type_name + "' has no field '" + field + "'");
        return it->second;
    }

    [[noreturn]] void TypeError(const Expr* e, const std::string& msg) {
        g_diag.Fail(e ? e->line : 1, e ? e->col : 1, msg);
    }

    // 表达式的类型（整数字面量默认 i64，会在 EmitExprAs 里按上下文适配）
    Ty TypeOf(const Expr* e) {
        switch (e->kind) {
        case Expr::Num: return Ty::I64;
        case Expr::FloatLit: return Ty::F64;
        case Expr::BoolLit: return Ty::Bool;
        case Expr::StringLit: return Ty::Str;
        case Expr::AddrOf: {
            const Expr* base = e->lhs.get();
            if (base->kind != Expr::Var) TypeError(e, "'&' needs a variable");
            RequireVar(base->name, base);
            return Ty::Ptr;
        }
        case Expr::Deref: {
            const VarInfo& v = RequireVar(e->lhs->name, e->lhs.get());
            if (v.ty != Ty::Ptr) TypeError(e, "'*' needs a pointer");
            return v.elem;
        }
        case Expr::Field: {
            const Expr* base = e->lhs.get();
            if (base->kind == Expr::Index) {
                const Expr* arr_base = base->lhs.get();
                const VarInfo& av = RequireVar(arr_base->name, arr_base);
                if (av.ty != Ty::Arr) TypeError(e, "indexing needs an array");
                if (av.elem != Ty::Struct)
                    TypeError(e, "array elements are not structs");
                auto it = field_types_.find(av.type_name + "." + e->name);
                if (it == field_types_.end())
                    TypeError(e, "struct '" + av.type_name + "' has no field '" +
                                     e->name + "'");
                return it->second;
            }
            if (base->kind != Expr::Var) TypeError(e, "only named structs can be accessed");
            return FieldType(base->name, e->name, e);
        }
        case Expr::Index: {
            const Expr* base = e->lhs.get();
            if (base->kind != Expr::Var) TypeError(e, "only named arrays can be indexed");
            const VarInfo& v = RequireVar(base->name, base);
            if (v.ty != Ty::Arr)
                TypeError(e, "'" + base->name + "' is not an array");
            return v.elem;
        }
        case Expr::Var:
            if (repl_) return Ty::I64;   // REPL 的变量槽位都是 i64
            return RequireVar(e->name, e).ty;
        case Expr::Call: {
            if (e->name == "input") return Ty::Str;
            if (e->name == "to_i64" || e->name == "to_i32")
                return e->name == "to_i64" ? Ty::I64 : Ty::I32;
            if (e->name == "to_f64") return Ty::F64;
            if (e->name == "to_bool") return Ty::Bool;
            if (e->name == "to_str") return Ty::Str;
            if (e->name == "len") return Ty::I64;
            if (e->name == "free") return Ty::I64;   // 语句里丢弃返回值
            if (e->name == "alloc") return Ty::Ptr;  // 真正的类型由上下文给出
            auto it = fn_ret_.find(e->name);
            if (it == fn_ret_.end())
                TypeError(e, "unknown function '" + e->name + "'");
            return it->second.ty;
        }
        case Expr::Unary: {
            Ty t = TypeOf(e->lhs.get());
            if (!TyIsNum(t))
                TypeError(e, "unary '-' needs a number, got " + std::string(TyName(t)));
            return t;
        }
        case Expr::Binary: {
            Ty op_ty = Ty::I64;
            return BinaryType(e, &op_ty);
        }
        }
        return Ty::I64;
    }

    // 二元运算：校验两侧类型，返回结果类型（比较 -> bool）
    Ty BinaryType(const Expr* e, Ty* operand_ty) {
        Ty l = TypeOf(e->lhs.get());
        Ty r = TypeOf(e->rhs.get());
        // 整型字面量跟着另一侧走：`1 + 2.5`、`x: f64 = 1`
        if (e->lhs->kind == Expr::Num && TyIsNum(r)) l = r;
        if (e->rhs->kind == Expr::Num && TyIsNum(l)) r = l;
        if (l != r)
            TypeError(e, std::string("operand types differ: ") + TyName(l) + " vs " +
                             TyName(r) + " (no implicit conversion)");
        *operand_ty = l;
        if (l == Ty::Str) {
            if (IsComparison(e->op)) {
                if (e->op != Tok::EqEq && e->op != Tok::NotEq)
                    TypeError(e, "only == and != can compare strings");
                return Ty::Bool;
            }
            if (e->op == Tok::Plus) return Ty::Str;   // 拼接
            TypeError(e, "strings support +, == and != only");
        }
        if (IsComparison(e->op)) {
            if (l == Ty::Bool && e->op != Tok::EqEq && e->op != Tok::NotEq)
                TypeError(e, "only == and != can compare bools");
            return Ty::Bool;
        }
        if (l == Ty::Bool) TypeError(e, "arithmetic on bool");
        return l;
    }

    // 常量求值：只处理整数/浮点字面量和它们的四则运算，用于按目标类型折叠
    bool EvalConst(const Expr* e, bool as_float, double* out_f, long long* out_i,
                   bool* is_float) {
        switch (e->kind) {
        case Expr::Num:
            *out_i = e->value;
            *out_f = (double)e->value;
            *is_float = false;
            return true;
        case Expr::FloatLit:
            if (!as_float) return false;
            *out_f = e->fval;
            *is_float = true;
            return true;
        case Expr::Unary: {
            if (!EvalConst(e->lhs.get(), as_float, out_f, out_i, is_float)) return false;
            if (*is_float) *out_f = -*out_f;
            else *out_i = -*out_i;
            return true;
        }
        case Expr::Binary: {
            double lf = 0, rf = 0;
            long long li = 0, ri = 0;
            bool lfl = false, rfl = false;
            if (!EvalConst(e->lhs.get(), as_float, &lf, &li, &lfl)) return false;
            if (!EvalConst(e->rhs.get(), as_float, &rf, &ri, &rfl)) return false;
            const bool use_float = lfl || rfl || as_float;
            if (use_float) {
                const double a = lfl ? lf : (double)li;
                const double b = rfl ? rf : (double)ri;
                switch (e->op) {
                case Tok::Plus: *out_f = a + b; break;
                case Tok::Minus: *out_f = a - b; break;
                case Tok::Star: *out_f = a * b; break;
                case Tok::Slash:
                    if (b == 0.0) return false;
                    *out_f = a / b;
                    break;
                default: return false;
                }
                *is_float = true;
                return true;
            }
            switch (e->op) {
            case Tok::Plus: *out_i = li + ri; break;
            case Tok::Minus: *out_i = li - ri; break;
            case Tok::Star: *out_i = li * ri; break;
            case Tok::Slash:
                if (ri == 0) return false;
                *out_i = li / ri;
                break;
            case Tok::Percent:
                if (ri == 0) return false;
                *out_i = li % ri;
                break;
            default: return false;
            }
            *is_float = false;
            return true;
        }
        default:
            return false;
        }
    }

    // 把表达式编译成 want 类型的值（整数字面量按需要变成 i32/f64）
    LLVMValueRef EmitExprAs(const Expr* e, Ty want) {
        if (e->kind == Expr::Num) {
            switch (want) {
            case Ty::F64:
                return LLVMConstReal(LlvmTy(Ty::F64), (double)e->value);
            case Ty::I32:
                return LLVMConstInt(LlvmTy(Ty::I32), (unsigned long long)e->value, 1);
            case Ty::Bool:
                TypeError(e, "expected bool, got an integer literal");
            case Ty::I64:
            default:
                return LLVMConstInt(i64_, (unsigned long long)e->value, 0);
            }
        }
        if (e->kind == Expr::FloatLit) {
            if (want != Ty::F64)
                TypeError(e, std::string("expected ") + TyName(want) + ", got f64");
            return LLVMConstReal(LlvmTy(Ty::F64), e->fval);
        }
        if (e->kind == Expr::StringLit) {
            if (want != Ty::Str)
                TypeError(e, std::string("expected ") + TyName(want) + ", got str");
            return EmitExpr(e);
        }
        if (e->kind == Expr::BoolLit) {
            if (want != Ty::Bool)
                TypeError(e, std::string("expected ") + TyName(want) + ", got bool");
            return LLVMConstInt(LlvmTy(Ty::Bool), e->bval ? 1 : 0, 0);
        }
        const Ty actual = TypeOf(e);
        if (actual != want) {
            if (TyIsNum(want) && TyIsNum(actual)) {
                double f = 0;
                long long i = 0;
                bool is_float = false;
                if (EvalConst(e, want == Ty::F64, &f, &i, &is_float)) {
                    if (want == Ty::F64)
                        return LLVMConstReal(LlvmTy(Ty::F64), is_float ? f : (double)i);
                    return LLVMConstInt(LlvmTy(want),
                                        (unsigned long long)(is_float ? (long long)f : i),
                                        1);
                }
            }
            TypeError(e, std::string("expected ") + TyName(want) + ", got " +
                             TyName(actual));
        }
        return EmitExpr(e);
    }

    LLVMTypeRef PtrTyFor(Ty elem, const std::string& name) {
        if (elem == Ty::Struct) {
            auto it = struct_types_.find(name);
            if (it == struct_types_.end())
                g_diag.Fail(1, 1, "unknown struct '" + name + "'");
            return LLVMPointerType(it->second, 0);
        }
        return LLVMPointerType(LlvmTy(elem), 0);
    }

    // 解引用前的空指针检查
    LLVMValueRef EmitNullCheck(LLVMValueRef ptr, const Expr* at) {
        LLVMBasicBlockRef ok_bb =
            LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "ptr.ok");
        LLVMBasicBlockRef bad_bb =
            LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "ptr.null");
        LLVMValueRef is_null =
            LLVMBuildICmp(builder_, LLVMIntEQ, ptr, LLVMConstNull(LLVMTypeOf(ptr)), "null");
        LLVMBuildCondBr(builder_, is_null, bad_bb, ok_bb);

        LLVMPositionBuilderAtEnd(builder_, bad_bb);
        LLVMBuildCall(builder_, null_fail_, nullptr, 0, "");
        LLVMBuildUnreachable(builder_);

        LLVMPositionBuilderAtEnd(builder_, ok_bb);
        terminated_ = false;
        (void)at;
        return ptr;
    }

    LLVMTypeRef ElemTy(Ty elem, const std::string& name) {
        if (elem == Ty::Struct) {
            auto it = struct_types_.find(name);
            if (it == struct_types_.end())
                g_diag.Fail(1, 1, "unknown struct '" + name + "'");
            return it->second;
        }
        return LlvmTy(elem);
    }

    // 元素字节数（含填充）
    unsigned long long SizeOfElem(Ty elem, const std::string& name) {
        LLVMTypeRef t = (elem == Ty::Struct) ? struct_types_.at(name) : LlvmTy(elem);
        return LLVMABISizeOfType(target_data_, t);
    }

    // alloc(n) 在期望类型 ptr<E> 下的求值
    LLVMValueRef EmitAllocAs(const Expr* call, Ty elem, const std::string& name) {
        if (call->args.size() != 1)
            TypeError(call, "alloc expects one argument");
        LLVMValueRef count = EmitExprAs(call->args[0].get(), Ty::I64);
        LLVMValueRef bytes = LLVMBuildMul(
            builder_, count, LLVMConstInt(i64_, SizeOfElem(elem, name), 0), "bytes");
        LLVMValueRef raw = LLVMBuildCall(builder_, alloc_, &bytes, 1, "mem");
        return LLVMBuildBitCast(builder_, raw, PtrTyFor(elem, name), "ptr");
    }

    // ptr<E> 位置上的表达式：alloc(n) 特判，其余走普通求值
    LLVMValueRef EmitPtrValue(const Expr* e, Ty elem, const std::string& name) {
        if (e->kind == Expr::Call && e->name == "alloc")
            return EmitAllocAs(e, elem, name);
        return EmitExprAs(e, Ty::Ptr);
    }

    // 数组元素的地址（已做边界检查）
    LLVMValueRef EmitElemPtr(const VarInfo& arr, LLVMValueRef index) {
        LLVMValueRef idx = EmitCheckedIndex(index, arr.len);
        LLVMValueRef gep_idx[2] = {LLVMConstInt(i32_, 0, 0), idx};
        return LLVMBuildGEP(builder_, arr.slot, gep_idx, 2, "elem");
    }

    // f64 -> 整数：饱和（超范围钳到极值，NaN 变 0），避免 fptosi 的未定义行为
    LLVMValueRef F64ToIntSat(LLVMValueRef v, bool to_i64) {
        LLVMTypeRef dbl = LlvmTy(Ty::F64);
        LLVMValueRef lo = LLVMConstReal(
            dbl, to_i64 ? -9223372036854775808.0 : -2147483648.0);
        LLVMValueRef hi = LLVMConstReal(
            dbl, to_i64 ? 9223372036854775807.0 : 2147483647.0);
        LLVMValueRef below = LLVMBuildFCmp(builder_, LLVMRealOLT, v, lo, "lo");
        LLVMValueRef above = LLVMBuildFCmp(builder_, LLVMRealOGT, v, hi, "hi");
        LLVMValueRef ord = LLVMBuildFCmp(builder_, LLVMRealORD, v, v, "ord");
        LLVMValueRef clamped = LLVMBuildSelect(builder_, below, lo,
                                               LLVMBuildSelect(builder_, above, hi, v, ""),
                                               "clamp");
        LLVMValueRef as_int = LLVMBuildFPToSI(builder_, clamped, LlvmTy(to_i64 ? Ty::I64 : Ty::I32),
                                              "fptosi");
        return LLVMBuildSelect(builder_, ord, as_int,
                               LLVMConstInt(LlvmTy(to_i64 ? Ty::I64 : Ty::I32), 0, 0), "sat");
    }

    // 结构体字面量 -> 临时对象的指针
    LLVMValueRef EmitStructLitPtr(const Expr* e) {
        auto it = struct_types_.find(e->name);
        if (it == struct_types_.end())
            TypeError(e, "unknown struct '" + e->name + "'");
        LLVMTypeRef sty = it->second;
        LLVMValueRef slot = LLVMBuildAlloca(builder_, sty, "lit");
        LLVMBuildStore(builder_, LLVMConstNull(sty), slot);
        for (size_t i = 0; i < e->names.size(); ++i) {
            const std::string& fname = e->names[i];
            auto fit = struct_fields_[e->name].find(fname);
            if (fit == struct_fields_[e->name].end())
                TypeError(e->args[i].get(),
                          "struct '" + e->name + "' has no field '" + fname + "'");
            auto tit = field_types_.find(e->name + "." + fname);
            const Ty ft = tit->second;
            LLVMValueRef gep_idx[2] = {LLVMConstInt(i32_, 0, 0),
                                       LLVMConstInt(i32_, fit->second, 0)};
            LLVMValueRef ptr = LLVMBuildGEP(builder_, slot, gep_idx, 2, "field");
            LLVMBuildStore(builder_, EmitExprAs(e->args[i].get(), ft), ptr);
        }
        return slot;
    }

    // 数组字面量：逐元素写入给定数组的 alloca
    void EmitArrayLitInto(const Expr* e, LLVMValueRef slot, Ty elem, long long len) {
        if ((long long)e->args.size() != len)
            TypeError(e, "array literal has " + std::to_string(e->args.size()) +
                             " element(s), expected " + std::to_string(len));
        for (size_t i = 0; i < e->args.size(); ++i) {
            LLVMValueRef gep_idx[2] = {LLVMConstInt(i32_, 0, 0),
                                       LLVMConstInt(i64_, (long long)i, 0)};
            LLVMValueRef ptr = LLVMBuildGEP(builder_, slot, gep_idx, 2, "elem");
            LLVMBuildStore(builder_, EmitExprAs(e->args[i].get(), elem), ptr);
        }
    }

    // 越界检查：idx 必须落在 [0, len)，否则调用 mylang_bounds_fail 并退出
    LLVMValueRef EmitCheckedIndex(LLVMValueRef idx, long long len) {
        LLVMBasicBlockRef ok_bb =
            LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "idx.ok");
        LLVMBasicBlockRef bad_bb =
            LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "idx.bad");
        LLVMValueRef neg = LLVMBuildICmp(builder_, LLVMIntSLT, idx,
                                         LLVMConstInt(i64_, 0, 0), "neg");
        LLVMValueRef big = LLVMBuildICmp(builder_, LLVMIntSGE, idx,
                                         LLVMConstInt(i64_, len, 0), "big");
        LLVMValueRef bad = LLVMBuildOr(builder_, neg, big, "oob");
        LLVMBuildCondBr(builder_, bad, bad_bb, ok_bb);

        LLVMPositionBuilderAtEnd(builder_, bad_bb);
        LLVMValueRef args[2] = {idx, LLVMConstInt(i64_, len, 0)};
        LLVMBuildCall(builder_, bounds_fail_, args, 2, "");
        LLVMBuildUnreachable(builder_);

        LLVMPositionBuilderAtEnd(builder_, ok_bb);
        terminated_ = false;
        return idx;
    }

    void EmitStmt(const Stmt* s) {
        switch (s->kind) {
        case Stmt::Empty:
            break;
        case Stmt::Let: {
            if (s->is_array) {
                if (repl_) TypeError(s->expr.get(), "arrays are not supported in the REPL");
                if (s->len <= 0)
                    TypeError(s->expr.get(), "array length must be positive");
                LLVMTypeRef arr =
                    LLVMArrayType(ElemTy(s->elem, s->type_name), (unsigned)s->len);
                LLVMValueRef slot = LLVMBuildAlloca(builder_, arr, s->name.c_str());
                LLVMBuildStore(builder_, LLVMConstNull(arr), slot);   // 全零
                if (s->expr) {
                    if (s->expr->kind != Expr::ArrayLit)
                        TypeError(s->expr.get(), "expected an array literal");
                    EmitArrayLitInto(s->expr.get(), slot, s->elem, s->len);
                }
                BindVar(s->name, slot, Ty::Arr, s->elem, s->len, s->type_name);
                break;
            }
            if (s->decl == Ty::Ptr) {
                if (repl_) TypeError(s->expr.get(), "pointers are not supported in the REPL");
                LLVMTypeRef ptr_ty = PtrTyFor(s->ptr_elem, s->type_name);
                LLVMValueRef slot = LLVMBuildAlloca(builder_, ptr_ty, s->name.c_str());
                if (s->expr) {
                    LLVMBuildStore(builder_,
                                   EmitPtrValue(s->expr.get(), s->ptr_elem,
                                                s->type_name), slot);
                } else {
                    LLVMBuildStore(builder_, LLVMConstNull(ptr_ty), slot);
                }
                BindVar(s->name, slot, Ty::Ptr, s->ptr_elem, 0, s->type_name);
                break;
            }
            if (s->decl == Ty::Struct) {
                if (repl_) TypeError(s->expr.get(), "structs are not supported in the REPL");
                auto it = struct_types_.find(s->type_name);
                if (it == struct_types_.end())
                    TypeError(s->expr.get(), "unknown struct '" + s->type_name + "'");
                LLVMValueRef slot =
                    LLVMBuildAlloca(builder_, it->second, s->name.c_str());
                LLVMBuildStore(builder_, LLVMConstNull(it->second), slot);
                if (s->expr) {
                    if (s->expr->kind != Expr::StructLit)
                        TypeError(s->expr.get(), "expected a struct literal");
                    if (s->expr->name != s->type_name)
                        TypeError(s->expr.get(),
                                  "expected " + s->type_name + " literal, got " +
                                      s->expr->name);
                    LLVMValueRef src = EmitStructLitPtr(s->expr.get());
                    LLVMBuildStore(builder_, LLVMBuildLoad(builder_, src, "copy"), slot);
                }
                BindVar(s->name, slot, Ty::Struct, Ty::I64, 0, s->type_name);
                break;
            }
            Ty ty = s->annotated ? s->decl : TypeOf(s->expr.get());
            if (repl_ && ty != Ty::I64)
                TypeError(s->expr.get(), "the REPL only supports i64 variables");
            LLVMValueRef val = EmitExprAs(s->expr.get(), ty);
            if (repl_) {
                LLVMBuildStore(builder_, val, SlotPtr(s->name, true, 0));
            } else {
                LLVMValueRef slot = LLVMBuildAlloca(builder_, LlvmTy(ty), s->name.c_str());
                LLVMBuildStore(builder_, val, slot);
                BindVar(s->name, slot, ty);
            }
            break;
        }
        case Stmt::Assign: {
            if (repl_) {
                LLVMBuildStore(builder_, EmitExprAs(s->expr.get(), Ty::I64),
                               SlotPtr(s->name, false, 0));
            } else {
                const VarInfo& v = RequireVar(s->name, s->expr.get());
                if (v.ty == Ty::Ptr) {
                    LLVMBuildStore(builder_,
                                   EmitPtrValue(s->expr.get(), v.elem, v.type_name),
                                   v.slot);
                } else {
                    LLVMBuildStore(builder_, EmitExprAs(s->expr.get(), v.ty), v.slot);
                }
            }
            break;
        }
        case Stmt::DerefAssign: {
            const VarInfo& v = RequireVar(s->name, s->value.get());
            if (v.ty != Ty::Ptr)
                TypeError(s->value.get(), "'*' needs a pointer");
            LLVMValueRef raw = LLVMBuildLoad(builder_, v.slot, "ptr");
            LLVMValueRef ptr = EmitNullCheck(raw, s->value.get());
            LLVMBuildStore(builder_, EmitExprAs(s->value.get(), v.elem), ptr);
            break;
        }
        case Stmt::FieldAssign: {
            if (s->indexed) {
                // a[i].field = value
                const VarInfo& av = RequireVar(s->name, s->value.get());
                if (av.ty != Ty::Arr) TypeError(s->value.get(), "indexing needs an array");
                if (av.elem != Ty::Struct)
                    TypeError(s->value.get(), "array elements are not structs");
                auto tit = field_types_.find(av.type_name + "." + s->type_name);
                if (tit == field_types_.end())
                    TypeError(s->value.get(), "struct '" + av.type_name +
                                                  "' has no field '" + s->type_name + "'");
                LLVMValueRef elem = EmitElemPtr(av, EmitExprAs(s->expr.get(), Ty::I64));
                const int fidx = struct_fields_[av.type_name].at(s->type_name);
                LLVMValueRef gidx[2] = {LLVMConstInt(i32_, 0, 0),
                                        LLVMConstInt(i32_, fidx, 0)};
                LLVMValueRef fptr = LLVMBuildGEP(builder_, elem, gidx, 2, "field");
                LLVMBuildStore(builder_, EmitExprAs(s->value.get(), tit->second), fptr);
                break;
            }
            const VarInfo& v = RequireVar(s->name, s->value.get());
            if (v.ty != Ty::Struct && !(v.ty == Ty::Ptr && v.elem == Ty::Struct))
                TypeError(s->value.get(), "'" + s->name + "' is not a struct");
            const Ty ft = FieldType(s->name, s->type_name, s->value.get());
            const int idx = struct_fields_[v.type_name].at(s->type_name);
            LLVMValueRef gep_idx[2] = {LLVMConstInt(i32_, 0, 0),
                                       LLVMConstInt(i32_, idx, 0)};
            LLVMValueRef base_ptr = v.slot;
            if (v.ty == Ty::Ptr) {
                base_ptr = LLVMBuildLoad(builder_, v.slot, "obj");
                base_ptr = EmitNullCheck(base_ptr, s->value.get());
            }
            LLVMValueRef ptr = LLVMBuildGEP(builder_, base_ptr, gep_idx, 2, "field");
            LLVMBuildStore(builder_, EmitExprAs(s->value.get(), ft), ptr);
            break;
        }
        case Stmt::IndexAssign: {
            const VarInfo& v = RequireVar(s->name, s->expr.get());
            if (v.ty != Ty::Arr)
                TypeError(s->expr.get(), "'" + s->name + "' is not an array");
            LLVMValueRef idx = EmitCheckedIndex(EmitExprAs(s->expr.get(), Ty::I64), v.len);
            LLVMValueRef val = EmitExprAs(s->value.get(), v.elem);
            LLVMValueRef gep_idx[2] = {LLVMConstInt(i32_, 0, 0), idx};
            LLVMValueRef ptr = LLVMBuildGEP(builder_, v.slot, gep_idx, 2, "elem");
            LLVMBuildStore(builder_, val, ptr);
            break;
        }
        case Stmt::Print: {
            const Ty ty = TypeOf(s->expr.get());
            LLVMValueRef val = EmitExpr(s->expr.get());
            // 裸表达式语句：脚本里只求值（printf 这类调用有副作用），REPL 里才回显
            if (s->name == "__expr__" && !repl_) break;

            LLVMValueRef fn = print_i64_;
            if (ty == Ty::I32) {
                fn = print_i32_;
            } else if (ty == Ty::F64) {
                fn = print_f64_;
            } else if (ty == Ty::Bool) {
                val = LLVMBuildZExt(builder_, val, i32_, "");
                fn = print_bool_;
            } else if (ty == Ty::Str) {
                fn = print_str_;
            }
            LLVMValueRef call_args[1] = {val};
            LLVMBuildCall(builder_, fn, call_args, 1, "");
            break;
        }
        case Stmt::Return: {
            const TypeInfo want =
                (fn_ret_.count(cur_fn_name_) ? fn_ret_[cur_fn_name_] : TypeInfo{});
            LLVMBuildRet(builder_, EmitExprAs(s->expr.get(), want.ty));
            terminated_ = true;
            break;
        }
        case Stmt::Break: {
            if (loops_.empty())
                TypeError(nullptr, "'break' outside of a loop");
            LLVMBuildBr(builder_, loops_.back().break_bb);
            terminated_ = true;
            break;
        }
        case Stmt::Continue: {
            if (loops_.empty())
                TypeError(nullptr, "'continue' outside of a loop");
            LLVMBuildBr(builder_, loops_.back().continue_bb);
            terminated_ = true;
            break;
        }
        case Stmt::For: {
            EnterScope();
            if (s->init) EmitStmt(s->init.get());

            LLVMBasicBlockRef cond_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "for.cond");
            LLVMBasicBlockRef body_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "for.body");
            LLVMBasicBlockRef step_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "for.step");
            LLVMBasicBlockRef end_bb =
                LLVMAppendBasicBlockInContext(ctx_, cur_fn_, "for.end");
            LLVMBuildBr(builder_, cond_bb);

            LLVMPositionBuilderAtEnd(builder_, cond_bb);
            terminated_ = false;
            if (s->expr) {
                LLVMValueRef cond = EmitCond(s->expr.get());
                LLVMBuildCondBr(builder_, cond, body_bb, end_bb);
            } else {
                LLVMBuildBr(builder_, body_bb);
            }

            LLVMPositionBuilderAtEnd(builder_, body_bb);
            terminated_ = false;
            loops_.push_back(LoopCtx{end_bb, step_bb});
            EnterScope();
            for (const auto& st : s->body) EmitStmt(st.get());
            LeaveScope();
            loops_.pop_back();
            if (!terminated_) LLVMBuildBr(builder_, step_bb);

            LLVMPositionBuilderAtEnd(builder_, step_bb);
            terminated_ = false;
            if (s->step) EmitStmt(s->step.get());
            if (!terminated_) LLVMBuildBr(builder_, cond_bb);

            LLVMPositionBuilderAtEnd(builder_, end_bb);
            terminated_ = false;
            LeaveScope();
            break;
        }
        case Stmt::Block:
            EnterScope();
            for (const auto& st : s->body) EmitStmt(st.get());
            LeaveScope();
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
            EnterScope();
            for (const auto& st : s->body) EmitStmt(st.get());
            LeaveScope();
            if (!terminated_) LLVMBuildBr(builder_, end_bb);

            LLVMPositionBuilderAtEnd(builder_, else_bb);
            terminated_ = false;
            EnterScope();
            for (const auto& st : s->orelse) EmitStmt(st.get());
            LeaveScope();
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
            loops_.push_back(LoopCtx{end_bb, cond_bb});
            EnterScope();
            for (const auto& st : s->body) EmitStmt(st.get());
            LeaveScope();
            loops_.pop_back();
            if (!terminated_) LLVMBuildBr(builder_, cond_bb);

            LLVMPositionBuilderAtEnd(builder_, end_bb);
            terminated_ = false;
            break;
        }
        }
    }

    // 条件：bool 直接用；数值等价于 != 0
    LLVMValueRef EmitCond(const Expr* e) {
        const Ty t = TypeOf(e);
        LLVMValueRef v = EmitExpr(e);
        if (t == Ty::Bool) return v;
        if (t == Ty::F64)
            return LLVMBuildFCmp(builder_, LLVMRealONE, v,
                                 LLVMConstReal(LlvmTy(Ty::F64), 0.0), "cond");
        if (t == Ty::I32)
            return LLVMBuildICmp(builder_, LLVMIntNE, v,
                                 LLVMConstInt(LlvmTy(Ty::I32), 0, 0), "cond");
        return LLVMBuildICmp(builder_, LLVMIntNE, v, LLVMConstInt(i64_, 0, 0), "cond");
    }

    LLVMValueRef EmitExpr(const Expr* e) {
        switch (e->kind) {
        case Expr::Num: return LLVMConstInt(i64_, (unsigned long long)e->value, 0);
        case Expr::FloatLit: return LLVMConstReal(LlvmTy(Ty::F64), e->fval);
        case Expr::BoolLit: return LLVMConstInt(LlvmTy(Ty::Bool), e->bval ? 1 : 0, 0);
        case Expr::AddrOf: {
            const VarInfo& v = RequireVar(e->lhs->name, e->lhs.get());
            return v.slot;
        }
        case Expr::Deref: {
            const VarInfo& v = RequireVar(e->lhs->name, e->lhs.get());
            LLVMValueRef raw = LLVMBuildLoad(builder_, v.slot, "ptr");
            LLVMValueRef ptr = EmitNullCheck(raw, e);
            return LLVMBuildLoad(builder_, ptr, "deref");
        }
        case Expr::Field: {
            const Expr* base = e->lhs.get();
            if (base->kind == Expr::Index) {
                const Expr* arr_base = base->lhs.get();
                const VarInfo& av = RequireVar(arr_base->name, arr_base);
                LLVMValueRef elem =
                    EmitElemPtr(av, EmitExprAs(base->rhs.get(), Ty::I64));
                const int fidx = struct_fields_[av.type_name].at(e->name);
                LLVMValueRef gidx[2] = {LLVMConstInt(i32_, 0, 0),
                                        LLVMConstInt(i32_, fidx, 0)};
                LLVMValueRef fptr = LLVMBuildGEP(builder_, elem, gidx, 2, "field");
                return LLVMBuildLoad(builder_, fptr, "load");
            }
            const VarInfo& v = RequireVar(base->name, base);
            const int idx = struct_fields_[v.type_name].at(e->name);
            LLVMValueRef gep_idx[2] = {LLVMConstInt(i32_, 0, 0),
                                       LLVMConstInt(i32_, idx, 0)};
            LLVMValueRef base_ptr = v.slot;
            if (v.ty == Ty::Ptr) {
                base_ptr = LLVMBuildLoad(builder_, v.slot, "obj");
                base_ptr = EmitNullCheck(base_ptr, e);
            }
            LLVMValueRef ptr = LLVMBuildGEP(builder_, base_ptr, gep_idx, 2, "field");
            return LLVMBuildLoad(builder_, ptr, "load");
        }
        case Expr::Index: {
            const Expr* base = e->lhs.get();
            const VarInfo& v = RequireVar(base->name, base);
            LLVMValueRef idx = EmitCheckedIndex(EmitExprAs(e->rhs.get(), Ty::I64), v.len);
            LLVMValueRef gep_idx[2] = {LLVMConstInt(i32_, 0, 0), idx};
            LLVMValueRef ptr = LLVMBuildGEP(builder_, v.slot, gep_idx, 2, "elem");
            return LLVMBuildLoad(builder_, ptr, "load");
        }
        case Expr::StringLit: {
            const std::string& s = e->sval;
            LLVMValueRef str = LLVMConstStringInContext(
                ctx_, s.c_str(), (unsigned)s.size() + 1, 1);
            const std::string name = ".str." + std::to_string(str_count_++);
            LLVMValueRef g = LLVMAddGlobal(mod_,
                                           LLVMArrayType(i8_, (unsigned)s.size() + 1),
                                           name.c_str());
            LLVMSetInitializer(g, str);
            LLVMSetGlobalConstant(g, 1);
            LLVMSetLinkage(g, LLVMPrivateLinkage);
            LLVMSetUnnamedAddr(g, 1);
            LLVMValueRef idx[2] = {LLVMConstInt(i32_, 0, 0), LLVMConstInt(i32_, 0, 0)};
            return LLVMBuildGEP(builder_, g, idx, 2, "");
        }
        case Expr::Var: {
            if (repl_) {
                const Ty t = TypeOf(e);
                if (t != Ty::I64)
                    TypeError(e, "the REPL only supports i64 variables");
                return LLVMBuildLoad(builder_, SlotPtr(e->name, false, 0),
                                     e->name.c_str());
            }
            const VarInfo& v = RequireVar(e->name, e);
            return LLVMBuildLoad(builder_, v.slot, e->name.c_str());
        }
        case Expr::Call: {
            if (e->name == "input") {
                if (!e->args.empty()) TypeError(e, "input takes no arguments");
                return LLVMBuildCall(builder_, read_line_, nullptr, 0, "line");
            }
            if (e->name == "to_i64" || e->name == "to_i32" ||
                e->name == "to_f64" || e->name == "to_bool" ||
                e->name == "to_str") {
                if (e->args.size() != 1)
                    TypeError(e, e->name + " expects one argument");
                const Expr* a = e->args[0].get();
                const Ty from = TypeOf(a);
                const bool want_i64 = (e->name == "to_i64");

                if (e->name == "to_str") {
                    if (from == Ty::Str) return EmitExpr(a);
                    LLVMValueRef v = EmitExpr(a);
                    if (from == Ty::F64)
                        return LLVMBuildCall(builder_, to_str_f64_, &v, 1, "s");
                    if (from == Ty::Bool) {
                        LLVMValueRef b = LLVMBuildZExt(builder_, v, i32_, "");
                        return LLVMBuildCall(builder_, to_str_bool_, &b, 1, "s");
                    }
                    if (from == Ty::I32) v = LLVMBuildSExt(builder_, v, i64_, "");
                    return LLVMBuildCall(builder_, to_str_i64_, &v, 1, "s");
                }

                if (e->name == "to_i64" || e->name == "to_i32") {
                    const Ty dst = want_i64 ? Ty::I64 : Ty::I32;
                    if (from == Ty::Str) {
                        if (!want_i64) TypeError(a, "to_i32 does not accept strings");
                        LLVMValueRef s = EmitExpr(a);
                        return LLVMBuildCall(builder_, to_i64_, &s, 1, "n");
                    }
                    if (from == Ty::F64) return F64ToIntSat(EmitExpr(a), want_i64);
                    if (from == Ty::Bool)
                        return LLVMBuildZExt(builder_, EmitExpr(a), LlvmTy(dst), "");
                    LLVMValueRef v = EmitExpr(a);
                    if (from == dst) return v;
                    if (dst == Ty::I64) return LLVMBuildSExt(builder_, v, i64_, "");
                    return LLVMBuildTrunc(builder_, v, LlvmTy(Ty::I32), "");
                }

                if (e->name == "to_f64") {
                    if (from == Ty::F64) return EmitExpr(a);
                    LLVMValueRef v = EmitExpr(a);
                    if (from == Ty::Bool) v = LLVMBuildZExt(builder_, v, i32_, "");
                    if (LLVMTypeOf(v) != LlvmTy(Ty::F64))
                        return LLVMBuildSIToFP(builder_, v, LlvmTy(Ty::F64), "f");
                    return v;
                }

                // to_bool
                if (from == Ty::Bool) return EmitExpr(a);
                LLVMValueRef v = EmitExpr(a);
                if (from == Ty::F64)
                    return LLVMBuildFCmp(builder_, LLVMRealONE, v,
                                         LLVMConstReal(LlvmTy(Ty::F64), 0.0), "b");
                return LLVMBuildICmp(builder_, LLVMIntNE, v,
                                     LLVMConstInt(LLVMTypeOf(v), 0, 0), "b");
            }
            if (e->name == "to_i64") {
                if (e->args.size() != 1) TypeError(e, "to_i64 expects one argument");
                if (TypeOf(e->args[0].get()) != Ty::Str)
                    TypeError(e->args[0].get(), "to_i64 expects a string");
                LLVMValueRef s = EmitExpr(e->args[0].get());
                return LLVMBuildCall(builder_, to_i64_, &s, 1, "n");
            }
            if (e->name == "len") {
                if (e->args.size() != 1) TypeError(e, "len expects one argument");
                if (TypeOf(e->args[0].get()) != Ty::Str)
                    TypeError(e->args[0].get(), "len expects a string");
                LLVMValueRef s = EmitExpr(e->args[0].get());
                return LLVMBuildCall(builder_, str_len_, &s, 1, "len");
            }
            if (e->name == "free") {
                if (e->args.size() != 1) TypeError(e, "free expects one argument");
                const Expr* arg = e->args[0].get();
                if (TypeOf(arg) == Ty::Str)
                    TypeError(arg, "strings are managed by the runtime (arena); "
                                   "free() only accepts alloc() pointers");
                LLVMValueRef p = EmitExpr(e->args[0].get());
                if (LLVMGetTypeKind(LLVMTypeOf(p)) != LLVMPointerTypeKind)
                    TypeError(e->args[0].get(), "free needs a pointer");
                LLVMValueRef raw = LLVMBuildBitCast(builder_, p, i8ptr_, "raw");
                return LLVMBuildCall(builder_, free_, &raw, 1, "");
            }
            auto it = fn_values_.find(e->name);
            if (it == fn_values_.end())
                TypeError(e, "unknown function '" + e->name + "'");
            const std::vector<TypeInfo>& params = fn_params_[e->name];
            const bool variadic = fn_variadic_[e->name];
            if (variadic ? e->args.size() < params.size()
                         : e->args.size() != params.size())
                TypeError(e, "'" + e->name + "' expects " +
                                 (variadic ? "at least " : "") +
                                 std::to_string(params.size()) + " argument(s), got " +
                                 std::to_string(e->args.size()));
            std::vector<LLVMValueRef> args;
            args.reserve(e->args.size());
            for (size_t i = 0; i < e->args.size(); ++i) {
                if (i >= params.size()) {
                    args.push_back(EmitExpr(e->args[i].get()));  // 变参部分原样传
                    continue;
                }
                const TypeInfo& pt = params[i];
                if (pt.ty == Ty::Struct) {
                    // 结构体按引用传：变量传地址，字面量传临时对象的地址
                    const Expr* a = e->args[i].get();
                    if (a->kind == Expr::StructLit) {
                        if (a->name != pt.name)
                            TypeError(a, "expected " + pt.name + " literal, got " +
                                             a->name);
                        args.push_back(EmitStructLitPtr(a));
                        continue;
                    }
                    if (a->kind != Expr::Var)
                        TypeError(a, "struct arguments must be variables or literals");
                    const VarInfo& v = RequireVar(a->name, a);
                    if (v.ty == Ty::Struct) {
                        args.push_back(v.slot);
                    } else if (v.ty == Ty::Ptr && v.elem == Ty::Struct) {
                        args.push_back(LLVMBuildLoad(builder_, v.slot, "ptr"));
                    } else {
                        TypeError(a, "'" + a->name + "' is not a struct");
                    }
                    continue;
                }
                if (pt.ty == Ty::Ptr)
                    args.push_back(EmitPtrValue(e->args[i].get(), pt.elem, pt.name));
                else
                    args.push_back(EmitExprAs(e->args[i].get(), pt.ty));
            }
            return LLVMBuildCall(builder_, it->second, args.data(), (unsigned)args.size(),
                                 e->name.c_str());
        }
        case Expr::Unary: {
            const Ty t = TypeOf(e);
            LLVMValueRef v = EmitExprAs(e->lhs.get(), t);
            if (t == Ty::F64) return LLVMBuildFNeg(builder_, v, "neg");
            return LLVMBuildNeg(builder_, v, "neg");
        }
        case Expr::Binary: {
            Ty op_ty = Ty::I64;
            const Ty res = BinaryType(e, &op_ty);
            LLVMValueRef l = EmitExprAs(e->lhs.get(), op_ty);
            LLVMValueRef r = EmitExprAs(e->rhs.get(), op_ty);
            if (op_ty == Ty::Str) {
                LLVMValueRef str_args[2] = {l, r};
                if (e->op == Tok::Plus)
                    return LLVMBuildCall(builder_, str_concat_, str_args, 2, "concat");
                LLVMValueRef eq = LLVMBuildCall(builder_, str_eq_, str_args, 2, "streq");
                LLVMValueRef as_bool =
                    LLVMBuildICmp(builder_, LLVMIntNE, eq, LLVMConstInt(i32_, 0, 0), "cmp");
                if (e->op == Tok::EqEq) return as_bool;
                return LLVMBuildXor(builder_, as_bool, LLVMConstInt(
                    LLVMInt1TypeInContext(ctx_), 1, 0), "not");
            }
            if (res == Ty::Bool) {
                if (op_ty == Ty::F64)
                    return LLVMBuildFCmp(builder_, FcmpPred(e->op), l, r, "cmp");
                return LLVMBuildICmp(builder_, IcmpPred(e->op), l, r, "cmp");
            }
            if (op_ty == Ty::F64) {
                switch (e->op) {
                case Tok::Plus: return LLVMBuildFAdd(builder_, l, r, "add");
                case Tok::Minus: return LLVMBuildFSub(builder_, l, r, "sub");
                case Tok::Star: return LLVMBuildFMul(builder_, l, r, "mul");
                case Tok::Slash: return LLVMBuildFDiv(builder_, l, r, "div");
                case Tok::Percent: return LLVMBuildFRem(builder_, l, r, "rem");
                default: break;
                }
            } else {
                switch (e->op) {
                case Tok::Plus: return LLVMBuildAdd(builder_, l, r, "add");
                case Tok::Minus: return LLVMBuildSub(builder_, l, r, "sub");
                case Tok::Star: return LLVMBuildMul(builder_, l, r, "mul");
                case Tok::Slash:
                case Tok::Percent: {
                    // 除零检查：走到运行时，打印 "division by zero" 并退出
                    LLVMBasicBlockRef ok_bb = LLVMAppendBasicBlockInContext(
                        ctx_, cur_fn_, "div.ok");
                    LLVMBasicBlockRef bad_bb = LLVMAppendBasicBlockInContext(
                        ctx_, cur_fn_, "div.bad");
                    LLVMValueRef is_zero = LLVMBuildICmp(
                        builder_, LLVMIntEQ, r, LLVMConstInt(LlvmTy(op_ty), 0, 0), "dz");
                    LLVMBuildCondBr(builder_, is_zero, bad_bb, ok_bb);

                    LLVMPositionBuilderAtEnd(builder_, bad_bb);
                    LLVMBuildCall(builder_, div_fail_, nullptr, 0, "");
                    LLVMBuildUnreachable(builder_);

                    LLVMPositionBuilderAtEnd(builder_, ok_bb);
                    terminated_ = false;
                    if (e->op == Tok::Slash)
                        return LLVMBuildSDiv(builder_, l, r, "div");
                    return LLVMBuildSRem(builder_, l, r, "rem");
                }
                default: break;
                }
            }
            TypeError(e, "unsupported operator for this type");
        }
        }
        return LLVMConstInt(i64_, 0, 0);
    }

    LLVMContextRef ctx_ = nullptr;
    LLVMModuleRef mod_ = nullptr;
    LLVMBuilderRef builder_ = nullptr;
    LLVMTypeRef i64_ = nullptr, i32_ = nullptr, i8_ = nullptr, i8ptr_ = nullptr;
    LLVMValueRef print_i64_ = nullptr, print_i32_ = nullptr, print_f64_ = nullptr;
    LLVMValueRef print_bool_ = nullptr, print_str_ = nullptr;
    LLVMValueRef div_fail_ = nullptr;
    LLVMValueRef bounds_fail_ = nullptr;
    LLVMValueRef panic_ = nullptr;
    LLVMValueRef null_fail_ = nullptr;
    LLVMValueRef alloc_ = nullptr;
    LLVMValueRef read_line_ = nullptr;
    LLVMValueRef to_i64_ = nullptr;
    LLVMValueRef to_str_i64_ = nullptr;
    LLVMValueRef to_str_f64_ = nullptr;
    LLVMValueRef to_str_bool_ = nullptr;
    LLVMValueRef str_len_ = nullptr;
    LLVMValueRef str_eq_ = nullptr;
    LLVMValueRef str_concat_ = nullptr;
    LLVMValueRef free_ = nullptr;
    LLVMTargetDataRef target_data_ = nullptr;
    std::map<std::string, bool> fn_variadic_;
    std::map<std::string, std::vector<TypeInfo>> fn_params_;
    std::map<std::string, TypeInfo> fn_ret_;
    std::map<std::string, LLVMTypeRef> struct_types_;
    std::map<std::string, std::map<std::string, int>> struct_fields_;
    std::map<std::string, Ty> field_types_;
    std::string cur_fn_name_;
    int str_count_ = 0;
    LLVMValueRef host_print_ = nullptr;   // REPL: 宿主导出的打印函数
    std::map<std::string, LLVMValueRef> fn_values_;   // 函数名 → LLVM 函数
    bool terminated_ = false;   // 当前基本块是否已有终结指令（return）
    struct LoopCtx {
        LLVMBasicBlockRef break_bb = nullptr;
        LLVMBasicBlockRef continue_bb = nullptr;
    };
    std::vector<LoopCtx> loops_;
    LLVMValueRef cur_fn_ = nullptr;
};
