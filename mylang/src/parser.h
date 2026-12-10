// mylang - a tiny language that compiles straight to a Windows exe.
// Recursive-descent parser.

#pragma once

#include "ast.h"
#include "diag.h"
#include "token.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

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
                bool has = false;
                fn.param_types.push_back(ParseOptionalType(&has));
                if (!Accept(Tok::Comma)) break;
            }
        } else {
            fn.param_types.clear();
        }
        Expect(Tok::RParen, "')'");
        if (Accept(Tok::Arrow)) fn.ret = ParseTypeName();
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
        if (Cur().kind != k) g_diag.Fail(Cur().line, Cur().col,
                                         std::string("expected ") + what);
        return toks_[at_++];
    }

    // 分号：REPL 里可省（行尾即结束），文件模式仍然必须写
    void Semi() {
        if (Accept(Tok::Semi)) return;
        if (lenient_ && (Cur().kind == Tok::End || Cur().kind == Tok::RBrace ||
                          Cur().kind == Tok::KwElse))
            return;
        g_diag.Fail(Cur().line, Cur().col, "expected ';'");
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

    // 类型名：i64 / i32 / f64 / bool
    Ty ParseTypeName() {
        const Token& t = Expect(Tok::Ident, "a type name (i64, i32, f64, bool)");
        if (t.text == "i64") return Ty::I64;
        if (t.text == "i32") return Ty::I32;
        if (t.text == "f64") return Ty::F64;
        if (t.text == "bool") return Ty::Bool;
        g_diag.Fail(t.line, t.col, "unknown type '" + t.text + "'");
    }

    // 可选 `: T`
    Ty ParseOptionalType(bool* has) {
        if (Accept(Tok::Colon)) {
            *has = true;
            return ParseTypeName();
        }
        *has = false;
        return Ty::I64;
    }

    StmtPtr ParseLet() {
        Expect(Tok::KwLet, "'let'");
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Let;
        s->name = Expect(Tok::Ident, "a variable name").text;
        s->decl = ParseOptionalType(&s->annotated);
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
            if (Cur().kind == Tok::End)
                g_diag.Fail(Cur().line, Cur().col, "unexpected end of file in block");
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
            const Token op_tok = toks_[at_++];
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Binary;
            e->op = k;
            e->line = op_tok.line;
            e->col = op_tok.col;
            e->lhs = std::move(lhs);
            e->rhs = ParseAddSub();
            lhs = std::move(e);
        }
    }

    ExprPtr ParseAddSub() {
        ExprPtr lhs = ParseMulDiv();
        while (Cur().kind == Tok::Plus || Cur().kind == Tok::Minus) {
            const Token op_tok = toks_[at_++];
            const Tok k = op_tok.kind;
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Binary;
            e->op = k;
            e->line = op_tok.line;
            e->col = op_tok.col;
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
            const Token op_tok = toks_[at_++];
            const Tok k = op_tok.kind;
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Binary;
            e->op = k;
            e->line = op_tok.line;
            e->col = op_tok.col;
            e->lhs = std::move(lhs);
            e->rhs = ParseUnary();
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprPtr ParseUnary() {
        if (Cur().kind == Tok::Minus) {
            const Token op_tok = toks_[at_++];
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Unary;
            e->op = Tok::Minus;
            e->line = op_tok.line;
            e->col = op_tok.col;
            e->lhs = ParseUnary();
            return e;
        }
        return ParsePrimary();
    }

    ExprPtr ParsePrimary() {
        if (Cur().kind == Tok::KwTrue || Cur().kind == Tok::KwFalse) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::BoolLit;
            e->line = Cur().line;
            e->col = Cur().col;
            e->bval = (Cur().kind == Tok::KwTrue);
            ++at_;
            return e;
        }
        if (Cur().kind == Tok::Float) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::FloatLit;
            e->line = Cur().line;
            e->col = Cur().col;
            e->fval = Cur().fval;
            ++at_;
            return e;
        }
        if (Cur().kind == Tok::Num) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Num;
            e->line = Cur().line;
            e->col = Cur().col;
            e->value = toks_[at_++].value;
            return e;
        }
        if (Cur().kind == Tok::Ident) {
            auto e = std::make_unique<Expr>();
            e->line = Cur().line;
            e->col = Cur().col;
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
        g_diag.Fail(Cur().line, Cur().col, "expected an expression");
    }

    std::vector<Token> toks_;
    size_t at_ = 0;
    bool lenient_ = false;
    std::vector<FnDecl> functions_;
};
