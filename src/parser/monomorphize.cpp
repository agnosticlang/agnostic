// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/monomorphize.hpp"
#include "parser/comptime_eval.hpp"

#include <cctype>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace agn::parser {

namespace {

using Subst = std::unordered_map<std::string, std::string>;
struct GenSubst {
    const Subst* types = nullptr;
};

struct GenericArg {
    bool isType = false;
    std::string typeName;
    ComptimeValue value;
};

struct SourcePos {
    std::string location;
    size_t line = 0;
    size_t column = 0;
    std::string file;
};

struct Constant {
    ComptimeValue value;
    std::string type;
};

using ConstScope = std::unordered_map<std::string, std::optional<Constant>>;

struct MonoState {
    std::unordered_map<std::string, ast::StructDecl> templates;
    std::unordered_set<std::string> registered;
    std::unordered_set<std::string> inProgress;
    std::vector<ast::StructDecl> newStructs;

    std::unordered_map<std::string, ast::Function> functionTemplates;
    std::unordered_map<std::string, ast::Function> methodTemplates;
    std::unordered_map<std::string, GenericOrigin> origins;
    std::unordered_map<std::string, GenericOrigin> functionOrigins;
    std::unordered_set<std::string> registeredFns;
    std::unordered_set<std::string> inProgressFns;
    std::vector<ast::Function> newFunctions;

    ast::Program* program = nullptr;
    std::string targetOs;
    std::string targetArch;

    std::vector<ConstScope> scopes;
    ConstScope globals;
    std::unordered_map<std::string, ConstScope> moduleConsts;
    std::unordered_map<std::string, ConstScope> moduleExports;

