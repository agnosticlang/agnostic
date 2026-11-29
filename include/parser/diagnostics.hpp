// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include <cstddef>
#include <string>

namespace agn::parser {

struct TypeError {
    std::string message;
    std::string location;
    size_t line = 0;
    size_t column = 0;
    std::string module;
};

} // namespace agn::parser
