// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace agn::parser {

Type TypeChecker::checkCall(ast::Expression& expr) {
    auto* n = std::get_if<ast::CallExpr>(&expr.node);
    bool isBuiltin = n->function == "clone" || n->function == "replace" || n->function == "swap" ||
                     n->function == "box";
    if (isBuiltin && !functions_.count(n->function) && !lookupVar(n->function)) {
        Type result = checkOwnershipBuiltin(expr);
        if (auto* call = std::get_if<ast::CallExpr>(&expr.node)) {
            if (call->args.size() == 2 && call->function == "swap") {
                ast::SwapExpr lowered{std::make_unique<ast::Expression>(std::move(call->args[0])),
                                      std::make_unique<ast::Expression>(std::move(call->args[1]))};
                expr.node = std::move(lowered);
            } else if (call->args.size() == 2 && call->function == "replace") {
                ast::ReplaceExpr lowered{std::make_unique<ast::Expression>(std::move(call->args[0])),
                                         std::make_unique<ast::Expression>(std::move(call->args[1]))};
                expr.node = std::move(lowered);
            }
        }
        return result;
    }
    std::string resolvedName = n->function;

    std::vector<Type> checkedTypes;
    const ast::Function* tmpl = monomorphizer_.functionTemplate(resolvedName);
    if (tmpl && !lookupVar(n->function)) {
        auto concrete = resolveGenericCall(*tmpl, n->args, checkedTypes);
        if (!concrete) return Type{TypeKind::Unknown};
        n->function = *concrete;
        resolvedName = *concrete;
    }

    auto it = functions_.find(resolvedName);
    if (it != functions_.end()) {
        auto& sig = it->second;
        if (sig.isUnsafe) requireUnsafe("calling unsafe function '" + n->function + "'");
        if (n->args.size() != sig.params.size()) {
            addError("function '" + n->function + "' expects " + std::to_string(sig.params.size()) +
                      " arguments, got " + std::to_string(n->args.size()));
        }
        for (size_t i = 0; i < n->args.size() && i < sig.params.size(); i++) {
            Type argType = i < checkedTypes.size() ? checkedTypes[i] : checkExpression(n->args[i]);
            checkArgumentMode(n->args[i], sig.mode(i), argType, sig.params[i].second,
                              "argument " + std::to_string(i) + " of '" + n->function + "'");
            if (sig.passedByReference(i)) continue;
            if (!assignable(n->args[i], argType, sig.params[i].second)) {
                addError("argument " + std::to_string(i) + " of '" + n->function + "': expected " +
                          sig.params[i].second.toString() + ", got " + argType.toString() +
                          conversionHint(n->args[i], argType, sig.params[i].second));
            }
        }
        std::vector<CallAccess> accesses;
        for (size_t i = 0; i < n->args.size() && i < sig.params.size(); i++) {
            accesses.push_back(CallAccess{&n->args[i], "", sig.mode(i), sig.params[i].second});
        }
        checkExclusivity(accesses);
        return sig.returnType;
    }
    auto localType = lookupVar(n->function);
    if (localType && localType->kind == TypeKind::Function) {
        useVar(n->function);
        if (n->args.size() != localType->paramTypes.size()) {
            addError("closure call expects " + std::to_string(localType->paramTypes.size()) +
                      " arguments, got " + std::to_string(n->args.size()));
        }
        for (size_t i = 0; i < n->args.size() && i < localType->paramTypes.size(); i++) {
            Type argType = checkExpression(n->args[i]);
            checkArgumentMode(n->args[i], ast::ParamMode::Read, argType, localType->paramTypes[i],
                              "argument " + std::to_string(i) + " of closure call");
            if (!assignable(n->args[i], argType, localType->paramTypes[i])) {
                addError("argument " + std::to_string(i) + " of closure call: expected " +
                          localType->paramTypes[i].toString() + ", got " + argType.toString() +
                          conversionHint(n->args[i], argType, localType->paramTypes[i]));
            }
        }
        return *localType->returnType;
    }
    {
        auto candidates = functionNames();
        auto varNames = visibleVarNames();
        candidates.insert(candidates.end(), varNames.begin(), varNames.end());
        if (auto variable = lookupVar(n->function)) {
            addError("'" + n->function + "' has type " + variable->toString() + " and cannot be called");
        } else {
            addError("function '" + n->function + "' not declared" + didYouMean(n->function, candidates));
        }
    }
    for (auto& a : n->args) checkExpression(a);
    return Type{TypeKind::Unknown};
}

