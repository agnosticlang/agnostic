// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "pkg/error.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace agn::pkg::toml {

enum class Kind { String, Integer, Boolean, Array, Table };

struct Value {
    Kind kind = Kind::Table;
    std::string text;
    int64_t integer = 0;
    bool boolean = false;
    std::vector<Value> items;
    std::vector<std::pair<std::string, Value>> entries;
    size_t line = 0;

    const Value* find(const std::string& key) const;
};

Value parse(const std::string& text, const std::string& file);

std::string quote(const std::string& text);

} // namespace agn::pkg::toml
