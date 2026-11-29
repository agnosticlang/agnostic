// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/commands.hpp"
#include "cli/compile.hpp"
#include "misc/diagnostic.hpp"
#include "pkg/error.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;
using agn::cli::Options;

namespace {

struct Command {
    const char* name;
    int (*run)(const Options&);
};

constexpr Command kCommands[] = {
    {"init", agn::cli::runInit},
    {"build", agn::cli::runBuild},
    {"run", agn::cli::runRun},
};

int usageError(const std::string& message) {
    std::cerr << "error: " << message << "\nrun 'agnostic --help' for the list of options\n";
    return 1;
}

void printUsage(std::ostream& out) {
    out << "Usage: agnostic <source.agn> [options]\n"
        << "       agnostic <command> [options]\n"
        << "\n"
        << "Commands:\n"
        << "  init [--lib] [name]      create a project in the current folder\n"
        << "  build                    build the project\n"
        << "  run [-- arguments]       build the project and run it\n"
        << "\n"
        << "Options:\n"
        << "  --backend=llvm|gcc       select codegen backend (default: llvm)\n"
        << "  --target-os=linux|freebsd|windows|hurd  (default: linux)\n"
        << "  -o <path>, --output=<path>  output executable path (default: the source path without .agn,\n"
        << "                           or the package name in the project folder)\n"
        << "  -c, --compile-only       emit an object file (<output>.o) instead of linking an executable\n"
        << "  --version                print version and exit\n"
        << "  --help                   print this message and exit\n"
        << "\n"
        << "Example: agnostic hello.agn -o hello\n";
}

int compileFile(const Options& options, bool compileOnly) {
    if (options.arguments.empty()) return usageError("no source file given");
    if (options.arguments.size() > 1) {
        return usageError("expected one source file, got '" + options.arguments[0] + "' and '" + options.arguments[1] +
                          "'");
    }
    const std::string& file = options.arguments.front();
    if (fs::is_directory(file)) return usageError("'" + file + "' is a directory, pass a .agn file");

    fs::path directory = fs::path(file).parent_path();
    if (directory.empty()) directory = ".";
    agn::cli::CompileRequest request;
    request.mainFiles = {file};
    request.packages = {agn::cli::PackageLayout{"main", directory, {}, false}};
    request.backend = options.backend;
    request.targetOs = options.targetOs;
    request.compileOnly = compileOnly;
    std::string stem = file;
    if (stem.size() > 4 && stem.ends_with(".agn")) stem.resize(stem.size() - 4);
    request.output = options.output.empty() ? stem : options.output;
    return agn::cli::compile(request);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage(std::cerr);
        return 1;
    }
    agn::cli::setExecutablePath(argv[0]);

    const Command* command = nullptr;
    for (auto& candidate : kCommands) {
        if (std::string(argv[1]) == candidate.name) command = &candidate;
    }

    Options options;
    bool compileOnly = false;
    for (int i = command ? 2 : 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            printUsage(std::cout);
            return 0;
        }
        else if (arg == "--version") {
            std::cout << "agnostic " << AGNOSTIC_VERSION << "\n";
            return 0;
        }
        else if (arg == "--" && command && std::string(command->name) == "run") {
            options.programArguments.assign(argv + i + 1, argv + argc);
            break;
        }
        else if (arg.rfind("--backend=", 0) == 0) options.backend = arg.substr(10);
        else if (arg.rfind("--target-os=", 0) == 0) options.targetOs = arg.substr(12);
        else if (arg.rfind("--output=", 0) == 0) options.output = arg.substr(9);
        else if (arg == "--llvm") options.backend = "llvm";
        else if (arg == "--gcc") options.backend = "gcc";
        else if (!command && (arg == "-c" || arg == "--compile-only")) compileOnly = true;
        else if (arg == "--lib" && command && std::string(command->name) == "init") options.library = true;
        else if (arg == "-o") {
            if (i + 1 == argc) return usageError("'-o' needs a path");
            options.output = argv[++i];
        }
        else if (arg.size() > 1 && arg[0] == '-') return usageError("unknown option '" + arg + "'");
        else options.arguments.push_back(arg);
    }

    const std::string& backend = options.backend;
    const std::string& targetOs = options.targetOs;
    if (backend != "llvm" && backend != "gcc") {
        return usageError("unknown --backend= value '" + backend + "', expected llvm or gcc");
    }
    if (targetOs != "linux" && targetOs != "freebsd" && targetOs != "windows" && targetOs != "hurd") {
        return usageError("unknown --target-os= value '" + targetOs + "', expected linux, freebsd, windows, or hurd");
    }
    if (backend == "gcc" && targetOs == "windows") {
        return usageError("--backend=gcc cannot target windows (libgccjit only generates code for the host), "
                          "use --backend=llvm");
    }

    try {
        if (!command) return compileFile(options, compileOnly);
        std::string name = command->name;
        size_t allowed = name == "init" ? 1 : 0;
        if (options.arguments.size() > allowed) {
            return usageError("unexpected argument '" + options.arguments[allowed] + "' for '" + name + "'");
        }
        return command->run(options);
    } catch (const agn::misc::CompileError& err) {
        err.display();
        return 1;
    } catch (const agn::pkg::Error& err) {
        std::cerr << "error: " << err.what() << "\n";
        return 1;
    } catch (const std::filesystem::filesystem_error& err) {
        std::cerr << "error: " << err.what() << "\n";
        return 1;
    }
}
