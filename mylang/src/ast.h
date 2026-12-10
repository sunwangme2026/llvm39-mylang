// mylang - a tiny language that compiles straight to a Windows exe.
// AST nodes.

#pragma once

#include "token.h"
#include <memory>
#include <string>
#include <vector>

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
