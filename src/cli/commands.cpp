// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/commands.hpp"

#include "cli/compile.hpp"
#include "pkg/error.hpp"
#include "pkg/project.hpp"

#include <cstdlib>
#include <iostream>

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace fs = std::filesystem;

namespace agn::cli {

namespace {

struct ProjectBuild {
    CompileRequest request;
    fs::path root;
};

ProjectBuild prepare(const Options& options) {
    ProjectBuild build;
    build.root = pkg::findProjectRoot(fs::current_path());
    auto project = pkg::loadProject(build.root);
    for (auto& package : project.packages) {
        build.request.packages.push_back(
            PackageLayout{package.manifest.name, package.root, package.dependencies, true});
    }

    auto files = sourceFiles(build.root);
    std::erase_if(files, [](const fs::path& file) { return file.filename() == "build.agn"; });
    if (files.empty()) throw pkg::Error("no .agn files in " + build.root.string());
    auto first = parseSource(readFile(files.front().string()), files.front().string());
    if (first.package == "main") build.request.mainFiles = files;

    build.request.backend = options.backend;
    build.request.targetOs = options.targetOs;
    build.request.output = options.output.empty()
                               ? build.root / project.packages.front().manifest.name
                               : fs::path(options.output);
    return build;
}

int execute(const fs::path& program, const std::vector<std::string>& arguments) {
    std::vector<std::string> all = {program.string()};
    all.insert(all.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (auto& argument : all) argv.push_back(argument.data());
    argv.push_back(nullptr);

    pid_t pid;
    if (posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0) {
        throw pkg::Error("could not run " + program.string());
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return WEXITSTATUS(status);
}

} // namespace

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

int runBuild(const Options& options) { return compile(prepare(options).request); }

int runRun(const Options& options) {
    if (options.targetOs != "linux") throw pkg::Error("'run' can only run programs built for linux");
    auto build = prepare(options);
    if (build.request.mainFiles.empty()) throw pkg::Error("a library cannot be run");

    std::string pattern = (fs::temp_directory_path() / "agnostic-run-XXXXXX").string();
    if (!mkdtemp(pattern.data())) throw pkg::Error("could not create a temporary directory");
    fs::path directory = pattern;
    build.request.output = directory / "program";
    build.request.quiet = true;
    int status = compile(build.request);
    if (status == 0) status = execute(build.request.output, options.programArguments);
    std::error_code ec;
    fs::remove_all(directory, ec);
    return status;
}

} // namespace agn::cli
