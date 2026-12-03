// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "parser/typechecker.hpp"

#include <string>

namespace agn::parser {

class Layout {
public:
    explicit Layout(const TypeChecker& checker) : checker_(checker) {}

    unsigned long size(const Type& type) const;
    unsigned long align(const Type& type) const;
    bool isEnum(const std::string& structName) const;
    unsigned long fieldOffset(const std::string& structName, size_t field) const;
    size_t fieldVariant(const std::string& structName, size_t field) const;
    size_t variantCount(const std::string& structName) const;

private:
    unsigned long variantSize(const std::string& structName, size_t variant) const;

    const TypeChecker& checker_;
};

} // namespace agn::parser
