// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace agn::parser {

void TypeChecker::inferTypes(const std::string& pattern, const Type& actual, const std::vector<std::string>& params,
                             TypeBindings& bindings) {
    if (pattern.empty()) return;
    if (pattern[0] == '*') {
        if (actual.kind == TypeKind::Ptr) inferTypes(pattern.substr(1), *actual.pointee, params, bindings);
        return;
    }
    if (pattern.rfind("[]", 0) == 0) {
        if (actual.isSlice()) inferTypes(pattern.substr(2), *actual.elementType, params, bindings);
        return;
    }
    if (pattern.rfind("func(", 0) == 0) {
        if (actual.kind != TypeKind::Function) return;
        auto parts = splitTypeList(pattern, 5, ')');
        for (size_t i = 0; i < parts.items.size() && i < actual.paramTypes.size(); i++) {
            inferTypes(parts.items[i], actual.paramTypes[i], params, bindings);
        }
        if (pattern.compare(parts.end, 2, "->") == 0) {
            inferTypes(pattern.substr(parts.end + 2), *actual.returnType, params, bindings);
        }
        return;
    }
    if ((pattern.rfind("Box<", 0) == 0 && actual.kind == TypeKind::Box) ||
        (pattern.rfind("Vec<", 0) == 0 && actual.kind == TypeKind::Vec)) {
        inferTypes(pattern.substr(4, pattern.size() - 5), *actual.pointee, params, bindings);
        return;
    }
    if (pattern.rfind("Map<", 0) == 0 && actual.kind == TypeKind::Map) {
        auto parts = splitTypeList(pattern, 4, '>');
        if (parts.items.size() == 2) {
            inferTypes(parts.items[0], *actual.keyType, params, bindings);
            inferTypes(parts.items[1], *actual.pointee, params, bindings);
        }
        return;
    }
    size_t angle = pattern.find('<');
    if (angle != std::string::npos) {
        if (actual.kind != TypeKind::Struct) return;
        const GenericOrigin* origin = monomorphizer_.structOrigin(actual.structName);
        if (!origin || origin->name != pattern.substr(0, angle)) return;
        auto parts = splitTypeList(pattern, angle + 1, '>');
        for (size_t i = 0; i < parts.items.size() && i < origin->args.size(); i++) {
            std::vector<std::string> unresolved;
            inferTypes(parts.items[i], resolveType(origin->args[i], unresolved), params, bindings);
        }
        return;
    }
    if (std::find(params.begin(), params.end(), pattern) == params.end()) return;
    if (actual.kind == TypeKind::Unknown || actual.kind == TypeKind::Void || actual.kind == TypeKind::Array) return;
    std::string name = actual.toString();
    auto [bound, inserted] = bindings.emplace(pattern, name);
    if (!inserted && bound->second != name) {
        addError("conflicting types for '" + pattern + "': " + bound->second + " and " + name +
                 " (pass the type argument explicitly)");
    }
}

std::optional<std::string> TypeChecker::resolveGenericCall(const ast::Function& tmpl,
                                                           std::vector<ast::Expression>& args,
                                                           std::vector<Type>& argTypes) {
    std::vector<std::string> typeParams;
    std::vector<const ast::Parameter*> runtimeParams;
    bool onlyTypes = true;
    for (auto& p : tmpl.params) {
        if (!p.isComptime) runtimeParams.push_back(&p);
        else if (p.type == "type") typeParams.push_back(p.name);
        else onlyTypes = false;
    }

    std::optional<std::string> concrete;
    if (args.size() == tmpl.params.size()) {
        concrete = monomorphizer_.instantiateExplicit(tmpl, args);
    } else if (onlyTypes && args.size() == runtimeParams.size()) {
        size_t errorsBefore = errors_.size();
        for (auto& a : args) argTypes.push_back(checkExpression(a));
        TypeBindings bindings;
        for (size_t i = 0; i < args.size(); i++) {
            if (!integerConstant(args[i])) inferTypes(runtimeParams[i]->type, argTypes[i], typeParams, bindings);
        }
        for (size_t i = 0; i < args.size(); i++) {
            if (!integerConstant(args[i])) continue;
            if (bindings.count(runtimeParams[i]->type)) continue;
            inferTypes(runtimeParams[i]->type, argTypes[i], typeParams, bindings);
        }
        if (errors_.size() != errorsBefore) return std::nullopt;
        std::vector<std::string> typeArgs;
        for (auto& name : typeParams) {
            auto found = bindings.find(name);
            if (found == bindings.end()) {
                addError("cannot infer type argument '" + name + "' of '" + tmpl.name + "' (pass it explicitly)");
                return std::nullopt;
            }
            typeArgs.push_back(found->second);
        }
        concrete = monomorphizer_.instantiate(tmpl, typeArgs);
    } else {
        std::string expected = std::to_string(tmpl.params.size());
        if (onlyTypes) expected += " or " + std::to_string(runtimeParams.size());
        addError("function '" + tmpl.name + "' expects " + expected + " arguments, got " + std::to_string(args.size()));
        return std::nullopt;
    }

    for (auto& error : monomorphizer_.takeErrors()) {
        errors_.push_back(TypeError{error.message, currentFunction_, currentLine_, currentColumn_, currentFile_});
    }
    absorbInstantiations();
    return concrete;
}

void TypeChecker::absorbInstantiations() {
    auto structs = monomorphizer_.takeStructs();
    for (auto& s : structs) structs_[s.name] = {};
    std::string savedFunction = currentFunction_;
    std::string savedFile = currentFile_;
    size_t savedLine = currentLine_;
    size_t savedColumn = currentColumn_;
    for (auto& s : structs) {
        registerStruct(s);
        pendingStructs_.push_back(std::move(s));
    }
    for (auto& f : monomorphizer_.takeFunctions()) {
        registerFunctionSignature(ast::functionKey(f), f);
        pendingFunctions_.push_back(std::move(f));
    }
    currentFunction_ = savedFunction;
    currentFile_ = savedFile;
    currentLine_ = savedLine;
    currentColumn_ = savedColumn;
}

void TypeChecker::checkPendingInstantiations() {
    std::vector<ast::Function> checked;
    while (!pendingFunctions_.empty()) {
        ast::Function function = std::move(pendingFunctions_.front());
        pendingFunctions_.pop_front();
        checkFunctionBody(function, ast::functionKey(function));
        checked.push_back(std::move(function));
    }
    comptimeEval_.reset();
    for (auto& f : checked) program_->functions.push_back(std::move(f));
    for (auto& s : pendingStructs_) program_->structs.push_back(std::move(s));
    pendingStructs_.clear();
}

} // namespace agn::parser
