// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/parser.hpp"
#include "lexer/lexer.hpp"
#include "misc/diagnostic.hpp"

#include <cctype>

namespace agn::parser {

using lexer::Token;
using lexer::TokenKind;
using agn::misc::CompileError;
using agn::misc::ErrorKind;

namespace {

std::unique_ptr<ast::Expression> box(ast::Expression e) {
    return std::make_unique<ast::Expression>(std::move(e));
}

std::string trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

} // namespace

Parser::Parser(std::vector<Token> tokens, std::string file, std::string source)
    : tokens_(std::move(tokens)), file_(std::move(file)), source_(std::move(source)) {}

const Token& Parser::current() const { return peek(0); }

const Token& Parser::peek(size_t offset) const {
    static const Token eof{TokenKind::Eof, "", 0};
    size_t idx = position_ + offset;
    return idx < tokens_.size() ? tokens_[idx] : eof;
}

void Parser::advance() { position_++; }

void Parser::skipNewlines() {
    while (current().kind == TokenKind::Newline) advance();
}

void Parser::expect(TokenKind kind) {
    if (current().kind != kind) {
        error(std::string("expected ") + lexer::tokenKindName(kind) +
              ", found " + lexer::tokenKindName(current().kind));
    }
    advance();
}

void Parser::error(const std::string& message) const {
    CompileError err(ErrorKind::Parser, message, file_, current().line, current().column);
    err.withSourceLine(agn::misc::extractSourceLine(source_, current().line));
    throw err;
}

ast::Program Parser::parse() {
    skipNewlines();
    expect(TokenKind::Package);
    if (current().kind != TokenKind::Identifier) error("expected package name");
    std::string package = current().text;
    advance();
    skipNewlines();

    std::vector<ast::Import> imports;
    while (current().kind == TokenKind::Import) {
        advance();
        if (current().kind != TokenKind::String) error("expected import path string");
        imports.push_back(ast::Import{current().text, std::nullopt});
        advance();
        skipNewlines();
    }

    ast::Program program;
    program.package = package;
    program.imports = imports;

    while (current().kind != TokenKind::Eof) {
        skipNewlines();
        if (current().kind == TokenKind::Eof) break;
        if (current().kind == TokenKind::Struct) {
            program.structs.push_back(parseStructDecl());
        } else if (isWord(0, "enum") && peek(1).kind == TokenKind::Identifier) {
            program.enums.push_back(parseEnumDecl());
        } else if (startsConstDecl(0)) {
            program.consts.push_back(parseConstDecl());
            skipNewlines();
        } else if (isWord(0, "pub") && startsConstDecl(1)) {
            advance();
            auto decl = parseConstDecl();
            decl.isExported = true;
            program.consts.push_back(std::move(decl));
            skipNewlines();
        } else {
            program.functions.push_back(parseFunction());
        }
    }

    return program;
}

bool Parser::isWord(size_t offset, const char* word) const {
    return peek(offset).kind == TokenKind::Identifier && peek(offset).text == word;
}

bool Parser::startsConstDecl(size_t offset) const {
    return isWord(offset, "const") && peek(offset + 1).kind == TokenKind::Identifier;
}

ast::ConstDecl Parser::parseConstDecl() {
    advance();
    ast::ConstDecl decl;
    decl.name = current().text;
    decl.line = current().line;
    decl.column = current().column;
    decl.isExported = std::isupper(static_cast<unsigned char>(decl.name[0]));
    advance();
    decl.type = tryParseType().value_or("");
    expect(TokenKind::Assign);
    decl.value = std::make_shared<ast::Expression>(parseExpression());
    return decl;
}

std::optional<std::string> Parser::tryParseType() {
    if (current().kind == TokenKind::LBracket && peek(1).kind == TokenKind::RBracket) {
        advance();
        advance();
        auto element = tryParseType();
        if (!element) error("expected element type after '[]'");
        return "[]" + *element;
    }
    if (current().kind == TokenKind::Star) {
        advance();
        auto pointee = tryParseType();
        if (!pointee) error("expected pointee type after '*'");
        return "*" + *pointee;
    }
    if (current().kind == TokenKind::Func) return parseFunctionTypeString();
    if (current().kind == TokenKind::Identifier) {
        std::string t = current().text;
        advance();
        if (current().kind == TokenKind::Less) t += parseGenericArgsString();
        return t;
    }
    return std::nullopt;
}

std::string Parser::parseGenericArgsString() {
    expect(TokenKind::Less);
    std::string out = "<";
    bool first = true;
    while (current().kind != TokenKind::Greater && current().kind != TokenKind::RShift) {
        if (!first) out += ",";
        first = false;
        auto t = tryParseType();
        if (!t) error("expected type argument");
        out += *t;
        if (current().kind == TokenKind::Comma) advance();
    }
    consumeClosingAngle();
    out += ">";
    return out;
}

bool Parser::looksLikeGenericArgsHead() const {
    if (current().kind != TokenKind::Less) return false;
    size_t offset = 1;
    int depth = 1;
    while (depth > 0) {
        if (offset > 64) return false;
        TokenKind k = peek(offset).kind;
        if (k == TokenKind::Identifier || k == TokenKind::Comma || k == TokenKind::LBracket ||
            k == TokenKind::RBracket) {
            // part of a type-argument name or separator
        } else if (k == TokenKind::Less) {
            depth++;
        } else if (k == TokenKind::Greater) {
            depth--;
        } else if (k == TokenKind::RShift) {
            depth -= 2;
        } else {
            return false;
        }
        offset++;
    }
    if (depth != 0) return false;
    return peek(offset).kind == TokenKind::LeftBrace;
}

void Parser::consumeClosingAngle() {
    if (current().kind == TokenKind::Greater) {
        advance();
        return;
    }
    if (current().kind == TokenKind::RShift) {
        tokens_[position_].kind = TokenKind::Greater;
        return;
    }
    error("expected '>' to close generic type argument list");
}

std::string Parser::parseFunctionTypeString() {
    expect(TokenKind::Func);
    expect(TokenKind::LeftParen);
    std::vector<std::string> params;
    while (current().kind != TokenKind::RightParen) {
        auto t = tryParseType();
        if (!t) error("expected parameter type in function type");
        params.push_back(*t);
        if (current().kind == TokenKind::Comma) advance();
    }
    expect(TokenKind::RightParen);

    std::string ret = "void";
    if (current().kind == TokenKind::Arrow) {
        advance();
        auto t = tryParseType();
        if (!t) error("expected return type after '->'");
        ret = *t;
    } else if (auto t = tryParseType()) {
        ret = *t;
    }

    std::string out = "func(";
    for (size_t i = 0; i < params.size(); i++) {
        if (i) out += ",";
        out += params[i];
    }
    out += ")->" + ret;
    return out;
}

std::vector<ast::Parameter> Parser::parseParamList() {
    std::vector<ast::Parameter> params;
    while (current().kind != TokenKind::RightParen) {
        bool isComptime = false;
        if (current().kind == TokenKind::Comptime) {
            isComptime = true;
            advance();
        }
        if (current().kind != TokenKind::Identifier) error("expected parameter name");
        std::string name = current().text;
        size_t line = current().line;
        size_t column = current().column;
        advance();
        if (current().kind == TokenKind::Colon) advance();
        ast::ParamMode mode = parseParamMode();
        auto type = tryParseType();
        if (!type) error("expected parameter type");
        params.push_back(ast::Parameter{name, *type, isComptime, line, column, mode});
        if (current().kind == TokenKind::Comma) advance();
    }
    return params;
}

ast::ParamMode Parser::parseParamMode() {
    bool isMut = isWord(0, "mut");
    if (!isMut && !isWord(0, "own")) return ast::ParamMode::Read;
    switch (peek(1).kind) {
        case TokenKind::Identifier: case TokenKind::Star: case TokenKind::Func: case TokenKind::LBracket:
            advance();
            return isMut ? ast::ParamMode::Mut : ast::ParamMode::Own;
        default:
            return ast::ParamMode::Read;
    }
}

std::vector<ast::Expression> Parser::parseArgList() {
    std::vector<ast::Expression> args;
    while (current().kind != TokenKind::RightParen) {
        bool isMut = isWord(0, "mut");
        if ((isMut || isWord(0, "own")) &&
            (peek(1).kind == TokenKind::Identifier || peek(1).kind == TokenKind::Star)) {
            advance();
            auto mode = isMut ? ast::ParamMode::Mut : ast::ParamMode::Own;
            args.push_back(ast::Expression{ast::ArgModeExpr{mode, box(parseExpression())}});
        } else {
            args.push_back(parseExpression());
        }
        if (current().kind == TokenKind::Comma) advance();
    }
    expect(TokenKind::RightParen);
    return args;
}

std::string Parser::parseOptionalReturnType() {
    if (current().kind == TokenKind::Arrow) {
        advance();
        auto t = tryParseType();
        return t.value_or("");
    }
    auto t = tryParseType();
    return t.value_or("");
}

std::vector<ast::Statement> Parser::parseBlock() {
    skipNewlines();
    std::vector<ast::Statement> stmts;
    while (current().kind != TokenKind::RightBrace) {
        stmts.push_back(parseStatement());
        skipNewlines();
    }
    expect(TokenKind::RightBrace);
    skipNewlines();
    return stmts;
}

ast::Function Parser::parseFunction() {
    bool isPub = false;
    if (current().kind == TokenKind::Identifier && current().text == "pub") {
        advance();
        isPub = true;
    }
    bool isUnsafe = isWord(0, "unsafe") && peek(1).kind == TokenKind::Func;
    if (isUnsafe) advance();
    expect(TokenKind::Func);

    std::optional<ast::Parameter> receiver;
    if (current().kind == TokenKind::LeftParen) {
        advance();
        if (current().kind != TokenKind::Identifier) error("expected receiver name");
        std::string recvName = current().text;
        size_t recvLine = current().line;
        size_t recvColumn = current().column;
        advance();
        ast::ParamMode recvMode = parseParamMode();
        auto recvType = tryParseType();
        if (!recvType) error("expected receiver type");
        expect(TokenKind::RightParen);
        receiver = ast::Parameter{recvName, *recvType, false, recvLine, recvColumn, recvMode};
    }

    if (current().kind != TokenKind::Identifier) error("expected function name");
    std::string name = current().text;
    size_t line = current().line;
    size_t column = current().column;
    advance();

    expect(TokenKind::LeftParen);
    auto params = parseParamList();
    expect(TokenKind::RightParen);

    std::string returnType = parseOptionalReturnType();

    skipNewlines();
    expect(TokenKind::LeftBrace);
    auto body = parseBlock();

    bool isExported = isPub || (!name.empty() && std::isupper(static_cast<unsigned char>(name[0])));

    ast::Function func;
    func.name = name;
    func.receiver = receiver;
    func.params = params;
    func.returnType = returnType;
    func.body = std::move(body);
    func.isExported = isExported;
    func.isUnsafe = isUnsafe;
    func.line = line;
    func.column = column;
    return func;
}

ast::StructDecl Parser::parseStructDecl() {
    expect(TokenKind::Struct);
    if (current().kind != TokenKind::Identifier) error("expected struct name");
    std::string name = current().text;
    size_t line = current().line;
    size_t column = current().column;
    advance();

    std::vector<std::string> typeParams;
    if (current().kind == TokenKind::Less) {
        advance();
        while (current().kind != TokenKind::Greater) {
            if (current().kind != TokenKind::Identifier) error("expected type parameter name");
            typeParams.push_back(current().text);
            advance();
            if (current().kind == TokenKind::Comma) advance();
        }
        expect(TokenKind::Greater);
    }

    skipNewlines();
    expect(TokenKind::LeftBrace);
    skipNewlines();

    std::vector<ast::Parameter> fields;
    while (current().kind != TokenKind::RightBrace) {
        if (current().kind != TokenKind::Identifier) error("expected field name");
        std::string fieldName = current().text;
        size_t fieldLine = current().line;
        size_t fieldColumn = current().column;
        advance();
        if (current().kind == TokenKind::Colon) advance();
        auto type = tryParseType();
        if (!type) error("expected field type");
        fields.push_back(ast::Parameter{fieldName, *type, false, fieldLine, fieldColumn});
        if (current().kind == TokenKind::Comma) advance();
        skipNewlines();
    }
    expect(TokenKind::RightBrace);
    skipNewlines();

    return ast::StructDecl{name, typeParams, fields, line, column, ""};
}

ast::EnumDecl Parser::parseEnumDecl() {
    advance();
    ast::EnumDecl decl;
    decl.name = current().text;
    decl.line = current().line;
    decl.column = current().column;
    advance();
    skipNewlines();
    expect(TokenKind::LeftBrace);
    skipNewlines();
    while (current().kind != TokenKind::RightBrace) {
        if (current().kind != TokenKind::Identifier) error("expected enum variant name");
        decl.variants.push_back(current().text);
        advance();
        if (current().kind == TokenKind::Comma) advance();
        skipNewlines();
    }
    expect(TokenKind::RightBrace);
    skipNewlines();
    return decl;
}

ast::Statement Parser::parseStatement() {
    size_t line = current().line;
    size_t column = current().column;
    ast::Statement stmt = parseStatementBody();
    stmt.line = line;
    stmt.column = column;
    return stmt;
}

ast::Statement Parser::parseStatementBody() {
    switch (current().kind) {
        case TokenKind::Var: return parseVarDecl();
        case TokenKind::If: return parseIf();
        case TokenKind::For: return parseFor();
        case TokenKind::Return: return parseReturn();
        case TokenKind::Comptime: return parseComptime();
        case TokenKind::Break: advance(); return ast::Statement{ast::BreakStmt{}};
        case TokenKind::Continue: advance(); return ast::Statement{ast::ContinueStmt{}};
        case TokenKind::Star: {
            size_t checkPos = position_ + 1;
            while (checkPos < tokens_.size()) {
                const Token& tok = tokens_[checkPos];
                if (tok.kind == TokenKind::Assign) return parsePointerAssignment();
                if (tok.kind == TokenKind::Identifier || tok.kind == TokenKind::LeftParen ||
                    tok.kind == TokenKind::RightParen) {
                    checkPos++;
                } else {
                    break;
                }
            }
            return ast::Statement{ast::ExpressionStmt{parseExpression()}};
        }
        case TokenKind::Identifier: {
            if (startsConstDecl(0)) return ast::Statement{parseConstDecl()};
            if (startsMatch()) return parseMatch();
            if (isWord(0, "unsafe") && peek(1).kind == TokenKind::LeftBrace) {
                advance();
                advance();
                return ast::Statement{ast::UnsafeStmt{parseBlock()}};
            }
            if (peek(1).kind == TokenKind::Assign || peek(1).kind == TokenKind::LBracket) {
                return parseAssignmentLike();
            }
            size_t path = 1;
            while (peek(path).kind == TokenKind::Dot && peek(path + 1).kind == TokenKind::Identifier) path += 2;
            if (path > 1 && peek(path).kind == TokenKind::Assign) return parseAssignmentLike();
            return ast::Statement{ast::ExpressionStmt{parseExpression()}};
        }
        default:
            return ast::Statement{ast::ExpressionStmt{parseExpression()}};
    }
}

ast::Statement Parser::parseVarDecl() {
    expect(TokenKind::Var);
    if (current().kind != TokenKind::Identifier) error("expected variable name");
    std::string name = current().text;
    advance();

    if (current().kind == TokenKind::Colon) advance();

    if (current().kind == TokenKind::LBracket && peek(1).kind != TokenKind::RBracket) {
        advance();
        size_t size = 0;
        std::string sizeName;
        if (current().kind == TokenKind::Number) size = static_cast<size_t>(current().number);
        else if (current().kind == TokenKind::Identifier) sizeName = current().text;
        else error("expected array size");
        advance();
        expect(TokenKind::RBracket);
        if (current().kind != TokenKind::Identifier) error("expected array element type");
        std::string elementType = current().text;
        advance();
        return ast::Statement{ast::ArrayDeclStmt{name, elementType, size, sizeName}};
    }

    std::string varType = tryParseType().value_or("");

    std::optional<ast::Expression> value;
    if (current().kind == TokenKind::Assign) {
        advance();
        value = parseExpression();
    }

    return ast::Statement{ast::VarDeclStmt{name, varType, std::move(value)}};
}

ast::Statement Parser::parseAssignmentLike() {
    if (current().kind != TokenKind::Identifier) error("expected variable name");
    std::string name = current().text;
    advance();

    if (current().kind == TokenKind::Dot) {
        ast::Expression object{ast::IdentifierExpr{name}};
        std::string field;
        while (current().kind == TokenKind::Dot) {
            advance();
            if (current().kind != TokenKind::Identifier) error("expected field name");
            if (!field.empty()) object = ast::Expression{ast::FieldAccessExpr{box(std::move(object)), field}};
            field = current().text;
            advance();
        }
        expect(TokenKind::Assign);
        ast::Expression value = parseExpression();
        return ast::Statement{ast::FieldAssignmentStmt{std::move(object), field, std::move(value)}};
    }

    if (current().kind == TokenKind::LBracket) {
        advance();
        ast::Expression index = parseExpression();
        expect(TokenKind::RBracket);
        expect(TokenKind::Assign);
        ast::Expression value = parseExpression();
        return ast::Statement{ast::ArrayAssignmentStmt{name, std::move(index), std::move(value)}};
    }

    expect(TokenKind::Assign);
    ast::Expression value = parseExpression();
    return ast::Statement{ast::AssignmentStmt{name, std::move(value)}};
}

ast::Statement Parser::parsePointerAssignment() {
    expect(TokenKind::Star);
    ast::Expression target = parsePrimary();
    expect(TokenKind::Assign);
    ast::Expression value = parseExpression();
    return ast::Statement{ast::PointerAssignmentStmt{std::move(target), std::move(value)}};
}

ast::Statement Parser::parseIf() {
    expect(TokenKind::If);
    bool saved = noStructLiteral_;
    noStructLiteral_ = true;
    ast::Expression condition = parseExpression();
    noStructLiteral_ = saved;

    skipNewlines();
    expect(TokenKind::LeftBrace);
    auto thenBody = parseBlock();

    std::optional<std::vector<ast::Statement>> elseBody;
    if (current().kind == TokenKind::Else) {
        advance();
        skipNewlines();
        expect(TokenKind::LeftBrace);
        elseBody = parseBlock();
    }

    return ast::Statement{ast::IfStmt{std::move(condition), std::move(thenBody), std::move(elseBody)}};
}

bool Parser::startsMatch() const {
    if (!isWord(0, "match")) return false;
    switch (peek(1).kind) {
        case TokenKind::Assign: case TokenKind::Dot: case TokenKind::LeftParen: case TokenKind::LBracket:
        case TokenKind::Newline: case TokenKind::RightBrace: case TokenKind::Eof:
            return false;
        default:
            return true;
    }
}

ast::Expression Parser::parseHeaderExpression() {
    bool saved = noStructLiteral_;
    noStructLiteral_ = true;
    ast::Expression expr = parseExpression();
    noStructLiteral_ = saved;
    return expr;
}

ast::Statement Parser::parseMatch() {
    advance();
    ast::MatchStmt match;
    match.subject = parseHeaderExpression();
    skipNewlines();
    expect(TokenKind::LeftBrace);
    skipNewlines();
    while (current().kind != TokenKind::RightBrace) {
        if (current().kind == TokenKind::Else) {
            if (match.elseBody) error("match has more than one 'else' arm");
            advance();
            skipNewlines();
            expect(TokenKind::LeftBrace);
            match.elseBody = parseBlock();
            continue;
        }
        ast::MatchArm arm;
        arm.line = current().line;
        arm.column = current().column;
        arm.patterns.push_back(parseHeaderExpression());
        while (current().kind == TokenKind::Comma) {
            advance();
            skipNewlines();
            arm.patterns.push_back(parseHeaderExpression());
        }
        skipNewlines();
        expect(TokenKind::LeftBrace);
        arm.body = parseBlock();
        match.arms.push_back(std::move(arm));
    }
    expect(TokenKind::RightBrace);
    return ast::Statement{std::move(match)};
}

ast::Statement Parser::parseFor() {
    expect(TokenKind::For);

    std::optional<ast::Expression> condition;
    if (current().kind != TokenKind::LeftBrace) {
        bool saved = noStructLiteral_;
        noStructLiteral_ = true;
        condition = parseExpression();
        noStructLiteral_ = saved;
    }

    skipNewlines();
    expect(TokenKind::LeftBrace);
    auto body = parseBlock();

    return ast::Statement{ast::ForStmt{std::move(condition), std::move(body)}};
}

ast::Statement Parser::parseReturn() {
    expect(TokenKind::Return);
    std::optional<ast::Expression> value;
    if (current().kind != TokenKind::Newline && current().kind != TokenKind::RightBrace) {
        value = parseExpression();
    }
    return ast::Statement{ast::ReturnStmt{std::move(value)}};
}

ast::Statement Parser::parseComptime() {
    expect(TokenKind::Comptime);
    skipNewlines();
    expect(TokenKind::LeftBrace);
    auto body = parseBlock();
    return ast::Statement{ast::ComptimeStmt{std::move(body)}};
}

ast::Expression Parser::parseExpression() { return parseOr(); }

ast::Expression Parser::parseOr() {
    ast::Expression left = parseAnd();
    while (current().kind == TokenKind::Or) {
        advance();
        ast::Expression right = parseAnd();
        left = ast::Expression{ast::BinaryExpr{ast::BinaryOp::Or, box(std::move(left)), box(std::move(right))}};
    }
    return left;
}

ast::Expression Parser::parseAnd() {
    ast::Expression left = parseBitOr();
    while (current().kind == TokenKind::And) {
        advance();
        ast::Expression right = parseEquality();
        left = ast::Expression{ast::BinaryExpr{ast::BinaryOp::And, box(std::move(left)), box(std::move(right))}};
    }
    return left;
}

ast::Expression Parser::parseBitOr() {
    ast::Expression left = parseBitXor();
    while (current().kind == TokenKind::Pipe) {
        advance();
        ast::Expression right = parseBitXor();
        left = ast::Expression{ast::BinaryExpr{ast::BinaryOp::BitOr, box(std::move(left)), box(std::move(right))}};
    }
    return left;
}

ast::Expression Parser::parseBitXor() {
    ast::Expression left = parseBitAnd();
    while (current().kind == TokenKind::Caret) {
        advance();
        ast::Expression right = parseBitAnd();
        left = ast::Expression{ast::BinaryExpr{ast::BinaryOp::BitXor, box(std::move(left)), box(std::move(right))}};
    }
    return left;
}

ast::Expression Parser::parseBitAnd() {
    ast::Expression left = parseEquality();
    while (current().kind == TokenKind::Ampersand) {
        advance();
        ast::Expression right = parseEquality();
        left = ast::Expression{ast::BinaryExpr{ast::BinaryOp::BitAnd, box(std::move(left)), box(std::move(right))}};
    }
    return left;
}

ast::Expression Parser::parseEquality() {
    ast::Expression left = parseComparison();
    for (;;) {
        ast::BinaryOp op;
        if (current().kind == TokenKind::Equal) op = ast::BinaryOp::Equal;
        else if (current().kind == TokenKind::NotEqual) op = ast::BinaryOp::NotEqual;
        else break;
        advance();
        ast::Expression right = parseComparison();
        left = ast::Expression{ast::BinaryExpr{op, box(std::move(left)), box(std::move(right))}};
    }
    return left;
}

ast::Expression Parser::parseComparison() {
    ast::Expression left = parseShift();
    for (;;) {
        ast::BinaryOp op;
        switch (current().kind) {
            case TokenKind::Less: op = ast::BinaryOp::Less; break;
            case TokenKind::LessEqual: op = ast::BinaryOp::LessEqual; break;
            case TokenKind::Greater: op = ast::BinaryOp::Greater; break;
            case TokenKind::GreaterEqual: op = ast::BinaryOp::GreaterEqual; break;
            default: return left;
        }
        advance();
        ast::Expression right = parseAdditive();
        left = ast::Expression{ast::BinaryExpr{op, box(std::move(left)), box(std::move(right))}};
    }
}

ast::Expression Parser::parseShift() {
    ast::Expression left = parseAdditive();
    for (;;) {
        ast::BinaryOp op;
        if (current().kind == TokenKind::LShift) op = ast::BinaryOp::Shl;
        else if (current().kind == TokenKind::RShift) op = ast::BinaryOp::Shr;
        else break;
        advance();
        ast::Expression right = parseAdditive();
        left = ast::Expression{ast::BinaryExpr{op, box(std::move(left)), box(std::move(right))}};
    }
    return left;
}

ast::Expression Parser::parseAdditive() {
    ast::Expression left = parseMultiplicative();
    for (;;) {
        ast::BinaryOp op;
        if (current().kind == TokenKind::Plus) op = ast::BinaryOp::Add;
        else if (current().kind == TokenKind::Minus) op = ast::BinaryOp::Sub;
        else if (current().kind == TokenKind::DoublePlus) op = ast::BinaryOp::Concat;
        else break;
        advance();
        ast::Expression right = parseMultiplicative();
        left = ast::Expression{ast::BinaryExpr{op, box(std::move(left)), box(std::move(right))}};
    }
    return left;
}

ast::Expression Parser::parseMultiplicative() {
    ast::Expression left = parseCast();
    for (;;) {
        ast::BinaryOp op;
        if (current().kind == TokenKind::Star) op = ast::BinaryOp::Mul;
        else if (current().kind == TokenKind::Slash) op = ast::BinaryOp::Div;
        else if (current().kind == TokenKind::Percent) op = ast::BinaryOp::Mod;
        else break;
        advance();
        ast::Expression right = parseCast();
        left = ast::Expression{ast::BinaryExpr{op, box(std::move(left)), box(std::move(right))}};
    }
    return left;
}

ast::Expression Parser::parseCast() {
    ast::Expression expr = parseUnary();
    while (current().kind == TokenKind::As) {
        advance();
        std::string targetType;
        if (current().kind == TokenKind::Identifier) {
            targetType = current().text;
            advance();
        } else {
            auto t = tryParseType();
            if (!t) error("expected type after 'as'");
            targetType = *t;
        }
        expr = ast::Expression{ast::CastExpr{box(std::move(expr)), std::move(targetType)}};
    }
    return expr;
}

ast::Expression Parser::parseUnary() {
    switch (current().kind) {
        case TokenKind::Minus: {
            advance();
            ast::Expression operand = parseUnary();
            return ast::Expression{ast::UnaryExpr{ast::UnaryOp::Neg, box(std::move(operand))}};
        }
        case TokenKind::Not: {
            advance();
            ast::Expression operand = parseUnary();
            return ast::Expression{ast::UnaryExpr{ast::UnaryOp::Not, box(std::move(operand))}};
        }
        case TokenKind::Ampersand: {
            advance();
            ast::Expression operand = parseUnary();
            return ast::Expression{ast::AddressOfExpr{box(std::move(operand))}};
        }
        case TokenKind::Star: {
            advance();
            ast::Expression operand = parseUnary();
            return ast::Expression{ast::DerefExpr{box(std::move(operand))}};
        }
        default:
            return parsePrimary();
    }
}

ast::Expression Parser::parseTemplateString(const std::string& s) {
    std::vector<ast::TemplateStringPart> parts;
    std::string literal;

    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '$' && i + 1 < s.size() && s[i + 1] == '(') {
            i += 2;
            if (!literal.empty()) {
                parts.push_back(ast::TemplateLiteralPart{literal});
                literal.clear();
            }
            std::string exprStr;
            int depth = 1;
            while (i < s.size()) {
                if (s[i] == '(') { depth++; exprStr.push_back(s[i]); }
                else if (s[i] == ')') {
                    depth--;
                    if (depth == 0) { i++; break; }
                    exprStr.push_back(s[i]);
                } else {
                    exprStr.push_back(s[i]);
                }
                i++;
            }

            auto [innerExpr, format] = parseFormatSpec(exprStr);

            lexer::Lexer subLexer(innerExpr, file_);
            auto subTokens = subLexer.tokenize();
            Parser subParser(subTokens, file_, innerExpr);
            ast::Expression expr = subParser.parseExpression();

            parts.push_back(ast::TemplateExprPart{box(std::move(expr)), format});
        } else {
            literal.push_back(s[i]);
            i++;
        }
    }

    if (!literal.empty()) parts.push_back(ast::TemplateLiteralPart{literal});
    return ast::Expression{ast::TemplateStringExpr{std::move(parts)}};
}

