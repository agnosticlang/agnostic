// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace agn::parser {

Type TypeChecker::sliceType(const Type& element) {
    Type lowered = element;
    lowerType(lowered);
    std::string name = "__slice_";
    for (char c : lowered.toString()) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') name += c;
        else name += "_x" + std::to_string(static_cast<unsigned char>(c)) + "_";
    }
    if (!structs_.count(name)) {
        Type data{TypeKind::Ptr};
        data.pointee = std::make_shared<Type>(lowered);
        structs_[name] = {{"data", data}, {"len", Type{TypeKind::I64}}};
    }
    Type slice{TypeKind::Struct};
    slice.structName = name;
    slice.elementType = std::make_shared<Type>(element);
    return slice;
}

Type TypeChecker::parseTypeStr(const std::string& s, size_t& pos, std::vector<std::string>& unresolved) {
    if (s.compare(pos, 2, "[]") == 0) {
        pos += 2;
        return sliceType(parseTypeStr(s, pos, unresolved));
    }
    if (pos < s.size() && s[pos] == '*') {
        pos++;
        Type t;
        t.kind = TypeKind::Ptr;
        t.pointee = std::make_shared<Type>(parseTypeStr(s, pos, unresolved));
        return t;
    }
    if (pos < s.size() && s[pos] == '[') {
        size_t close = s.find(']', pos);
        Type t{TypeKind::Array};
        t.arraySize = std::strtoull(s.c_str() + pos + 1, nullptr, 10);
        pos = close + 1;
        t.elementType = std::make_shared<Type>(parseTypeStr(s, pos, unresolved));
        return t;
    }
    if (s.compare(pos, 4, "Box<") == 0 || s.compare(pos, 4, "Vec<") == 0) {
        Type t{s[pos] == 'B' ? TypeKind::Box : TypeKind::Vec};
        pos += 4;
        t.pointee = std::make_shared<Type>(parseTypeStr(s, pos, unresolved));
        if (pos < s.size() && s[pos] == '>') pos++;
        return t;
    }
    if (s.compare(pos, 4, "Map<") == 0) {
        Type t{TypeKind::Map};
        pos += 4;
        t.keyType = std::make_shared<Type>(parseTypeStr(s, pos, unresolved));
        bool hasValue = pos < s.size() && s[pos] == ',';
        if (hasValue) pos++;
        t.pointee = std::make_shared<Type>(hasValue ? parseTypeStr(s, pos, unresolved) : Type{TypeKind::Unknown});
        bool closed = pos < s.size() && s[pos] == '>';
        if (closed) pos++;
        if (!hasValue || !closed) addError("a Map takes two types, as in Map<string, int>");
        return t;
    }
    if (s.compare(pos, 5, "func(") == 0) {
        pos += 5;
        std::vector<Type> params;
        while (pos < s.size() && s[pos] != ')') {
            params.push_back(parseTypeStr(s, pos, unresolved));
            if (pos < s.size() && s[pos] == ',') pos++;
        }
        if (pos < s.size()) pos++;
        if (s.compare(pos, 2, "->") == 0) pos += 2;
        Type ret = parseTypeStr(s, pos, unresolved);

        Type t;
        t.kind = TypeKind::Function;
        t.paramTypes = std::move(params);
        t.returnType = std::make_shared<Type>(ret);
        return t;
    }

    size_t start = pos;
    while (pos < s.size() && s[pos] != ',' && s[pos] != ')' && s[pos] != '>') pos++;
    std::string name = s.substr(start, pos - start);
    Type t = namedType(name);
    if (t.kind == TypeKind::Unknown) unresolved.push_back(name);
    return t;
}

Type TypeChecker::resolveType(const std::string& text, std::vector<std::string>& unresolved) {
    if (text.empty()) return Type{TypeKind::Void};
    size_t pos = 0;
    return parseTypeStr(text, pos, unresolved);
}

Type TypeChecker::resolveDeclaredType(const std::string& text, const std::string& context) {
    std::vector<std::string> unresolved;
    Type t = resolveType(text, unresolved);
    for (auto& name : unresolved) {
        addError("unknown type '" + name + "' " + context + didYouMean(name, typeNames()));
    }
    checkMapKeyTypes(t, context);
    return t;
}

