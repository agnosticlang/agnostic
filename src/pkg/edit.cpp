// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/edit.hpp"

#include "pkg/error.hpp"
#include "pkg/toml.hpp"

#include <regex>
#include <vector>

namespace agn::pkg {

namespace {

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

std::string joinLines(const std::vector<std::string>& lines) {
    std::string out;
    for (auto& line : lines) out += line + "\n";
    return out;
}

bool isHeader(const std::string& line) {
    static const std::regex header(R"(^\s*\[\[?\s*[A-Za-z0-9_."' -]+\]\]?\s*(#.*)?\r?$)");
    return std::regex_match(line, header);
}

bool isBlankOrComment(const std::string& line) {
    size_t first = line.find_first_not_of(" \t\r");
    return first == std::string::npos || line[first] == '#';
}

struct Range {
    size_t begin = 0;
    size_t end = 0;
    bool found = false;
};

Range findTable(const std::vector<std::string>& lines, const std::string& pattern) {
    std::regex header("^\\s*\\[\\s*" + pattern + "\\s*\\]\\s*(#.*)?\\r?$");
    Range range;
    for (size_t i = 0; i < lines.size(); i++) {
        if (!std::regex_match(lines[i], header)) continue;
        range = {i, i + 1, true};
        while (range.end < lines.size() && !isHeader(lines[range.end])) range.end++;
        while (range.end > range.begin + 1 && isBlankOrComment(lines[range.end - 1])) range.end--;
        break;
    }
    return range;
}

Range findDependency(const std::vector<std::string>& lines, const std::string& name) {
    Range table = findTable(lines, "dependencies\\s*\\.\\s*[\"']?" + name + "[\"']?");
    if (table.found) return table;
    Range all = findTable(lines, "dependencies");
    std::regex entry("^\\s*[\"']?" + name + "[\"']?\\s*=.*");
    for (size_t i = all.begin + 1; all.found && i < all.end; i++) {
        if (std::regex_match(lines[i], entry)) return {i, i + 1, true};
    }
    return {};
}

const Dependency* findByName(const Manifest& manifest, const std::string& name) {
    for (auto& dependency : manifest.dependencies) {
        if (dependency.name == name) return &dependency;
    }
    return nullptr;
}

[[noreturn]] void cannotEdit(const std::string& file) {
    throw Error("could not edit " + file + " automatically, change it by hand");
}

} // namespace

std::string addDependency(const std::string& text, const Dependency& dependency, const std::string& file) {
    Manifest before = parseManifest(text, file);
    if (findByName(before, dependency.name)) {
        throw Error("the project already has a dependency '" + dependency.name + "', pick another name with --as");
    }
    std::string line = dependency.name + " = { ";
    if (dependency.isGit()) {
        line += "git = " + toml::quote(dependency.git) + ", version = " + toml::quote(dependency.version.text());
    } else {
        line += "path = " + toml::quote(dependency.path);
    }
    line += " }";

    auto lines = splitLines(text);
    Range table = findTable(lines, "dependencies");
    if (table.found) {
        lines.insert(lines.begin() + static_cast<long>(table.end), line);
    } else {
        if (!lines.empty() && !lines.back().empty()) lines.push_back("");
        lines.push_back("[dependencies]");
        lines.push_back(line);
    }
    std::string result = joinLines(lines);
    if (!findByName(parseManifest(result, file), dependency.name)) cannotEdit(file);
    return result;
}

std::string removeDependency(const std::string& text, const std::string& name, const std::string& file) {
    Manifest before = parseManifest(text, file);
    if (!findByName(before, name)) throw Error("the project has no dependency '" + name + "'");
    auto lines = splitLines(text);
    Range range = findDependency(lines, name);
    if (!range.found) cannotEdit(file);
    lines.erase(lines.begin() + static_cast<long>(range.begin), lines.begin() + static_cast<long>(range.end));
    std::string result = joinLines(lines);
    Manifest after = parseManifest(result, file);
    if (findByName(after, name) || after.dependencies.size() + 1 != before.dependencies.size()) cannotEdit(file);
    return result;
}

std::string setDependencyVersion(const std::string& text, const std::string& name, const Version& version,
                                 const std::string& file) {
    auto lines = splitLines(text);
    Range range = findDependency(lines, name);
    if (!range.found) cannotEdit(file);
    static const std::regex field(R"re((\bversion["']?\s*=\s*)("[^"]*"|'[^']*'))re");
    for (size_t i = range.begin; i < range.end; i++) {
        if (isBlankOrComment(lines[i]) || !std::regex_search(lines[i], field)) continue;
        lines[i] = std::regex_replace(lines[i], field, "$1\"" + version.text() + "\"",
                                      std::regex_constants::format_first_only);
        break;
    }
    std::string result = joinLines(lines);
    Manifest after = parseManifest(result, file);
    const Dependency* changed = findByName(after, name);
    if (!changed || changed->version != version) cannotEdit(file);
    return result;
}

} // namespace agn::pkg
