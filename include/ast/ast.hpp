// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include <cstdint>
#include <optional>
#include <memory>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace agn::ast {

enum class BinaryOp {
    Add, Sub, Mul, Div, Mod,
    Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual,
    And, Or, Concat,
    BitAnd, BitOr, BitXor, Shl, Shr,
};

enum class UnaryOp { Neg, Not };

enum class FormatType { Decimal, Hex, HexUpper, String, Auto };

struct FormatSpec {
    std::optional<size_t> width;
    std::optional<size_t> precision;
    FormatType formatType = FormatType::Auto;
    char padding = ' ';
};

enum class ParamMode { Read, Mut, Own };

struct Parameter {
    std::string name;
    std::string type;
    bool isComptime = false;
    size_t line = 0;
    size_t column = 0;
    ParamMode mode = ParamMode::Read;
};

struct Expression;
struct Statement;
struct FieldInit;

struct TemplateLiteralPart { std::string text; };
struct TemplateExprPart {
    std::unique_ptr<Expression> expr;
    std::optional<FormatSpec> format;
};
using TemplateStringPart = std::variant<TemplateLiteralPart, TemplateExprPart>;

struct NumberExpr { int64_t value; };
struct FloatExpr { double value; };
struct BoolExpr { bool value; };
struct StringExpr { std::string value; };
struct TemplateStringExpr { std::vector<TemplateStringPart> parts; };
struct IdentifierExpr { std::string name; };

struct BinaryExpr {
    BinaryOp op;
    std::unique_ptr<Expression> left;
    std::unique_ptr<Expression> right;
};

struct UnaryExpr {
    UnaryOp op;
    std::unique_ptr<Expression> operand;
};

struct CallExpr {
    std::string function;
    std::vector<Expression> args;
};

enum class MethodCallKind { ModuleFunction, Method, StructField };

struct MethodCallExpr {
    std::string object;
    std::string member;
    std::vector<Expression> args;

    MethodCallKind kind = MethodCallKind::ModuleFunction;
    std::string resolvedStructName;
    bool exclusiveReceiver = false;
    std::unique_ptr<Expression> receiver;
};

struct ArrayAccessExpr {
    std::unique_ptr<Expression> object;
    std::unique_ptr<Expression> index;
};

struct ArrayLiteralExpr {
    std::vector<Expression> elements;
    mutable std::string elementType;
};

struct StringIndexExpr {
    std::unique_ptr<Expression> str;
    std::unique_ptr<Expression> index;
};

struct AddressOfExpr {
    std::unique_ptr<Expression> operand;
    bool exclusive = false;
};
struct DerefExpr { std::unique_ptr<Expression> operand; };

struct CastExpr {
    std::unique_ptr<Expression> operand;
    std::string targetType;
};

struct FieldAccessExpr {
    std::unique_ptr<Expression> object;
    std::string field;
};

struct FunctionLiteralExpr {
    std::vector<Parameter> params;
    std::string returnType;
    std::vector<Statement> body;
    std::vector<std::string> capturedVars;
    bool byValue = false;
};

struct StructLiteralExpr {
    std::string structName;
    std::vector<FieldInit> fields;
};

struct ArgModeExpr {
    ParamMode mode;
    std::unique_ptr<Expression> operand;
};

struct ReplaceExpr {
    std::unique_ptr<Expression> target;
    std::unique_ptr<Expression> value;
};

struct BoxExpr {
    std::unique_ptr<Expression> value;
};

struct UnboxExpr {
    std::unique_ptr<Expression> box;
    bool testEmpty = false;
};

struct TempExpr {
    std::unique_ptr<Expression> operand;
};

struct MoveExpr {
    std::unique_ptr<Expression> operand;
};

struct SwapExpr {
    std::unique_ptr<Expression> first;
    std::unique_ptr<Expression> second;
};

struct SliceExpr {
    std::unique_ptr<Expression> object;
    std::unique_ptr<Expression> low;
    std::unique_ptr<Expression> high;
};

struct MakeSliceExpr {
    std::unique_ptr<Expression> data;
    std::unique_ptr<Expression> low;
    std::unique_ptr<Expression> high;
    std::unique_ptr<Expression> limit;
    std::string elementType;
    std::string sliceType;
    bool fromPointer = false;
    bool exclusive = false;
    std::unique_ptr<Expression> vec;
    bool toEnd = false;
};

enum class VecOp { Length, Push, Pop, Remove, Clear, Clone };

struct VecOpExpr {
    VecOp op;
    std::unique_ptr<Expression> vec;
    std::unique_ptr<Expression> argument;
};

enum class MapOp { Length, Has, Set, Remove, Clear, Keys, Clone };

struct MapOpExpr {
    MapOp op;
    std::unique_ptr<Expression> map;
    std::unique_ptr<Expression> key;
    std::unique_ptr<Expression> value;
};

