// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"

#include <algorithm>
#include <unordered_set>

namespace agn::parser {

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

static bool createsMapValue(const ast::Expression& expr) {
    auto* op = std::get_if<ast::MapOpExpr>(&expr.node);
    return op && (op->op == ast::MapOp::Remove || op->op == ast::MapOp::Keys || op->op == ast::MapOp::Clone);
}

bool TypeChecker::createsOwnedValue(const ast::Expression& expr) {
    if (auto* ident = std::get_if<ast::IdentifierExpr>(&expr.node)) {
        return !lookupVar(ident->name) && functions_.count(ident->name);
    }
    return std::get_if<ast::CallExpr>(&expr.node) || std::get_if<ast::MethodCallExpr>(&expr.node) ||
           std::get_if<ast::BinaryExpr>(&expr.node) || std::get_if<ast::TemplateStringExpr>(&expr.node) ||
           std::get_if<ast::FunctionLiteralExpr>(&expr.node) || std::get_if<ast::StructLiteralExpr>(&expr.node) ||
           std::get_if<ast::ReplaceExpr>(&expr.node) || std::get_if<ast::BoxExpr>(&expr.node) ||
           std::get_if<ast::ArrayLiteralExpr>(&expr.node) || createsVecValue(expr) ||
           createsMapValue(expr);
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

    if (std::get_if<ast::TemplateStringExpr>(&expr.node)) return checkTemplateString(expr);

    if (std::get_if<ast::IdentifierExpr>(&expr.node)) return checkIdentifier(expr);

    if (auto* n = std::get_if<ast::ArgModeExpr>(&expr.node)) return checkExpression(*n->operand);

    if (std::get_if<ast::BinaryExpr>(&expr.node)) return checkBinary(expr);

    if (std::get_if<ast::UnaryExpr>(&expr.node)) return checkUnary(expr);

    if (std::get_if<ast::CallExpr>(&expr.node)) return checkCall(expr);

    if (std::get_if<ast::MethodCallExpr>(&expr.node)) return checkMethodCall(expr);

    if (std::get_if<ast::ArrayAccessExpr>(&expr.node)) return checkIndex(expr);
    if (std::get_if<ast::SliceExpr>(&expr.node)) return checkSlice(expr);
    if (auto* n = std::get_if<ast::ArrayLiteralExpr>(&expr.node)) return checkArrayLiteral(*n);

    if (auto* n = std::get_if<ast::StringIndexExpr>(&expr.node)) {
        checkExpression(*n->str);
        Type indexType = checkExpression(*n->index);
        if (!indexType.isNumeric()) addError("string index must be numeric, got " + indexType.toString());
        return Type{TypeKind::U8};
    }

    if (std::get_if<ast::AddressOfExpr>(&expr.node)) return checkAddressOf(expr);

    if (std::get_if<ast::DerefExpr>(&expr.node)) return checkDeref(expr);

    if (std::get_if<ast::CastExpr>(&expr.node)) return checkCast(expr);

    if (std::get_if<ast::FieldAccessExpr>(&expr.node)) return checkFieldAccess(expr);

    if (auto* n = std::get_if<ast::FunctionLiteralExpr>(&expr.node)) {
        return checkFunctionLiteral(*n);
    }

    if (std::get_if<ast::StructLiteralExpr>(&expr.node)) return checkStructLiteral(expr);

    return Type{TypeKind::Unknown};
}

Type TypeChecker::checkTemplateString(ast::Expression& expr) {
    auto* n = std::get_if<ast::TemplateStringExpr>(&expr.node);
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

Type TypeChecker::checkIdentifier(ast::Expression& expr) {
    auto* n = std::get_if<ast::IdentifierExpr>(&expr.node);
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

Type TypeChecker::checkAddressOf(ast::Expression& expr) {
    auto* n = std::get_if<ast::AddressOfExpr>(&expr.node);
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

Type TypeChecker::checkDeref(ast::Expression& expr) {
    auto* n = std::get_if<ast::DerefExpr>(&expr.node);
    Type operand = checkExpression(*n->operand);
    if (!std::get_if<ast::ElementPtrExpr>(&n->operand->node)) requireUnsafe("reading through a raw pointer");
    if (operand.kind == TypeKind::Ptr) return *operand.pointee;
    addError("cannot dereference non-pointer type " + operand.toString());
    return Type{TypeKind::Unknown};
}

Type TypeChecker::checkFieldAccess(ast::Expression& expr) {
    auto* n = std::get_if<ast::FieldAccessExpr>(&expr.node);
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
    if (objType.kind == TypeKind::Map) {
        if (n->field != "len") {
            addError("a Map has only the 'len' field, not '" + n->field + "'");
            return Type{TypeKind::Unknown};
        }
        auto map = std::move(n->object);
        expr.node = ast::MapOpExpr{ast::MapOp::Length, std::move(map), nullptr, nullptr};
        return Type{TypeKind::I64};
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

Type TypeChecker::checkStructLiteral(ast::Expression& expr) {
    auto* n = std::get_if<ast::StructLiteralExpr>(&expr.node);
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

} // namespace agn::parser
