// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"
#include "helpers.hpp"

#include <algorithm>
#include <cstdint>
#include <set>

namespace agn::parser {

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

} // namespace agn::parser
