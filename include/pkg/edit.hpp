// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/manifest.hpp"

#include <string>

namespace agn::pkg {

std::string addDependency(const std::string& text, const Dependency& dependency, const std::string& file);

std::string removeDependency(const std::string& text, const std::string& name, const std::string& file);

std::string setDependencyVersion(const std::string& text, const std::string& name, const Version& version,
                                 const std::string& file);

} // namespace agn::pkg
