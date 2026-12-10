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
            if (Cur().kind == Tok::KwStruct) {
                structs_.push_back(ParseStruct());
                continue;
            }
            if (Cur().kind == Tok::KwExtern) {
                ++at_;
                FnDecl fn = ParseFn();
                fn.is_extern = true;
                functions_.push_back(std::move(fn));
                continue;
            }
            if (Cur().kind == Tok::KwFn) {
                functions_.push_back(ParseFn());
                continue;
            }
            out.push_back(ParseStmt());
        }
        return out;
    }

    const std::vector<FnDecl>& functions() const { return functions_; }
    const std::vector<StructDecl>& structs() const { return structs_; }

    StructDecl ParseStruct() {
        Expect(Tok::KwStruct, "'struct'");
        StructDecl sd;
        sd.name = Expect(Tok::Ident, "a struct name").text;
        Expect(Tok::LBrace, "'{'");
        while (Cur().kind != Tok::RBrace) {
            FieldDecl f;
            f.name = Expect(Tok::Ident, "a field name").text;
            Expect(Tok::Colon, "':'");
            f.ty = ParseTypeName();
            FieldDecl* unused = &f;
            (void)unused;
            sd.fields.push_back(f);
            if (!Accept(Tok::Comma)) Accept(Tok::Semi);
        }
        Expect(Tok::RBrace, "'}'");
        Accept(Tok::Semi);
        return sd;
    }

    FnDecl ParseFn() {
        Expect(Tok::KwFn, "'fn'");
        FnDecl fn;
        fn.name = Expect(Tok::Ident, "a function name").text;
        Expect(Tok::LParen, "'('");
        if (Cur().kind != Tok::RParen) {
            for (;;) {
                if (Cur().kind == Tok::Dot && PeekAt(1).kind == Tok::Dot &&
                    PeekAt(2).kind == Tok::Dot) {
                    at_ += 3;
                    fn.variadic = true;
                    break;
                }
                fn.params.push_back(Expect(Tok::Ident, "a parameter name").text);
                bool has = false;
                bool is_array = false;
                Ty elem = Ty::I64;
                long long len = 0;
                Ty ptr_elem = Ty::I64;
                std::string type_name;
                fn.param_types.push_back(ParseOptionalType(&has, &is_array, &elem, &len,
                                                           &type_name, &ptr_elem));
                fn.param_elems.push_back(ptr_elem);
                fn.param_names.push_back(type_name);
                if (!Accept(Tok::Comma)) break;
            }
        } else {
            fn.param_types.clear();
        }
        Expect(Tok::RParen, "')'");
        if (Accept(Tok::Arrow)) {
            fn.ret = ParseTypeName(&fn.ret_name, &fn.ret_elem);
        }
        if (Accept(Tok::Semi)) return fn;   // 只有声明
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
        // for (init; cond; step) 的 step 后面直接是 ')'
        if (in_for_header_ && Cur().kind == Tok::RParen) return;
        g_diag.Fail(Cur().line, Cur().col, "expected ';'");
    }

    StmtPtr ParseStmt() {
        switch (Cur().kind) {
        case Tok::KwLet: return ParseLet();
        case Tok::KwPrint: return ParsePrint();
        case Tok::KwIf: return ParseIf();
        case Tok::KwWhile: return ParseWhile();
        case Tok::KwFor: return ParseFor();
        case Tok::KwBreak: {
            Expect(Tok::KwBreak, "'break'");
            Semi();
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Break;
            return s;
        }
        case Tok::KwContinue: {
            Expect(Tok::KwContinue, "'continue'");
            Semi();
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Continue;
            return s;
        }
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
    // 结构体名也算类型：返回 Ty::Struct，并把名字写进 *name
    Ty ParseTypeName(std::string* name = nullptr, Ty* ptr_elem = nullptr) {
        const Token& t = Expect(Tok::Ident, "a type name");
        if (name) name->clear();
        if (t.text == "ptr") {
            // ptr<T>：T 可以是标量或结构体名
            Expect(Tok::Lt, "'<'");
            std::string inner;
            const Ty elem = ParseTypeName(&inner);
            Expect(Tok::Gt, "'>'");
            if (ptr_elem) *ptr_elem = elem;
            if (elem == Ty::Struct) {
                if (name) *name = inner;
            }
            return Ty::Ptr;
        }
        if (FindStruct(t.text)) {
            if (name) *name = t.text;
            return Ty::Struct;
        }
        if (t.text == "i64") return Ty::I64;
        if (t.text == "i32") return Ty::I32;
        if (t.text == "f64") return Ty::F64;
        if (t.text == "bool") return Ty::Bool;
        if (t.text == "str") return Ty::Str;
        g_diag.Fail(t.line, t.col, "unknown type '" + t.text + "'");
    }

    // 可选 `: T`
    Ty ParseOptionalType(bool* has, bool* is_array = nullptr, Ty* elem = nullptr,
                         long long* len = nullptr, std::string* type_name = nullptr,
                         Ty* ptr_elem = nullptr) {
        if (is_array) *is_array = false;
        if (Accept(Tok::Colon)) {
            *has = true;
            if (Accept(Tok::LBracket)) {
                if (Cur().kind != Tok::Num)
                    g_diag.Fail(Cur().line, Cur().col, "expected an array length");
                const long long n = toks_[at_++].value;
                Expect(Tok::RBracket, "']'");
                const Ty e = ParseTypeName(type_name, ptr_elem);
                if (is_array) *is_array = true;
                if (elem) *elem = e;
                if (len) *len = n;
                return Ty::Arr;
            }
            return ParseTypeName(type_name, ptr_elem);
        }
        *has = false;
        return Ty::I64;
    }

    StmtPtr ParseLet() {
        Expect(Tok::KwLet, "'let'");
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Let;
        s->name = Expect(Tok::Ident, "a variable name").text;
        s->decl = ParseOptionalType(&s->annotated, &s->is_array, &s->elem, &s->len,
                                    &s->type_name, &s->ptr_elem);
        if ((s->is_array || s->decl == Ty::Struct || s->decl == Ty::Ptr) &&
            Accept(Tok::Semi)) {
            s->expr = nullptr;   // `let a: [N]T;` / `let p: Point;` 全零
            return s;
        }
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

    StmtPtr ParseFor() {
        Expect(Tok::KwFor, "'for'");
        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::For;
        Expect(Tok::LParen, "'('");
        if (Accept(Tok::Semi)) {
            s->init = nullptr;
        } else {
            s->init = ParseStmt();   // let / 赋值，自带分号
        }
        if (Cur().kind != Tok::Semi) s->expr = ParseExpr();
        Expect(Tok::Semi, "';'");
        if (Cur().kind == Tok::RParen) {
            s->step = nullptr;
        } else {
            in_for_header_ = true;
            s->step = ParseStmt();   // 步进语句：后面是 ')'，不写分号
            in_for_header_ = false;
        }
        Expect(Tok::RParen, "')'");
        auto body = ParseStmt();
        if (body->kind == Stmt::Block) {
            s->body = std::move(body->body);
        } else {
            s->body.push_back(std::move(body));
        }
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
        // *p = 表达式
        if (Cur().kind == Tok::Star && PeekAt(1).kind == Tok::Ident &&
            PeekAt(2).kind == Tok::Assign) {
            ++at_;                    // '*'
            const std::string base = toks_[at_++].text;
            ++at_;                    // '='
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::DerefAssign;
            s->name = base;
            s->value = ParseExpr();
            Semi();
            return s;
        }
        // a[i].field = 表达式
        if (Cur().kind == Tok::Ident && PeekAt(1).kind == Tok::LBracket) {
            const size_t save = at_;
            const std::string base = toks_[at_++].text;
            ++at_;                    // '['
            ExprPtr index = ParseExpr();
            if (Accept(Tok::RBracket) && Cur().kind == Tok::Dot &&
                PeekAt(1).kind == Tok::Ident && PeekAt(2).kind == Tok::Assign) {
                ++at_;                // '.'
                const std::string field = toks_[at_++].text;
                ++at_;                // '='
                auto s = std::make_unique<Stmt>();
                s->kind = Stmt::FieldAssign;
                s->name = base;
                s->type_name = field;
                s->expr = std::move(index);
                s->indexed = true;
                s->value = ParseExpr();
                Semi();
                return s;
            }
            at_ = save;
        }
        // p.x = 表达式
        if (Cur().kind == Tok::Ident && PeekAt(1).kind == Tok::Dot) {
            const size_t save = at_;
            const std::string base = toks_[at_++].text;
            ++at_;                       // '.'
            const std::string field = toks_[at_].text;
            if (Cur().kind == Tok::Ident && PeekAt(1).kind == Tok::Assign) {
                ++at_;                   // 字段名
                ++at_;                   // '='
                auto s = std::make_unique<Stmt>();
                s->kind = Stmt::FieldAssign;
                s->name = base;
                s->type_name = field;
                s->value = ParseExpr();
                Semi();
                return s;
            }
            at_ = save;
        }
        // a[i] = 表达式
        if (Cur().kind == Tok::Ident && PeekAt(1).kind == Tok::LBracket) {
            // 先试着当「下标赋值」解析；不是就退回普通表达式
            const size_t save = at_;
            const std::string name = toks_[at_++].text;
            ++at_;                       // '['
            ExprPtr index = ParseExpr();
            if (Accept(Tok::RBracket) && Accept(Tok::Assign)) {
                auto s = std::make_unique<Stmt>();
                s->kind = Stmt::IndexAssign;
                s->name = name;
                s->expr = std::move(index);
                s->value = ParseExpr();
                Semi();
                return s;
            }
            at_ = save;
        }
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
        if (Cur().kind == Tok::Amp) {
            const Token op = toks_[at_++];
            auto e = std::make_unique<Expr>();
            e->kind = Expr::AddrOf;
            e->line = op.line;
            e->col = op.col;
            e->lhs = ParseUnary();
            return e;
        }
        if (Cur().kind == Tok::Star) {
            const Token op = toks_[at_++];
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Deref;
            e->line = op.line;
            e->col = op.col;
            e->lhs = ParseUnary();
            return e;
        }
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
        if (Cur().kind == Tok::Str) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::StringLit;
            e->line = Cur().line;
            e->col = Cur().col;
            e->sval = Cur().text;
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
            e->kind = Expr::Var;
            // 结构体字面量：Point { x: 1, y: 2 }
            if (FindStruct(e->name) && Cur().kind == Tok::LBrace) {
                ++at_;   // '{'
                auto lit = std::make_unique<Expr>();
                lit->kind = Expr::StructLit;
                lit->line = e->line;
                lit->col = e->col;
                lit->name = e->name;
                while (Cur().kind != Tok::RBrace) {
                    lit->names.push_back(Expect(Tok::Ident, "a field name").text);
                    Expect(Tok::Colon, "':'");
                    lit->args.push_back(ParseExpr());
                    if (!Accept(Tok::Comma)) break;
                }
                Expect(Tok::RBrace, "'}'");
                return lit;
            }
            while (Cur().kind == Tok::LBracket) {      // 下标 a[i]
                const Token bracket = toks_[at_++];
                auto idx = std::make_unique<Expr>();
                idx->kind = Expr::Index;
                idx->line = bracket.line;
                idx->col = bracket.col;
                idx->lhs = std::move(e);
                idx->rhs = ParseExpr();
                Expect(Tok::RBracket, "']'");
                e = std::move(idx);
            }
            while (Cur().kind == Tok::Dot) {          // 字段访问 p.x
                const Token dot = toks_[at_++];
                auto fld = std::make_unique<Expr>();
                fld->kind = Expr::Field;
                fld->line = dot.line;
                fld->col = dot.col;
                fld->name = Expect(Tok::Ident, "a field name").text;
                fld->lhs = std::move(e);
                e = std::move(fld);
            }
            if (e->kind == Expr::Index || e->kind == Expr::Field) return e;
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
        if (Cur().kind == Tok::LBracket) {
            const Token bracket = toks_[at_++];
            auto lit = std::make_unique<Expr>();
            lit->kind = Expr::ArrayLit;
            lit->line = bracket.line;
            lit->col = bracket.col;
            while (Cur().kind != Tok::RBracket) {
                lit->args.push_back(ParseExpr());
                if (!Accept(Tok::Comma)) break;
            }
            Expect(Tok::RBracket, "']'");
            return lit;
        }
        g_diag.Fail(Cur().line, Cur().col, "expected an expression");
    }

    std::vector<Token> toks_;
    size_t at_ = 0;
    bool lenient_ = false;
    bool in_for_header_ = false;
    std::vector<FnDecl> functions_;
    std::vector<StructDecl> structs_;

    const StructDecl* FindStruct(const std::string& name) const {
        for (const StructDecl& s : structs_)
            if (s.name == name) return &s;
        return nullptr;
    }
};
