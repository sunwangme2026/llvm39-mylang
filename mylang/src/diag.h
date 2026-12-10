// mylang - diagnostics: file:line:col, the source line, and a caret.
#pragma once

#include <cstdio>
#include <string>
#include <vector>

struct Diagnostic {
    std::string file = "<input>";
    std::vector<std::string> lines;

    void SetSource(const std::string& name, const std::string& text) {
        file = name;
        lines.clear();
        std::string cur;
        for (char c : text) {
            if (c == '\n') {
                lines.push_back(cur);
                cur.clear();
            } else if (c != '\r') {
                cur += c;
            }
        }
        lines.push_back(cur);
    }

    [[noreturn]] void Fail(int line, int col, const std::string& message) const {
        std::fprintf(stderr, "%s:%d:%d: error: %s\n", file.c_str(), line, col,
                     message.c_str());
        if (line >= 1 && line <= (int)lines.size()) {
            const std::string& src = lines[(size_t)line - 1];
            std::fprintf(stderr, "  %s\n", src.c_str());
            std::string caret;
            for (int i = 1; i < col && i <= (int)src.size() + 1; ++i)
                caret += (src[(size_t)i - 1] == '\t') ? '\t' : ' ';
            caret += '^';
            std::fprintf(stderr, "  %s\n", caret.c_str());
        }
        std::exit(1);
    }
};

inline Diagnostic g_diag;
