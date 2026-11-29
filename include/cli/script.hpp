// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "cli/modules.hpp"

#include <filesystem>

namespace agn::cli {

inline constexpr const char* kBuildScriptName = "build.agn";

void runBuildScript(PackageLayout& package, const std::filesystem::path& work);

} // namespace agn::cli
