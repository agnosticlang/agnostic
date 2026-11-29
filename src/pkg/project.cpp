// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/project.hpp"

#include "pkg/error.hpp"

#include <deque>
#include <set>

namespace fs = std::filesystem;

namespace agn::pkg {

fs::path findProjectRoot(const fs::path& start) {
    for (fs::path directory = fs::canonical(start);; directory = directory.parent_path()) {
        if (fs::exists(directory / kManifestName)) return directory;
        if (directory == directory.parent_path()) break;
    }
    throw Error("no " + std::string(kManifestName) + " in " + start.string() +
                " or its parent folders, run 'agnostic init' to create a project");
}

std::string normalizeUrl(std::string url) {
    while (url.size() > 1 && url.back() == '/') url.pop_back();
    bool known = url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0 || url.rfind("file://", 0) == 0 ||
                 url.rfind("/", 0) == 0;
    if (!known) {
        throw Error("unsupported repository address '" + url +
                    "': use an https:// URL (file:// and absolute paths work for local repositories, SSH is not "
                    "supported)");
    }
    return url;
}

namespace {

bool isRemote(const std::string& url) { return url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0; }

struct Origin {
    std::string git;
    fs::path checkout;
};

fs::path pathDependency(const fs::path& from, const Origin& origin, const Dependency& dependency) {
    std::error_code ec;
    fs::path directory = fs::canonical(from / dependency.path, ec);
    if (ec) throw Error("dependency '" + dependency.name + "': no folder " + (from / dependency.path).string());
    if (!origin.git.empty()) {
        fs::path relative = directory.lexically_relative(fs::canonical(origin.checkout));
        if (relative.empty() || *relative.begin() == "..") {
            throw Error("dependency '" + dependency.name + "' of " + origin.git +
                        " points outside of its repository");
        }
    }
    return directory;
}

std::string gitDependency(const Origin& origin, const Dependency& dependency) {
    std::string url = normalizeUrl(dependency.git);
    if (isRemote(origin.git) && !isRemote(url)) {
        throw Error("dependency '" + dependency.name + "' of " + origin.git + " points to a local repository");
    }
    return url;
}

void allowScripts(Project& project, const fs::path& manifest) {
    Package& root = project.packages.front();
    root.scriptAllowed = true;
    for (auto& entry : root.manifest.allowBuild) {
        bool matched = false;
        auto alias = root.dependencies.find(entry);
        if (alias != root.dependencies.end()) {
            project.packages[alias->second].scriptAllowed = true;
            matched = true;
        }
        std::string url = entry;
        while (url.size() > 1 && url.back() == '/') url.pop_back();
        for (auto& package : project.packages) {
            if (package.git.empty() || package.git != url) continue;
            package.scriptAllowed = true;
            matched = true;
        }
        if (!matched) {
            throw Error(manifest.string() + ": 'allow-build' names '" + entry +
                        "', which is neither a dependency of this project nor the URL of a package it uses");
        }
    }
}

class Resolution {
public:
    explicit Resolution(Store& store) : store_(store) {}

    void selectVersions(const fs::path& root, const Manifest& manifest) {
        require(root, manifest, Origin{});
        while (!pending_.empty()) {
            auto [url, version] = pending_.front();
            pending_.pop_front();
            Checkout checkout = store_.get(url, version);
            Manifest found = loadManifest(checkout.directory);
            if (found.version != version) {
                throw Error("tag " + version.tag() + " of " + url + " has version " + found.version.text() +
                            " in its " + kManifestName);
            }
            visited_[{url, version}] = LockedPackage{found.name, checkout.commit, false};
            require(checkout.directory, found, Origin{url, checkout.directory});
        }
    }

    Project build(const fs::path& root, Manifest manifest) {
        add(root, std::move(manifest), Origin{});
        return std::move(project_);
    }

    Lock lock() const { return visited_; }

private:
    Store& store_;
    std::map<std::string, Version> selected_;
    std::map<std::string, std::pair<Version, std::string>> first_;
    std::deque<std::pair<std::string, Version>> pending_;
    std::set<std::pair<std::string, Version>> queued_;
    std::set<fs::path> scanned_;
    Lock visited_;
    Project project_;
    std::map<fs::path, size_t> byDirectory_;

    void require(const fs::path& directory, const Manifest& manifest, const Origin& origin) {
        if (!scanned_.insert(directory).second) return;
        for (auto& dependency : manifest.dependencies) {
            if (!dependency.isGit()) {
                fs::path target = pathDependency(directory, origin, dependency);
                require(target, loadManifest(target), origin);
                continue;
            }
            std::string url = gitDependency(origin, dependency);
            const Version& version = dependency.version;
            auto [earlier, isNew] = first_.emplace(url, std::make_pair(version, manifest.name));
            if (!isNew && earlier->second.first.major != version.major) {
                throw Error(url + " is required in two major versions: " + earlier->second.first.text() + " by '" +
                            earlier->second.second + "' and " + version.text() + " by '" + manifest.name + "'");
            }
            auto [selected, added] = selected_.emplace(url, version);
            if (!added && selected->second < version) selected->second = version;
            if (queued_.emplace(url, version).second) pending_.emplace_back(url, version);
        }
    }

    size_t add(const fs::path& directory, Manifest manifest, const Origin& origin) {
        auto found = byDirectory_.find(directory);
        if (found != byDirectory_.end()) return found->second;
        size_t index = project_.packages.size();
        byDirectory_.emplace(directory, index);
        project_.packages.push_back(Package{directory, manifest, origin.git, {}});

        for (auto& dependency : manifest.dependencies) {
            size_t target;
            if (dependency.isGit()) {
                std::string url = gitDependency(origin, dependency);
                Version version = selected_.at(url);
                visited_.at({url, version}).selected = true;
                Checkout checkout = store_.get(url, version);
                target = add(checkout.directory, loadManifest(checkout.directory), Origin{url, checkout.directory});
            } else {
                fs::path path = pathDependency(directory, origin, dependency);
                target = add(path, loadManifest(path), origin);
            }
            project_.packages[index].dependencies.emplace(dependency.name, target);
        }
        return index;
    }
};

} // namespace

Project loadProject(const fs::path& root, const ResolveOptions& options) {
    fs::path directory = fs::canonical(root);
    fs::path lockFile = directory / kLockName;
    bool hasLock = fs::exists(lockFile);
    std::string before = hasLock ? readText(lockFile) : "";

    Manifest manifest = loadManifest(directory);
    Store store(hasLock ? parseLock(before, lockFile.string()) : Lock{}, options.fetch);
    Resolution resolution(store);
    resolution.selectVersions(directory, manifest);
    Project project = resolution.build(directory, std::move(manifest));

    allowScripts(project, directory / kManifestName);

    Lock lock = resolution.lock();
    for (auto& package : project.packages) {
        if (package.git.empty() || !package.scriptAllowed || !fs::exists(package.root / "build.agn")) continue;
        lock.at({package.git, package.manifest.version}).build = true;
    }
    std::string after = lock.empty() ? "" : formatLock(lock);
    if (after != before || (lock.empty() && hasLock)) {
        if (options.locked) {
            throw Error(std::string(kLockName) + " does not match the manifests, run 'agnostic fetch' without --locked");
        }
        if (lock.empty()) fs::remove(lockFile);
        else writeText(lockFile, after);
    }
    return project;
}

} // namespace agn::pkg
