// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "cli/report.hpp"

#include "misc/diagnostic.hpp"

#include <algorithm>
#include <cctype>
#include <iostream>

namespace agn::cli {

namespace {

void addUnit(ModuleNames& names, const parser::SourceUnit& unit, const std::string& module) {
    auto& list = names[unit.file];
    if (!module.empty()) list.emplace_back(module, "");
    for (auto& import : unit.program.imports) {
        std::string written = import.alias.value_or(import.path.substr(import.path.rfind('/') + 1));
        if (written != import.module) list.emplace_back(import.module, written);
    }
    std::stable_sort(list.begin(), list.end(),
                     [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
}

bool startsName(const std::string& text, size_t at) {
    if (at == 0) return true;
    auto before = static_cast<unsigned char>(text[at - 1]);
    return !std::isalnum(before) && before != '_' && before != '.';
}

void replaceNames(std::string& text, const std::string& from, const std::string& to) {
    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at)) {
        if (!startsName(text, at)) {
            at += from.size();
            continue;
        }
        text.replace(at, from.size(), to);
        at += to.size();
    }
}

std::string asWritten(std::string text, const std::vector<std::pair<std::string, std::string>>& names) {
    for (size_t i = 0; i < names.size(); i++) {
        auto& [module, written] = names[i];
        std::string marker = std::string(1, '\x1f') + std::to_string(i) + '\x1f';
        replaceNames(text, module + ".", written.empty() ? "" : marker + ".");
        if (!written.empty()) replaceNames(text, "module '" + module + "'", "module '" + marker + "'");
    }
    for (size_t i = 0; i < names.size(); i++) {
        std::string marker = std::string(1, '\x1f') + std::to_string(i) + '\x1f';
        for (size_t at = text.find(marker); at != std::string::npos; at = text.find(marker, at)) {
            text.replace(at, marker.size(), names[i].second);
        }
    }
    return text;
}

} // namespace

ModuleNames moduleNames(const std::vector<parser::SourceUnit>& main, const std::vector<parser::ModuleUnit>& modules) {
    ModuleNames names;
    for (auto& unit : main) addUnit(names, unit, "");
    for (auto& module : modules) {
        for (auto& unit : module.files) addUnit(names, unit, module.id);
    }
    return names;
}

void reportErrors(const std::string& summary, const std::vector<parser::TypeError>& errors,
                  const std::map<std::string, SourceFile>& sources, const ModuleNames& names) {
    std::cerr << summary << " with " << errors.size() << " error(s):\n";
    for (auto& e : errors) {
        auto source = sources.find(e.file);
        const SourceFile file = source == sources.end() ? SourceFile{e.file, ""} : source->second;
        auto known = names.find(e.file);
        std::string message = e.location.empty() ? e.message : e.message + " (in " + e.location + ")";
        if (known != names.end()) message = asWritten(message, known->second);
        misc::CompileError err(misc::ErrorKind::Type, message, file.path, e.line, e.column);
        err.withSourceLine(misc::extractSourceLine(file.text, e.line));
        err.display();
    }
}

} // namespace agn::cli
