// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/parser.hpp"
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

void putInt(std::string& out, int64_t value) {
    out += std::to_string(value);
    out += ' ';
}

void putText(std::string& out, const std::string& text) {
    out += std::to_string(text.size());
    out += ':';
    out += text;
}

std::string writeTokens(const std::vector<Token>& tokens) {
    std::string out;
    putInt(out, static_cast<int64_t>(tokens.size()));
    for (auto& token : tokens) {
        putInt(out, static_cast<int64_t>(token.kind));
        putInt(out, static_cast<int64_t>(token.line));
        putInt(out, static_cast<int64_t>(token.column));
        switch (token.kind) {
            case TokenKind::Identifier: case TokenKind::String:
                putText(out, token.text);
                break;
            case TokenKind::Number: case TokenKind::BoolLiteral:
                putText(out, std::to_string(token.number));
                break;
            case TokenKind::Float:
                putText(out, std::to_string(std::bit_cast<uint64_t>(token.numberF)));
                break;
            default:
                putText(out, "");
        }
    }
    return out;
}

char* runtimeCopy(const std::string& text) {
    auto* copy = static_cast<char*>(agn_rt_alloc(text.size() + 1));
    std::memcpy(copy, text.c_str(), text.size() + 1);
    return copy;
}

class Reader {
public:
    explicit Reader(const std::string& text) : text_(text) {}

    char tag() { return text_[pos_++]; }

    int64_t integer() {
        bool negative = text_[pos_] == '-';
        if (negative) pos_++;
        int64_t value = 0;
        while (text_[pos_] >= '0' && text_[pos_] <= '9') value = value * 10 + (text_[pos_++] - '0');
        pos_++;
        return negative ? -value : value;
    }

    size_t position() { return static_cast<size_t>(integer()); }
    bool flag() { return integer() != 0; }

    std::string text() {
        size_t length = 0;
        while (text_[pos_] >= '0' && text_[pos_] <= '9') length = length * 10 + static_cast<size_t>(text_[pos_++] - '0');
        pos_++;
        std::string out = text_.substr(pos_, length);
        pos_ += length;
        return out;
    }

    template <typename Item>
    std::vector<Item> list(Item (Reader::*item)()) {
        std::vector<Item> items;
        size_t count = position();
        items.reserve(count);
        for (size_t i = 0; i < count; i++) items.push_back((this->*item)());
        return items;
    }

    std::unique_ptr<ast::Expression> boxed() { return std::make_unique<ast::Expression>(expression()); }

    std::unique_ptr<ast::Expression> optionalBoxed() { return flag() ? boxed() : nullptr; }

    std::optional<std::vector<ast::Statement>> optionalBlock() {
        if (!flag()) return std::nullopt;
        return list(&Reader::statement);
    }

    ast::Parameter parameter() {
        ast::Parameter param;
        param.name = text();
        param.type = text();
        param.isComptime = flag();
        param.line = position();
        param.column = position();
        param.mode = static_cast<ast::ParamMode>(integer());
        return param;
    }

    ast::TemplateStringPart part() {
        if (!flag()) return ast::TemplateLiteralPart{text()};
        ast::TemplateExprPart code{boxed(), std::nullopt};
        if (flag()) {
            ast::FormatSpec spec;
            if (flag()) spec.width = position();
            spec.formatType = static_cast<ast::FormatType>(integer());
            spec.padding = static_cast<char>(integer());
            code.format = spec;
        }
        return code;
    }

    ast::FieldInit fieldInit() {
        std::string name = text();
        return ast::FieldInit{std::move(name), expression()};
    }

    ast::Expression expression() {
        switch (integer()) {
            case 0: return {ast::NumberExpr{std::stoll(text())}};
            case 1: return {ast::FloatExpr{std::bit_cast<double>(static_cast<uint64_t>(std::stoull(text())))}};
            case 2: return {ast::BoolExpr{flag()}};
            case 3: return {ast::StringExpr{text()}};
            case 4: return {ast::TemplateStringExpr{list(&Reader::part)}};
            case 5: return {ast::IdentifierExpr{text()}};
            case 6: {
                auto op = static_cast<ast::BinaryOp>(integer());
                auto left = boxed();
                return {ast::BinaryExpr{op, std::move(left), boxed()}};
            }
            case 7: {
                auto op = static_cast<ast::UnaryOp>(integer());
                return {ast::UnaryExpr{op, boxed()}};
            }
            case 8: {
                std::string name = text();
                return {ast::CallExpr{std::move(name), list(&Reader::expression)}};
            }
            case 9: {
                ast::MethodCallExpr call;
                call.object = text();
                call.member = text();
                call.args = list(&Reader::expression);
                call.receiver = optionalBoxed();
                return {std::move(call)};
            }
            case 10: {
                auto object = boxed();
                return {ast::ArrayAccessExpr{std::move(object), boxed()}};
            }
            case 11: {
                auto str = boxed();
                return {ast::StringIndexExpr{std::move(str), boxed()}};
            }
            case 12: return {ast::AddressOfExpr{boxed()}};
            case 13: return {ast::DerefExpr{boxed()}};
            case 14: {
                auto object = boxed();
                return {ast::FieldAccessExpr{std::move(object), text()}};
            }
            case 15: {
                auto params = list(&Reader::parameter);
                std::string returnType = text();
                return {ast::FunctionLiteralExpr{std::move(params), std::move(returnType), list(&Reader::statement), {}}};
            }
            case 16: {
                std::string name = text();
                return {ast::StructLiteralExpr{std::move(name), list(&Reader::fieldInit)}};
            }
            case 17: {
                auto operand = boxed();
                return {ast::CastExpr{std::move(operand), text()}};
            }
            case 18: {
                auto object = boxed();
                auto low = optionalBoxed();
                return {ast::SliceExpr{std::move(object), std::move(low), optionalBoxed()}};
            }
            case 19: {
                auto mode = static_cast<ast::ParamMode>(integer());
                return {ast::ArgModeExpr{mode, boxed()}};
            }
            default: return {ast::ArrayLiteralExpr{list(&Reader::expression), {}}};
        }
    }

