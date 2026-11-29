// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/temporary.hpp"

#include "pkg/error.hpp"

#include <string>

#include <stdlib.h>

namespace agn::pkg {

TemporaryDirectory::TemporaryDirectory(const std::filesystem::path& parent) {
    std::filesystem::create_directories(parent);
    std::string pattern = (parent / "agnostic-XXXXXX").string();
    if (!mkdtemp(pattern.data())) throw Error("could not create a temporary folder in " + parent.string());
    path_ = pattern;
}

TemporaryDirectory::~TemporaryDirectory() {
    std::error_code ec;
    if (!keep_) std::filesystem::remove_all(path_, ec);
}

} // namespace agn::pkg
