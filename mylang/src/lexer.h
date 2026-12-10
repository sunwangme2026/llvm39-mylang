// mylang - a tiny language that compiles straight to a Windows exe.
// Lexer: text -> tokens.

#pragma once

#include "diag.h"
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
                out.push_back({Tok::End, 0, 0.0, "", line_, col_});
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
            if (c == '"') {
                out.push_back(StringLiteral());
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
                col_ = 1;
            } else if (isspace((unsigned char)c)) {
                ++at_;
                ++col_;
            } else if (c == '/' && at_ + 1 < src_.size() && src_[at_ + 1] == '/') {
                while (at_ < src_.size() && src_[at_] != '\n') ++at_;
            } else {
                return;
            }
        }
    }

    Token StringLiteral() {
        Token t;
        t.kind = Tok::Str;
        t.line = line_;
        t.col = col_;
        ++at_;  // 开头的引号
        ++col_;
        std::string text;
        while (at_ < src_.size() && src_[at_] != '"') {
            char c = src_[at_++];
            ++col_;
            if (c == '\\' && at_ < src_.size()) {
                const char esc = src_[at_++];
                ++col_;
                switch (esc) {
                case 'n': text += '\n'; break;
                case 't': text += '\t'; break;
                case 'r': text += '\r'; break;
                case '0': text += '\0'; break;
                case '\\': text += '\\'; break;
                case '"': text += '"'; break;
                default: text += esc; break;
                }
                continue;
            }
            if (c == '\n') {
                ++line_;
                col_ = 1;
            }
            text += c;
        }
        if (at_ >= src_.size()) Fail("unterminated string literal");
        ++at_;  // 结尾的引号
        ++col_;
        t.text = text;
        return t;
    }

    Token Number() {
        Token t;
        t.kind = Tok::Num;
        t.line = line_;
        t.col = col_;
        const size_t start = at_;
        while (at_ < src_.size() && isdigit((unsigned char)src_[at_])) ++at_;
        if (at_ + 1 < src_.size() && src_[at_] == '.' &&
            isdigit((unsigned char)src_[at_ + 1])) {
            ++at_;
            while (at_ < src_.size() && isdigit((unsigned char)src_[at_])) ++at_;
            t.kind = Tok::Float;
            t.fval = std::strtod(src_.substr(start, at_ - start).c_str(), nullptr);
            col_ += (int)(at_ - start);
            return t;
        }
        t.value = std::strtoll(src_.substr(start, at_ - start).c_str(), nullptr, 10);
        col_ += (int)(at_ - start);
        return t;
    }

    Token Identifier() {
        Token t;
        t.line = line_;
        t.col = col_;
        const size_t start = at_;
        while (at_ < src_.size() &&
               (isalnum((unsigned char)src_[at_]) || src_[at_] == '_'))
            ++at_;
        t.text = src_.substr(start, at_ - start);
        col_ += (int)(at_ - start);
        if (t.text == "let") t.kind = Tok::KwLet;
        else if (t.text == "print") t.kind = Tok::KwPrint;
        else if (t.text == "if") t.kind = Tok::KwIf;
        else if (t.text == "else") t.kind = Tok::KwElse;
        else if (t.text == "while") t.kind = Tok::KwWhile;
        else if (t.text == "fn") t.kind = Tok::KwFn;
        else if (t.text == "return") t.kind = Tok::KwReturn;
        else if (t.text == "true") t.kind = Tok::KwTrue;
        else if (t.text == "false") t.kind = Tok::KwFalse;
        else if (t.text == "extern") t.kind = Tok::KwExtern;
        else if (t.text == "struct") t.kind = Tok::KwStruct;
        else if (t.text == "for") t.kind = Tok::KwFor;
        else if (t.text == "break") t.kind = Tok::KwBreak;
        else if (t.text == "continue") t.kind = Tok::KwContinue;
        else t.kind = Tok::Ident;
        return t;
    }

    Token Punct() {
        Token t;
        t.line = line_;
        t.col = col_;
        const char c = src_[at_++];
        ++col_;
        switch (c) {
        case '(': t.kind = Tok::LParen; break;
        case ')': t.kind = Tok::RParen; break;
        case '{': t.kind = Tok::LBrace; break;
        case '}': t.kind = Tok::RBrace; break;
        case ';': t.kind = Tok::Semi; break;
        case ',': t.kind = Tok::Comma; break;
        case ':': t.kind = Tok::Colon; break;
        case '[': t.kind = Tok::LBracket; break;
        case ']': t.kind = Tok::RBracket; break;
        case '.': t.kind = Tok::Dot; break;
        case '+': t.kind = Tok::Plus; break;
        case '-':
            if (Peek('>')) {
                ++at_;
                ++col_;
                t.kind = Tok::Arrow;
            } else {
                t.kind = Tok::Minus;
            }
            break;
        case '*': t.kind = Tok::Star; break;
        case '&': t.kind = Tok::Amp; break;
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

    [[noreturn]] void Fail(const std::string& msg) const {
        g_diag.Fail(line_, col_, msg);
    }

    std::string src_;
    size_t at_ = 0;
    int line_ = 1;
    int col_ = 1;
};
