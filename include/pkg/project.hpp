// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/manifest.hpp"
#include "pkg/store.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace agn::pkg {

struct Package {
    std::filesystem::path root;
    Manifest manifest;
    std::string git;
    std::map<std::string, size_t> dependencies;
    bool scriptAllowed = false;
};

struct Project {
    std::vector<Package> packages;
};

struct ResolveOptions {
    FetchOptions fetch;
    bool locked = false;
};

std::string normalizeUrl(std::string url);

std::filesystem::path findProjectRoot(const std::filesystem::path& start);

/** Resolves the dependency graph of the project in root, downloads what is missing, and updates the lock file. */
Project loadProject(const std::filesystem::path& root, const ResolveOptions& options = {});

} // namespace agn::pkg