    SourcePos pos;
    std::vector<TypeError> errors;
};

void addError(MonoState& st, std::string message) {
    st.errors.push_back(TypeError{std::move(message), st.pos.location, st.pos.line, st.pos.column, st.pos.file});
}

const Constant* findConstant(const MonoState& st, const std::string& name) {
    for (auto it = st.scopes.rbegin(); it != st.scopes.rend(); ++it) {
        auto found = it->find(name);
        if (found != it->end()) return found->second ? &*found->second : nullptr;
    }
    return nullptr;
}

bool isLocalName(const MonoState& st, const std::string& name) {
    for (size_t i = 1; i < st.scopes.size(); i++) {
        if (st.scopes[i].count(name)) return true;
    }
    return false;
}

void shadow(MonoState& st, const std::string& name) {
    if (!st.scopes.empty()) st.scopes.back()[name] = std::nullopt;
}

ast::Expression literalOf(const ComptimeValue& value) {
    switch (value.kind) {
        case ComptimeValue::Kind::F64: return ast::Expression{ast::FloatExpr{value.f}};
        case ComptimeValue::Kind::Bool: return ast::Expression{ast::BoolExpr{value.b}};
        case ComptimeValue::Kind::String: return ast::Expression{ast::StringExpr{value.s}};
        default: return ast::Expression{ast::NumberExpr{value.i}};
    }
}

ast::Expression constantExpr(const Constant& constant) {
    ast::Expression literal = literalOf(constant.value);
    if (constant.type.empty()) return literal;
    return ast::Expression{ast::CastExpr{std::make_unique<ast::Expression>(std::move(literal)), constant.type}};
}

std::string checkConstantType(const std::string& type, const ComptimeValue& value) {
    using Kind = ComptimeValue::Kind;
    if (type.empty()) return "";
    if (type == "bool") return value.kind == Kind::Bool ? "" : "value is not a bool";
    if (type == "string") return value.kind == Kind::String ? "" : "value is not a string";
    if (type == "f64" || type == "float") return value.isNumeric() ? "" : "value is not a number";
    if (value.kind != Kind::I64) return "value is not an integer";
    int64_t v = value.i;
    bool fits = false;
    if (type == "i64" || type == "int") fits = true;
    else if (type == "i32") fits = v >= INT32_MIN && v <= INT32_MAX;
    else if (type == "i8") fits = v >= INT8_MIN && v <= INT8_MAX;
    else if (type == "u64") fits = v >= 0;
    else if (type == "u32") fits = v >= 0 && v <= UINT32_MAX;
    else if (type == "u8") fits = v >= 0 && v <= UINT8_MAX;
    else return "constants must have a numeric, bool, or string type";
    return fits ? "" : std::to_string(v) + " does not fit in " + type;
}

std::string rewriteTypeString(const std::string& s, MonoState& st, const Subst* subst);
void rewriteStmt(ast::Statement& s, MonoState& st, const GenSubst& subst);
void rewriteExpr(ast::Expression& e, MonoState& st, const GenSubst& subst);
std::string instantiateFunction(const ast::Function& tmpl, const std::vector<GenericArg>& args, MonoState& st);
std::optional<std::string> instantiateCallArgs(const ast::Function& tmpl, std::vector<ast::Expression>& callArgs,
                                               MonoState& st);
void rewriteBlock(std::vector<ast::Statement>& body, MonoState& st, const GenSubst& subst);

ast::Expression cloneExpr(const ast::Expression& e);
ast::Statement cloneStmt(const ast::Statement& s);

std::vector<ast::Expression> cloneExprs(const std::vector<ast::Expression>& v) {
    std::vector<ast::Expression> out;
    out.reserve(v.size());
    for (auto& e : v) out.push_back(cloneExpr(e));
    return out;
}

std::vector<ast::Statement> cloneStmts(const std::vector<ast::Statement>& v) {
    std::vector<ast::Statement> out;
    out.reserve(v.size());
    for (auto& s : v) out.push_back(cloneStmt(s));
    return out;
}

ast::Expression cloneExpr(const ast::Expression& e) {
    ast::Expression out;
    std::visit(
        [&](const auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, ast::NumberExpr> || std::is_same_v<T, ast::FloatExpr> ||
                          std::is_same_v<T, ast::BoolExpr> || std::is_same_v<T, ast::StringExpr> ||
                          std::is_same_v<T, ast::IdentifierExpr>) {
                out.node = node;
            } else if constexpr (std::is_same_v<T, ast::TemplateStringExpr>) {
                ast::TemplateStringExpr copy;
                for (auto& part : node.parts) {
                    if (auto* lit = std::get_if<ast::TemplateLiteralPart>(&part)) {
                        copy.parts.push_back(*lit);
                    } else {
                        auto* ep = std::get_if<ast::TemplateExprPart>(&part);
                        ast::TemplateExprPart newPart;
                        newPart.expr = std::make_unique<ast::Expression>(cloneExpr(*ep->expr));
                        newPart.format = ep->format;
                        copy.parts.push_back(std::move(newPart));
                    }
                }
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::BinaryExpr>) {
                ast::BinaryExpr copy;
                copy.op = node.op;
                copy.left = std::make_unique<ast::Expression>(cloneExpr(*node.left));
                copy.right = std::make_unique<ast::Expression>(cloneExpr(*node.right));
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::UnaryExpr>) {
                ast::UnaryExpr copy;
                copy.op = node.op;
                copy.operand = std::make_unique<ast::Expression>(cloneExpr(*node.operand));
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::CallExpr>) {
                ast::CallExpr copy;
                copy.function = node.function;
                copy.args = cloneExprs(node.args);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::MethodCallExpr>) {
                ast::MethodCallExpr copy;
                copy.object = node.object;
                copy.member = node.member;
                copy.args = cloneExprs(node.args);
                copy.kind = node.kind;
                copy.resolvedStructName = node.resolvedStructName;
                if (node.receiver) copy.receiver = std::make_unique<ast::Expression>(cloneExpr(*node.receiver));
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::ArrayAccessExpr>) {
                ast::ArrayAccessExpr copy;
                copy.object = std::make_unique<ast::Expression>(cloneExpr(*node.object));
                copy.index = std::make_unique<ast::Expression>(cloneExpr(*node.index));
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::ArrayLiteralExpr>) {
                out.node = ast::ArrayLiteralExpr{cloneExprs(node.elements), node.elementType};
            } else if constexpr (std::is_same_v<T, ast::ArgModeExpr>) {
                out.node = ast::ArgModeExpr{node.mode, std::make_unique<ast::Expression>(cloneExpr(*node.operand))};
            } else if constexpr (std::is_same_v<T, ast::SliceExpr>) {
                ast::SliceExpr copy;
                copy.object = std::make_unique<ast::Expression>(cloneExpr(*node.object));
                if (node.low) copy.low = std::make_unique<ast::Expression>(cloneExpr(*node.low));
                if (node.high) copy.high = std::make_unique<ast::Expression>(cloneExpr(*node.high));
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::StringIndexExpr>) {
                ast::StringIndexExpr copy;
                copy.str = std::make_unique<ast::Expression>(cloneExpr(*node.str));
                copy.index = std::make_unique<ast::Expression>(cloneExpr(*node.index));
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::AddressOfExpr>) {
                ast::AddressOfExpr copy;
                copy.operand = std::make_unique<ast::Expression>(cloneExpr(*node.operand));
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::DerefExpr>) {
                ast::DerefExpr copy;
                copy.operand = std::make_unique<ast::Expression>(cloneExpr(*node.operand));
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::CastExpr>) {
                ast::CastExpr copy;
                copy.operand = std::make_unique<ast::Expression>(cloneExpr(*node.operand));
                copy.targetType = node.targetType;
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::FieldAccessExpr>) {
                ast::FieldAccessExpr copy;
                copy.object = std::make_unique<ast::Expression>(cloneExpr(*node.object));
                copy.field = node.field;
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::FunctionLiteralExpr>) {
                ast::FunctionLiteralExpr copy;
                copy.params = node.params;
                copy.returnType = node.returnType;
                copy.body = cloneStmts(node.body);
                copy.capturedVars = node.capturedVars;
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::StructLiteralExpr>) {
                ast::StructLiteralExpr copy;
                copy.structName = node.structName;
                for (auto& [fname, fexpr] : node.fields) copy.fields.push_back({fname, cloneExpr(fexpr)});
                out.node = std::move(copy);
            }
        },
        e.node);
    return out;
}

