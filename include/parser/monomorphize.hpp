// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "ast/ast.hpp"
#include "parser/diagnostics.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace agn::parser {

struct GenericOrigin {
    std::string name;
    std::vector<std::string> args;
};

class Monomorphizer {
public:
    Monomorphizer(ast::Program& program, std::string targetOs, std::string targetArch);
    ~Monomorphizer();

    std::vector<TypeError> run();

    const ast::Function* functionTemplate(const std::string& name) const;
    const ast::Function* methodTemplate(const std::string& structName, const std::string& method) const;
    const GenericOrigin* structOrigin(const std::string& structName) const;
    std::string sourceNames(std::string text) const;

    std::optional<std::string> instantiate(const ast::Function& tmpl, const std::vector<std::string>& typeArgs);
    std::optional<std::string> instantiateExplicit(const ast::Function& tmpl, std::vector<ast::Expression>& callArgs);

    std::vector<ast::StructDecl> takeStructs();
    std::vector<ast::Function> takeFunctions();
    std::vector<TypeError> takeErrors();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace agn::parser