Type TypeChecker::checkMethodCall(ast::Expression& expr) {
    auto* n = std::get_if<ast::MethodCallExpr>(&expr.node);
    if (!n->receiver && dataEnums_.count(n->object) && !lookupVar(n->object)) {
        std::string name = n->object;
        std::string variant = n->member;
        std::vector<ast::Expression> arguments = std::move(n->args);
        return constructVariant(expr, name, variant, std::move(arguments));
    }
    std::optional<Type> localType;
    std::string receiverRoot = n->object;
    if (n->receiver) {
        localType = checkExpression(*n->receiver);
        receiverRoot = placeRoot(*n->receiver);
        if (localType->kind == TypeKind::Unknown) {
            for (auto& a : n->args) checkExpression(a);
            return Type{TypeKind::Unknown};
        }
        if (localType->kind != TypeKind::Vec && localType->kind != TypeKind::Map &&
            (localType->kind != TypeKind::Struct || localType->isSlice())) {
            addError("a value of type " + localType->toString() + " has no methods");
            for (auto& a : n->args) checkExpression(a);
            return Type{TypeKind::Unknown};
        }
    } else {
        localType = lookupVar(n->object);
        if (localType) useVar(n->object);
    }
    if (localType && localType->kind == TypeKind::Vec) {
        auto vec = n->receiver ? std::move(n->receiver)
                               : boxed(ast::Expression{ast::IdentifierExpr{n->object}});
        return checkVecMethod(expr, std::move(vec), *localType);
    }
    if (localType && localType->kind == TypeKind::Map) {
        auto map = n->receiver ? std::move(n->receiver)
                               : boxed(ast::Expression{ast::IdentifierExpr{n->object}});
        return checkMapMethod(expr, std::move(map), *localType);
    }
    if (localType && localType->kind == TypeKind::Struct) {
        auto& fields = structs_[localType->structName];
        auto fieldIt = std::find_if(fields.begin(), fields.end(),
                                     [&](auto& f) { return f.first == n->member; });
        if (fieldIt != fields.end() && fieldIt->second.kind == TypeKind::Function) {
            n->kind = ast::MethodCallKind::StructField;
            n->resolvedStructName = localType->structName;
            auto& fnType = fieldIt->second;
            if (n->args.size() != fnType.paramTypes.size()) {
                addError("field '" + n->member + "' expects " + std::to_string(fnType.paramTypes.size()) +
                          " arguments, got " + std::to_string(n->args.size()));
            }
            for (size_t i = 0; i < n->args.size() && i < fnType.paramTypes.size(); i++) {
                Type argType = checkExpression(n->args[i]);
                checkArgumentMode(n->args[i], ast::ParamMode::Read, argType, fnType.paramTypes[i],
                                  "argument " + std::to_string(i) + " of '" + n->member + "'");
                if (!assignable(n->args[i], argType, fnType.paramTypes[i])) {
                    addError("argument " + std::to_string(i) + " of '" + n->member + "': expected " +
                              fnType.paramTypes[i].toString() + ", got " + argType.toString() +
                              conversionHint(n->args[i], argType, fnType.paramTypes[i]));
                }
            }
            return *fnType.returnType;
        }
    }

    std::string key;
    bool isMethod = localType && localType->kind == TypeKind::Struct;
    if (isMethod) {
        n->kind = ast::MethodCallKind::Method;
        n->resolvedStructName = localType->structName;
        key = localType->structName + "." + n->member;
    } else {
        key = n->object + "." + n->member;
    }

    std::vector<Type> checkedTypes;
    if (isMethod) {
        if (const ast::Function* tmpl = monomorphizer_.methodTemplate(localType->structName, n->member)) {
            auto concrete = resolveGenericCall(*tmpl, n->args, checkedTypes);
            if (!concrete) return Type{TypeKind::Unknown};
            n->member = *concrete;
            key = localType->structName + "." + n->member;
        }
    }

    auto it = functions_.find(key);
    if (it == functions_.end()) {
        bool objectKnown = isMethod ||
            std::find(moduleNames_.begin(), moduleNames_.end(), n->object) != moduleNames_.end();
        std::string suggestion;
        if (objectKnown) {
            std::string prefix = (isMethod ? localType->structName : n->object) + ".";
            std::vector<std::string> members;
            for (auto& fname : functionNames()) {
                if (fname.rfind(prefix, 0) == 0) members.push_back(fname.substr(prefix.size()));
            }
            if (isMethod) {
                auto fields = fieldNames(localType->structName);
                members.insert(members.end(), fields.begin(), fields.end());
            }
            suggestion = didYouMean(n->member, members);
        } else {
            auto candidates = moduleNames_;
            auto varNames = visibleVarNames();
            candidates.insert(candidates.end(), varNames.begin(), varNames.end());
            suggestion = didYouMean(n->object, candidates);
        }
        addError(missingFunctionMessage(n->object, n->member, localType, objectKnown, suggestion));
        for (auto& a : n->args) checkExpression(a);
        return Type{TypeKind::Unknown};
    }
    auto& sig = it->second;
    if (isMethod && !sig.isExported && sig.module != currentModule_) {
        addError("method '" + n->member + "' of '" + localType->structName + "' is private, declare it with 'pub'");
    }
    if (sig.isUnsafe) requireUnsafe("calling unsafe function '" + key + "'");
    if (isMethod && sig.receiverMode == ast::ParamMode::Mut && !receiverRoot.empty()) {
        requireMutable(receiverRoot, "call a 'mut' method on");
    }
    if (n->args.size() != sig.params.size()) {
        addError("function '" + key + "' expects " + std::to_string(sig.params.size()) +
                  " arguments, got " + std::to_string(n->args.size()));
    }
    for (size_t i = 0; i < n->args.size() && i < sig.params.size(); i++) {
        Type argType = i < checkedTypes.size() ? checkedTypes[i] : checkExpression(n->args[i]);
        checkArgumentMode(n->args[i], sig.mode(i), argType, sig.params[i].second,
                          "argument " + std::to_string(i) + " of '" + key + "'");
        if (sig.passedByReference(i)) continue;
        if (!assignable(n->args[i], argType, sig.params[i].second)) {
            addError("argument " + std::to_string(i) + " of '" + key + "': expected " +
                      sig.params[i].second.toString() + ", got " + argType.toString() +
                      (printHint(key, argType).empty() ? conversionHint(n->args[i], argType, sig.params[i].second)
                                                     : printHint(key, argType)));
        }
    }
    std::vector<CallAccess> accesses;
    if (isMethod) {
        accesses.push_back(CallAccess{n->receiver.get(), n->receiver ? "" : n->object, sig.receiverMode,
                                      *localType});
    }
    for (size_t i = 0; i < n->args.size() && i < sig.params.size(); i++) {
        accesses.push_back(CallAccess{&n->args[i], "", sig.mode(i), sig.params[i].second});
    }
    checkExclusivity(accesses);
    if (isMethod && sig.receiverMode != ast::ParamMode::Read) n->exclusiveReceiver = true;
    if (isMethod && sig.receiverMode == ast::ParamMode::Own) {
        if (n->receiver) {
            consume(*n->receiver, *localType);
        } else {
            ast::Expression receiver{ast::IdentifierExpr{n->object}};
            consume(receiver, *localType);
        }
    }
    return sig.returnType;
}

} // namespace agn::parser
