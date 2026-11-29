// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "misc/diagnostic.hpp"

#include <cstdio>
#include <cstdlib>

#include <unistd.h>

namespace agn::misc {

std::string extractSourceLine(const std::string& source, size_t line) {
    if (line == 0) return "";
    size_t current = 1;
    size_t pos = 0;
    while (current < line && pos < source.size()) {
        if (source[pos] == '\n') current++;
        pos++;
    }
    if (current != line) return "";
    size_t end = source.find('\n', pos);
    return source.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
}

void CompileError::display() const {
    const char* kindStr = "error";
    switch (kind_) {
        case ErrorKind::Lexer:   kindStr = "lexer error"; break;
        case ErrorKind::Parser:  kindStr = "parser error"; break;
        case ErrorKind::Type:    kindStr = "type error"; break;
        case ErrorKind::Module:  kindStr = "module error"; break;
        case ErrorKind::CodeGen: kindStr = "codegen error"; break;
    }

    bool colored = isatty(STDERR_FILENO) && !std::getenv("NO_COLOR");
    const char* red = colored ? "\x1b[1;31m" : "";
    const char* blue = colored ? "\x1b[1;34m" : "";
    const char* reset = colored ? "\x1b[0m" : "";

    std::fprintf(stderr, "%serror%s: %s\n", red, reset, message_.c_str());
    std::fprintf(stderr, "  %s-->%s %s:%zu:%zu\n", blue, reset, file_.c_str(), line_, column_);

    if (sourceLine_) {
        std::fprintf(stderr, "%s%4zu |%s\n", blue, line_, reset);
        std::fprintf(stderr, "%s     |%s %s\n", blue, reset, sourceLine_->c_str());
        std::string pad;
        for (size_t i = 0; i + 1 < column_ && i < sourceLine_->size(); i++) pad += (*sourceLine_)[i] == '\t' ? '\t' : ' ';
        std::fprintf(stderr, "%s     |%s %s%s^%s %s\n", blue, reset, pad.c_str(), red, reset, kindStr);
    }
    std::fprintf(stderr, "\n");
}

} // namespace agn::misc
