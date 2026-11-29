// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/project.hpp"

#include "pkg/error.hpp"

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

namespace {

struct Graph {
    Project project;
    std::map<std::string, size_t> byDirectory;

    size_t add(const fs::path& directory, Manifest manifest) {
        std::string key = directory.string();
        auto found = byDirectory.find(key);
        if (found != byDirectory.end()) return found->second;
        size_t index = project.packages.size();
        byDirectory.emplace(key, index);
        project.packages.push_back(Package{directory, std::move(manifest), {}});

        for (auto& dependency : project.packages[index].manifest.dependencies) {
            Dependency wanted = dependency;
            size_t target = resolve(directory, wanted);
            project.packages[index].dependencies.emplace(wanted.name, target);
        }
        return index;
    }

    size_t resolve(const fs::path& from, const Dependency& dependency) {
        if (dependency.isGit()) throw Error("dependency '" + dependency.name + "': git dependencies are not supported");
        std::error_code ec;
        fs::path directory = fs::canonical(from / dependency.path, ec);
        if (ec) throw Error("dependency '" + dependency.name + "': no folder " + (from / dependency.path).string());
        return add(directory, loadManifest(directory));
    }
};

} // namespace

Project loadProject(const fs::path& root) {
    Graph graph;
    graph.add(fs::canonical(root), loadManifest(root));
    return std::move(graph.project);
}

} // namespace agn::pkg