ast::Statement cloneStmt(const ast::Statement& s) {
    ast::Statement out;
    out.line = s.line;
    out.column = s.column;
    std::visit(
        [&](const auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, ast::VarDeclStmt>) {
                ast::VarDeclStmt copy;
                copy.name = node.name;
                copy.varType = node.varType;
                if (node.value) copy.value = cloneExpr(*node.value);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::AssignmentStmt>) {
                ast::AssignmentStmt copy;
                copy.name = node.name;
                copy.value = cloneExpr(node.value);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::ArrayAssignmentStmt>) {
                out.node = ast::ArrayAssignmentStmt{cloneExpr(node.object), cloneExpr(node.index),
                                                    cloneExpr(node.value), node.compound};
            } else if constexpr (std::is_same_v<T, ast::PointerAssignmentStmt>) {
                ast::PointerAssignmentStmt copy;
                copy.target = cloneExpr(node.target);
                copy.value = cloneExpr(node.value);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::FieldAssignmentStmt>) {
                ast::FieldAssignmentStmt copy;
                copy.object = cloneExpr(node.object);
                copy.field = node.field;
                copy.value = cloneExpr(node.value);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::IfStmt>) {
                ast::IfStmt copy;
                copy.condition = cloneExpr(node.condition);
                copy.thenBody = cloneStmts(node.thenBody);
                if (node.elseBody) copy.elseBody = cloneStmts(*node.elseBody);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::UnsafeStmt>) {
                out.node = ast::UnsafeStmt{cloneStmts(node.body)};
            } else if constexpr (std::is_same_v<T, ast::ForStmt>) {
                ast::ForStmt copy;
                if (node.condition) copy.condition = cloneExpr(*node.condition);
                copy.body = cloneStmts(node.body);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::ReturnStmt>) {
                ast::ReturnStmt copy;
                if (node.value) copy.value = cloneExpr(*node.value);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::ExpressionStmt>) {
                ast::ExpressionStmt copy;
                copy.expr = cloneExpr(node.expr);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::ComptimeStmt>) {
                ast::ComptimeStmt copy;
                copy.body = cloneStmts(node.body);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::MatchStmt>) {
                ast::MatchStmt copy;
                copy.subject = cloneExpr(node.subject);
                copy.takes = node.takes;
                for (auto& arm : node.arms) {
                    copy.arms.push_back(
                        ast::MatchArm{cloneExprs(arm.patterns), cloneStmts(arm.body), arm.line, arm.column});
                }
                if (node.elseBody) copy.elseBody = cloneStmts(*node.elseBody);
                out.node = std::move(copy);
            } else if constexpr (std::is_same_v<T, ast::BreakStmt> || std::is_same_v<T, ast::ContinueStmt> ||
                                 std::is_same_v<T, ast::ConstDecl>) {
                out.node = node;
            }
        },
        s.node);
    return out;
}

bool isIdentChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

std::string canonicalTypeName(const std::string& name) {
    if (name == "int") return "i64";
    if (name == "float") return "f64";
    return name;
}

std::string mangle(const std::string& name, const std::vector<std::string>& args) {
    static const char* digits = "0123456789ABCDEF";
    std::string m = "__gen_" + name;
    for (auto& a : args) {
        m += "_";
        for (char c : a) {
            if (isIdentChar(c)) {
                m += c;
                continue;
            }
            auto byte = static_cast<unsigned char>(c);
            m += std::string("_x") + digits[byte >> 4] + digits[byte & 15];
        }
    }
    return m;
}

std::string argKey(const GenericArg& a) {
    if (a.isType) return a.typeName;
    switch (a.value.kind) {
        case ComptimeValue::Kind::I64: return std::to_string(a.value.i);
        case ComptimeValue::Kind::F64: return std::to_string(a.value.f);
        case ComptimeValue::Kind::Bool: return a.value.b ? "true" : "false";
        case ComptimeValue::Kind::String: return a.value.s;
        case ComptimeValue::Kind::Void: return "void";
    }
    return "";
}

std::optional<Constant> evaluateConstant(ast::ConstDecl& decl, MonoState& st) {
    st.pos.line = decl.line;
    st.pos.column = decl.column;
    rewriteExpr(*decl.value, st, GenSubst{});
    ComptimeEvaluator evaluator(*st.program, st.targetOs, st.targetArch);
    auto value = evaluator.eval(*decl.value);
    if (!value || value->kind == ComptimeValue::Kind::Void) {
        addError(st, "constant '" + decl.name + "' must have a compile-time value: " + evaluator.lastError());
        return std::nullopt;
    }
    std::string problem = checkConstantType(decl.type, *value);
    if (!problem.empty()) {
        addError(st, "constant '" + decl.name + "': " + problem);
        return std::nullopt;
    }
    if (decl.type == "f64" || decl.type == "float") value = ComptimeValue::makeF64(value->asDouble());
    return Constant{*value, decl.type};
}