std::pair<std::string, std::optional<ast::FormatSpec>> Parser::parseFormatSpec(const std::string& exprStr) {
    size_t colonPos = std::string::npos;
    int depth = 0;
    for (size_t at = 0; at < exprStr.size(); at++) {
        if (exprStr[at] == '[') depth++;
        else if (exprStr[at] == ']') depth--;
        else if (exprStr[at] == ':' && depth == 0) colonPos = at;
    }
    if (colonPos == std::string::npos) return {exprStr, std::nullopt};

    std::string exprPart = trim(exprStr.substr(0, colonPos));
    std::string formatPart = trim(exprStr.substr(colonPos + 1));
    if (formatPart.empty()) return {exprStr, std::nullopt};

    ast::FormatSpec spec;
    size_t i = 0;
    if (i < formatPart.size() && formatPart[i] == '0') {
        spec.padding = '0';
        i++;
    }
    std::string widthStr;
    while (i < formatPart.size() && std::isdigit(static_cast<unsigned char>(formatPart[i]))) {
        widthStr.push_back(formatPart[i]);
        i++;
    }
    if (!widthStr.empty()) spec.width = static_cast<size_t>(std::stoul(widthStr));

    if (i < formatPart.size()) {
        switch (formatPart[i]) {
            case 'd': spec.formatType = ast::FormatType::Decimal; break;
            case 'x': spec.formatType = ast::FormatType::Hex; break;
            case 'X': spec.formatType = ast::FormatType::HexUpper; break;
            case 's': spec.formatType = ast::FormatType::String; break;
            default: spec.formatType = ast::FormatType::Auto; break;
        }
    }

    return {exprPart, spec};
}