void TypeChecker::checkMapKeyTypes(const Type& type, const std::string& context) {
    if (type.kind == TypeKind::Map) {
        const Type& key = *type.keyType;
        bool plainEnum = key.kind == TypeKind::Enum && !dataEnums_.count(key.structName);
        if (!plainEnum && !key.isInteger() && key.kind != TypeKind::Bool && key.kind != TypeKind::String &&
            key.kind != TypeKind::Unknown) {
            addError("a Map key must be an integer, a bool, a string, or an enum without data, not " +
                     key.toString() + " " + context);
        }
    }
    if (type.pointee) checkMapKeyTypes(*type.pointee, context);
    if (type.elementType) checkMapKeyTypes(*type.elementType, context);
    if (type.returnType) checkMapKeyTypes(*type.returnType, context);
    for (auto& param : type.paramTypes) checkMapKeyTypes(param, context);
}

static bool containsSlice(const Type& type) {
    if (type.isSlice()) return true;
    if (type.pointee && containsSlice(*type.pointee)) return true;
    if (type.elementType && containsSlice(*type.elementType)) return true;
    if (type.returnType && containsSlice(*type.returnType)) return true;
    for (auto& param : type.paramTypes) {
        if (containsSlice(param.isSlice() ? *param.elementType : param)) return true;
    }
    return false;
}

void TypeChecker::rejectSlice(const Type& type, const std::string& what) {
    if (containsSlice(type)) addError("a slice can only be a parameter, it cannot be " + what);
}

void TypeChecker::checkParameterType(const Type& type, ast::ParamMode mode) {
    if (!type.isSlice()) {
        rejectSlice(type, "part of another type");
        return;
    }
    rejectSlice(*type.elementType, "part of another type");
    if (mode == ast::ParamMode::Own) addError("a slice parameter cannot be 'own'");
}

void TypeChecker::registerStruct(const ast::StructDecl& decl) {
    std::string savedFile = currentFile_;
    currentFile_ = decl.file;
    std::vector<std::pair<std::string, Type>> fields;
    for (auto& f : decl.fields) {
        currentLine_ = f.line;
        currentColumn_ = f.column;
        std::string context = decl.isEnum ? "in the data of enum '" + decl.name + "'"
                                          : "for field '" + f.name + "' of struct '" + decl.name + "'";
        fields.emplace_back(f.name, resolveDeclaredType(f.type, context));
        rejectSlice(fields.back().second, "stored in a struct field");
    }
    structs_[decl.name] = std::move(fields);
    currentFile_ = savedFile;
}

bool TypeChecker::structContains(const std::string& outer, const std::string& target,
                                 std::unordered_set<std::string>& visited) const {
    if (!visited.insert(outer).second) return false;
    for (auto& [name, type] : structs_.at(outer)) {
        const Type* inner = &type;
        while (inner->kind == TypeKind::Array) inner = inner->elementType.get();
        if (inner->kind != TypeKind::Struct) continue;
        if (inner->structName == target || structContains(inner->structName, target, visited)) return true;
    }
    return false;
}

void TypeChecker::registerFunctionSignature(const std::string& key, const ast::Function& func) {
    currentFunction_ = key;
    currentFile_ = func.file;
    FunctionSignature sig;
    sig.module = func.module;
    sig.isExported = func.isExported;
    if (func.receiver) {
        currentLine_ = func.receiver->line;
        currentColumn_ = func.receiver->column;
        std::string context = "for receiver '" + func.receiver->name + "'";
        sig.receiver = std::make_pair(func.receiver->name, resolveDeclaredType(func.receiver->type, context));
        sig.receiverMode = func.receiver->mode;
        rejectSlice(sig.receiver->second, "a method receiver");
    }
    for (auto& p : func.params) {
        currentLine_ = p.line;
        currentColumn_ = p.column;
        sig.params.emplace_back(p.name, resolveDeclaredType(p.type, "for parameter '" + p.name + "'"));
        sig.modes.push_back(p.mode);
        checkParameterType(sig.params.back().second, p.mode);
    }
    currentLine_ = func.line;
    currentColumn_ = func.column;
    sig.isUnsafe = func.isUnsafe;
    sig.returnType = resolveDeclaredType(func.returnType, "for the return value");
    rejectSlice(sig.returnType, "returned");
    functions_[key] = std::move(sig);
    currentFunction_.clear();
}

