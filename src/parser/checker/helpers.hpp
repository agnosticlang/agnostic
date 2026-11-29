// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "parser/typechecker.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace agn::parser {

struct TypeList {
    std::vector<std::string> items;
    size_t end = 0;
};

std::optional<int64_t> integerConstant(const ast::Expression& expr);
bool constantFits(int64_t value, const Type& type);
void wrapInCast(ast::Expression& expr, const Type& to);
std::string conversionHint(const Type& from, const Type& to);
std::string conversionHint(const ast::Expression& expr, const Type& from, const Type& to);
bool assignable(const ast::Expression& expr, const Type& from, const Type& to);
std::string printHint(const std::string& function, const Type& given);
TypeList splitTypeList(const std::string& text, size_t start, char close);
std::string placeRoot(const ast::Expression& expr);
bool isRawPlace(const ast::Expression& expr);
std::unique_ptr<ast::Expression> boxed(ast::Expression expr);
ast::Expression emptySlice(const Type& slice);

} // namespace agn::parser
