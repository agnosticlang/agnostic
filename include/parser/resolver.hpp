// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "ast/ast.hpp"
#include "parser/diagnostics.hpp"

#include <string>
#include <vector>

namespace agn::parser {

struct SourceUnit {
    std::string file;
    ast::Program program;
};

struct ModuleUnit {
    std::string id;
    std::vector<SourceUnit> files;
};

bool isIntrinsicModule(const std::string& id);

std::vector<TypeError> resolveModules(std::vector<SourceUnit>& main, std::vector<ModuleUnit>& modules,
                                      ast::Program& result);

} // namespace agn::parser
