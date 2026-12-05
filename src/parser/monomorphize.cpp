// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/monomorphize.hpp"
#include "parser/tree.hpp"

#include <cstdint>
#include <unordered_map>
#include <utility>

extern "C" {
void* MonoNew(const char* os, const char* arch);
char* MonoRun(void** state, const char* program);
char* MonoInstantiate(void** state, const char* request);
void MonoFree(void* state);
void agn_rt_free(void* pointer);
}

namespace agn::parser {

struct Monomorphizer::Impl {
    ast::Program* program = nullptr;
    void* state = nullptr;
    std::unordered_map<std::string, ast::Function> functionTemplates;
    std::unordered_map<std::string, ast::Function> methodTemplates;
    std::unordered_map<std::string, GenericOrigin> origins;
    std::unordered_map<std::string, GenericOrigin> functionOrigins;
    std::vector<ast::StructDecl> newStructs;
    std::vector<ast::Function> newFunctions;
    std::vector<TypeError> errors;

    std::string call(char* (*entry)(void**, const char*), const std::string& input) {
        char* output = entry(&state, input.c_str());
        std::string text(output);
        agn_rt_free(output);
        return text;
    }

    void readErrors(tree::Reader& reader) {
        size_t count = reader.position();
        for (size_t i = 0; i < count; i++) {
            TypeError error;
            error.message = reader.text();
            error.location = reader.text();
            error.line = reader.position();
            error.column = reader.position();
            error.file = reader.text();
            errors.push_back(std::move(error));
        }
    }

    void readTemplates(tree::Reader& reader, std::unordered_map<std::string, ast::Function>& templates) {
        size_t count = reader.position();
        for (size_t i = 0; i < count; i++) {
            std::string key = reader.text();
            templates[key] = reader.function();
        }
    }

    void readOrigins(tree::Reader& reader) {
        size_t count = reader.position();
        for (size_t i = 0; i < count; i++) {
            bool isFunction = reader.flag();
            std::string mangled = reader.text();
            GenericOrigin origin;
            origin.name = reader.text();
            size_t args = reader.position();
            for (size_t k = 0; k < args; k++) origin.args.push_back(reader.text());
            (isFunction ? functionOrigins : origins)[mangled] = std::move(origin);
        }
    }

    std::optional<std::string> instantiate(const ast::Function& tmpl, const std::string& arguments, bool explicitArgs,
                                           std::vector<ast::Expression>* callArgs) {
        std::string request;
        tree::writeInt(request, tmpl.receiver ? 1 : 0);
        tree::writeText(request, tmpl.receiver ? tmpl.receiver->type + "." + tmpl.name : tmpl.name);
        tree::writeInt(request, explicitArgs ? 1 : 0);
        request += arguments;

        std::string text = call(MonoInstantiate, request);
        tree::Reader reader(text);
        std::string mangled = reader.text();
        bool erase = reader.flag();
        size_t errorsBefore = errors.size();
        readErrors(reader);
        size_t count = reader.position();
        for (size_t i = 0; i < count; i++) newStructs.push_back(reader.structDecl());
        count = reader.position();
        for (size_t i = 0; i < count; i++) newFunctions.push_back(reader.function());
        readOrigins(reader);

        if (erase && callArgs) {
            for (size_t i = tmpl.params.size(); i-- > 0;) {
                if (tmpl.params[i].isComptime) callArgs->erase(callArgs->begin() + static_cast<long>(i));
            }
        }
        if (errors.size() != errorsBefore) return std::nullopt;
        return mangled;
    }
};

Monomorphizer::Monomorphizer(ast::Program& program, std::string targetOs, std::string targetArch)
    : impl_(std::make_unique<Impl>()) {
    impl_->program = &program;
    impl_->state = MonoNew(targetOs.c_str(), targetArch.c_str());
}

Monomorphizer::~Monomorphizer() { MonoFree(impl_->state); }

std::vector<TypeError> Monomorphizer::run() {
    std::string input;
    tree::writeProgram(input, *impl_->program);
    *impl_->program = {};

    std::string text = impl_->call(MonoRun, input);
    tree::Reader reader(text);
    impl_->readErrors(reader);
    *impl_->program = reader.program();
    impl_->readTemplates(reader, impl_->functionTemplates);
    impl_->readTemplates(reader, impl_->methodTemplates);
    impl_->readOrigins(reader);
    return takeErrors();
}

const ast::Function* Monomorphizer::functionTemplate(const std::string& name) const {
    auto found = impl_->functionTemplates.find(name);
    return found == impl_->functionTemplates.end() ? nullptr : &found->second;
}

const ast::Function* Monomorphizer::methodTemplate(const std::string& structName, const std::string& method) const {
    auto found = impl_->methodTemplates.find(structName + "." + method);
    return found == impl_->methodTemplates.end() ? nullptr : &found->second;
}

const GenericOrigin* Monomorphizer::structOrigin(const std::string& structName) const {
    auto found = impl_->origins.find(structName);
    return found == impl_->origins.end() ? nullptr : &found->second;
}

std::optional<std::string> Monomorphizer::instantiate(const ast::Function& tmpl,
                                                      const std::vector<std::string>& typeArgs) {
    std::string arguments;
    tree::writeInt(arguments, static_cast<int64_t>(typeArgs.size()));
    for (auto& type : typeArgs) tree::writeText(arguments, type);
    return impl_->instantiate(tmpl, arguments, false, nullptr);
}

std::optional<std::string> Monomorphizer::instantiateExplicit(const ast::Function& tmpl,
                                                              std::vector<ast::Expression>& callArgs) {
    std::string arguments;
    tree::writeInt(arguments, static_cast<int64_t>(callArgs.size()));
    for (size_t i = 0; i < callArgs.size(); i++) {
        bool needed = tmpl.params[i].isComptime;
        tree::writeInt(arguments, needed ? 1 : 0);
        if (needed) tree::writeExpr(arguments, callArgs[i]);
    }
    return impl_->instantiate(tmpl, arguments, true, &callArgs);
}

std::string Monomorphizer::sourceNames(std::string text) const {
    for (;;) {
        size_t at = std::string::npos;
        const std::string* mangled = nullptr;
        const GenericOrigin* origin = nullptr;
        for (auto* known : {&impl_->origins, &impl_->functionOrigins}) {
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

std::vector<ast::StructDecl> Monomorphizer::takeStructs() { return std::exchange(impl_->newStructs, {}); }

std::vector<ast::Function> Monomorphizer::takeFunctions() { return std::exchange(impl_->newFunctions, {}); }

std::vector<TypeError> Monomorphizer::takeErrors() { return std::exchange(impl_->errors, {}); }

} // namespace agn::parser
