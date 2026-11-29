// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/typechecker.hpp"

namespace agn::parser {

namespace {

struct Path {
    std::string root;
    std::vector<std::string> parts;

    std::string toString() const {
        std::string text = root;
        for (auto& part : parts) text += part == "[]" ? part : "." + part;
        return text;
    }
};

bool overlaps(const Path& a, const Path& b) {
    if (a.root != b.root) return false;
    for (size_t i = 0; i < a.parts.size() && i < b.parts.size(); i++) {
        if (a.parts[i] != b.parts[i]) return false;
    }
    return true;
}

std::optional<Path> pathOf(const ast::Expression& expr) {
    if (auto* n = std::get_if<ast::IdentifierExpr>(&expr.node)) return Path{n->name, {}};
    if (auto* n = std::get_if<ast::AddressOfExpr>(&expr.node)) return pathOf(*n->operand);
    if (auto* n = std::get_if<ast::FieldAccessExpr>(&expr.node)) {
        auto path = pathOf(*n->object);
        if (path) path->parts.push_back(n->field);
        return path;
    }
    if (auto* n = std::get_if<ast::ArrayAccessExpr>(&expr.node)) return Path{n->name, {"[]"}};
    if (auto* n = std::get_if<ast::DerefExpr>(&expr.node)) {
        auto* element = std::get_if<ast::ElementPtrExpr>(&n->operand->node);
        if (!element) return std::nullopt;
        auto path = pathOf(*element->data);
        if (path && !path->parts.empty() && path->parts.back() == "data") path->parts.back() = "[]";
        return path;
    }
    if (auto* n = std::get_if<ast::MakeSliceExpr>(&expr.node)) {
        auto path = pathOf(*n->data);
        if (!path) return path;
        if (!path->parts.empty() && path->parts.back() == "data") path->parts.back() = "[]";
        else path->parts.push_back("[]");
        return path;
    }
    return std::nullopt;
}

struct Access {
    Path path;
    bool exclusive;
    size_t argument;
};

} // namespace

void TypeChecker::checkExclusivity(const std::vector<CallAccess>& arguments) {
    std::vector<Access> accesses;
    for (size_t i = 0; i < arguments.size(); i++) {
        const CallAccess& argument = arguments[i];
        if (argument.expr) {
            if (auto* literal = std::get_if<ast::FunctionLiteralExpr>(&argument.expr->node)) {
                for (auto& name : literal->capturedVars) accesses.push_back(Access{Path{name, {}}, true, i});
                continue;
            }
        }
        auto path = argument.expr ? pathOf(*argument.expr) : std::optional<Path>(Path{argument.name, {}});
        if (!path) continue;
        bool exclusive = argument.mode != ast::ParamMode::Read;
        if (!exclusive && isCopyType(argument.type) && !argument.type.isSlice()) continue;
        accesses.push_back(Access{*path, exclusive, i});
    }

    for (size_t i = 0; i < accesses.size(); i++) {
        for (size_t j = i + 1; j < accesses.size(); j++) {
            const Access& a = accesses[i];
            const Access& b = accesses[j];
            if (a.argument == b.argument || (!a.exclusive && !b.exclusive) || !overlaps(a.path, b.path)) continue;
            addError("conflicting access: '" + a.path.toString() + "' and '" + b.path.toString() +
                     "' overlap in one call, and one of them is modified or moved");
            return;
        }
    }
}

} // namespace agn::parser
