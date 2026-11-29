// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/script.hpp"

#include "cli/compile.hpp"
#include "pkg/error.hpp"
#include "pkg/toml.hpp"

#include <cctype>
#include <iostream>
#include <sstream>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace fs = std::filesystem;

namespace agn::cli {

namespace {

[[noreturn]] void fail(const PackageLayout& package, const std::string& message) {
    throw pkg::Error("the build script of '" + package.name + "' " + message);
}

void execute(const PackageLayout& package, const fs::path& program, const fs::path& output, const fs::path& log) {
    std::string name = program.string();
    std::string directory = output.string();
    char* argv[] = {name.data(), directory.data(), nullptr};

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_addchdir_np(&actions, package.root.c_str());
    pid_t pid;
    int error = posix_spawn(&pid, argv[0], &actions, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    if (error != 0) fail(package, "could not be started");

    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFSIGNALED(status)) fail(package, "was stopped by signal " + std::to_string(WTERMSIG(status)));
    if (WEXITSTATUS(status) != 0) fail(package, "failed with exit code " + std::to_string(WEXITSTATUS(status)));
}

bool isRelativeModule(const std::string& path) {
    for (auto& part : fs::path(path)) {
        std::string name = part.string();
        if (name.empty() || name == "." || name == "..") return false;
    }
    return !path.empty() && path.front() != '/';
}

void addFile(PackageLayout& package, const std::string& value, const fs::path& output) {
    auto colon = value.find(':');
    if (colon == std::string::npos) fail(package, "printed 'agn:file=" + value + "', expected <module>:<file>");
    std::string module = value.substr(0, colon);
    std::string file = value.substr(colon + 1);
    if (module == ".") module.clear();
    else if (!isRelativeModule(module)) fail(package, "named the invalid module folder '" + module + "'");
    fs::path path = output / file;
    auto extension = path.extension();
    if (file.empty() || file.find('/') != std::string::npos || (extension != ".agn" && extension != ".cpp")) {
        fail(package, "must name a .agn or .cpp file in its output folder, not '" + file + "'");
    }
    if (!fs::is_regular_file(path)) fail(package, "did not create the file '" + file + "'");
    package.generated[module].push_back(path);
}

void apply(PackageLayout& package, const std::string& line, const fs::path& output) {
    if (line.rfind("agn:", 0) != 0) {
        std::cerr << line << "\n";
        return;
    }
    auto equals = line.find('=');
    std::string key = line.substr(4, equals == std::string::npos ? std::string::npos : equals - 4);
    std::string value = equals == std::string::npos ? "" : line.substr(equals + 1);
    if (key == "cxx-flag" && !value.empty()) package.cxxFlags.push_back(value);
    else if (key == "define" && !value.empty()) package.cxxFlags.push_back("-D" + value);
    else if (key == "file") addFile(package, value, output);
    else fail(package, "printed the unknown instruction '" + line + "'");
}

std::string permissionHint(const pkg::Project& project, size_t index, const fs::path& manifest) {
    std::string entry;
    for (auto& [alias, target] : project.packages.front().dependencies) {
        if (target == index) entry = alias;
    }
    if (entry.empty()) entry = project.packages[index].git;
    std::string message = "'" + project.packages[index].manifest.name + "' has a build script (" + kBuildScriptName +
                          "), a program that runs on this machine with your rights. ";
    if (entry.empty()) {
        return message + "To allow it, add the package to [dependencies] of " + manifest.string() +
               " and its name to 'allow-build'";
    }
    return message + "To allow it, add " + pkg::toml::quote(entry) + " to 'allow-build' in [package] of " +
           manifest.string();
}

} // namespace

void runBuildScript(PackageLayout& package, const fs::path& work) {
    const fs::path program = work / "script";
    const fs::path output = work / "out";
    const fs::path log = work / "stdout";
    fs::create_directories(output);

    CompileRequest request;
    request.mainFiles = {package.root / kBuildScriptName};
    request.packages = {PackageLayout{package.name, package.root, {}, false, {}, {}}};
    request.output = program;
    request.quiet = true;
    if (compile(request) != 0) fail(package, "did not compile");

    execute(package, program, output, log);
    std::istringstream lines(readFile(log.string()));
    for (std::string line; std::getline(lines, line);) apply(package, line, output);
}

void runBuildScripts(const pkg::Project& project, std::vector<PackageLayout>& layouts, const fs::path& manifest,
                     const fs::path& work) {
    std::vector<size_t> scripted;
    for (size_t i = 0; i < project.packages.size(); i++) {
        if (!fs::exists(project.packages[i].root / kBuildScriptName)) continue;
        if (!project.packages[i].scriptAllowed) throw pkg::Error(permissionHint(project, i, manifest));
        scripted.push_back(i);
    }
    for (size_t index : scripted) runBuildScript(layouts[index], work / std::to_string(index));
}

} // namespace agn::cli
