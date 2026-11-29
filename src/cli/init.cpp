// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/commands.hpp"

#include "cli/modules.hpp"
#include "pkg/error.hpp"
#include "pkg/manifest.hpp"

#include <iostream>

namespace fs = std::filesystem;

namespace agn::cli {

int runInit(const Options& options) {
    fs::path root = fs::current_path();
    std::string name = options.arguments.empty() ? root.filename().string() : options.arguments.front();
    if (!pkg::isPackageName(name)) {
        throw pkg::Error("'" + name + "' cannot be a package name, pass one with letters, digits, and '_': " +
                         "agnostic init <name>");
    }
    if (fs::exists(root / pkg::kManifestName)) {
        throw pkg::Error(std::string(pkg::kManifestName) + " already exists here");
    }
    fs::path source = root / (options.library ? name + ".agn" : "main.agn");
    pkg::writeText(root / pkg::kManifestName,
                   "[package]\nname = \"" + name + "\"\nversion = \"0.1.0\"\n\n[dependencies]\n");
    if (sourceFiles(root).empty()) {
        pkg::writeText(source, options.library
                                   ? "package " + name + "\n\npub func Hello() -> string {\n    return \"hello\"\n}\n"
                                   : "package main\n\nimport \"stdio\"\n\nfunc main() {\n"
                                     "    stdio.PrintlnStr(\"hello\")\n}\n");
    }
    std::cout << "Created " << (options.library ? "library" : "program") << " '" << name << "'\n";
    return 0;
}

} // namespace agn::cli
