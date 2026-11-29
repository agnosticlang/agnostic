// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "misc/suggest.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <set>
#include <unordered_set>

namespace agn::parser {

bool Type::isNumeric() const {
    switch (kind) {
        case TypeKind::I64: case TypeKind::I32: case TypeKind::I8:
        case TypeKind::U64: case TypeKind::U32: case TypeKind::U8:
        case TypeKind::F64:
            return true;
        default:
            return false;
    }
}

bool Type::operator==(const Type& other) const {
    if (kind != other.kind) return false;
    switch (kind) {
        case TypeKind::Ptr: case TypeKind::Box: case TypeKind::Vec:
            return *pointee == *other.pointee;
        case TypeKind::Array:
            return arraySize == other.arraySize && *elementType == *other.elementType;
        case TypeKind::Function: {
            if (paramTypes.size() != other.paramTypes.size()) return false;
            for (size_t i = 0; i < paramTypes.size(); i++) {
                if (!(paramTypes[i] == other.paramTypes[i])) return false;
            }
            return *returnType == *other.returnType;
        }
        case TypeKind::Struct: case TypeKind::Enum:
            if (isSlice() != other.isSlice()) return false;
            if (isSlice()) return *elementType == *other.elementType;
            return structName == other.structName;
        default:
            return true;
    }
}

static int intWidth(TypeKind kind) {
    switch (kind) {
        case TypeKind::I8: case TypeKind::U8: return 8;
        case TypeKind::I32: case TypeKind::U32: return 32;
        case TypeKind::I64: case TypeKind::U64: return 64;
        default: return 0;
    }
}

static bool isUnsignedKind(TypeKind kind) {
    return kind == TypeKind::U8 || kind == TypeKind::U32 || kind == TypeKind::U64;
}

static bool widensLosslessly(const Type& from, const Type& to) {
    if (!from.isInteger()) return false;
    if (to.isFloat()) return intWidth(from.kind) <= 32;
    if (!to.isInteger()) return false;
    if (isUnsignedKind(from.kind) == isUnsignedKind(to.kind)) return intWidth(to.kind) >= intWidth(from.kind);
    return isUnsignedKind(from.kind) && intWidth(to.kind) > intWidth(from.kind);
}

static std::optional<int64_t> integerConstant(const ast::Expression& expr) {
    if (auto* n = std::get_if<ast::NumberExpr>(&expr.node)) return n->value;
    if (auto* n = std::get_if<ast::UnaryExpr>(&expr.node)) {
        if (n->op != ast::UnaryOp::Neg) return std::nullopt;
        if (auto v = integerConstant(*n->operand)) return -*v;
    }
    return std::nullopt;
}

static bool constantFits(int64_t value, const Type& type) {
    switch (type.kind) {
        case TypeKind::I8: return value >= -128 && value <= 127;
        case TypeKind::I32: return value >= INT32_MIN && value <= INT32_MAX;
        case TypeKind::I64: return true;
        case TypeKind::U8: return value >= 0 && value <= 255;
        case TypeKind::U32: return value >= 0 && value <= UINT32_MAX;
        case TypeKind::U64: return value >= 0;
        case TypeKind::F64: return value >= -(int64_t(1) << 53) && value <= (int64_t(1) << 53);
        default: return false;
    }
}

static void wrapInCast(ast::Expression& expr, const Type& to) {
    auto operand = std::make_unique<ast::Expression>(std::move(expr));
    expr = ast::Expression{ast::CastExpr{std::move(operand), to.toString()}};
}

bool Type::canAssignTo(const Type& other) const {
    if (*this == other) return true;
    if (isNumeric() && other.isNumeric()) return widensLosslessly(*this, other);
    if (kind == TypeKind::Ptr && other.kind == TypeKind::Ptr && pointee->kind == TypeKind::Array &&
        *pointee->elementType == *other.pointee) {
        return true;
    }
    if (kind == TypeKind::Unknown || other.kind == TypeKind::Unknown) return true;
    return false;
}

bool Type::canCastTo(const Type& other) const {
    if (canAssignTo(other)) return true;
    if (isNumeric() && other.isNumeric()) return true;
    if ((kind == TypeKind::Bool || kind == TypeKind::Enum) && other.isInteger()) return true;
    bool fromAddress = kind == TypeKind::Ptr || kind == TypeKind::String;
    bool toAddress = other.kind == TypeKind::Ptr || other.kind == TypeKind::String;
    if (fromAddress && toAddress) return true;
    bool fromWord = kind == TypeKind::I64 || kind == TypeKind::U64;
    bool toWord = other.kind == TypeKind::I64 || other.kind == TypeKind::U64;
    return (kind == TypeKind::Ptr && toWord) || (fromWord && other.kind == TypeKind::Ptr);
}

static std::string conversionHint(const Type& from, const Type& to) {
    if (from.isNumeric() && to.kind == TypeKind::Bool) return " (compare instead, e.g. 'x != 0')";
    if (from.canCastTo(to)) return " (convert explicitly with 'as " + to.toString() + "')";
    if (from.kind == TypeKind::Bool && to.isFloat()) return " (cast to an integer type first)";
    if ((from.kind == TypeKind::Ptr && to.isInteger()) || (from.isInteger() && to.kind == TypeKind::Ptr)) {
        return " (pointers convert only to and from i64 or u64)";
    }
    return "";
}

static bool assignable(const ast::Expression& expr, const Type& from, const Type& to) {
    if (auto* temp = std::get_if<ast::TempExpr>(&expr.node)) return assignable(*temp->operand, from, to);
    auto* literal = std::get_if<ast::ArrayLiteralExpr>(&expr.node);
    if (literal && from.kind == TypeKind::Array && to.kind == TypeKind::Array) {
        if (from.arraySize != to.arraySize) return false;
        for (auto& element : literal->elements) {
            if (!assignable(element, *from.elementType, *to.elementType)) return false;
        }
        literal->elementType = to.elementType->toString();
        return true;
    }
    if (from.canAssignTo(to)) return true;
    auto value = integerConstant(expr);
    return value && constantFits(*value, to);
}

static std::string printHint(const std::string& function, const Type& given) {
    std::string base = function == "stdio.Println" ? "stdio.Println" : "stdio.Print";
    if (function != "stdio.Println" && function != "stdio.Print") return "";
    if (given.kind == TypeKind::String) return " (use " + base + "Str)";
    if (given.kind == TypeKind::F64) return " (use " + base + "Float)";
    if (given.kind == TypeKind::Bool) return " (use " + base + "Bool)";
    return "";
}

static std::string conversionHint(const ast::Expression& expr, const Type& from, const Type& to) {
    auto value = integerConstant(expr);
    if (value && to.isNumeric()) return " (constant " + std::to_string(*value) + " does not fit in " + to.toString() + ")";
    return conversionHint(from, to);
}

struct TypeList {
    std::vector<std::string> items;
    size_t end = 0;
};

static TypeList splitTypeList(const std::string& text, size_t start, char close) {
    TypeList list;
    std::string item;
    int depth = 0;
    size_t i = start;
    for (; i < text.size(); i++) {
        char c = text[i];
        bool arrow = c == '>' && i > 0 && text[i - 1] == '-';
        if (depth == 0 && c == close && !arrow) break;
        if (c == '(' || c == '<') depth++;
        if (c == ')' || (c == '>' && !arrow)) depth--;
        if (c == ',' && depth == 0) {
            list.items.push_back(item);
            item.clear();
            continue;
        }
        item += c;
    }
    if (!item.empty()) list.items.push_back(item);
    list.end = i + 1;
    return list;
}

std::string Type::toString() const {
    switch (kind) {
        case TypeKind::I64: return "i64";
        case TypeKind::I32: return "i32";
        case TypeKind::I8: return "i8";
        case TypeKind::U64: return "u64";
        case TypeKind::U32: return "u32";
        case TypeKind::U8: return "u8";
        case TypeKind::F64: return "f64";
        case TypeKind::Bool: return "bool";
        case TypeKind::String: return "string";
        case TypeKind::Void: return "void";
        case TypeKind::Ptr: return "*" + pointee->toString();
        case TypeKind::Box: return "Box<" + pointee->toString() + ">";
        case TypeKind::Vec: return "Vec<" + pointee->toString() + ">";
        case TypeKind::Array: return "[" + std::to_string(arraySize) + "]" + elementType->toString();
        case TypeKind::Struct: case TypeKind::Enum:
            return isSlice() ? "[]" + elementType->toString() : structName;
        case TypeKind::Function: {
            std::string s = "func(";
            for (size_t i = 0; i < paramTypes.size(); i++) {
                if (i) s += ",";
                s += paramTypes[i].toString();
            }
            s += ")->" + returnType->toString();
            return s;
        }
        default: return "unknown";
    }
}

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
    return t;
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

static std::string placeRoot(const ast::Expression& expr) {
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

static bool isRawPlace(const ast::Expression& expr) {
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

void TypeChecker::requireUnsafe(const std::string& what) {
    if (unsafeDepth_ == 0) addError(what + " requires an unsafe block");
}

void TypeChecker::expectBool(const Type& type, const std::string& what) {
    if (type.kind == TypeKind::Bool || type.kind == TypeKind::Unknown) return;
    addError(what + " must be bool, got " + type.toString() + conversionHint(type, Type{TypeKind::Bool}));
}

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

void TypeChecker::checkConstantIndex(const ast::Expression& index, const Type& array) {
    auto value = integerConstant(index);
    if (value && (*value < 0 || static_cast<size_t>(*value) >= array.arraySize)) {
        addError("index " + std::to_string(*value) + " is out of range for an array of size " +
                 std::to_string(array.arraySize));
    }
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

static ast::Expression emptySlice(const Type& slice);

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

static std::optional<int64_t> patternValue(const ast::Expression& pattern) {
    if (auto* b = std::get_if<ast::BoolExpr>(&pattern.node)) return b->value ? 1 : 0;
    if (auto* cast = std::get_if<ast::CastExpr>(&pattern.node)) return patternValue(*cast->operand);
    return integerConstant(pattern);
}

std::optional<int64_t> TypeChecker::checkPattern(ast::Expression& pattern, const Type& subject) {
    size_t errorsBefore = errors_.size();
    Type type = checkExpression(pattern);
    if (errors_.size() != errorsBefore) return std::nullopt;
    auto value = patternValue(pattern);
    if (!value) {
        addError("match pattern must be an enum variant, an integer constant, or a bool");
        return std::nullopt;
    }
    if (!assignable(pattern, type, subject)) {
        addError("match pattern has type " + type.toString() + ", expected " + subject.toString());
        return std::nullopt;
    }
    return value;
}

static std::unique_ptr<ast::Expression> boxed(ast::Expression expr);

Type TypeChecker::constructVariant(ast::Expression& expr, const std::string& name, const std::string& variant,
                                   std::vector<ast::Expression> arguments) {
    const ast::EnumDecl& decl = dataEnums_.at(name);
    Type result{TypeKind::Struct};
    result.structName = name;
    auto found = std::find(decl.variants.begin(), decl.variants.end(), variant);
    if (found == decl.variants.end()) {
        addError("enum '" + name + "' has no variant '" + variant + "'" + didYouMean(variant, decl.variants));
        for (auto& argument : arguments) checkExpression(argument);
        return Type{TypeKind::Unknown};
    }
    size_t index = static_cast<size_t>(found - decl.variants.begin());
    if (arguments.size() != decl.payloadSizes[index]) {
        addError("variant '" + name + "." + variant + "' takes " + std::to_string(decl.payloadSizes[index]) +
                  " value(s), got " + std::to_string(arguments.size()));
        for (auto& argument : arguments) checkExpression(argument);
        return Type{TypeKind::Unknown};
    }
    ast::StructLiteralExpr literal;
    literal.structName = name;
    literal.fields.emplace_back("tag", ast::Expression{ast::NumberExpr{static_cast<int64_t>(index)}});
    for (size_t i = 0; i < arguments.size(); i++) {
        std::string field = variant + "_" + std::to_string(i);
        Type expected;
        for (auto& [fieldName, fieldType] : structs_.at(name)) {
            if (fieldName == field) expected = fieldType;
        }
        if (std::get_if<ast::ArgModeExpr>(&arguments[i].node)) {
            addError("the data of a variant takes no 'mut' or 'own'");
            return result;
        }
        Type given = checkExpression(arguments[i]);
        if (!assignable(arguments[i], given, expected)) {
            addError("variant '" + name + "." + variant + "' expects " + expected.toString() + ", got " +
                      given.toString() + conversionHint(arguments[i], given, expected));
        }
        consume(arguments[i], given);
        literal.fields.emplace_back(field, std::move(arguments[i]));
    }
    expr.node = std::move(literal);
    return result;
}

void TypeChecker::checkDataMatch(ast::Statement& stmt, const Type& subject) {
    auto& match = std::get<ast::MatchStmt>(stmt.node);
    const ast::EnumDecl& decl = dataEnums_.at(subject.structName);
    if (match.arms.empty()) {
        addError("match needs at least one pattern arm");
        return;
    }
    std::string hidden = "__match_" + std::to_string(matchCount_++);
    std::string root = placeRoot(match.subject);
    bool borrowsPlace = !match.takes && (!root.empty() || isRawPlace(match.subject));
    if (!borrowsPlace) consume(match.subject, subject);

    scopeStack_.push_back(ScopeFrame{});
    declareVar(hidden, subject);
    std::optional<int> frozen;
    if (borrowsPlace && !root.empty()) {
        auto var = findVar(root);
        if (var && frozen_.insert(var->id).second) frozen = var->id;
    }

    std::set<size_t> covered;
    std::vector<size_t> tags;
    std::vector<std::vector<size_t>> armTags;
    FlowState beforeArms = flow_;
    std::vector<FlowState> armStates;
    for (auto& arm : match.arms) {
        currentLine_ = arm.line;
        currentColumn_ = arm.column;
        std::vector<std::pair<std::string, size_t>> bound;
        std::string boundVariant;
        armTags.emplace_back();
        for (auto& pattern : arm.patterns) {
            std::string typeName;
            std::string variant;
            const std::vector<ast::Expression>* names = nullptr;
            if (auto* call = std::get_if<ast::MethodCallExpr>(&pattern.node)) {
                typeName = call->object;
                variant = call->member;
                names = &call->args;
            } else if (auto* field = std::get_if<ast::FieldAccessExpr>(&pattern.node)) {
                auto* object = std::get_if<ast::IdentifierExpr>(&field->object->node);
                if (object) typeName = object->name;
                variant = field->field;
            }
            auto found = std::find(decl.variants.begin(), decl.variants.end(), variant);
            if (typeName != decl.name || found == decl.variants.end()) {
                addError("match pattern must be a variant of '" + decl.name + "'");
                continue;
            }
            size_t index = static_cast<size_t>(found - decl.variants.begin());
            if (!covered.insert(index).second) addError("duplicate match pattern");
            armTags.back().push_back(index);
            if (!names) continue;
            if (names->size() != decl.payloadSizes[index]) {
                addError("variant '" + decl.name + "." + variant + "' has " +
                          std::to_string(decl.payloadSizes[index]) + " value(s), the pattern names " +
                          std::to_string(names->size()));
                continue;
            }
            for (size_t i = 0; i < names->size(); i++) {
                auto* binding = std::get_if<ast::IdentifierExpr>(&(*names)[i].node);
                if (!binding) {
                    addError("a match pattern takes names, use '_' to skip a value");
                } else if (binding->name != "_") {
                    if (arm.patterns.size() > 1) addError("an arm with several patterns cannot name values");
                    bound.emplace_back(binding->name, i);
                    boundVariant = variant;
                }
            }
        }

        flow_ = beforeArms;
        scopeStack_.push_back(ScopeFrame{});
        std::vector<ast::Statement> declarations;
        for (auto& [name, position] : bound) {
            std::string field = boundVariant + "_" + std::to_string(position);
            Type type;
            for (auto& [fieldName, fieldType] : structs_.at(subject.structName)) {
                if (fieldName == field) type = fieldType;
            }
            declareVar(name, type);
            if (!match.takes) {
                scopeStack_.back().readOnly.insert(name);
                scopeStack_.back().borrowed.insert(name);
                bindings_.insert(scopeStack_.back().ids.at(name));
            }
            ast::Expression value{ast::FieldAccessExpr{
                boxed(ast::Expression{ast::IdentifierExpr{hidden}}), field}};
            if (match.takes) value = ast::Expression{ast::MoveExpr{boxed(std::move(value))}};
            declarations.push_back(ast::Statement{
                ast::VarDeclStmt{name, type.toString(), std::move(value), !match.takes}, arm.line, arm.column});
        }
        checkBlock(arm.body);
        scopeStack_.pop_back();
        armStates.push_back(flow_);
        arm.body.insert(arm.body.begin(), std::make_move_iterator(declarations.begin()),
                        std::make_move_iterator(declarations.end()));
    }
    if (match.elseBody) {
        flow_ = beforeArms;
        checkBlock(*match.elseBody);
        armStates.push_back(flow_);
    }
    flow_ = mergeBranches(armStates, beforeArms);
    scopeStack_.pop_back();
    if (frozen) frozen_.erase(*frozen);

    currentLine_ = stmt.line;
    currentColumn_ = stmt.column;
    if (!match.elseBody) {
        std::string missing;
        for (size_t i = 0; i < decl.variants.size(); i++) {
            if (covered.count(i)) continue;
            missing += (missing.empty() ? "" : ", ") + decl.name + "." + decl.variants[i];
        }
        if (!missing.empty()) addError("match is not exhaustive, missing " + missing + " (or add 'else')");
    }
    if (!errors_.empty()) return;

    std::vector<ast::Statement> tail;
    size_t last = match.arms.size();
    if (match.elseBody) tail = std::move(*match.elseBody);
    else tail = std::move(match.arms[--last].body);
    for (size_t i = last; i-- > 0;) {
        auto& arm = match.arms[i];
        std::optional<ast::Expression> condition;
        for (size_t tag : armTags[i]) {
            ast::Expression stored{ast::FieldAccessExpr{boxed(ast::Expression{ast::IdentifierExpr{hidden}}), "tag"}};
            ast::Expression equal{ast::BinaryExpr{
                ast::BinaryOp::Equal, boxed(std::move(stored)),
                boxed(ast::Expression{ast::NumberExpr{static_cast<int64_t>(tag)}})}};
            if (!condition) {
                condition = std::move(equal);
                continue;
            }
            condition = ast::Expression{
                ast::BinaryExpr{ast::BinaryOp::Or, boxed(std::move(*condition)), boxed(std::move(equal))}};
        }
        ast::Statement branch{ast::IfStmt{std::move(*condition), std::move(arm.body), std::move(tail)},
                              arm.line, arm.column};
        tail.clear();
        tail.push_back(std::move(branch));
    }
    std::vector<ast::Statement> lowered;
    lowered.push_back(ast::Statement{
        ast::VarDeclStmt{hidden, subject.toString(), std::move(match.subject), borrowsPlace}, stmt.line,
        stmt.column});
    for (auto& s : tail) lowered.push_back(std::move(s));
    stmt.node = ast::IfStmt{ast::Expression{ast::BoolExpr{true}}, std::move(lowered), std::nullopt};
}

void TypeChecker::checkMatch(ast::Statement& stmt) {
    auto& match = std::get<ast::MatchStmt>(stmt.node);
    Type subject = checkExpression(match.subject);
    if (isDataEnum(subject)) {
        checkDataMatch(stmt, subject);
        return;
    }
    if (match.takes) addError("'match own' needs an enum with data, got " + subject.toString());
    bool isEnum = subject.kind == TypeKind::Enum;
    bool isBool = subject.kind == TypeKind::Bool;
    if (!isEnum && !isBool && !(subject.isInteger())) {
        if (subject.kind != TypeKind::Unknown) {
            addError("match requires an enum, integer, or bool value, got " + subject.toString());
        }
        return;
    }
    if (match.arms.empty()) {
        addError("match needs at least one pattern arm");
        return;
    }

    std::set<int64_t> covered;
    FlowState beforeArms = flow_;
    std::vector<FlowState> armStates;
    for (auto& arm : match.arms) {
        for (auto& pattern : arm.patterns) {
            currentLine_ = arm.line;
            currentColumn_ = arm.column;
            auto value = checkPattern(pattern, subject);
            if (value && !covered.insert(*value).second) addError("duplicate match pattern");
        }
        flow_ = beforeArms;
        checkBlock(arm.body);
        armStates.push_back(flow_);
    }
    if (match.elseBody) {
        flow_ = beforeArms;
        checkBlock(*match.elseBody);
        armStates.push_back(flow_);
    }
    flow_ = mergeBranches(armStates, beforeArms);

    currentLine_ = stmt.line;
    currentColumn_ = stmt.column;
    if (!match.elseBody) {
        if (isEnum) {
            auto& variants = enums_.at(subject.structName);
            std::string missing;
            for (size_t i = 0; i < variants.size(); i++) {
                if (covered.count(static_cast<int64_t>(i))) continue;
                missing += (missing.empty() ? "" : ", ") + subject.structName + "." + variants[i];
            }
            if (!missing.empty()) addError("match is not exhaustive, missing " + missing + " (or add 'else')");
        } else if (!isBool || covered.size() != 2) {
            addError("match is not exhaustive (add 'else')");
        }
    }
    if (!errors_.empty()) return;

    std::string name = "__match_" + std::to_string(matchCount_++);
    std::vector<ast::Statement> tail;
    size_t last = match.arms.size();
    if (match.elseBody) tail = std::move(*match.elseBody);
    else tail = std::move(match.arms[--last].body);

    for (size_t i = last; i-- > 0;) {
        auto& arm = match.arms[i];
        std::optional<ast::Expression> condition;
        for (auto& pattern : arm.patterns) {
            ast::Expression equal{ast::BinaryExpr{
                ast::BinaryOp::Equal, std::make_unique<ast::Expression>(ast::Expression{ast::IdentifierExpr{name}}),
                std::make_unique<ast::Expression>(std::move(pattern))}};
            if (!isEnum && !isBool) {
                auto& right = *std::get<ast::BinaryExpr>(equal.node).right;
                wrapInCast(right, subject);
            }
            if (!condition) {
                condition = std::move(equal);
                continue;
            }
            condition = ast::Expression{ast::BinaryExpr{ast::BinaryOp::Or,
                                                        std::make_unique<ast::Expression>(std::move(*condition)),
                                                        std::make_unique<ast::Expression>(std::move(equal))}};
        }
        ast::Statement branch{ast::IfStmt{std::move(*condition), std::move(arm.body), std::move(tail)},
                              arm.line, arm.column};
        tail.clear();
        tail.push_back(std::move(branch));
    }

    std::vector<ast::Statement> lowered;
    lowered.push_back(ast::Statement{ast::VarDeclStmt{name, subject.toString(), std::move(match.subject)},
                                     stmt.line, stmt.column});
    for (auto& s : tail) lowered.push_back(std::move(s));
    stmt.node = ast::IfStmt{ast::Expression{ast::BoolExpr{true}}, std::move(lowered), std::nullopt};
}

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

static constexpr size_t kMaxCopiedElements = 4096;

size_t TypeChecker::copiedElements(const Type& type) const {
    if (type.kind == TypeKind::Array) return type.arraySize * copiedElements(*type.elementType);
    if (type.kind != TypeKind::Struct || type.isSlice()) return 1;
    auto found = structs_.find(type.structName);
    if (found == structs_.end()) return 1;
    size_t total = 0;
    for (auto& [name, field] : found->second) total += copiedElements(field);
    return total;
}

void TypeChecker::checkCopySize(const Type& type) {
    if (copiedElements(type) <= kMaxCopiedElements) return;
    addError("a value of type " + type.toString() + " is too large to copy (more than " +
             std::to_string(kMaxCopiedElements) + " elements), pass it as 'mut' or as a slice");
}

static std::unique_ptr<ast::Expression> boxed(ast::Expression expr) {
    return std::make_unique<ast::Expression>(std::move(expr));
}

static std::unique_ptr<ast::Expression> numberExpr(int64_t value) {
    return boxed(ast::Expression{ast::NumberExpr{value}});
}

static std::unique_ptr<ast::Expression> fieldOf(const std::string& name, const std::string& field) {
    auto object = boxed(ast::Expression{ast::IdentifierExpr{name}});
    return boxed(ast::Expression{ast::FieldAccessExpr{std::move(object), field}});
}

static ast::Expression emptySlice(const Type& slice) {
    std::string element = slice.elementType->toString();
    auto data = boxed(ast::Expression{ast::CastExpr{numberExpr(0), "*" + element}});
    return ast::Expression{ast::MakeSliceExpr{std::move(data), numberExpr(0), numberExpr(0), numberExpr(0), element,
                                              slice.structName}};
}

ast::Expression TypeChecker::elementPointer(const std::string& name, const Type& slice,
                                            std::unique_ptr<ast::Expression> index) const {
    return ast::Expression{ast::ElementPtrExpr{fieldOf(name, "data"), std::move(index), fieldOf(name, "len"),
                                               slice.elementType->toString()}};
}

void TypeChecker::checkIntegerBound(const Type& type, const std::string& what) {
    if (type.isInteger() || type.kind == TypeKind::Unknown) return;
    addError(what + " must be an integer, got " + type.toString());
}

Type TypeChecker::checkIndex(ast::Expression& expr) {
    auto& access = std::get<ast::ArrayAccessExpr>(expr.node);
    Type indexType = checkExpression(*access.index);
    if (auto* name = std::get_if<ast::IdentifierExpr>(&access.object->node)) {
        auto varType = lookupVar(name->name);
        if (varType && varType->isSlice()) {
            std::string slice = name->name;
            useVar(slice);
            checkIntegerBound(indexType, "slice index");
            auto pointer = boxed(elementPointer(slice, *varType, std::move(access.index)));
            expr.node = ast::DerefExpr{std::move(pointer)};
            return *varType->elementType;
        }
    }
    Type objectType = checkExpression(*access.object);
    if (objectType.kind == TypeKind::Unknown) return objectType;
    if (objectType.kind == TypeKind::String) {
        checkIntegerBound(indexType, "string index");
        checkIndexKeepsContainer(*access.object, *access.index, true);
        auto text = std::move(access.object);
        auto index = std::move(access.index);
        expr.node = ast::StringIndexExpr{std::move(text), std::move(index)};
        return Type{TypeKind::U8};
    }
    if (objectType.kind == TypeKind::Vec) {
        checkIntegerBound(indexType, "index");
        checkIndexKeepsContainer(*access.object, *access.index, false);
        return *objectType.pointee;
    }
    if (!indexType.isNumeric()) addError("array index must be numeric, got " + indexType.toString());
    if (objectType.kind != TypeKind::Array) {
        addError("cannot index into non-array type " + objectType.toString());
        return Type{TypeKind::Unknown};
    }
    checkConstantIndex(*access.index, objectType);
    return *objectType.elementType;
}

void TypeChecker::checkElementAssignment(ast::Statement& stmt) {
    auto& assignment = std::get<ast::ArrayAssignmentStmt>(stmt.node);
    Type valueType = checkExpression(assignment.value);
    consume(assignment.value, valueType);
    ast::Expression element{ast::ArrayAccessExpr{boxed(std::move(assignment.object)),
                                                 boxed(std::move(assignment.index))}};
    Type elementType = checkIndex(element);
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
    ast::Expression target;
    if (auto* deref = std::get_if<ast::DerefExpr>(&element.node)) {
        target = std::move(*deref->operand);
    } else {
        target = ast::Expression{ast::AddressOfExpr{boxed(std::move(element))}};
    }
    stmt.node = ast::PointerAssignmentStmt{std::move(target), std::move(value)};
}

Type TypeChecker::checkArrayLiteral(ast::ArrayLiteralExpr& literal) {
    if (literal.elements.empty()) {
        addError("an array literal needs at least one element");
        return Type{TypeKind::Unknown};
    }
    std::vector<Type> types;
    for (auto& element : literal.elements) {
        types.push_back(checkExpression(element));
        consume(element, types.back());
    }
    size_t basis = 0;
    for (size_t i = 0; i < types.size(); i++) {
        if (integerConstant(literal.elements[i])) continue;
        basis = i;
        if (types[i].kind == TypeKind::F64) break;
    }
    Type elementType = types[basis];
    for (size_t i = 0; i < types.size(); i++) {
        if (types[i].kind == TypeKind::Unknown || elementType.kind == TypeKind::Unknown) {
            return Type{TypeKind::Unknown};
        }
        if (!assignable(literal.elements[i], types[i], elementType)) {
            addError("array literal mixes " + elementType.toString() + " and " + types[i].toString());
            return Type{TypeKind::Unknown};
        }
    }
    rejectSlice(elementType, "an array element");
    literal.elementType = elementType.toString();
    Type array{TypeKind::Array};
    array.elementType = std::make_shared<Type>(elementType);
    array.arraySize = literal.elements.size();
    return array;
}

Type TypeChecker::checkVecMethod(ast::Expression& expr, std::unique_ptr<ast::Expression> vec, const Type& type) {
    auto& call = std::get<ast::MethodCallExpr>(expr.node);
    std::string method = call.member;
    Type element = *type.pointee;
    ast::VecOp op;
    if (method == "push") op = ast::VecOp::Push;
    else if (method == "pop") op = ast::VecOp::Pop;
    else if (method == "remove") op = ast::VecOp::Remove;
    else if (method == "clear") op = ast::VecOp::Clear;
    else {
        addError("a Vec has no method '" + method + "', it has push, pop, remove, and clear");
        for (auto& argument : call.args) checkExpression(argument);
        return Type{TypeKind::Unknown};
    }
    size_t expected = op == ast::VecOp::Push || op == ast::VecOp::Remove ? 1 : 0;
    if (call.args.size() != expected) {
        addError("'" + method + "' expects " + std::to_string(expected) + " argument(s), got " +
                  std::to_string(call.args.size()));
        return Type{TypeKind::Unknown};
    }
    std::unique_ptr<ast::Expression> argument;
    if (expected == 1) {
        if (std::get_if<ast::ArgModeExpr>(&call.args[0].node)) {
            addError("the value passed to '" + method + "' takes no 'mut' or 'own'");
            return Type{TypeKind::Unknown};
        }
        Type given = checkExpression(call.args[0]);
        if (op == ast::VecOp::Remove) {
            checkIntegerBound(given, "index");
        } else {
            if (!assignable(call.args[0], given, element)) {
                addError("'push' expects a value of type " + element.toString() + ", got " + given.toString() +
                          conversionHint(call.args[0], given, element));
            }
            consume(call.args[0], given);
        }
        argument = boxed(std::move(call.args[0]));
    }
    std::string root = placeRoot(*vec);
    if (root.empty()) {
        addError("'" + method + "' needs a Vec stored in a variable, field, or element");
    } else {
        useVar(root);
        requireMutable(root, "modify");
    }
    expr.node = ast::VecOpExpr{op, std::move(vec), std::move(argument)};
    if (op == ast::VecOp::Pop || op == ast::VecOp::Remove) return element;
    return Type{TypeKind::Void};
}

Type TypeChecker::checkSlice(ast::Expression& expr) {
    auto& source = std::get<ast::SliceExpr>(expr.node);
    bool hasNoUpperBound = !source.high;
    if (source.low) checkIntegerBound(checkExpression(*source.low), "slice bound");
    if (source.high) checkIntegerBound(checkExpression(*source.high), "slice bound");
    auto* name = std::get_if<ast::IdentifierExpr>(&source.object->node);
    std::string variable = name ? name->name : "";
    std::optional<Type> sourceType;
    if (name) sourceType = lookupVar(variable);
    if (sourceType) {
        useVar(variable);
    } else {
        sourceType = checkExpression(*source.object);
        if (sourceType->kind == TypeKind::Unknown) return *sourceType;
    }
    bool fromArray = sourceType->kind == TypeKind::Array;
    bool fromPointer = name && sourceType->kind == TypeKind::Ptr;
    bool fromSlice = name && sourceType->isSlice();
    if (fromPointer) {
        requireUnsafe("building a slice from a raw pointer");
        if (!source.high) {
            addError("slicing a pointer needs an upper bound");
            return Type{TypeKind::Unknown};
        }
    }
    if (sourceType->kind == TypeKind::Vec) {
        Type slice = sliceType(*sourceType->pointee);
        ast::MakeSliceExpr made{numberExpr(0),
                                source.low ? std::move(source.low) : numberExpr(0),
                                source.high ? std::move(source.high) : numberExpr(0),
                                numberExpr(0),
                                slice.elementType->toString(),
                                slice.structName};
        made.vec = std::move(source.object);
        made.toEnd = hasNoUpperBound;
        expr.node = std::move(made);
        return slice;
    }
    if (!fromArray && !fromPointer && !fromSlice) {
        addError("cannot slice type " + sourceType->toString());
        return Type{TypeKind::Unknown};
    }
    Type slice = sliceType(fromPointer ? *sourceType->pointee : *sourceType->elementType);
    auto length = [&]() {
        if (fromArray) return numberExpr(static_cast<int64_t>(sourceType->arraySize));
        if (fromPointer) return numberExpr(INT64_MAX);
        return fieldOf(variable, "len");
    };
    auto high = source.high ? std::move(source.high) : length();
    std::unique_ptr<ast::Expression> data;
    if (fromArray) {
        data = boxed(ast::Expression{ast::AddressOfExpr{std::move(source.object)}});
    } else if (fromPointer) {
        data = std::move(source.object);
    } else {
        data = fieldOf(variable, "data");
    }
    auto low = source.low ? std::move(source.low) : numberExpr(0);
    ast::MakeSliceExpr made{std::move(data), std::move(low), std::move(high), length(),
                            slice.elementType->toString(), slice.structName, fromPointer};
    expr.node = std::move(made);
    return slice;
}

Type TypeChecker::checkFunctionLiteral(ast::FunctionLiteralExpr& lit) {
    ScopeFrame frame;
    frame.isClosure = true;
    frame.captureSet = &lit.capturedVars;

    std::vector<Type> paramTypes;
    for (auto& p : lit.params) {
        if (p.mode != ast::ParamMode::Read) addError("function literals cannot have 'mut' or 'own' parameters yet");
        frame.readOnly.insert(p.name);
        Type t = resolveDeclaredType(p.type, "for parameter '" + p.name + "' of a function literal");
        checkParameterType(t, p.mode);
        frame.vars[p.name] = t;
        frame.borrowed.insert(p.name);
        frame.ids[p.name] = nextVarId_;
        varNames_[nextVarId_++] = p.name;
        paramTypes.push_back(t);
    }
    scopeStack_.push_back(std::move(frame));

    Type retType = resolveDeclaredType(lit.returnType, "for the return value of a function literal");
    rejectSlice(retType, "returned");
    returnTypeStack_.push_back(retType);
    int savedLoopDepth = loopDepth_;
    loopDepth_ = 0;
    FlowState savedFlow = flow_;
    auto savedLoops = std::move(loops_);
    loops_.clear();
    size_t literalLine = currentLine_;
    size_t literalColumn = currentColumn_;
    for (auto& stmt : lit.body) checkStatement(stmt);
    if (retType.kind != TypeKind::Void && !blockDiverges(lit.body)) {
        currentLine_ = literalLine;
        currentColumn_ = literalColumn;
        addError("a function literal must return a value of type " + retType.toString() + " on every path");
    }
    flow_ = std::move(savedFlow);
    loops_ = std::move(savedLoops);
    loopDepth_ = savedLoopDepth;
    returnTypeStack_.pop_back();

    scopeStack_.pop_back();

    Type fnType;
    fnType.kind = TypeKind::Function;
    fnType.paramTypes = std::move(paramTypes);
    fnType.returnType = std::make_shared<Type>(retType);
    return fnType;
}

static bool createsVecValue(const ast::Expression& expr) {
    auto* op = std::get_if<ast::VecOpExpr>(&expr.node);
    return op && (op->op == ast::VecOp::Pop || op->op == ast::VecOp::Remove || op->op == ast::VecOp::Clone);
}

bool TypeChecker::createsOwnedValue(const ast::Expression& expr) {
    if (auto* ident = std::get_if<ast::IdentifierExpr>(&expr.node)) {
        return !lookupVar(ident->name) && functions_.count(ident->name);
    }
    return std::get_if<ast::CallExpr>(&expr.node) || std::get_if<ast::MethodCallExpr>(&expr.node) ||
           std::get_if<ast::BinaryExpr>(&expr.node) || std::get_if<ast::TemplateStringExpr>(&expr.node) ||
           std::get_if<ast::FunctionLiteralExpr>(&expr.node) || std::get_if<ast::StructLiteralExpr>(&expr.node) ||
           std::get_if<ast::ReplaceExpr>(&expr.node) || std::get_if<ast::BoxExpr>(&expr.node) ||
           std::get_if<ast::ArrayLiteralExpr>(&expr.node) || createsVecValue(expr);
}

Type TypeChecker::checkExpression(ast::Expression& expr) {
    if (auto* temp = std::get_if<ast::TempExpr>(&expr.node)) return checkExpressionNode(*temp->operand);
    Type type = checkExpressionNode(expr);
    if (!isCopyType(type) && createsOwnedValue(expr)) {
        auto inner = std::make_unique<ast::Expression>(std::move(expr));
        expr = ast::Expression{ast::TempExpr{std::move(inner)}};
    }
    return type;
}

Type TypeChecker::checkExpressionNode(ast::Expression& expr) {
    if (std::get_if<ast::NumberExpr>(&expr.node)) return Type{TypeKind::I64};
    if (std::get_if<ast::FloatExpr>(&expr.node)) return Type{TypeKind::F64};
    if (std::get_if<ast::BoolExpr>(&expr.node)) return Type{TypeKind::Bool};
    if (std::get_if<ast::StringExpr>(&expr.node)) return Type{TypeKind::String};

    if (auto* n = std::get_if<ast::TemplateStringExpr>(&expr.node)) {
        std::vector<const ast::Expression*> operands;
        std::vector<Type> types;
        for (auto& part : n->parts) {
            if (auto* e = std::get_if<ast::TemplateExprPart>(&part)) {
                types.push_back(checkExpression(*e->expr));
                operands.push_back(e->expr.get());
                Type& part = types.back();
                if (!part.isNumeric() && part.kind != TypeKind::Bool && part.kind != TypeKind::String &&
                    part.kind != TypeKind::Enum && part.kind != TypeKind::Ptr && part.kind != TypeKind::Unknown) {
                    addError("a value of type " + part.toString() + " cannot be put into a string");
                }
            }
        }
        checkOperandAccess(operands, types);
        return Type{TypeKind::String};
    }

    if (auto* n = std::get_if<ast::IdentifierExpr>(&expr.node)) {
        if (comptimeEval_ && comptimeEval_->hasGlobal(n->name)) {
            ComptimeValue v = *comptimeEval_->lookupGlobal(n->name);
            switch (v.kind) {
                case ComptimeValue::Kind::I64: expr.node = ast::NumberExpr{v.i}; return Type{TypeKind::I64};
                case ComptimeValue::Kind::F64: expr.node = ast::FloatExpr{v.f}; return Type{TypeKind::F64};
                case ComptimeValue::Kind::Bool: expr.node = ast::BoolExpr{v.b}; return Type{TypeKind::Bool};
                case ComptimeValue::Kind::String: expr.node = ast::StringExpr{v.s}; return Type{TypeKind::String};
                case ComptimeValue::Kind::Void: break;
            }
        }
        if (auto v = lookupVar(n->name)) {
            useVar(n->name);
            return *v;
        }
        auto it = functions_.find(n->name);
        if (it != functions_.end() && !it->second.receiver) {
            if (it->second.isUnsafe) addError("unsafe function '" + n->name + "' cannot be used as a value");
            for (size_t i = 0; i < it->second.params.size(); i++) {
                if (it->second.mode(i) != ast::ParamMode::Read) {
                    addError("function '" + n->name + "' has 'mut' or 'own' parameters and cannot be used as a value yet");
                    break;
                }
            }
            Type t; t.kind = TypeKind::Function;
            for (auto& [pname, ptype] : it->second.params) { (void)pname; t.paramTypes.push_back(ptype); }
            t.returnType = std::make_shared<Type>(it->second.returnType);
            return t;
        }
        auto candidates = visibleVarNames();
        auto fnNames = functionNames();
        candidates.insert(candidates.end(), fnNames.begin(), fnNames.end());
        addError("variable '" + n->name + "' not declared" + didYouMean(n->name, candidates));
        return Type{TypeKind::Unknown};
    }

    if (auto* n = std::get_if<ast::ArgModeExpr>(&expr.node)) return checkExpression(*n->operand);

    if (auto* n = std::get_if<ast::BinaryExpr>(&expr.node)) {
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

    if (auto* n = std::get_if<ast::UnaryExpr>(&expr.node)) {
        Type operand = checkExpression(*n->operand);
        if (n->op == ast::UnaryOp::Neg) {
            if (!operand.isNumeric()) addError("negation operand must be numeric, got " + operand.toString());
            return operand;
        }
        expectBool(operand, "operand of '!'");
        return Type{TypeKind::Bool};
    }

    if (auto* n = std::get_if<ast::CallExpr>(&expr.node)) {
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

    if (auto* n = std::get_if<ast::MethodCallExpr>(&expr.node)) {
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
            if (localType->kind != TypeKind::Vec && (localType->kind != TypeKind::Struct || localType->isSlice())) {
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

    if (std::get_if<ast::ArrayAccessExpr>(&expr.node)) return checkIndex(expr);
    if (std::get_if<ast::SliceExpr>(&expr.node)) return checkSlice(expr);
    if (auto* n = std::get_if<ast::ArrayLiteralExpr>(&expr.node)) return checkArrayLiteral(*n);

    if (auto* n = std::get_if<ast::StringIndexExpr>(&expr.node)) {
        checkExpression(*n->str);
        Type indexType = checkExpression(*n->index);
        if (!indexType.isNumeric()) addError("string index must be numeric, got " + indexType.toString());
        return Type{TypeKind::U8};
    }

    if (auto* n = std::get_if<ast::AddressOfExpr>(&expr.node)) {
        Type inner = checkExpression(*n->operand);
        if (inner.isSlice()) addError("cannot take the address of a slice");
        if (auto* deref = std::get_if<ast::DerefExpr>(&n->operand->node)) {
            if (std::get_if<ast::ElementPtrExpr>(&deref->operand->node)) {
                ast::Expression pointer = std::move(*deref->operand);
                expr = std::move(pointer);
            }
        }
        Type t; t.kind = TypeKind::Ptr; t.pointee = std::make_shared<Type>(inner);
        return t;
    }

    if (auto* n = std::get_if<ast::DerefExpr>(&expr.node)) {
        Type operand = checkExpression(*n->operand);
        if (!std::get_if<ast::ElementPtrExpr>(&n->operand->node)) requireUnsafe("reading through a raw pointer");
        if (operand.kind == TypeKind::Ptr) return *operand.pointee;
        addError("cannot dereference non-pointer type " + operand.toString());
        return Type{TypeKind::Unknown};
    }

    if (auto* n = std::get_if<ast::CastExpr>(&expr.node)) {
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

    if (auto* n = std::get_if<ast::FieldAccessExpr>(&expr.node)) {
        auto* typeName = std::get_if<ast::IdentifierExpr>(&n->object->node);
        if (typeName && dataEnums_.count(typeName->name) && !lookupVar(typeName->name)) {
            std::string name = typeName->name;
            std::string variant = n->field;
            return constructVariant(expr, name, variant, {});
        }
        if (typeName && enums_.count(typeName->name) && !lookupVar(typeName->name)) {
            std::string enumName = typeName->name;
            auto& variants = enums_.at(enumName);
            auto it = std::find(variants.begin(), variants.end(), n->field);
            if (it == variants.end()) {
                addError("enum '" + enumName + "' has no variant '" + n->field + "'" + didYouMean(n->field, variants));
                return Type{TypeKind::Unknown};
            }
            Type type; type.kind = TypeKind::Enum; type.structName = enumName;
            ast::Expression index{ast::NumberExpr{it - variants.begin()}};
            wrapInCast(index, type);
            expr = std::move(index);
            return type;
        }
        Type objType = checkExpression(*n->object);
        if (objType.kind == TypeKind::Box) {
            bool testEmpty = n->field == "isEmpty";
            if (!testEmpty && n->field != "value") {
                addError("a Box has only the 'value' and 'isEmpty' fields, not '" + n->field + "'");
                return Type{TypeKind::Unknown};
            }
            Type result = testEmpty ? Type{TypeKind::Bool} : *objType.pointee;
            auto box = std::move(n->object);
            expr.node = ast::UnboxExpr{std::move(box), testEmpty};
            return result;
        }
        if (objType.kind == TypeKind::Vec) {
            if (n->field != "len") {
                addError("a Vec has only the 'len' field, not '" + n->field + "'");
                return Type{TypeKind::Unknown};
            }
            auto vec = std::move(n->object);
            expr.node = ast::VecOpExpr{ast::VecOp::Length, std::move(vec), nullptr};
            return Type{TypeKind::I64};
        }
        if (objType.kind != TypeKind::Struct) {
            addError("field access requires a struct type, got " + objType.toString());
            return Type{TypeKind::Unknown};
        }
        if (isDataEnum(objType)) {
            addError("'" + objType.structName + "' is an enum, use 'match' to get its data");
            return Type{TypeKind::Unknown};
        }
        if (objType.isSlice()) {
            if (n->field == "len") return Type{TypeKind::I64};
            addError("a slice has only the 'len' field, not '" + n->field + "'");
            return Type{TypeKind::Unknown};
        }
        auto& fields = structs_[objType.structName];
        auto it = std::find_if(fields.begin(), fields.end(), [&](auto& f) { return f.first == n->field; });
        if (it == fields.end()) {
            addError("struct '" + objType.structName + "' has no field '" + n->field + "'" +
                      didYouMean(n->field, fieldNames(objType.structName)));
            return Type{TypeKind::Unknown};
        }
        return it->second;
    }

    if (auto* n = std::get_if<ast::FunctionLiteralExpr>(&expr.node)) {
        return checkFunctionLiteral(*n);
    }

    if (auto* n = std::get_if<ast::StructLiteralExpr>(&expr.node)) {
        if (dataEnums_.count(n->structName)) {
            addError("'" + n->structName + "' is an enum, create it as '" + n->structName + "." +
                      dataEnums_.at(n->structName).variants.front() + "'");
            for (auto& [fname, fexpr] : n->fields) { (void)fname; checkExpression(fexpr); }
            return Type{TypeKind::Unknown};
        }
        if (!structs_.count(n->structName)) {
            addError("struct '" + n->structName + "' not declared" + didYouMean(n->structName, structNames()));
            for (auto& [fname, fexpr] : n->fields) { (void)fname; checkExpression(fexpr); }
            return Type{TypeKind::Unknown};
        }
        auto& fields = structs_[n->structName];
        std::unordered_set<std::string> given;
        for (auto& [fieldName, fieldExpr] : n->fields) {
            if (!given.insert(fieldName).second) addError("field '" + fieldName + "' is given more than once");
            Type valueType = checkExpression(fieldExpr);
            consume(fieldExpr, valueType);
            auto it = std::find_if(fields.begin(), fields.end(), [&](auto& f) { return f.first == fieldName; });
            if (it == fields.end()) {
                addError("struct '" + n->structName + "' has no field '" + fieldName + "'" +
                          didYouMean(fieldName, fieldNames(n->structName)));
            } else if (!assignable(fieldExpr, valueType, it->second)) {
                addError("type mismatch for field '" + fieldName + "': expected " + it->second.toString() + ", got " +
                          valueType.toString() + conversionHint(fieldExpr, valueType, it->second));
            }
        }
        Type t; t.kind = TypeKind::Struct; t.structName = n->structName;
        return t;
    }

    return Type{TypeKind::Unknown};
}

void TypeChecker::printErrors() const {
    for (auto& e : errors_) std::fprintf(stderr, "type error in %s: %s\n", e.location.c_str(), e.message.c_str());
}

} // namespace agn::parser
