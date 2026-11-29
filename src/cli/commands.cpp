// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/commands.hpp"

#include "cli/compile.hpp"
#include "pkg/cache.hpp"
#include "pkg/edit.hpp"
#include "pkg/error.hpp"
#include "pkg/project.hpp"

#include <cstdlib>
#include <iostream>
#include <optional>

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

pkg::ResolveOptions resolveOptions(const Options& options) {
    pkg::ResolveOptions out;
    out.fetch.offline = options.offline;
    out.locked = options.locked;
    return out;
}

ProjectBuild prepare(const Options& options) {
    ProjectBuild build;
    build.root = pkg::findProjectRoot(fs::current_path());
    auto project = pkg::loadProject(build.root, resolveOptions(options));
    for (auto& package : project.packages) {
        build.request.packages.push_back(
            PackageLayout{package.manifest.name, package.root, package.dependencies, true, {}});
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

struct ManifestFile {
    fs::path root = pkg::findProjectRoot(fs::current_path());
    fs::path path = root / pkg::kManifestName;
    std::string text = pkg::readText(path);

    pkg::Manifest parsed() const { return pkg::parseManifest(text, path.string()); }

    void replace(const std::string& changed, const pkg::ResolveOptions& options) const {
        pkg::writeText(path, changed);
        try {
            pkg::loadProject(root, options);
        } catch (...) {
            pkg::writeText(path, text);
            throw;
        }
    }
};

pkg::Dependency gitRequest(std::string address, const Options& options) {
    pkg::Dependency dependency;
    std::optional<pkg::Version> version;
    auto at = address.rfind('@');
    if (at != std::string::npos) {
        version = pkg::Version::parse(address.substr(at + 1));
        if (version) address.resize(at);
    }
    dependency.git = pkg::normalizeUrl(address);

    pkg::Store store({}, resolveOptions(options).fetch);
    if (!version) {
        auto& available = store.versions(dependency.git);
        if (available.empty()) throw pkg::Error(dependency.git + " has no version tags such as v1.0.0");
        version = available.rbegin()->first;
    }
    dependency.version = *version;
    dependency.name = options.alias.empty()
                          ? pkg::loadManifest(store.get(dependency.git, *version).directory).name
                          : options.alias;
    return dependency;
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

int runAdd(const Options& options) {
    if (options.arguments.empty() == options.path.empty()) {
        throw pkg::Error("pass either a repository URL or --path: agnostic add <url>[@1.2.0] [--as name]");
    }
    ManifestFile manifest;
    pkg::Dependency dependency;
    if (options.path.empty()) {
        dependency = gitRequest(options.arguments.front(), options);
    } else {
        std::error_code ec;
        fs::path target = fs::canonical(options.path, ec);
        if (ec) throw pkg::Error("no folder " + options.path);
        dependency.path = fs::path(options.path).is_absolute() ? target.string()
                                                               : target.lexically_relative(manifest.root).string();
        dependency.name = options.alias.empty() ? pkg::loadManifest(target).name : options.alias;
    }
    if (!pkg::isPackageName(dependency.name)) {
        throw pkg::Error("'" + dependency.name + "' cannot be used in 'import', pick a name with --as");
    }
    manifest.replace(pkg::addDependency(manifest.text, dependency, manifest.path.string()), resolveOptions(options));
    std::cout << "Added '" << dependency.name << "'"
              << (dependency.isGit() ? " " + dependency.version.tag() : "") << "\n";
    return 0;
}

int runRemove(const Options& options) {
    if (options.arguments.empty()) throw pkg::Error("pass the name of a dependency: agnostic remove <name>");
    const std::string& name = options.arguments.front();
    ManifestFile manifest;
    manifest.replace(pkg::removeDependency(manifest.text, name, manifest.path.string()), resolveOptions(options));
    std::cout << "Removed '" << name << "'\n";
    return 0;
}

int runUpdate(const Options& options) {
    ManifestFile manifest;
    auto parsed = manifest.parsed();
    const std::string wanted = options.arguments.empty() ? "" : options.arguments.front();
    auto resolve = resolveOptions(options);
    resolve.fetch.refreshAll = wanted.empty();

    pkg::Store store({}, resolve.fetch);
    std::string text = manifest.text;
    bool matched = false;
    for (auto& dependency : parsed.dependencies) {
        if (!wanted.empty() && dependency.name != wanted) continue;
        matched = true;
        if (!dependency.isGit()) continue;
        std::string url = pkg::normalizeUrl(dependency.git);
        resolve.fetch.refresh.insert(url);
        pkg::Version latest = dependency.version;
        for (auto& [version, commit] : store.versions(url)) {
            if (version.major == dependency.version.major && latest < version) latest = version;
        }
        if (latest == dependency.version) continue;
        text = pkg::setDependencyVersion(text, dependency.name, latest, manifest.path.string());
        std::cout << "Updated '" << dependency.name << "' " << dependency.version.tag() << " -> " << latest.tag()
                  << "\n";
    }
    if (!wanted.empty() && !matched) throw pkg::Error("the project has no dependency '" + wanted + "'");
    manifest.replace(text, resolve);
    return 0;
}

int runFetch(const Options& options) {
    pkg::loadProject(pkg::findProjectRoot(fs::current_path()), resolveOptions(options));
    return 0;
}

int runClean(const Options&) {
    fs::path cache = pkg::cacheDirectory();
    std::cout << (pkg::cleanCache(cache) ? "Cleared " : "Nothing to clear in ") << cache.string() << "\n";
    return 0;
}

} // namespace agn::cli
