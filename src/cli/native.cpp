// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/native.hpp"

#include "ast/ast.hpp"
#include "cli/compile.hpp"
#include "pkg/cache.hpp"
#include "pkg/error.hpp"
#include "pkg/git.hpp"
#include "pkg/manifest.hpp"

#include <cstdlib>

#include <unistd.h>

namespace fs = std::filesystem;

namespace agn::cli {

namespace {

constexpr uintmax_t kObjectCacheLimit = 512ull * 1024 * 1024;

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

fs::path objectCache() {
    try {
        fs::path directory = pkg::cacheDirectory() / "obj";
        fs::create_directories(directory);
        return directory;
    } catch (const std::exception&) {
        return {};
    }
}

void store(const fs::path& object, const fs::path& cached) {
    fs::path partial = cached.string() + "." + std::to_string(getpid());
    std::error_code ec;
    fs::copy_file(object, partial, ec);
    if (!ec) fs::rename(partial, cached, ec);
    if (ec) fs::remove(partial, ec);
}

[[noreturn]] void fail(const NativeSource& source) {
    throw pkg::Error("could not compile " + source.file.string() +
                     " (C++ in a module is built with clang++, without the C and C++ standard libraries)");
}

} // namespace

std::vector<std::string> compileNative(const std::vector<NativeSource>& sources,
                                       const std::vector<PackageLayout>& packages, const std::string& targetOs,
                                       const fs::path& headers, const fs::path& work) {
    std::vector<std::string> objects;
    if (sources.empty()) return objects;
    const std::string cxx = compiler();
    const fs::path version = work / "compiler.txt";
    if (!runTool({cxx, "--version"}, version.string())) {
        throw pkg::Error("C++ in a module is built with clang++, which could not be run (set AGNOSTIC_CXX)");
    }
    const std::string identity = pkg::readText(version);
    const fs::path cache = objectCache();

    for (auto& source : sources) {
        const PackageLayout& package = packages[source.package];
        std::vector<std::string> command = {cxx};
        auto target = targetFlags(targetOs);
        command.insert(command.end(), target.begin(), target.end());
        command.insert(command.end(),
                       {"-std=c++20", "-O2", "-ffreestanding", "-nostdlibinc", "-nostdinc++", "-fno-exceptions",
                        "-fno-rtti", "-fno-stack-protector", "-fno-threadsafe-statics", "-fno-use-cxa-atexit",
                        "-Werror=global-constructors", "-I" + headers.string(), "-I" + package.root.string(),
                        "-DAGN_MODULE_PREFIX=" + ast::nativePrefix(source.moduleId)});
        command.insert(command.end(), package.cxxFlags.begin(), package.cxxFlags.end());
        std::string stem = "native" + std::to_string(objects.size());
        fs::path object = work / (stem + ".o");

        fs::path cached;
        if (!cache.empty()) {
            fs::path preprocessed = work / (stem + ".ii");
            auto preprocess = command;
            preprocess.insert(preprocess.end(), {"-E", source.file.string(), "-o", preprocessed.string()});
            if (!runTool(preprocess)) fail(source);
            std::string key = identity;
            for (auto& argument : command) key += '\0' + argument;
            cached = cache / (pkg::contentHash(key + '\0' + pkg::readText(preprocessed)) + ".o");
            std::error_code ec;
            if (fs::copy_file(cached, object, ec)) {
                fs::last_write_time(cached, fs::file_time_type::clock::now(), ec);
                objects.push_back(object.string());
                continue;
            }
        }

        command.insert(command.end(), {"-c", source.file.string(), "-o", object.string()});
        if (!runTool(command)) fail(source);
        if (!cached.empty()) store(object, cached);
        objects.push_back(object.string());
    }
    if (!cache.empty()) pkg::pruneOldest(cache, kObjectCacheLimit);
    return objects;
}

} // namespace agn::cli
