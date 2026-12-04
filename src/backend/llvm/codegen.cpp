// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "backend/llvm/codegen.hpp"
#include "parser/layout.hpp"

#include <llvm/Config/llvm-config.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace agn::backend::llvm_backend {

using agn::parser::FunctionSignature;
using agn::parser::Type;
using agn::parser::TypeKind;

namespace {

bool isIntKind(TypeKind k) {
    return k == TypeKind::I64 || k == TypeKind::I32 || k == TypeKind::I8 ||
           k == TypeKind::U64 || k == TypeKind::U32 || k == TypeKind::U8;
}

struct TypedValue {
    llvm::Value* value = nullptr;
    Type type;
};

struct LocalVar {
    llvm::Value* addr;
    Type type;
};

} // namespace

struct Codegen::Impl {
    agn::parser::TypeChecker& checker;
    std::string targetOs;
    llvm::LLVMContext ctx;
    std::unique_ptr<llvm::Module> mod;
    llvm::IRBuilder<> builder;

    llvm::Type* ptrTy;
    llvm::Type* i64Ty;
    llvm::Type* i32Ty;
    llvm::Type* i8Ty;
    llvm::Type* i1Ty;
    llvm::Type* voidTy;
    llvm::Type* doubleTy;

    std::unordered_map<std::string, llvm::StructType*> structTypes;
    std::unordered_map<std::string, llvm::Function*> functionTable;
    std::unordered_map<std::string, llvm::Constant*> stringLiterals;
    int closureCounter = 0;

    llvm::Function* curFn = nullptr;
    llvm::Value* curEnv = nullptr;
    Type curReturnType{TypeKind::Void};
    bool curIsMain = false;
    std::vector<std::pair<llvm::BasicBlock*, llvm::BasicBlock*>> loopStack; // {continueTarget, breakTarget}
    std::unordered_map<std::string, LocalVar> locals;
    using Owned = std::vector<std::pair<llvm::Value*, Type>>;
    std::vector<Owned> dropScopes;
    Owned temps;
    std::vector<size_t> loopDropDepths;
    std::unordered_map<std::string, llvm::Function*> dropFunctions;

    Impl(agn::parser::TypeChecker& c, const std::string& name, const std::string& os)
        : checker(c), targetOs(os), builder(ctx) {
        mod = std::make_unique<llvm::Module>(name, ctx);
        ptrTy = llvm::PointerType::get(ctx, 0);
        i64Ty = llvm::Type::getInt64Ty(ctx);
        i32Ty = llvm::Type::getInt32Ty(ctx);
        i8Ty = llvm::Type::getInt8Ty(ctx);
        i1Ty = llvm::Type::getInt1Ty(ctx);
        voidTy = llvm::Type::getVoidTy(ctx);
        doubleTy = llvm::Type::getDoubleTy(ctx);
    }

    llvm::Type* llvmType(const Type& t) {
        switch (t.kind) {
            case TypeKind::I64: case TypeKind::U64: return i64Ty;
            case TypeKind::I32: case TypeKind::U32: return i32Ty;
            case TypeKind::I8: case TypeKind::U8: return i8Ty;
            case TypeKind::F64: return doubleTy;
            case TypeKind::Bool: return i1Ty;
            case TypeKind::Void: return voidTy;
            case TypeKind::String: return ptrTy;
            case TypeKind::Ptr: return ptrTy;
            case TypeKind::Function: return ptrTy;
            case TypeKind::Box: case TypeKind::Vec: case TypeKind::Map: return ptrTy;
            case TypeKind::Struct: {
                auto it = structTypes.find(t.structName);
                return it != structTypes.end() ? static_cast<llvm::Type*>(it->second)
                                                : static_cast<llvm::Type*>(i64Ty);
            }
            case TypeKind::Array:
                return llvm::ArrayType::get(llvmType(*t.elementType), t.arraySize);
            default:
                return i64Ty;
        }
    }

    static bool isUnsignedType(const Type& t) {
        return t.kind == TypeKind::U64 || t.kind == TypeKind::U32 || t.kind == TypeKind::U8;
    }

    llvm::Value* coerceValue(const TypedValue& v, const Type& target) {
        if (target.kind == TypeKind::Struct || target.kind == TypeKind::Array ||
            target.kind == TypeKind::String || target.kind == TypeKind::Ptr ||
            target.kind == TypeKind::Function || target.kind == TypeKind::Unknown) {
            return v.value;
        }
        if (target.kind == TypeKind::Bool) {
            if (v.type.kind == TypeKind::Bool) return v.value;
            return builder.CreateICmpNE(v.value, llvm::Constant::getNullValue(v.value->getType()));
        }
        if (v.type.kind == TypeKind::Bool && isIntKind(target.kind)) {
            return builder.CreateZExt(v.value, llvmType(target));
        }
        if (target.kind == TypeKind::F64) {
            if (v.type.kind == TypeKind::F64) return v.value;
            if (v.type.kind == TypeKind::Bool) return builder.CreateUIToFP(v.value, doubleTy);
            if (isIntKind(v.type.kind)) {
                return isUnsignedType(v.type) ? builder.CreateUIToFP(v.value, doubleTy)
                                               : builder.CreateSIToFP(v.value, doubleTy);
            }
            return v.value;
        }
        if (isIntKind(target.kind) && v.type.kind == TypeKind::F64) {
            return isUnsignedType(target) ? builder.CreateFPToUI(v.value, llvmType(target))
                                           : builder.CreateFPToSI(v.value, llvmType(target));
        }
        if (isIntKind(target.kind) && isIntKind(v.type.kind)) {
            auto* from = llvmType(v.type);
            auto* to = llvmType(target);
            if (from == to) return v.value;
            if (from->getIntegerBitWidth() < to->getIntegerBitWidth()) {
                return isUnsignedType(v.type) ? builder.CreateZExt(v.value, to) : builder.CreateSExt(v.value, to);
            }
            return builder.CreateTrunc(v.value, to);
        }
        return v.value;
    }

    llvm::Value* castValue(const TypedValue& v, const Type& target) {
        bool fromAddress = v.type.kind == TypeKind::Ptr || v.type.kind == TypeKind::String;
        bool toAddress = target.kind == TypeKind::Ptr || target.kind == TypeKind::String;
        if (fromAddress && toAddress) return v.value;
        if (fromAddress) return builder.CreatePtrToInt(v.value, llvmType(target));
        if (toAddress) return builder.CreateIntToPtr(v.value, ptrTy);
        return coerceValue(v, target);
    }

    llvm::Value* toCond(const TypedValue& v) {
        if (v.type.kind == TypeKind::Bool) return v.value;
        return builder.CreateICmpNE(v.value, llvm::Constant::getNullValue(v.value->getType()));
    }

    llvm::Value* toI64(const TypedValue& v) {
        if (v.type.kind == TypeKind::Bool) return builder.CreateZExt(v.value, i64Ty);
        if (v.type.kind == TypeKind::F64) return builder.CreateFPToSI(v.value, i64Ty);
        if (!isIntKind(v.type.kind)) return v.value;
        auto* from = llvmType(v.type);
        if (from == i64Ty) return v.value;
        return isUnsignedType(v.type) ? builder.CreateZExt(v.value, i64Ty) : builder.CreateSExt(v.value, i64Ty);
    }

    void declareStructs() {
        for (auto& [name, fields] : checker.structs()) {
            (void)fields;
            structTypes[name] = llvm::StructType::create(ctx, "struct." + name);
        }
        parser::Layout layout(checker);
        for (auto& [name, fields] : checker.structs()) {
            std::vector<llvm::Type*> fieldTypes;
            if (layout.isEnum(name)) {
                Type type{TypeKind::Struct};
                type.structName = name;
                fieldTypes = {i64Ty, llvm::ArrayType::get(i64Ty, (layout.size(type) - 8) / 8)};
            } else {
                for (auto& field : fields) fieldTypes.push_back(llvmType(field.second));
            }
            structTypes[name]->setBody(fieldTypes);
        }
    }

    llvm::Value* fieldAddress(llvm::Value* base, const std::string& structName, size_t field) {
        parser::Layout layout(checker);
        if (!layout.isEnum(structName)) return builder.CreateStructGEP(structTypes.at(structName), base, unsigned(field));
        return builder.CreateConstInBoundsGEP1_64(i8Ty, base, layout.fieldOffset(structName, field));
    }

    template <typename Body>
    void forEachVariant(llvm::Value* base, const Type& type, Body body) {
        parser::Layout layout(checker);
        auto& fields = checker.structs().at(type.structName);
        auto* tag = builder.CreateLoad(i64Ty, fieldAddress(base, type.structName, 0));
        auto* doneBB = llvm::BasicBlock::Create(ctx, "variants_done", curFn);
        for (size_t variant = 0; variant < layout.variantCount(type.structName); variant++) {
            std::vector<size_t> members;
            for (size_t i = 1; i < fields.size(); i++) {
                if (layout.fieldVariant(type.structName, i) == variant) members.push_back(i);
            }
            auto* thisBB = llvm::BasicBlock::Create(ctx, "variant", curFn);
            auto* nextBB = llvm::BasicBlock::Create(ctx, "variant_next", curFn);
            builder.CreateCondBr(builder.CreateICmpEQ(tag, llvm::ConstantInt::get(i64Ty, variant)), thisBB, nextBB);
            builder.SetInsertPoint(thisBB);
            body(members);
            builder.CreateBr(doneBB);
            builder.SetInsertPoint(nextBB);
        }
        builder.CreateBr(doneBB);
        builder.SetInsertPoint(doneBB);
    }

