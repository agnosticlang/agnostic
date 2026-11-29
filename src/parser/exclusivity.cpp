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

const ast::Expression& unwrapped(const ast::Expression& expr) {
    if (auto* temp = std::get_if<ast::TempExpr>(&expr.node)) return unwrapped(*temp->operand);
    return expr;
}

std::optional<Path> pathOf(const ast::Expression& expr) {
    if (auto* n = std::get_if<ast::MoveExpr>(&expr.node)) return pathOf(*n->operand);
    if (auto* n = std::get_if<ast::UnboxExpr>(&expr.node)) {
        auto path = pathOf(*n->box);
        if (path) path->parts.push_back("value");
        return path;
    }
    if (auto* n = std::get_if<ast::IdentifierExpr>(&expr.node)) return Path{n->name, {}};
    if (auto* n = std::get_if<ast::AddressOfExpr>(&expr.node)) return pathOf(*n->operand);
    if (auto* n = std::get_if<ast::FieldAccessExpr>(&expr.node)) {
        auto path = pathOf(*n->object);
        if (path) path->parts.push_back(n->field);
        return path;
    }
    if (auto* n = std::get_if<ast::ArrayAccessExpr>(&expr.node)) {
        auto path = pathOf(*n->object);
        if (path) path->parts.push_back("[]");
        return path;
    }
    if (auto* n = std::get_if<ast::DerefExpr>(&expr.node)) {
        auto* element = std::get_if<ast::ElementPtrExpr>(&n->operand->node);
        if (!element) return std::nullopt;
        auto path = pathOf(*element->data);
        if (path && !path->parts.empty() && path->parts.back() == "data") path->parts.back() = "[]";
        return path;
    }
    if (auto* n = std::get_if<ast::MakeSliceExpr>(&expr.node)) {
        if (n->vec) {
            auto path = pathOf(*n->vec);
            if (path) path->parts.push_back("[]");
            return path;
        }
        auto path = pathOf(*n->data);
        if (!path) return path;
        bool sliceData = !std::get_if<ast::AddressOfExpr>(&n->data->node);
        if (sliceData && !path->parts.empty() && path->parts.back() == "data") path->parts.back() = "[]";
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

void collectExclusive(const ast::Expression& expr, std::vector<Path>& out) {
    auto add = [&out](const std::optional<Path>& path) {
        if (path) out.push_back(*path);
    };
    auto visit = [&out](const ast::Expression& inner) { collectExclusive(inner, out); };
    auto& node = expr.node;
    if (auto* n = std::get_if<ast::TempExpr>(&node)) {
        visit(*n->operand);
    } else if (auto* n = std::get_if<ast::MoveExpr>(&node)) {
        add(pathOf(*n->operand));
    } else if (auto* n = std::get_if<ast::AddressOfExpr>(&node)) {
        if (n->exclusive) add(pathOf(*n->operand));
        visit(*n->operand);
    } else if (auto* n = std::get_if<ast::MakeSliceExpr>(&node)) {
        if (n->exclusive) add(pathOf(expr));
        if (n->vec) visit(*n->vec);
        visit(*n->low);
        visit(*n->high);
    } else if (auto* n = std::get_if<ast::FunctionLiteralExpr>(&node)) {
        for (auto& name : n->capturedVars) add(Path{name, {}});
    } else if (auto* n = std::get_if<ast::VecOpExpr>(&node)) {
        bool modifies = n->op != ast::VecOp::Length && n->op != ast::VecOp::Clone;
        if (modifies) add(pathOf(*n->vec));
        visit(*n->vec);
        if (n->argument) visit(*n->argument);
    } else if (auto* n = std::get_if<ast::MapOpExpr>(&node)) {
        bool modifies = n->op == ast::MapOp::Set || n->op == ast::MapOp::Remove || n->op == ast::MapOp::Clear;
        if (modifies) add(pathOf(*n->map));
        visit(*n->map);
        if (n->key) visit(*n->key);
        if (n->value) visit(*n->value);
    } else if (auto* n = std::get_if<ast::BoxExpr>(&node)) {
        visit(*n->value);
    } else if (auto* n = std::get_if<ast::UnboxExpr>(&node)) {
        visit(*n->box);
    } else if (auto* n = std::get_if<ast::CallExpr>(&node)) {
        for (auto& arg : n->args) visit(arg);
    } else if (auto* n = std::get_if<ast::MethodCallExpr>(&node)) {
        if (n->exclusiveReceiver) add(n->receiver ? pathOf(*n->receiver) : Path{n->object, {}});
        if (n->receiver) visit(*n->receiver);
        for (auto& arg : n->args) visit(arg);
    } else if (auto* n = std::get_if<ast::BinaryExpr>(&node)) {
        visit(*n->left);
        visit(*n->right);
    } else if (auto* n = std::get_if<ast::UnaryExpr>(&node)) {
        visit(*n->operand);
    } else if (auto* n = std::get_if<ast::CastExpr>(&node)) {
        visit(*n->operand);
    } else if (auto* n = std::get_if<ast::FieldAccessExpr>(&node)) {
        visit(*n->object);
    } else if (auto* n = std::get_if<ast::ArrayAccessExpr>(&node)) {
        visit(*n->object);
        visit(*n->index);
    } else if (auto* n = std::get_if<ast::ArrayLiteralExpr>(&node)) {
        for (auto& element : n->elements) visit(element);
    } else if (auto* n = std::get_if<ast::StructLiteralExpr>(&node)) {
        for (auto& [name, value] : n->fields) visit(value);
    } else if (auto* n = std::get_if<ast::ReplaceExpr>(&node)) {
        visit(*n->target);
        visit(*n->value);
    } else if (auto* n = std::get_if<ast::SwapExpr>(&node)) {
        visit(*n->first);
        visit(*n->second);
    } else if (auto* n = std::get_if<ast::TemplateStringExpr>(&node)) {
        for (auto& part : n->parts) {
            if (auto* value = std::get_if<ast::TemplateExprPart>(&part)) visit(*value->expr);
        }
    }
}

std::string conflictMessage(const Path& a, const Path& b) {
    return "conflicting access: '" + a.toString() + "' and '" + b.toString() +
           "' overlap in one call, and one of them is modified or moved";
}

} // namespace

void TypeChecker::checkIndexKeepsContainer(const ast::Expression& container, const ast::Expression& index,
                                           bool holdsValue) {
    auto path = pathOf(container);
    if (!path) return;
    bool inside = holdsValue;
    for (auto& part : path->parts) inside = inside || part == "[]" || part == "value";
    if (!inside) return;
    std::vector<Path> modified;
    collectExclusive(index, modified);
    for (auto& changed : modified) {
        if (changed.root != path->root) continue;
        addError("the index modifies the container being indexed, compute it in a variable first");
        return;
    }
}

void TypeChecker::checkSwapKeepsPlaces(const ast::Expression& first, const ast::Expression& second) {
    const ast::Expression* place = &unwrapped(second);
    while (place) {
        if (auto* address = std::get_if<ast::AddressOfExpr>(&place->node)) {
            place = address->operand.get();
        } else if (auto* field = std::get_if<ast::FieldAccessExpr>(&place->node)) {
            place = field->object.get();
        } else if (auto* element = std::get_if<ast::ArrayAccessExpr>(&place->node)) {
            if (auto* address = std::get_if<ast::AddressOfExpr>(&first.node)) {
                checkIndexKeepsContainer(*address->operand, *element->index, false);
            }
            place = element->object.get();
        } else {
            place = nullptr;
        }
    }
}

void TypeChecker::checkExclusivity(const std::vector<CallAccess>& arguments) {
    std::vector<Access> accesses;
    for (size_t i = 0; i < arguments.size(); i++) {
        const CallAccess& argument = arguments[i];
        if (argument.expr) {
            if (auto* literal = std::get_if<ast::FunctionLiteralExpr>(&unwrapped(*argument.expr).node)) {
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
            addError(conflictMessage(a.path, b.path));
            return;
        }
    }

    for (size_t i = 0; i < arguments.size(); i++) {
        if (!arguments[i].expr) continue;
        const ast::Expression& value = unwrapped(*arguments[i].expr);
        bool nested = std::get_if<ast::CallExpr>(&value.node) || std::get_if<ast::MethodCallExpr>(&value.node) || std::get_if<ast::VecOpExpr>(&value.node) ||
                      std::get_if<ast::MapOpExpr>(&value.node) ||
                      std::get_if<ast::BinaryExpr>(&value.node) || std::get_if<ast::StructLiteralExpr>(&value.node) ||
                      std::get_if<ast::TemplateStringExpr>(&value.node);
        if (!nested) continue;
        std::vector<Path> modified;
        collectExclusive(value, modified);
        for (auto& path : modified) {
            for (auto& access : accesses) {
                if (access.argument == i || !overlaps(access.path, path)) continue;
                addError(conflictMessage(access.path, path));
                return;
            }
        }
    }
}

void TypeChecker::checkOperandAccess(const std::vector<const ast::Expression*>& operands,
                                     const std::vector<Type>& types) {
    std::vector<CallAccess> accesses;
    for (size_t i = 0; i < operands.size(); i++) {
        accesses.push_back(CallAccess{operands[i], "", ast::ParamMode::Read, types[i]});
    }
    checkExclusivity(accesses);
}

} // namespace agn::parser
