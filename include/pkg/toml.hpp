// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/error.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace agn::pkg::toml {

enum class Kind { String, Integer, Boolean, Array, Table };

struct Entry;

struct Value {
    Kind kind = Kind::Table;
    std::string text;
    int64_t integer = 0;
    bool boolean = false;
    std::vector<Value> items;
    std::vector<Entry> entries;
    size_t line = 0;

    const Value* find(const std::string& key) const;
};

struct Entry {
    std::string key;
    Value value;
};

Value parse(const std::string& text, const std::string& file);

std::string quote(const std::string& text);

} // namespace agn::pkg::toml
