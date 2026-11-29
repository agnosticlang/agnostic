// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace agn::pkg {

std::filesystem::path cacheDirectory();

std::filesystem::path makeTemporaryDirectory(const std::filesystem::path& parent);

void pruneOldest(const std::filesystem::path& directory, uintmax_t limit);

bool cleanCache(const std::filesystem::path& cache);

} // namespace agn::pkg
