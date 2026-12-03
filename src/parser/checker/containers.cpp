// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"

#include <algorithm>
#include <cstdint>

namespace agn::parser {

void TypeChecker::checkConstantIndex(const ast::Expression& index, const Type& array) {
    auto value = integerConstant(index);
    if (value && (*value < 0 || static_cast<size_t>(*value) >= array.arraySize)) {
        addError("index " + std::to_string(*value) + " is out of range for an array of size " +
                 std::to_string(array.arraySize));
    }
}

static constexpr size_t kMaxCopiedElements = 4096;

size_t TypeChecker::copiedElements(const Type& type) const {
    if (type.kind == TypeKind::Array) return type.arraySize * copiedElements(*type.elementType);
    if (type.kind != TypeKind::Struct || type.isSlice()) return 1;
    auto found = structs_.find(type.structName);
    if (found == structs_.end()) return 1;
    if (isDataEnum(type)) {
        auto& decl = dataEnums_.at(type.structName);
        size_t largest = 0;
        size_t field = 1;
        for (size_t count : decl.payloadSizes) {
            size_t variant = 0;
            for (size_t i = 0; i < count; i++) variant += copiedElements(found->second[field++].second);
            largest = std::max(largest, variant);
        }
        return 1 + largest;
    }
    size_t total = 0;
    for (auto& [name, field] : found->second) total += copiedElements(field);
    return total;
}

void TypeChecker::checkCopySize(const Type& type) {
    if (copiedElements(type) <= kMaxCopiedElements) return;
    addError("a value of type " + type.toString() + " is too large to copy (more than " +
             std::to_string(kMaxCopiedElements) + " elements), pass it as 'mut' or as a slice");
}

std::unique_ptr<ast::Expression> boxed(ast::Expression expr) {
    return std::make_unique<ast::Expression>(std::move(expr));
}

static std::unique_ptr<ast::Expression> numberExpr(int64_t value) {
    return boxed(ast::Expression{ast::NumberExpr{value}});
}

static std::unique_ptr<ast::Expression> fieldOf(const std::string& name, const std::string& field) {
    auto object = boxed(ast::Expression{ast::IdentifierExpr{name}});
    return boxed(ast::Expression{ast::FieldAccessExpr{std::move(object), field}});
}

ast::Expression emptySlice(const Type& slice) {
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

Type TypeChecker::checkIndex(ast::Expression& expr, Type* container) {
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
    if (container) *container = objectType;
    if (objectType.kind == TypeKind::Unknown) return objectType;
    if (objectType.kind == TypeKind::Map) {
        checkMapKey(*access.index, indexType, *objectType.keyType);
        checkIndexKeepsContainer(*access.object, *access.index, false);
        return *objectType.pointee;
    }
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

void TypeChecker::checkMapKey(ast::Expression& key, const Type& given, const Type& expected) {
    if (assignable(key, given, expected)) return;
    addError("the Map key has type " + expected.toString() + ", got " + given.toString() +
             conversionHint(key, given, expected));
}

Type TypeChecker::checkMapMethod(ast::Expression& expr, std::unique_ptr<ast::Expression> map, const Type& type) {
    auto& call = std::get<ast::MethodCallExpr>(expr.node);
    std::string method = call.member;
    ast::MapOp op;
    if (method == "has") op = ast::MapOp::Has;
    else if (method == "remove") op = ast::MapOp::Remove;
    else if (method == "clear") op = ast::MapOp::Clear;
    else if (method == "keys") op = ast::MapOp::Keys;
    else {
        addError("a Map has no method '" + method + "', it has has, remove, clear, and keys");
        for (auto& argument : call.args) checkExpression(argument);
        return Type{TypeKind::Unknown};
    }
    size_t expected = op == ast::MapOp::Has || op == ast::MapOp::Remove ? 1 : 0;
    if (call.args.size() != expected) {
        addError("'" + method + "' expects " + std::to_string(expected) + " argument(s), got " +
                 std::to_string(call.args.size()));
        return Type{TypeKind::Unknown};
    }
    std::unique_ptr<ast::Expression> key;
    if (expected == 1) {
        if (std::get_if<ast::ArgModeExpr>(&call.args[0].node)) {
            addError("the value passed to '" + method + "' takes no 'mut' or 'own'");
            return Type{TypeKind::Unknown};
        }
        Type given = checkExpression(call.args[0]);
        checkMapKey(call.args[0], given, *type.keyType);
        key = boxed(std::move(call.args[0]));
    }
    std::string root = placeRoot(*map);
    bool modifies = op == ast::MapOp::Remove || op == ast::MapOp::Clear;
    if (!root.empty()) useVar(root);
    if (modifies && root.empty()) {
        addError("'" + method + "' needs a Map stored in a variable, field, or element");
    } else if (modifies) {
        requireMutable(root, "modify");
    }
    Type result{TypeKind::Void};
    if (op == ast::MapOp::Has) result = Type{TypeKind::Bool};
    if (op == ast::MapOp::Remove) result = *type.pointee;
    if (op == ast::MapOp::Keys) {
        result = Type{TypeKind::Vec};
        result.pointee = type.keyType;
    }
    expr.node = ast::MapOpExpr{op, std::move(map), std::move(key), nullptr};
    return result;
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

} // namespace agn::parser
