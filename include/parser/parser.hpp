// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "ast/ast.hpp"
#include "lexer/token.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace agn::parser {

class Parser {
public:
    Parser(std::vector<lexer::Token> tokens, std::string file, std::string source);

    ast::Program parse();

private:
    const lexer::Token& current() const;
    const lexer::Token& peek(size_t offset) const;
    void advance();
    void skipNewlines();
    void expect(lexer::TokenKind kind);
    [[noreturn]] void error(const std::string& message) const;
    [[noreturn]] void errorAt(const lexer::Token& token, const std::string& message) const;
    void rejectIncrement() const;
    std::optional<ast::BinaryOp> compoundOperator() const;
    ast::Statement parseSimpleStatement();
    ast::Statement assignment(ast::Expression target, ast::Expression value, const lexer::Token& at) const;
    ast::Expression parsePostfix(ast::Expression expr);

    bool isWord(size_t offset, const char* word) const;
    bool startsConstDecl(size_t offset) const;
    ast::ConstDecl parseConstDecl();
    ast::Function parseFunction();
    ast::StructDecl parseStructDecl();
    ast::EnumDecl parseEnumDecl(std::vector<ast::StructDecl>& dataTypes);
    std::vector<ast::Parameter> parseParamList();
    ast::ParamMode parseParamMode();
    std::vector<ast::Expression> parseArgList();
    std::string parseOptionalReturnType();

    ast::Statement parseStatement();
    ast::Statement parseStatementBody();
    ast::Statement parseVarDecl();
    ast::Statement parseIf();
    ast::Statement parseFor();
    bool startsMatch() const;
    ast::Statement parseMatch();
    ast::Expression parseHeaderExpression();
    ast::Statement parseReturn();
    ast::Statement parseComptime();
    std::vector<ast::Statement> parseBlock();

    ast::Expression parseExpression();
    ast::Expression parseOr();
    ast::Expression parseAnd();
    ast::Expression parseBitOr();
    ast::Expression parseBitXor();
    ast::Expression parseBitAnd();
    ast::Expression parseEquality();
    ast::Expression parseComparison();
    ast::Expression parseShift();
    ast::Expression parseAdditive();
    ast::Expression parseMultiplicative();
    ast::Expression parseCast();
    ast::Expression parseUnary();
    ast::Expression parsePrimary();
    ast::Expression parseIndexOrSlice(ast::Expression object);
    ast::Expression parseTemplateString(const std::string& s);
    std::pair<std::string, std::optional<ast::FormatSpec>> parseFormatSpec(const std::string& exprStr);

    std::optional<std::string> tryParseType();
    std::string parseFunctionTypeString();
    std::string parseGenericArgsString();
    void consumeClosingAngle();
    bool looksLikeGenericArgsHead() const;
    ast::Expression parseStructLiteral(const std::string& name);

    std::vector<lexer::Token> tokens_;
    size_t position_ = 0;
    std::string file_;
    std::string source_;
    bool noStructLiteral_ = false;
};

} // namespace agn::parser
