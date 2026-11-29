// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace agn::parser {

std::optional<Type> TypeChecker::lookupVar(const std::string& name) {
    for (int i = static_cast<int>(scopeStack_.size()) - 1; i >= 0; i--) {
        auto it = scopeStack_[i].vars.find(name);
        if (it != scopeStack_[i].vars.end()) {
            for (size_t j = i + 1; j < scopeStack_.size(); j++) {
                if (scopeStack_[j].isClosure) {
                    auto& caps = *scopeStack_[j].captureSet;
                    if (std::find(caps.begin(), caps.end(), name) == caps.end()) caps.push_back(name);
                }
            }
            return it->second;
        }
    }
    return std::nullopt;
}

void TypeChecker::declareVar(const std::string& name, const Type& type) {
    auto& frame = scopeStack_.back();
    if (frame.vars.count(name)) addError("'" + name + "' is already declared in this block");
    frame.vars[name] = type;
    frame.readOnly.erase(name);
    frame.borrowed.erase(name);
    frame.ids[name] = nextVarId_;
    varNames_[nextVarId_] = name;
    nextVarId_++;
}

void TypeChecker::declareParam(const std::string& name, const Type& type, ast::ParamMode mode) {
    declareVar(name, type);
    if (mode == ast::ParamMode::Read) scopeStack_.back().readOnly.insert(name);
    if (mode != ast::ParamMode::Own) scopeStack_.back().borrowed.insert(name);
}

bool TypeChecker::isReadOnly(const std::string& name) const {
    for (auto frame = scopeStack_.rbegin(); frame != scopeStack_.rend(); ++frame) {
        if (frame->vars.count(name)) return frame->readOnly.count(name) != 0;
    }
    return false;
}

bool TypeChecker::isFrozen(const std::string& name) const {
    auto var = findVar(name);
    return var && frozen_.count(var->id);
}

void TypeChecker::requireMutable(const std::string& name, const std::string& action) {
    if (!name.empty() && isFrozen(name)) {
        addError("cannot " + action + " '" + name + "' while a match arm borrows its data");
        return;
    }
    if (name.empty() || !isReadOnly(name)) return;
    auto var = findVar(name);
    if (var && bindings_.count(var->id)) {
        addError("cannot " + action + " '" + name + "': it is read-only, use 'match own' to take the data");
        return;
    }
    addError("cannot " + action + " '" + name + "': it is a read-only parameter (declare it 'mut' or 'own')");
}

std::string placeRoot(const ast::Expression& expr) {
    if (auto* n = std::get_if<ast::UnboxExpr>(&expr.node)) return n->testEmpty ? "" : placeRoot(*n->box);
    if (auto* n = std::get_if<ast::IdentifierExpr>(&expr.node)) return n->name;
    if (auto* n = std::get_if<ast::FieldAccessExpr>(&expr.node)) return placeRoot(*n->object);
    if (auto* n = std::get_if<ast::ArrayAccessExpr>(&expr.node)) return placeRoot(*n->object);
    if (auto* n = std::get_if<ast::DerefExpr>(&expr.node)) {
        if (auto* element = std::get_if<ast::ElementPtrExpr>(&n->operand->node)) return placeRoot(*element->data);
    }
    if (auto* n = std::get_if<ast::MakeSliceExpr>(&expr.node)) {
        if (n->vec) return placeRoot(*n->vec);
        if (auto* address = std::get_if<ast::AddressOfExpr>(&n->data->node)) return placeRoot(*address->operand);
        return placeRoot(*n->data);
    }
    return "";
}

bool isRawPlace(const ast::Expression& expr) {
    if (auto* n = std::get_if<ast::DerefExpr>(&expr.node)) {
        return std::get_if<ast::ElementPtrExpr>(&n->operand->node) == nullptr;
    }
    auto* made = std::get_if<ast::MakeSliceExpr>(&expr.node);
    return made && made->fromPointer;
}

bool TypeChecker::assignableValue(const ast::Expression& expr, const Type& from, const Type& to) const {
    return assignable(expr, from, to);
}

void TypeChecker::checkArgumentMode(ast::Expression& arg, ast::ParamMode mode, const Type& type, const Type& paramType,
                                    const std::string& what) {
    std::optional<ast::ParamMode> written;
    if (auto* wrapped = std::get_if<ast::ArgModeExpr>(&arg.node)) {
        written = wrapped->mode;
        ast::Expression inner = std::move(*wrapped->operand);
        arg = std::move(inner);
    }
    std::string root = placeRoot(arg);

    if (mode == ast::ParamMode::Read) {
        checkCopySize(paramType);
        if (written) addError(what + " is read-only, remove 'mut' or 'own'");
        return;
    }
    if (mode == ast::ParamMode::Own) {
        if (written == ast::ParamMode::Mut) addError(what + " takes ownership, write 'own' instead of 'mut'");
        else if (!written && !root.empty() && !isCopyType(paramType)) {
            addError(what + " takes ownership, write 'own' before the argument");
        }
        consume(arg, type);
        return;
    }
    if (written != ast::ParamMode::Mut) {
        addError(what + " is modified by the call, write 'mut' before the argument");
        return;
    }
    if (!isRawPlace(arg)) {
        if (root.empty()) {
            addError(what + " needs a variable, field, or element that can be modified");
            return;
        }
        requireMutable(root, "modify");
    }
    if (type.kind != TypeKind::Unknown && !(type == paramType)) {
        addError(what + " is 'mut', its type must be exactly " + paramType.toString() + ", got " + type.toString());
    }
    if (!paramType.isSlice()) {
        ast::Expression address{ast::AddressOfExpr{std::make_unique<ast::Expression>(std::move(arg)), true}};
        arg = std::move(address);
    } else if (auto* slice = std::get_if<ast::MakeSliceExpr>(&arg.node)) {
        slice->exclusive = true;
    }
}

} // namespace agn::parser