void rewriteBlock(std::vector<ast::Statement>& body, MonoState& st, const GenSubst& subst) {
    st.scopes.emplace_back();
    for (auto& s : body) rewriteStmt(s, st, subst);
    st.scopes.pop_back();
}

std::string instantiateStruct(const std::string& name, const std::vector<std::string>& args, MonoState& st) {
    std::string mangled = mangle(name, args);
    if (st.registered.count(mangled)) return mangled;
    if (st.inProgress.count(mangled)) {
        addError(st, "recursive generic instantiation of '" + name + "'");
        return mangled;
    }
    auto tmplIt = st.templates.find(name);
    if (tmplIt == st.templates.end()) {
        addError(st, "'" + name + "' is not a declared generic struct");
        return mangled;
    }
    const ast::StructDecl& tmpl = tmplIt->second;
    if (tmpl.typeParams.size() != args.size()) {
        addError(st, "'" + name + "' expects " + std::to_string(tmpl.typeParams.size()) + " type argument(s), got " +
                         std::to_string(args.size()));
        return mangled;
    }

    Subst subst;
    for (size_t i = 0; i < tmpl.typeParams.size(); i++) subst[tmpl.typeParams[i]] = args[i];

    st.inProgress.insert(mangled);
    SourcePos savedPos = st.pos;
    std::vector<ConstScope> savedScopes = std::exchange(
        st.scopes, {tmpl.module.empty() ? st.globals : st.moduleConsts[tmpl.module]});
    std::vector<ast::Parameter> concreteFields;
    for (auto& f : tmpl.fields) {
        st.pos = SourcePos{tmpl.name, f.line, f.column, tmpl.file};
        concreteFields.push_back(
            ast::Parameter{f.name, rewriteTypeString(f.type, st, &subst), false, f.line, f.column});
    }
    st.pos = savedPos;
    st.scopes = std::move(savedScopes);
    st.inProgress.erase(mangled);
    st.registered.insert(mangled);

    st.origins[mangled] = GenericOrigin{name, args};
    st.newStructs.push_back(
        ast::StructDecl{mangled, {}, std::move(concreteFields), tmpl.line, tmpl.column, tmpl.module});
    st.newStructs.back().isExported = tmpl.isExported;
    st.newStructs.back().file = tmpl.file;
    return mangled;
}

std::string rewriteOne(const std::string& s, size_t& pos, MonoState& st, const Subst* subst) {
    if (pos < s.size() && s[pos] == '*') {
        pos++;
        return "*" + rewriteOne(s, pos, st, subst);
    }
    if (s.compare(pos, 2, "[]") == 0) {
        pos += 2;
        return "[]" + rewriteOne(s, pos, st, subst);
    }
    if (pos < s.size() && s[pos] == '[') {
        size_t close = s.find(']', pos);
        std::string size = s.substr(pos + 1, close - pos - 1);
        pos = close + 1;
        if (size.find_first_not_of("0123456789") != std::string::npos) {
            const Constant* constant = findConstant(st, size);
            if (!constant || constant->value.kind != ComptimeValue::Kind::I64 || constant->value.i <= 0) {
                addError(st, "array size must be a positive integer constant, got '" + size + "'");
                size = "1";
            } else {
                size = std::to_string(constant->value.i);
            }
        } else if (size.find_first_not_of('0') == std::string::npos) {
            addError(st, "array size must be a positive integer constant, got '" + size + "'");
        }
        return "[" + size + "]" + rewriteOne(s, pos, st, subst);
    }
    if (s.compare(pos, 5, "func(") == 0) {
        pos += 5;
        std::string out = "func(";
        bool first = true;
        while (pos < s.size() && s[pos] != ')') {
            if (!first) out += ",";
            first = false;
            out += rewriteOne(s, pos, st, subst);
            if (pos < s.size() && s[pos] == ',') pos++;
        }
        if (pos < s.size()) pos++; // ')'
        out += ")";
        if (s.compare(pos, 2, "->") == 0) {
            pos += 2;
            out += "->" + rewriteOne(s, pos, st, subst);
        }
        return out;
    }

    size_t start = pos;
    while (pos < s.size() && (isIdentChar(s[pos]) || s[pos] == '.')) pos++;
    std::string name = s.substr(start, pos - start);

    if ((name == "Box" || name == "Vec" || name == "Map") && !st.templates.count(name) && pos < s.size() &&
        s[pos] == '<') {
        pos++;
        std::string inner = rewriteOne(s, pos, st, subst);
        while (pos < s.size() && s[pos] == ',') {
            pos++;
            inner += "," + rewriteOne(s, pos, st, subst);
        }
        if (pos < s.size() && s[pos] == '>') pos++;
        return name + "<" + inner + ">";
    }

    if (pos < s.size() && s[pos] == '<') {
        pos++;
        std::vector<std::string> args;
        while (pos < s.size() && s[pos] != '>') {
            args.push_back(canonicalTypeName(rewriteOne(s, pos, st, subst)));
            if (pos < s.size() && s[pos] == ',') pos++;
        }
        if (pos < s.size()) pos++; // '>'
        return instantiateStruct(name, args, st);
    }

    if (subst) {
        auto it = subst->find(name);
        if (it != subst->end()) return it->second;
    }
    return name;
}

