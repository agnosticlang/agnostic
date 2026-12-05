// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/tree.hpp"

#include <bit>
#include <stdexcept>

namespace agn::parser::tree {

char Reader::tag() { return text_[pos_++]; }

int64_t Reader::integer() {
    bool negative = text_[pos_] == '-';
    if (negative) pos_++;
    int64_t value = 0;
    while (text_[pos_] >= '0' && text_[pos_] <= '9') value = value * 10 + (text_[pos_++] - '0');
    pos_++;
    return negative ? -value : value;
}

size_t Reader::position() { return static_cast<size_t>(integer()); }

bool Reader::flag() { return integer() != 0; }

std::string Reader::text() {
    size_t length = 0;
    while (text_[pos_] >= '0' && text_[pos_] <= '9') length = length * 10 + static_cast<size_t>(text_[pos_++] - '0');
    pos_++;
    std::string out = text_.substr(pos_, length);
    pos_ += length;
    return out;
}

template <typename Item>
std::vector<Item> Reader::list(Item (Reader::*item)()) {
    std::vector<Item> items;
    size_t count = position();
    items.reserve(count);
    for (size_t i = 0; i < count; i++) items.push_back((this->*item)());
    return items;
}

std::unique_ptr<ast::Expression> Reader::boxed() { return std::make_unique<ast::Expression>(expression()); }

std::unique_ptr<ast::Expression> Reader::optionalBoxed() { return flag() ? boxed() : nullptr; }

std::optional<std::vector<ast::Statement>> Reader::optionalBlock() {
    if (!flag()) return std::nullopt;
    return list(&Reader::statement);
}

ast::Parameter Reader::parameter() {
    ast::Parameter param;
    param.name = text();
    param.type = text();
    param.isComptime = flag();
    param.line = position();
    param.column = position();
    param.mode = static_cast<ast::ParamMode>(integer());
    return param;
}

ast::TemplateStringPart Reader::part() {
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

ast::FieldInit Reader::fieldInit() {
    std::string name = text();
    return ast::FieldInit{std::move(name), expression()};
}

ast::Expression Reader::expression() {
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

ast::ConstDecl Reader::constDecl() {
    ast::ConstDecl decl;
    decl.name = text();
    decl.type = text();
    decl.value = std::make_shared<ast::Expression>(expression());
    decl.isExported = flag();
    decl.line = position();
    decl.column = position();
    decl.file = text();
    return decl;
}

ast::MatchArm Reader::arm() {
    ast::MatchArm arm;
    arm.patterns = list(&Reader::expression);
    arm.body = list(&Reader::statement);
    arm.line = position();
    arm.column = position();
    return arm;
}

ast::Statement Reader::statement() {
    size_t line = position();
    size_t column = position();
    ast::Statement stmt{statementNode()};
    stmt.line = line;
    stmt.column = column;
    return stmt;
}

decltype(ast::Statement::node) Reader::statementNode() {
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

ast::Import Reader::import() {
    ast::Import entry;
    entry.path = text();
    if (flag()) entry.alias = text();
    entry.module = text();
    return entry;
}

std::string Reader::name() { return text(); }

size_t Reader::size() { return position(); }

ast::Function Reader::function() {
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
    f.module = text();
    f.file = text();
    return f;
}

ast::StructDecl Reader::structDecl() {
    ast::StructDecl decl;
    decl.name = text();
    decl.typeParams = list(&Reader::name);
    decl.fields = list(&Reader::parameter);
    decl.line = position();
    decl.column = position();
    decl.isEnum = flag();
    decl.isExported = flag();
    decl.module = text();
    decl.file = text();
    return decl;
}

ast::EnumDecl Reader::enumDecl() {
    ast::EnumDecl decl;
    decl.name = text();
    decl.variants = list(&Reader::name);
    decl.payloadSizes = list(&Reader::size);
    decl.hasData = flag();
    decl.isExported = flag();
    decl.line = position();
    decl.column = position();
    decl.file = text();
    return decl;
}

ast::Module Reader::module() {
    ast::Module loaded;
    loaded.name = text();
    loaded.consts = list(&Reader::constDecl);
    return loaded;
}

ast::Program Reader::program() {
    ast::Program program;
    program.package = text();
    program.imports = list(&Reader::import);
    program.functions = list(&Reader::function);
    program.structs = list(&Reader::structDecl);
    program.enums = list(&Reader::enumDecl);
    program.consts = list(&Reader::constDecl);
    program.modules = list(&Reader::module);
    return program;
}

void writeInt(std::string& out, int64_t value) {
    out += std::to_string(value);
    out += ' ';
}

void writeText(std::string& out, const std::string& text) {
    out += std::to_string(text.size());
    out += ':';
    out += text;
}

namespace {

void writeFlag(std::string& out, bool value) { writeInt(out, value ? 1 : 0); }

void writeSize(std::string& out, size_t value) { writeInt(out, static_cast<int64_t>(value)); }

template <typename Item, typename Write>
void writeList(std::string& out, const std::vector<Item>& items, Write write) {
    writeSize(out, items.size());
    for (auto& item : items) write(out, item);
}

void writeExpression(std::string& out, const ast::Expression& e);
void writeStatement(std::string& out, const ast::Statement& s);

void writeExpressions(std::string& out, const std::vector<ast::Expression>& items) {
    writeList(out, items, writeExpression);
}

void writeBlock(std::string& out, const std::vector<ast::Statement>& body) { writeList(out, body, writeStatement); }

void writeOptional(std::string& out, const ast::Expression* e) {
    writeFlag(out, e != nullptr);
    if (e) writeExpression(out, *e);
}

void writeOptionalBlock(std::string& out, const std::optional<std::vector<ast::Statement>>& body) {
    writeFlag(out, body.has_value());
    if (body) writeBlock(out, *body);
}

void writeParameter(std::string& out, const ast::Parameter& p) {
    writeText(out, p.name);
    writeText(out, p.type);
    writeFlag(out, p.isComptime);
    writeSize(out, p.line);
    writeSize(out, p.column);
    writeInt(out, static_cast<int64_t>(p.mode));
}

void writePart(std::string& out, const ast::TemplateStringPart& part) {
    if (auto* literal = std::get_if<ast::TemplateLiteralPart>(&part)) {
        writeFlag(out, false);
        writeText(out, literal->text);
        return;
    }
    auto& code = std::get<ast::TemplateExprPart>(part);
    writeFlag(out, true);
    writeExpression(out, *code.expr);
    writeFlag(out, code.format.has_value());
    if (!code.format) return;
    writeFlag(out, code.format->width.has_value());
    if (code.format->width) writeSize(out, *code.format->width);
    writeInt(out, static_cast<int64_t>(code.format->formatType));
    writeInt(out, code.format->padding);
}

void writeExpression(std::string& out, const ast::Expression& e) {
    if (auto* n = std::get_if<ast::NumberExpr>(&e.node)) {
        writeInt(out, 0);
        writeText(out, std::to_string(n->value));
    } else if (auto* n = std::get_if<ast::FloatExpr>(&e.node)) {
        writeInt(out, 1);
        writeText(out, std::to_string(std::bit_cast<uint64_t>(n->value)));
    } else if (auto* n = std::get_if<ast::BoolExpr>(&e.node)) {
        writeInt(out, 2);
        writeFlag(out, n->value);
    } else if (auto* n = std::get_if<ast::StringExpr>(&e.node)) {
        writeInt(out, 3);
        writeText(out, n->value);
    } else if (auto* n = std::get_if<ast::TemplateStringExpr>(&e.node)) {
        writeInt(out, 4);
        writeList(out, n->parts, writePart);
    } else if (auto* n = std::get_if<ast::IdentifierExpr>(&e.node)) {
        writeInt(out, 5);
        writeText(out, n->name);
    } else if (auto* n = std::get_if<ast::BinaryExpr>(&e.node)) {
        writeInt(out, 6);
        writeInt(out, static_cast<int64_t>(n->op));
        writeExpression(out, *n->left);
        writeExpression(out, *n->right);
    } else if (auto* n = std::get_if<ast::UnaryExpr>(&e.node)) {
        writeInt(out, 7);
        writeInt(out, static_cast<int64_t>(n->op));
        writeExpression(out, *n->operand);
    } else if (auto* n = std::get_if<ast::CallExpr>(&e.node)) {
        writeInt(out, 8);
        writeText(out, n->function);
        writeExpressions(out, n->args);
    } else if (auto* n = std::get_if<ast::MethodCallExpr>(&e.node)) {
        writeInt(out, 9);
        writeText(out, n->object);
        writeText(out, n->member);
        writeExpressions(out, n->args);
        writeOptional(out, n->receiver.get());
    } else if (auto* n = std::get_if<ast::ArrayAccessExpr>(&e.node)) {
        writeInt(out, 10);
        writeExpression(out, *n->object);
        writeExpression(out, *n->index);
    } else if (auto* n = std::get_if<ast::StringIndexExpr>(&e.node)) {
        writeInt(out, 11);
        writeExpression(out, *n->str);
        writeExpression(out, *n->index);
    } else if (auto* n = std::get_if<ast::AddressOfExpr>(&e.node)) {
        writeInt(out, 12);
        writeExpression(out, *n->operand);
    } else if (auto* n = std::get_if<ast::DerefExpr>(&e.node)) {
        writeInt(out, 13);
        writeExpression(out, *n->operand);
    } else if (auto* n = std::get_if<ast::FieldAccessExpr>(&e.node)) {
        writeInt(out, 14);
        writeExpression(out, *n->object);
        writeText(out, n->field);
    } else if (auto* n = std::get_if<ast::FunctionLiteralExpr>(&e.node)) {
        writeInt(out, 15);
        writeList(out, n->params, writeParameter);
        writeText(out, n->returnType);
        writeBlock(out, n->body);
    } else if (auto* n = std::get_if<ast::StructLiteralExpr>(&e.node)) {
        writeInt(out, 16);
        writeText(out, n->structName);
        writeList(out, n->fields, [](std::string& to, const ast::FieldInit& field) {
            writeText(to, field.name);
            writeExpression(to, field.value);
        });
    } else if (auto* n = std::get_if<ast::CastExpr>(&e.node)) {
        writeInt(out, 17);
        writeExpression(out, *n->operand);
        writeText(out, n->targetType);
    } else if (auto* n = std::get_if<ast::SliceExpr>(&e.node)) {
        writeInt(out, 18);
        writeExpression(out, *n->object);
        writeOptional(out, n->low.get());
        writeOptional(out, n->high.get());
    } else if (auto* n = std::get_if<ast::ArgModeExpr>(&e.node)) {
        writeInt(out, 19);
        writeInt(out, static_cast<int64_t>(n->mode));
        writeExpression(out, *n->operand);
    } else if (auto* n = std::get_if<ast::ArrayLiteralExpr>(&e.node)) {
        writeInt(out, 20);
        writeExpressions(out, n->elements);
    } else {
        throw std::logic_error("the syntax tree format has no node for a checked expression");
    }
}

void writeConst(std::string& out, const ast::ConstDecl& decl) {
    writeText(out, decl.name);
    writeText(out, decl.type);
    writeExpression(out, *decl.value);
    writeFlag(out, decl.isExported);
    writeSize(out, decl.line);
    writeSize(out, decl.column);
    writeText(out, decl.file);
}

void writeStatement(std::string& out, const ast::Statement& s) {
    writeSize(out, s.line);
    writeSize(out, s.column);
    if (auto* n = std::get_if<ast::VarDeclStmt>(&s.node)) {
        writeInt(out, 0);
        writeText(out, n->name);
        writeText(out, n->varType);
        writeOptional(out, n->value ? &*n->value : nullptr);
    } else if (auto* n = std::get_if<ast::AssignmentStmt>(&s.node)) {
        writeInt(out, 1);
        writeText(out, n->name);
        writeExpression(out, n->value);
    } else if (auto* n = std::get_if<ast::ArrayAssignmentStmt>(&s.node)) {
        writeInt(out, 2);
        writeExpression(out, n->object);
        writeExpression(out, n->index);
        writeExpression(out, n->value);
        writeFlag(out, n->compound);
    } else if (auto* n = std::get_if<ast::PointerAssignmentStmt>(&s.node)) {
        writeInt(out, 3);
        writeExpression(out, n->target);
        writeExpression(out, n->value);
    } else if (auto* n = std::get_if<ast::FieldAssignmentStmt>(&s.node)) {
        writeInt(out, 4);
        writeExpression(out, n->object);
        writeText(out, n->field);
        writeExpression(out, n->value);
    } else if (auto* n = std::get_if<ast::IfStmt>(&s.node)) {
        writeInt(out, 5);
        writeExpression(out, n->condition);
        writeBlock(out, n->thenBody);
        writeOptionalBlock(out, n->elseBody);
    } else if (auto* n = std::get_if<ast::ForStmt>(&s.node)) {
        writeInt(out, 6);
        writeOptional(out, n->condition ? &*n->condition : nullptr);
        writeBlock(out, n->body);
    } else if (auto* n = std::get_if<ast::ReturnStmt>(&s.node)) {
        writeInt(out, 7);
        writeOptional(out, n->value ? &*n->value : nullptr);
    } else if (auto* n = std::get_if<ast::ExpressionStmt>(&s.node)) {
        writeInt(out, 8);
        writeExpression(out, n->expr);
    } else if (auto* n = std::get_if<ast::ComptimeStmt>(&s.node)) {
        writeInt(out, 9);
        writeBlock(out, n->body);
    } else if (std::get_if<ast::BreakStmt>(&s.node)) {
        writeInt(out, 10);
    } else if (std::get_if<ast::ContinueStmt>(&s.node)) {
        writeInt(out, 11);
    } else if (auto* n = std::get_if<ast::ConstDecl>(&s.node)) {
        writeInt(out, 12);
        writeConst(out, *n);
    } else if (auto* n = std::get_if<ast::MatchStmt>(&s.node)) {
        writeInt(out, 13);
        writeExpression(out, n->subject);
        writeList(out, n->arms, [](std::string& to, const ast::MatchArm& arm) {
            writeExpressions(to, arm.patterns);
            writeBlock(to, arm.body);
            writeSize(to, arm.line);
            writeSize(to, arm.column);
        });
        writeOptionalBlock(out, n->elseBody);
        writeFlag(out, n->takes);
    } else if (auto* n = std::get_if<ast::UnsafeStmt>(&s.node)) {
        writeInt(out, 14);
        writeBlock(out, n->body);
    }
}

void writeFunction(std::string& out, const ast::Function& f) {
    writeText(out, f.name);
    writeFlag(out, f.receiver.has_value());
    if (f.receiver) writeParameter(out, *f.receiver);
    writeList(out, f.params, writeParameter);
    writeText(out, f.returnType);
    writeBlock(out, f.body);
    writeFlag(out, f.isExported);
    writeFlag(out, f.isUnsafe);
    writeFlag(out, f.isExtern);
    writeSize(out, f.line);
    writeSize(out, f.column);
    writeText(out, f.module);
    writeText(out, f.file);
}

void writeStruct(std::string& out, const ast::StructDecl& decl) {
    writeText(out, decl.name);
    writeList(out, decl.typeParams, writeText);
    writeList(out, decl.fields, writeParameter);
    writeSize(out, decl.line);
    writeSize(out, decl.column);
    writeFlag(out, decl.isEnum);
    writeFlag(out, decl.isExported);
    writeText(out, decl.module);
    writeText(out, decl.file);
}

void writeEnum(std::string& out, const ast::EnumDecl& decl) {
    writeText(out, decl.name);
    writeList(out, decl.variants, writeText);
    writeList(out, decl.payloadSizes, writeSize);
    writeFlag(out, decl.hasData);
    writeFlag(out, decl.isExported);
    writeSize(out, decl.line);
    writeSize(out, decl.column);
    writeText(out, decl.file);
}

} // namespace

void writeExpr(std::string& out, const ast::Expression& e) { writeExpression(out, e); }

void writeProgram(std::string& out, const ast::Program& program) {
    writeText(out, program.package);
    writeList(out, program.imports, [](std::string& to, const ast::Import& entry) {
        writeText(to, entry.path);
        writeFlag(to, entry.alias.has_value());
        if (entry.alias) writeText(to, *entry.alias);
        writeText(to, entry.module);
    });
    writeList(out, program.functions, writeFunction);
    writeList(out, program.structs, writeStruct);
    writeList(out, program.enums, writeEnum);
    writeList(out, program.consts, writeConst);
    writeList(out, program.modules, [](std::string& to, const ast::Module& loaded) {
        writeText(to, loaded.name);
        writeList(to, loaded.consts, writeConst);
    });
}

} // namespace agn::parser::tree
