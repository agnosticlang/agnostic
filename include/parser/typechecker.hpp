// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include "ast/ast.hpp"
#include "parser/comptime_eval.hpp"
#include "parser/diagnostics.hpp"
#include "parser/monomorphize.hpp"

#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace agn::parser {

enum class TypeKind { I64, I32, I8, U64, U32, U8, F64, Bool, String, Ptr, Box, Vec, Map, Array, Function, Struct, Enum, Void, Unknown };

struct Type {
    Type() = default;
    Type(TypeKind k) : kind(k) {}

    TypeKind kind = TypeKind::Unknown;
    std::shared_ptr<Type> pointee;
    std::shared_ptr<Type> elementType;
    std::shared_ptr<Type> keyType;
    size_t arraySize = 0;
    std::vector<Type> paramTypes;
    std::shared_ptr<Type> returnType;
    std::string structName;

    bool isNumeric() const;
    bool isSlice() const { return kind == TypeKind::Struct && elementType != nullptr; }
    bool isInteger() const { return isNumeric() && kind != TypeKind::F64; }
    bool isFloat() const { return kind == TypeKind::F64; }
    bool canAssignTo(const Type& other) const;
    bool canCastTo(const Type& other) const;
    std::string toString() const;
    bool operator==(const Type& other) const;
};

struct FunctionSignature {
    std::optional<std::pair<std::string, Type>> receiver;
    std::vector<std::pair<std::string, Type>> params;
    Type returnType;
    std::vector<ast::ParamMode> modes;
    ast::ParamMode receiverMode = ast::ParamMode::Read;
    bool isUnsafe = false;
    std::string module;
    bool isExported = false;

    ast::ParamMode mode(size_t i) const { return i < modes.size() ? modes[i] : ast::ParamMode::Read; }
    bool passedByReference(size_t i) const {
        return mode(i) == ast::ParamMode::Mut && !params[i].second.isSlice();
    }
};

bool blockDiverges(const std::vector<ast::Statement>& body);

class TypeChecker {
public:
    struct FlowState {
        std::set<int> moved;
        bool reachable = true;
    };

    explicit TypeChecker(Monomorphizer& monomorphizer, std::string targetOs = "linux",
                         std::string targetArch = "x86_64");

    bool checkProgram(ast::Program& program);
    const std::vector<TypeError>& errors() const { return errors_; }
    void printErrors() const;

    Type resolveTypeString(const std::string& text) {
        std::vector<std::string> unresolved;
        return resolveType(text, unresolved);
    }
    const std::unordered_map<std::string, std::vector<std::pair<std::string, Type>>>& structs() const { return structs_; }
    const std::unordered_map<std::string, FunctionSignature>& functions() const { return functions_; }
    const std::unordered_map<std::string, ast::EnumDecl>& dataEnums() const { return dataEnums_; }

private:
    struct ScopeFrame {
        std::unordered_map<std::string, Type> vars;
        bool isClosure = false;
        std::vector<std::string>* captureSet = nullptr;
        std::unordered_set<std::string> readOnly;
        std::unordered_set<std::string> borrowed;
        std::unordered_map<std::string, int> ids;
    };

    Type resolveType(const std::string& text, std::vector<std::string>& unresolved);
    Type resolveDeclaredType(const std::string& text, const std::string& context);
    Type parseTypeStr(const std::string& s, size_t& pos, std::vector<std::string>& unresolved);
    Type namedType(const std::string& name);

    void registerEnums(const std::vector<ast::EnumDecl>& enums);
    void lowerEnums();
    void lowerType(Type& type) const;
    void registerStruct(const ast::StructDecl& decl);
    bool structContains(const std::string& outer, const std::string& target,
                        std::unordered_set<std::string>& visited) const;
    void registerFunctionSignature(const std::string& key, const ast::Function& func);

    void checkFunctionBody(ast::Function& func, const std::string& key);
    void checkExternSignature(const ast::Function& func);
    void checkStatement(ast::Statement& stmt);
    void checkBlock(std::vector<ast::Statement>& body);
    void checkComptimeBody(std::vector<ast::Statement>& body);
    void checkMatch(ast::Statement& stmt);
    void checkDataMatch(ast::Statement& stmt, const Type& subject);
    Type constructVariant(ast::Expression& expr, const std::string& name, const std::string& variant,
                          std::vector<ast::Expression> arguments);
    bool isDataEnum(const Type& type) const {
        return type.kind == TypeKind::Struct && !type.isSlice() && dataEnums_.count(type.structName);
    }
    bool isFrozen(const std::string& name) const;
    std::optional<int64_t> checkPattern(ast::Expression& pattern, const Type& subject);
    size_t matchCount_ = 0;
    Type checkExpression(ast::Expression& expr);
    Type checkExpressionNode(ast::Expression& expr);
    Type checkTemplateString(ast::Expression& expr);
    Type checkIdentifier(ast::Expression& expr);
    Type checkBinary(ast::Expression& expr);
    Type checkUnary(ast::Expression& expr);
    Type checkCall(ast::Expression& expr);
    Type checkMethodCall(ast::Expression& expr);
    Type checkAddressOf(ast::Expression& expr);
    Type checkDeref(ast::Expression& expr);
    Type checkCast(ast::Expression& expr);
    Type checkFieldAccess(ast::Expression& expr);
    Type checkStructLiteral(ast::Expression& expr);
    bool createsOwnedValue(const ast::Expression& expr);
    void checkOperandAccess(const std::vector<const ast::Expression*>& operands, const std::vector<Type>& types);
    Type checkFunctionLiteral(ast::FunctionLiteralExpr& lit);