std::string rewriteTypeString(const std::string& s, MonoState& st, const Subst* subst) {
    if (s.empty()) return s;
    size_t pos = 0;
    return rewriteOne(s, pos, st, subst);
}

void rewriteStmt(ast::Statement& s, MonoState& st, const GenSubst& subst) {
    st.pos.line = s.line;
    st.pos.column = s.column;
    if (auto* decl = std::get_if<ast::ConstDecl>(&s.node)) {
        ast::ConstDecl copy = *decl;
        auto literal = std::make_shared<ast::Expression>(cloneExpr(*copy.value));
        copy.value = literal;
        auto constant = evaluateConstant(copy, st);
        st.scopes.back()[copy.name] = constant;
        s.node = ast::ComptimeStmt{};
        return;
    }
    std::visit(
        [&](auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, ast::VarDeclStmt>) {
                if (!node.varType.empty()) node.varType = rewriteTypeString(node.varType, st, subst.types);
                if (node.value) rewriteExpr(*node.value, st, subst);
                shadow(st, node.name);
            } else if constexpr (std::is_same_v<T, ast::AssignmentStmt>) {
                if (findConstant(st, node.name)) addError(st, "cannot assign to constant '" + node.name + "'");
                rewriteExpr(node.value, st, subst);
            } else if constexpr (std::is_same_v<T, ast::ArrayAssignmentStmt>) {
                rewriteExpr(node.object, st, subst);
                rewriteExpr(node.index, st, subst);
                rewriteExpr(node.value, st, subst);
            } else if constexpr (std::is_same_v<T, ast::PointerAssignmentStmt>) {
                rewriteExpr(node.target, st, subst);
                rewriteExpr(node.value, st, subst);
            } else if constexpr (std::is_same_v<T, ast::FieldAssignmentStmt>) {
                rewriteExpr(node.object, st, subst);
                rewriteExpr(node.value, st, subst);
            } else if constexpr (std::is_same_v<T, ast::IfStmt>) {
                rewriteExpr(node.condition, st, subst);
                rewriteBlock(node.thenBody, st, subst);
                if (node.elseBody) rewriteBlock(*node.elseBody, st, subst);
            } else if constexpr (std::is_same_v<T, ast::UnsafeStmt>) {
                rewriteBlock(node.body, st, subst);
            } else if constexpr (std::is_same_v<T, ast::ForStmt>) {
                if (node.condition) rewriteExpr(*node.condition, st, subst);
                rewriteBlock(node.body, st, subst);
            } else if constexpr (std::is_same_v<T, ast::ReturnStmt>) {
                if (node.value) rewriteExpr(*node.value, st, subst);
            } else if constexpr (std::is_same_v<T, ast::ExpressionStmt>) {
                rewriteExpr(node.expr, st, subst);
            } else if constexpr (std::is_same_v<T, ast::ComptimeStmt>) {
                for (auto& s2 : node.body) rewriteStmt(s2, st, subst);
            } else if constexpr (std::is_same_v<T, ast::MatchStmt>) {
                rewriteExpr(node.subject, st, subst);
                for (auto& arm : node.arms) {
                    for (auto& pattern : arm.patterns) rewriteExpr(pattern, st, subst);
                    rewriteBlock(arm.body, st, subst);
                }
                if (node.elseBody) rewriteBlock(*node.elseBody, st, subst);
            }
        },
        s.node);
}

bool replaceConstant(ast::Expression& e, MonoState& st) {
    if (auto* ident = std::get_if<ast::IdentifierExpr>(&e.node)) {
        const Constant* constant = findConstant(st, ident->name);
        if (!constant) return false;
        e = constantExpr(*constant);
        return true;
    }
    auto* access = std::get_if<ast::FieldAccessExpr>(&e.node);
    if (!access) return false;
    auto* object = std::get_if<ast::IdentifierExpr>(&access->object->node);
    if (!object || isLocalName(st, object->name)) return false;
    auto module = st.moduleExports.find(object->name);
    if (module == st.moduleExports.end()) return false;
    auto found = module->second.find(access->field);
    if (found == module->second.end() || !found->second) return false;
    e = constantExpr(*found->second);
    return true;
}

