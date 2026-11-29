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

struct PackageLayout {
    std::string name;
    std::filesystem::path root;
    std::map<std::string, size_t> dependencies;
    bool isProject = false;
    std::vector<std::string> cxxFlags;
    std::map<std::string, std::vector<std::filesystem::path>> generated;
};

struct NativeSource {
    std::filesystem::path file;
    std::string moduleId;
    size_t package = 0;
};

struct SourceFile {
    std::string path;
    std::string text;
};

struct LoadedModules {
    std::vector<parser::ModuleUnit> modules;
    std::vector<ast::StructDecl> prelude;
    std::map<std::string, SourceFile> sources;
    std::vector<NativeSource> natives;
};

std::string readFile(const std::string& path);

ast::Program parseSource(const std::string& source, const std::string& file);

std::vector<std::filesystem::path> sourceFiles(const std::filesystem::path& directory,
                                               const std::string& extension = ".agn");

class ModuleLoader {
public:
    ModuleLoader(std::vector<PackageLayout> packages, std::filesystem::path stdlib);

    parser::SourceUnit loadMainFile(const std::filesystem::path& file);
    void resolveImports(parser::SourceUnit& unit);
    void loadRootModule();
    void addMainNatives();
    LoadedModules take();

private:
    static constexpr int kStandard = -1;

    struct Location {
        std::filesystem::path directory;
        int package = kStandard;
        std::string relative;
    };

    std::vector<PackageLayout> packages_;
    std::filesystem::path stdlib_;
    LoadedModules result_;
    std::map<std::string, std::string> ids_;
    std::vector<std::pair<std::string, std::string>> chain_;

    void addNatives(const Location& location, const std::string& id);
    void importAll(ast::Program& program, int package);
    Location locate(const std::string& path, int package) const;
    std::vector<std::filesystem::path> moduleFiles(const Location& location) const;
    std::string load(const Location& location, const std::string& path);
    std::string claimId(const Location& location) const;
    parser::SourceUnit parseUnit(const std::filesystem::path& file, const std::string& expected);
    void loadPrelude();
};

} // namespace agn::cli
