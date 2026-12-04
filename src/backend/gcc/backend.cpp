// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "backend/gcc/backend.hpp"
#include "parser/layout.hpp"

#include <libgccjit.h>

#include <algorithm>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace agn::backend::gcc {

using agn::parser::FunctionSignature;
using agn::parser::Type;
using agn::parser::TypeKind;

namespace {

bool isIntKind(TypeKind k) {
    return k == TypeKind::I64 || k == TypeKind::I32 || k == TypeKind::I8 ||
           k == TypeKind::U64 || k == TypeKind::U32 || k == TypeKind::U8;
}

bool isUnsignedType(const Type& t) {
    return t.kind == TypeKind::U64 || t.kind == TypeKind::U32 || t.kind == TypeKind::U8;
}

struct TypedValue {
    gcc_jit_rvalue* value = nullptr;
    Type type;
};

struct LocalVar {
    gcc_jit_lvalue* directSlot = nullptr;
    gcc_jit_rvalue* heapAddr = nullptr;
    Type type;
};

} // namespace

struct GccBackend::Impl {
    agn::parser::TypeChecker& checker;
    gcc_jit_context* ctxt;
    gcc_jit_location* loc = nullptr;

    gcc_jit_type* ptrTy;
    gcc_jit_type* i64Ty;
    gcc_jit_type* i32Ty;
    gcc_jit_type* i8Ty;
    gcc_jit_type* u64Ty;
    gcc_jit_type* u32Ty;
    gcc_jit_type* u8Ty;
    gcc_jit_type* boolTy;
    gcc_jit_type* voidTy;
    gcc_jit_type* doubleTy;

    std::unordered_map<std::string, gcc_jit_struct*> structTypes;
    std::map<std::pair<gcc_jit_type*, int>, gcc_jit_type*> arrayTypes;
    std::unordered_map<std::string, gcc_jit_function*> functionTable;
    std::unordered_map<std::string, gcc_jit_rvalue*> stringLiterals;
    std::unordered_map<std::string, gcc_jit_function*> rtFnCache;
    int closureCounter = 0;
    int tempCounter = 0;

    gcc_jit_function* curFn = nullptr;
    gcc_jit_block* curBlock = nullptr;
    bool blockTerminated = false;
    gcc_jit_rvalue* curEnv = nullptr;
    Type curReturnType{TypeKind::Void};
    bool curIsMain = false;
    std::vector<std::pair<gcc_jit_block*, gcc_jit_block*>> loopStack; // {continueTarget, breakTarget}
    std::unordered_map<std::string, LocalVar> locals;
    using Owned = std::vector<std::pair<gcc_jit_rvalue*, Type>>;
    std::vector<Owned> dropScopes;
    Owned temps;
    std::vector<size_t> loopDropDepths;
    std::unordered_map<std::string, gcc_jit_function*> dropFunctions;
    gcc_jit_block* initBlock = nullptr;

    Impl(agn::parser::TypeChecker& c, const std::string& name) : checker(c) {
        ctxt = gcc_jit_context_acquire();
        gcc_jit_context_set_str_option(ctxt, GCC_JIT_STR_OPTION_PROGNAME, name.c_str());
        gcc_jit_context_set_int_option(ctxt, GCC_JIT_INT_OPTION_OPTIMIZATION_LEVEL, 1);
        gcc_jit_context_add_command_line_option(ctxt, "-fno-stack-protector");

        ptrTy = gcc_jit_type_get_pointer(gcc_jit_context_get_int_type(ctxt, 1, 0));
        i64Ty = gcc_jit_context_get_int_type(ctxt, 8, 1);
        i32Ty = gcc_jit_context_get_int_type(ctxt, 4, 1);
        i8Ty = gcc_jit_context_get_int_type(ctxt, 1, 1);
        u64Ty = gcc_jit_context_get_int_type(ctxt, 8, 0);
        u32Ty = gcc_jit_context_get_int_type(ctxt, 4, 0);
        u8Ty = gcc_jit_context_get_int_type(ctxt, 1, 0);
        boolTy = gcc_jit_context_get_type(ctxt, GCC_JIT_TYPE_BOOL);
        voidTy = gcc_jit_context_get_type(ctxt, GCC_JIT_TYPE_VOID);
        doubleTy = gcc_jit_context_get_type(ctxt, GCC_JIT_TYPE_DOUBLE);
    }

    ~Impl() { gcc_jit_context_release(ctxt); }

    gcc_jit_type* arrayType(gcc_jit_type* element, int size) {
        gcc_jit_type*& type = arrayTypes[{element, size}];
        if (!type) type = gcc_jit_context_new_array_type(ctxt, loc, element, size);
        return type;
    }

    gcc_jit_type* gccType(const Type& t) {
        switch (t.kind) {
            case TypeKind::I64: return i64Ty;
            case TypeKind::U64: return u64Ty;
            case TypeKind::I32: return i32Ty;
            case TypeKind::U32: return u32Ty;
            case TypeKind::I8: return i8Ty;
            case TypeKind::U8: return u8Ty;
            case TypeKind::F64: return doubleTy;
            case TypeKind::Bool: return boolTy;
            case TypeKind::Void: return voidTy;
            case TypeKind::String: return ptrTy;
            case TypeKind::Ptr: return ptrTy;
            case TypeKind::Function: return ptrTy;
            case TypeKind::Box: case TypeKind::Vec: case TypeKind::Map: return ptrTy;
            case TypeKind::Struct: {
                auto it = structTypes.find(t.structName);
                return it != structTypes.end() ? gcc_jit_struct_as_type(it->second) : i64Ty;
            }
            case TypeKind::Array: return arrayType(gccType(*t.elementType), int(t.arraySize));
            default:
                return i64Ty;
        }
    }

    gcc_jit_rvalue* materialize(gcc_jit_rvalue* val, gcc_jit_type* type) {
        gcc_jit_lvalue* tmp = gcc_jit_function_new_local(curFn, loc, type, ("t" + std::to_string(tempCounter++)).c_str());
        gcc_jit_block_add_assignment(curBlock, loc, tmp, val);
        return gcc_jit_lvalue_as_rvalue(tmp);
    }

    void switchBlock(gcc_jit_block* b) {
        curBlock = b;
        blockTerminated = false;
    }

    void endWithJump(gcc_jit_block* target) {
        if (blockTerminated) return;
        gcc_jit_block_end_with_jump(curBlock, loc, target);
        blockTerminated = true;
    }

    void endWithConditional(gcc_jit_rvalue* cond, gcc_jit_block* onTrue, gcc_jit_block* onFalse) {
        gcc_jit_block_end_with_conditional(curBlock, loc, cond, onTrue, onFalse);
        blockTerminated = true;
    }

    void endWithReturn(gcc_jit_rvalue* v) {
        if (blockTerminated) return;
        gcc_jit_block_end_with_return(curBlock, loc, v);
        blockTerminated = true;
    }

    void endWithVoidReturn() {
        if (blockTerminated) return;
        gcc_jit_block_end_with_void_return(curBlock, loc);
        blockTerminated = true;
    }

    gcc_jit_lvalue* accessLocal(LocalVar& lv) {
        if (lv.directSlot) return lv.directSlot;
        return gcc_jit_rvalue_dereference(lv.heapAddr, loc);
    }

    gcc_jit_rvalue* bitcast(gcc_jit_rvalue* v, gcc_jit_type* to) {
        return gcc_jit_context_new_bitcast(ctxt, loc, v, to);
    }

    gcc_jit_function* getRtFn(const std::string& name, gcc_jit_type* retTy, std::vector<gcc_jit_type*> paramTys) {
        auto it = rtFnCache.find(name);
        if (it != rtFnCache.end()) return it->second;
        std::vector<gcc_jit_param*> params;
        for (auto* pt : paramTys) params.push_back(gcc_jit_context_new_param(ctxt, loc, pt, "a"));
        auto* fn = gcc_jit_context_new_function(ctxt, loc, GCC_JIT_FUNCTION_IMPORTED, retTy, name.c_str(),
                                                 int(params.size()), params.data(), 0);
        rtFnCache[name] = fn;
        return fn;
    }

    gcc_jit_rvalue* callRt(const std::string& name, gcc_jit_type* retTy, std::vector<gcc_jit_type*> paramTys,
                            std::vector<gcc_jit_rvalue*> args) {
        auto* fn = getRtFn(name, retTy, paramTys);
        auto* call = gcc_jit_context_new_call(ctxt, loc, fn, int(args.size()), args.data());
        if (retTy == voidTy) {
            gcc_jit_block_add_eval(curBlock, loc, call);
            return nullptr;
        }
        return materialize(call, retTy);
    }

    gcc_jit_rvalue* callRtAlloc(gcc_jit_rvalue* size) {
        return callRt("agn_rt_alloc", ptrTy, {i64Ty}, {size});
    }

    gcc_jit_rvalue* constI64(long v) { return gcc_jit_context_new_rvalue_from_long(ctxt, i64Ty, v); }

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

