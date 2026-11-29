// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/manifest.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace agn::pkg {

struct Package {
    std::filesystem::path root;
    Manifest manifest;
    std::map<std::string, size_t> dependencies;
};

struct Project {
    std::vector<Package> packages;
};

std::filesystem::path findProjectRoot(const std::filesystem::path& start);

Project loadProject(const std::filesystem::path& root);

} // namespace agn::pkg
