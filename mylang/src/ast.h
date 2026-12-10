// mylang - a tiny language that compiles straight to a Windows exe.
// AST nodes.

#pragma once

#include "token.h"
#include <memory>
#include <string>
#include <vector>

// 语言里的类型。暂时只有这四个；指针/数组/结构体在后面的批次里加。
enum class Ty { I64, I32, F64, Bool, Str, Arr, Struct, Ptr };

inline const char* TyName(Ty t) {
    switch (t) {
    case Ty::I32: return "i32";
    case Ty::F64: return "f64";
    case Ty::Bool: return "bool";
    case Ty::Str: return "str";
    case Ty::Arr: return "array";
    case Ty::Struct: return "struct";
    case Ty::Ptr: return "ptr";
    case Ty::I64:
    default: return "i64";
    }
}

inline bool TyIsArith(Ty t) { return t == Ty::I64 || t == Ty::I32 || t == Ty::F64; }
inline bool TyIsNum(Ty t) { return TyIsArith(t); }

struct Expr;
struct Stmt;
using ExprPtr = std::unique_ptr<Expr>;
using StmtPtr = std::unique_ptr<Stmt>;

struct Expr {
    enum Kind {
        Num, FloatLit, BoolLit, StringLit, StructLit, ArrayLit, Var, Index, Field,
        AddrOf, Deref, Binary, Unary, Call
    } kind = Num;
    long long value = 0;   // Num
    double fval = 0;       // FloatLit
    bool bval = false;     // BoolLit
    std::string sval;      // StringLit
    std::string name;      // Var / Call 的函数名
    Tok op = Tok::End;     // Binary / Unary
    ExprPtr lhs, rhs;
    std::vector<ExprPtr> args;   // Call / ArrayLit
    std::vector<std::string> names;   // StructLit 的字段名（与 args 一一对应）
    int line = 0;                // 位置，用于诊断
    int col = 0;
};

struct FieldDecl {
    std::string name;
    Ty ty = Ty::I64;
};

struct StructDecl {
    std::string name;
    std::vector<FieldDecl> fields;
};

struct FnDecl {
    std::string name;
    std::vector<std::string> params;
    std::vector<Ty> param_types;
    std::vector<Ty> param_elems;          // ptr<T> / ptr<Struct> 的 pointee
    std::vector<std::string> param_names; // 结构体参数名
    Ty ret = Ty::I64;
    Ty ret_elem = Ty::I64;
    std::string ret_name;
    bool is_extern = false;   // 只有声明，没有函数体
    bool variadic = false;    // extern fn printf(fmt: str, ...)
    std::vector<StmtPtr> body;
};

struct Stmt {
    enum Kind {
        Let, Assign, IndexAssign, FieldAssign, DerefAssign, Print, If, While, For, Block,
        Empty, Return, Break, Continue
    } kind = Empty;
    std::string name;      // Let / Assign
    Ty decl = Ty::I64;     // Let 的声明类型
    bool annotated = false;  // Let 是否写了 `: T`
    bool is_array = false;   // Let 声明的是数组
    std::string type_name;   // Let/FieldAssign 用到的结构体名或字段名
    Ty ptr_elem = Ty::I64;   // Let 声明指针时的 pointee 类型
    std::string ptr_name;    // pointee 是结构体时的结构体名
    Ty elem = Ty::I64;       // 数组元素类型
    long long len = 0;       // 数组长度
    ExprPtr expr;          // Let / Assign / Print / If / While 的条件
    StmtPtr init, step;    // For 的初始化与步进（都可以为空）
    ExprPtr value;         // IndexAssign: a[i] = value
    bool indexed = false;  // FieldAssign: 基是不是数组元素（a[i].x = v）
    std::vector<StmtPtr> body;   // Block
    std::vector<StmtPtr> orelse; // If 的 else 分支
};
