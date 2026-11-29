// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/version.hpp"

#include <map>
#include <string>
#include <utility>

namespace agn::pkg {

inline constexpr const char* kLockName = "agnostic.lock";

struct LockedPackage {
    std::string name;
    std::string commit;
    bool selected = true;
    bool build = false;
};

using Lock = std::map<std::pair<std::string, Version>, LockedPackage>;

Lock parseLock(const std::string& text, const std::string& file);

std::string formatLock(const Lock& lock);

} // namespace agn::pkg
