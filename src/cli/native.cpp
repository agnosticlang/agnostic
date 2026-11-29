// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/native.hpp"

#include "ast/ast.hpp"
#include "cli/compile.hpp"
#include "pkg/error.hpp"

#include <cstdlib>

namespace fs = std::filesystem;

namespace agn::cli {

namespace {

std::string compiler() {
    const char* chosen = std::getenv("AGNOSTIC_CXX");
    return chosen && *chosen ? chosen : "clang++";
}

std::vector<std::string> targetFlags(const std::string& targetOs) {
    if (targetOs == "windows") return {"--target=x86_64-pc-windows-msvc", "-mno-stack-arg-probe"};
    std::string triple = targetOs == "linux"     ? "x86_64-unknown-linux-gnu"
                         : targetOs == "freebsd" ? "x86_64-unknown-freebsd"
                                                 : "x86_64-unknown-hurd-gnu";
    return {"--target=" + triple, "-fno-pic", "-fno-pie"};
}

} // namespace

std::vector<std::string> compileNative(const std::vector<NativeSource>& sources,
                                       const std::vector<PackageLayout>& packages, const std::string& targetOs,
                                       const fs::path& headers, const fs::path& work) {
    std::vector<std::string> objects;
    for (auto& source : sources) {
        const PackageLayout& package = packages[source.package];
        std::vector<std::string> command = {compiler()};
        auto target = targetFlags(targetOs);
        command.insert(command.end(), target.begin(), target.end());
        command.insert(command.end(),
                       {"-std=c++20", "-O2", "-ffreestanding", "-nostdlibinc", "-nostdinc++", "-fno-exceptions",
                        "-fno-rtti", "-fno-stack-protector", "-fno-threadsafe-statics", "-fno-use-cxa-atexit",
                        "-Werror=global-constructors", "-I" + headers.string(), "-I" + package.root.string(),
                        "-DAGN_MODULE_PREFIX=" + ast::nativePrefix(source.moduleId)});
        command.insert(command.end(), package.cxxFlags.begin(), package.cxxFlags.end());
        std::string object = (work / ("native" + std::to_string(objects.size()) + ".o")).string();
        command.insert(command.end(), {"-c", source.file.string(), "-o", object});
        if (!runTool(command)) {
            throw pkg::Error("could not compile " + source.file.string() +
                             " (C++ in a module is built with clang++, without the C and C++ standard libraries)");
        }
        objects.push_back(object);
    }
    return objects;
}

} // namespace agn::cli
