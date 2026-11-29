// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string>

namespace agn::pkg {

struct Version {
    uint64_t major = 0;
    uint64_t minor = 0;
    uint64_t patch = 0;

    auto operator<=>(const Version&) const = default;
    std::string text() const;
    std::string tag() const { return "v" + text(); }

    static std::optional<Version> parse(const std::string& text);
};

} // namespace agn::pkg
