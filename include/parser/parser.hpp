// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "ast/ast.hpp"
#include "lexer/token.hpp"

#include <string>
#include <vector>

namespace agn::parser {

ast::Program parse(std::vector<lexer::Token> tokens, const std::string& file, const std::string& source);

}