    llvm::Constant* getStringLiteral(const std::string& s) {
        auto it = stringLiterals.find(s);
        if (it != stringLiterals.end()) return it->second;
        auto* data = llvm::ConstantDataArray::getString(ctx, s, true);
        auto* header = llvm::ConstantInt::get(i64Ty, 0);
        auto* flags = llvm::ConstantInt::get(i64Ty, 4);
        auto* block = llvm::ConstantStruct::getAnon({header, flags, data});
        auto* gv = new llvm::GlobalVariable(*mod, block->getType(), true, llvm::GlobalValue::PrivateLinkage,
                                             block, "str");
        gv->setAlignment(llvm::Align(16));
        auto* zero = llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx), 0);
        auto* second = llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx), 2);
        auto* bytes = llvm::ConstantExpr::getInBoundsGetElementPtr(block->getType(), gv,
                                                                   llvm::ArrayRef<llvm::Constant*>{zero, second});
        stringLiterals[s] = bytes;
        return bytes;
    }

    static std::string mangleName(const std::string& key) {
        std::string out = "agn_";
        for (char c : key) {
            if (c == '_') out += "_1";
            else if (c == '.') out += "_0";
            else out += c;
        }
        return out;
    }

    llvm::FunctionType* fnTypeFor(const FunctionSignature& sig, bool withHiddenFirst) {
        std::vector<llvm::Type*> params;
        if (withHiddenFirst) params.push_back(ptrTy);
        for (size_t i = 0; i < sig.params.size(); i++) {
            params.push_back(sig.passedByReference(i) ? ptrTy : llvmType(sig.params[i].second));
        }
        return llvm::FunctionType::get(llvmType(sig.returnType), params, false);
    }

    static bool isStub(const ast::Function& f) { return f.module == "stdio" || f.module == "os"; }

    void declareFunctions(ast::Program& program) {
        for (auto& f : program.functions) {
            if (isStub(f)) continue;
            std::string key = ast::functionKey(f);
            auto& sig = checker.functions().at(key);
            if (f.name == "main" && !f.receiver) {
                auto* fnType = llvm::FunctionType::get(i32Ty, {}, false);
                functionTable[key] = llvm::Function::Create(fnType, llvm::Function::ExternalLinkage, "main", mod.get());
                continue;
            }
            auto* fnType = fnTypeFor(sig, true);
            functionTable[key] =
                llvm::Function::Create(fnType, llvm::Function::InternalLinkage, mangleName(key), mod.get());
        }
    }

    void defineAllFunctionBodies(ast::Program& program) {
        for (auto& f : program.functions) {
            if (!isStub(f)) defineFunction(f);
        }
    }

    void emitExportWrappers(ast::Program& program) {
        for (auto& f : program.functions) {
            if (f.receiver || f.name == "main" || !f.isExported || !f.module.empty()) continue;
            std::string key = ast::functionKey(f);
            auto& sig = checker.functions().at(key);
            llvm::Function* inner = functionTable.at(key);

            auto* wrapperTy = fnTypeFor(sig, false);
            auto* wrapper = llvm::Function::Create(wrapperTy, llvm::Function::ExternalLinkage, f.name, mod.get());

            auto* bb = llvm::BasicBlock::Create(ctx, "entry", wrapper);
            llvm::IRBuilder<> b(bb);
            std::vector<llvm::Value*> callArgs;
            callArgs.push_back(llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptrTy)));
            for (auto& arg : wrapper->args()) callArgs.push_back(&arg);
            auto* call = b.CreateCall(inner, callArgs);
            if (sig.returnType.kind == TypeKind::Void) b.CreateRetVoid();
            else b.CreateRet(call);
        }
    }

    bool currentBlockTerminated() {
        auto* block = builder.GetInsertBlock();
        return !block->empty() && block->back().isTerminator();
    }

    llvm::FunctionCallee getRtFn(const std::string& name, llvm::FunctionType* ty) {
        return mod->getOrInsertFunction(name, ty);
    }

    llvm::Value* callRtAlloc(llvm::Value* size) {
        auto* fnTy = llvm::FunctionType::get(ptrTy, {i64Ty}, false);
        return builder.CreateCall(getRtFn("agn_rt_alloc", fnTy), {size});
    }

    bool needsDrop(const Type& type) {
        if (type.kind == TypeKind::String || type.kind == TypeKind::Function || type.kind == TypeKind::Box ||
            type.kind == TypeKind::Vec || type.kind == TypeKind::Map) {
            return true;
        }
        if (type.kind == TypeKind::Array) return needsDrop(*type.elementType);
        if (type.kind != TypeKind::Struct) return false;
        auto found = checker.structs().find(type.structName);
        if (found == checker.structs().end()) return false;
        for (auto& field : found->second) {
            if (needsDrop(field.second)) return true;
        }
        return false;
    }

    void callRuntime(const std::string& name, std::vector<llvm::Type*> paramTys, std::vector<llvm::Value*> args) {
        auto* fnTy = llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), paramTys, false);
        builder.CreateCall(getRtFn(name, fnTy), args);
    }

    llvm::Function* newDropFunction() {
        auto* fnTy = llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {ptrTy}, false);
        return llvm::Function::Create(fnTy, llvm::Function::InternalLinkage, "agn_drop", mod.get());
    }

    llvm::Function* dropFunction(const Type& type) {
        std::string key = type.toString();
        auto found = dropFunctions.find(key);
        if (found != dropFunctions.end()) return found->second;
        auto* fn = newDropFunction();
        dropFunctions[key] = fn;

        llvm::IRBuilderBase::InsertPointGuard guard(builder);
        auto* savedFn = curFn;
        curFn = fn;
        builder.SetInsertPoint(llvm::BasicBlock::Create(ctx, "entry", fn));
        llvm::Value* value = fn->getArg(0);
        if (type.kind == TypeKind::String) {
            callRuntime("agn_rt_free", {ptrTy}, {builder.CreateLoad(ptrTy, value)});
        } else if (type.kind == TypeKind::Function) {
            callRuntime("agn_rt_drop_closure", {ptrTy}, {builder.CreateLoad(ptrTy, value)});
        } else if (type.kind == TypeKind::Vec) {
            auto* vec = builder.CreateLoad(ptrTy, value);
            if (needsDrop(*type.pointee)) {
                auto* counter = entryAlloca(i64Ty, "i");
                builder.CreateStore(llvm::ConstantInt::get(i64Ty, 0), counter);
                auto* condBB = llvm::BasicBlock::Create(ctx, "cond", fn);
                auto* bodyBB = llvm::BasicBlock::Create(ctx, "body", fn);
                auto* endBB = llvm::BasicBlock::Create(ctx, "end", fn);
                builder.CreateBr(condBB);
                builder.SetInsertPoint(condBB);
                auto* index = builder.CreateLoad(i64Ty, counter);
                builder.CreateCondBr(builder.CreateICmpSLT(index, vecLength(vec)), bodyBB, endBB);
                builder.SetInsertPoint(bodyBB);
                emitDrop(vecElement(vec, index, *type.pointee), *type.pointee);
                builder.CreateStore(builder.CreateAdd(index, llvm::ConstantInt::get(i64Ty, 1)), counter);
                builder.CreateBr(condBB);
                builder.SetInsertPoint(endBB);
            }
            callRuntime("agn_rt_free", {ptrTy}, {vec});
        } else if (type.kind == TypeKind::Map) {
            auto* map = builder.CreateLoad(ptrTy, value);
            if (needsDrop(*type.pointee)) {
                auto* counter = entryAlloca(i64Ty, "i");
                builder.CreateStore(llvm::ConstantInt::get(i64Ty, 0), counter);
                auto* condBB = llvm::BasicBlock::Create(ctx, "cond", fn);
                auto* bodyBB = llvm::BasicBlock::Create(ctx, "body", fn);
                auto* liveBB = llvm::BasicBlock::Create(ctx, "live", fn);
                auto* nextBB = llvm::BasicBlock::Create(ctx, "next", fn);
                auto* endBB = llvm::BasicBlock::Create(ctx, "end", fn);
                builder.CreateBr(condBB);
                builder.SetInsertPoint(condBB);
                auto* index = builder.CreateLoad(i64Ty, counter);
                auto* used = callRtValue("agn_rt_map_used", i64Ty, {ptrTy}, {map});
                builder.CreateCondBr(builder.CreateICmpSLT(index, used), bodyBB, endBB);
                builder.SetInsertPoint(bodyBB);
                auto* slot = callRtValue("agn_rt_map_slot", ptrTy, {ptrTy, i64Ty}, {map, index});
                builder.CreateCondBr(builder.CreateIsNull(slot), nextBB, liveBB);
                builder.SetInsertPoint(liveBB);
                emitDrop(slot, *type.pointee);
                builder.CreateBr(nextBB);
                builder.SetInsertPoint(nextBB);
                builder.CreateStore(builder.CreateAdd(index, llvm::ConstantInt::get(i64Ty, 1)), counter);
                builder.CreateBr(condBB);
                builder.SetInsertPoint(endBB);
            }
            callRuntime("agn_rt_map_free", {ptrTy, i64Ty}, {map, keyKind(*type.keyType)});
        } else if (type.kind == TypeKind::Box) {
            auto* box = builder.CreateLoad(ptrTy, value);
            auto* fullBB = llvm::BasicBlock::Create(ctx, "full", fn);
            auto* doneBB = llvm::BasicBlock::Create(ctx, "done", fn);
            builder.CreateCondBr(builder.CreateIsNull(box), doneBB, fullBB);
            builder.SetInsertPoint(fullBB);
            emitDrop(box, *type.pointee);
            callRuntime("agn_rt_free", {ptrTy}, {box});
            builder.CreateBr(doneBB);
            builder.SetInsertPoint(doneBB);
        } else if (type.kind == TypeKind::Struct && parser::Layout(checker).isEnum(type.structName)) {
            auto& fields = checker.structs().at(type.structName);
            forEachVariant(value, type, [&](const std::vector<size_t>& members) {
                for (size_t i : members) emitDrop(fieldAddress(value, type.structName, i), fields[i].second);
            });
        } else if (type.kind == TypeKind::Struct) {
            auto& fields = checker.structs().at(type.structName);
            for (size_t i = 0; i < fields.size(); i++) {
                if (!needsDrop(fields[i].second)) continue;
                emitDrop(fieldAddress(value, type.structName, i), fields[i].second);
            }
        } else {
            auto* counter = entryAlloca(i64Ty, "i");
            builder.CreateStore(llvm::ConstantInt::get(i64Ty, 0), counter);
            auto* condBB = llvm::BasicBlock::Create(ctx, "cond", fn);
            auto* bodyBB = llvm::BasicBlock::Create(ctx, "body", fn);
            auto* endBB = llvm::BasicBlock::Create(ctx, "end", fn);
            builder.CreateBr(condBB);
            builder.SetInsertPoint(condBB);
            auto* index = builder.CreateLoad(i64Ty, counter);
            builder.CreateCondBr(builder.CreateICmpSLT(index, llvm::ConstantInt::get(i64Ty, type.arraySize)), bodyBB,
                                 endBB);
            builder.SetInsertPoint(bodyBB);
            auto* element = builder.CreateGEP(llvmType(*type.elementType), value, {index});
            emitDrop(element, *type.elementType);
            builder.CreateStore(builder.CreateAdd(index, llvm::ConstantInt::get(i64Ty, 1)), counter);
            builder.CreateBr(condBB);
            builder.SetInsertPoint(endBB);
        }
        builder.CreateRetVoid();
        curFn = savedFn;
        return fn;
    }

    llvm::Function* closureDropFunction(const std::vector<Type>& captured) {
        auto* fn = newDropFunction();
        llvm::IRBuilderBase::InsertPointGuard guard(builder);
        auto* savedFn = curFn;
        curFn = fn;
        builder.SetInsertPoint(llvm::BasicBlock::Create(ctx, "entry", fn));
        for (size_t i = 0; i < captured.size(); i++) {
            auto* slot = builder.CreateGEP(ptrTy, fn->getArg(0), {llvm::ConstantInt::get(i64Ty, i + 2)});
            auto* box = builder.CreateLoad(ptrTy, slot);
            emitDrop(box, captured[i]);
            callRuntime("agn_rt_free", {ptrTy}, {box});
        }
        builder.CreateRetVoid();
        curFn = savedFn;
        return fn;
    }

    void emitDrop(llvm::Value* address, const Type& type) {
        if (!needsDrop(type)) return;
        auto* fn = dropFunction(type);
        builder.CreateCall(fn, {address});
    }

    bool containsString(const Type& type) {
        if (type.kind == TypeKind::String) return true;
        if (type.kind == TypeKind::Array) return containsString(*type.elementType);
        if (type.kind != TypeKind::Struct) return false;
        auto found = checker.structs().find(type.structName);
        if (found == checker.structs().end()) return false;
        for (auto& field : found->second) {
            if (containsString(field.second)) return true;
        }
        return false;
    }

    void initStrings(llvm::Value* address, const Type& type) {
        if (!containsString(type)) return;
        if (type.kind == TypeKind::String) {
            builder.CreateStore(getStringLiteral(""), address);
        } else if (type.kind == TypeKind::Struct) {
            parser::Layout layout(checker);
            bool isEnum = layout.isEnum(type.structName);
            auto& fields = checker.structs().at(type.structName);
            for (size_t i = isEnum ? 1 : 0; i < fields.size(); i++) {
                if (isEnum && layout.fieldVariant(type.structName, i) != 0) continue;
                initStrings(fieldAddress(address, type.structName, i), fields[i].second);
            }
        } else {
            auto* counter = entryAlloca(i64Ty, "i");
            builder.CreateStore(llvm::ConstantInt::get(i64Ty, 0), counter);
            auto* condBB = llvm::BasicBlock::Create(ctx, "initcond", curFn);
            auto* bodyBB = llvm::BasicBlock::Create(ctx, "initbody", curFn);
            auto* endBB = llvm::BasicBlock::Create(ctx, "initend", curFn);
            builder.CreateBr(condBB);
            builder.SetInsertPoint(condBB);
            auto* index = builder.CreateLoad(i64Ty, counter);
            builder.CreateCondBr(builder.CreateICmpSLT(index, llvm::ConstantInt::get(i64Ty, type.arraySize)), bodyBB,
                                 endBB);
            builder.SetInsertPoint(bodyBB);
            initStrings(builder.CreateGEP(llvmType(*type.elementType), address, {index}), *type.elementType);
            builder.CreateStore(builder.CreateAdd(index, llvm::ConstantInt::get(i64Ty, 1)), counter);
            builder.CreateBr(condBB);
            builder.SetInsertPoint(endBB);
        }
    }

    void defaultValue(llvm::Value* address, const Type& type) {
        zeroMemory(address, type);
        initStrings(address, type);
    }

    llvm::Value* checkedIndex(const TypedValue& index, size_t length) {
        auto* checkTy = llvm::FunctionType::get(i64Ty, {i64Ty, i64Ty}, false);
        return builder.CreateCall(getRtFn("agn_rt_check_index", checkTy),
                                  {toI64(index), llvm::ConstantInt::get(i64Ty, length)});
    }

    void checkDivision(llvm::Value* dividend, llvm::Value* divisor, bool isUnsigned) {
        auto* type = llvm::cast<llvm::IntegerType>(divisor->getType());
        auto* zero = builder.CreateICmpEQ(divisor, llvm::ConstantInt::get(type, 0));
        llvm::Value* overflows = llvm::ConstantInt::getFalse(ctx);
        if (!isUnsigned) {
            auto* minimum = llvm::ConstantInt::get(ctx, llvm::APInt::getSignedMinValue(type->getBitWidth()));
            overflows = builder.CreateAnd(builder.CreateICmpEQ(dividend, minimum),
                                          builder.CreateICmpEQ(divisor, llvm::ConstantInt::getSigned(type, -1)));
        }
        callRuntime("agn_rt_check_division", {i64Ty, i64Ty},
                    {builder.CreateZExt(zero, i64Ty), builder.CreateZExt(overflows, i64Ty)});
    }

    void zeroMemory(llvm::Value* address, const Type& type) {
        callRuntime("agn_rt_memzero", {ptrTy, i64Ty}, {address, llvm::ConstantInt::get(i64Ty, typeSize(type))});
    }

    void ownSlot(llvm::Value* address, const Type& type) {
        if (needsDrop(type)) dropScopes.back().emplace_back(address, type);
    }

    void dropScopesFrom(size_t depth) {
        for (size_t i = dropScopes.size(); i-- > depth;) {
            for (auto entry = dropScopes[i].rbegin(); entry != dropScopes[i].rend(); ++entry) {
                emitDrop(entry->first, entry->second);
            }
        }
    }

    void flushTemps() {
        if (!currentBlockTerminated()) {
            for (auto temp = temps.rbegin(); temp != temps.rend(); ++temp) {
                emitDrop(temp->first, temp->second);
                zeroMemory(temp->first, temp->second);
            }
        }
        temps.clear();
    }

    llvm::Value* callRtValue(const std::string& name, llvm::Type* result, std::vector<llvm::Type*> paramTys,
                             std::vector<llvm::Value*> args) {
        auto* fnTy = llvm::FunctionType::get(result, paramTys, false);
        return builder.CreateCall(getRtFn(name, fnTy), args);
    }

    llvm::Value* vecLength(llvm::Value* vec) { return callRtValue("agn_rt_vec_length", i64Ty, {ptrTy}, {vec}); }

    llvm::Value* elementSize(const Type& type) { return llvm::ConstantInt::get(i64Ty, typeSize(type)); }

    llvm::Value* vecElement(llvm::Value* vec, llvm::Value* index, const Type& element) {
        return callRtValue("agn_rt_vec_at", ptrTy, {ptrTy, i64Ty, i64Ty}, {vec, index, elementSize(element)});
    }

    TypedValue genVecOp(ast::VecOpExpr& expr) {
        TypedValue nothing{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        if (expr.op == ast::VecOp::Length) {
            return TypedValue{vecLength(genExpr(*expr.vec).value), Type{TypeKind::I64}};
        }
        if (expr.op == ast::VecOp::Clone) {
            auto source = genExpr(*expr.vec);
            auto* copy = callRtValue("agn_rt_vec_clone", ptrTy, {ptrTy, i64Ty},
                                     {source.value, elementSize(*source.type.pointee)});
            return TypedValue{copy, source.type};
        }
        std::optional<TypedValue> argument;
        if (expr.argument) argument = genExpr(*expr.argument);
        auto place = genAddress(*expr.vec);
        Type vecType = *place.type.pointee;
        Type element = *vecType.pointee;
        if (expr.op == ast::VecOp::Push) {
            auto* value = coerceValue(*argument, element);
            auto* slot = callRtValue("agn_rt_vec_push", ptrTy, {ptrTy, i64Ty}, {place.value, elementSize(element)});
            builder.CreateStore(value, slot);
            return nothing;
        }
        if (expr.op == ast::VecOp::Clear) {
            emitDrop(place.value, vecType);
            builder.CreateStore(llvm::Constant::getNullValue(ptrTy), place.value);
            return nothing;
        }
        auto* vec = builder.CreateLoad(ptrTy, place.value);
        if (expr.op == ast::VecOp::Pop) {
            auto* slot = callRtValue("agn_rt_vec_pop", ptrTy, {ptrTy, i64Ty}, {vec, elementSize(element)});
            return TypedValue{builder.CreateLoad(llvmType(element), slot), element};
        }
        auto* removed = entryAlloca(llvmType(element), "removed");
        callRuntime("agn_rt_vec_remove", {ptrTy, i64Ty, ptrTy, i64Ty},
                    {vec, toI64(*argument), removed, elementSize(element)});
        return TypedValue{builder.CreateLoad(llvmType(element), removed), element};
    }

    llvm::Value* keyKind(const Type& key) {
        return llvm::ConstantInt::get(i64Ty, key.kind == TypeKind::String ? 0 : typeSize(key));
    }

    llvm::Value* mapKey(ast::Expression& expr, const Type& type) {
        auto* value = coerceValue(genExpr(expr), type);
        auto* slot = entryAlloca(llvmType(type), "key");
        builder.CreateStore(value, slot);
        return slot;
    }

    llvm::Value* mapElement(llvm::Value* place, ast::Expression& key, const Type& map) {
        auto* slot = mapKey(key, *map.keyType);
        auto* loaded = builder.CreateLoad(ptrTy, place);
        return callRtValue("agn_rt_map_at", ptrTy, {ptrTy, ptrTy, i64Ty}, {loaded, slot, keyKind(*map.keyType)});
    }

    TypedValue genMapOp(ast::MapOpExpr& expr) {
        TypedValue nothing{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        if (expr.op == ast::MapOp::Length || expr.op == ast::MapOp::Clone || expr.op == ast::MapOp::Keys) {
            auto source = genExpr(*expr.map);
            if (expr.op == ast::MapOp::Length) {
                auto* length = callRtValue("agn_rt_map_length", i64Ty, {ptrTy}, {source.value});
                return TypedValue{length, Type{TypeKind::I64}};
            }
            Type result = source.type;
            const char* function = "agn_rt_map_clone";
            if (expr.op == ast::MapOp::Keys) {
                result = Type{TypeKind::Vec};
                result.pointee = source.type.keyType;
                function = "agn_rt_map_keys";
            }
            auto* made = callRtValue(function, ptrTy, {ptrTy, i64Ty}, {source.value, keyKind(*source.type.keyType)});
            return TypedValue{made, result};
        }
        if (expr.op == ast::MapOp::Has) {
            auto source = genExpr(*expr.map);
            auto* slot = mapKey(*expr.key, *source.type.keyType);
            auto* found = callRtValue("agn_rt_map_has", i64Ty, {ptrTy, ptrTy, i64Ty},
                                      {source.value, slot, keyKind(*source.type.keyType)});
            return TypedValue{builder.CreateICmpNE(found, llvm::ConstantInt::get(i64Ty, 0)), Type{TypeKind::Bool}};
        }
        std::optional<TypedValue> value;
        if (expr.value) value = genExpr(*expr.value);
        auto place = genAddress(*expr.map);
        Type mapType = *place.type.pointee;
        Type element = *mapType.pointee;
        if (expr.op == ast::MapOp::Clear) {
            emitDrop(place.value, mapType);
            builder.CreateStore(llvm::Constant::getNullValue(ptrTy), place.value);
            return nothing;
        }
        if (expr.op == ast::MapOp::Set) {
            auto* stored = coerceValue(*value, element);
            auto* key = mapKey(*expr.key, *mapType.keyType);
            auto* slot = callRtValue("agn_rt_map_insert", ptrTy, {ptrTy, ptrTy, i64Ty, i64Ty},
                                     {place.value, key, keyKind(*mapType.keyType), elementSize(element)});
            emitDrop(slot, element);
            builder.CreateStore(stored, slot);
            return nothing;
        }
        auto* key = mapKey(*expr.key, *mapType.keyType);
        auto* map = builder.CreateLoad(ptrTy, place.value);
        auto* removed = entryAlloca(llvmType(element), "removed");
        callRuntime("agn_rt_map_remove", {ptrTy, ptrTy, i64Ty, ptrTy},
                    {map, key, keyKind(*mapType.keyType), removed});
        return TypedValue{builder.CreateLoad(llvmType(element), removed), element};
    }

    TypedValue genBox(ast::BoxExpr& expr) {
        auto value = genExpr(*expr.value);
        auto* memory = callRtAlloc(llvm::ConstantInt::get(i64Ty, typeSize(value.type)));
        builder.CreateStore(value.value, memory);
        Type box{TypeKind::Box};
        box.pointee = std::make_shared<Type>(value.type);
        return TypedValue{memory, box};
    }

    TypedValue boxedAddress(ast::UnboxExpr& expr) {
        auto box = genExpr(*expr.box);
        callRuntime("agn_rt_check_box", {ptrTy}, {box.value});
        return pointerTo(box.value, *box.type.pointee);
    }

    TypedValue genUnbox(ast::UnboxExpr& expr) {
        if (expr.testEmpty) return TypedValue{builder.CreateIsNull(genExpr(*expr.box).value), Type{TypeKind::Bool}};
        auto address = boxedAddress(expr);
        Type type = *address.type.pointee;
        return TypedValue{builder.CreateLoad(llvmType(type), address.value), type};
    }

    TypedValue genLogical(ast::BinaryExpr& expr) {
        bool isAnd = expr.op == ast::BinaryOp::And;
        llvm::Value* left = toCond(genExpr(*expr.left));
        auto* leftEnd = builder.GetInsertBlock();
        auto* rightBB = llvm::BasicBlock::Create(ctx, isAnd ? "and_rhs" : "or_rhs", curFn);
        auto* doneBB = llvm::BasicBlock::Create(ctx, isAnd ? "and_done" : "or_done", curFn);
        if (isAnd) builder.CreateCondBr(left, rightBB, doneBB);
        else builder.CreateCondBr(left, doneBB, rightBB);
        builder.SetInsertPoint(rightBB);
        llvm::Value* right = toCond(genExpr(*expr.right));
        auto* rightEnd = builder.GetInsertBlock();
        builder.CreateBr(doneBB);
        builder.SetInsertPoint(doneBB);
        auto* result = builder.CreatePHI(i1Ty, 2);
        result->addIncoming(llvm::ConstantInt::get(i1Ty, isAnd ? 0 : 1), leftEnd);
        result->addIncoming(right, rightEnd);
        return TypedValue{result, Type{TypeKind::Bool}};
    }

    TypedValue genTemp(ast::TempExpr& expr) {
        auto value = genExpr(*expr.operand);
        if (!needsDrop(value.type)) return value;
        auto* slot = entryAlloca(llvmType(value.type), "temp");
        {
            llvm::IRBuilderBase::InsertPointGuard guard(builder);
            builder.SetInsertPoint(slot->getParent(), std::next(slot->getIterator()));
            zeroMemory(slot, value.type);
        }
        builder.CreateStore(value.value, slot);
        temps.emplace_back(slot, value.type);
        return value;
    }

    TypedValue genMove(ast::MoveExpr& expr) {
        auto address = genAddress(*expr.operand);
        Type type = *address.type.pointee;
        auto* value = builder.CreateLoad(llvmType(type), address.value);
        zeroMemory(address.value, type);
        return TypedValue{value, type};
    }

    void emitDefaultReturn() {
        dropScopesFrom(0);
        if (curIsMain) builder.CreateRet(llvm::ConstantInt::get(i32Ty, 0));
        else if (curReturnType.kind == TypeKind::Void) builder.CreateRetVoid();
        else builder.CreateRet(llvm::Constant::getNullValue(llvmType(curReturnType)));
    }

    unsigned long typeSize(const Type& t) { return parser::Layout(checker).size(t); }

    llvm::AllocaInst* entryAlloca(llvm::Type* type, const std::string& name) {
        auto& entry = curFn->getEntryBlock();
        llvm::IRBuilder<> entryBuilder(&entry, entry.begin());
        return entryBuilder.CreateAlloca(type, nullptr, name);
    }

    void defineExtern(ast::Function& f) {
        std::string key = ast::functionKey(f);
        auto& sig = checker.functions().at(key);
        llvm::Function* wrapper = functionTable.at(key);
        auto* external = llvm::Function::Create(fnTypeFor(sig, false), llvm::Function::ExternalLinkage,
                                                ast::nativeSymbol(f), mod.get());
        auto extension = [](const Type& type) -> std::optional<llvm::Attribute::AttrKind> {
            if (type.kind == TypeKind::I8) return llvm::Attribute::SExt;
            if (type.kind == TypeKind::U8 || type.kind == TypeKind::Bool) return llvm::Attribute::ZExt;
            return std::nullopt;
        };
        llvm::IRBuilder<> b(llvm::BasicBlock::Create(ctx, "entry", wrapper));
        std::vector<llvm::Value*> args;
        for (auto& arg : wrapper->args()) {
            if (arg.getArgNo() > 0) args.push_back(&arg);
        }
        auto* call = b.CreateCall(external, args);
        for (unsigned i = 0; i < sig.params.size(); i++) {
            if (auto kind = extension(sig.params[i].second)) {
                external->addParamAttr(i, *kind);
                call->addParamAttr(i, *kind);
            }
        }
        if (auto kind = extension(sig.returnType)) {
            external->addRetAttr(*kind);
            call->addRetAttr(*kind);
        }
        if (sig.returnType.kind == TypeKind::Void) b.CreateRetVoid();
        else b.CreateRet(call);
    }

    void defineFunction(ast::Function& f) {
        if (f.isExtern) {
            defineExtern(f);
            return;
        }
        std::string key = ast::functionKey(f);
        llvm::Function* fn = functionTable.at(key);
        bool isMain = (f.name == "main" && !f.receiver);
        auto& sig = checker.functions().at(key);

        auto* savedFn = curFn;
        auto* savedEnv = curEnv;
        Type savedRet = curReturnType;
        bool savedIsMain = curIsMain;
        auto savedDrops = std::move(dropScopes);
        auto savedTemps = std::move(temps);
        auto savedLoopDrops = std::move(loopDropDepths);
        dropScopes.assign(1, {});
        temps.clear();
        loopDropDepths.clear();
        auto savedLocals = std::move(locals);
        auto savedInsertBB = builder.GetInsertBlock();
        auto savedInsertPt = builder.GetInsertPoint();

        locals.clear();
        curFn = fn;
        curReturnType = sig.returnType;
        curIsMain = isMain;

        auto* entry = llvm::BasicBlock::Create(ctx, "entry", fn);
        builder.SetInsertPoint(entry);

        auto argIt = fn->arg_begin();
        if (isMain) {
            curEnv = nullptr;
        } else if (f.receiver) {
            llvm::Argument* recvArg = &*argIt++;
            recvArg->setName(f.receiver->name);
            locals[f.receiver->name] = LocalVar{recvArg, sig.receiver->second};
            curEnv = nullptr;
        } else {
            llvm::Argument* envArg = &*argIt++;
            envArg->setName("env");
            curEnv = envArg;
        }

        if (f.receiver && f.receiver->mode == ast::ParamMode::Own) {
            auto& receiver = locals.at(f.receiver->name);
            auto* copy = entryAlloca(llvmType(receiver.type), f.receiver->name);
            builder.CreateStore(builder.CreateLoad(llvmType(receiver.type), receiver.addr), copy);
            if (needsDrop(receiver.type)) zeroMemory(receiver.addr, receiver.type);
            ownSlot(copy, receiver.type);
            receiver.addr = copy;
        }

        for (size_t i = 0; i < f.params.size(); i++) {
            auto& p = f.params[i];
            llvm::Argument* argVal = &*argIt++;
            argVal->setName(p.name);
            Type pType = checker.resolveTypeString(p.type);
            if (sig.passedByReference(i)) {
                locals[p.name] = LocalVar{argVal, pType};
                continue;
            }
            auto* slot = entryAlloca(llvmType(pType), p.name);
            builder.CreateStore(argVal, slot);
            locals[p.name] = LocalVar{slot, pType};
            if (p.mode == ast::ParamMode::Own) ownSlot(slot, pType);
        }

        for (auto& stmt : f.body) genStatement(stmt);
        if (!currentBlockTerminated()) emitDefaultReturn();

        curFn = savedFn;
        curEnv = savedEnv;
        curReturnType = savedRet;
        curIsMain = savedIsMain;
        dropScopes = std::move(savedDrops);
        temps = std::move(savedTemps);
        loopDropDepths = std::move(savedLoopDrops);
        locals = std::move(savedLocals);
        if (savedInsertBB) builder.SetInsertPoint(savedInsertBB, savedInsertPt);
    }

    TypedValue genFunctionLiteral(ast::FunctionLiteralExpr& lit) {
        struct CapInfo { std::string name; Type type; llvm::Value* addr; };
        std::vector<CapInfo> caps;
        for (auto& name : lit.capturedVars) {
            auto& lv = locals.at(name);
            caps.push_back(CapInfo{name, lv.type, lv.addr});
        }

        if (lit.byValue) {
            for (auto& cap : caps) {
                auto* size = llvm::ConstantInt::get(i64Ty, typeSize(cap.type));
                auto* box = callRtAlloc(size);
                callRuntime("agn_rt_memcpy", {ptrTy, ptrTy, i64Ty}, {box, cap.addr, size});
                if (needsDrop(cap.type)) zeroMemory(cap.addr, cap.type);
                cap.addr = box;
            }
        }

        std::vector<Type> paramTypes;
        for (auto& p : lit.params) paramTypes.push_back(checker.resolveTypeString(p.type));
        Type retType = checker.resolveTypeString(lit.returnType);

        std::string llvmFnName = "agn_closure_" + std::to_string(closureCounter++);
        std::vector<llvm::Type*> llvmParams;
        llvmParams.push_back(ptrTy);
        for (auto& pt : paramTypes) llvmParams.push_back(llvmType(pt));
        auto* fnType = llvm::FunctionType::get(llvmType(retType), llvmParams, false);
        auto* fn = llvm::Function::Create(fnType, llvm::Function::InternalLinkage, llvmFnName, mod.get());

        auto* savedFn = curFn;
        auto* savedEnv = curEnv;
        Type savedRet = curReturnType;
        bool savedIsMain = curIsMain;
        auto savedDrops = std::move(dropScopes);
        auto savedTemps = std::move(temps);
        auto savedLoopDrops = std::move(loopDropDepths);
        dropScopes.assign(1, {});
        temps.clear();
        loopDropDepths.clear();
        auto savedLocals = std::move(locals);
        auto savedInsertBB = builder.GetInsertBlock();
        auto savedInsertPt = builder.GetInsertPoint();

        locals.clear();
        curFn = fn;
        curReturnType = retType;
        curIsMain = false;

        auto* entry = llvm::BasicBlock::Create(ctx, "entry", fn);
        builder.SetInsertPoint(entry);

        auto argIt = fn->arg_begin();
        llvm::Argument* envArg = &*argIt++;
        envArg->setName("env");
        curEnv = envArg;

        for (size_t i = 0; i < caps.size(); i++) {
            auto* slotPtr = builder.CreateGEP(ptrTy, envArg, {llvm::ConstantInt::get(i64Ty, int64_t(i + 2))});
            auto* addr = builder.CreateLoad(ptrTy, slotPtr);
            locals[caps[i].name] = LocalVar{addr, caps[i].type};
        }
        for (size_t i = 0; i < lit.params.size(); i++) {
            llvm::Argument* argVal = &*argIt++;
            argVal->setName(lit.params[i].name);
            auto* slot = entryAlloca(llvmType(paramTypes[i]), lit.params[i].name);
            builder.CreateStore(argVal, slot);
            locals[lit.params[i].name] = LocalVar{slot, paramTypes[i]};
        }

        for (auto& stmt : lit.body) genStatement(stmt);
        if (!currentBlockTerminated()) emitDefaultReturn();

        curFn = savedFn;
        curEnv = savedEnv;
        curReturnType = savedRet;
        curIsMain = savedIsMain;
        dropScopes = std::move(savedDrops);
        temps = std::move(savedTemps);
        loopDropDepths = std::move(savedLoopDrops);
        locals = std::move(savedLocals);
        if (savedInsertBB) builder.SetInsertPoint(savedInsertBB, savedInsertPt);

        unsigned long totalSlots = 2 + caps.size();
        llvm::Value* obj = callRtAlloc(llvm::ConstantInt::get(i64Ty, totalSlots * 8));
        builder.CreateStore(fn, obj);
        llvm::Value* dropper = llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptrTy));
        if (lit.byValue) {
            std::vector<Type> captured;
            for (auto& cap : caps) captured.push_back(cap.type);
            dropper = closureDropFunction(captured);
        }
        builder.CreateStore(dropper, builder.CreateGEP(ptrTy, obj, {llvm::ConstantInt::get(i64Ty, 1)}));
        for (size_t i = 0; i < caps.size(); i++) {
            auto* slotPtr = builder.CreateGEP(ptrTy, obj, {llvm::ConstantInt::get(i64Ty, int64_t(i + 2))});
            builder.CreateStore(caps[i].addr, slotPtr);
        }

        Type fnValType;
        fnValType.kind = TypeKind::Function;
        fnValType.paramTypes = paramTypes;
        fnValType.returnType = std::make_shared<Type>(retType);
        return TypedValue{obj, fnValType};
    }

    TypedValue wrapNamedFunctionAsValue(const std::string& name, const FunctionSignature& sig) {
        llvm::Function* fn = functionTable.at(name);
        llvm::Value* obj = callRtAlloc(llvm::ConstantInt::get(i64Ty, 16));
        builder.CreateStore(llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptrTy)),
                            builder.CreateGEP(ptrTy, obj, {llvm::ConstantInt::get(i64Ty, 1)}));
        builder.CreateStore(fn, obj);
        Type t;
        t.kind = TypeKind::Function;
        for (auto& p : sig.params) t.paramTypes.push_back(p.second);
        t.returnType = std::make_shared<Type>(sig.returnType);
        return TypedValue{obj, t};
    }

    TypedValue genStdioCall(const std::string& member, std::vector<ast::Expression>& args) {
        auto rt = [&](const std::string& name, llvm::Type* retTy, std::vector<llvm::Type*> paramTys,
                      std::vector<llvm::Value*> callArgs) {
            auto* fnTy = llvm::FunctionType::get(retTy, paramTys, false);
            return builder.CreateCall(getRtFn(name, fnTy), callArgs);
        };

        if (member == "Print" || member == "Println") {
            auto val = genExpr(args[0]);
            if (val.type.kind == TypeKind::String) {
                rt(member == "Println" ? "agn_rt_println_str" : "agn_rt_print_str", voidTy, {ptrTy}, {val.value});
            } else if (val.type.isFloat()) {
                rt(member == "Println" ? "agn_rt_println_float" : "agn_rt_print_float", voidTy, {doubleTy},
                   {coerceValue(val, Type{TypeKind::F64})});
            } else {
                rt(member == "Println" ? "agn_rt_println_int" : "agn_rt_print_int", voidTy, {i64Ty}, {toI64(val)});
            }
            return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        }
        if (member == "PrintStr") {
            rt("agn_rt_print_str", voidTy, {ptrTy}, {genExpr(args[0]).value});
            return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        }
        if (member == "PrintlnStr") {
            rt("agn_rt_println_str", voidTy, {ptrTy}, {genExpr(args[0]).value});
            return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        }
        if (member == "PrintFloat" || member == "PrintlnFloat") {
            rt(member == "PrintlnFloat" ? "agn_rt_println_float" : "agn_rt_print_float", voidTy, {doubleTy},
               {genExpr(args[0]).value});
            return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        }
        if (member == "PrintBool" || member == "PrintlnBool") {
            rt(member == "PrintlnBool" ? "agn_rt_println_bool" : "agn_rt_print_bool", voidTy, {i64Ty},
               {toI64(genExpr(args[0]))});
            return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        }
        if (member == "PrintChar") {
            rt("agn_rt_print_char", voidTy, {i64Ty}, {toI64(genExpr(args[0]))});
            return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        }
        if (member == "ReadInt") {
            auto* call = rt("agn_rt_read_int", i64Ty, {}, {});
            return TypedValue{call, Type{TypeKind::I64}};
        }
        if (member == "ReadChar") {
            auto* call = rt("agn_rt_read_char", i64Ty, {}, {});
            return TypedValue{call, Type{TypeKind::I64}};
        }
        if (member == "ReadLine") {
            auto* buffer = genExpr(args[0]).value;
            auto* call = rt("agn_rt_read_line", i64Ty, {ptrTy, i64Ty},
                             {builder.CreateExtractValue(buffer, {0}), builder.CreateExtractValue(buffer, {1})});
            return TypedValue{call, Type{TypeKind::I64}};
        }
        if (member == "Flush") {
            rt("agn_rt_flush", voidTy, {}, {});
            return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        }
        return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Unknown}};
    }

    TypedValue wrapOptionInt(llvm::Value* rawValue, const std::string& qualifiedFnName) {
        Type retType = checker.functions().at(qualifiedFnName).returnType;
        auto* structTy = structTypes.at(retType.structName);
        auto* someFlag = builder.CreateICmpSGE(rawValue, llvm::ConstantInt::get(i64Ty, 0));
        llvm::Value* agg = llvm::UndefValue::get(structTy);
        agg = builder.CreateInsertValue(agg, someFlag, 0);
        agg = builder.CreateInsertValue(agg, rawValue, 1);
        return TypedValue{agg, retType};
    }

    TypedValue genStringCall(const std::string& member, std::vector<ast::Expression>& args) {
        auto rt = [&](const std::string& name, llvm::Type* retTy, std::vector<llvm::Type*> paramTys,
                      std::vector<llvm::Value*> callArgs) {
            auto* fnTy = llvm::FunctionType::get(retTy, paramTys, false);
            return builder.CreateCall(getRtFn(name, fnTy), callArgs);
        };

        if (member == "len") {
            auto* call = rt("agn_rt_strlen", i64Ty, {ptrTy}, {genExpr(args[0]).value});
            return TypedValue{call, Type{TypeKind::I64}};
        }
        if (member == "compare") {
            auto* call = rt("agn_rt_strcmp", i64Ty, {ptrTy, ptrTy},
                             {genExpr(args[0]).value, genExpr(args[1]).value});
            return TypedValue{call, Type{TypeKind::I64}};
        }
        if (member == "concat") {
            auto* s1 = genExpr(args[0]).value;
            auto* s2 = genExpr(args[1]).value;
            return genConcat(s1, s2);
        }
        if (member == "indexOf") {
            auto* call = rt("agn_rt_index_of", i64Ty, {ptrTy, ptrTy},
                             {genExpr(args[0]).value, genExpr(args[1]).value});
            return wrapOptionInt(call, "string.indexOf");
        }
        if (member == "contains") {
            auto* call = rt("agn_rt_contains", i64Ty, {ptrTy, ptrTy},
                             {genExpr(args[0]).value, genExpr(args[1]).value});
            return TypedValue{coerceValue({call, Type{TypeKind::I64}}, Type{TypeKind::Bool}), Type{TypeKind::Bool}};
        }
        if (member == "startsWith") {
            auto* call = rt("agn_rt_starts_with", i64Ty, {ptrTy, ptrTy},
                             {genExpr(args[0]).value, genExpr(args[1]).value});
            return TypedValue{coerceValue({call, Type{TypeKind::I64}}, Type{TypeKind::Bool}), Type{TypeKind::Bool}};
        }
        if (member == "endsWith") {
            auto* call = rt("agn_rt_ends_with", i64Ty, {ptrTy, ptrTy},
                             {genExpr(args[0]).value, genExpr(args[1]).value});
            return TypedValue{coerceValue({call, Type{TypeKind::I64}}, Type{TypeKind::Bool}), Type{TypeKind::Bool}};
        }
        if (member == "charAt") {
            auto* call = rt("agn_rt_char_at", i64Ty, {ptrTy, i64Ty},
                             {genExpr(args[0]).value, toI64(genExpr(args[1]))});
            return wrapOptionInt(call, "string.charAt");
        }
        if (member == "substr") {
            auto* call = rt("agn_rt_substr", ptrTy, {ptrTy, i64Ty, i64Ty},
                             {genExpr(args[0]).value, toI64(genExpr(args[1])), toI64(genExpr(args[2]))});
            return TypedValue{call, Type{TypeKind::String}};
        }
        if (member == "toUpper") {
            auto* call = rt("agn_rt_to_upper", ptrTy, {ptrTy}, {genExpr(args[0]).value});
            return TypedValue{call, Type{TypeKind::String}};
        }
        if (member == "toLower") {
            auto* call = rt("agn_rt_to_lower", ptrTy, {ptrTy}, {genExpr(args[0]).value});
            return TypedValue{call, Type{TypeKind::String}};
        }
        return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Unknown}};
    }

    TypedValue genOsCall(const std::string& member, std::vector<ast::Expression>& args) {
        auto rt = [&](const std::string& name, llvm::Type* retTy, std::vector<llvm::Type*> paramTys,
                      std::vector<llvm::Value*> callArgs) {
            auto* fnTy = llvm::FunctionType::get(retTy, paramTys, false);
            return builder.CreateCall(getRtFn(name, fnTy), callArgs);
        };

        if (member == "ArgCount") {
            auto* call = rt("agn_rt_argc", i64Ty, {}, {});
            return TypedValue{call, Type{TypeKind::I64}};
        }
        if (member == "Arg") {
            auto* call = rt("agn_rt_argv", ptrTy, {i64Ty}, {toI64(genExpr(args[0]))});
            return TypedValue{call, Type{TypeKind::String}};
        }
        if (member == "OpenRead") {
            auto* call = rt("agn_rt_open_read", i64Ty, {ptrTy}, {genExpr(args[0]).value});
            return wrapOptionInt(call, "os.OpenRead");
        }
        if (member == "OpenCreate") {
            auto* call = rt("agn_rt_open_create", i64Ty, {ptrTy}, {genExpr(args[0]).value});
            return wrapOptionInt(call, "os.OpenCreate");
        }
        if (member == "Close") {
            auto* call = rt("agn_rt_close", i64Ty, {i64Ty}, {toI64(genExpr(args[0]))});
            return TypedValue{call, Type{TypeKind::I64}};
        }
        if (member == "ReadFd") {
            auto* fd = toI64(genExpr(args[0]));
            auto* buffer = genExpr(args[1]).value;
            auto* call = rt("agn_rt_read_fd", i64Ty, {i64Ty, ptrTy, i64Ty},
                             {fd, builder.CreateExtractValue(buffer, {0}), builder.CreateExtractValue(buffer, {1})});
            return wrapOptionInt(call, "os.ReadFd");
        }
        if (member == "WriteFd") {
            auto* data = genExpr(args[1]).value;
            auto* len = rt("agn_rt_strlen", i64Ty, {ptrTy}, {data});
            auto* call = rt("agn_rt_write_fd", i64Ty, {i64Ty, ptrTy, i64Ty},
                             {toI64(genExpr(args[0])), data, len});
            return wrapOptionInt(call, "os.WriteFd");
        }
        if (member == "Exit") {
            rt("agn_rt_exit", voidTy, {i64Ty}, {toI64(genExpr(args[0]))});
            builder.CreateUnreachable();
            return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
        }
        return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Unknown}};
    }

    TypedValue genTemplateString(ast::TemplateStringExpr& tmpl) {
        struct Piece {
            llvm::Value* value;
            llvm::Value* len;
            int64_t width = 0;
            bool padZero = false, hex = false, upper = false;
            bool isFloat = false, isUnsigned = false;
            int64_t precision = 6;
        };
        auto* strlenTy = llvm::FunctionType::get(i64Ty, {ptrTy}, false);
        std::vector<Piece> pieces;
        llvm::Value* total = llvm::ConstantInt::get(i64Ty, 1);

        for (auto& part : tmpl.parts) {
            if (auto* lit = std::get_if<ast::TemplateLiteralPart>(&part)) {
                auto* len = llvm::ConstantInt::get(i64Ty, lit->text.size());
                pieces.push_back(Piece{getStringLiteral(lit->text), len});
                total = builder.CreateAdd(total, len);
                continue;
            }
            auto* e = std::get_if<ast::TemplateExprPart>(&part);
            auto val = genExpr(*e->expr);
            if (val.type.kind == TypeKind::String) {
                auto* len = builder.CreateCall(getRtFn("agn_rt_strlen", strlenTy), {val.value});
                pieces.push_back(Piece{val.value, len});
                total = builder.CreateAdd(total, len);
                continue;
            }

            if (val.type.kind == TypeKind::Bool) {
                auto* text = builder.CreateSelect(toCond(val), getStringLiteral("true"), getStringLiteral("false"));
                auto* len = builder.CreateCall(getRtFn("agn_rt_strlen", strlenTy), {text});
                pieces.push_back(Piece{text, len});
                total = builder.CreateAdd(total, len);
                continue;
            }
            if (val.type.kind == TypeKind::F64) {
                Piece piece{val.value, nullptr};
                piece.isFloat = true;
                if (e->format && e->format->precision) piece.precision = int64_t(*e->format->precision);
                total = builder.CreateAdd(total, llvm::ConstantInt::get(i64Ty, 48 + piece.precision));
                pieces.push_back(piece);
                continue;
            }

            Piece piece{toI64(val), nullptr};
            piece.isUnsigned = val.type.kind == TypeKind::U64;
            if (e->format) {
                piece.width = static_cast<int64_t>(e->format->width.value_or(0));
                piece.padZero = e->format->padding == '0';
                piece.hex = e->format->formatType == ast::FormatType::Hex || e->format->formatType == ast::FormatType::HexUpper;
                piece.upper = e->format->formatType == ast::FormatType::HexUpper;
            }
            int64_t maxDigits = piece.hex ? 16 : 20;
            total = builder.CreateAdd(total, llvm::ConstantInt::get(i64Ty, std::max(piece.width, maxDigits)));
            pieces.push_back(piece);
        }

        auto* buf = callRtAlloc(total);
        auto* memcpyTy = llvm::FunctionType::get(voidTy, {ptrTy, ptrTy, i64Ty}, false);
        auto* hexTy = llvm::FunctionType::get(i64Ty, {ptrTy, i64Ty, i64Ty, i64Ty, i64Ty}, false);
        auto* intTy = llvm::FunctionType::get(i64Ty, {ptrTy, i64Ty, i64Ty, i64Ty}, false);
        llvm::Value* pos = llvm::ConstantInt::get(i64Ty, 0);
        for (auto& piece : pieces) {
            auto* dest = builder.CreateGEP(i8Ty, buf, {pos});
            llvm::Value* written = piece.len;
            if (piece.len) {
                builder.CreateCall(getRtFn("agn_rt_memcpy", memcpyTy), {dest, piece.value, piece.len});
            } else if (piece.isFloat) {
                auto* floatTy = llvm::FunctionType::get(i64Ty, {ptrTy, doubleTy, i64Ty}, false);
                written = builder.CreateCall(getRtFn("agn_rt_format_float", floatTy),
                                             {dest, piece.value, llvm::ConstantInt::get(i64Ty, piece.precision)});
            } else if (piece.hex) {
                written = builder.CreateCall(getRtFn("agn_rt_format_hex", hexTy),
                                             {dest, piece.value, llvm::ConstantInt::get(i64Ty, piece.width),
                                              llvm::ConstantInt::get(i64Ty, piece.padZero ? 1 : 0),
                                              llvm::ConstantInt::get(i64Ty, piece.upper ? 1 : 0)});
            } else {
                const char* formatter = piece.isUnsigned ? "agn_rt_format_uint" : "agn_rt_format_int";
                written = builder.CreateCall(getRtFn(formatter, intTy),
                                             {dest, piece.value, llvm::ConstantInt::get(i64Ty, piece.width),
                                              llvm::ConstantInt::get(i64Ty, piece.padZero ? 1 : 0)});
            }
            pos = builder.CreateAdd(pos, written);
        }
        builder.CreateStore(llvm::ConstantInt::get(i8Ty, 0), builder.CreateGEP(i8Ty, buf, {pos}));
        return TypedValue{buf, Type{TypeKind::String}};
    }

    TypedValue genConcat(llvm::Value* s1, llvm::Value* s2) {
        auto* strlenTy = llvm::FunctionType::get(i64Ty, {ptrTy}, false);
        auto* memcpyTy = llvm::FunctionType::get(voidTy, {ptrTy, ptrTy, i64Ty}, false);
        auto* len1 = builder.CreateCall(getRtFn("agn_rt_strlen", strlenTy), {s1});
        auto* len2 = builder.CreateCall(getRtFn("agn_rt_strlen", strlenTy), {s2});
        auto* len = builder.CreateAdd(len1, len2);
        auto* buf = callRtAlloc(builder.CreateAdd(len, llvm::ConstantInt::get(i64Ty, 1)));
        builder.CreateCall(getRtFn("agn_rt_memcpy", memcpyTy), {buf, s1, len1});
        builder.CreateCall(getRtFn("agn_rt_memcpy", memcpyTy), {builder.CreateGEP(i8Ty, buf, {len1}), s2, len2});
        builder.CreateStore(llvm::ConstantInt::get(i8Ty, 0), builder.CreateGEP(i8Ty, buf, {len}));
        return TypedValue{buf, Type{TypeKind::String}};
    }

    TypedValue pointerTo(llvm::Value* address, const Type& type) {
        Type pointer{TypeKind::Ptr};
        pointer.pointee = std::make_shared<Type>(type);
        return TypedValue{address, pointer};
    }

    TypedValue genAddress(ast::Expression& expr) {
        if (auto* id = std::get_if<ast::IdentifierExpr>(&expr.node)) {
            auto local = locals.find(id->name);
            if (local != locals.end()) return pointerTo(local->second.addr, local->second.type);
        }
        if (auto* access = std::get_if<ast::FieldAccessExpr>(&expr.node)) {
            auto object = genAddress(*access->object);
            Type objectType = *object.type.pointee;
            auto& fields = checker.structs().at(objectType.structName);
            for (size_t i = 0; i < fields.size(); i++) {
                if (fields[i].first != access->field) continue;
                return pointerTo(fieldAddress(object.value, objectType.structName, i), fields[i].second);
            }
        }
        if (auto* access = std::get_if<ast::ArrayAccessExpr>(&expr.node)) {
            auto array = genAddress(*access->object);
            Type arrayType = *array.type.pointee;
            if (arrayType.kind == TypeKind::Vec) {
                auto* position = toI64(genExpr(*access->index));
                auto* vec = builder.CreateLoad(ptrTy, array.value);
                return pointerTo(vecElement(vec, position, *arrayType.pointee), *arrayType.pointee);
            }
            if (arrayType.kind == TypeKind::Map) {
                return pointerTo(mapElement(array.value, *access->index, arrayType), *arrayType.pointee);
            }
            auto* index = checkedIndex(genExpr(*access->index), arrayType.arraySize);
            auto* element = builder.CreateGEP(llvmType(arrayType), array.value,
                                              {llvm::ConstantInt::get(i64Ty, 0), index});
            return pointerTo(element, *arrayType.elementType);
        }
        if (auto* deref = std::get_if<ast::DerefExpr>(&expr.node)) return genExpr(*deref->operand);
        if (auto* unbox = std::get_if<ast::UnboxExpr>(&expr.node)) return boxedAddress(*unbox);
        if (auto* temp = std::get_if<ast::TempExpr>(&expr.node)) {
            size_t before = temps.size();
            auto value = genTemp(*temp);
            if (temps.size() > before) return pointerTo(temps.back().first, value.type);
            return spill(value);
        }
        return spill(genExpr(expr));
    }

    TypedValue genArrayLiteral(ast::ArrayLiteralExpr& expr) {
        Type array{TypeKind::Array};
        array.elementType = std::make_shared<Type>(checker.resolveTypeString(expr.elementType));
        array.arraySize = expr.elements.size();
        auto* slot = entryAlloca(llvmType(array), "arraylit");
        for (size_t i = 0; i < expr.elements.size(); i++) {
            auto* value = coerceValue(genExpr(expr.elements[i]), *array.elementType);
            auto* element = builder.CreateGEP(llvmType(array), slot,
                                              {llvm::ConstantInt::get(i64Ty, 0), llvm::ConstantInt::get(i64Ty, i)});
            builder.CreateStore(value, element);
        }
        return TypedValue{builder.CreateLoad(llvmType(array), slot), array};
    }

    TypedValue spill(const TypedValue& value) {
        auto* slot = entryAlloca(llvmType(value.type), "spill");
        builder.CreateStore(value.value, slot);
        return pointerTo(slot, value.type);
    }

    TypedValue genElementPtr(ast::ElementPtrExpr& expr) {
        Type element = checker.resolveTypeString(expr.elementType);
        auto data = genExpr(*expr.data);
        auto* index = toI64(genExpr(*expr.index));
        auto* length = toI64(genExpr(*expr.length));
        auto* checkTy = llvm::FunctionType::get(i64Ty, {i64Ty, i64Ty}, false);
        auto* checked = builder.CreateCall(getRtFn("agn_rt_check_index", checkTy), {index, length});
        auto* address = builder.CreateGEP(llvmType(element), data.value, {checked});
        Type pointer{TypeKind::Ptr};
        pointer.pointee = std::make_shared<Type>(element);
        return TypedValue{address, pointer};
    }

    TypedValue genMakeSlice(ast::MakeSliceExpr& expr) {
        Type element = checker.resolveTypeString(expr.elementType);
        TypedValue data;
        llvm::Value* low = nullptr;
        llvm::Value* high = nullptr;
        llvm::Value* limit = nullptr;
        if (expr.vec) {
            low = toI64(genExpr(*expr.low));
            if (!expr.toEnd) high = toI64(genExpr(*expr.high));
            auto* vec = genExpr(*expr.vec).value;
            data.value = callRtValue("agn_rt_vec_data", ptrTy, {ptrTy}, {vec});
            limit = vecLength(vec);
            if (expr.toEnd) high = limit;
        } else {
            data = genExpr(*expr.data);
            low = toI64(genExpr(*expr.low));
            high = toI64(genExpr(*expr.high));
            limit = toI64(genExpr(*expr.limit));
        }
        auto* checkTy = llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {i64Ty, i64Ty, i64Ty}, false);
        builder.CreateCall(getRtFn("agn_rt_check_slice", checkTy), {low, high, limit});
        llvm::Value* slice = llvm::UndefValue::get(structTypes.at(expr.sliceType));
        slice = builder.CreateInsertValue(slice, builder.CreateGEP(llvmType(element), data.value, {low}), {0});
        slice = builder.CreateInsertValue(slice, builder.CreateSub(high, low), {1});
        Type type{TypeKind::Struct};
        type.structName = expr.sliceType;
        return TypedValue{slice, type};
    }

    TypedValue genReplace(ast::ReplaceExpr& expr) {
        auto given = genExpr(*expr.value);
        auto target = genExpr(*expr.target);
        Type type = *target.type.pointee;
        auto* value = coerceValue(given, type);
        auto* old = builder.CreateLoad(llvmType(type), target.value);
        builder.CreateStore(value, target.value);
        return TypedValue{old, type};
    }

    TypedValue genSwap(ast::SwapExpr& expr) {
        auto first = genExpr(*expr.first);
        auto second = genExpr(*expr.second);
        auto* type = llvmType(*first.type.pointee);
        auto* firstValue = builder.CreateLoad(type, first.value);
        auto* secondValue = builder.CreateLoad(type, second.value);
        builder.CreateStore(secondValue, first.value);
        builder.CreateStore(firstValue, second.value);
        return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Void}};
    }

    TypedValue genExpr(ast::Expression& expr) {
        if (auto* n = std::get_if<ast::BoxExpr>(&expr.node)) return genBox(*n);
        if (auto* n = std::get_if<ast::VecOpExpr>(&expr.node)) return genVecOp(*n);
        if (auto* n = std::get_if<ast::MapOpExpr>(&expr.node)) return genMapOp(*n);
        if (auto* n = std::get_if<ast::UnboxExpr>(&expr.node)) return genUnbox(*n);
        if (auto* n = std::get_if<ast::TempExpr>(&expr.node)) return genTemp(*n);
        if (auto* n = std::get_if<ast::MoveExpr>(&expr.node)) return genMove(*n);
        if (auto* n = std::get_if<ast::ReplaceExpr>(&expr.node)) return genReplace(*n);
        if (auto* n = std::get_if<ast::SwapExpr>(&expr.node)) return genSwap(*n);
        if (auto* n = std::get_if<ast::ElementPtrExpr>(&expr.node)) return genElementPtr(*n);
        if (auto* n = std::get_if<ast::MakeSliceExpr>(&expr.node)) return genMakeSlice(*n);
        if (auto* n = std::get_if<ast::NumberExpr>(&expr.node)) {
            return TypedValue{llvm::ConstantInt::get(i64Ty, uint64_t(n->value), true), Type{TypeKind::I64}};
        }
        if (auto* n = std::get_if<ast::FloatExpr>(&expr.node)) {
            return TypedValue{llvm::ConstantFP::get(doubleTy, n->value), Type{TypeKind::F64}};
        }
        if (auto* n = std::get_if<ast::BoolExpr>(&expr.node)) {
            return TypedValue{llvm::ConstantInt::get(i1Ty, n->value ? 1 : 0), Type{TypeKind::Bool}};
        }
        if (auto* n = std::get_if<ast::StringExpr>(&expr.node)) {
            return TypedValue{getStringLiteral(n->value), Type{TypeKind::String}};
        }
        if (auto* n = std::get_if<ast::TemplateStringExpr>(&expr.node)) {
            return genTemplateString(*n);
        }
        if (auto* n = std::get_if<ast::IdentifierExpr>(&expr.node)) {
            auto it = locals.find(n->name);
            if (it != locals.end()) {
                auto* v = builder.CreateLoad(llvmType(it->second.type), it->second.addr);
                return TypedValue{v, it->second.type};
            }
            auto fit = checker.functions().find(n->name);
            if (fit != checker.functions().end() && !fit->second.receiver) {
                return wrapNamedFunctionAsValue(n->name, fit->second);
            }
            return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Unknown}};
        }
        if (auto* n = std::get_if<ast::BinaryExpr>(&expr.node)) {
            if (n->op == ast::BinaryOp::Concat) {
                auto l = genExpr(*n->left);
                auto r = genExpr(*n->right);
                return genConcat(l.value, r.value);
            }
            if (n->op == ast::BinaryOp::And || n->op == ast::BinaryOp::Or) return genLogical(*n);
            auto l = genExpr(*n->left);
            auto r = genExpr(*n->right);

            if (l.type.kind == TypeKind::String && r.type.kind == TypeKind::String) {
                auto* compareTy = llvm::FunctionType::get(i64Ty, {ptrTy, ptrTy}, false);
                auto* order = builder.CreateCall(getRtFn("agn_rt_strcmp", compareTy), {l.value, r.value});
                l = TypedValue{order, Type{TypeKind::I64}};
                r = TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::I64}};
            }

            if (l.type.isFloat() || r.type.isFloat()) {
                llvm::Value* lv = coerceValue(l, Type{TypeKind::F64});
                llvm::Value* rv = coerceValue(r, Type{TypeKind::F64});
                switch (n->op) {
                    case ast::BinaryOp::Add: return TypedValue{builder.CreateFAdd(lv, rv), Type{TypeKind::F64}};
                    case ast::BinaryOp::Sub: return TypedValue{builder.CreateFSub(lv, rv), Type{TypeKind::F64}};
                    case ast::BinaryOp::Mul: return TypedValue{builder.CreateFMul(lv, rv), Type{TypeKind::F64}};
                    case ast::BinaryOp::Div: return TypedValue{builder.CreateFDiv(lv, rv), Type{TypeKind::F64}};
                    case ast::BinaryOp::Equal: return TypedValue{builder.CreateFCmpOEQ(lv, rv), Type{TypeKind::Bool}};
                    case ast::BinaryOp::NotEqual: return TypedValue{builder.CreateFCmpONE(lv, rv), Type{TypeKind::Bool}};
                    case ast::BinaryOp::Less: return TypedValue{builder.CreateFCmpOLT(lv, rv), Type{TypeKind::Bool}};
                    case ast::BinaryOp::LessEqual: return TypedValue{builder.CreateFCmpOLE(lv, rv), Type{TypeKind::Bool}};
                    case ast::BinaryOp::Greater: return TypedValue{builder.CreateFCmpOGT(lv, rv), Type{TypeKind::Bool}};
                    case ast::BinaryOp::GreaterEqual:
                        return TypedValue{builder.CreateFCmpOGE(lv, rv), Type{TypeKind::Bool}};
                    default:
                        return TypedValue{lv, Type{TypeKind::F64}};
                }
            }

            bool bothUnsigned = isUnsignedType(l.type) && isUnsignedType(r.type);

            llvm::Type* wide = llvmType(l.type);
            if (isIntKind(l.type.kind) && isIntKind(r.type.kind)) {
                auto* lt = llvmType(l.type);
                auto* rt = llvmType(r.type);
                wide = lt->getIntegerBitWidth() >= rt->getIntegerBitWidth() ? lt : rt;
                l.value = coerceValue(l, l.type.kind == TypeKind::I64 || l.type.kind == TypeKind::U64
                                             ? Type{bothUnsigned ? TypeKind::U64 : TypeKind::I64}
                                             : l.type);
            }
            auto promote = [&](TypedValue& v) {
                auto* from = v.value->getType();
                if (from == wide) return v.value;
                return isUnsignedType(v.type) ? builder.CreateZExt(v.value, wide) : builder.CreateSExt(v.value, wide);
            };
            llvm::Value* lv = isIntKind(l.type.kind) ? promote(l) : l.value;
            llvm::Value* rv = isIntKind(r.type.kind) ? promote(r) : r.value;
            Type resultType = bothUnsigned ? Type{TypeKind::U64} : l.type;
            if (isIntKind(l.type.kind) && isIntKind(r.type.kind)) resultType = l.type;

            switch (n->op) {
                case ast::BinaryOp::Add: return TypedValue{builder.CreateAdd(lv, rv), resultType};
                case ast::BinaryOp::Sub: return TypedValue{builder.CreateSub(lv, rv), resultType};
                case ast::BinaryOp::Mul: return TypedValue{builder.CreateMul(lv, rv), resultType};
                case ast::BinaryOp::Div:
                    checkDivision(lv, rv, bothUnsigned);
                    return TypedValue{bothUnsigned ? builder.CreateUDiv(lv, rv) : builder.CreateSDiv(lv, rv), resultType};
                case ast::BinaryOp::Mod:
                    checkDivision(lv, rv, bothUnsigned);
                    return TypedValue{bothUnsigned ? builder.CreateURem(lv, rv) : builder.CreateSRem(lv, rv), resultType};
                case ast::BinaryOp::BitAnd: return TypedValue{builder.CreateAnd(lv, rv), resultType};
                case ast::BinaryOp::BitOr: return TypedValue{builder.CreateOr(lv, rv), resultType};
                case ast::BinaryOp::BitXor: return TypedValue{builder.CreateXor(lv, rv), resultType};
                case ast::BinaryOp::Shl: return TypedValue{builder.CreateShl(lv, rv), resultType};
                case ast::BinaryOp::Shr:
                    return TypedValue{isUnsignedType(l.type) ? builder.CreateLShr(lv, rv) : builder.CreateAShr(lv, rv),
                                       resultType};
                case ast::BinaryOp::Equal: return TypedValue{builder.CreateICmpEQ(lv, rv), Type{TypeKind::Bool}};
                case ast::BinaryOp::NotEqual: return TypedValue{builder.CreateICmpNE(lv, rv), Type{TypeKind::Bool}};
                case ast::BinaryOp::Less:
                    return TypedValue{bothUnsigned ? builder.CreateICmpULT(lv, rv) : builder.CreateICmpSLT(lv, rv),
                                       Type{TypeKind::Bool}};
                case ast::BinaryOp::LessEqual:
                    return TypedValue{bothUnsigned ? builder.CreateICmpULE(lv, rv) : builder.CreateICmpSLE(lv, rv),
                                       Type{TypeKind::Bool}};
                case ast::BinaryOp::Greater:
                    return TypedValue{bothUnsigned ? builder.CreateICmpUGT(lv, rv) : builder.CreateICmpSGT(lv, rv),
                                       Type{TypeKind::Bool}};
                case ast::BinaryOp::GreaterEqual:
                    return TypedValue{bothUnsigned ? builder.CreateICmpUGE(lv, rv) : builder.CreateICmpSGE(lv, rv),
                                       Type{TypeKind::Bool}};
                default:
                    return TypedValue{lv, resultType};
            }
        }
        if (auto* n = std::get_if<ast::UnaryExpr>(&expr.node)) {
            auto v = genExpr(*n->operand);
            if (n->op == ast::UnaryOp::Neg) {
                if (v.type.isFloat()) return TypedValue{builder.CreateFNeg(v.value), v.type};
                return TypedValue{builder.CreateNeg(v.value), v.type};
            }
            return TypedValue{builder.CreateNot(toCond(v)), Type{TypeKind::Bool}};
        }
        if (auto* n = std::get_if<ast::CallExpr>(&expr.node)) {
            return genCall(n->function, n->args);
        }
        if (auto* n = std::get_if<ast::MethodCallExpr>(&expr.node)) {
            return genMethodCall(*n);
        }
        if (std::get_if<ast::ArrayAccessExpr>(&expr.node)) {
            auto element = genAddress(expr);
            Type type = *element.type.pointee;
            return TypedValue{builder.CreateLoad(llvmType(type), element.value), type};
        }
        if (auto* n = std::get_if<ast::ArrayLiteralExpr>(&expr.node)) return genArrayLiteral(*n);
        if (auto* n = std::get_if<ast::StringIndexExpr>(&expr.node)) {
            auto str = genExpr(*n->str);
            auto idx = genExpr(*n->index);
            auto* checkTy = llvm::FunctionType::get(i64Ty, {llvm::PointerType::getUnqual(ctx), i64Ty}, false);
            auto* position = builder.CreateCall(getRtFn("agn_rt_check_string_index", checkTy),
                                                {str.value, toI64(idx)});
            auto* bytePtr = builder.CreateGEP(i8Ty, str.value, {position});
            auto* byte = builder.CreateLoad(i8Ty, bytePtr);
            return TypedValue{byte, Type{TypeKind::U8}};
        }
        if (auto* n = std::get_if<ast::AddressOfExpr>(&expr.node)) {
            return genAddress(*n->operand);
        }
        if (auto* n = std::get_if<ast::DerefExpr>(&expr.node)) {
            auto v = genExpr(*n->operand);
            Type pointee = v.type.pointee ? *v.type.pointee : Type{TypeKind::I64};
            auto* loaded = builder.CreateLoad(llvmType(pointee), v.value);
            return TypedValue{loaded, pointee};
        }
        if (auto* n = std::get_if<ast::CastExpr>(&expr.node)) {
            auto v = genExpr(*n->operand);
            Type target = checker.resolveTypeString(n->targetType);
            return TypedValue{castValue(v, target), target};
        }
        if (std::get_if<ast::FieldAccessExpr>(&expr.node)) {
            auto address = genAddress(expr);
            Type type = *address.type.pointee;
            return TypedValue{builder.CreateLoad(llvmType(type), address.value), type};
        }
        if (auto* n = std::get_if<ast::FunctionLiteralExpr>(&expr.node)) {
            return genFunctionLiteral(*n);
        }
        if (auto* n = std::get_if<ast::StructLiteralExpr>(&expr.node)) {
            auto& fields = checker.structs().at(n->structName);
            auto* structTy = structTypes.at(n->structName);
            Type literalType{TypeKind::Struct};
            literalType.structName = n->structName;
            if (parser::Layout(checker).isEnum(n->structName)) {
                auto* slot = entryAlloca(structTy, "variant");
                zeroMemory(slot, literalType);
                for (auto& [fname, fexpr] : n->fields) {
                    for (size_t i = 0; i < fields.size(); i++) {
                        if (fields[i].first != fname) continue;
                        auto* coerced = coerceValue(genExpr(fexpr), fields[i].second);
                        builder.CreateStore(coerced, fieldAddress(slot, n->structName, i));
                        break;
                    }
                }
                return TypedValue{builder.CreateLoad(structTy, slot), literalType};
            }
            llvm::Value* agg = llvm::Constant::getNullValue(structTy);
            if (n->fields.size() < fields.size() && containsString(literalType)) {
                auto* initial = entryAlloca(structTy, "defaults");
                defaultValue(initial, literalType);
                agg = builder.CreateLoad(structTy, initial);
            }
            for (auto& [fname, fexpr] : n->fields) {
                for (size_t i = 0; i < fields.size(); i++) {
                    if (fields[i].first == fname) {
                        auto val = genExpr(fexpr);
                        auto* coerced = coerceValue(val, fields[i].second);
                        agg = builder.CreateInsertValue(agg, coerced, unsigned(i));
                        break;
                    }
                }
            }
            Type t{TypeKind::Struct};
            t.structName = n->structName;
            return TypedValue{agg, t};
        }
        return TypedValue{llvm::ConstantInt::get(i64Ty, 0), Type{TypeKind::Unknown}};
    }

    TypedValue genCall(const std::string& name, std::vector<ast::Expression>& argExprs) {
        auto fit = checker.functions().find(name);
        if (fit != checker.functions().end()) {
            llvm::Function* fn = functionTable.at(name);
            std::vector<llvm::Value*> args;
            args.push_back(llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptrTy)));
            for (size_t i = 0; i < argExprs.size(); i++) {
                auto v = genExpr(argExprs[i]);
                bool byReference = fit->second.passedByReference(i);
                args.push_back(byReference ? v.value : coerceValue(v, fit->second.params[i].second));
            }
            auto* call = builder.CreateCall(fn, args);
            return TypedValue{call, fit->second.returnType};
        }

        auto& lv = locals.at(name);
        auto* closurePtr = lv.addr ? builder.CreateLoad(ptrTy, lv.addr) : nullptr;
        callRuntime("agn_rt_check_function", {ptrTy}, {closurePtr});
        auto* codePtr = builder.CreateLoad(ptrTy, closurePtr);
        std::vector<llvm::Type*> llvmParams{ptrTy};
        for (auto& pt : lv.type.paramTypes) llvmParams.push_back(llvmType(pt));
        auto* fnType = llvm::FunctionType::get(llvmType(*lv.type.returnType), llvmParams, false);
        std::vector<llvm::Value*> args{closurePtr};
        for (size_t i = 0; i < argExprs.size(); i++) {
            auto v = genExpr(argExprs[i]);
            args.push_back(coerceValue(v, lv.type.paramTypes[i]));
        }
        auto* call = builder.CreateCall(fnType, codePtr, args);
        return TypedValue{call, *lv.type.returnType};
    }

    llvm::Value* receiverAddress(ast::MethodCallExpr& expr) {
        if (expr.receiver) return genAddress(*expr.receiver).value;
        return locals.at(expr.object).addr;
    }

    TypedValue genMethodCall(ast::MethodCallExpr& expr) {
        if (expr.object == "stdio") return genStdioCall(expr.member, expr.args);
        if (expr.object == "os") return genOsCall(expr.member, expr.args);
        if (expr.object == "string" &&
            (expr.member == "len" || expr.member == "compare" || expr.member == "concat" ||
             expr.member == "indexOf" || expr.member == "contains" || expr.member == "startsWith" ||
             expr.member == "endsWith" || expr.member == "charAt" || expr.member == "substr" ||
             expr.member == "toUpper" || expr.member == "toLower")) {
            return genStringCall(expr.member, expr.args);
        }

        if (expr.kind == ast::MethodCallKind::StructField) {
            auto* base = receiverAddress(expr);
            auto& fields = checker.structs().at(expr.resolvedStructName);
            auto fieldIt = std::find_if(fields.begin(), fields.end(),
                                         [&](auto& f) { return f.first == expr.member; });
            Type fieldType = fieldIt->second;
            auto* fieldPtr = fieldAddress(base, expr.resolvedStructName, size_t(fieldIt - fields.begin()));
            auto* closurePtr = builder.CreateLoad(ptrTy, fieldPtr);
            callRuntime("agn_rt_check_function", {ptrTy}, {closurePtr});
            auto* codePtr = builder.CreateLoad(ptrTy, closurePtr);
            std::vector<llvm::Type*> llvmParams{ptrTy};
            for (auto& pt : fieldType.paramTypes) llvmParams.push_back(llvmType(pt));
            auto* fnType = llvm::FunctionType::get(llvmType(*fieldType.returnType), llvmParams, false);
            std::vector<llvm::Value*> args{closurePtr};
            for (size_t a = 0; a < expr.args.size(); a++) {
                auto v = genExpr(expr.args[a]);
                args.push_back(coerceValue(v, fieldType.paramTypes[a]));
            }
            auto* call = builder.CreateCall(fnType, codePtr, args);
            return TypedValue{call, *fieldType.returnType};
        }

        bool isMethod = expr.kind == ast::MethodCallKind::Method;
        std::string key = isMethod ? expr.resolvedStructName + "." + expr.member : expr.object + "." + expr.member;

        auto& sig = checker.functions().at(key);
        llvm::Function* fn = functionTable.at(key);
        std::vector<llvm::Value*> args;
        if (isMethod) args.push_back(receiverAddress(expr));
        else args.push_back(llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptrTy)));

        for (size_t i = 0; i < expr.args.size(); i++) {
            auto v = genExpr(expr.args[i]);
            args.push_back(sig.passedByReference(i) ? v.value : coerceValue(v, sig.params[i].second));
        }
        auto* call = builder.CreateCall(fn, args);
        return TypedValue{call, sig.returnType};
    }

    void genBlock(std::vector<ast::Statement>& body) {
        auto outer = locals;
        dropScopes.emplace_back();
        for (auto& stmt : body) genStatement(stmt);
        if (!currentBlockTerminated()) dropScopesFrom(dropScopes.size() - 1);
        dropScopes.pop_back();
        locals = std::move(outer);
    }

    void genStatement(ast::Statement& stmt) {
        if (currentBlockTerminated()) return;
        genStatementNode(stmt);
        flushTemps();
    }

    void genStatementNode(ast::Statement& stmt) {
        if (auto* n = std::get_if<ast::VarDeclStmt>(&stmt.node)) {
            if (n->borrows) {
                Type type = checker.resolveTypeString(n->varType);
                locals[n->name] = LocalVar{genAddress(*n->value).value, type};
                return;
            }
            Type declared = n->varType.empty() ? Type{TypeKind::Unknown} : checker.resolveTypeString(n->varType);
            if (n->value) {
                auto val = genExpr(*n->value);
                Type finalType = declared.kind == TypeKind::Unknown ? val.type : declared;
                auto* slot = entryAlloca(llvmType(finalType), n->name);
                auto* toStore = coerceValue(val, finalType);
                builder.CreateStore(toStore, slot);
                locals[n->name] = LocalVar{slot, finalType};
                ownSlot(slot, finalType);
            } else {
                auto* slot = entryAlloca(llvmType(declared), n->name);
                defaultValue(slot, declared);
                locals[n->name] = LocalVar{slot, declared};
                ownSlot(slot, declared);
            }
            return;
        }
        if (auto* n = std::get_if<ast::AssignmentStmt>(&stmt.node)) {
            auto& lv = locals.at(n->name);
            auto val = genExpr(n->value);
            auto* toStore = coerceValue(val, lv.type);
            emitDrop(lv.addr, lv.type);
            builder.CreateStore(toStore, lv.addr);
            return;
        }
        if (auto* n = std::get_if<ast::PointerAssignmentStmt>(&stmt.node)) {
            auto val = genExpr(n->value);
            auto target = genExpr(n->target);
            Type pointee = target.type.pointee ? *target.type.pointee : Type{TypeKind::I64};
            auto* toStore = coerceValue(val, pointee);
            emitDrop(target.value, pointee);
            builder.CreateStore(toStore, target.value);
            return;
        }
        if (auto* n = std::get_if<ast::FieldAssignmentStmt>(&stmt.node)) {
            auto val = genExpr(n->value);
            auto object = genAddress(n->object);
            std::string structName = object.type.pointee->structName;
            auto& fields = checker.structs().at(structName);
            size_t idx = 0;
            Type fieldType{TypeKind::Unknown};
            for (size_t i = 0; i < fields.size(); i++) {
                if (fields[i].first == n->field) { idx = i; fieldType = fields[i].second; break; }
            }
            auto* fieldPtr = fieldAddress(object.value, structName, idx);
            auto* toStore = coerceValue(val, fieldType);
            emitDrop(fieldPtr, fieldType);
            builder.CreateStore(toStore, fieldPtr);
            return;
        }
        if (auto* n = std::get_if<ast::IfStmt>(&stmt.node)) {
            auto cond = genExpr(n->condition);
            auto* condVal = toCond(cond);
            flushTemps();
            auto* thenBB = llvm::BasicBlock::Create(ctx, "then", curFn);
            auto* endBB = llvm::BasicBlock::Create(ctx, "endif", curFn);
            llvm::BasicBlock* elseBB = n->elseBody ? llvm::BasicBlock::Create(ctx, "else", curFn) : nullptr;
            builder.CreateCondBr(condVal, thenBB, elseBB ? elseBB : endBB);

            builder.SetInsertPoint(thenBB);
            genBlock(n->thenBody);
            if (!currentBlockTerminated()) builder.CreateBr(endBB);

            if (elseBB) {
                builder.SetInsertPoint(elseBB);
                genBlock(*n->elseBody);
                if (!currentBlockTerminated()) builder.CreateBr(endBB);
            }
            builder.SetInsertPoint(endBB);
            return;
        }
        if (auto* n = std::get_if<ast::ForStmt>(&stmt.node)) {
            auto* condBB = llvm::BasicBlock::Create(ctx, "forcond", curFn);
            auto* bodyBB = llvm::BasicBlock::Create(ctx, "forbody", curFn);
            auto* endBB = llvm::BasicBlock::Create(ctx, "forend", curFn);
            builder.CreateBr(condBB);

            builder.SetInsertPoint(condBB);
            if (n->condition) {
                auto cond = genExpr(*n->condition);
                auto* condVal = toCond(cond);
                flushTemps();
                builder.CreateCondBr(condVal, bodyBB, endBB);
            } else {
                builder.CreateBr(bodyBB);
            }

            builder.SetInsertPoint(bodyBB);
            loopStack.push_back({condBB, endBB});
            loopDropDepths.push_back(dropScopes.size());
            genBlock(n->body);
            loopDropDepths.pop_back();
            loopStack.pop_back();
            if (!currentBlockTerminated()) builder.CreateBr(condBB);

            builder.SetInsertPoint(endBB);
            return;
        }
        if (std::get_if<ast::BreakStmt>(&stmt.node)) {
            dropScopesFrom(loopDropDepths.back());
            builder.CreateBr(loopStack.back().second);
            return;
        }
        if (std::get_if<ast::ContinueStmt>(&stmt.node)) {
            dropScopesFrom(loopDropDepths.back());
            builder.CreateBr(loopStack.back().first);
            return;
        }
        if (auto* n = std::get_if<ast::ReturnStmt>(&stmt.node)) {
            if (n->value) {
                auto val = genExpr(*n->value);
                auto* toRet = coerceValue(val, curReturnType);
                flushTemps();
                dropScopesFrom(0);
                if (curIsMain) builder.CreateRet(builder.CreateTrunc(toRet, i32Ty));
                else builder.CreateRet(toRet);
            } else {
                dropScopesFrom(0);
                if (curIsMain) builder.CreateRet(llvm::ConstantInt::get(i32Ty, 0));
                else builder.CreateRetVoid();
            }
            return;
        }
        if (auto* n = std::get_if<ast::ExpressionStmt>(&stmt.node)) {
            genExpr(n->expr);
            return;
        }
        if (auto* n = std::get_if<ast::ComptimeStmt>(&stmt.node)) {
            for (auto& s : n->body) genStatement(s);
            return;
        }
    }
};