    gcc_jit_rvalue* isNull(gcc_jit_rvalue* pointer) {
        return gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_EQ, bitcast(pointer, ptrTy),
                                              gcc_jit_context_null(ctxt, ptrTy));
    }

    gcc_jit_function* newDropFunction() {
        auto* param = gcc_jit_context_new_param(ctxt, loc, ptrTy, "value");
        std::string name = "agn_drop_" + std::to_string(tempCounter++);
        return gcc_jit_context_new_function(ctxt, loc, GCC_JIT_FUNCTION_INTERNAL, voidTy, name.c_str(), 1, &param, 0);
    }

    void callDrop(gcc_jit_function* fn, gcc_jit_rvalue* address) {
        gcc_jit_rvalue* argument = bitcast(address, ptrTy);
        gcc_jit_block_add_eval(curBlock, loc, gcc_jit_context_new_call(ctxt, loc, fn, 1, &argument));
    }

    gcc_jit_rvalue* loadFrom(gcc_jit_rvalue* address, gcc_jit_type* type) {
        auto* typed = bitcast(address, gcc_jit_type_get_pointer(type));
        return gcc_jit_lvalue_as_rvalue(gcc_jit_rvalue_dereference(typed, loc));
    }

    template <typename Body>
    void inFunction(gcc_jit_function* fn, Body body) {
        auto* savedFn = curFn;
        auto* savedBlock = curBlock;
        bool savedTerminated = blockTerminated;
        curFn = fn;
        switchBlock(gcc_jit_function_new_block(fn, "entry"));
        body(gcc_jit_param_as_rvalue(gcc_jit_function_get_param(fn, 0)));
        endWithVoidReturn();
        curFn = savedFn;
        curBlock = savedBlock;
        blockTerminated = savedTerminated;
    }

    gcc_jit_function* dropFunction(const Type& type) {
        std::string key = type.toString();
        auto found = dropFunctions.find(key);
        if (found != dropFunctions.end()) return found->second;
        auto* fn = newDropFunction();
        dropFunctions[key] = fn;

        inFunction(fn, [&](gcc_jit_rvalue* value) {
            if (type.kind == TypeKind::String) {
                callRt("agn_rt_free", voidTy, {ptrTy}, {bitcast(loadFrom(value, ptrTy), ptrTy)});
            } else if (type.kind == TypeKind::Function) {
                callRt("agn_rt_drop_closure", voidTy, {ptrTy}, {bitcast(loadFrom(value, ptrTy), ptrTy)});
            } else if (type.kind == TypeKind::Vec) {
                auto* vec = materialize(loadFrom(value, ptrTy), ptrTy);
                if (needsDrop(*type.pointee)) {
                    auto* counter = gcc_jit_function_new_local(curFn, loc, i64Ty, "i");
                    gcc_jit_block_add_assignment(curBlock, loc, counter, constI64(0));
                    auto* condBB = gcc_jit_function_new_block(curFn, "cond");
                    auto* bodyBB = gcc_jit_function_new_block(curFn, "body");
                    auto* endBB = gcc_jit_function_new_block(curFn, "end");
                    endWithJump(condBB);
                    switchBlock(condBB);
                    auto* length = materialize(vecLength(vec), i64Ty);
                    auto* more = gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_LT,
                                                                gcc_jit_lvalue_as_rvalue(counter), length);
                    endWithConditional(more, bodyBB, endBB);
                    switchBlock(bodyBB);
                    emitDrop(vecElement(vec, gcc_jit_lvalue_as_rvalue(counter), *type.pointee), *type.pointee);
                    gcc_jit_block_add_assignment_op(curBlock, loc, counter, GCC_JIT_BINARY_OP_PLUS, constI64(1));
                    endWithJump(condBB);
                    switchBlock(endBB);
                }
                callRt("agn_rt_free", voidTy, {ptrTy}, {vec});
            } else if (type.kind == TypeKind::Map) {
                auto* map = materialize(loadFrom(value, ptrTy), ptrTy);
                if (needsDrop(*type.pointee)) {
                    auto* counter = gcc_jit_function_new_local(curFn, loc, i64Ty, "i");
                    gcc_jit_block_add_assignment(curBlock, loc, counter, constI64(0));
                    auto* condBB = gcc_jit_function_new_block(curFn, "cond");
                    auto* bodyBB = gcc_jit_function_new_block(curFn, "body");
                    auto* liveBB = gcc_jit_function_new_block(curFn, "live");
                    auto* nextBB = gcc_jit_function_new_block(curFn, "next");
                    auto* endBB = gcc_jit_function_new_block(curFn, "end");
                    endWithJump(condBB);
                    switchBlock(condBB);
                    auto* used = materialize(callRt("agn_rt_map_used", i64Ty, {ptrTy}, {map}), i64Ty);
                    auto* more = gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_LT,
                                                                gcc_jit_lvalue_as_rvalue(counter), used);
                    endWithConditional(more, bodyBB, endBB);
                    switchBlock(bodyBB);
                    auto* slot = materialize(
                        callRt("agn_rt_map_slot", ptrTy, {ptrTy, i64Ty}, {map, gcc_jit_lvalue_as_rvalue(counter)}),
                        ptrTy);
                    endWithConditional(isNull(slot), nextBB, liveBB);
                    switchBlock(liveBB);
                    emitDrop(slot, *type.pointee);
                    endWithJump(nextBB);
                    switchBlock(nextBB);
                    gcc_jit_block_add_assignment_op(curBlock, loc, counter, GCC_JIT_BINARY_OP_PLUS, constI64(1));
                    endWithJump(condBB);
                    switchBlock(endBB);
                }
                callRt("agn_rt_map_free", voidTy, {ptrTy, i64Ty}, {map, keyKind(*type.keyType)});
            } else if (type.kind == TypeKind::Box) {
                auto* box = materialize(loadFrom(value, ptrTy), ptrTy);
                auto* fullBB = gcc_jit_function_new_block(curFn, "full");
                auto* doneBB = gcc_jit_function_new_block(curFn, "done");
                endWithConditional(isNull(box), doneBB, fullBB);
                switchBlock(fullBB);
                emitDrop(box, *type.pointee);
                callRt("agn_rt_free", voidTy, {ptrTy}, {box});
                endWithJump(doneBB);
                switchBlock(doneBB);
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
                auto* counter = gcc_jit_function_new_local(curFn, loc, i64Ty, "i");
                gcc_jit_block_add_assignment(curBlock, loc, counter, constI64(0));
                auto* condBB = gcc_jit_function_new_block(curFn, "cond");
                auto* bodyBB = gcc_jit_function_new_block(curFn, "body");
                auto* endBB = gcc_jit_function_new_block(curFn, "end");
                endWithJump(condBB);
                switchBlock(condBB);
                auto* more = gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_LT,
                                                            gcc_jit_lvalue_as_rvalue(counter),
                                                            constI64(long(type.arraySize)));
                endWithConditional(more, bodyBB, endBB);
                switchBlock(bodyBB);
                auto* base = bitcast(value, gcc_jit_type_get_pointer(gccType(*type.elementType)));
                auto* element = gcc_jit_context_new_array_access(ctxt, loc, base, gcc_jit_lvalue_as_rvalue(counter));
                emitDrop(gcc_jit_lvalue_get_address(element, loc), *type.elementType);
                gcc_jit_block_add_assignment_op(curBlock, loc, counter, GCC_JIT_BINARY_OP_PLUS, constI64(1));
                endWithJump(condBB);
                switchBlock(endBB);
            }
        });
        return fn;
    }

    gcc_jit_function* closureDropFunction(const std::vector<Type>& captured) {
        auto* fn = newDropFunction();
        inFunction(fn, [&](gcc_jit_rvalue* closure) {
            auto* slots = bitcast(closure, gcc_jit_type_get_pointer(ptrTy));
            for (size_t i = 0; i < captured.size(); i++) {
                auto* slot = gcc_jit_context_new_array_access(ctxt, loc, slots, constI64(long(i + 2)));
                auto* box = materialize(gcc_jit_lvalue_as_rvalue(slot), ptrTy);
                emitDrop(box, captured[i]);
                callRt("agn_rt_free", voidTy, {ptrTy}, {box});
            }
        });
        return fn;
    }

    void emitDrop(gcc_jit_rvalue* address, const Type& type) {
        if (!needsDrop(type)) return;
        callDrop(dropFunction(type), address);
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

    void initStrings(gcc_jit_rvalue* address, const Type& type) {
        if (!containsString(type)) return;
        if (type.kind == TypeKind::String) {
            auto* typed = bitcast(address, gcc_jit_type_get_pointer(ptrTy));
            gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_rvalue_dereference(typed, loc),
                                         bitcast(getStringLiteral(""), ptrTy));
        } else if (type.kind == TypeKind::Struct) {
            parser::Layout layout(checker);
            bool isEnum = layout.isEnum(type.structName);
            auto& fields = checker.structs().at(type.structName);
            for (size_t i = isEnum ? 1 : 0; i < fields.size(); i++) {
                if (isEnum && layout.fieldVariant(type.structName, i) != 0) continue;
                initStrings(fieldAddress(address, type.structName, i), fields[i].second);
            }
        } else {
            auto* counter = gcc_jit_function_new_local(curFn, loc, i64Ty, ("init" + std::to_string(tempCounter++)).c_str());
            gcc_jit_block_add_assignment(curBlock, loc, counter, constI64(0));
            auto* condBB = gcc_jit_function_new_block(curFn, "initcond");
            auto* bodyBB = gcc_jit_function_new_block(curFn, "initbody");
            auto* endBB = gcc_jit_function_new_block(curFn, "initend");
            endWithJump(condBB);
            switchBlock(condBB);
            endWithConditional(gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_LT,
                                                              gcc_jit_lvalue_as_rvalue(counter),
                                                              constI64(long(type.arraySize))),
                               bodyBB, endBB);
            switchBlock(bodyBB);
            auto* base = bitcast(address, gcc_jit_type_get_pointer(gccType(*type.elementType)));
            auto* element = gcc_jit_context_new_array_access(ctxt, loc, base, gcc_jit_lvalue_as_rvalue(counter));
            initStrings(gcc_jit_lvalue_get_address(element, loc), *type.elementType);
            gcc_jit_block_add_assignment_op(curBlock, loc, counter, GCC_JIT_BINARY_OP_PLUS, constI64(1));
            endWithJump(condBB);
            switchBlock(endBB);
        }
    }

    void defaultValue(gcc_jit_rvalue* address, const Type& type) {
        zeroMemory(address, type);
        initStrings(address, type);
    }

    gcc_jit_rvalue* checkedIndex(const TypedValue& index, size_t length) {
        return callRt("agn_rt_check_index", i64Ty, {i64Ty, i64Ty}, {toI64(index), constI64(long(length))});
    }

    void checkDivision(gcc_jit_rvalue* dividend, gcc_jit_rvalue* divisor, const Type& type) {
        auto* gccTy = gccType(type);
        auto asWord = [&](gcc_jit_rvalue* test) { return gcc_jit_context_new_cast(ctxt, loc, test, i64Ty); };
        auto equals = [&](gcc_jit_rvalue* value, long constant) {
            return gcc_jit_context_new_comparison(
                ctxt, loc, GCC_JIT_COMPARISON_EQ, value,
                gcc_jit_context_new_cast(ctxt, loc, constI64(constant), gccTy));
        };
        gcc_jit_rvalue* overflows = constI64(0);
        if (!isUnsignedType(type)) {
            long minimum = static_cast<long>(~0ULL << (typeSize(type) * 8 - 1));
            overflows = gcc_jit_context_new_binary_op(ctxt, loc, GCC_JIT_BINARY_OP_BITWISE_AND, i64Ty,
                                                      asWord(equals(dividend, minimum)), asWord(equals(divisor, -1)));
        }
        callRt("agn_rt_check_division", voidTy, {i64Ty, i64Ty},
               {materialize(asWord(equals(divisor, 0)), i64Ty), materialize(overflows, i64Ty)});
    }

    void zeroMemory(gcc_jit_rvalue* address, const Type& type) {
        callRt("agn_rt_memzero", voidTy, {ptrTy, i64Ty}, {bitcast(address, ptrTy), constI64(long(typeSize(type)))});
    }

    gcc_jit_rvalue* slotAddress(LocalVar slot) {
        return bitcast(gcc_jit_lvalue_get_address(accessLocal(slot), loc), ptrTy);
    }

    void ownSlot(LocalVar slot, const Type& type) {
        if (needsDrop(type)) dropScopes.back().emplace_back(slotAddress(slot), type);
    }

    void dropScopesFrom(size_t depth) {
        for (size_t i = dropScopes.size(); i-- > depth;) {
            for (auto entry = dropScopes[i].rbegin(); entry != dropScopes[i].rend(); ++entry) {
                emitDrop(entry->first, entry->second);
            }
        }
    }

    void flushTemps() {
        if (!blockTerminated) {
            for (auto temp = temps.rbegin(); temp != temps.rend(); ++temp) {
                emitDrop(temp->first, temp->second);
                zeroMemory(temp->first, temp->second);
            }
        }
        temps.clear();
    }

    gcc_jit_rvalue* vecLength(gcc_jit_rvalue* vec) { return callRt("agn_rt_vec_length", i64Ty, {ptrTy}, {vec}); }

    gcc_jit_rvalue* elementSize(const Type& type) { return constI64(long(typeSize(type))); }

    gcc_jit_rvalue* vecElement(gcc_jit_rvalue* vec, gcc_jit_rvalue* index, const Type& element) {
        auto* address = callRt("agn_rt_vec_at", ptrTy, {ptrTy, i64Ty, i64Ty}, {vec, index, elementSize(element)});
        return materialize(address, ptrTy);
    }

    TypedValue loadElement(gcc_jit_rvalue* address, const Type& element) {
        auto* type = gccType(element);
        return TypedValue{materialize(loadFrom(address, type), type), element};
    }

    TypedValue genVecOp(ast::VecOpExpr& expr) {
        TypedValue nothing{constI64(0), Type{TypeKind::Void}};
        if (expr.op == ast::VecOp::Length) {
            auto* vec = materialize(bitcast(genExpr(*expr.vec).value, ptrTy), ptrTy);
            return TypedValue{materialize(vecLength(vec), i64Ty), Type{TypeKind::I64}};
        }
        if (expr.op == ast::VecOp::Clone) {
            auto source = genExpr(*expr.vec);
            auto* vec = materialize(bitcast(source.value, ptrTy), ptrTy);
            auto* copy = callRt("agn_rt_vec_clone", ptrTy, {ptrTy, i64Ty}, {vec, elementSize(*source.type.pointee)});
            return TypedValue{materialize(copy, ptrTy), source.type};
        }
        std::optional<TypedValue> argument;
        if (expr.argument) {
            auto value = genExpr(*expr.argument);
            argument = TypedValue{materialize(value.value, gcc_jit_rvalue_get_type(value.value)), value.type};
        }
        auto place = genAddress(*expr.vec);
        auto* address = materialize(bitcast(place.value, ptrTy), ptrTy);
        Type vecType = *place.type.pointee;
        Type element = *vecType.pointee;
        if (expr.op == ast::VecOp::Push) {
            auto* value = materialize(coerceValue(*argument, element), gccType(element));
            auto* slot = materialize(
                callRt("agn_rt_vec_push", ptrTy, {ptrTy, i64Ty}, {address, elementSize(element)}), ptrTy);
            auto* typed = bitcast(slot, gcc_jit_type_get_pointer(gccType(element)));
            gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_rvalue_dereference(typed, loc), value);
            return nothing;
        }
        if (expr.op == ast::VecOp::Clear) {
            emitDrop(address, vecType);
            auto* typed = bitcast(address, gcc_jit_type_get_pointer(ptrTy));
            gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_rvalue_dereference(typed, loc),
                                         gcc_jit_context_null(ctxt, ptrTy));
            return nothing;
        }
        auto* vec = materialize(loadFrom(address, ptrTy), ptrTy);
        if (expr.op == ast::VecOp::Pop) {
            auto* slot = materialize(callRt("agn_rt_vec_pop", ptrTy, {ptrTy, i64Ty}, {vec, elementSize(element)}),
                                     ptrTy);
            return loadElement(slot, element);
        }
        auto* index = materialize(toI64(*argument), i64Ty);
        std::string name = "removed" + std::to_string(tempCounter++);
        auto* removed = gcc_jit_function_new_local(curFn, loc, gccType(element), name.c_str());
        auto* removedAddress = bitcast(gcc_jit_lvalue_get_address(removed, loc), ptrTy);
        callRt("agn_rt_vec_remove", voidTy, {ptrTy, i64Ty, ptrTy, i64Ty},
               {vec, index, removedAddress, elementSize(element)});
        return TypedValue{gcc_jit_lvalue_as_rvalue(removed), element};
    }

    gcc_jit_rvalue* keyKind(const Type& key) {
        return constI64(key.kind == TypeKind::String ? 0 : long(typeSize(key)));
    }

    gcc_jit_rvalue* mapKey(ast::Expression& expr, const Type& type) {
        auto value = genExpr(expr);
        std::string name = "key" + std::to_string(tempCounter++);
        auto* slot = gcc_jit_function_new_local(curFn, loc, gccType(type), name.c_str());
        gcc_jit_block_add_assignment(curBlock, loc, slot, coerceValue(value, type));
        return bitcast(gcc_jit_lvalue_get_address(slot, loc), ptrTy);
    }

    gcc_jit_rvalue* mapElement(gcc_jit_rvalue* place, ast::Expression& key, const Type& map) {
        auto* slot = mapKey(key, *map.keyType);
        auto* loaded = materialize(loadFrom(place, ptrTy), ptrTy);
        auto* address = callRt("agn_rt_map_at", ptrTy, {ptrTy, ptrTy, i64Ty}, {loaded, slot, keyKind(*map.keyType)});
        return materialize(address, ptrTy);
    }

    TypedValue genMapOp(ast::MapOpExpr& expr) {
        TypedValue nothing{constI64(0), Type{TypeKind::Void}};
        if (expr.op == ast::MapOp::Length || expr.op == ast::MapOp::Clone || expr.op == ast::MapOp::Keys) {
            auto source = genExpr(*expr.map);
            auto* map = materialize(bitcast(source.value, ptrTy), ptrTy);
            if (expr.op == ast::MapOp::Length) {
                auto* length = callRt("agn_rt_map_length", i64Ty, {ptrTy}, {map});
                return TypedValue{materialize(length, i64Ty), Type{TypeKind::I64}};
            }
            Type result = source.type;
            const char* function = "agn_rt_map_clone";
            if (expr.op == ast::MapOp::Keys) {
                result = Type{TypeKind::Vec};
                result.pointee = source.type.keyType;
                function = "agn_rt_map_keys";
            }
            auto* made = callRt(function, ptrTy, {ptrTy, i64Ty}, {map, keyKind(*source.type.keyType)});
            return TypedValue{materialize(made, ptrTy), result};
        }
        if (expr.op == ast::MapOp::Has) {
            auto source = genExpr(*expr.map);
            auto* map = materialize(bitcast(source.value, ptrTy), ptrTy);
            auto* slot = mapKey(*expr.key, *source.type.keyType);
            auto* found = materialize(callRt("agn_rt_map_has", i64Ty, {ptrTy, ptrTy, i64Ty},
                                             {map, slot, keyKind(*source.type.keyType)}),
                                      i64Ty);
            auto* present = gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_NE, found, constI64(0));
            return TypedValue{materialize(present, boolTy), Type{TypeKind::Bool}};
        }
        std::optional<TypedValue> value;
        if (expr.value) {
            auto given = genExpr(*expr.value);
            value = TypedValue{materialize(given.value, gcc_jit_rvalue_get_type(given.value)), given.type};
        }
        auto place = genAddress(*expr.map);
        auto* address = materialize(bitcast(place.value, ptrTy), ptrTy);
        Type mapType = *place.type.pointee;
        Type element = *mapType.pointee;
        if (expr.op == ast::MapOp::Clear) {
            emitDrop(address, mapType);
            auto* typed = bitcast(address, gcc_jit_type_get_pointer(ptrTy));
            gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_rvalue_dereference(typed, loc),
                                         gcc_jit_context_null(ctxt, ptrTy));
            return nothing;
        }
        if (expr.op == ast::MapOp::Set) {
            auto* stored = materialize(coerceValue(*value, element), gccType(element));
            auto* key = mapKey(*expr.key, *mapType.keyType);
            auto* slot = materialize(callRt("agn_rt_map_insert", ptrTy, {ptrTy, ptrTy, i64Ty, i64Ty},
                                            {address, key, keyKind(*mapType.keyType), elementSize(element)}),
                                     ptrTy);
            emitDrop(slot, element);
            auto* typed = bitcast(slot, gcc_jit_type_get_pointer(gccType(element)));
            gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_rvalue_dereference(typed, loc), stored);
            return nothing;
        }
        auto* key = mapKey(*expr.key, *mapType.keyType);
        auto* map = materialize(loadFrom(address, ptrTy), ptrTy);
        std::string name = "removed" + std::to_string(tempCounter++);
        auto* removed = gcc_jit_function_new_local(curFn, loc, gccType(element), name.c_str());
        auto* removedAddress = bitcast(gcc_jit_lvalue_get_address(removed, loc), ptrTy);
        callRt("agn_rt_map_remove", voidTy, {ptrTy, ptrTy, i64Ty, ptrTy},
               {map, key, keyKind(*mapType.keyType), removedAddress});
        return TypedValue{gcc_jit_lvalue_as_rvalue(removed), element};
    }

    TypedValue genBox(ast::BoxExpr& expr) {
        auto value = genExpr(*expr.value);
        auto* stored = materialize(value.value, gccType(value.type));
        auto* memory = materialize(callRtAlloc(constI64(long(typeSize(value.type)))), ptrTy);
        auto* typed = bitcast(memory, gcc_jit_type_get_pointer(gccType(value.type)));
        gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_rvalue_dereference(typed, loc), stored);
        Type box{TypeKind::Box};
        box.pointee = std::make_shared<Type>(value.type);
        return TypedValue{memory, box};
    }

    TypedValue boxedAddress(ast::UnboxExpr& expr) {
        auto box = genExpr(*expr.box);
        auto* pointer = materialize(bitcast(box.value, ptrTy), ptrTy);
        callRt("agn_rt_check_box", voidTy, {ptrTy}, {pointer});
        return pointerTo(pointer, *box.type.pointee);
    }

    TypedValue genUnbox(ast::UnboxExpr& expr) {
        if (expr.testEmpty) {
            auto* test = isNull(genExpr(*expr.box).value);
            return TypedValue{materialize(test, boolTy), Type{TypeKind::Bool}};
        }
        auto address = boxedAddress(expr);
        Type type = *address.type.pointee;
        return TypedValue{loadFrom(address.value, gccType(type)), type};
    }

    TypedValue genLogical(ast::BinaryExpr& expr) {
        bool isAnd = expr.op == ast::BinaryOp::And;
        auto* result = gcc_jit_function_new_local(curFn, loc, boolTy, ("logic" + std::to_string(tempCounter++)).c_str());
        auto* left = toCond(genExpr(*expr.left));
        gcc_jit_block_add_assignment(curBlock, loc, result, left);
        auto* rightBB = gcc_jit_function_new_block(curFn, isAnd ? "and_rhs" : "or_rhs");
        auto* doneBB = gcc_jit_function_new_block(curFn, isAnd ? "and_done" : "or_done");
        if (isAnd) endWithConditional(gcc_jit_lvalue_as_rvalue(result), rightBB, doneBB);
        else endWithConditional(gcc_jit_lvalue_as_rvalue(result), doneBB, rightBB);
        switchBlock(rightBB);
        auto* right = toCond(genExpr(*expr.right));
        gcc_jit_block_add_assignment(curBlock, loc, result, right);
        endWithJump(doneBB);
        switchBlock(doneBB);
        return TypedValue{gcc_jit_lvalue_as_rvalue(result), Type{TypeKind::Bool}};
    }

    TypedValue genTemp(ast::TempExpr& expr) {
        auto value = genExpr(*expr.operand);
        if (!needsDrop(value.type)) return value;
        auto* copy = materialize(value.value, gccType(value.type));
        LocalVar slot = allocSlot("temp" + std::to_string(tempCounter++), value.type);
        auto* address = slotAddress(slot);

        auto* savedBlock = curBlock;
        bool savedTerminated = blockTerminated;
        switchBlock(initBlock);
        zeroMemory(address, value.type);
        curBlock = savedBlock;
        blockTerminated = savedTerminated;

        gcc_jit_block_add_assignment(curBlock, loc, accessLocal(slot), copy);
        temps.emplace_back(address, value.type);
        return TypedValue{copy, value.type};
    }

    TypedValue genMove(ast::MoveExpr& expr) {
        auto address = genAddress(*expr.operand);
        Type type = *address.type.pointee;
        auto* value = materialize(loadFrom(address.value, gccType(type)), gccType(type));
        zeroMemory(address.value, type);
        return TypedValue{value, type};
    }

    gcc_jit_block* beginBody(gcc_jit_function* fn) {
        initBlock = gcc_jit_function_new_block(fn, "entry");
        auto* body = gcc_jit_function_new_block(fn, "body");
        switchBlock(body);
        return body;
    }

    void emitDefaultReturn() {
        dropScopesFrom(0);
        if (curIsMain) {
            endWithReturn(gcc_jit_context_new_rvalue_from_int(ctxt, i32Ty, 0));
        } else if (curReturnType.kind == TypeKind::Void) {
            endWithVoidReturn();
        } else if (curReturnType.kind == TypeKind::Struct || curReturnType.kind == TypeKind::Array) {
            auto* tmp = gcc_jit_function_new_local(curFn, loc, gccType(curReturnType), "unreachable_ret");
            zeroMemory(gcc_jit_lvalue_get_address(tmp, loc), curReturnType);
            endWithReturn(gcc_jit_lvalue_as_rvalue(tmp));
        } else if (curReturnType.kind == TypeKind::String || curReturnType.kind == TypeKind::Ptr ||
                   curReturnType.kind == TypeKind::Function) {
            endWithReturn(gcc_jit_context_null(ctxt, gccType(curReturnType)));
        } else if (curReturnType.kind == TypeKind::F64) {
            endWithReturn(gcc_jit_context_new_rvalue_from_double(ctxt, doubleTy, 0.0));
        } else {
            endWithReturn(gcc_jit_context_new_rvalue_from_int(ctxt, gccType(curReturnType), 0));
        }
    }

    unsigned long typeSize(const Type& t) { return parser::Layout(checker).size(t); }

    LocalVar allocSlot(const std::string& name, const Type& type) {
        auto* slot = gcc_jit_function_new_local(curFn, loc, gccType(type), name.c_str());
        return LocalVar{slot, nullptr, type};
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

    void declareStructs() {
        for (auto& [name, fields] : checker.structs()) {
            (void)fields;
            structTypes[name] = gcc_jit_context_new_opaque_struct(ctxt, loc, ("struct_" + name).c_str());
        }
        std::unordered_set<std::string> defined;
        for (auto& [name, fields] : checker.structs()) {
            (void)fields;
            defineStructFields(name, defined);
        }
    }

    void defineStructFields(const std::string& name, std::unordered_set<std::string>& defined) {
        if (!defined.insert(name).second) return;
        std::vector<gcc_jit_field*> gfields;
        for (auto& field : checker.structs().at(name)) defineContainedStructs(field.second, defined);
        parser::Layout layout(checker);
        if (layout.isEnum(name)) {
            Type type{TypeKind::Struct};
            type.structName = name;
            int words = int((layout.size(type) - 8) / 8);
            gfields.push_back(gcc_jit_context_new_field(ctxt, loc, i64Ty, "tag"));
            gfields.push_back(gcc_jit_context_new_field(ctxt, loc, arrayType(i64Ty, words), "data"));
        } else {
            for (auto& field : checker.structs().at(name)) {
                gfields.push_back(gcc_jit_context_new_field(ctxt, loc, gccType(field.second), field.first.c_str()));
            }
        }
        gcc_jit_struct_set_fields(structTypes[name], loc, int(gfields.size()), gfields.data());
    }

    gcc_jit_lvalue* fieldPlace(gcc_jit_rvalue* base, const std::string& structName, size_t field) {
        parser::Layout layout(checker);
        Type structType{TypeKind::Struct};
        structType.structName = structName;
        if (!layout.isEnum(structName)) {
            auto* typed = bitcast(base, gcc_jit_type_get_pointer(gccType(structType)));
            return gcc_jit_rvalue_dereference_field(typed, loc, gcc_jit_struct_get_field(structTypes.at(structName), int(field)));
        }
        auto* bytes = bitcast(base, gcc_jit_type_get_pointer(u8Ty));
        auto* byte = gcc_jit_context_new_array_access(ctxt, loc, bytes, constI64(long(layout.fieldOffset(structName, field))));
        Type fieldType = checker.structs().at(structName)[field].second;
        auto* typed = bitcast(gcc_jit_lvalue_get_address(byte, loc), gcc_jit_type_get_pointer(gccType(fieldType)));
        return gcc_jit_rvalue_dereference(typed, loc);
    }

    gcc_jit_rvalue* fieldAddress(gcc_jit_rvalue* base, const std::string& structName, size_t field) {
        return bitcast(gcc_jit_lvalue_get_address(fieldPlace(base, structName, field), loc), ptrTy);
    }

    template <typename Body>
    void forEachVariant(gcc_jit_rvalue* base, const Type& type, Body body) {
        parser::Layout layout(checker);
        auto& fields = checker.structs().at(type.structName);
        auto* tag = materialize(gcc_jit_lvalue_as_rvalue(fieldPlace(base, type.structName, 0)), i64Ty);
        auto* doneBB = gcc_jit_function_new_block(curFn, "variants_done");
        for (size_t variant = 0; variant < layout.variantCount(type.structName); variant++) {
            std::vector<size_t> members;
            for (size_t i = 1; i < fields.size(); i++) {
                if (layout.fieldVariant(type.structName, i) == variant) members.push_back(i);
            }
            auto* thisBB = gcc_jit_function_new_block(curFn, "variant");
            auto* nextBB = gcc_jit_function_new_block(curFn, "variant_next");
            auto* same = gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_EQ, tag, constI64(long(variant)));
            endWithConditional(same, thisBB, nextBB);
            switchBlock(thisBB);
            body(members);
            endWithJump(doneBB);
            switchBlock(nextBB);
        }
        endWithJump(doneBB);
        switchBlock(doneBB);
    }

    void defineContainedStructs(const Type& type, std::unordered_set<std::string>& defined) {
        if (type.kind == TypeKind::Struct) defineStructFields(type.structName, defined);
        if (type.kind == TypeKind::Array) defineContainedStructs(*type.elementType, defined);
    }

    gcc_jit_rvalue* getStringLiteral(const std::string& s) {
        auto it = stringLiterals.find(s);
        if (it != stringLiterals.end()) return it->second;
        std::string block(16, '\0');
        block[8] = 4;
        block += s;
        block += '\0';
        std::string name = "agn_str_" + std::to_string(tempCounter++);
        auto* type = gcc_jit_context_new_array_type(ctxt, loc, u8Ty, int(block.size()));
        auto* global = gcc_jit_context_new_global(ctxt, loc, GCC_JIT_GLOBAL_INTERNAL, type, name.c_str());
        gcc_jit_global_set_initializer(global, block.data(), block.size());
        auto* bytes = gcc_jit_context_new_array_access(
            ctxt, loc, gcc_jit_lvalue_as_rvalue(global), gcc_jit_context_new_rvalue_from_int(ctxt, i64Ty, 16));
        auto* cast = bitcast(gcc_jit_lvalue_get_address(bytes, loc), ptrTy);
        stringLiterals[s] = cast;
        return cast;
    }

    void addParam(std::vector<gcc_jit_param*>& params, const FunctionSignature& sig, size_t i) {
        auto* type = sig.passedByReference(i) ? ptrTy : gccType(sig.params[i].second);
        params.push_back(gcc_jit_context_new_param(ctxt, loc, type, "p"));
    }

    gcc_jit_type* fnReturnType(const FunctionSignature& sig) { return gccType(sig.returnType); }

    static bool isStub(const ast::Function& f) { return f.module == "stdio" || f.module == "os"; }

    void declareFunctions(ast::Program& program) {
        for (auto& f : program.functions) {
            if (isStub(f)) continue;
            std::string key = ast::functionKey(f);
            auto& sig = checker.functions().at(key);
            if (f.name == "main" && !f.receiver) {
                auto* fn = gcc_jit_context_new_function(ctxt, loc, GCC_JIT_FUNCTION_EXPORTED, i32Ty, "main", 0,
                                                          nullptr, 0);
                functionTable[key] = fn;
                continue;
            }
            std::vector<gcc_jit_param*> params;
            params.push_back(gcc_jit_context_new_param(ctxt, loc, ptrTy, "env"));
            for (size_t i = 0; i < sig.params.size(); i++) addParam(params, sig, i);
            auto* fn = gcc_jit_context_new_function(ctxt, loc, GCC_JIT_FUNCTION_INTERNAL, fnReturnType(sig),
                                                      mangleName(key).c_str(), int(params.size()), params.data(), 0);
            functionTable[key] = fn;
        }
    }

    void defineAllFunctionBodies(ast::Program& program) {
        for (auto& f : program.functions) {
            if (!isStub(f)) defineFunction(f);
        }
    }

    void defineExtern(ast::Function& f) {
        std::string key = ast::functionKey(f);
        auto& sig = checker.functions().at(key);
        gcc_jit_function* wrapper = functionTable.at(key);
        auto isNarrow = [](const Type& type) {
            return type.kind == TypeKind::I8 || type.kind == TypeKind::U8 || type.kind == TypeKind::Bool;
        };
        std::vector<gcc_jit_param*> params;
        for (auto& [paramName, type] : sig.params) {
            params.push_back(gcc_jit_context_new_param(ctxt, loc, isNarrow(type) ? i32Ty : gccType(type),
                                                       paramName.c_str()));
        }
        auto* external = gcc_jit_context_new_function(ctxt, loc, GCC_JIT_FUNCTION_IMPORTED, fnReturnType(sig),
                                                      ast::nativeSymbol(f).c_str(), int(params.size()),
                                                      params.data(), 0);
        std::vector<gcc_jit_rvalue*> args;
        for (size_t i = 0; i < sig.params.size(); i++) {
            auto* arg = gcc_jit_param_as_rvalue(gcc_jit_function_get_param(wrapper, int(i) + 1));
            if (isNarrow(sig.params[i].second)) arg = gcc_jit_context_new_cast(ctxt, loc, arg, i32Ty);
            args.push_back(arg);
        }
        auto* call = gcc_jit_context_new_call(ctxt, loc, external, int(args.size()), args.data());
        auto* block = gcc_jit_function_new_block(wrapper, "entry");
        if (sig.returnType.kind == TypeKind::Void) {
            gcc_jit_block_add_eval(block, loc, call);
            gcc_jit_block_end_with_void_return(block, loc);
        } else {
            gcc_jit_block_end_with_return(block, loc, call);
        }
    }

    void defineFunction(ast::Function& f) {
        if (f.isExtern) {
            defineExtern(f);
            return;
        }
        std::string key = ast::functionKey(f);
        gcc_jit_function* fn = functionTable.at(key);
        bool isMain = (f.name == "main" && !f.receiver);
        auto& sig = checker.functions().at(key);

        auto* savedFn = curFn;
        auto* savedBlock = curBlock;
        bool savedTerminated = blockTerminated;
        auto* savedEnv = curEnv;
        Type savedRet = curReturnType;
        bool savedIsMain = curIsMain;
        auto savedDrops = std::move(dropScopes);
        auto savedTemps = std::move(temps);
        auto savedLoopDrops = std::move(loopDropDepths);
        auto* savedInit = initBlock;
        dropScopes.assign(1, {});
        temps.clear();
        loopDropDepths.clear();
        auto savedLocals = std::move(locals);

        locals.clear();
        curFn = fn;
        curReturnType = sig.returnType;
        curIsMain = isMain;

        gcc_jit_block* bodyBlock = beginBody(fn);

        int argIndex = 0;
        if (isMain) {
            curEnv = nullptr;
        } else if (f.receiver) {
            auto* recvParam = gcc_jit_function_get_param(fn, argIndex++);
            auto* recvPtr = bitcast(gcc_jit_param_as_rvalue(recvParam),
                                     gcc_jit_type_get_pointer(gccType(sig.receiver->second)));
            locals[f.receiver->name] = LocalVar{nullptr, recvPtr, sig.receiver->second};
            curEnv = nullptr;
        } else {
            auto* envParam = gcc_jit_function_get_param(fn, argIndex++);
            curEnv = gcc_jit_param_as_rvalue(envParam);
        }

        if (f.receiver && f.receiver->mode == ast::ParamMode::Own) {
            auto& receiver = locals.at(f.receiver->name);
            LocalVar copy = allocSlot(f.receiver->name, receiver.type);
            gcc_jit_block_add_assignment(curBlock, loc, accessLocal(copy),
                                          gcc_jit_lvalue_as_rvalue(accessLocal(receiver)));
            if (needsDrop(receiver.type)) zeroMemory(slotAddress(receiver), receiver.type);
            ownSlot(copy, receiver.type);
            receiver = copy;
        }

        for (size_t i = 0; i < f.params.size(); i++) {
            auto& p = f.params[i];
            auto* param = gcc_jit_function_get_param(fn, argIndex++);
            Type pType = checker.resolveTypeString(p.type);
            if (sig.passedByReference(i)) {
                auto* pointer = bitcast(gcc_jit_param_as_rvalue(param), gcc_jit_type_get_pointer(gccType(pType)));
                locals[p.name] = LocalVar{nullptr, pointer, pType};
                continue;
            }
            LocalVar slot = allocSlot(p.name, pType);
            gcc_jit_block_add_assignment(curBlock, loc, accessLocal(slot), gcc_jit_param_as_rvalue(param));
            locals[p.name] = slot;
            if (p.mode == ast::ParamMode::Own) ownSlot(slot, pType);
        }

        for (auto& stmt : f.body) genStatement(stmt);
        if (!blockTerminated) emitDefaultReturn();
        gcc_jit_block_end_with_jump(initBlock, loc, bodyBlock);

        curFn = savedFn;
        curBlock = savedBlock;
        blockTerminated = savedTerminated;
        curEnv = savedEnv;
        curReturnType = savedRet;
        curIsMain = savedIsMain;
        dropScopes = std::move(savedDrops);
        temps = std::move(savedTemps);
        loopDropDepths = std::move(savedLoopDrops);
        initBlock = savedInit;
        locals = std::move(savedLocals);
    }

    TypedValue genFunctionLiteral(ast::FunctionLiteralExpr& lit) {
        struct CapInfo { std::string name; Type type; gcc_jit_rvalue* addr; };
        std::vector<CapInfo> caps;
        for (auto& name : lit.capturedVars) {
            auto& lv = locals.at(name);
            gcc_jit_rvalue* addr = lv.directSlot ? gcc_jit_lvalue_get_address(lv.directSlot, loc) : lv.heapAddr;
            caps.push_back(CapInfo{name, lv.type, bitcast(addr, ptrTy)});
        }

        if (lit.byValue) {
            for (auto& cap : caps) {
                auto* size = constI64(long(typeSize(cap.type)));
                auto* box = materialize(callRtAlloc(size), ptrTy);
                callRt("agn_rt_memcpy", voidTy, {ptrTy, ptrTy, i64Ty}, {box, cap.addr, size});
                if (needsDrop(cap.type)) zeroMemory(cap.addr, cap.type);
                cap.addr = box;
            }
        }

        std::vector<Type> paramTypes;
        for (auto& p : lit.params) paramTypes.push_back(checker.resolveTypeString(p.type));
        Type retType = checker.resolveTypeString(lit.returnType);

        std::string fnName = "agn_closure_" + std::to_string(closureCounter++);
        std::vector<gcc_jit_param*> params;
        params.push_back(gcc_jit_context_new_param(ctxt, loc, ptrTy, "env"));
        for (size_t i = 0; i < lit.params.size(); i++) {
            params.push_back(gcc_jit_context_new_param(ctxt, loc, gccType(paramTypes[i]), lit.params[i].name.c_str()));
        }
        auto* fn = gcc_jit_context_new_function(ctxt, loc, GCC_JIT_FUNCTION_INTERNAL, gccType(retType),
                                                  fnName.c_str(), int(params.size()), params.data(), 0);

        auto* savedFn = curFn;
        auto* savedBlock = curBlock;
        bool savedTerminated = blockTerminated;
        auto* savedEnv = curEnv;
        Type savedRet = curReturnType;
        bool savedIsMain = curIsMain;
        auto savedDrops = std::move(dropScopes);
        auto savedTemps = std::move(temps);
        auto savedLoopDrops = std::move(loopDropDepths);
        auto* savedInit = initBlock;
        dropScopes.assign(1, {});
        temps.clear();
        loopDropDepths.clear();
        auto savedLocals = std::move(locals);

        locals.clear();
        curFn = fn;
        curReturnType = retType;
        curIsMain = false;

        gcc_jit_block* bodyBlock = beginBody(fn);

        auto* envParam = gcc_jit_function_get_param(fn, 0);
        curEnv = gcc_jit_param_as_rvalue(envParam);

        for (size_t i = 0; i < caps.size(); i++) {
            auto* slotArr = bitcast(curEnv, gcc_jit_type_get_pointer(ptrTy));
            auto* elemLv = gcc_jit_context_new_array_access(ctxt, loc, slotArr, constI64(long(i + 2)));
            auto* rawAddr = materialize(gcc_jit_lvalue_as_rvalue(elemLv), ptrTy);
            auto* typedAddr = bitcast(rawAddr, gcc_jit_type_get_pointer(gccType(caps[i].type)));
            locals[caps[i].name] = LocalVar{nullptr, typedAddr, caps[i].type};
        }
        for (size_t i = 0; i < lit.params.size(); i++) {
            auto* param = gcc_jit_function_get_param(fn, int(i + 1));
            LocalVar slot = allocSlot(lit.params[i].name, paramTypes[i]);
            gcc_jit_block_add_assignment(curBlock, loc, accessLocal(slot), gcc_jit_param_as_rvalue(param));
            locals[lit.params[i].name] = slot;
        }

        for (auto& stmt : lit.body) genStatement(stmt);
        if (!blockTerminated) emitDefaultReturn();
        gcc_jit_block_end_with_jump(initBlock, loc, bodyBlock);

        curFn = savedFn;
        curBlock = savedBlock;
        blockTerminated = savedTerminated;
        curEnv = savedEnv;
        curReturnType = savedRet;
        curIsMain = savedIsMain;
        dropScopes = std::move(savedDrops);
        temps = std::move(savedTemps);
        loopDropDepths = std::move(savedLoopDrops);
        initBlock = savedInit;
        locals = std::move(savedLocals);

        unsigned long totalSlots = 2 + caps.size();
        gcc_jit_rvalue* obj = materialize(callRtAlloc(constI64(long(totalSlots * 8))), ptrTy);
        auto* objArr = bitcast(obj, gcc_jit_type_get_pointer(ptrTy));
        auto* codeSlot = gcc_jit_context_new_array_access(ctxt, loc, objArr, constI64(0));
        gcc_jit_rvalue* codePtr = bitcast(gcc_jit_function_get_address(fn, loc), ptrTy);
        gcc_jit_block_add_assignment(curBlock, loc, codeSlot, codePtr);
        gcc_jit_rvalue* dropper = gcc_jit_context_null(ctxt, ptrTy);
        if (lit.byValue) {
            std::vector<Type> captured;
            for (auto& cap : caps) captured.push_back(cap.type);
            dropper = bitcast(gcc_jit_function_get_address(closureDropFunction(captured), loc), ptrTy);
        }
        gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_context_new_array_access(ctxt, loc, objArr, constI64(1)),
                                     dropper);
        for (size_t i = 0; i < caps.size(); i++) {
            auto* slotN = gcc_jit_context_new_array_access(ctxt, loc, objArr, constI64(long(i + 2)));
            gcc_jit_block_add_assignment(curBlock, loc, slotN, caps[i].addr);
        }

        Type fnValType;
        fnValType.kind = TypeKind::Function;
        fnValType.paramTypes = paramTypes;
        fnValType.returnType = std::make_shared<Type>(retType);
        return TypedValue{obj, fnValType};
    }

    TypedValue wrapNamedFunctionAsValue(const std::string& name, const FunctionSignature& sig) {
        gcc_jit_function* fn = functionTable.at(name);
        gcc_jit_rvalue* obj = materialize(callRtAlloc(constI64(16)), ptrTy);
        auto* objArr = bitcast(obj, gcc_jit_type_get_pointer(ptrTy));
        gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_context_new_array_access(ctxt, loc, objArr, constI64(1)),
                                     gcc_jit_context_null(ctxt, ptrTy));
        auto* codeSlot = gcc_jit_context_new_array_access(ctxt, loc, objArr, constI64(0));
        gcc_jit_block_add_assignment(curBlock, loc, codeSlot, bitcast(gcc_jit_function_get_address(fn, loc), ptrTy));
        Type t;
        t.kind = TypeKind::Function;
        for (auto& p : sig.params) t.paramTypes.push_back(p.second);
        t.returnType = std::make_shared<Type>(sig.returnType);
        return TypedValue{obj, t};
    }

    gcc_jit_rvalue* coerceValue(const TypedValue& v, const Type& target) {
        if (target.kind == TypeKind::Struct || target.kind == TypeKind::Array ||
            target.kind == TypeKind::String || target.kind == TypeKind::Ptr ||
            target.kind == TypeKind::Function || target.kind == TypeKind::Unknown) {
            return v.value;
        }
        if (target.kind == TypeKind::Bool) {
            if (v.type.kind == TypeKind::Bool) return v.value;
            return materialize(gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_NE, v.value,
                                                                gcc_jit_context_new_rvalue_from_int(ctxt, gccType(v.type), 0)),
                                boolTy);
        }
        if (v.type.kind == TypeKind::Bool && isIntKind(target.kind)) {
            return materialize(gcc_jit_context_new_cast(ctxt, loc, v.value, gccType(target)), gccType(target));
        }
        if (target.kind == TypeKind::F64) {
            if (v.type.kind == TypeKind::F64) return v.value;
            if (isIntKind(v.type.kind) || v.type.kind == TypeKind::Bool) {
                return materialize(gcc_jit_context_new_cast(ctxt, loc, v.value, doubleTy), doubleTy);
            }
            return v.value;
        }
        if (isIntKind(target.kind) && v.type.kind == TypeKind::F64) {
            return materialize(gcc_jit_context_new_cast(ctxt, loc, v.value, gccType(target)), gccType(target));
        }
        if (isIntKind(target.kind) && isIntKind(v.type.kind)) {
            if (gccType(v.type) == gccType(target)) return v.value;
            return materialize(gcc_jit_context_new_cast(ctxt, loc, v.value, gccType(target)), gccType(target));
        }
        return v.value;
    }

    gcc_jit_rvalue* castValue(const TypedValue& v, const Type& target) {
        bool fromAddress = v.type.kind == TypeKind::Ptr || v.type.kind == TypeKind::String;
        bool toAddress = target.kind == TypeKind::Ptr || target.kind == TypeKind::String;
        if (fromAddress && toAddress) return v.value;
        if (fromAddress) return coerceValue({bitcast(v.value, i64Ty), Type{TypeKind::I64}}, target);
        if (toAddress) return bitcast(toI64(v), ptrTy);
        return coerceValue(v, target);
    }

    gcc_jit_rvalue* toCond(const TypedValue& v) {
        if (v.type.kind == TypeKind::Bool) return v.value;
        return materialize(gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_NE, v.value,
                                                            gcc_jit_context_new_rvalue_from_int(ctxt, gccType(v.type), 0)),
                            boolTy);
    }

    gcc_jit_rvalue* toI64(const TypedValue& v) {
        if (v.type.kind == TypeKind::F64) {
            return materialize(gcc_jit_context_new_cast(ctxt, loc, v.value, i64Ty), i64Ty);
        }
        if (!isIntKind(v.type.kind) && v.type.kind != TypeKind::Bool) return v.value;
        if (gccType(v.type) == i64Ty) return v.value;
        return materialize(gcc_jit_context_new_cast(ctxt, loc, v.value, i64Ty), i64Ty);
    }

    std::pair<gcc_jit_rvalue*, gcc_jit_rvalue*> bufferParts(const TypedValue& slice) {
        auto* structGcc = structTypes.at(slice.type.structName);
        auto* data = gcc_jit_rvalue_access_field(slice.value, loc, gcc_jit_struct_get_field(structGcc, 0));
        auto* length = gcc_jit_rvalue_access_field(slice.value, loc, gcc_jit_struct_get_field(structGcc, 1));
        return {bitcast(data, ptrTy), length};
    }

    TypedValue genStdioCall(const std::string& member, std::vector<ast::Expression>& args) {
        if (member == "Print" || member == "Println") {
            auto val = genExpr(args[0]);
            if (val.type.kind == TypeKind::String) {
                callRt(member == "Println" ? "agn_rt_println_str" : "agn_rt_print_str", voidTy, {ptrTy}, {val.value});
            } else if (val.type.isFloat()) {
                callRt(member == "Println" ? "agn_rt_println_float" : "agn_rt_print_float", voidTy, {doubleTy},
                       {coerceValue(val, Type{TypeKind::F64})});
            } else {
                callRt(member == "Println" ? "agn_rt_println_int" : "agn_rt_print_int", voidTy, {i64Ty}, {toI64(val)});
            }
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        if (member == "PrintStr") {
            callRt("agn_rt_print_str", voidTy, {ptrTy}, {genExpr(args[0]).value});
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        if (member == "PrintlnStr") {
            callRt("agn_rt_println_str", voidTy, {ptrTy}, {genExpr(args[0]).value});
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        if (member == "PrintFloat" || member == "PrintlnFloat") {
            callRt(member == "PrintlnFloat" ? "agn_rt_println_float" : "agn_rt_print_float", voidTy, {doubleTy},
                   {genExpr(args[0]).value});
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        if (member == "PrintBool" || member == "PrintlnBool") {
            callRt(member == "PrintlnBool" ? "agn_rt_println_bool" : "agn_rt_print_bool", voidTy, {i64Ty},
                   {toI64(genExpr(args[0]))});
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        if (member == "PrintChar") {
            callRt("agn_rt_print_char", voidTy, {i64Ty}, {toI64(genExpr(args[0]))});
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        if (member == "ReadInt") {
            return TypedValue{callRt("agn_rt_read_int", i64Ty, {}, {}), Type{TypeKind::I64}};
        }
        if (member == "ReadChar") {
            return TypedValue{callRt("agn_rt_read_char", i64Ty, {}, {}), Type{TypeKind::I64}};
        }
        if (member == "ReadLine") {
            auto buffer = bufferParts(genExpr(args[0]));
            return TypedValue{callRt("agn_rt_read_line", i64Ty, {ptrTy, i64Ty}, {buffer.first, buffer.second}),
                              Type{TypeKind::I64}};
        }
        if (member == "Flush") {
            callRt("agn_rt_flush", voidTy, {}, {});
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        return TypedValue{constI64(0), Type{TypeKind::Unknown}};
    }

    TypedValue wrapOptionInt(gcc_jit_rvalue* rawValue, const std::string& qualifiedFnName) {
        Type retType = checker.functions().at(qualifiedFnName).returnType;
        auto* structGcc = structTypes.at(retType.structName);
        auto* tmp = gcc_jit_function_new_local(curFn, loc, gcc_jit_struct_as_type(structGcc), "opt_wrap");
        auto* someFlag = gcc_jit_context_new_comparison(ctxt, loc, GCC_JIT_COMPARISON_GE, rawValue, constI64(0));
        auto* someField = gcc_jit_struct_get_field(structGcc, 0);
        auto* valueField = gcc_jit_struct_get_field(structGcc, 1);
        gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_lvalue_access_field(tmp, loc, someField), someFlag);
        gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_lvalue_access_field(tmp, loc, valueField), rawValue);
        return TypedValue{gcc_jit_lvalue_as_rvalue(tmp), retType};
    }

    TypedValue genStringCall(const std::string& member, std::vector<ast::Expression>& args) {
        if (member == "len") {
            return TypedValue{callRt("agn_rt_strlen", i64Ty, {ptrTy}, {genExpr(args[0]).value}), Type{TypeKind::I64}};
        }
        if (member == "compare") {
            return TypedValue{callRt("agn_rt_strcmp", i64Ty, {ptrTy, ptrTy},
                                      {genExpr(args[0]).value, genExpr(args[1]).value}),
                               Type{TypeKind::I64}};
        }
        if (member == "concat") {
            auto s1 = genExpr(args[0]).value;
            auto s2 = genExpr(args[1]).value;
            return genConcatValues(s1, s2);
        }
        if (member == "indexOf") {
            return wrapOptionInt(callRt("agn_rt_index_of", i64Ty, {ptrTy, ptrTy},
                                         {genExpr(args[0]).value, genExpr(args[1]).value}),
                                  "string.indexOf");
        }
        if (member == "contains") {
            auto* call = callRt("agn_rt_contains", i64Ty, {ptrTy, ptrTy},
                                 {genExpr(args[0]).value, genExpr(args[1]).value});
            return TypedValue{coerceValue({call, Type{TypeKind::I64}}, Type{TypeKind::Bool}), Type{TypeKind::Bool}};
        }
        if (member == "startsWith") {
            auto* call = callRt("agn_rt_starts_with", i64Ty, {ptrTy, ptrTy},
                                 {genExpr(args[0]).value, genExpr(args[1]).value});
            return TypedValue{coerceValue({call, Type{TypeKind::I64}}, Type{TypeKind::Bool}), Type{TypeKind::Bool}};
        }
        if (member == "endsWith") {
            auto* call = callRt("agn_rt_ends_with", i64Ty, {ptrTy, ptrTy},
                                 {genExpr(args[0]).value, genExpr(args[1]).value});
            return TypedValue{coerceValue({call, Type{TypeKind::I64}}, Type{TypeKind::Bool}), Type{TypeKind::Bool}};
        }
        if (member == "charAt") {
            return wrapOptionInt(callRt("agn_rt_char_at", i64Ty, {ptrTy, i64Ty},
                                         {genExpr(args[0]).value, toI64(genExpr(args[1]))}),
                                  "string.charAt");
        }
        if (member == "substr") {
            return TypedValue{callRt("agn_rt_substr", ptrTy, {ptrTy, i64Ty, i64Ty},
                                      {genExpr(args[0]).value, toI64(genExpr(args[1])), toI64(genExpr(args[2]))}),
                               Type{TypeKind::String}};
        }
        if (member == "toUpper") {
            return TypedValue{callRt("agn_rt_to_upper", ptrTy, {ptrTy}, {genExpr(args[0]).value}),
                               Type{TypeKind::String}};
        }
        if (member == "toLower") {
            return TypedValue{callRt("agn_rt_to_lower", ptrTy, {ptrTy}, {genExpr(args[0]).value}),
                               Type{TypeKind::String}};
        }
        return TypedValue{constI64(0), Type{TypeKind::Unknown}};
    }

    TypedValue genOsCall(const std::string& member, std::vector<ast::Expression>& args) {
        if (member == "ArgCount") {
            return TypedValue{callRt("agn_rt_argc", i64Ty, {}, {}), Type{TypeKind::I64}};
        }
        if (member == "Arg") {
            return TypedValue{callRt("agn_rt_argv", ptrTy, {i64Ty}, {toI64(genExpr(args[0]))}), Type{TypeKind::String}};
        }
        if (member == "OpenRead") {
            return wrapOptionInt(callRt("agn_rt_open_read", i64Ty, {ptrTy}, {genExpr(args[0]).value}), "os.OpenRead");
        }
        if (member == "OpenCreate") {
            return wrapOptionInt(callRt("agn_rt_open_create", i64Ty, {ptrTy}, {genExpr(args[0]).value}),
                                  "os.OpenCreate");
        }
        if (member == "Close") {
            return TypedValue{callRt("agn_rt_close", i64Ty, {i64Ty}, {toI64(genExpr(args[0]))}), Type{TypeKind::I64}};
        }
        if (member == "ReadFd") {
            auto* fd = toI64(genExpr(args[0]));
            auto buffer = bufferParts(genExpr(args[1]));
            return wrapOptionInt(callRt("agn_rt_read_fd", i64Ty, {i64Ty, ptrTy, i64Ty},
                                         {fd, buffer.first, buffer.second}),
                                  "os.ReadFd");
        }
        if (member == "WriteFd") {
            auto* data = genExpr(args[1]).value;
            auto* len = callRt("agn_rt_strlen", i64Ty, {ptrTy}, {data});
            return wrapOptionInt(
                callRt("agn_rt_write_fd", i64Ty, {i64Ty, ptrTy, i64Ty}, {toI64(genExpr(args[0])), data, len}),
                "os.WriteFd");
        }
        if (member == "Exit") {
            callRt("agn_rt_exit", voidTy, {i64Ty}, {toI64(genExpr(args[0]))});
            emitDefaultReturn();
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        return TypedValue{constI64(0), Type{TypeKind::Unknown}};
    }

    TypedValue genConcatValues(gcc_jit_rvalue* s1, gcc_jit_rvalue* s2) {
        auto* len1 = callRt("agn_rt_strlen", i64Ty, {ptrTy}, {s1});
        auto* len2 = callRt("agn_rt_strlen", i64Ty, {ptrTy}, {s2});
        auto* total = materialize(gcc_jit_context_new_binary_op(ctxt, loc, GCC_JIT_BINARY_OP_PLUS, i64Ty,
                                       gcc_jit_context_new_binary_op(ctxt, loc, GCC_JIT_BINARY_OP_PLUS, i64Ty, len1, len2),
                                       constI64(1)),
                                   i64Ty);
        auto* buf = callRtAlloc(total);
        callRt("agn_rt_memcpy", voidTy, {ptrTy, ptrTy, i64Ty}, {buf, s1, len1});
        auto* tailAddr = materialize(
            gcc_jit_lvalue_get_address(gcc_jit_context_new_array_access(ctxt, loc, bitcast(buf, ptrTy), len1), loc), ptrTy);
        callRt("agn_rt_memcpy", voidTy, {ptrTy, ptrTy, i64Ty}, {tailAddr, s2, len2});
        auto* totalLen = materialize(gcc_jit_context_new_binary_op(ctxt, loc, GCC_JIT_BINARY_OP_PLUS, i64Ty, len1, len2), i64Ty);
        auto* endLv = gcc_jit_context_new_array_access(ctxt, loc, bitcast(buf, ptrTy), totalLen);
        gcc_jit_block_add_assignment(curBlock, loc, endLv, gcc_jit_context_new_rvalue_from_int(ctxt, u8Ty, 0));
        return TypedValue{buf, Type{TypeKind::String}};
    }

    TypedValue genTemplateString(ast::TemplateStringExpr& tmpl) {
        struct Piece {
            gcc_jit_rvalue* value;
            gcc_jit_rvalue* len;
            long width = 0;
            bool padZero = false, hex = false, upper = false;
            bool isFloat = false, isUnsigned = false;
            long precision = 6;
        };
        std::vector<Piece> pieces;
        gcc_jit_rvalue* total = constI64(1);
        auto add = [&](gcc_jit_rvalue* a, gcc_jit_rvalue* b) {
            return gcc_jit_context_new_binary_op(ctxt, loc, GCC_JIT_BINARY_OP_PLUS, i64Ty, a, b);
        };

        for (auto& part : tmpl.parts) {
            if (auto* lit = std::get_if<ast::TemplateLiteralPart>(&part)) {
                auto* len = constI64(long(lit->text.size()));
                pieces.push_back(Piece{getStringLiteral(lit->text), len});
                total = add(total, len);
                continue;
            }
            auto* e = std::get_if<ast::TemplateExprPart>(&part);
            auto val = genExpr(*e->expr);
            if (val.type.kind == TypeKind::String) {
                auto* str = materialize(val.value, ptrTy);
                auto* len = callRt("agn_rt_strlen", i64Ty, {ptrTy}, {str});
                pieces.push_back(Piece{str, len});
                total = add(total, len);
                continue;
            }

            if (val.type.kind == TypeKind::Bool) {
                auto* slot = gcc_jit_function_new_local(curFn, loc, ptrTy, ("flag" + std::to_string(tempCounter++)).c_str());
                auto* test = materialize(toCond(val), boolTy);
                auto* yesBB = gcc_jit_function_new_block(curFn, "yes");
                auto* noBB = gcc_jit_function_new_block(curFn, "no");
                auto* doneBB = gcc_jit_function_new_block(curFn, "done");
                endWithConditional(test, yesBB, noBB);
                switchBlock(yesBB);
                gcc_jit_block_add_assignment(curBlock, loc, slot, bitcast(getStringLiteral("true"), ptrTy));
                endWithJump(doneBB);
                switchBlock(noBB);
                gcc_jit_block_add_assignment(curBlock, loc, slot, bitcast(getStringLiteral("false"), ptrTy));
                endWithJump(doneBB);
                switchBlock(doneBB);
                auto* text = gcc_jit_lvalue_as_rvalue(slot);
                auto* len = callRt("agn_rt_strlen", i64Ty, {ptrTy}, {text});
                pieces.push_back(Piece{text, len});
                total = add(total, len);
                continue;
            }
            if (val.type.kind == TypeKind::F64) {
                Piece piece{materialize(val.value, doubleTy), nullptr};
                piece.isFloat = true;
                if (e->format && e->format->precision) piece.precision = long(*e->format->precision);
                total = add(total, constI64(48 + piece.precision));
                pieces.push_back(piece);
                continue;
            }

            Piece piece{materialize(toI64(val), i64Ty), nullptr};
            piece.isUnsigned = val.type.kind == TypeKind::U64;
            if (e->format) {
                piece.width = long(e->format->width.value_or(0));
                piece.padZero = e->format->padding == '0';
                piece.hex = e->format->formatType == ast::FormatType::Hex || e->format->formatType == ast::FormatType::HexUpper;
                piece.upper = e->format->formatType == ast::FormatType::HexUpper;
            }
            long maxDigits = piece.hex ? 16 : 20;
            total = add(total, constI64(std::max(piece.width, maxDigits)));
            pieces.push_back(piece);
        }

        auto* buf = callRtAlloc(total);
        auto* posSlot = gcc_jit_function_new_local(curFn, loc, i64Ty, "tmplpos");
        gcc_jit_block_add_assignment(curBlock, loc, posSlot, constI64(0));
        for (auto& piece : pieces) {
            auto* pos = gcc_jit_lvalue_as_rvalue(posSlot);
            auto* dest = materialize(
                gcc_jit_lvalue_get_address(gcc_jit_context_new_array_access(ctxt, loc, bitcast(buf, ptrTy), pos), loc), ptrTy);
            gcc_jit_rvalue* written = piece.len;
            if (piece.len) {
                callRt("agn_rt_memcpy", voidTy, {ptrTy, ptrTy, i64Ty}, {dest, piece.value, piece.len});
            } else if (piece.isFloat) {
                written = callRt("agn_rt_format_float", i64Ty, {ptrTy, doubleTy, i64Ty},
                                  {dest, piece.value, constI64(piece.precision)});
            } else if (piece.hex) {
                written = callRt("agn_rt_format_hex", i64Ty, {ptrTy, u64Ty, i64Ty, i64Ty, i64Ty},
                                  {dest, gcc_jit_context_new_cast(ctxt, loc, piece.value, u64Ty), constI64(piece.width),
                                   constI64(piece.padZero ? 1 : 0), constI64(piece.upper ? 1 : 0)});
            } else {
                const char* formatter = piece.isUnsigned ? "agn_rt_format_uint" : "agn_rt_format_int";
                written = callRt(formatter, i64Ty, {ptrTy, i64Ty, i64Ty, i64Ty},
                                  {dest, piece.value, constI64(piece.width), constI64(piece.padZero ? 1 : 0)});
            }
            gcc_jit_block_add_assignment(curBlock, loc, posSlot, add(pos, written));
        }

        auto* endLv = gcc_jit_context_new_array_access(ctxt, loc, bitcast(buf, ptrTy), gcc_jit_lvalue_as_rvalue(posSlot));
        gcc_jit_block_add_assignment(curBlock, loc, endLv, gcc_jit_context_new_rvalue_from_int(ctxt, u8Ty, 0));
        return TypedValue{buf, Type{TypeKind::String}};
    }

    TypedValue pointerTo(gcc_jit_rvalue* address, const Type& type) {
        Type pointer{TypeKind::Ptr};
        pointer.pointee = std::make_shared<Type>(type);
        return TypedValue{address, pointer};
    }

    TypedValue genAddress(ast::Expression& expr) {
        if (auto* id = std::get_if<ast::IdentifierExpr>(&expr.node)) {
            auto local = locals.find(id->name);
            if (local != locals.end()) {
                auto* address = gcc_jit_lvalue_get_address(accessLocal(local->second), loc);
                return pointerTo(address, local->second.type);
            }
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
                auto* place = materialize(bitcast(array.value, ptrTy), ptrTy);
                auto* position = materialize(toI64(genExpr(*access->index)), i64Ty);
                auto* vec = materialize(loadFrom(place, ptrTy), ptrTy);
                return pointerTo(vecElement(vec, position, *arrayType.pointee), *arrayType.pointee);
            }
            if (arrayType.kind == TypeKind::Map) {
                auto* place = materialize(bitcast(array.value, ptrTy), ptrTy);
                return pointerTo(mapElement(place, *access->index, arrayType), *arrayType.pointee);
            }
            auto* typed = bitcast(array.value, gcc_jit_type_get_pointer(gccType(arrayType)));
            auto* base = materialize(typed, gcc_jit_type_get_pointer(gccType(arrayType)));
            auto* index = checkedIndex(genExpr(*access->index), arrayType.arraySize);
            auto* element = gcc_jit_context_new_array_access(
                ctxt, loc, gcc_jit_lvalue_as_rvalue(gcc_jit_rvalue_dereference(base, loc)), index);
            return pointerTo(bitcast(gcc_jit_lvalue_get_address(element, loc), ptrTy), *arrayType.elementType);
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
        std::string name = "arraylit" + std::to_string(tempCounter++);
        auto* slot = gcc_jit_function_new_local(curFn, loc, gccType(array), name.c_str());
        for (size_t i = 0; i < expr.elements.size(); i++) {
            auto converted = coerceValue(genExpr(expr.elements[i]), *array.elementType);
            auto* value = materialize(converted, gccType(*array.elementType));
            auto* element = gcc_jit_context_new_array_access(ctxt, loc, gcc_jit_lvalue_as_rvalue(slot),
                                                             constI64(long(i)));
            gcc_jit_block_add_assignment(curBlock, loc, element, value);
        }
        return TypedValue{gcc_jit_lvalue_as_rvalue(slot), array};
    }

    TypedValue spill(const TypedValue& value) {
        auto* type = gccType(value.type);
        auto* stored = materialize(value.value, type);
        std::string name = "spill" + std::to_string(tempCounter++);
        auto* slot = gcc_jit_function_new_local(curFn, loc, type, name.c_str());
        gcc_jit_block_add_assignment(curBlock, loc, slot, stored);
        return pointerTo(bitcast(gcc_jit_lvalue_get_address(slot, loc), ptrTy), value.type);
    }

    TypedValue genElementPtr(ast::ElementPtrExpr& expr) {
        Type element = checker.resolveTypeString(expr.elementType);
        auto* data = materialize(bitcast(genExpr(*expr.data).value, gcc_jit_type_get_pointer(gccType(element))),
                                 gcc_jit_type_get_pointer(gccType(element)));
        auto* index = materialize(toI64(genExpr(*expr.index)), i64Ty);
        auto* length = materialize(toI64(genExpr(*expr.length)), i64Ty);
        auto* checked = callRt("agn_rt_check_index", i64Ty, {i64Ty, i64Ty}, {index, length});
        auto* slot = gcc_jit_context_new_array_access(ctxt, loc, data, checked);
        Type pointer{TypeKind::Ptr};
        pointer.pointee = std::make_shared<Type>(element);
        return TypedValue{bitcast(gcc_jit_lvalue_get_address(slot, loc), gccType(pointer)), pointer};
    }

    TypedValue genMakeSlice(ast::MakeSliceExpr& expr) {
        Type element = checker.resolveTypeString(expr.elementType);
        auto* elementPtrTy = gcc_jit_type_get_pointer(gccType(element));
        gcc_jit_rvalue* data = nullptr;
        gcc_jit_rvalue* low = nullptr;
        gcc_jit_rvalue* high = nullptr;
        gcc_jit_rvalue* limit = nullptr;
        if (expr.vec) {
            low = materialize(toI64(genExpr(*expr.low)), i64Ty);
            if (!expr.toEnd) high = materialize(toI64(genExpr(*expr.high)), i64Ty);
            auto* vec = materialize(bitcast(genExpr(*expr.vec).value, ptrTy), ptrTy);
            data = materialize(bitcast(callRt("agn_rt_vec_data", ptrTy, {ptrTy}, {vec}), elementPtrTy),
                               elementPtrTy);
            limit = materialize(vecLength(vec), i64Ty);
            if (expr.toEnd) high = limit;
        } else {
            data = materialize(bitcast(genExpr(*expr.data).value, elementPtrTy), elementPtrTy);
            low = materialize(toI64(genExpr(*expr.low)), i64Ty);
            high = materialize(toI64(genExpr(*expr.high)), i64Ty);
            limit = materialize(toI64(genExpr(*expr.limit)), i64Ty);
        }
        callRt("agn_rt_check_slice", voidTy, {i64Ty, i64Ty, i64Ty}, {low, high, limit});

        auto* structGcc = structTypes.at(expr.sliceType);
        auto* slice = gcc_jit_function_new_local(curFn, loc, gcc_jit_struct_as_type(structGcc),
                                                 ("slice" + std::to_string(tempCounter++)).c_str());
        auto* dataField = gcc_jit_struct_get_field(structGcc, 0);
        auto* lengthField = gcc_jit_struct_get_field(structGcc, 1);
        Type dataType = checker.structs().at(expr.sliceType)[0].second;
        auto* start = gcc_jit_lvalue_get_address(gcc_jit_context_new_array_access(ctxt, loc, data, low), loc);
        gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_lvalue_access_field(slice, loc, dataField),
                                     bitcast(start, gccType(dataType)));
        auto* length = gcc_jit_context_new_binary_op(ctxt, loc, GCC_JIT_BINARY_OP_MINUS, i64Ty, high, low);
        gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_lvalue_access_field(slice, loc, lengthField), length);
        Type type{TypeKind::Struct};
        type.structName = expr.sliceType;
        return TypedValue{gcc_jit_lvalue_as_rvalue(slice), type};
    }

    gcc_jit_lvalue* pointee(const TypedValue& pointer, const Type& type) {
        auto* typed = bitcast(pointer.value, gcc_jit_type_get_pointer(gccType(type)));
        return gcc_jit_rvalue_dereference(typed, loc);
    }

    TypedValue genReplace(ast::ReplaceExpr& expr) {
        auto given = genExpr(*expr.value);
        auto* computed = materialize(given.value, gcc_jit_rvalue_get_type(given.value));
        auto target = genExpr(*expr.target);
        Type type = *target.type.pointee;
        auto* value = materialize(coerceValue(TypedValue{computed, given.type}, type), gccType(type));
        auto* slot = pointee(target, type);
        auto* old = materialize(gcc_jit_lvalue_as_rvalue(slot), gccType(type));
        gcc_jit_block_add_assignment(curBlock, loc, slot, value);
        return TypedValue{old, type};
    }

    TypedValue genSwap(ast::SwapExpr& expr) {
        auto first = genExpr(*expr.first);
        auto second = genExpr(*expr.second);
        Type type = *first.type.pointee;
        auto* firstSlot = pointee(first, type);
        auto* secondSlot = pointee(second, type);
        auto* firstValue = materialize(gcc_jit_lvalue_as_rvalue(firstSlot), gccType(type));
        auto* secondValue = materialize(gcc_jit_lvalue_as_rvalue(secondSlot), gccType(type));
        gcc_jit_block_add_assignment(curBlock, loc, firstSlot, secondValue);
        gcc_jit_block_add_assignment(curBlock, loc, secondSlot, firstValue);
        return TypedValue{constI64(0), Type{TypeKind::Void}};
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
            return TypedValue{gcc_jit_context_new_rvalue_from_long(ctxt, i64Ty, long(n->value)), Type{TypeKind::I64}};
        }
        if (auto* n = std::get_if<ast::FloatExpr>(&expr.node)) {
            return TypedValue{gcc_jit_context_new_rvalue_from_double(ctxt, doubleTy, n->value), Type{TypeKind::F64}};
        }
        if (auto* n = std::get_if<ast::BoolExpr>(&expr.node)) {
            return TypedValue{gcc_jit_context_new_rvalue_from_int(ctxt, boolTy, n->value ? 1 : 0), Type{TypeKind::Bool}};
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
                return TypedValue{gcc_jit_lvalue_as_rvalue(accessLocal(it->second)), it->second.type};
            }
            auto fit = checker.functions().find(n->name);
            if (fit != checker.functions().end() && !fit->second.receiver) {
                return wrapNamedFunctionAsValue(n->name, fit->second);
            }
            return TypedValue{constI64(0), Type{TypeKind::Unknown}};
        }
        if (auto* n = std::get_if<ast::BinaryExpr>(&expr.node)) {
            if (n->op == ast::BinaryOp::Concat) {
                auto l = genExpr(*n->left);
                auto r = genExpr(*n->right);
                return genConcatValues(l.value, r.value);
            }
            if (n->op == ast::BinaryOp::And || n->op == ast::BinaryOp::Or) return genLogical(*n);
            auto l = genExpr(*n->left);
            auto r = genExpr(*n->right);
            if (l.type.kind == TypeKind::String && r.type.kind == TypeKind::String) {
                auto* order = callRt("agn_rt_strcmp", i64Ty, {ptrTy, ptrTy},
                                     {bitcast(l.value, ptrTy), bitcast(r.value, ptrTy)});
                l = TypedValue{order, Type{TypeKind::I64}};
                r = TypedValue{constI64(0), Type{TypeKind::I64}};
            }
            bool eitherFloat = l.type.isFloat() || r.type.isFloat();
            bool bothUnsigned = isUnsignedType(l.type) && isUnsignedType(r.type);
            Type wideType = eitherFloat ? Type{TypeKind::F64}
                            : (isIntKind(l.type.kind) && isIntKind(r.type.kind))
                                 ? (typeSize(l.type) >= typeSize(r.type) ? l.type : r.type)
                                 : l.type;
            gcc_jit_type* wide = gccType(wideType);

            gcc_jit_rvalue* lv = eitherFloat || isIntKind(l.type.kind) ? coerceValue(l, wideType) : l.value;
            gcc_jit_rvalue* rv = eitherFloat || isIntKind(r.type.kind) ? coerceValue(r, wideType) : r.value;
            Type resultType = eitherFloat ? Type{TypeKind::F64} : (bothUnsigned ? Type{TypeKind::U64} : wideType);
            if (!eitherFloat && isIntKind(l.type.kind) && isIntKind(r.type.kind)) resultType = wideType;

            auto binOp = [&](enum gcc_jit_binary_op op) {
                return TypedValue{materialize(gcc_jit_context_new_binary_op(ctxt, loc, op, wide, lv, rv), wide), resultType};
            };
            auto cmp = [&](enum gcc_jit_comparison op) {
                return TypedValue{materialize(gcc_jit_context_new_comparison(ctxt, loc, op, lv, rv), boolTy), Type{TypeKind::Bool}};
            };

            switch (n->op) {
                case ast::BinaryOp::Add: return binOp(GCC_JIT_BINARY_OP_PLUS);
                case ast::BinaryOp::Sub: return binOp(GCC_JIT_BINARY_OP_MINUS);
                case ast::BinaryOp::Mul: return binOp(GCC_JIT_BINARY_OP_MULT);
                case ast::BinaryOp::Div:
                    checkDivision(lv, rv, resultType);
                    return binOp(GCC_JIT_BINARY_OP_DIVIDE);
                case ast::BinaryOp::Mod:
                    checkDivision(lv, rv, resultType);
                    return binOp(GCC_JIT_BINARY_OP_MODULO);
                case ast::BinaryOp::BitAnd: return binOp(GCC_JIT_BINARY_OP_BITWISE_AND);
                case ast::BinaryOp::BitOr: return binOp(GCC_JIT_BINARY_OP_BITWISE_OR);
                case ast::BinaryOp::BitXor: return binOp(GCC_JIT_BINARY_OP_BITWISE_XOR);
                case ast::BinaryOp::Shl: return binOp(GCC_JIT_BINARY_OP_LSHIFT);
                case ast::BinaryOp::Shr: return binOp(GCC_JIT_BINARY_OP_RSHIFT);
                case ast::BinaryOp::Equal: return cmp(GCC_JIT_COMPARISON_EQ);
                case ast::BinaryOp::NotEqual: return cmp(GCC_JIT_COMPARISON_NE);
                case ast::BinaryOp::Less: return cmp(GCC_JIT_COMPARISON_LT);
                case ast::BinaryOp::LessEqual: return cmp(GCC_JIT_COMPARISON_LE);
                case ast::BinaryOp::Greater: return cmp(GCC_JIT_COMPARISON_GT);
                case ast::BinaryOp::GreaterEqual: return cmp(GCC_JIT_COMPARISON_GE);
                default:
                    return TypedValue{lv, resultType};
            }
        }
        if (auto* n = std::get_if<ast::UnaryExpr>(&expr.node)) {
            auto v = genExpr(*n->operand);
            if (n->op == ast::UnaryOp::Neg) {
                return TypedValue{materialize(gcc_jit_context_new_unary_op(ctxt, loc, GCC_JIT_UNARY_OP_MINUS, gccType(v.type), v.value),
                                               gccType(v.type)),
                                   v.type};
            }
            return TypedValue{materialize(gcc_jit_context_new_unary_op(ctxt, loc, GCC_JIT_UNARY_OP_LOGICAL_NEGATE, boolTy, toCond(v)),
                                           boolTy),
                               Type{TypeKind::Bool}};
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
            auto* typed = bitcast(element.value, gcc_jit_type_get_pointer(gccType(type)));
            return TypedValue{gcc_jit_lvalue_as_rvalue(gcc_jit_rvalue_dereference(typed, loc)), type};
        }
        if (auto* n = std::get_if<ast::ArrayLiteralExpr>(&expr.node)) return genArrayLiteral(*n);
        if (auto* n = std::get_if<ast::StringIndexExpr>(&expr.node)) {
            auto str = genExpr(*n->str);
            auto idx = genExpr(*n->index);
            auto* text = materialize(str.value, gccType(str.type));
            auto* position = callRt("agn_rt_check_string_index", i64Ty, {ptrTy, i64Ty},
                                    {bitcast(text, ptrTy), toI64(idx)});
            auto* elemLv = gcc_jit_context_new_array_access(ctxt, loc, text, position);
            return TypedValue{gcc_jit_lvalue_as_rvalue(elemLv), Type{TypeKind::U8}};
        }
        if (auto* n = std::get_if<ast::AddressOfExpr>(&expr.node)) {
            auto address = genAddress(*n->operand);
            return TypedValue{bitcast(address.value, ptrTy), address.type};
        }
        if (auto* n = std::get_if<ast::DerefExpr>(&expr.node)) {
            auto v = genExpr(*n->operand);
            Type pointee = v.type.pointee ? *v.type.pointee : Type{TypeKind::I64};
            auto* typed = bitcast(v.value, gcc_jit_type_get_pointer(gccType(pointee)));
            return TypedValue{gcc_jit_lvalue_as_rvalue(gcc_jit_rvalue_dereference(typed, loc)), pointee};
        }
        if (auto* n = std::get_if<ast::CastExpr>(&expr.node)) {
            auto v = genExpr(*n->operand);
            Type target = checker.resolveTypeString(n->targetType);
            return TypedValue{castValue(v, target), target};
        }
        if (std::get_if<ast::FieldAccessExpr>(&expr.node)) {
            auto address = genAddress(expr);
            Type type = *address.type.pointee;
            return TypedValue{loadFrom(address.value, gccType(type)), type};
        }
        if (auto* n = std::get_if<ast::FunctionLiteralExpr>(&expr.node)) {
            return genFunctionLiteral(*n);
        }
        if (auto* n = std::get_if<ast::StructLiteralExpr>(&expr.node)) {
            auto& fields = checker.structs().at(n->structName);
            auto* structGcc = structTypes.at(n->structName);
            auto* tmp = gcc_jit_function_new_local(curFn, loc, gcc_jit_struct_as_type(structGcc), "structlit");
            Type literalType{TypeKind::Struct};
            literalType.structName = n->structName;
            defaultValue(gcc_jit_lvalue_get_address(tmp, loc), literalType);
            for (auto& [fname, fexpr] : n->fields) {
                for (size_t i = 0; i < fields.size(); i++) {
                    if (fields[i].first != fname) continue;
                    auto val = genExpr(fexpr);
                    auto* coerced = coerceValue(val, fields[i].second);
                    auto* place = fieldPlace(gcc_jit_lvalue_get_address(tmp, loc), n->structName, i);
                    gcc_jit_block_add_assignment(curBlock, loc, place, coerced);
                    break;
                }
            }
            Type t{TypeKind::Struct};
            t.structName = n->structName;
            return TypedValue{gcc_jit_lvalue_as_rvalue(tmp), t};
        }
        return TypedValue{constI64(0), Type{TypeKind::Unknown}};
    }

    TypedValue genCall(const std::string& name, std::vector<ast::Expression>& argExprs) {
        auto fit = checker.functions().find(name);
        if (fit != checker.functions().end()) {
            gcc_jit_function* fn = functionTable.at(name);
            std::vector<gcc_jit_rvalue*> args;
            args.push_back(gcc_jit_context_null(ctxt, ptrTy));
            for (size_t i = 0; i < argExprs.size(); i++) {
                auto v = genExpr(argExprs[i]);
                bool byReference = fit->second.passedByReference(i);
                args.push_back(byReference ? v.value
                                           : materialize(coerceValue(v, fit->second.params[i].second),
                                                         gccType(fit->second.params[i].second)));
            }
            auto* call = gcc_jit_context_new_call(ctxt, loc, fn, int(args.size()), args.data());
            if (fit->second.returnType.kind == TypeKind::Void) {
                gcc_jit_block_add_eval(curBlock, loc, call);
                return TypedValue{constI64(0), Type{TypeKind::Void}};
            }
            return TypedValue{materialize(call, gccType(fit->second.returnType)), fit->second.returnType};
        }

        auto& lv = locals.at(name);
        auto* closureVal = gcc_jit_lvalue_as_rvalue(accessLocal(lv));
        callRt("agn_rt_check_function", voidTy, {ptrTy}, {bitcast(closureVal, ptrTy)});
        auto* codeSlot = gcc_jit_context_new_array_access(ctxt, loc, bitcast(closureVal, gcc_jit_type_get_pointer(ptrTy)),
                                                            constI64(0));
        auto* rawCode = materialize(gcc_jit_lvalue_as_rvalue(codeSlot), ptrTy);

        std::vector<gcc_jit_type*> paramTys{ptrTy};
        for (auto& pt : lv.type.paramTypes) paramTys.push_back(gccType(pt));
        auto* fnPtrTy = gcc_jit_context_new_function_ptr_type(ctxt, loc, gccType(*lv.type.returnType),
                                                                int(paramTys.size()), paramTys.data(), 0);
        auto* codePtr = bitcast(rawCode, fnPtrTy);

        std::vector<gcc_jit_rvalue*> args{closureVal};
        for (size_t i = 0; i < argExprs.size(); i++) {
            auto v = genExpr(argExprs[i]);
            args.push_back(coerceValue(v, lv.type.paramTypes[i]));
        }
        auto* call = gcc_jit_context_new_call_through_ptr(ctxt, loc, codePtr, int(args.size()), args.data());
        if (lv.type.returnType->kind == TypeKind::Void) {
            gcc_jit_block_add_eval(curBlock, loc, call);
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        return TypedValue{materialize(call, gccType(*lv.type.returnType)), *lv.type.returnType};
    }

    gcc_jit_rvalue* receiverAddress(ast::MethodCallExpr& expr) {
        if (expr.receiver) return materialize(bitcast(genAddress(*expr.receiver).value, ptrTy), ptrTy);
        return slotAddress(locals.at(expr.object));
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
            auto* field = gcc_jit_struct_get_field(structTypes.at(expr.resolvedStructName),
                                                     size_t(fieldIt - fields.begin()));
            Type receiverType{TypeKind::Struct};
            receiverType.structName = expr.resolvedStructName;
            auto* typedBase = bitcast(base, gcc_jit_type_get_pointer(gccType(receiverType)));
            auto* closureVal = materialize(
                gcc_jit_lvalue_as_rvalue(gcc_jit_rvalue_dereference_field(typedBase, loc, field)), ptrTy);
            callRt("agn_rt_check_function", voidTy, {ptrTy}, {bitcast(closureVal, ptrTy)});
            auto* codeSlot = gcc_jit_context_new_array_access(ctxt, loc, bitcast(closureVal, gcc_jit_type_get_pointer(ptrTy)),
                                                            constI64(0));
            auto* rawCode = materialize(gcc_jit_lvalue_as_rvalue(codeSlot), ptrTy);

            std::vector<gcc_jit_type*> paramTys{ptrTy};
            for (auto& pt : fieldType.paramTypes) paramTys.push_back(gccType(pt));
            auto* fnPtrTy = gcc_jit_context_new_function_ptr_type(ctxt, loc, gccType(*fieldType.returnType),
                                                                    int(paramTys.size()), paramTys.data(), 0);
            auto* codePtr = bitcast(rawCode, fnPtrTy);

            std::vector<gcc_jit_rvalue*> args{closureVal};
            for (size_t a = 0; a < expr.args.size(); a++) {
                auto v = genExpr(expr.args[a]);
                args.push_back(coerceValue(v, fieldType.paramTypes[a]));
            }
            auto* call = gcc_jit_context_new_call_through_ptr(ctxt, loc, codePtr, int(args.size()), args.data());
            if (fieldType.returnType->kind == TypeKind::Void) {
                gcc_jit_block_add_eval(curBlock, loc, call);
                return TypedValue{constI64(0), Type{TypeKind::Void}};
            }
            return TypedValue{materialize(call, gccType(*fieldType.returnType)), *fieldType.returnType};
        }

        bool isMethod = expr.kind == ast::MethodCallKind::Method;
        std::string key = isMethod ? expr.resolvedStructName + "." + expr.member : expr.object + "." + expr.member;

        auto& sig = checker.functions().at(key);
        gcc_jit_function* fn = functionTable.at(key);
        std::vector<gcc_jit_rvalue*> args;
        if (isMethod) {
            args.push_back(receiverAddress(expr));
        } else {
            args.push_back(gcc_jit_context_null(ctxt, ptrTy));
        }

        for (size_t i = 0; i < expr.args.size(); i++) {
            auto v = genExpr(expr.args[i]);
            args.push_back(sig.passedByReference(i)
                               ? v.value
                               : materialize(coerceValue(v, sig.params[i].second), gccType(sig.params[i].second)));
        }
        auto* call = gcc_jit_context_new_call(ctxt, loc, fn, int(args.size()), args.data());
        if (sig.returnType.kind == TypeKind::Void) {
            gcc_jit_block_add_eval(curBlock, loc, call);
            return TypedValue{constI64(0), Type{TypeKind::Void}};
        }
        return TypedValue{materialize(call, gccType(sig.returnType)), sig.returnType};
    }

    void genBlock(std::vector<ast::Statement>& body) {
        auto outer = locals;
        dropScopes.emplace_back();
        for (auto& stmt : body) genStatement(stmt);
        if (!blockTerminated) dropScopesFrom(dropScopes.size() - 1);
        dropScopes.pop_back();
        locals = std::move(outer);
    }

    void genStatement(ast::Statement& stmt) {
        if (blockTerminated) return;
        genStatementNode(stmt);
        flushTemps();
    }

    void genStatementNode(ast::Statement& stmt) {
        if (auto* n = std::get_if<ast::VarDeclStmt>(&stmt.node)) {
            if (n->borrows) {
                Type type = checker.resolveTypeString(n->varType);
                auto* pointerType = gcc_jit_type_get_pointer(gccType(type));
                auto* address = materialize(bitcast(genAddress(*n->value).value, pointerType), pointerType);
                locals[n->name] = LocalVar{nullptr, address, type};
                return;
            }
            Type declared = n->varType.empty() ? Type{TypeKind::Unknown} : checker.resolveTypeString(n->varType);
            if (n->value) {
                auto val = genExpr(*n->value);
                Type finalType = declared.kind == TypeKind::Unknown ? val.type : declared;
                LocalVar slot = allocSlot(n->name, finalType);
                auto* toStore = coerceValue(val, finalType);
                gcc_jit_block_add_assignment(curBlock, loc, accessLocal(slot), toStore);
                locals[n->name] = slot;
                ownSlot(slot, finalType);
            } else {
                LocalVar slot = allocSlot(n->name, declared);
                defaultValue(slotAddress(slot), declared);
                locals[n->name] = slot;
                ownSlot(slot, declared);
            }
            return;
        }
        if (auto* n = std::get_if<ast::AssignmentStmt>(&stmt.node)) {
            auto& lv = locals.at(n->name);
            auto val = genExpr(n->value);
            auto* toStore = materialize(coerceValue(val, lv.type), gccType(lv.type));
            emitDrop(slotAddress(lv), lv.type);
            gcc_jit_block_add_assignment(curBlock, loc, accessLocal(lv), toStore);
            return;
        }
        if (auto* n = std::get_if<ast::PointerAssignmentStmt>(&stmt.node)) {
            auto val = genExpr(n->value);
            auto* computed = materialize(val.value, gcc_jit_rvalue_get_type(val.value));
            auto target = genExpr(n->target);
            Type pointee = target.type.pointee ? *target.type.pointee : Type{TypeKind::I64};
            auto* typed = bitcast(target.value, gcc_jit_type_get_pointer(gccType(pointee)));
            auto* toStore = materialize(coerceValue(TypedValue{computed, val.type}, pointee), gccType(pointee));
            emitDrop(typed, pointee);
            gcc_jit_block_add_assignment(curBlock, loc, gcc_jit_rvalue_dereference(typed, loc), toStore);
            return;
        }
        if (auto* n = std::get_if<ast::FieldAssignmentStmt>(&stmt.node)) {
            auto val = genExpr(n->value);
            gcc_jit_rvalue* computed = materialize(val.value, gcc_jit_rvalue_get_type(val.value));
            auto object = genAddress(n->object);
            Type objectType = *object.type.pointee;
            auto& fields = checker.structs().at(objectType.structName);
            size_t idx = 0;
            Type fieldType{TypeKind::Unknown};
            for (size_t i = 0; i < fields.size(); i++) {
                if (fields[i].first == n->field) { idx = i; fieldType = fields[i].second; break; }
            }
            auto* toStore = materialize(coerceValue(TypedValue{computed, val.type}, fieldType), gccType(fieldType));
            auto* target = fieldPlace(object.value, objectType.structName, idx);
            emitDrop(gcc_jit_lvalue_get_address(target, loc), fieldType);
            gcc_jit_block_add_assignment(curBlock, loc, target, toStore);
            return;
        }
        if (auto* n = std::get_if<ast::IfStmt>(&stmt.node)) {
            auto cond = genExpr(n->condition);
            auto* test = toCond(cond);
            auto* condVal = materialize(test, gcc_jit_rvalue_get_type(test));
            flushTemps();
            auto* thenBB = gcc_jit_function_new_block(curFn, "then");
            gcc_jit_block* endBB = nullptr;
            auto jumpToEnd = [&]() {
                if (blockTerminated) return;
                if (!endBB) endBB = gcc_jit_function_new_block(curFn, "endif");
                endWithJump(endBB);
            };
            gcc_jit_block* elseBB = nullptr;
            if (n->elseBody) elseBB = gcc_jit_function_new_block(curFn, "else");
            else endBB = gcc_jit_function_new_block(curFn, "endif");
            endWithConditional(condVal, thenBB, elseBB ? elseBB : endBB);

            switchBlock(thenBB);
            genBlock(n->thenBody);
            jumpToEnd();

            if (elseBB) {
                switchBlock(elseBB);
                genBlock(*n->elseBody);
                jumpToEnd();
            }
            if (endBB) switchBlock(endBB);
            return;
        }
        if (auto* n = std::get_if<ast::ForStmt>(&stmt.node)) {
            auto* condBB = gcc_jit_function_new_block(curFn, "forcond");
            auto* bodyBB = gcc_jit_function_new_block(curFn, "forbody");
            auto* endBB = gcc_jit_function_new_block(curFn, "forend");
            endWithJump(condBB);

            switchBlock(condBB);
            if (n->condition) {
                auto cond = genExpr(*n->condition);
                auto* test = toCond(cond);
                auto* condVal = materialize(test, gcc_jit_rvalue_get_type(test));
                flushTemps();
                endWithConditional(condVal, bodyBB, endBB);
            } else {
                endWithConditional(gcc_jit_context_new_rvalue_from_int(ctxt, boolTy, 1), bodyBB, endBB);
            }

            switchBlock(bodyBB);
            loopStack.push_back({condBB, endBB});
            loopDropDepths.push_back(dropScopes.size());
            genBlock(n->body);
            loopDropDepths.pop_back();
            loopStack.pop_back();
            endWithJump(condBB);

            switchBlock(endBB);
            return;
        }
        if (std::get_if<ast::BreakStmt>(&stmt.node)) {
            dropScopesFrom(loopDropDepths.back());
            endWithJump(loopStack.back().second);
            return;
        }
        if (std::get_if<ast::ContinueStmt>(&stmt.node)) {
            dropScopesFrom(loopDropDepths.back());
            endWithJump(loopStack.back().first);
            return;
        }
        if (auto* n = std::get_if<ast::ReturnStmt>(&stmt.node)) {
            if (n->value) {
                auto val = genExpr(*n->value);
                auto* toRet = materialize(coerceValue(val, curReturnType), gccType(curReturnType));
                flushTemps();
                dropScopesFrom(0);
                if (curIsMain) {
                    endWithReturn(materialize(gcc_jit_context_new_cast(ctxt, loc, toRet, i32Ty), i32Ty));
                } else {
                    endWithReturn(toRet);
                }
            } else {
                dropScopesFrom(0);
                if (curIsMain) endWithReturn(gcc_jit_context_new_rvalue_from_int(ctxt, i32Ty, 0));
                else endWithVoidReturn();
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

GccBackend::GccBackend(agn::parser::TypeChecker& checker, const std::string& moduleName)
    : impl_(std::make_unique<Impl>(checker, moduleName)) {}

GccBackend::~GccBackend() = default;

void GccBackend::generate(agn::ast::Program& program) {
    impl_->declareStructs();
    impl_->declareFunctions(program);
    impl_->defineAllFunctionBodies(program);
}

bool GccBackend::emitObjectFile(const std::string& path, std::string& errorOut) {
    gcc_jit_context_compile_to_file(impl_->ctxt, GCC_JIT_OUTPUT_KIND_OBJECT_FILE, path.c_str());
    const char* err = gcc_jit_context_get_first_error(impl_->ctxt);
    if (err) {
        errorOut = err;
        return false;
    }
    return true;
}

} // namespace agn::backend::gcc
