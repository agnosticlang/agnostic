// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"
#include "misc/suggest.hpp"

#include <cstdio>
#include <set>
#include <unordered_set>

namespace agn::parser {

TypeChecker::TypeChecker(Monomorphizer& monomorphizer, std::string targetOs, std::string targetArch)
    : monomorphizer_(monomorphizer), targetOs_(std::move(targetOs)), targetArch_(std::move(targetArch)) {}

Type TypeChecker::namedType(const std::string& name) {
    if (name == "i64" || name == "int") return Type{TypeKind::I64};
    if (name == "i32") return Type{TypeKind::I32};
    if (name == "i8") return Type{TypeKind::I8};
    if (name == "u64") return Type{TypeKind::U64};
    if (name == "u32") return Type{TypeKind::U32};
    if (name == "u8") return Type{TypeKind::U8};
    if (name == "f64" || name == "float") return Type{TypeKind::F64};
    if (name == "bool") return Type{TypeKind::Bool};
    if (name == "string") return Type{TypeKind::String};
    if (name.empty() || name == "void") return Type{TypeKind::Void};
    if (structs_.count(name)) {
        Type t; t.kind = TypeKind::Struct; t.structName = name;
        return t;
    }
    if (enums_.count(name)) {
        if (enumsLowered_) return Type{TypeKind::I64};
        Type t; t.kind = TypeKind::Enum; t.structName = name;
        return t;
    }
    return Type{TypeKind::Unknown};
}

void TypeChecker::requireUnsafe(const std::string& what) {
    if (unsafeDepth_ == 0) addError(what + " requires an unsafe block");
}

void TypeChecker::expectBool(const Type& type, const std::string& what) {
    if (type.kind == TypeKind::Bool || type.kind == TypeKind::Unknown) return;
    addError(what + " must be bool, got " + type.toString() + conversionHint(type, Type{TypeKind::Bool}));
}

std::string TypeChecker::missingFunctionMessage(const std::string& object, const std::string& member,
                                                const std::optional<Type>& variable, bool objectKnown,
                                                const std::string& suggestion) const {
    if (variable && variable->kind == TypeKind::Struct) {
        return "struct '" + variable->structName + "' has no method '" + member + "'" + suggestion;
    }
    if (variable) return "'" + object + "' has type " + variable->toString() + ", which has no methods";
    if (objectKnown) {
        return "module '" + object + "' has no function '" + member + "'" + suggestion;
    }
    for (const char* module : {"stdio", "math", "string", "os"}) {
        if (object == module) return "module '" + object + "' is not imported, add: import \"" + object + "\"";
    }
    return "unknown module or variable '" + object + "'" + suggestion;
}

void TypeChecker::addError(const std::string& message) {
    errors_.push_back(TypeError{monomorphizer_.sourceNames(message), monomorphizer_.sourceNames(currentFunction_),
                                currentLine_, currentColumn_, currentFile_});
}

std::string TypeChecker::didYouMean(const std::string& name, const std::vector<std::string>& candidates) const {
    auto suggestion = agn::misc::suggestClosest(name, candidates);
    return suggestion ? " (did you mean '" + *suggestion + "'?)" : "";
}

std::vector<std::string> TypeChecker::visibleVarNames() const {
    std::vector<std::string> names;
    for (auto& frame : scopeStack_) {
        for (auto& [name, type] : frame.vars) names.push_back(name);
    }
    return names;
}

std::vector<std::string> TypeChecker::functionNames() const {
    std::vector<std::string> names;
    names.reserve(functions_.size());
    for (auto& [name, sig] : functions_) names.push_back(name);
    return names;
}

std::vector<std::string> TypeChecker::structNames() const {
    std::vector<std::string> names;
    names.reserve(structs_.size());
    for (auto& [name, fields] : structs_) {
        if (name.rfind("__slice_", 0) != 0) names.push_back(name);
    }
    return names;
}

std::vector<std::string> TypeChecker::typeNames() const {
    std::vector<std::string> names = {"i64", "i32", "i8", "u64", "u32", "u8", "f64", "bool", "string", "int", "float"};
    auto structs = structNames();
    names.insert(names.end(), structs.begin(), structs.end());
    for (auto& [name, variants] : enums_) names.push_back(name);
    return names;
}

std::vector<std::string> TypeChecker::fieldNames(const std::string& structName) const {
    std::vector<std::string> names;
    auto it = structs_.find(structName);
    if (it == structs_.end()) return names;
    for (auto& [name, type] : it->second) names.push_back(name);
    return names;
}

bool TypeChecker::checkProgram(ast::Program& program) {
    program_ = &program;
    std::set<std::string> dataNames;
    for (auto& s : program.structs) {
        currentLine_ = s.line;
        currentColumn_ = s.column;
        currentFile_ = s.file;
        if (namedType(s.name).kind != TypeKind::Unknown && !structs_.count(s.name)) {
            addError("'" + s.name + "' is a built-in type name");
        }
        bool added = structs_.emplace(s.name, std::vector<std::pair<std::string, Type>>{}).second;
        bool repeatedEnum = s.isEnum && !dataNames.insert(s.name).second;
        if (!added && !repeatedEnum) {
            addError(std::string(s.isEnum ? "type '" : "struct '") + s.name + "' declared more than once");
        }
    }
    registerEnums(program.enums);
    for (auto& s : program.structs) registerStruct(s);
    for (auto& s : program.structs) {
        std::unordered_set<std::string> visited;
        currentLine_ = s.line;
        currentColumn_ = s.column;
        currentFile_ = s.file;
        if (structContains(s.name, s.name, visited)) {
            addError(std::string(s.isEnum ? "enum" : "struct") + " '" + s.name +
                      "' contains itself by value (use a Box)");
        }
    }
    currentFile_.clear();
    if (!errors_.empty()) return false;

    for (auto& f : program.functions) {
        std::string key = ast::functionKey(f);
        if (functions_.count(key)) {
            currentFile_ = f.file;
            currentLine_ = f.line;
            currentColumn_ = f.column;
            addError("function '" + key + "' is declared more than once");
            continue;
        }
        registerFunctionSignature(key, f);
        if (key == "main") checkMainSignature(f);
    }
    if (!errors_.empty()) return false;
    for (auto& mod : program.modules) moduleNames_.push_back(mod.name);
    currentFile_.clear();

    for (auto& f : program.functions) {
        if (f.isExtern) checkExternSignature(f);
        else checkFunctionBody(f, ast::functionKey(f));
    }

    checkPendingInstantiations();
    if (!errors_.empty()) return false;
    lowerEnums();
    return true;
}

void TypeChecker::checkFunctionBody(ast::Function& func, const std::string& key) {
    currentFunction_ = key;
    currentModule_ = func.module;
    currentFile_ = func.file;
    comptimeEval_.reset();
    scopeStack_.clear();
    scopeStack_.push_back(ScopeFrame{});
    flow_ = FlowState{};
    loops_.clear();
    unsafeDepth_ = func.isUnsafe ? 1 : 0;

    auto& sig = functions_.at(key);
    if (func.receiver) declareParam(func.receiver->name, sig.receiver->second, sig.receiverMode);
    for (size_t i = 0; i < sig.params.size(); i++) {
        currentLine_ = func.params[i].line;
        currentColumn_ = func.params[i].column;
        declareParam(sig.params[i].first, sig.params[i].second, sig.mode(i));
    }

    returnTypeStack_.push_back(sig.returnType);
    for (auto& stmt : func.body) checkStatement(stmt);
    returnTypeStack_.pop_back();
    if (sig.returnType.kind != TypeKind::Void && !blockDiverges(func.body)) {
        currentLine_ = func.line;
        currentColumn_ = func.column;
        addError("'" + key + "' must return a value of type " + sig.returnType.toString() + " on every path");
    }

    scopeStack_.pop_back();
    currentFunction_.clear();
    currentModule_.clear();
    currentFile_.clear();
}

void TypeChecker::checkBlock(std::vector<ast::Statement>& body) {
    scopeStack_.push_back(ScopeFrame{});
    for (auto& stmt : body) checkStatement(stmt);
    scopeStack_.pop_back();
}

void TypeChecker::printErrors() const {
    for (auto& e : errors_) std::fprintf(stderr, "type error in %s: %s\n", e.location.c_str(), e.message.c_str());
}

} // namespace agn::parser