void TypeChecker::checkExternSignature(const ast::Function& func) {
    currentFile_ = func.file;
    currentFunction_ = func.name;
    const FunctionSignature& sig = functions_.at(ast::functionKey(func));
    auto passable = [](const Type& type) {
        return type.isNumeric() || type.kind == TypeKind::Bool || type.kind == TypeKind::String ||
               type.kind == TypeKind::Ptr;
    };
    for (size_t i = 0; i < func.params.size(); i++) {
        currentLine_ = func.params[i].line;
        currentColumn_ = func.params[i].column;
        if (func.params[i].isComptime) addError("an extern function cannot have 'comptime' parameters");
        if (sig.mode(i) != ast::ParamMode::Read) {
            addError("a parameter of an extern function cannot be 'mut' or 'own', pass a pointer");
        }
        if (!passable(sig.params[i].second)) {
            addError("an extern function takes only numbers, bool, string, and pointers, not " +
                     sig.params[i].second.toString());
        }
    }
    currentLine_ = func.line;
    currentColumn_ = func.column;
    if (sig.returnType.kind != TypeKind::Void && !passable(sig.returnType)) {
        addError("an extern function returns only numbers, bool, string, or pointers, not " +
                 sig.returnType.toString());
    }
    currentFile_.clear();
    currentFunction_.clear();
}

void TypeChecker::checkMainSignature(const ast::Function& func) {
    auto& sig = functions_.at("main");
    bool returnsAllowed = sig.returnType.kind == TypeKind::Void || sig.returnType.kind == TypeKind::I64 ||
                          sig.returnType.kind == TypeKind::I32;
    if (sig.params.empty() && returnsAllowed) return;
    currentLine_ = func.line;
    currentColumn_ = func.column;
    addError("'main' takes no parameters and returns nothing or an int");
}

void TypeChecker::registerEnums(const std::vector<ast::EnumDecl>& enums) {
    for (auto& decl : enums) {
        currentFile_ = decl.file;
        currentLine_ = decl.line;
        currentColumn_ = decl.column;
        if (decl.variants.empty()) addError("enum '" + decl.name + "' has no variants");
        bool added = decl.hasData ? !enums_.count(decl.name) && dataEnums_.emplace(decl.name, decl).second
                                  : !structs_.count(decl.name) && !dataEnums_.count(decl.name) &&
                                        enums_.emplace(decl.name, decl.variants).second;
        if (!added) {
            addError("type '" + decl.name + "' declared more than once");
        }
        for (size_t i = 0; i < decl.variants.size(); i++) {
            if (std::find(decl.variants.begin(), decl.variants.begin() + static_cast<long>(i), decl.variants[i]) !=
                decl.variants.begin() + static_cast<long>(i)) {
                addError("enum '" + decl.name + "' declares variant '" + decl.variants[i] + "' more than once");
            }
        }
    }
}

void TypeChecker::lowerType(Type& type) const {
    if (type.kind == TypeKind::Enum) {
        type = Type{TypeKind::I64};
        return;
    }
    auto lowered = [this](const std::shared_ptr<Type>& inner) {
        auto copy = std::make_shared<Type>(*inner);
        lowerType(*copy);
        return copy;
    };
    if (type.pointee) type.pointee = lowered(type.pointee);
    if (type.elementType) type.elementType = lowered(type.elementType);
    if (type.returnType) type.returnType = lowered(type.returnType);
    for (auto& param : type.paramTypes) lowerType(param);
}

void TypeChecker::lowerEnums() {
    for (auto& [name, fields] : structs_) {
        for (auto& field : fields) lowerType(field.second);
    }
    for (auto& [name, sig] : functions_) {
        if (sig.receiver) lowerType(sig.receiver->second);
        for (auto& param : sig.params) lowerType(param.second);
        lowerType(sig.returnType);
    }
    enumsLowered_ = true;
}

} // namespace agn::parser
