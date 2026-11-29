// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/modules.hpp"

#include "lexer/lexer.hpp"
#include "parser/parser.hpp"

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

namespace {

[[noreturn]] void fail(const std::string& message) {
    std::cerr << "error: " << message << "\n";
    std::exit(1);
}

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

std::vector<fs::path> sourceFiles(const fs::path& directory) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (auto& entry : fs::directory_iterator(directory, ec)) {
        if (entry.path().extension() == ".agn" && !entry.is_directory()) files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

struct Loader {
    fs::path root;
    fs::path stdlib;
    LoadedModules result;
    std::set<std::string> loaded;
    std::vector<std::string> chain;

    std::vector<fs::path> locate(const std::string& path) {
        auto local = sourceFiles(root / path);
        auto standard = sourceFiles(stdlib / path);
        if (!local.empty() && !standard.empty() && !fs::equivalent(root / path, stdlib / path)) {
            fail("module '" + path + "' is both in the project and in the standard library, rename the project folder");
        }
        if (!local.empty()) return local;
        if (!standard.empty()) return standard;
        if (fs::exists(root / (path + ".agn"))) {
            fail("could not find module '" + path + "': a module is a folder, move '" + path + ".agn' into '" + path +
                 "/'");
        }
        fail("could not find module '" + path + "'");
    }

    void importAll(const ast::Program& program) {
        for (auto& import : program.imports) load(import.path);
    }

    void load(const std::string& path) {
        if (std::find(chain.begin(), chain.end(), path) != chain.end()) {
            std::string cycle;
            for (auto it = std::find(chain.begin(), chain.end(), path); it != chain.end(); ++it) cycle += *it + " -> ";
            fail("import cycle: " + cycle + path);
        }
        if (loaded.count(path)) return;
        if (!isModulePath(path)) fail("'" + path + "' is not a module path, write names separated by '/'");
        loaded.insert(path);

        std::string name = path.substr(path.rfind('/') + 1);
        parser::ModuleUnit module;
        module.id = path;
        std::replace(module.id.begin(), module.id.end(), '/', '.');

        chain.push_back(path);
        for (auto& file : locate(path)) {
            std::string text = readFile(file.string());
            auto program = parseSource(text, file.string());
            if (program.package != name) {
                fail(file.string() + " declares 'package " + program.package + "', files in this folder must declare " +
                     "'package " + name + "'");
            }
            importAll(program);
            result.sources[file.string()] = SourceFile{file.string(), std::move(text)};
            module.files.push_back(parser::SourceUnit{file.string(), std::move(program)});
        }
        chain.pop_back();
        result.modules.push_back(std::move(module));
    }

    void loadPrelude() {
        auto files = sourceFiles(stdlib / "result");
        if (files.empty()) fail("could not find builtin stdlib module 'result'");
        for (auto& file : files) {
            auto program = parseSource(readFile(file.string()), file.string());
            for (auto& s : program.structs) {
                s.isExported = true;
                result.prelude.push_back(std::move(s));
            }
        }
    }
};

} // namespace

LoadedModules loadModules(const ast::Program& main, const fs::path& root, const fs::path& stdlib) {
    Loader loader{root, stdlib, {}, {}, {}};
    loader.loadPrelude();
    loader.importAll(main);
    return std::move(loader.result);
}

} // namespace agn::cli
