// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/compile.hpp"

#include "cli/native.hpp"

#include "backend/gcc/backend.hpp"
#include "backend/llvm/codegen.hpp"
#include "misc/diagnostic.hpp"
#include "parser/monomorphize.hpp"
#include "parser/typechecker.hpp"
#include "pkg/error.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace fs = std::filesystem;

namespace agn::cli {

namespace {

fs::path executable;
std::vector<std::string> startEnvironment;

fs::path executableDir() { return executable.parent_path(); }

fs::path findNativeHeaders(const fs::path& exeDir) {
    fs::path installed = exeDir.parent_path() / "share" / "agnostic" / "include";
    return fs::exists(installed) ? installed : fs::path(AGNOSTIC_SOURCE_NATIVE_DIR);
}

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

void reportErrors(const std::string& summary, const std::vector<agn::parser::TypeError>& errors,
                  const std::map<std::string, SourceFile>& sources) {
    std::cerr << summary << " with " << errors.size() << " error(s):\n";
    for (auto& e : errors) {
        auto source = sources.find(e.file);
        const SourceFile file = source == sources.end() ? SourceFile{e.file, ""} : source->second;
        std::string message = e.location.empty() ? e.message : e.message + " (in " + e.location + ")";
        agn::misc::CompileError err(agn::misc::ErrorKind::Type, message, file.path, e.line, e.column);
        err.withSourceLine(agn::misc::extractSourceLine(file.text, e.line));
        err.display();
    }
}

bool wouldOverwrite(const std::string& output, const std::string& source) {
    std::error_code ec;
    return fs::equivalent(output, source, ec);
}

struct TemporaryDirectory {
    fs::path path;
    bool keep = false;

    TemporaryDirectory() {
        std::string pattern = (fs::temp_directory_path() / "agnostic-XXXXXX").string();
        if (!mkdtemp(pattern.data())) throw pkg::Error("could not create a temporary directory");
        path = pattern;
    }

    ~TemporaryDirectory() {
        std::error_code ec;
        if (!keep) fs::remove_all(path, ec);
    }
};

} // namespace

void initializeToolchain(const char* argv0) {
    for (char** variable = environ; *variable; variable++) startEnvironment.emplace_back(*variable);
    std::error_code ec;
    executable = fs::read_symlink("/proc/self/exe", ec);
    if (ec) executable = fs::weakly_canonical(fs::absolute(argv0));
}

bool runTool(const std::vector<std::string>& args, const std::string& stdoutFile) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    std::vector<char*> environment;
    for (auto& variable : startEnvironment) environment.push_back(variable.data());
    environment.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (!stdoutFile.empty()) {
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, stdoutFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC,
                                         0600);
    }
    pid_t pid;
    int err = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environment.data());
    posix_spawn_file_actions_destroy(&actions);
    if (err != 0) {
        std::cerr << "error: could not run '" << args[0] << "': " << std::strerror(err) << "\n";
        return false;
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int compile(const CompileRequest& request) {
    const std::string& backend = request.backend;
    const std::string& targetOs = request.targetOs;
    const bool compileOnly = request.compileOnly;
    const bool library = request.mainFiles.empty();
    const fs::path exeDir = executableDir();

    ModuleLoader loader(request.packages, findStdlib(exeDir));
    std::vector<agn::parser::SourceUnit> mainUnits;
    std::map<std::string, SourceFile> sources;
    std::vector<NativeSource> natives;
    agn::ast::Program program;
    try {
        for (auto& file : request.mainFiles) mainUnits.push_back(loader.loadMainFile(file));
        for (auto& unit : mainUnits) loader.resolveImports(unit);
        if (library) loader.loadRootModule();
        else if (request.packages.front().isProject) loader.addMainNatives();
        auto loaded = loader.take();
        sources = std::move(loaded.sources);
        natives = std::move(loaded.natives);
        auto unresolved = agn::parser::resolveModules(mainUnits, loaded.modules, program);
        if (!unresolved.empty()) {
            reportErrors("name resolution failed", unresolved, sources);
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
        reportErrors("generic instantiation failed", monoErrors, sources);
        return 1;
    }

    agn::parser::TypeChecker checker(monomorphizer, targetOs, "x86_64");
    if (!checker.checkProgram(program)) {
        reportErrors("type checking failed", checker.errors(), sources);
        return 1;
    }
    if (library) {
        TemporaryDirectory work;
        compileNative(natives, request.packages, targetOs, findNativeHeaders(exeDir), work.path);
        if (!request.quiet) std::cout << "Checked library '" << request.packages.front().name << "'\n";
        return 0;
    }

    const std::string sourceFile = request.mainFiles.front().string();
    bool hasMain = std::any_of(program.functions.begin(), program.functions.end(),
                               [](const agn::ast::Function& f) { return !f.receiver && f.name == "main"; });
    if (!hasMain && !compileOnly) {
        std::cerr << "error: " << sourceFile << " has no 'main' function (use -c to compile it without linking)\n";
        return 1;
    }

    const std::string finalOutput = request.output.string();
    std::string objectName = targetOs == "windows" ? ".obj" : ".o";
    std::string linkedPath = finalOutput;
    if (targetOs == "windows" && fs::path(linkedPath).extension() != ".exe") linkedPath += ".exe";
    if (!compileOnly && fs::is_directory(linkedPath)) {
        std::cerr << "error: the output '" << linkedPath << "' is a folder, pass another path with -o\n";
        return 1;
    }
    TemporaryDirectory work;
    std::string objPath = compileOnly ? finalOutput + objectName : (work.path / ("program" + objectName)).string();
    for (auto& unit : mainUnits) {
        if (wouldOverwrite(compileOnly ? objPath : linkedPath, unit.file)) {
            std::cerr << "error: the output would overwrite the source file '" << unit.file
                      << "', pass another path with -o\n";
            return 1;
        }
    }
    if (compileOnly && !natives.empty()) {
        std::cerr << "error: '-c' cannot be used with modules that contain C++\n";
        return 1;
    }
    auto nativeObjects = compileNative(natives, request.packages, targetOs, findNativeHeaders(exeDir), work.path);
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
        return 1;
    }

    std::vector<std::string> libs = {runtimeLib.string(), memoryLib.string()};
    libs.push_back(platformLib.string());

    const std::string& exePath = linkedPath;
    std::vector<std::string> linkArgs;
    if (targetOs == "windows") {
        linkArgs = {"lld-link", "-nologo", "-subsystem:console", "-entry:agn_start", "-nodefaultlib",
                    "-out:" + exePath, objPath};
        linkArgs.insert(linkArgs.end(), nativeObjects.begin(), nativeObjects.end());
        linkArgs.insert(linkArgs.end(), libs.begin(), libs.end());
    } else {
        linkArgs = {"cc", "-nostdlib", "-static", "-no-pie", "-e", "_start", "-o", exePath, objPath};
        linkArgs.insert(linkArgs.end(), nativeObjects.begin(), nativeObjects.end());
        linkArgs.push_back("-Wl,--start-group");
        linkArgs.insert(linkArgs.end(), libs.begin(), libs.end());
        linkArgs.push_back("-Wl,--end-group");
    }
    if (!runTool(linkArgs)) {
        work.keep = true;
        std::cerr << "error: linking failed (object file kept at " << objPath << ")\n";
        return 1;
    }

    if (!request.quiet) std::cout << "Compilation successful: " << exePath << "\n";
    return 0;
}

} // namespace agn::cli
