// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "cli/modules.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace agn::cli {

struct CompileRequest {
    std::vector<std::filesystem::path> mainFiles;
    std::vector<PackageLayout> packages;
    std::string backend = "llvm";
    std::string targetOs = "linux";
    std::filesystem::path output;
    bool compileOnly = false;
    bool quiet = false;
};

void initializeToolchain(const char* argv0);

bool runTool(const std::vector<std::string>& args, const std::string& stdoutFile = "");

int compile(const CompileRequest& request);

} // namespace agn::cli