Codegen::Codegen(agn::parser::TypeChecker& checker, const std::string& moduleName,
                 const std::string& targetOs)
    : impl_(std::make_unique<Impl>(checker, moduleName, targetOs)) {}

Codegen::~Codegen() = default;

void Codegen::generate(agn::ast::Program& program) {
    impl_->declareStructs();
    impl_->declareFunctions(program);
    impl_->defineAllFunctionBodies(program);
    impl_->emitExportWrappers(program);
}

void Codegen::dumpIR() const { impl_->mod->print(llvm::errs(), nullptr); }

bool Codegen::emitObjectFile(const std::string& path, std::string& errorOut) {
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();

    llvm::Triple triple(impl_->targetOs == "windows" ? "x86_64-pc-windows-msvc" : llvm::sys::getDefaultTargetTriple());
    std::string lookupError;
#if LLVM_VERSION_MAJOR >= 19
    const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple, lookupError);
#else
    const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple.str(), lookupError);
#endif
    if (!target) {
        errorOut = lookupError;
        return false;
    }

    llvm::TargetOptions opts;
#if LLVM_VERSION_MAJOR >= 18
    auto optLevel = llvm::CodeGenOptLevel::Default;
#else
    auto optLevel = llvm::CodeGenOpt::Level::Default;
