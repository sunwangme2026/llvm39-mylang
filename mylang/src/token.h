// mylang - a tiny language that compiles straight to a Windows exe.
// Tokens produced by the lexer.

#pragma once

#include <string>

enum class Tok {
    End,
    Num,
    Float,
    Ident,
    KwLet,
    KwPrint,
    KwIf,
    KwElse,
    KwWhile,
    KwFn,
    KwReturn,
    KwTrue,
    KwFalse,
    Comma,
    Colon,
    Arrow,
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
    double fval = 0;
    std::string text;
    int line = 1;
    int col = 1;
};