struct ElementPtrExpr {
    std::unique_ptr<Expression> data;
    std::unique_ptr<Expression> index;
    std::unique_ptr<Expression> length;
    std::string elementType;
};

struct Expression {
    std::variant<
        NumberExpr, FloatExpr, BoolExpr, StringExpr, TemplateStringExpr, IdentifierExpr,
        BinaryExpr, UnaryExpr, CallExpr, MethodCallExpr, ArrayAccessExpr,
        StringIndexExpr, AddressOfExpr, DerefExpr, FieldAccessExpr,
        FunctionLiteralExpr, StructLiteralExpr, CastExpr, SliceExpr, MakeSliceExpr, ElementPtrExpr, ArgModeExpr, ReplaceExpr, SwapExpr, TempExpr, MoveExpr, BoxExpr, UnboxExpr, ArrayLiteralExpr, VecOpExpr, MapOpExpr> node;
};

struct FieldInit {
    std::string name;
    Expression value;
};

struct VarDeclStmt {
    std::string name;
    std::string varType;
    std::optional<Expression> value;
    bool borrows = false;
};

struct ConstDecl {
    std::string name;
    std::string type;
    std::shared_ptr<Expression> value;
    bool isExported = false;
    size_t line = 0;
    size_t column = 0;
    std::string file;
};

struct AssignmentStmt { std::string name; Expression value; };

struct ArrayAssignmentStmt {
    Expression object;
    Expression index;
    Expression value;
    bool compound = false;
};

struct PointerAssignmentStmt { Expression target; Expression value; };

struct FieldAssignmentStmt {
    Expression object;
    std::string field;
    Expression value;
};

struct IfStmt {
    Expression condition;
    std::vector<Statement> thenBody;
    std::optional<std::vector<Statement>> elseBody;
};

struct ForStmt {
    std::optional<Expression> condition;
    std::vector<Statement> body;
};

struct ReturnStmt { std::optional<Expression> value; };
struct ExpressionStmt { Expression expr; };

struct ComptimeStmt { std::vector<Statement> body; };

struct UnsafeStmt { std::vector<Statement> body; };

struct BreakStmt {};
struct ContinueStmt {};

struct MatchArm {
    std::vector<Expression> patterns;
    std::vector<Statement> body;
    size_t line = 0;
    size_t column = 0;
};

struct MatchStmt {
    Expression subject;
    std::vector<MatchArm> arms;
    std::optional<std::vector<Statement>> elseBody;
    bool takes = false;
};

struct Statement {
    std::variant<
        VarDeclStmt, AssignmentStmt, ArrayAssignmentStmt,
        PointerAssignmentStmt, FieldAssignmentStmt, IfStmt, ForStmt,
        ReturnStmt, ExpressionStmt, ComptimeStmt,
        BreakStmt, ContinueStmt, ConstDecl, MatchStmt, UnsafeStmt> node;
    size_t line = 0;
    size_t column = 0;
};

struct Function {
    std::string name;
    std::optional<Parameter> receiver;
    std::vector<Parameter> params;
    std::string returnType;
    std::vector<Statement> body;
    bool isExported = false;
    size_t line = 0;
    size_t column = 0;
    bool isUnsafe = false;
    std::string module;
    std::string file;
    bool isExtern = false;
};

inline std::string nativePrefix(const std::string& module) {
    std::string out = "agnx_";
    for (char c : module) {
        if (c == '_') out += "_1";
        else if (c == '.') out += "_0";
        else out += c;
    }
    return out + "_2";
}

inline std::string nativeSymbol(const Function& f) {
    std::string name = f.module.empty() ? f.name : f.name.substr(f.module.size() + 1);
    return nativePrefix(f.module) + name;
}

inline std::string functionKey(const Function& f) {
    return f.receiver ? f.receiver->type + "." + f.name : f.name;
}

struct StructDecl {
    std::string name;
    std::vector<std::string> typeParams;
    std::vector<Parameter> fields;
    size_t line = 0;
    size_t column = 0;
    std::string module;
    bool isEnum = false;
    bool isExported = false;
    std::string file;
};

struct EnumDecl {
    std::string name;
    std::vector<std::string> variants;
    std::vector<size_t> payloadSizes;
    bool hasData = false;
    bool isExported = false;
    size_t line = 0;
    size_t column = 0;
    std::string file;
};

struct Import {
    std::string path;
    std::optional<std::string> alias;
    std::string module = {};
};

struct Module {
    std::string name;
    std::vector<ConstDecl> consts;
};

struct Program {
    std::string package;
    std::vector<Import> imports;
    std::vector<Function> functions;
    std::vector<StructDecl> structs;
    std::vector<EnumDecl> enums;
    std::vector<ConstDecl> consts;
    std::vector<Module> modules;
};

} // namespace agn::ast
