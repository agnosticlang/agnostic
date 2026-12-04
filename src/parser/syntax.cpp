// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/parser.hpp"
#include "parser/tree.hpp"
#include "lexer/lexer.hpp"
#include "misc/diagnostic.hpp"

#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

extern "C" {
char* ParseTokens(const char* tokens);
char* agnx__2agn_parser_lex(const char* text);
void* agn_rt_alloc(uint64_t size);
void agn_rt_free(void* pointer);
}

namespace agn::parser {

using agn::misc::CompileError;
using agn::misc::ErrorKind;
using lexer::Token;
using lexer::TokenKind;

namespace {

std::string writeTokens(const std::vector<Token>& tokens) {
    std::string out;
    tree::writeInt(out, static_cast<int64_t>(tokens.size()));
    for (auto& token : tokens) {
        tree::writeInt(out, static_cast<int64_t>(token.kind));
        tree::writeInt(out, static_cast<int64_t>(token.line));
        tree::writeInt(out, static_cast<int64_t>(token.column));
        switch (token.kind) {
            case TokenKind::Identifier: case TokenKind::String:
                tree::writeText(out, token.text);
                break;
            case TokenKind::Number: case TokenKind::BoolLiteral:
                tree::writeText(out, std::to_string(token.number));
                break;
            case TokenKind::Float:
                tree::writeText(out, std::to_string(std::bit_cast<uint64_t>(token.numberF)));
                break;
            default:
                tree::writeText(out, "");
        }
    }
    return out;
}

char* runtimeCopy(const std::string& text) {
    auto* copy = static_cast<char*>(agn_rt_alloc(text.size() + 1));
    std::memcpy(copy, text.c_str(), text.size() + 1);
    return copy;
}

} // namespace

ast::Program parse(std::vector<Token> tokens, const std::string& file, const std::string& source) {
    std::string input = writeTokens(tokens);
    char* output = ParseTokens(input.c_str());
    std::string result(output);
    agn_rt_free(output);

    tree::Reader reader(result);
    if (reader.tag() == 'E') {
        size_t line = reader.position();
        size_t column = reader.position();
        CompileError err(ErrorKind::Parser, reader.text(), file, line, column);
        err.withSourceLine(agn::misc::extractSourceLine(source, line));
        throw err;
    }
    return reader.program();
}

} // namespace agn::parser

extern "C" char* agnx__2agn_parser_lex(const char* text) {
    try {
        agn::lexer::Lexer lexer(text, "");
        return agn::parser::runtimeCopy("T" + agn::parser::writeTokens(lexer.tokenize()));
    } catch (const agn::misc::CompileError& problem) {
        std::string out = "E";
        agn::parser::tree::writeText(out, problem.what());
        return agn::parser::runtimeCopy(out);
    }
}