void rewriteExpr(ast::Expression& e, MonoState& st, const GenSubst& subst) {
    if (replaceConstant(e, st)) return;
    if (auto* ident = std::get_if<ast::IdentifierExpr>(&e.node); ident && subst.types) {
        auto found = subst.types->find(ident->name);
        if (found != subst.types->end()) ident->name = found->second;
    }
    if (auto* address = std::get_if<ast::AddressOfExpr>(&e.node)) {
        auto* ident = std::get_if<ast::IdentifierExpr>(&address->operand->node);
        if (ident && findConstant(st, ident->name)) {
            addError(st, "cannot take the address of constant '" + ident->name + "'");
            return;
        }
    }
    std::visit(
        [&](auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, ast::BinaryExpr>) {
                rewriteExpr(*node.left, st, subst);
                rewriteExpr(*node.right, st, subst);
            } else if constexpr (std::is_same_v<T, ast::UnaryExpr>) {
                rewriteExpr(*node.operand, st, subst);
            } else if constexpr (std::is_same_v<T, ast::CallExpr>) {
                for (auto& a : node.args) rewriteExpr(a, st, subst);
                auto tmplIt = st.functionTemplates.find(node.function);
                if (tmplIt != st.functionTemplates.end() && node.args.size() == tmplIt->second.params.size()) {
                    auto mangled = instantiateCallArgs(tmplIt->second, node.args, st);
                    if (mangled) node.function = *mangled;
                }
            } else if constexpr (std::is_same_v<T, ast::MethodCallExpr>) {
                if (node.receiver) rewriteExpr(*node.receiver, st, subst);
                for (auto& a : node.args) rewriteExpr(a, st, subst);
            } else if constexpr (std::is_same_v<T, ast::ArrayAccessExpr>) {
                rewriteExpr(*node.object, st, subst);
                rewriteExpr(*node.index, st, subst);
            } else if constexpr (std::is_same_v<T, ast::ArrayLiteralExpr>) {
                for (auto& element : node.elements) rewriteExpr(element, st, subst);
            } else if constexpr (std::is_same_v<T, ast::ArgModeExpr>) {
                rewriteExpr(*node.operand, st, subst);
            } else if constexpr (std::is_same_v<T, ast::SliceExpr>) {
                rewriteExpr(*node.object, st, subst);
                if (node.low) rewriteExpr(*node.low, st, subst);
                if (node.high) rewriteExpr(*node.high, st, subst);
            } else if constexpr (std::is_same_v<T, ast::StringIndexExpr>) {
                rewriteExpr(*node.str, st, subst);
                rewriteExpr(*node.index, st, subst);
            } else if constexpr (std::is_same_v<T, ast::AddressOfExpr>) {
                rewriteExpr(*node.operand, st, subst);
            } else if constexpr (std::is_same_v<T, ast::DerefExpr>) {
                rewriteExpr(*node.operand, st, subst);
            } else if constexpr (std::is_same_v<T, ast::CastExpr>) {
                rewriteExpr(*node.operand, st, subst);
                node.targetType = rewriteTypeString(node.targetType, st, subst.types);
            } else if constexpr (std::is_same_v<T, ast::FieldAccessExpr>) {
                rewriteExpr(*node.object, st, subst);
            } else if constexpr (std::is_same_v<T, ast::FunctionLiteralExpr>) {
                for (auto& p : node.params) p.type = rewriteTypeString(p.type, st, subst.types);
                node.returnType = rewriteTypeString(node.returnType, st, subst.types);
                st.scopes.emplace_back();
                for (auto& p : node.params) shadow(st, p.name);
                for (auto& s2 : node.body) rewriteStmt(s2, st, subst);
                st.scopes.pop_back();
            } else if constexpr (std::is_same_v<T, ast::StructLiteralExpr>) {
                node.structName = rewriteTypeString(node.structName, st, subst.types);
                for (auto& [fname, fexpr] : node.fields) rewriteExpr(fexpr, st, subst);
            } else if constexpr (std::is_same_v<T, ast::TemplateStringExpr>) {
                for (auto& part : node.parts) {
                    if (auto* e2 = std::get_if<ast::TemplateExprPart>(&part)) rewriteExpr(*e2->expr, st, subst);
                }
            }
        },
        e.node);
}

std::optional<std::string> instantiateCallArgs(const ast::Function& tmpl, std::vector<ast::Expression>& callArgs,
                                               MonoState& st) {
    std::vector<size_t> comptimeIndices;
    std::vector<GenericArg> args;
    for (size_t idx = 0; idx < tmpl.params.size(); idx++) {
        const ast::Parameter& param = tmpl.params[idx];
        if (!param.isComptime) continue;
        comptimeIndices.push_back(idx);
        std::string what = "argument " + std::to_string(idx) + " of '" + tmpl.name + "'";
        if (param.type == "type") {
            auto* ident = std::get_if<ast::IdentifierExpr>(&callArgs[idx].node);
            if (!ident) {
                addError(st, what + " must be a type name");
                return std::nullopt;
            }
            args.push_back(GenericArg{true, canonicalTypeName(ident->name), ComptimeValue{}});
        } else {
            ComptimeEvaluator evaluator(*st.program, st.targetOs, st.targetArch);
            auto value = evaluator.eval(callArgs[idx]);
            if (!value) {
                addError(st, what + " must be a compile-time constant: " + evaluator.lastError());
                return std::nullopt;
            }
            args.push_back(GenericArg{false, "", *value});
        }
    }
    std::string mangled = instantiateFunction(tmpl, args, st);
    for (auto it = comptimeIndices.rbegin(); it != comptimeIndices.rend(); ++it) {
        callArgs.erase(callArgs.begin() + static_cast<long>(*it));
    }
    return mangled;
}

