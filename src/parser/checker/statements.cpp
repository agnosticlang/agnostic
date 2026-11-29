// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace agn::parser {

void TypeChecker::checkComptimeBody(std::vector<ast::Statement>& body) {
    if (!comptimeEval_) comptimeEval_ = std::make_unique<ComptimeEvaluator>(*program_, targetOs_, targetArch_);

    std::vector<ast::Statement> result;
    for (auto& stmt : body) {
        if (auto* ifs = std::get_if<ast::IfStmt>(&stmt.node)) {
            comptimeEval_->clearError();
            auto val = comptimeEval_->eval(ifs->condition);
            if (!val || val->kind != ComptimeValue::Kind::Bool) {
                addError("comptime condition must be a compile-time constant" +
                          (comptimeEval_->lastError().empty() ? std::string() : ": " + comptimeEval_->lastError()));
                comptimeEval_->clearError();
                continue;
            }
            std::vector<ast::Statement> empty;
            std::vector<ast::Statement>* branch = val->b ? &ifs->thenBody : (ifs->elseBody ? &*ifs->elseBody : &empty);
            checkComptimeBody(*branch);
            for (auto& s : *branch) result.push_back(std::move(s));
            continue;
        }

        bool interpretable = std::get_if<ast::VarDeclStmt>(&stmt.node) || std::get_if<ast::AssignmentStmt>(&stmt.node) ||
                              std::get_if<ast::ForStmt>(&stmt.node) || std::get_if<ast::ExpressionStmt>(&stmt.node) ||
                              std::get_if<ast::ComptimeStmt>(&stmt.node);
        if (interpretable) {
            comptimeEval_->clearError();
            comptimeEval_->execStatement(stmt);
            bool consumed = comptimeEval_->lastError().empty();
            comptimeEval_->clearError();
            if (consumed) continue;
        }

        checkStatement(stmt);
        result.push_back(std::move(stmt));
    }
    body = std::move(result);
}

