// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/version.hpp"

#include <filesystem>
#include <map>
#include <string>

namespace agn::pkg {

std::map<Version, std::string> listVersions(const std::string& url);

void checkout(const std::string& url, const Version& version, const std::string& commit,
              const std::filesystem::path& destination, const std::filesystem::path& temporary);

std::string contentHash(const std::string& data);

} // namespace agn::pkg
