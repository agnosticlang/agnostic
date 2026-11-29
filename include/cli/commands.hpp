// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include <string>
#include <vector>

namespace agn::cli {

struct Options {
    std::string backend = "llvm";
    std::string targetOs = "linux";
    std::string output;
    std::vector<std::string> arguments;
    std::vector<std::string> programArguments;
    bool library = false;
};

int runInit(const Options& options);
int runBuild(const Options& options);
int runRun(const Options& options);

} // namespace agn::cli
