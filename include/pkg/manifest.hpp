// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/version.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace agn::pkg {

inline constexpr const char* kManifestName = "agnostic.toml";

struct Dependency {
    std::string name;
    std::string git;
    std::string path;
    Version version;

    bool isGit() const { return !git.empty(); }
};

struct Manifest {
    std::string name;
    Version version;
    std::vector<Dependency> dependencies;
    std::vector<std::string> allowBuild;
};

bool isPackageName(const std::string& name);

Manifest parseManifest(const std::string& text, const std::string& file);

Manifest loadManifest(const std::filesystem::path& directory);

std::string readText(const std::filesystem::path& file);

void writeText(const std::filesystem::path& file, const std::string& text);

} // namespace agn::pkg
