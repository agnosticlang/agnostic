// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include <stdexcept>

namespace agn::pkg {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

} // namespace agn::pkg