std::string instantiateFunction(const ast::Function& tmpl, const std::vector<GenericArg>& args, MonoState& st) {
    const std::string& name = tmpl.name;
    std::vector<std::string> keys;
    for (auto& a : args) keys.push_back(argKey(a));
    std::string mangled = mangle(name, keys);
    std::string registryKey = tmpl.receiver ? tmpl.receiver->type + "." + mangled : mangled;
    if (st.registeredFns.count(registryKey)) return mangled;
    if (st.inProgressFns.count(registryKey)) {
        addError(st, "recursive generic instantiation of '" + name + "'");
        return mangled;
    }

    std::vector<const ast::Parameter*> comptimeParams;
    for (auto& p : tmpl.params) {
        if (p.isComptime) comptimeParams.push_back(&p);
    }
    if (comptimeParams.size() != args.size()) {
        addError(st, "'" + name + "' expects " + std::to_string(comptimeParams.size()) +
                         " compile-time argument(s), got " + std::to_string(args.size()));
        return mangled;
    }

    Subst typeSubst;
    ConstScope values = tmpl.module.empty() ? st.globals : st.moduleConsts[tmpl.module];
    for (size_t i = 0; i < comptimeParams.size(); i++) {
        if (args[i].isType) typeSubst[comptimeParams[i]->name] = args[i].typeName;
        else values[comptimeParams[i]->name] = Constant{args[i].value, ""};
    }
    GenSubst subst{&typeSubst};

    st.inProgressFns.insert(registryKey);
    SourcePos savedPos = st.pos;
    st.pos = SourcePos{name, tmpl.line, tmpl.column, tmpl.file};

    ast::Function concrete;
    concrete.name = mangled;
    concrete.receiver = tmpl.receiver;
    concrete.isExported = tmpl.isExported;
    concrete.module = tmpl.module;
    concrete.file = tmpl.file;
    concrete.isUnsafe = tmpl.isUnsafe;
    concrete.line = tmpl.line;
    concrete.column = tmpl.column;
    for (auto& p : tmpl.params) {
        if (p.isComptime) continue;
        concrete.params.push_back(
            ast::Parameter{p.name, rewriteTypeString(p.type, st, subst.types), false, p.line, p.column, p.mode});
    }
    concrete.returnType = rewriteTypeString(tmpl.returnType, st, subst.types);
    concrete.body = cloneStmts(tmpl.body);
    auto callerScopes = std::move(st.scopes);
    st.scopes = {std::move(values), ConstScope{}};
    if (concrete.receiver) shadow(st, concrete.receiver->name);
    for (auto& p : concrete.params) shadow(st, p.name);
    for (auto& s : concrete.body) rewriteStmt(s, st, subst);
    st.scopes = std::move(callerScopes);
    st.pos = savedPos;

    st.inProgressFns.erase(registryKey);
    st.registeredFns.insert(registryKey);
    st.functionOrigins[mangled] = GenericOrigin{name, keys};
    st.newFunctions.push_back(std::move(concrete));
    return mangled;
}

void rewriteFunction(ast::Function& f, MonoState& st, const ConstScope& visible) {
    st.pos = SourcePos{f.name, f.line, f.column, f.file};
    GenSubst subst{};
    if (f.receiver) f.receiver->type = rewriteTypeString(f.receiver->type, st, subst.types);
    for (auto& p : f.params) p.type = rewriteTypeString(p.type, st, subst.types);
    f.returnType = rewriteTypeString(f.returnType, st, subst.types);
    st.scopes = {visible, ConstScope{}};
    if (f.receiver) shadow(st, f.receiver->name);
    for (auto& p : f.params) shadow(st, p.name);
    for (auto& s : f.body) rewriteStmt(s, st, subst);
}

void declareConstants(std::vector<ast::ConstDecl>& decls, ConstScope& scope, MonoState& st, const std::string& where) {
    for (auto& decl : decls) {
        st.scopes = {scope};
        st.pos = SourcePos{where, decl.line, decl.column, decl.file};
        if (scope.count(decl.name)) addError(st, "constant '" + decl.name + "' declared more than once");
        auto constant = evaluateConstant(decl, st);
        scope[decl.name] = constant;
    }
}

} // namespace

struct Monomorphizer::Impl {
    MonoState state;
};

Monomorphizer::Monomorphizer(ast::Program& program, std::string targetOs, std::string targetArch)
    : impl_(std::make_unique<Impl>()) {
    impl_->state.program = &program;
    impl_->state.targetOs = std::move(targetOs);
    impl_->state.targetArch = std::move(targetArch);
}

Monomorphizer::~Monomorphizer() = default;

