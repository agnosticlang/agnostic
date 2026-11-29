// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"

namespace agn::parser {

void TypeChecker::checkComparison(const ast::BinaryExpr& expr, const Type& l, const Type& r) {
    if (l.kind == TypeKind::Unknown || r.kind == TypeKind::Unknown) return;
    bool ordering = expr.op != ast::BinaryOp::Equal && expr.op != ast::BinaryOp::NotEqual;
    if (l.isNumeric() && r.isNumeric()) return;
    if (l.kind == TypeKind::String && r.kind == TypeKind::String) return;
    bool sameScalar = l == r && (l.kind == TypeKind::Bool || l.kind == TypeKind::Enum || l.kind == TypeKind::Ptr);
    if (sameScalar && !ordering) return;
    if (l == r) {
        addError(std::string("values of type ") + l.toString() + " cannot be " +
                 (ordering ? "ordered" : "compared with '==' or '!='"));
        return;
    }
    addError("cannot compare " + l.toString() + " with " + r.toString());
}

Type TypeChecker::unifyOperands(ast::BinaryExpr& bin, const Type& l, const Type& r) {
    if (!l.isNumeric() || !r.isNumeric()) return l.kind == TypeKind::Unknown ? r : l;
    if (l == r) return l;
    auto lc = integerConstant(*bin.left);
    auto rc = integerConstant(*bin.right);
    if (rc && !lc) {
        if (!constantFits(*rc, l)) addError("constant " + std::to_string(*rc) + " does not fit in " + l.toString());
        wrapInCast(*bin.right, l);
        return l;
    }
    if (lc && !rc) {
        if (!constantFits(*lc, r)) addError("constant " + std::to_string(*lc) + " does not fit in " + r.toString());
        wrapInCast(*bin.left, r);
        return r;
    }
    if (l.canAssignTo(r)) {
        wrapInCast(*bin.left, r);
        return r;
    }
    if (r.canAssignTo(l)) {
        wrapInCast(*bin.right, l);
        return l;
    }
    addError("mismatched operand types " + l.toString() + " and " + r.toString() +
             " (convert one side explicitly with 'as')");
    return l;
}

Type TypeChecker::checkBinary(ast::Expression& expr) {
    auto* n = std::get_if<ast::BinaryExpr>(&expr.node);
    Type l = checkExpression(*n->left);
    Type r = checkExpression(*n->right);
    if (!isCopyType(l) || !isCopyType(r)) checkOperandAccess({n->left.get(), n->right.get()}, {l, r});
    if (l.kind == TypeKind::Unknown || r.kind == TypeKind::Unknown) {
        bool yieldsBool = n->op >= ast::BinaryOp::Equal && n->op <= ast::BinaryOp::GreaterEqual;
        if (n->op == ast::BinaryOp::And || n->op == ast::BinaryOp::Or) yieldsBool = true;
        return Type{yieldsBool ? TypeKind::Bool : TypeKind::Unknown};
    }
    if (n->op == ast::BinaryOp::Add && (l.kind == TypeKind::String || r.kind == TypeKind::String)) {
        addError("'+' works on numbers, use '++' to join strings");
        return Type{TypeKind::String};
    }
    switch (n->op) {
        case ast::BinaryOp::Add: case ast::BinaryOp::Sub: case ast::BinaryOp::Mul: case ast::BinaryOp::Div:
            if (n->op == ast::BinaryOp::Div && l.isInteger() && integerConstant(*n->right) == 0) {
                addError("division by zero");
            }
            if (!l.isNumeric()) addError("left operand must be numeric, got " + l.toString());
            if (!r.isNumeric()) addError("right operand must be numeric, got " + r.toString());
            return unifyOperands(*n, l, r);
        case ast::BinaryOp::Shl: case ast::BinaryOp::Shr:
            if (l.isFloat() || r.isFloat()) {
                addError("'" + l.toString() + "' and '" + r.toString() +
                         "': this operator does not support float operands");
                return l;
            }
            if (!l.isNumeric()) addError("left operand must be numeric, got " + l.toString());
            if (!r.isNumeric()) addError("right operand must be numeric, got " + r.toString());
            if (l.isInteger() && r.isInteger() && !(l == r)) wrapInCast(*n->right, l);
            return l;
        case ast::BinaryOp::Mod:
            if (l.isInteger() && integerConstant(*n->right) == 0) addError("division by zero");
            [[fallthrough]];
        case ast::BinaryOp::BitAnd: case ast::BinaryOp::BitOr: case ast::BinaryOp::BitXor:
            if (l.isFloat() || r.isFloat()) {
                addError("'" + l.toString() + "' and '" + r.toString() +
                         "': this operator does not support float operands");
                return l;
            }
            if (!l.isNumeric()) addError("left operand must be numeric, got " + l.toString());
            if (!r.isNumeric()) addError("right operand must be numeric, got " + r.toString());
            return unifyOperands(*n, l, r);
        case ast::BinaryOp::Concat:
            for (const Type* side : {&l, &r}) {
                if (side->kind == TypeKind::String) continue;
                addError("'++' joins strings, got " + side->toString() +
                         " (to put a value into a string write \"$(value)\")");
                break;
            }
            return Type{TypeKind::String};
        case ast::BinaryOp::And: case ast::BinaryOp::Or: {
            std::string op = n->op == ast::BinaryOp::And ? "'&&'" : "'||'";
            expectBool(l, "left operand of " + op);
            expectBool(r, "right operand of " + op);
            return Type{TypeKind::Bool};
        }
        case ast::BinaryOp::Equal: case ast::BinaryOp::NotEqual:
        case ast::BinaryOp::Less: case ast::BinaryOp::LessEqual:
        case ast::BinaryOp::Greater: case ast::BinaryOp::GreaterEqual:
            checkComparison(*n, l, r);
            if (l.isNumeric() && r.isNumeric()) unifyOperands(*n, l, r);
            return Type{TypeKind::Bool};
    }
    return Type{TypeKind::Unknown};
}

Type TypeChecker::checkUnary(ast::Expression& expr) {
    auto* n = std::get_if<ast::UnaryExpr>(&expr.node);
    Type operand = checkExpression(*n->operand);
    if (n->op == ast::UnaryOp::Neg) {
        if (!operand.isNumeric()) addError("negation operand must be numeric, got " + operand.toString());
        return operand;
    }
    expectBool(operand, "operand of '!'");
    return Type{TypeKind::Bool};
}

Type TypeChecker::checkCast(ast::Expression& expr) {
    auto* n = std::get_if<ast::CastExpr>(&expr.node);
    Type from = checkExpression(*n->operand);
    Type to = resolveDeclaredType(n->targetType, "in cast");
    if (!from.canCastTo(to)) {
        addError("cannot cast " + from.toString() + " to " + to.toString() + conversionHint(from, to));
    }
    if (from == to) {
        ast::Expression operand = std::move(*n->operand);
        expr = std::move(operand);
        return to;
    }
    bool fromRaw = from.kind == TypeKind::Ptr && to.kind == TypeKind::String;
    bool toRaw = to.kind == TypeKind::Ptr && !from.canAssignTo(to);
    if (fromRaw || toRaw) requireUnsafe("casting " + from.toString() + " to " + to.toString());
    if (fromRaw) {
        auto bytes = std::move(n->operand);
        auto empty = std::make_unique<ast::Expression>(ast::Expression{ast::StringExpr{""}});
        expr.node = ast::BinaryExpr{ast::BinaryOp::Concat, std::move(bytes), std::move(empty)};
    }
    return to;
}

} // namespace agn::parser
