// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/manifest.hpp"

#include "pkg/error.hpp"
#include "pkg/toml.hpp"

#include <cctype>
#include <fstream>
#include <sstream>

namespace agn::pkg {

std::string readText(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw Error("could not read " + file.string());
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void writeText(const std::filesystem::path& file, const std::string& text) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) throw Error("could not write " + file.string());
}

bool isPackageName(const std::string& name) {
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0]))) return false;
    for (char c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
    }
    return true;
}

namespace {

struct Reader {
    const std::string& file;

    [[noreturn]] void fail(const toml::Value& at, const std::string& message) const {
        throw Error(file + ":" + std::to_string(at.line) + ": " + message);
    }

    void onlyKeys(const toml::Value& table, const std::vector<std::string>& allowed, const std::string& where) const {
        for (auto& [key, value] : table.entries) {
            bool known = false;
            for (auto& name : allowed) known = known || name == key;
            if (!known) fail(value, "unknown key '" + key + "' " + where);
        }
    }

    std::string string(const toml::Value& table, const std::string& key, const std::string& where) const {
        const toml::Value* value = table.find(key);
        if (!value) fail(table, "missing '" + key + "' " + where);
        if (value->kind != toml::Kind::String || value->text.empty()) {
            fail(*value, "'" + key + "' " + where + " must be a non-empty string");
        }
        return value->text;
    }

    Version version(const toml::Value& table, const std::string& where) const {
        std::string text = string(table, "version", where);
        auto parsed = Version::parse(text);
        if (!parsed) fail(*table.find("version"), "version '" + text + "' is not of the form 1.2.3");
        return *parsed;
    }

    Dependency dependency(const std::string& name, const toml::Value& value) const {
        std::string where = "in dependency '" + name + "'";
        if (!isPackageName(name)) fail(value, "dependency name '" + name + "' must be a name usable in 'import'");
        if (value.kind != toml::Kind::Table) {
            fail(value, "dependency '" + name + "' must be a table with 'git' and 'version', or with 'path'");
        }
        Dependency out;
        out.name = name;
        if (value.find("path")) {
            onlyKeys(value, {"path"}, where);
            out.path = string(value, "path", where);
            return out;
        }
        onlyKeys(value, {"git", "version"}, where);
        out.git = string(value, "git", where);
        out.version = version(value, where);
        return out;
    }
};

} // namespace

Manifest parseManifest(const std::string& text, const std::string& file) {
    toml::Value root = toml::parse(text, file);
    Reader reader{file};
    reader.onlyKeys(root, {"package", "dependencies"}, "at the top level");

    const toml::Value* package = root.find("package");
    if (!package || package->kind != toml::Kind::Table) throw Error(file + ": missing the [package] table");
    reader.onlyKeys(*package, {"name", "version", "allow-build"}, "in [package]");

    Manifest manifest;
    manifest.name = reader.string(*package, "name", "in [package]");
    if (!isPackageName(manifest.name)) {
        reader.fail(*package->find("name"),
                    "package name '" + manifest.name + "' may contain only letters, digits, and '_'");
    }
    manifest.version = reader.version(*package, "in [package]");

    if (const toml::Value* allow = package->find("allow-build")) {
        if (allow->kind != toml::Kind::Array) reader.fail(*allow, "'allow-build' must be an array of strings");
        for (auto& item : allow->items) {
            if (item.kind != toml::Kind::String) reader.fail(*allow, "'allow-build' must be an array of strings");
            manifest.allowBuild.push_back(item.text);
        }
    }

    if (const toml::Value* dependencies = root.find("dependencies")) {
        if (dependencies->kind != toml::Kind::Table) reader.fail(*dependencies, "[dependencies] must be a table");
        for (auto& [name, value] : dependencies->entries) {
            manifest.dependencies.push_back(reader.dependency(name, value));
        }
    }
    return manifest;
}

Manifest loadManifest(const std::filesystem::path& directory) {
    auto file = directory / kManifestName;
    if (!std::filesystem::exists(file)) throw Error("no " + std::string(kManifestName) + " in " + directory.string());
    return parseManifest(readText(file), file.string());
}

} // namespace agn::pkg
