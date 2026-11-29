// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/modules.hpp"

#include "cli/script.hpp"

#include "lexer/lexer.hpp"
#include "parser/parser.hpp"
#include "pkg/error.hpp"
#include "pkg/manifest.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace agn::cli {

std::string readFile(const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        std::cerr << "error: could not read file: " << path << "\n";
        std::exit(1);
    }
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

ast::Program parseSource(const std::string& source, const std::string& file) {
    lexer::Lexer lexer(source, file);
    auto tokens = lexer.tokenize();
    parser::Parser parser(tokens, file, source);
    return parser.parse();
}

std::vector<fs::path> sourceFiles(const fs::path& directory, const std::string& extension) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (auto& entry : fs::directory_iterator(directory, ec)) {
        if (entry.path().extension() == extension && !entry.is_directory()) files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

namespace {

bool isModulePath(const std::string& path) {
    bool segmentStart = true;
    for (char c : path) {
        auto byte = static_cast<unsigned char>(c);
        if (c == '/' && !segmentStart) {
            segmentStart = true;
            continue;
        }
        if (!(std::isalpha(byte) || c == '_' || (!segmentStart && std::isdigit(byte)))) return false;
        segmentStart = false;
    }
    return !segmentStart;
}

bool holdsSources(const fs::path& directory) { return !sourceFiles(directory).empty(); }

std::vector<fs::path> generatedFiles(const PackageLayout& package, const std::string& relative,
                                     const std::string& extension) {
    std::vector<fs::path> files;
    auto found = package.generated.find(relative);
    if (found == package.generated.end()) return files;
    for (auto& file : found->second) {
        if (file.extension() == extension) files.push_back(file);
    }
    return files;
}

std::string dotted(std::string path) {
    std::replace(path.begin(), path.end(), '/', '.');
    return path;
}

} // namespace

ModuleLoader::ModuleLoader(std::vector<PackageLayout> packages, fs::path stdlib)
    : packages_(std::move(packages)), stdlib_(std::move(stdlib)) {
    loadPrelude();
}

void ModuleLoader::loadPrelude() {
    auto files = sourceFiles(stdlib_ / "result");
    if (files.empty()) throw pkg::Error("could not find builtin stdlib module 'result'");
    for (auto& file : files) {
        auto program = parseSource(readFile(file.string()), file.string());
        for (auto& s : program.structs) {
            s.isExported = true;
            result_.prelude.push_back(std::move(s));
        }
    }
}

parser::SourceUnit ModuleLoader::parseUnit(const fs::path& file, const std::string& expected) {
    std::string text = readFile(file.string());
    auto program = parseSource(text, file.string());
    if (!expected.empty() && program.package != expected) {
        throw pkg::Error(file.string() + " declares 'package " + program.package +
                         "', files in this folder must declare 'package " + expected + "'");
    }
    result_.sources[file.string()] = SourceFile{file.string(), std::move(text)};
    return parser::SourceUnit{file.string(), std::move(program)};
}

parser::SourceUnit ModuleLoader::loadMainFile(const fs::path& file) {
    return parseUnit(file, packages_.front().isProject ? "main" : "");
}

void ModuleLoader::addMainNatives() {
    addNatives(Location{packages_.front().root, 0, ""}, "");
}

void ModuleLoader::addNatives(const Location& location, const std::string& id) {
    auto package = static_cast<size_t>(location.package);
    auto files = sourceFiles(location.directory, ".cpp");
    auto generated = generatedFiles(packages_[package], location.relative, ".cpp");
    files.insert(files.end(), generated.begin(), generated.end());
    for (auto& file : files) result_.natives.push_back(NativeSource{file, id, package});
}

void ModuleLoader::resolveImports(parser::SourceUnit& unit) { importAll(unit.program, 0); }

void ModuleLoader::loadRootModule() {
    load(Location{packages_.front().root, 0, ""}, packages_.front().name);
}

LoadedModules ModuleLoader::take() { return std::move(result_); }

void ModuleLoader::importAll(ast::Program& program, int package) {
    for (auto& import : program.imports) {
        if (!isModulePath(import.path)) {
            throw pkg::Error("'" + import.path + "' is not a module path, write names separated by '/'");
        }
        import.module = load(locate(import.path, package), import.path);
    }
}

ModuleLoader::Location ModuleLoader::locate(const std::string& path, int package) const {
    if (package != kStandard) {
        const PackageLayout& from = packages_[static_cast<size_t>(package)];
        auto slash = path.find('/');
        std::string first = path.substr(0, slash);
        auto dependency = from.dependencies.find(first);
        if (dependency != from.dependencies.end()) {
            const PackageLayout& target = packages_[dependency->second];
            if (holdsSources(stdlib_ / first)) {
                throw pkg::Error("dependency '" + first + "' has the name of a standard library module, rename it");
            }
            if (holdsSources(from.root / first) && !fs::equivalent(from.root / first, target.root)) {
                throw pkg::Error("'" + first + "' is both a dependency and a folder of package '" + from.name +
                                 "', rename one of them");
            }
            std::string relative = slash == std::string::npos ? "" : path.substr(slash + 1);
            return Location{relative.empty() ? target.root : target.root / relative,
                            static_cast<int>(dependency->second), relative};
        }
        bool local = holdsSources(from.root / path) || !generatedFiles(from, path, ".agn").empty();
        bool standard = holdsSources(stdlib_ / path);
        if (local && standard && !fs::equivalent(from.root / path, stdlib_ / path)) {
            throw pkg::Error("module '" + path +
                             "' is both in the project and in the standard library, rename the project folder");
        }
        if (local) {
            if (from.isProject && fs::exists(from.root / path / pkg::kManifestName)) {
                throw pkg::Error("'" + path + "' is a separate package, add it to [dependencies] of '" + from.name +
                                 "'");
            }
            return Location{from.root / path, package, path};
        }
        if (!standard && fs::exists(from.root / (path + ".agn"))) {
            throw pkg::Error("could not find module '" + path + "': a module is a folder, move '" + path +
                             ".agn' into '" + path + "/'");
        }
    }
    if (!holdsSources(stdlib_ / path)) throw pkg::Error("could not find module '" + path + "'");
    return Location{stdlib_ / path, kStandard, path};
}

std::vector<fs::path> ModuleLoader::moduleFiles(const Location& location) const {
    auto files = sourceFiles(location.directory);
    if (location.package == kStandard) return files;
    const PackageLayout& package = packages_[static_cast<size_t>(location.package)];
    if (location.relative.empty() && package.isProject) {
        std::erase_if(files, [](const fs::path& file) { return file.filename() == kBuildScriptName; });
    }
    auto generated = generatedFiles(package, location.relative, ".agn");
    files.insert(files.end(), generated.begin(), generated.end());
    return files;
}

std::string ModuleLoader::claimId(const Location& location) const {
    if (location.package == kStandard) return dotted(location.relative);
    std::string preferred = dotted(location.relative);
    if (location.package != 0 || preferred.empty()) {
        const std::string& name = packages_[static_cast<size_t>(location.package)].name;
        preferred = preferred.empty() ? name : name + "." + preferred;
    }
    std::set<std::string> taken = {"stdio", "os", "string", "math", "result"};
    for (auto& [directory, id] : ids_) taken.insert(id);
    std::string id = preferred;
    for (int suffix = 2; taken.count(id); suffix++) id = preferred + "_" + std::to_string(suffix);
    return id;
}

std::string ModuleLoader::load(const Location& location, const std::string& path) {
    std::string key = fs::weakly_canonical(location.directory).string();
    auto active = std::find_if(chain_.begin(), chain_.end(), [&](auto& entry) { return entry.first == key; });
    if (active != chain_.end()) {
        std::string cycle;
        for (auto it = active; it != chain_.end(); ++it) cycle += it->second + " -> ";
        throw pkg::Error("import cycle: " + cycle + path);
    }
    auto known = ids_.find(key);
    if (known != ids_.end()) return known->second;

    auto files = moduleFiles(location);
    if (files.empty()) throw pkg::Error("could not find module '" + path + "'");
    std::string id = claimId(location);
    ids_.emplace(key, id);

    bool packageRoot = location.package != kStandard && location.relative.empty();
    std::string expected = packageRoot ? packages_[static_cast<size_t>(location.package)].name
                                       : path.substr(path.rfind('/') + 1);

    parser::ModuleUnit module;
    module.id = id;
    chain_.emplace_back(key, path);
    for (auto& file : files) {
        auto unit = parseUnit(file, expected);
        importAll(unit.program, location.package);
        module.files.push_back(std::move(unit));
    }
    chain_.pop_back();
    if (location.package != kStandard) addNatives(location, id);
    result_.modules.push_back(std::move(module));
    return id;
}

} // namespace agn::cli
