// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/commands.hpp"
#include "cli/compile.hpp"
#include "misc/diagnostic.hpp"
#include "pkg/error.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string_view>

namespace fs = std::filesystem;
using agn::cli::Options;

namespace {

struct Command {
    const char* name;
    int (*run)(const Options&);
    size_t arguments;
    std::string_view options;
};

constexpr std::string_view kBuildOptions = " --backend --target-os -o --locked --offline ";

constexpr Command kCommands[] = {
    {"init", agn::cli::runInit, 1, " --lib "},
    {"build", agn::cli::runBuild, 0, kBuildOptions},
    {"run", agn::cli::runRun, 0, " --backend --locked --offline -- "},
    {"add", agn::cli::runAdd, 1, " --as --path --offline "},
    {"remove", agn::cli::runRemove, 1, " --offline "},
    {"update", agn::cli::runUpdate, 1, " "},
    {"fetch", agn::cli::runFetch, 0, " --locked --offline "},
    {"clean", agn::cli::runClean, 0, " "},
};

std::string optionName(const std::string& argument) {
    if (argument == "--llvm" || argument == "--gcc") return "--backend";
    if (argument.rfind("--output", 0) == 0) return "-o";
    return argument.substr(0, argument.find('='));
}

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
        << "  add <url>[@1.2.0]        add a dependency from a git repository\n"
        << "  add --path <folder>      add a dependency from a local folder\n"
        << "  remove <name>            remove a dependency\n"
        << "  update [name]            raise dependencies to their latest compatible versions\n"
        << "  fetch                    download dependencies and write agnostic.lock\n"
        << "  clean                    clear the shared cache\n"
        << "\n"
        << "Command options:\n"
        << "  --as <name>              (add) the name used in 'import'\n"
        << "  --locked                 fail if agnostic.lock would change\n"
        << "  --offline                do not use the network\n"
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
    request.packages = {agn::cli::PackageLayout{"main", directory, {}, false, {}, {}}};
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
    agn::cli::initializeToolchain(argv[0]);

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
        if (arg == "--version") {
            std::cout << "agnostic " << AGNOSTIC_VERSION << "\n";
            return 0;
        }
        if (command && arg.size() > 1 && arg[0] == '-' &&
            command->options.find(" " + optionName(arg) + " ") == std::string_view::npos) {
            return usageError("'" + std::string(command->name) + "' has no option '" + arg + "'");
        }
        auto value = [&](std::string& out) {
            if (i + 1 == argc) return false;
            out = argv[++i];
            return true;
        };
        if (arg == "--" && command) {
            options.programArguments.assign(argv + i + 1, argv + argc);
            break;
        }
        else if (arg.rfind("--backend=", 0) == 0) options.backend = arg.substr(10);
        else if (arg.rfind("--target-os=", 0) == 0) options.targetOs = arg.substr(12);
        else if (arg.rfind("--output=", 0) == 0) options.output = arg.substr(9);
        else if (arg == "--llvm") options.backend = "llvm";
        else if (arg == "--gcc") options.backend = "gcc";
        else if (!command && (arg == "-c" || arg == "--compile-only")) compileOnly = true;
        else if (command && arg == "--lib") options.library = true;
        else if (command && arg == "--locked") options.locked = true;
        else if (command && arg == "--offline") options.offline = true;
        else if (command && arg == "--as") {
            if (!value(options.alias)) return usageError("'--as' needs a name");
        }
        else if (command && arg == "--path") {
            if (!value(options.path)) return usageError("'--path' needs a folder");
        }
        else if (arg == "-o") {
            if (!value(options.output)) return usageError("'-o' needs a path");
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
        if (options.arguments.size() > command->arguments) {
            return usageError("unexpected argument '" + options.arguments[command->arguments] + "' for '" +
                              command->name + "'");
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
