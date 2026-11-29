// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/commands.hpp"

#include "cli/compile.hpp"
#include "cli/script.hpp"
#include "pkg/error.hpp"
#include "pkg/temporary.hpp"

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

ProjectBuild prepare(const Options& options, const pkg::TemporaryDirectory& scratch) {
    ProjectBuild build;
    build.root = pkg::findProjectRoot(fs::current_path());
    auto project = pkg::loadProject(build.root, resolveOptions(options));
    for (auto& package : project.packages) {
        build.request.packages.push_back(
            PackageLayout{package.manifest.name, package.root, package.dependencies, true, {}, {}});
    }
    runBuildScripts(project, build.request.packages, build.root / pkg::kManifestName, scratch.path());

    auto files = sourceFiles(build.root);
    std::erase_if(files, [](const fs::path& file) { return file.filename() == kBuildScriptName; });
    for (auto& file : build.request.packages.front().generated[""]) {
        if (file.extension() == ".agn") files.push_back(file);
    }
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

pkg::ResolveOptions resolveOptions(const Options& options) {
    pkg::ResolveOptions out;
    out.fetch.offline = options.offline;
    out.locked = options.locked;
    return out;
}

int runBuild(const Options& options) {
    pkg::TemporaryDirectory scratch;
    return compile(prepare(options, scratch).request);
}

int runRun(const Options& options) {
    if (options.targetOs != "linux") throw pkg::Error("'run' can only run programs built for linux");
    pkg::TemporaryDirectory scratch;
    auto build = prepare(options, scratch);
    if (build.request.mainFiles.empty()) throw pkg::Error("a library cannot be run");
    build.request.output = scratch.path() / "program";
    build.request.quiet = true;
    int status = compile(build.request);
    return status == 0 ? execute(build.request.output, options.programArguments) : status;
}

} // namespace agn::cli