#endif
#if LLVM_VERSION_MAJOR >= 19
    auto* machine = target->createTargetMachine(triple, "generic", "", opts,
                                                 llvm::Reloc::PIC_, std::nullopt, optLevel);
#else
    auto* machine = target->createTargetMachine(triple.str(), "generic", "", opts,
                                                 llvm::Reloc::PIC_, std::nullopt, optLevel);
#endif
    if (!machine) {
        errorOut = "failed to create target machine";
        return false;
    }

#if LLVM_VERSION_MAJOR >= 19
    impl_->mod->setTargetTriple(triple);
#else
    impl_->mod->setTargetTriple(triple.str());
#endif
    impl_->mod->setDataLayout(machine->createDataLayout());

    std::error_code ec;
    llvm::raw_fd_ostream dest(path, ec, llvm::sys::fs::OF_None);
    if (ec) {
        errorOut = ec.message();
        delete machine;
        return false;
    }

    llvm::legacy::PassManager pass;
#if LLVM_VERSION_MAJOR >= 18
    auto objectFileType = llvm::CodeGenFileType::ObjectFile;
#else
    auto objectFileType = llvm::CGFT_ObjectFile;
#endif
    if (machine->addPassesToEmitFile(pass, dest, nullptr, objectFileType)) {
        errorOut = "target machine can't emit object files";
        delete machine;
        return false;
    }

    std::string verifyErrors;
    llvm::raw_string_ostream verifyStream(verifyErrors);
    if (llvm::verifyModule(*impl_->mod, &verifyStream)) {
        errorOut = "module verification failed: " + verifyErrors;
        delete machine;
        return false;
    }

    pass.run(*impl_->mod);
    dest.flush();
    delete machine;
    return true;
}

} // namespace agn::backend::llvm_backend
