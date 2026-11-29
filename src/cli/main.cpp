// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "ast/ast.hpp"
#include "backend/gcc/backend.hpp"
#include "backend/llvm/codegen.hpp"
#include "cli/modules.hpp"
#include "parser/monomorphize.hpp"
#include "parser/typechecker.hpp"
#include "misc/diagnostic.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <spawn.h>
#include <sys/wait.h>

extern char** environ;

namespace fs = std::filesystem;

using agn::cli::loadModules;
using agn::cli::parseSource;
using agn::cli::readFile;
using agn::cli::SourceFile;

namespace {

fs::path findRuntimeLib(const fs::path& exeDir, const std::string& buildRelPath, const std::string& fileName) {
    fs::path installed = exeDir.parent_path() / "lib" / "agnostic" / fileName;
    if (fs::exists(installed)) return installed;
    fs::path fromBuild = exeDir.parent_path().parent_path() / buildRelPath;
    if (fs::exists(fromBuild)) return fromBuild;
    return installed;
}

fs::path findStdlib(const fs::path& exeDir) {
    const fs::path candidates[] = {
        exeDir / "stdlib",
        exeDir.parent_path() / "share" / "agnostic" / "stdlib",
        AGNOSTIC_SOURCE_STDLIB_DIR,
    };
    for (auto& candidate : candidates) {
        if (fs::exists(candidate)) return candidate;
    }
    return candidates[2];
}

fs::path executableDir(const char* argv0) {
    std::error_code ec;
    fs::path self = fs::read_symlink("/proc/self/exe", ec);
    if (ec) self = fs::weakly_canonical(fs::absolute(argv0));
    return self.parent_path();
}

void reportErrors(const std::string& summary, const std::vector<agn::parser::TypeError>& errors,
                  const SourceFile& main, const std::map<std::string, SourceFile>& modules) {
    std::cerr << summary << " with " << errors.size() << " error(s):\n";
    for (auto& e : errors) {
        auto module = modules.find(e.file);
        const SourceFile& file = module == modules.end() ? main : module->second;
        std::string message = e.location.empty() ? e.message : e.message + " (in " + e.location + ")";
        agn::misc::CompileError err(agn::misc::ErrorKind::Type, message, file.path, e.line, e.column);
        err.withSourceLine(agn::misc::extractSourceLine(file.text, e.line));
        err.display();
    }
}

bool runTool(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    pid_t pid;
    int err = posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ);
    if (err != 0) {
        std::cerr << "error: could not run '" << args[0] << "': " << std::strerror(err) << "\n";
        return false;
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool wouldOverwrite(const std::string& output, const std::string& source) {
    std::error_code ec;
    return fs::equivalent(output, source, ec);
}

int usageError(const std::string& message) {
    std::cerr << "error: " << message << "\nrun 'agnostic --help' for the list of options\n";
    return 1;
}

void printUsage(std::ostream& out) {
    out << "Usage: agnostic <source.agn> [options]\n"
              << "  --backend=llvm|gcc       select codegen backend (default: llvm)\n"
              << "  --target-os=linux|freebsd|windows|hurd  (default: linux)\n"
              << "  -o <path>, --output=<path>  output executable path (default: the source path without .agn)\n"
              << "  -c, --compile-only       emit an object file (<output>.o) instead of linking an executable\n"
              << "  --version                print version and exit\n"
              << "  --help                   print this message and exit\n"
              << "\n"
              << "Example: agnostic hello.agn -o hello\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage(std::cerr);
        return 1;
    }

    std::string sourceFile;
    std::string backend = "llvm";
    std::string targetOs = "linux";
    std::string output;
    bool compileOnly = false;

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            printUsage(std::cout);
            return 0;
        }
        else if (arg == "--version") {
            std::cout << "agnostic " << AGNOSTIC_VERSION << "\n";
            return 0;
        }
        else if (arg.rfind("--backend=", 0) == 0) backend = arg.substr(10);
        else if (arg.rfind("--target-os=", 0) == 0) targetOs = arg.substr(12);
        else if (arg.rfind("--output=", 0) == 0) output = arg.substr(9);
        else if (arg == "--llvm") backend = "llvm";
        else if (arg == "--gcc") backend = "gcc";
        else if (arg == "-c" || arg == "--compile-only") compileOnly = true;
        else if (arg == "-o") {
            if (i + 1 == argc) return usageError("'-o' needs a path");
            output = argv[++i];
        }
        else if (arg.size() > 1 && arg[0] == '-') return usageError("unknown option '" + arg + "'");
        else if (sourceFile.empty()) sourceFile = arg;
        else return usageError("expected one source file, got '" + sourceFile + "' and '" + arg + "'");
    }

    if (sourceFile.empty()) return usageError("no source file given");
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
    if (fs::is_directory(sourceFile)) return usageError("'" + sourceFile + "' is a directory, pass a .agn file");

    fs::path exeDir = executableDir(argv[0]);
    fs::path sourceDir = fs::path(sourceFile).parent_path();
    if (sourceDir.empty()) sourceDir = ".";

    std::string source = readFile(sourceFile);
    agn::ast::Program program;
    std::map<std::string, SourceFile> moduleSources;
    try {
        program = parseSource(source, sourceFile);

        auto loaded = loadModules(program, sourceDir, findStdlib(exeDir));
        moduleSources = std::move(loaded.sources);
        auto unresolved = agn::parser::resolveModules(program, loaded.modules);
        if (!unresolved.empty()) {
            reportErrors("name resolution failed", unresolved, {sourceFile, source}, moduleSources);
            return 1;
        }
        program.structs.insert(program.structs.begin(), std::make_move_iterator(loaded.prelude.begin()),
                               std::make_move_iterator(loaded.prelude.end()));
    } catch (const agn::misc::CompileError& err) {
        err.display();
        return 1;
    }

    agn::parser::Monomorphizer monomorphizer(program, targetOs, "x86_64");
    auto monoErrors = monomorphizer.run();
    if (!monoErrors.empty()) {
        reportErrors("generic instantiation failed", monoErrors, {sourceFile, source}, moduleSources);
        return 1;
    }

    agn::parser::TypeChecker checker(monomorphizer, targetOs, "x86_64");
    if (!checker.checkProgram(program)) {
        reportErrors("type checking failed", checker.errors(), {sourceFile, source}, moduleSources);
        return 1;
    }

    bool hasMain = std::any_of(program.functions.begin(), program.functions.end(),
                               [](const agn::ast::Function& f) { return !f.receiver && f.name == "main"; });
    if (!hasMain && !compileOnly) {
        std::cerr << "error: " << sourceFile << " has no 'main' function (use -c to compile it without linking)\n";
        return 1;
    }

    std::string stem = sourceFile;
    auto dot = stem.rfind(".agn");
    if (dot != std::string::npos && dot == stem.size() - 4) stem = stem.substr(0, dot);
    std::string finalOutput = output.empty() ? stem : output;

    std::string objPath = finalOutput + (targetOs == "windows" ? ".obj" : ".o");
    std::string linkedPath = finalOutput;
    if (targetOs == "windows" && fs::path(linkedPath).extension() != ".exe") linkedPath += ".exe";
    if (wouldOverwrite(objPath, sourceFile) || (!compileOnly && wouldOverwrite(linkedPath, sourceFile))) {
        std::cerr << "error: the output would overwrite the source file '" << sourceFile
                  << "', pass another path with -o\n";
        return 1;
    }
    std::string codegenError;
    if (backend == "gcc") {
        agn::backend::gcc::GccBackend codegen(checker, fs::path(sourceFile).filename().string());
        codegen.generate(program);
        if (!codegen.emitObjectFile(objPath, codegenError)) {
            std::cerr << "error: " << codegenError << "\n";
            return 1;
        }
    } else {
        agn::backend::llvm_backend::Codegen codegen(checker, fs::path(sourceFile).filename().string(), targetOs);
        codegen.generate(program);
        if (!codegen.emitObjectFile(objPath, codegenError)) {
            std::cerr << "error: " << codegenError << "\n";
            return 1;
        }
    }

    if (compileOnly) {
        std::cout << "Compilation successful: " << objPath << "\n";
        return 0;
    }

    std::string osSuffix = targetOs == "linux" ? "" : "_" + targetOs;
    fs::path runtimeLib = findRuntimeLib(exeDir, "src/backend/llvm/runtime/libagn_llvm_runtime" + osSuffix + ".a",
                                          "libagn_llvm_runtime" + osSuffix + ".a");
    fs::path memoryLib = findRuntimeLib(exeDir, "src/memory/libagn_memory" + osSuffix + ".a",
                                         "libagn_memory" + osSuffix + ".a");
    fs::path platformLib = findRuntimeLib(exeDir, "src/platform/" + targetOs + "/libagn_platform_" + targetOs + ".a",
                                           "libagn_platform_" + targetOs + ".a");

    if (!fs::exists(platformLib)) {
        std::cerr << "error: the " << targetOs << " runtime was not built with this compiler"
                  << (targetOs == "windows" ? " (building it needs clang, llvm-lib, and llvm-dlltool)" : "") << "\n";
        std::remove(objPath.c_str());
        return 1;
    }

    std::vector<std::string> libs = {runtimeLib.string(), memoryLib.string()};
    libs.push_back(platformLib.string());

    const std::string& exePath = linkedPath;
    std::vector<std::string> linkArgs;
    if (targetOs == "windows") {
        linkArgs = {"lld-link", "-nologo", "-subsystem:console", "-entry:agn_start", "-nodefaultlib",
                    "-out:" + exePath, objPath};
        linkArgs.insert(linkArgs.end(), libs.begin(), libs.end());
    } else {
        linkArgs = {"cc", "-nostdlib", "-static", "-no-pie", "-e", "_start", "-o", exePath, objPath, "-Wl,--start-group"};
        linkArgs.insert(linkArgs.end(), libs.begin(), libs.end());
        linkArgs.push_back("-Wl,--end-group");
    }
    if (!runTool(linkArgs)) {
        std::cerr << "error: linking failed (object file kept at " << objPath << ")\n";
        return 1;
    }

    std::remove(objPath.c_str());
    std::cout << "Compilation successful: " << exePath << "\n";
    return 0;
}
