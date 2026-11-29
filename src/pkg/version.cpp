// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/version.hpp"

#include <cctype>

namespace agn::pkg {

std::string Version::text() const {
    return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
}

std::optional<Version> Version::parse(const std::string& text) {
    uint64_t parts[3] = {};
    size_t pos = 0;
    for (int i = 0; i < 3; i++) {
        size_t start = pos;
        while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) pos++;
        size_t length = pos - start;
        if (length == 0 || length > 9 || (length > 1 && text[start] == '0')) return std::nullopt;
        parts[i] = std::stoull(text.substr(start, length));
        if (i < 2 && (pos >= text.size() || text[pos++] != '.')) return std::nullopt;
    }
    if (pos != text.size()) return std::nullopt;
    return Version{parts[0], parts[1], parts[2]};
}

} // namespace agn::pkg