ast::Expression Parser::parseIndexOrSlice(const std::string& name) {
    expect(TokenKind::LBracket);
    std::unique_ptr<ast::Expression> low;
    if (current().kind != TokenKind::Colon) {
        low = box(parseExpression());
        if (current().kind != TokenKind::Colon) {
            expect(TokenKind::RBracket);
            return ast::Expression{ast::ArrayAccessExpr{name, std::move(low)}};
        }
    }
    advance();
    std::unique_ptr<ast::Expression> high;
    if (current().kind != TokenKind::RBracket) high = box(parseExpression());
    expect(TokenKind::RBracket);
    return ast::Expression{ast::SliceExpr{name, std::move(low), std::move(high)}};
}

ast::Expression Parser::parsePrimary() {
    switch (current().kind) {
        case TokenKind::Number: {
            int64_t v = current().number;
            advance();
            return ast::Expression{ast::NumberExpr{v}};
        }
        case TokenKind::Float: {
            double v = current().numberF;
            advance();
            return ast::Expression{ast::FloatExpr{v}};
        }
        case TokenKind::BoolLiteral: {
            bool v = current().number != 0;
            advance();
            return ast::Expression{ast::BoolExpr{v}};
        }
        case TokenKind::String: {
            std::string s = current().text;
            advance();
            if (current().kind == TokenKind::LBracket) {
                advance();
                ast::Expression index = parseExpression();
                expect(TokenKind::RBracket);
                return ast::Expression{ast::StringIndexExpr{
                    box(ast::Expression{ast::StringExpr{s}}), box(std::move(index))}};
            }
            if (s.find("$(") != std::string::npos) return parseTemplateString(s);
            return ast::Expression{ast::StringExpr{s}};
        }
        case TokenKind::Func: {
            advance();
            expect(TokenKind::LeftParen);
            auto params = parseParamList();
            expect(TokenKind::RightParen);
            std::string returnType = parseOptionalReturnType();
            skipNewlines();
            expect(TokenKind::LeftBrace);
            auto body = parseBlock();
            return ast::Expression{ast::FunctionLiteralExpr{params, returnType, std::move(body), {}}};
        }
        case TokenKind::Identifier: {
            std::string name = current().text;
            advance();

            if (current().kind == TokenKind::Less && looksLikeGenericArgsHead()) {
                name += parseGenericArgsString();
            }

            if (current().kind == TokenKind::Dot) {
                advance();
                if (current().kind != TokenKind::Identifier) error("expected member name after '.'");
                std::string member = current().text;
                advance();

                if (current().kind == TokenKind::LeftParen) {
                    advance();
                    std::vector<ast::Expression> args = parseArgList();
                    ast::MethodCallExpr call;
                    call.object = name;
                    call.member = member;
                    call.args = std::move(args);
                    return ast::Expression{std::move(call)};
                }
                ast::Expression access{ast::FieldAccessExpr{box(ast::Expression{ast::IdentifierExpr{name}}), member}};
                while (current().kind == TokenKind::Dot) {
                    advance();
                    if (current().kind != TokenKind::Identifier) error("expected field name after '.'");
                    std::string field = current().text;
                    advance();
                    access = ast::Expression{ast::FieldAccessExpr{box(std::move(access)), field}};
                }
                return access;
            }

            if (current().kind == TokenKind::LeftParen) {
                advance();
                return ast::Expression{ast::CallExpr{name, parseArgList()}};
            }

            if (current().kind == TokenKind::LBracket) return parseIndexOrSlice(name);

            if (current().kind == TokenKind::LeftBrace && !noStructLiteral_) {
                advance();
                skipNewlines();
                std::vector<std::pair<std::string, ast::Expression>> fields;
                while (current().kind != TokenKind::RightBrace) {
                    if (current().kind != TokenKind::Identifier) error("expected field name in struct literal");
                    std::string fieldName = current().text;
                    advance();
                    expect(TokenKind::Colon);
                    ast::Expression fieldValue = parseExpression();
                    fields.emplace_back(fieldName, std::move(fieldValue));
                    if (current().kind == TokenKind::Comma) advance();
                    skipNewlines();
                }
                expect(TokenKind::RightBrace);
                return ast::Expression{ast::StructLiteralExpr{name, std::move(fields)}};
            }

            return ast::Expression{ast::IdentifierExpr{name}};
        }
        case TokenKind::LeftParen: {
            advance();
            ast::Expression expr = parseExpression();
            expect(TokenKind::RightParen);
            return expr;
        }
        default:
            error(std::string("unexpected token: ") + lexer::tokenKindName(current().kind));
    }
}

} // namespace agn::parser