    ast::ConstDecl constDecl() {
        ast::ConstDecl decl;
        decl.name = text();
        decl.type = text();
        decl.value = std::make_shared<ast::Expression>(expression());
        decl.isExported = flag();
        decl.line = position();
        decl.column = position();
        return decl;
    }

    ast::MatchArm arm() {
        ast::MatchArm arm;
        arm.patterns = list(&Reader::expression);
        arm.body = list(&Reader::statement);
        arm.line = position();
        arm.column = position();
        return arm;
    }

    ast::Statement statement() {
        size_t line = position();
        size_t column = position();
        ast::Statement stmt{statementNode()};
        stmt.line = line;
        stmt.column = column;
        return stmt;
    }

    decltype(ast::Statement::node) statementNode() {
        switch (integer()) {
            case 0: {
                std::string name = text();
                std::string type = text();
                std::optional<ast::Expression> value;
                if (flag()) value = expression();
                return ast::VarDeclStmt{std::move(name), std::move(type), std::move(value)};
            }
            case 1: {
                std::string name = text();
                return ast::AssignmentStmt{std::move(name), expression()};
            }
            case 2: {
                auto object = expression();
                auto index = expression();
                auto value = expression();
                return ast::ArrayAssignmentStmt{std::move(object), std::move(index), std::move(value), flag()};
            }
            case 3: {
                auto target = expression();
                return ast::PointerAssignmentStmt{std::move(target), expression()};
            }
            case 4: {
                auto object = expression();
                std::string field = text();
                return ast::FieldAssignmentStmt{std::move(object), std::move(field), expression()};
            }
            case 5: {
                auto condition = expression();
                auto thenBody = list(&Reader::statement);
                return ast::IfStmt{std::move(condition), std::move(thenBody), optionalBlock()};
            }
            case 6: {
                std::optional<ast::Expression> condition;
                if (flag()) condition = expression();
                return ast::ForStmt{std::move(condition), list(&Reader::statement)};
            }
            case 7: {
                std::optional<ast::Expression> value;
                if (flag()) value = expression();
                return ast::ReturnStmt{std::move(value)};
            }
            case 8: return ast::ExpressionStmt{expression()};
            case 9: return ast::ComptimeStmt{list(&Reader::statement)};
            case 10: return ast::BreakStmt{};
            case 11: return ast::ContinueStmt{};
            case 12: return constDecl();
            case 13: {
                ast::MatchStmt match;
                match.subject = expression();
                match.arms = list(&Reader::arm);
                match.elseBody = optionalBlock();
                match.takes = flag();
                return match;
            }
            default: return ast::UnsafeStmt{list(&Reader::statement)};
        }
    }

    ast::Import import() {
        ast::Import entry;
        entry.path = text();
        if (flag()) entry.alias = text();
        return entry;
    }

    std::string name() { return text(); }
    size_t size() { return position(); }

    ast::Function function() {
        ast::Function f;
        f.name = text();
        if (flag()) f.receiver = parameter();
        f.params = list(&Reader::parameter);
        f.returnType = text();
        f.body = list(&Reader::statement);
        f.isExported = flag();
        f.isUnsafe = flag();
        f.isExtern = flag();
        f.line = position();
        f.column = position();
        return f;
    }

    ast::StructDecl structDecl() {
        ast::StructDecl decl;
        decl.name = text();
        decl.typeParams = list(&Reader::name);
        decl.fields = list(&Reader::parameter);
        decl.line = position();
        decl.column = position();
        decl.isEnum = flag();
        decl.isExported = flag();
        return decl;
    }

    ast::EnumDecl enumDecl() {
        ast::EnumDecl decl;
        decl.name = text();
        decl.variants = list(&Reader::name);
        decl.payloadSizes = list(&Reader::size);
        decl.hasData = flag();
        decl.isExported = flag();
        decl.line = position();
        decl.column = position();
        return decl;
    }

    ast::Program program() {
        ast::Program program;
        program.package = text();
        program.imports = list(&Reader::import);
        program.functions = list(&Reader::function);
        program.structs = list(&Reader::structDecl);
        program.enums = list(&Reader::enumDecl);
        program.consts = list(&Reader::constDecl);
        return program;
    }

private:
    const std::string& text_;
    size_t pos_ = 0;
};

} // namespace

ast::Program parse(std::vector<Token> tokens, const std::string& file, const std::string& source) {
    std::string input = writeTokens(tokens);
    char* output = ParseTokens(input.c_str());
    std::string result(output);
    agn_rt_free(output);

    Reader reader(result);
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
        agn::parser::putText(out, problem.what());
        return agn::parser::runtimeCopy(out);
    }
}
