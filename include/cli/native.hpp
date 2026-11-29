// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "cli/modules.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace agn::cli {

std::vector<std::string> compileNative(const std::vector<NativeSource>& sources,
                                       const std::vector<PackageLayout>& packages, const std::string& targetOs,
                                       const std::filesystem::path& headers, const std::filesystem::path& work);

} // namespace agn::cli
