// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/commands.hpp"

#include "pkg/cache.hpp"
#include "pkg/edit.hpp"
#include "pkg/error.hpp"

#include <iostream>
#include <optional>

namespace fs = std::filesystem;

namespace agn::cli {

namespace {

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
