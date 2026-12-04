// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/resolver.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <set>

namespace agn::parser {

namespace {

bool isIntrinsicModule(const std::string& id) { return id == "stdio" || id == "os" || id == "string"; }

enum class SymbolKind { Type, Function, Const };

struct Symbol {
    SymbolKind kind;
    bool exported;
};

using Symbols = std::map<std::string, Symbol>;

std::string qualify(const std::string& module, const std::string& name) {
    return module.empty() ? name : module + "." + name;
}

std::string lastSegment(const std::string& path) {
    auto slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

ast::Expression identifier(const std::string& name) { return ast::Expression{ast::IdentifierExpr{name}}; }

class Resolver {
public:
    std::map<std::string, Symbols> symbols;
    std::vector<TypeError> errors;

    void declare(const std::string& module, const ast::Program& program) {
        Symbols& table = symbols[module];
        for (auto& s : program.structs) table.emplace(s.name, Symbol{SymbolKind::Type, s.isExported});
        for (auto& e : program.enums) table.emplace(e.name, Symbol{SymbolKind::Type, e.isExported});
        for (auto& f : program.functions) {
            if (!f.receiver) table.emplace(f.name, Symbol{SymbolKind::Function, f.isExported});
        }
        for (auto& c : program.consts) table.emplace(c.name, Symbol{SymbolKind::Const, c.isExported});
    }

    void resolveUnit(const std::string& module, const std::string& file, ast::Program& program) {
        module_ = module;
        file_ = file;
        aliases_.clear();
        line_ = column_ = 0;
        for (auto& import : program.imports) {
            std::string alias = import.alias.value_or(lastSegment(import.path));
            auto added = aliases_.emplace(alias, import.module);
            if (!added.second && added.first->second != import.module) {
                fail("two imports are named '" + alias + "', rename one with 'import \"path\" as name'");
            }
        }

        for (auto& c : program.consts) {
            at(c.line, c.column);
            c.type = type(c.type);
            if (c.value) expression(*c.value);
            c.file = file;
        }
        for (auto& s : program.structs) {
            typeParams_ = {s.typeParams.begin(), s.typeParams.end()};
            for (auto& f : s.fields) {
                at(f.line, f.column);
                f.type = type(f.type);
            }
            typeParams_.clear();
            s.name = qualify(module, s.name);
            s.module = module;
            s.file = file;
        }
        for (auto& e : program.enums) {
            e.name = qualify(module, e.name);
            e.file = file;
        }
        for (auto& f : program.functions) function(f);
    }

private:
    std::string module_;
    std::string file_;
    std::map<std::string, std::string> aliases_;
    std::set<std::string> typeParams_;
    std::vector<std::set<std::string>> scopes_;
    size_t line_ = 0;
    size_t column_ = 0;

    void at(size_t line, size_t column) {
        line_ = line;
        column_ = column;
    }

    void fail(const std::string& message) {
        errors.push_back(TypeError{message, "", line_, column_, file_});
    }

    bool isLocal(const std::string& name) const {
        return std::any_of(scopes_.begin(), scopes_.end(), [&](auto& scope) { return scope.count(name) != 0; });
    }

    const Symbol* find(const std::string& module, const std::string& name) const {
        auto table = symbols.find(module);
        if (table == symbols.end()) return nullptr;
        auto found = table->second.find(name);
        return found == table->second.end() ? nullptr : &found->second;
    }

    const std::string* importedModule(const std::string& name) {
        if (isLocal(name)) return nullptr;
        auto found = aliases_.find(name);
        if (found != aliases_.end()) return &found->second;
        if (!find(module_, name) && !name.empty() && symbols.count(name)) {
            fail("module '" + name + "' is not imported, add: import \"" + name + "\"");
        }
        return nullptr;
    }

    bool requireVisible(const std::string& module, const std::string& name, const Symbol& symbol) {
        if (symbol.exported) return true;
        fail("'" + name + "' in module '" + module + "' is private, declare it with 'pub'");
        return false;
    }

    bool belongsToMain(const std::string& name) const {
        static const std::set<std::string> builtins = {"i64",  "i32",   "i8",    "u64",     "u32",  "u8",
                                                       "f64",  "bool",  "string", "int",    "float", "void",
                                                       "Box",  "Vec",   "Map",    "box",    "clone",  "replace", "swap"};
        return !module_.empty() && find("", name) && !builtins.count(name);
    }

    std::string ownName(const std::string& name) {
        const Symbol* own = find(module_, name);
        if (own && own->kind != SymbolKind::Const) return qualify(module_, name);
        if (!own && belongsToMain(name)) fail("'" + name + "' is not declared in module '" + module_ + "'");
        return name;
    }

    std::string type(const std::string& text) {
        std::string out;
        size_t i = 0;
        int brackets = 0;
        while (i < text.size()) {
            char c = text[i];
            if (!std::isalpha(static_cast<unsigned char>(c)) && c != '_') {
                if (c == '[') brackets++;
                if (c == ']') brackets--;
                out += c;
                i++;
                continue;
            }
            size_t start = i;
            while (i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_' ||
                                       text[i] == '.')) {
                i++;
            }
            std::string name = text.substr(start, i - start);
            out += brackets > 0 ? name : typeName(name);
        }
        return out;
    }

    std::string typeName(const std::string& name) {
        auto dot = name.find('.');
        if (dot == std::string::npos) {
            if (name == "func" || name == "type" || typeParams_.count(name)) return name;
            const Symbol* own = find(module_, name);
            if (own && own->kind == SymbolKind::Type) return qualify(module_, name);
            if (!own && belongsToMain(name)) fail("type '" + name + "' is not declared in module '" + module_ + "'");
            return name;
        }
        std::string alias = name.substr(0, dot);
        std::string member = name.substr(dot + 1);
        auto module = aliases_.find(alias);
        if (module == aliases_.end()) {
            fail("unknown type '" + name + "', '" + alias + "' is not an imported module");
            return member;
        }
        const Symbol* symbol = find(module->second, member);
        if (!symbol || symbol->kind != SymbolKind::Type) {
            fail("module '" + module->second + "' has no type '" + member + "'");
            return member;
        }
        requireVisible(module->second, member, *symbol);
        return qualify(module->second, member);
    }

    void function(ast::Function& f) {
        at(f.line, f.column);
        typeParams_.clear();
        for (auto& p : f.params) {
            if (p.isComptime && p.type == "type") typeParams_.insert(p.name);
        }
        scopes_.assign(1, {});
        if (f.receiver) {
            at(f.receiver->line, f.receiver->column);
            f.receiver->type = type(f.receiver->type);
            std::string base = f.receiver->type.substr(0, f.receiver->type.find('<'));
            auto owner = module_.empty() ? std::string::npos : base.rfind(module_ + ".", 0);
            bool own = module_.empty() ? base.find('.') == std::string::npos
                                       : owner == 0 && base.find('.', module_.size() + 1) == std::string::npos;
            if (!own) fail("a method must be declared in the module of its type, not on '" + base + "'");
            scopes_.back().insert(f.receiver->name);
        }
        for (auto& p : f.params) {
            at(p.line, p.column);
            p.type = type(p.type);
            scopes_.back().insert(p.name);
        }
        at(f.line, f.column);
        f.returnType = type(f.returnType);
        block(f.body);
        scopes_.clear();
        typeParams_.clear();
        if (!f.receiver) f.name = qualify(module_, f.name);
        f.module = module_;
        f.file = file_;
    }

    void block(std::vector<ast::Statement>& body) {
        scopes_.emplace_back();
        for (auto& s : body) statement(s);
        scopes_.pop_back();
    }

    void statement(ast::Statement& s) {
        if (s.line) at(s.line, s.column);
        if (auto* n = std::get_if<ast::VarDeclStmt>(&s.node)) {
            n->varType = type(n->varType);
            if (n->value) expression(*n->value);
            scopes_.back().insert(n->name);
        } else if (auto* n = std::get_if<ast::ConstDecl>(&s.node)) {
            n->type = type(n->type);
            if (n->value) expression(*n->value);
            scopes_.back().insert(n->name);
        } else if (auto* n = std::get_if<ast::AssignmentStmt>(&s.node)) {
            expression(n->value);
        } else if (auto* n = std::get_if<ast::ArrayAssignmentStmt>(&s.node)) {
            expression(n->object);
            expression(n->index);
            expression(n->value);
        } else if (auto* n = std::get_if<ast::PointerAssignmentStmt>(&s.node)) {
            expression(n->target);
            expression(n->value);
        } else if (auto* n = std::get_if<ast::FieldAssignmentStmt>(&s.node)) {
            expression(n->object);
            expression(n->value);
        } else if (auto* n = std::get_if<ast::IfStmt>(&s.node)) {
            expression(n->condition);
            block(n->thenBody);
            if (n->elseBody) block(*n->elseBody);
        } else if (auto* n = std::get_if<ast::ForStmt>(&s.node)) {
            if (n->condition) expression(*n->condition);
            block(n->body);
        } else if (auto* n = std::get_if<ast::ReturnStmt>(&s.node)) {
            if (n->value) expression(*n->value);
        } else if (auto* n = std::get_if<ast::ExpressionStmt>(&s.node)) {
            expression(n->expr);
        } else if (auto* n = std::get_if<ast::ComptimeStmt>(&s.node)) {
            for (auto& inner : n->body) statement(inner);
        } else if (auto* n = std::get_if<ast::UnsafeStmt>(&s.node)) {
            block(n->body);
        } else if (auto* n = std::get_if<ast::MatchStmt>(&s.node)) {
            expression(n->subject);
            for (auto& arm : n->arms) {
                at(arm.line, arm.column);
                std::set<std::string> bound;
                for (auto& pattern : arm.patterns) matchPattern(pattern, bound);
                scopes_.push_back(std::move(bound));
                block(arm.body);
                scopes_.pop_back();
            }
            if (n->elseBody) block(*n->elseBody);
        }
    }

    void matchPattern(ast::Expression& pattern, std::set<std::string>& bound) {
        auto* call = std::get_if<ast::MethodCallExpr>(&pattern.node);
        if (!call) {
            expression(pattern);
            return;
        }
        std::vector<ast::Expression> names = std::move(call->args);
        call->args.clear();
        expression(pattern);
        for (auto& name : names) {
            if (auto* binding = std::get_if<ast::IdentifierExpr>(&name.node)) bound.insert(binding->name);
        }
        if (auto* resolved = std::get_if<ast::MethodCallExpr>(&pattern.node)) resolved->args = std::move(names);
    }

    void expressions(std::vector<ast::Expression>& list) {
        for (auto& e : list) expression(e);
    }

    void fieldAccess(ast::Expression& e) {
        auto& access = std::get<ast::FieldAccessExpr>(e.node);
        auto* object = std::get_if<ast::IdentifierExpr>(&access.object->node);
        const std::string* module = object ? importedModule(object->name) : nullptr;
        if (!module) {
            expression(*access.object);
            return;
        }
        const Symbol* symbol = find(*module, access.field);
        if (symbol && !requireVisible(*module, access.field, *symbol)) return;
        if (symbol && symbol->kind != SymbolKind::Const) {
            e = identifier(qualify(*module, access.field));
            return;
        }
        if (!symbol) fail("module '" + *module + "' has no constant '" + access.field + "'");
        object->name = *module;
    }

    void methodCall(ast::Expression& e) {
        auto& call = std::get<ast::MethodCallExpr>(e.node);
        expressions(call.args);
        if (call.receiver) {
            expression(*call.receiver);
            auto* target = std::get_if<ast::IdentifierExpr>(&call.receiver->node);
            if (target && target->name.find('.') != std::string::npos && !isLocal(target->name)) {
                call.object = target->name;
                call.receiver.reset();
            }
            return;
        }
        if (isLocal(call.object)) return;
        const std::string* module = importedModule(call.object);
        if (!module) {
            call.object = ownName(call.object);
            return;
        }
        const Symbol* symbol = find(*module, call.member);
        call.object = *module;
        if (!symbol) return;
        if (!requireVisible(*module, call.member, *symbol)) return;
        if (symbol->kind == SymbolKind::Function && !isIntrinsicModule(*module)) {
            ast::CallExpr direct{qualify(*module, call.member), std::move(call.args)};
            e.node = std::move(direct);
        }
    }

    void directCall(ast::Expression& e) {
        auto& call = std::get<ast::CallExpr>(e.node);
        expressions(call.args);
        if (isLocal(call.function)) return;
        const Symbol* own = find(module_, call.function);
        if (own && own->kind == SymbolKind::Function && isIntrinsicModule(module_)) {
            ast::MethodCallExpr intrinsic;
            intrinsic.object = module_;
            intrinsic.member = call.function;
            intrinsic.args = std::move(call.args);
            e.node = std::move(intrinsic);
            return;
        }
        call.function = ownName(call.function);
    }

    void expression(ast::Expression& e) {
        if (std::get_if<ast::FieldAccessExpr>(&e.node)) {
            fieldAccess(e);
        } else if (std::get_if<ast::MethodCallExpr>(&e.node)) {
            methodCall(e);
        } else if (std::get_if<ast::CallExpr>(&e.node)) {
            directCall(e);
        } else if (auto* n = std::get_if<ast::IdentifierExpr>(&e.node)) {
            if (!isLocal(n->name)) {
                if (n->name.find('<') != std::string::npos) n->name = type(n->name);
                else n->name = ownName(n->name);
            }
        } else if (auto* n = std::get_if<ast::TemplateStringExpr>(&e.node)) {
            for (auto& part : n->parts) {
                if (auto* inner = std::get_if<ast::TemplateExprPart>(&part)) expression(*inner->expr);
            }
        } else if (auto* n = std::get_if<ast::BinaryExpr>(&e.node)) {
            expression(*n->left);
            expression(*n->right);
        } else if (auto* n = std::get_if<ast::UnaryExpr>(&e.node)) {
            expression(*n->operand);
        } else if (auto* n = std::get_if<ast::ArrayAccessExpr>(&e.node)) {
            expression(*n->object);
            expression(*n->index);
        } else if (auto* n = std::get_if<ast::ArrayLiteralExpr>(&e.node)) {
            expressions(n->elements);
        } else if (auto* n = std::get_if<ast::StringIndexExpr>(&e.node)) {
            expression(*n->str);
            expression(*n->index);
        } else if (auto* n = std::get_if<ast::AddressOfExpr>(&e.node)) {
            expression(*n->operand);
        } else if (auto* n = std::get_if<ast::DerefExpr>(&e.node)) {
            expression(*n->operand);
        } else if (auto* n = std::get_if<ast::CastExpr>(&e.node)) {
            expression(*n->operand);
            n->targetType = type(n->targetType);
        } else if (auto* n = std::get_if<ast::SliceExpr>(&e.node)) {
            expression(*n->object);
            if (n->low) expression(*n->low);
            if (n->high) expression(*n->high);
        } else if (auto* n = std::get_if<ast::ArgModeExpr>(&e.node)) {
            expression(*n->operand);
        } else if (auto* n = std::get_if<ast::FunctionLiteralExpr>(&e.node)) {
            scopes_.emplace_back();
            for (auto& p : n->params) {
                p.type = type(p.type);
                scopes_.back().insert(p.name);
            }
            n->returnType = type(n->returnType);
            block(n->body);
            scopes_.pop_back();
        } else if (auto* n = std::get_if<ast::StructLiteralExpr>(&e.node)) {
            n->structName = type(n->structName);
            for (auto& field : n->fields) expression(field.value);
        }
    }
};

void collectNames(const ast::Expression& e, std::vector<std::string>& names) {
    if (auto* n = std::get_if<ast::IdentifierExpr>(&e.node)) {
        names.push_back(n->name);
    } else if (auto* n = std::get_if<ast::BinaryExpr>(&e.node)) {
        collectNames(*n->left, names);
        collectNames(*n->right, names);
    } else if (auto* n = std::get_if<ast::UnaryExpr>(&e.node)) {
        collectNames(*n->operand, names);
    } else if (auto* n = std::get_if<ast::CastExpr>(&e.node)) {
        collectNames(*n->operand, names);
    }
}

void orderConstants(std::vector<ast::ConstDecl>& consts) {
    std::map<std::string, size_t> byName;
    for (size_t i = 0; i < consts.size(); i++) byName.emplace(consts[i].name, i);
    std::vector<bool> visited(consts.size());
    std::vector<size_t> order;
    std::function<void(size_t)> visit = [&](size_t index) {
        if (visited[index]) return;
        visited[index] = true;
        std::vector<std::string> names;
        if (consts[index].value) collectNames(*consts[index].value, names);
        for (auto& name : names) {
            auto found = byName.find(name);
            if (found != byName.end()) visit(found->second);
        }
        order.push_back(index);
    };
    for (size_t i = 0; i < consts.size(); i++) visit(i);
    std::vector<ast::ConstDecl> sorted;
    for (size_t index : order) sorted.push_back(std::move(consts[index]));
    consts = std::move(sorted);
}

template <typename T>
void append(std::vector<T>& to, std::vector<T>& from) {
    for (auto& item : from) to.push_back(std::move(item));
    from.clear();
}

} // namespace

std::vector<TypeError> resolveModules(std::vector<SourceUnit>& main, std::vector<ModuleUnit>& modules,
                                      ast::Program& result) {
    Resolver resolver;
    resolver.symbols[""];
    for (auto& unit : main) resolver.declare("", unit.program);
    for (auto& module : modules) {
        resolver.symbols[module.id];
        for (auto& unit : module.files) resolver.declare(module.id, unit.program);
    }

    result.package = "main";
    for (auto& module : modules) {
        ast::Module loaded;
        loaded.name = module.id;
        for (auto& unit : module.files) {
            resolver.resolveUnit(module.id, unit.file, unit.program);
            append(result.structs, unit.program.structs);
            append(result.enums, unit.program.enums);
            append(result.functions, unit.program.functions);
            append(loaded.consts, unit.program.consts);
        }
        orderConstants(loaded.consts);
        result.modules.push_back(std::move(loaded));
    }
    for (auto& unit : main) {
        resolver.resolveUnit("", unit.file, unit.program);
        append(result.structs, unit.program.structs);
        append(result.enums, unit.program.enums);
        append(result.functions, unit.program.functions);
        append(result.consts, unit.program.consts);
    }
    orderConstants(result.consts);
    return resolver.errors;
}

} // namespace agn::parser