std::vector<TypeError> Monomorphizer::run() {
    MonoState& st = impl_->state;
    ast::Program& program = *st.program;

    for (auto& mod : program.modules) {
        declareConstants(mod.consts, st.moduleConsts[mod.name], st, mod.name);
        for (auto& decl : mod.consts) {
            if (decl.isExported) st.moduleExports[mod.name][decl.name] = st.moduleConsts[mod.name][decl.name];
        }
    }
    declareConstants(program.consts, st.globals, st, "global");
    st.scopes.clear();

    std::vector<ast::StructDecl> concrete;
    for (auto& s : program.structs) {
        if (!s.typeParams.empty()) {
            st.templates[s.name] = s;
        } else {
            concrete.push_back(std::move(s));
        }
    }
    program.structs = std::move(concrete);

    for (auto& s : program.structs) {
        st.scopes = {s.module.empty() ? st.globals : st.moduleConsts[s.module]};
        for (auto& f : s.fields) {
            st.pos = SourcePos{s.name, f.line, f.column, s.file};
            f.type = rewriteTypeString(f.type, st, nullptr);
        }
    }
    st.scopes.clear();

    std::vector<ast::Function> concreteFns;
    for (auto& f : program.functions) {
        bool isGeneric = false;
        for (auto& p : f.params) {
            if (p.isComptime) { isGeneric = true; break; }
        }
        if (isGeneric && f.receiver) {
            st.pos = SourcePos{f.name, f.line, f.column, f.file};
            f.receiver->type = rewriteTypeString(f.receiver->type, st, nullptr);
            std::string key = f.receiver->type + "." + f.name;
            st.methodTemplates[key] = std::move(f);
        } else if (isGeneric) {
            std::string fname = f.name;
            st.functionTemplates[fname] = std::move(f);
        } else {
            concreteFns.push_back(std::move(f));
        }
    }
    program.functions = std::move(concreteFns);

    for (auto& f : program.functions) {
        rewriteFunction(f, st, f.module.empty() ? st.globals : st.moduleConsts[f.module]);
    }

    for (auto& s : takeStructs()) program.structs.push_back(std::move(s));
    for (auto& f : takeFunctions()) program.functions.push_back(std::move(f));
    return takeErrors();
}

const ast::Function* Monomorphizer::functionTemplate(const std::string& name) const {
    auto found = impl_->state.functionTemplates.find(name);
    return found == impl_->state.functionTemplates.end() ? nullptr : &found->second;
}

const ast::Function* Monomorphizer::methodTemplate(const std::string& structName, const std::string& method) const {
    auto found = impl_->state.methodTemplates.find(structName + "." + method);
    return found == impl_->state.methodTemplates.end() ? nullptr : &found->second;
}

const GenericOrigin* Monomorphizer::structOrigin(const std::string& structName) const {
    auto found = impl_->state.origins.find(structName);
    return found == impl_->state.origins.end() ? nullptr : &found->second;
}

std::optional<std::string> Monomorphizer::instantiate(const ast::Function& tmpl,
                                                      const std::vector<std::string>& typeArgs) {
    std::vector<GenericArg> args;
    for (auto& type : typeArgs) args.push_back(GenericArg{true, canonicalTypeName(type), ComptimeValue{}});
    size_t errorsBefore = impl_->state.errors.size();
    std::string mangled = instantiateFunction(tmpl, args, impl_->state);
    if (impl_->state.errors.size() != errorsBefore) return std::nullopt;
    return mangled;
}

std::optional<std::string> Monomorphizer::instantiateExplicit(const ast::Function& tmpl,
                                                              std::vector<ast::Expression>& callArgs) {
    size_t errorsBefore = impl_->state.errors.size();
    auto mangled = instantiateCallArgs(tmpl, callArgs, impl_->state);
    if (impl_->state.errors.size() != errorsBefore) return std::nullopt;
    return mangled;
}

std::string Monomorphizer::sourceNames(std::string text) const {
    for (;;) {
        size_t at = std::string::npos;
        const std::string* mangled = nullptr;
        const GenericOrigin* origin = nullptr;
        for (auto* known : {&impl_->state.origins, &impl_->state.functionOrigins}) {
            for (auto& [name, from] : *known) {
                size_t found = text.find(name);
                if (found == std::string::npos || (mangled && name.size() <= mangled->size())) continue;
                at = found;
                mangled = &name;
                origin = &from;
            }
        }
        if (!mangled) return text;
        std::string readable = origin->name + "<";
        for (size_t i = 0; i < origin->args.size(); i++) readable += (i ? "," : "") + origin->args[i];
        text.replace(at, mangled->size(), readable + ">");
    }
}

std::vector<ast::StructDecl> Monomorphizer::takeStructs() { return std::exchange(impl_->state.newStructs, {}); }

std::vector<ast::Function> Monomorphizer::takeFunctions() { return std::exchange(impl_->state.newFunctions, {}); }

std::vector<TypeError> Monomorphizer::takeErrors() { return std::exchange(impl_->state.errors, {}); }

} // namespace agn::parser
