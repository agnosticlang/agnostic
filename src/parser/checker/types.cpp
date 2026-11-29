// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"

#include <cstdint>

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
        case TypeKind::Map:
            return *keyType == *other.keyType && *pointee == *other.pointee;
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

std::optional<int64_t> integerConstant(const ast::Expression& expr) {
    if (auto* n = std::get_if<ast::NumberExpr>(&expr.node)) return n->value;
    if (auto* n = std::get_if<ast::UnaryExpr>(&expr.node)) {
        if (n->op != ast::UnaryOp::Neg) return std::nullopt;
        if (auto v = integerConstant(*n->operand)) return -*v;
    }
    return std::nullopt;
}

bool constantFits(int64_t value, const Type& type) {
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

void wrapInCast(ast::Expression& expr, const Type& to) {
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

std::string conversionHint(const Type& from, const Type& to) {
    if (from.isNumeric() && to.kind == TypeKind::Bool) return " (compare instead, e.g. 'x != 0')";
    if (from.canCastTo(to)) return " (convert explicitly with 'as " + to.toString() + "')";
    if (from.kind == TypeKind::Bool && to.isFloat()) return " (cast to an integer type first)";
    if ((from.kind == TypeKind::Ptr && to.isInteger()) || (from.isInteger() && to.kind == TypeKind::Ptr)) {
        return " (pointers convert only to and from i64 or u64)";
    }
    return "";
}

bool assignable(const ast::Expression& expr, const Type& from, const Type& to) {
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

std::string printHint(const std::string& function, const Type& given) {
    std::string base = function == "stdio.Println" ? "stdio.Println" : "stdio.Print";
    if (function != "stdio.Println" && function != "stdio.Print") return "";
    if (given.kind == TypeKind::String) return " (use " + base + "Str)";
    if (given.kind == TypeKind::F64) return " (use " + base + "Float)";
    if (given.kind == TypeKind::Bool) return " (use " + base + "Bool)";
    return "";
}

std::string conversionHint(const ast::Expression& expr, const Type& from, const Type& to) {
    auto value = integerConstant(expr);
    if (value && to.isNumeric()) return " (constant " + std::to_string(*value) + " does not fit in " + to.toString() + ")";
    return conversionHint(from, to);
}

TypeList splitTypeList(const std::string& text, size_t start, char close) {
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
        case TypeKind::Map: return "Map<" + keyType->toString() + "," + pointee->toString() + ">";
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

} // namespace agn::parser
