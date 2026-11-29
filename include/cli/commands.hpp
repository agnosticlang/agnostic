// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/project.hpp"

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
    bool locked = false;
    bool offline = false;
    std::string alias;
    std::string path;
};

pkg::ResolveOptions resolveOptions(const Options& options);

int runInit(const Options& options);
int runBuild(const Options& options);
int runRun(const Options& options);
int runAdd(const Options& options);
int runRemove(const Options& options);
int runUpdate(const Options& options);
int runFetch(const Options& options);
int runClean(const Options& options);

} // namespace agn::cli
