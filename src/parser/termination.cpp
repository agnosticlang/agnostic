// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"

#include <algorithm>

namespace agn::parser {

namespace {

bool isTrue(const ast::Expression& expr) {
    auto* literal = std::get_if<ast::BoolExpr>(&expr.node);
    return literal && literal->value;
}

bool isExit(const ast::Expression& expr) {
    const ast::Expression* inner = &expr;
    if (auto* temp = std::get_if<ast::TempExpr>(&inner->node)) inner = temp->operand.get();
    auto* call = std::get_if<ast::MethodCallExpr>(&inner->node);
    return call && call->object == "os" && call->member == "Exit";
}

bool breaksLoop(const std::vector<ast::Statement>& body) {
    return std::any_of(body.begin(), body.end(), [](const ast::Statement& stmt) {
        if (std::get_if<ast::BreakStmt>(&stmt.node)) return true;
        if (auto* n = std::get_if<ast::IfStmt>(&stmt.node)) {
            return breaksLoop(n->thenBody) || (n->elseBody && breaksLoop(*n->elseBody));
        }
        if (auto* n = std::get_if<ast::ComptimeStmt>(&stmt.node)) return breaksLoop(n->body);
        return false;
    });
}

bool statementDiverges(const ast::Statement& stmt) {
    if (std::get_if<ast::ReturnStmt>(&stmt.node)) return true;
    if (auto* n = std::get_if<ast::ExpressionStmt>(&stmt.node)) return isExit(n->expr);
    if (auto* n = std::get_if<ast::ComptimeStmt>(&stmt.node)) return blockDiverges(n->body);
    if (auto* n = std::get_if<ast::IfStmt>(&stmt.node)) {
        if (isTrue(n->condition)) return blockDiverges(n->thenBody);
        return n->elseBody && blockDiverges(n->thenBody) && blockDiverges(*n->elseBody);
    }
    if (auto* n = std::get_if<ast::MatchStmt>(&stmt.node)) {
        return (!n->elseBody || blockDiverges(*n->elseBody)) &&
               std::all_of(n->arms.begin(), n->arms.end(),
                           [](const ast::MatchArm& arm) { return blockDiverges(arm.body); });
    }
    if (auto* n = std::get_if<ast::ForStmt>(&stmt.node)) {
        return (!n->condition || isTrue(*n->condition)) && !breaksLoop(n->body);
    }
    return false;
}

} // namespace

bool blockDiverges(const std::vector<ast::Statement>& body) {
    return std::any_of(body.begin(), body.end(), statementDiverges);
}

} // namespace agn::parser
