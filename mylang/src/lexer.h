// mylang - a tiny language that compiles straight to a Windows exe.
// Lexer: text -> tokens.

#pragma once

#include "token.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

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
