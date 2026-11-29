// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "cli/modules.hpp"
#include "parser/diagnostics.hpp"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace agn::cli {

/** For each source file, the module names the compiler uses and the way that file writes them. */
using ModuleNames = std::map<std::string, std::vector<std::pair<std::string, std::string>>>;

ModuleNames moduleNames(const std::vector<parser::SourceUnit>& main, const std::vector<parser::ModuleUnit>& modules);

void reportErrors(const std::string& summary, const std::vector<parser::TypeError>& errors,
                  const std::map<std::string, SourceFile>& sources, const ModuleNames& names);

} // namespace agn::cli
