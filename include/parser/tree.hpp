// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "ast/ast.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace agn::parser::tree {

class Reader {
public:
    explicit Reader(const std::string& text) : text_(text) {}

    char tag();
    int64_t integer();
    size_t position();
    bool flag();
    std::string text();
    ast::Program program();
    ast::Function function();
    ast::StructDecl structDecl();

private:
    template <typename Item>
    std::vector<Item> list(Item (Reader::*item)());

    std::unique_ptr<ast::Expression> boxed();
    std::unique_ptr<ast::Expression> optionalBoxed();
    std::optional<std::vector<ast::Statement>> optionalBlock();
    ast::Parameter parameter();
    ast::TemplateStringPart part();
    ast::FieldInit fieldInit();
    ast::Expression expression();
    ast::ConstDecl constDecl();
    ast::MatchArm arm();
    ast::Statement statement();
    decltype(ast::Statement::node) statementNode();
    ast::Import import();
    std::string name();
    size_t size();
    ast::EnumDecl enumDecl();
    ast::Module module();

    const std::string& text_;
    size_t pos_ = 0;
};

void writeInt(std::string& out, int64_t value);
void writeText(std::string& out, const std::string& text);
void writeExpr(std::string& out, const ast::Expression& e);
void writeProgram(std::string& out, const ast::Program& program);

} // namespace agn::parser::tree