void TypeChecker::checkStatement(ast::Statement& stmt) {
    currentLine_ = stmt.line;
    currentColumn_ = stmt.column;
    if (auto* n = std::get_if<ast::VarDeclStmt>(&stmt.node)) {
        Type declared = n->varType.empty() ? Type{TypeKind::Unknown}
                                           : resolveDeclaredType(n->varType, "for variable '" + n->name + "'");
        if (n->value) {
            Type exprType = checkExpression(*n->value);
            if (!assignable(*n->value, exprType, declared)) {
                addError("type mismatch in variable '" + n->name + "': declared as " + declared.toString() +
                          ", initialized with " + exprType.toString() + conversionHint(*n->value, exprType, declared));
            }
            rejectSlice(declared.kind == TypeKind::Unknown ? exprType : declared, "stored in a variable");
            consume(*n->value, exprType);
            declareVar(n->name, declared.kind == TypeKind::Unknown ? exprType : declared);
        } else {
            if (declared.isSlice()) n->value = emptySlice(declared);
            declareVar(n->name, declared);
        }
        return;
    }
    if (auto* n = std::get_if<ast::AssignmentStmt>(&stmt.node)) {
        Type exprType = checkExpression(n->value);
        auto varType = lookupVar(n->name);
        if (varType && varType->isSlice()) addError("cannot assign to slice parameter '" + n->name + "'");
        if (varType) {
            requireMutable(n->name, "assign to");
            consume(n->value, exprType);
            reviveVar(n->name);
        }
        if (!varType && functions_.count(n->name)) {
            addError("'" + n->name + "' is a function and cannot be assigned");
        } else if (!varType) {
            addError("variable '" + n->name + "' not declared" + didYouMean(n->name, visibleVarNames()));
        }
        else if (!assignable(n->value, exprType, *varType)) {
            addError("type mismatch in assignment to '" + n->name + "': expected " + varType->toString() +
                      ", got " + exprType.toString() + conversionHint(n->value, exprType, *varType));
        }
        return;
    }
    if (std::get_if<ast::ArrayAssignmentStmt>(&stmt.node)) {
        checkElementAssignment(stmt);
        return;
    }
    if (auto* n = std::get_if<ast::UnsafeStmt>(&stmt.node)) {
        std::vector<ast::Statement> body = std::move(n->body);
        unsafeDepth_++;
        checkBlock(body);
        unsafeDepth_--;
        stmt.node = ast::IfStmt{ast::Expression{ast::BoolExpr{true}}, std::move(body), std::nullopt};
        return;
    }

    if (auto* n = std::get_if<ast::PointerAssignmentStmt>(&stmt.node)) {
        requireUnsafe("writing through a raw pointer");
        Type targetType = checkExpression(n->target);
        if (targetType.kind != TypeKind::Ptr && targetType.kind != TypeKind::Unknown) {
            addError("pointer assignment requires a pointer type, got " + targetType.toString());
        }
        Type valueType = checkExpression(n->value);
        consume(n->value, valueType);
        if (targetType.kind == TypeKind::Ptr && !assignable(n->value, valueType, *targetType.pointee)) {
            addError("type mismatch in pointer assignment: expected " + targetType.pointee->toString() +
                      ", got " + valueType.toString() + conversionHint(n->value, valueType, *targetType.pointee));
        }
        return;
    }
    if (auto* n = std::get_if<ast::FieldAssignmentStmt>(&stmt.node)) {
        Type objType = checkExpression(n->object);
        Type valueType = checkExpression(n->value);
        std::string root = placeRoot(n->object);
        requireMutable(root, "modify");
        consume(n->value, valueType);
        if (!root.empty()) useVar(root);
        if (objType.kind == TypeKind::Box) {
            if (n->field != "value") {
                addError("only the 'value' of a Box can be assigned");
            } else if (!assignable(n->value, valueType, *objType.pointee)) {
                addError("type mismatch assigning to a Box value: expected " + objType.pointee->toString() +
                         ", got " + valueType.toString() + conversionHint(n->value, valueType, *objType.pointee));
            } else {
                ast::Expression box{ast::UnboxExpr{std::make_unique<ast::Expression>(std::move(n->object))}};
                ast::Expression target{ast::AddressOfExpr{std::make_unique<ast::Expression>(std::move(box))}};
                ast::Expression value = std::move(n->value);
                stmt.node = ast::PointerAssignmentStmt{std::move(target), std::move(value)};
            }
            return;
        }
        if (objType.kind != TypeKind::Struct || objType.isSlice() || isDataEnum(objType)) {
            addError("field assignment requires a struct type, got " + objType.toString());
            return;
        }
        auto& fields = structs_[objType.structName];
        auto it = std::find_if(fields.begin(), fields.end(), [&](auto& f) { return f.first == n->field; });
        if (it == fields.end()) {
            addError("struct '" + objType.structName + "' has no field '" + n->field + "'" +
                      didYouMean(n->field, fieldNames(objType.structName)));
        } else if (!assignable(n->value, valueType, it->second)) {
            addError("type mismatch assigning to field '" + n->field + "': expected " + it->second.toString() +
                      ", got " + valueType.toString() + conversionHint(n->value, valueType, it->second));
        }
        return;
    }
    if (auto* n = std::get_if<ast::IfStmt>(&stmt.node)) {
        expectBool(checkExpression(n->condition), "condition");
        FlowState before = flow_;
        checkBlock(n->thenBody);
        FlowState afterThen = flow_;
        flow_ = before;
        if (n->elseBody) checkBlock(*n->elseBody);
        flow_ = mergeBranches({afterThen, flow_}, before);
        return;
    }
    if (auto* n = std::get_if<ast::ForStmt>(&stmt.node)) {
        checkLoop(*n);
        return;
    }
    if (std::get_if<ast::BreakStmt>(&stmt.node)) {
        if (loopDepth_ == 0) addError("'break' outside of a loop");
        jumpOutOfLoop(true);
        return;
    }
    if (std::get_if<ast::ContinueStmt>(&stmt.node)) {
        if (loopDepth_ == 0) addError("'continue' outside of a loop");
        jumpOutOfLoop(false);
        return;
    }
    if (auto* n = std::get_if<ast::ReturnStmt>(&stmt.node)) {
        Type expected = returnTypeStack_.empty() ? Type{TypeKind::Void} : returnTypeStack_.back();
        if (n->value) {
            Type got = checkExpression(*n->value);
            if (!assignable(*n->value, got, expected)) {
                addError("return type mismatch: expected " + expected.toString() + ", got " + got.toString() +
                          conversionHint(*n->value, got, expected));
            }
            consume(*n->value, got);
        } else if (expected.kind != TypeKind::Void) {
            addError("function must return a value of type " + expected.toString());
        }
        flow_.reachable = false;
        return;
    }
    if (auto* n = std::get_if<ast::ExpressionStmt>(&stmt.node)) {
        if (!std::get_if<ast::CallExpr>(&n->expr.node) && !std::get_if<ast::MethodCallExpr>(&n->expr.node)) {
            addError("this expression does nothing, its result is not used");
        }
        checkExpression(n->expr);
        return;
    }
    if (auto* n = std::get_if<ast::ComptimeStmt>(&stmt.node)) {
        checkComptimeBody(n->body);
        return;
    }
    if (std::get_if<ast::MatchStmt>(&stmt.node)) {
        checkMatch(stmt);
        return;
    }
}

void TypeChecker::checkElementAssignment(ast::Statement& stmt) {
    auto& assignment = std::get<ast::ArrayAssignmentStmt>(stmt.node);
    Type valueType = checkExpression(assignment.value);
    consume(assignment.value, valueType);
    ast::Expression element{ast::ArrayAccessExpr{boxed(std::move(assignment.object)),
                                                 boxed(std::move(assignment.index))}};
    Type container;
    Type elementType = checkIndex(element, &container);
    ast::Expression value = std::move(assignment.value);
    if (std::get_if<ast::StringIndexExpr>(&element.node)) {
        addError("strings cannot be modified, build a new string with '++'");
        return;
    }
    if (elementType.kind == TypeKind::Unknown) return;
    std::string root = placeRoot(element);
    if (root.empty()) {
        addError("cannot assign to an element of a temporary value");
        return;
    }
    requireMutable(root, "modify");
    if (!assignable(value, valueType, elementType)) {
        addError("type mismatch in element assignment: expected " + elementType.toString() + ", got " +
                  valueType.toString() + conversionHint(value, valueType, elementType));
    }
    if (container.kind == TypeKind::Map && !assignment.compound) {
        auto& access = std::get<ast::ArrayAccessExpr>(element.node);
        consume(*access.index, *container.keyType);
        ast::MapOpExpr set{ast::MapOp::Set, std::move(access.object), std::move(access.index),
                           boxed(std::move(value))};
        stmt.node = ast::ExpressionStmt{ast::Expression{std::move(set)}};
        return;
    }
    ast::Expression target;
    if (auto* deref = std::get_if<ast::DerefExpr>(&element.node)) {
        target = std::move(*deref->operand);
    } else {
        target = ast::Expression{ast::AddressOfExpr{boxed(std::move(element))}};
    }
    stmt.node = ast::PointerAssignmentStmt{std::move(target), std::move(value)};
}

} // namespace agn::parser
