// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/resolver.hpp"
#include "parser/tree.hpp"

#include <cstdint>

extern "C" {
char* ResolveModules(const char* input);
void agn_rt_free(void* pointer);
}

namespace agn::parser {

namespace {

void writeUnits(std::string& out, const std::vector<SourceUnit>& units) {
    tree::writeInt(out, static_cast<int64_t>(units.size()));
    for (auto& unit : units) {
        tree::writeText(out, unit.file);
        tree::writeProgram(out, unit.program);
    }
}

} // namespace

std::vector<TypeError> resolveModules(std::vector<SourceUnit>& main, std::vector<ModuleUnit>& modules,
                                      ast::Program& result) {
    std::string input;
    writeUnits(input, main);
    tree::writeInt(input, static_cast<int64_t>(modules.size()));
    for (auto& module : modules) {
        tree::writeText(input, module.id);
        writeUnits(input, module.files);
    }
    for (auto& unit : main) unit.program = {};
    for (auto& module : modules) {
        for (auto& unit : module.files) unit.program = {};
    }

    char* output = ResolveModules(input.c_str());
    std::string text(output);
    agn_rt_free(output);

    tree::Reader reader(text);
    std::vector<TypeError> errors;
    size_t count = reader.position();
    for (size_t i = 0; i < count; i++) {
        TypeError error;
        error.message = reader.text();
        error.line = reader.position();
        error.column = reader.position();
        error.file = reader.text();
        errors.push_back(std::move(error));
    }
    result = reader.program();
    return errors;
}

} // namespace agn::parser
