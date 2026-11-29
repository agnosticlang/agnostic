// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"

#include <algorithm>

namespace agn::parser {

bool TypeChecker::isCopyType(const Type& type) const {
    if (type.kind == TypeKind::String || type.kind == TypeKind::Function || type.kind == TypeKind::Box ||
        type.kind == TypeKind::Vec || type.kind == TypeKind::Map) {
        return false;
    }
    if (type.kind == TypeKind::Array) return isCopyType(*type.elementType);
    if (type.kind != TypeKind::Struct || type.isSlice()) return true;
    auto found = structs_.find(type.structName);
    if (found == structs_.end()) return true;
    for (auto& [name, fieldType] : found->second) {
        if (!isCopyType(fieldType)) return false;
    }
    return true;
}

std::optional<TypeChecker::VarRef> TypeChecker::findVar(const std::string& name) const {
    for (size_t i = scopeStack_.size(); i-- > 0;) {
        auto found = scopeStack_[i].ids.find(name);
        if (found != scopeStack_[i].ids.end()) return VarRef{found->second, i};
    }
    return std::nullopt;
}

void TypeChecker::useVar(const std::string& name) {
    auto var = findVar(name);
    if (var && flow_.moved.count(var->id)) addError("use of moved value '" + name + "'");
}

void TypeChecker::reviveVar(const std::string& name) {
    if (auto var = findVar(name)) flow_.moved.erase(var->id);
}

void TypeChecker::captureByValue(ast::FunctionLiteralExpr& lit) {
    lit.byValue = true;
    for (auto& name : lit.capturedVars) {
        auto type = lookupVar(name);
        if (!type) continue;
        if (type->isSlice()) {
            addError("a closure that is stored or returned cannot capture slice '" + name + "'");
            continue;
        }
        ast::Expression captured{ast::IdentifierExpr{name}};
        consume(captured, *type);
    }
}

void TypeChecker::consume(ast::Expression& expr, const Type& type) {
    checkCopySize(type);
    if (auto* temp = std::get_if<ast::TempExpr>(&expr.node)) {
        ast::Expression owned = std::move(*temp->operand);
        expr = std::move(owned);
        if (auto* literal = std::get_if<ast::FunctionLiteralExpr>(&expr.node)) captureByValue(*literal);
        return;
    }
    if (auto* literal = std::get_if<ast::FunctionLiteralExpr>(&expr.node)) {
        captureByValue(*literal);
        return;
    }
    if (isCopyType(type)) return;
    if (auto* ident = std::get_if<ast::IdentifierExpr>(&expr.node)) {
        auto var = findVar(ident->name);
        if (!var) return;
        for (size_t i = var->frame + 1; i < scopeStack_.size(); i++) {
            if (scopeStack_[i].isClosure) {
                addError("cannot move captured variable '" + ident->name + "' out of a closure (use clone)");
                return;
            }
        }
        if (frozen_.count(var->id)) {
            addError("cannot move '" + ident->name + "' while a match arm borrows its data");
            return;
        }
        if (bindings_.count(var->id)) {
            addError("cannot move '" + ident->name + "': a match binding only borrows (use clone or 'match own')");
            return;
        }
        if (scopeStack_[var->frame].borrowed.count(ident->name)) {
            addError("cannot move '" + ident->name + "': the function does not own this parameter (use clone, or "
                     "declare it 'own')");
            return;
        }
        flow_.moved.insert(var->id);
        auto moved = std::make_unique<ast::Expression>(std::move(expr));
        expr = ast::Expression{ast::MoveExpr{std::move(moved)}};
        return;
    }
    bool isElement = std::get_if<ast::ArrayAccessExpr>(&expr.node) != nullptr;
    if (auto* deref = std::get_if<ast::DerefExpr>(&expr.node)) {
        isElement = std::get_if<ast::ElementPtrExpr>(&deref->operand->node) != nullptr;
        if (!isElement) addError("cannot move a value out through a raw pointer (use clone or replace)");
    }
    if (isElement || std::get_if<ast::FieldAccessExpr>(&expr.node) || std::get_if<ast::UnboxExpr>(&expr.node)) {
        addError("cannot move " + std::string(isElement ? "an element" : "a field") +
                 " out of its owner (use clone or replace)");
    }
}

static void addMoved(TypeChecker::FlowState& into, const TypeChecker::FlowState& from) {
    if (!from.reachable) return;
    into.moved.insert(from.moved.begin(), from.moved.end());
    into.reachable = true;
}

TypeChecker::FlowState TypeChecker::mergeBranches(const std::vector<FlowState>& branches, const FlowState& before) {
    FlowState result;
    result.reachable = false;
    for (auto& branch : branches) addMoved(result, branch);
    if (!result.reachable) result.moved = before.moved;
    return result;
}

void TypeChecker::jumpOutOfLoop(bool isBreak) {
    if (!loops_.empty()) {
        auto& exits = isBreak ? loops_.back().breaks : loops_.back().continues;
        exits.push_back(flow_);
    }
    flow_.reachable = false;
}

void TypeChecker::checkLoop(ast::ForStmt& loop) {
    size_t line = currentLine_;
    size_t column = currentColumn_;
    FlowState entry = flow_;
    loops_.push_back(LoopFlow{nextVarId_, {}, {}});
    if (loop.condition) expectBool(checkExpression(*loop.condition), "loop condition");
    FlowState afterCondition = flow_;
    loopDepth_++;
    checkBlock(loop.body);
    loopDepth_--;
    LoopFlow exits = std::move(loops_.back());
    loops_.pop_back();

    FlowState back;
    back.reachable = false;
    addMoved(back, flow_);
    for (auto& state : exits.continues) addMoved(back, state);

    currentLine_ = line;
    currentColumn_ = column;
    for (int id : back.moved) {
        if (id < exits.firstInnerId && !entry.moved.count(id)) {
            addError("'" + varNames_.at(id) + "' is moved inside a loop and not assigned again before the next iteration");
        }
    }

    FlowState result;
    result.reachable = false;
    if (loop.condition) {
        addMoved(result, afterCondition);
        addMoved(result, back);
    }
    for (auto& state : exits.breaks) addMoved(result, state);
    if (!result.reachable) result.moved = entry.moved;
    flow_ = std::move(result);
}

Type TypeChecker::checkOwnershipBuiltin(ast::Expression& expr) {
    auto& call = std::get<ast::CallExpr>(expr.node);
    std::string name = call.function;
    size_t expected = name == "clone" || name == "box" ? 1 : 2;
    if (call.args.size() != expected) {
        addError("'" + name + "' expects " + std::to_string(expected) + " argument(s)");
        return Type{TypeKind::Unknown};
    }
    size_t value = name == "replace" ? 1 : 0;
    if (name != "swap" && std::get_if<ast::ArgModeExpr>(&call.args[value].node)) {
        addError("the value passed to '" + name + "' takes no 'mut' or 'own'");
        return Type{TypeKind::Unknown};
    }
    if (name == "box") {
        Type type = checkExpression(call.args[0]);
        if (type.kind == TypeKind::Void) addError("'box' needs a value");
        rejectSlice(type, "stored in a Box");
        consume(call.args[0], type);
        Type result{TypeKind::Box};
        result.pointee = std::make_shared<Type>(type);
        auto value = std::make_unique<ast::Expression>(std::move(call.args[0]));
        expr.node = ast::BoxExpr{std::move(value)};
        return result;
    }
    if (name == "clone") {
        Type type = checkExpression(call.args[0]);
        return lowerClone(expr, type);
    }

    std::vector<Type> types;
    for (auto& arg : call.args) types.push_back(checkExpression(arg));
    if (types[0].isSlice()) addError("'" + name + "' cannot be applied to a slice");
    if (name == "swap") {
        checkArgumentMode(call.args[0], ast::ParamMode::Mut, types[0], types[0], "argument 0 of 'swap'");
        checkArgumentMode(call.args[1], ast::ParamMode::Mut, types[1], types[0], "argument 1 of 'swap'");
        checkSwapKeepsPlaces(call.args[0], call.args[1]);
        return Type{TypeKind::Void};
    }
    checkArgumentMode(call.args[0], ast::ParamMode::Mut, types[0], types[0], "argument 0 of 'replace'");
    if (!assignableValue(call.args[1], types[1], types[0])) {
        addError("'replace' expects a value of type " + types[0].toString() + ", got " + types[1].toString());
    }
    consume(call.args[1], types[1]);
    return types[0];
}

Type TypeChecker::lowerClone(ast::Expression& expr, const Type& type) {
    auto& call = std::get<ast::CallExpr>(expr.node);
    if (isCopyType(type)) {
        ast::Expression value = std::move(call.args[0]);
        expr = std::move(value);
        return type;
    }
    if (type.kind == TypeKind::String) {
        auto left = std::make_unique<ast::Expression>(std::move(call.args[0]));
        auto right = std::make_unique<ast::Expression>(ast::Expression{ast::StringExpr{""}});
        expr.node = ast::BinaryExpr{ast::BinaryOp::Concat, std::move(left), std::move(right)};
        return type;
    }
    if (type.kind == TypeKind::Vec && isCopyType(*type.pointee)) {
        auto vec = std::make_unique<ast::Expression>(std::move(call.args[0]));
        expr.node = ast::VecOpExpr{ast::VecOp::Clone, std::move(vec), nullptr};
        return type;
    }
    if (type.kind == TypeKind::Map && isCopyType(*type.pointee)) {
        auto map = std::make_unique<ast::Expression>(std::move(call.args[0]));
        expr.node = ast::MapOpExpr{ast::MapOp::Clone, std::move(map), nullptr, nullptr};
        return type;
    }
    auto* source = std::get_if<ast::IdentifierExpr>(&call.args[0].node);
    if (type.kind == TypeKind::Struct && source) {
        std::string variable = source->name;
        ast::StructLiteralExpr copy;
        copy.structName = type.structName;
        for (auto& [fieldName, fieldType] : structs_.at(type.structName)) {
            auto object = std::make_unique<ast::Expression>(ast::Expression{ast::IdentifierExpr{variable}});
            ast::Expression value{ast::FieldAccessExpr{std::move(object), fieldName}};
            if (fieldType.kind == TypeKind::String) {
                auto left = std::make_unique<ast::Expression>(std::move(value));
                auto right = std::make_unique<ast::Expression>(ast::Expression{ast::StringExpr{""}});
                value = ast::Expression{ast::BinaryExpr{ast::BinaryOp::Concat, std::move(left), std::move(right)}};
            } else if (!isCopyType(fieldType)) {
                addError("cannot clone '" + type.toString() + "' yet: " +
                         (isDataEnum(type) ? std::string("its data") : "field '" + fieldName + "'") + " has type " +
                         fieldType.toString());
                return type;
            }
            copy.fields.push_back({fieldName, std::move(value)});
        }
        expr.node = std::move(copy);
        return type;
    }
    addError("cannot clone a value of type " + type.toString() +
             (type.kind == TypeKind::Struct ? " unless it is a variable" : " yet"));
    return type;
}

} // namespace agn::parser
