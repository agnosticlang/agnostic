// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "ast/ast.hpp"
#include "parser/resolver.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace agn::cli {

struct SourceFile {
    std::string path;
    std::string text;
};

struct LoadedModules {
    std::vector<parser::ModuleUnit> modules;
    std::vector<ast::StructDecl> prelude;
    std::map<std::string, SourceFile> sources;
};

std::string readFile(const std::string& path);

ast::Program parseSource(const std::string& source, const std::string& file);

LoadedModules loadModules(const ast::Program& main, const std::filesystem::path& root,
                          const std::filesystem::path& stdlib);

} // namespace agn::cli