    std::optional<Type> lookupVar(const std::string& name);
    void declareVar(const std::string& name, const Type& type);
    void declareParam(const std::string& name, const Type& type, ast::ParamMode mode);
    bool isReadOnly(const std::string& name) const;
    void requireMutable(const std::string& name, const std::string& action);
    void checkArgumentMode(ast::Expression& arg, ast::ParamMode mode, const Type& type, const Type& paramType,
                           const std::string& what);

    Type sliceType(const Type& element);
    void requireUnsafe(const std::string& what);
    int unsafeDepth_ = 0;
    void rejectSlice(const Type& type, const std::string& what);
    void checkParameterType(const Type& type, ast::ParamMode mode);
    size_t copiedElements(const Type& type) const;
    void checkCopySize(const Type& type);
    Type checkVecMethod(ast::Expression& expr, std::unique_ptr<ast::Expression> vec, const Type& type);
    Type checkMapMethod(ast::Expression& expr, std::unique_ptr<ast::Expression> map, const Type& type);
    void checkMapKey(ast::Expression& key, const Type& given, const Type& expected);
    void checkMapKeyTypes(const Type& type, const std::string& context);
    void checkIndexKeepsContainer(const ast::Expression& container, const ast::Expression& index, bool holdsValue);
    void checkSwapKeepsPlaces(const ast::Expression& first, const ast::Expression& second);
    Type checkIndex(ast::Expression& expr, Type* container = nullptr);
    void checkElementAssignment(ast::Statement& stmt);
    Type checkArrayLiteral(ast::ArrayLiteralExpr& literal);
    Type checkSlice(ast::Expression& expr);
    ast::Expression elementPointer(const std::string& name, const Type& slice,
                                   std::unique_ptr<ast::Expression> index) const;
    void checkIntegerBound(const Type& type, const std::string& what);
    void checkConstantIndex(const ast::Expression& index, const Type& array);
    void checkComparison(const ast::BinaryExpr& expr, const Type& l, const Type& r);
    void checkMainSignature(const ast::Function& func);
    std::string missingFunctionMessage(const std::string& object, const std::string& member,
                                       const std::optional<Type>& variable, bool objectKnown,
                                       const std::string& suggestion) const;

    struct VarRef {
        int id;
        size_t frame;
    };

    struct LoopFlow {
        int firstInnerId;
        std::vector<FlowState> breaks;
        std::vector<FlowState> continues;
    };

    struct CallAccess {
        const ast::Expression* expr;
        std::string name;
        ast::ParamMode mode;
        Type type;
    };

    void checkExclusivity(const std::vector<CallAccess>& arguments);
    bool isCopyType(const Type& type) const;
    std::optional<VarRef> findVar(const std::string& name) const;
    void useVar(const std::string& name);
    void reviveVar(const std::string& name);
    void consume(ast::Expression& expr, const Type& type);
    void captureByValue(ast::FunctionLiteralExpr& lit);
    static FlowState mergeBranches(const std::vector<FlowState>& branches, const FlowState& before);
    void jumpOutOfLoop(bool isBreak);
    void checkLoop(ast::ForStmt& loop);
    Type checkOwnershipBuiltin(ast::Expression& expr);
    Type lowerClone(ast::Expression& expr, const Type& type);
    bool canClone(const Type& type) const;
    std::string enumCloneFunction(const std::string& name);
    bool assignableValue(const ast::Expression& expr, const Type& from, const Type& to) const;

    FlowState flow_;
    std::vector<LoopFlow> loops_;
    std::unordered_map<int, std::string> varNames_;
    int nextVarId_ = 0;

    using TypeBindings = std::unordered_map<std::string, std::string>;

    std::optional<std::string> resolveGenericCall(const ast::Function& tmpl, std::vector<ast::Expression>& args,
                                                  std::vector<Type>& argTypes);
    void inferTypes(const std::string& pattern, const Type& actual, const std::vector<std::string>& params,
                    TypeBindings& bindings);
    void absorbInstantiations();
    void checkPendingInstantiations();

    Monomorphizer& monomorphizer_;
    std::deque<ast::Function> pendingFunctions_;
    std::vector<ast::StructDecl> pendingStructs_;

    Type unifyOperands(ast::BinaryExpr& bin, const Type& l, const Type& r);
    void expectBool(const Type& type, const std::string& what);
    void addError(const std::string& message);
    std::string didYouMean(const std::string& name, const std::vector<std::string>& candidates) const;
    std::vector<std::string> visibleVarNames() const;
    std::vector<std::string> functionNames() const;
    std::vector<std::string> structNames() const;
    std::vector<std::string> typeNames() const;
    std::vector<std::string> fieldNames(const std::string& structName) const;

    std::unordered_map<std::string, std::vector<std::pair<std::string, Type>>> structs_;
    std::unordered_map<std::string, FunctionSignature> functions_;
    std::unordered_map<std::string, std::vector<std::string>> enums_;
    std::unordered_map<std::string, ast::EnumDecl> dataEnums_;
    std::set<int> frozen_;
    std::set<int> bindings_;
    bool enumsLowered_ = false;
    std::vector<std::string> moduleNames_;
    std::vector<ScopeFrame> scopeStack_;
    std::vector<Type> returnTypeStack_;
    int loopDepth_ = 0;
    std::vector<TypeError> errors_;
    std::string currentFunction_;
    std::string currentModule_;
    std::string currentFile_;
    size_t currentLine_ = 0;
    size_t currentColumn_ = 0;

    std::string targetOs_;
    std::string targetArch_;

    ast::Program* program_ = nullptr;
    std::unique_ptr<ComptimeEvaluator> comptimeEval_;
};

} // namespace agn::parser
