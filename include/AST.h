// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Abstract Syntax Tree node definitions for the Paykan language

#pragma once

#include <algorithm>
#include <cassert>
#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace paykan {
namespace ast {

// Forward declarations
class ASTContext;

// Source location information
class SourceLocation {
  size_t LineStart;
  size_t ColumnStart;
  size_t LineEnd;
  size_t ColumnEnd;

public:
  SourceLocation() : LineStart(0), ColumnStart(0), LineEnd(0), ColumnEnd(0) {}
  SourceLocation(size_t lineStart, size_t colStart, size_t lineEnd,
                 size_t colEnd)
      : LineStart(lineStart), ColumnStart(colStart), LineEnd(lineEnd),
        ColumnEnd(colEnd) {}

  size_t getLineStart() const { return LineStart; }
  size_t getColumnStart() const { return ColumnStart; }
  size_t getLineEnd() const { return LineEnd; }
  size_t getColumnEnd() const { return ColumnEnd; }
  bool isValid() const { return LineStart > 0; }
  bool operator==(const SourceLocation &) const = default;
};

// Forward declaration — Type is defined later in this header.
class Type;

// Forward declaration — EnumDecl is defined later (after TranslationUnit) but
// referenced by TranslationUnit's member vector.
class EnumDecl;
class ImplDecl;
class TraitDecl;
class StructDecl;
class StructType;
class EnumType;
class GenericType;
class MethodTable;

// Base AST node with LLVM-style RTTI
class ASTNode {
public:
  enum NodeKind {
    // Declarations
    NK_VarDecl,
    NK_FuncDecl,
    NK_MethodDecl,
    NK_ImportDecl,
    NK_ClassDecl,
    NK_EnumDecl,
    NK_ImplDecl,
    NK_TraitDecl,
    NK_StructDecl,

    // Statements
    NK_StmtBegin,
    NK_CompoundStmt = NK_StmtBegin,
    NK_ReturnStmt,
    NK_AssignStmt,
    NK_DeclStmt,
    NK_ExprStmt,
    NK_IfStmt,
    NK_WhileStmt,
    NK_ForStmt,
    NK_BreakStmt,
    NK_ContinueStmt,
    NK_MemberAssignStmt,
    NK_MatchStmt,
    NK_SubscriptAssignStmt,
    NK_LockStmt,  // `lock c as v: edit { }` (the concurrency prototype)
    NK_RaiseStmt, // `raise e;` (docs/language/20-errors.md)
    NK_DestructureStmt,
    NK_StmtEnd = NK_DestructureStmt,

    // Expressions
    NK_IntegerLiteral,
    NK_FloatLiteral,
    NK_BoolLiteral,
    NK_CharLiteral,
    NK_NoneLiteral,
    NK_StringLiteral,
    NK_UnaryExpr,
    NK_BinaryExpr,
    NK_Identifier,
    NK_CallExpr,
    NK_MethodCallExpr,
    NK_TernaryExpr,
    NK_MemberAccessExpr,
    NK_ArrayLiteralExpr,
    NK_SubscriptExpr,
    NK_EnumValueExpr,
    NK_TupleLiteralExpr,
    NK_TupleIndexExpr,
    NK_CallValueExpr,
    NK_TryExpr,    // `try e` (docs/language/20-errors.md)
    NK_LambdaExpr, // must stay the last Expr kind (see Expr::classof)

    // Types
    NK_BuiltinType,
    NK_ClassType,
    NK_ArrayType,
    NK_FixedArrayType,
    NK_OptionalType,
    NK_EnumType,
    NK_TupleType,
    NK_StructType, // a TupleType with a name and named fields (see TupleType)
    NK_SliceType,
    NK_AtomicCellType, // `atomic int` (the concurrency prototype)
    NK_TaskType,      // the result of an async call (the concurrency prototype)
    NK_QualifiedType, // `shared view T`, `const T`, ... as written (the
                      // prototype)
    NK_PoisonType,
    NK_NoneType, // a `None` not yet given its optional type (Sema-internal)
    NK_FunctionType,
    NK_FallibleType, // `T ! E`, `! E` (docs/language/20-errors.md)
    NK_ErrorSetType, // `A | B`, a set's value (Sema-internal)
    NK_GenericType,  // must stay the last Type kind (see Type::classof)

    // Match arm (child of MatchStmt, not a Stmt itself)
    NK_MatchArm,

    // Top-level
    NK_TranslationUnit,
  };

private:
  const NodeKind Kind;
  const SourceLocation Loc;

public:
  ASTNode(NodeKind K, SourceLocation loc) : Kind(K), Loc(loc) {}
  virtual ~ASTNode() = default;

  NodeKind getKind() const { return Kind; }
  SourceLocation getLocation() const { return Loc; }
};

// Concept for valid AST node types: must derive from ASTNode and provide
// LLVM-style RTTI via a static classof method.
template <typename T>
concept ASTNodeType =
    std::derived_from<T, ASTNode> && requires(const ASTNode *n) {
      { T::classof(n) } -> std::same_as<bool>;
    };

// -- LLVM-style RTTI free functions

template <ASTNodeType T> bool isa(const ASTNode *n) { return T::classof(n); }

template <ASTNodeType T> T *cast(ASTNode *n) {
  assert(isa<T>(n) && "Invalid cast");
  return static_cast<T *>(n);
}

template <ASTNodeType T> const T *cast(const ASTNode *n) {
  assert(isa<T>(n) && "Invalid cast");
  return static_cast<const T *>(n);
}

template <ASTNodeType T> T *dyn_cast(ASTNode *n) {
  return n && isa<T>(n) ? cast<T>(n) : nullptr;
}

template <ASTNodeType T> const T *dyn_cast(const ASTNode *n) {
  return n && isa<T>(n) ? cast<T>(n) : nullptr;
}

// Base for all declarations
class Decl : public ASTNode {
public:
  Decl(NodeKind K, SourceLocation loc) : ASTNode(K, loc) {}

  static bool classof(const ASTNode *N) {
    return N->getKind() >= NK_VarDecl && N->getKind() <= NK_StructDecl;
  }
};

// Base for all statements
class Stmt : public ASTNode {
public:
  Stmt(NodeKind K, SourceLocation loc) : ASTNode(K, loc) {}

  static bool classof(const ASTNode *N) {
    return N->getKind() >= NK_StmtBegin && N->getKind() <= NK_StmtEnd;
  }
};

// -- Reference qualifiers (docs/design/concurrency.md, "The qualifiers")

/// How a reference is held and shared (the concurrency prototype): unique
/// (one owner, which writes through it), `shared` (aliases on one thread,
/// written through any; `shared view`, read-only), `atomic` (counted
/// atomically, read by every thread, its ordinary fields immutable and its
/// `atomic` fields cells) or `mutex` (a cell written in `lock` blocks,
/// writable always).  The bare type is the cheapest form; every word buys
/// one thing at one cost.  A qualifier belongs to a place (a variable,
/// parameter, field or result): the type it qualifies stays the plain type.
enum class QualForm : uint8_t { Unique, Shared, Atomic, Mutex };

/// The form of a reference (docs/design/concurrency.md): the bare type is
/// unique, the cheapest form, and written through its one owner; `shared`
/// buys several owners (writes through any of them; `shared view`, reads
/// only), `atomic` an object every thread holds, counted
/// atomically, whose ordinary fields are read and whose `atomic` fields are
/// cells, `mutex` an object written under a lock.  A value takes none:
/// `let` decides its storage.  `atomic` is read-only: its cells are what it
/// writes.
struct Qualifier {
  QualForm Form = QualForm::Unique;
  /// Writable through a reference of this form: a unique one always (its
  /// owner is the only one that sees the write), a `shared` one unless it
  /// is `shared view`, a `mutex` always, an `atomic` never.  So the bit
  /// varies with whether the program writes `view` after `shared`; on a place
  /// reached through another (a unique field under a `shared` receiver) it
  /// is what that root allows (qualifierOf).
  bool Mutable = true;
  /// Sema's mark on a declaration's qualifier that a template's type
  /// argument gave (#368: a `T` with T = `shared view Node`), not one written
  /// on it: a borrow keeps it, and the clone of such a value is its copy (T's
  /// own clone).  No part of the form: equality, codes and spellings ignore
  /// it, and the composite types drop it.
  bool FromArgument = false;

  /// The bare type: one owner.
  bool isUnique() const { return Form == QualForm::Unique; }
  /// Read-only through this reference: a `shared view` one, an `atomic`
  /// one, or a place
  /// reached through such a root.  No ordinary field is written through a
  /// reference of this form, though an `atomic T`'s own `atomic` fields are
  /// cells, each written by an atomic operation of its own
  /// (checkAtomicMemberAssign).
  bool isConst() const { return !Mutable; }
  bool operator==(const Qualifier &o) const {
    return Form == o.Form && Mutable == o.Mutable;
  }
  /// The form alone, without Sema's mark.
  Qualifier form() const { return {Form, Mutable}; }
  /// The spelling: "", "shared", "shared view", "atomic" or "mutex".
  const char *spelling() const;
  /// A small number naming the form, for the keys that intern the types a
  /// qualified part belongs to (ASTContext).
  uint8_t code() const {
    return static_cast<uint8_t>(static_cast<uint8_t>(Form) << 1 | Mutable);
  }
  /// `shared`, `shared view` or `atomic`: a reference that several owners
  /// hold, so its copy is another owner (Copyable).
  bool isSharedForm() const {
    return Form == QualForm::Shared || Form == QualForm::Atomic;
  }
};

/// The codes of @p quals (Qualifier::code), for interning keys.
inline std::vector<uint8_t>
qualifierCodes(const std::vector<Qualifier> &quals) {
  std::vector<uint8_t> out;
  out.reserve(quals.size());
  for (const Qualifier &q : quals)
    out.push_back(q.code());
  return out;
}

// Base for all expressions
class Expr : public ASTNode {
  Type *ResolvedType = nullptr; // set by Sema after type-checking
  // Set by Sema when the value undergoes an implicit conversion at its use
  // site: a primitive flowing into an optional primitive slot (`int` ->
  // `int?`: the coerced type is the optional and the lowering makes the
  // value its present value, see wrapsInOptional).  nullptr = no conversion.
  Type *CoercedType = nullptr;
  // Set by Sema when the value converts into a result or an error set's
  // value at its use (docs/language/20-errors.md, "Conversions"): a value
  // into a result as its success, a result into one with a larger set, an
  // error into a set value, a set value into a larger one.  The type is the
  // destination's; the lowering builds the destination's carrier from the
  // value.  nullptr = no such conversion.
  Type *ResultCoercion = nullptr;
  // Set by Sema when a value with `edit` elements (docs/language/
  // 09-arrays.md, "Borrowed elements") flows into a slot whose elements
  // hold values (`[int; 2]` of a `[edit int; 2]`, or a `view` of one): the
  // value the slot takes, with each `edit` element read out of its place.
  // A fixed-size array into a slice takes the array the slice views.
  // nullptr = no such conversion.
  Type *EditsReadInto = nullptr;
  // Set by Sema on a call of a function or method with an `edit` result
  // (`-> edit T`): its value is the storage it names, not a temporary.
  bool InoutResult = false;
  // Set by Sema on a place a call may change: an argument passed to an
  // `edit` parameter, and the receiver of a struct's method that is not a
  // `view fn` (its `self` is the receiver's storage).
  bool ChangedByCall = false;
  // Set by Sema on an argument passed to a `view` parameter: the callee
  // reads it where it is for the whole call (a value held in memory is
  // passed by its address and not copied).
  bool ViewedByCall = false;
  // Set by Sema when a unique value flows into a `mutex` or `atomic` slot
  // (the concurrency prototype): the lowering makes a cell of it, or
  // freezes it, at this use.
  QualForm Materialize = QualForm::Unique;
  // Set by Sema when a value flows into a slot of an `atomic` type (a
  // parameter, a result): the slot's type; the lowering makes a new cell
  // holding the value at this use.
  Type *NewAtomicCell = nullptr;
  // Set by Sema on a call or a `move` with a move-only value (#368): the
  // text of the first place it may move that value out of that is not on
  // an owned path, and whether every such place starts at a parameter of
  // the function it is written in.  Null for none.
  const std::string *MovedFrom = nullptr;
  bool MovedFromParam = false;
  const Expr *MovedInto = nullptr;
  // Set by Sema on a part read out of a temporary into an owner (`let g =
  // make().g;`, #378) when the part runs a struct's `__deinit__`: the part
  // leaves the temporary, which ends with the statement, so the lowering
  // moves it and the temporary lets go of it without its `__deinit__`.
  bool LeavesTemporary = false;
  // Set by Sema on a unique `Str` (or the `Obj` one is seen as) where it is
  // stored in a place a string may be changed through or several names hold
  // (#363): a writable slot, a field, an element or a payload, what an `edit`
  // binding names, a native function's parameter, a slot of any other form
  // (`shared view`, `shared`, `atomic`, `mutex`), and a
  // temporary that is the receiver of `concat`.  Its value is not a literal's
  // shared static object there: the lowering makes a literal a new string, and
  // any other value its own (PaykanString_owned).  A by-value parameter is
  // not marked by its callers alone: the function makes it its own
  // (ModuleLowering::declareParam), as a function value's type and an
  // overridden method's signature do not say how the body uses it.
  bool Unshared = false;
  // Set by Sema on an expression whose value is an `atomic` cell that its use
  // reads as the number the cell holds: a cell a place names loads where it
  // is typed (Identifier, MemberAccessExpr, TupleIndexExpr), but one that is
  // no place -- a call's `view atomic int` result -- is the cell until a use
  // reads it.  The lowering emits the atomic load (emitExpr).
  bool LoadsCell = false;

public:
  Expr(NodeKind K, SourceLocation loc) : ASTNode(K, loc) {}

  void setLeavesTemporary(bool v = true) { LeavesTemporary = v; }
  bool leavesTemporary() const { return LeavesTemporary; }
  void setUnshared(bool v = true) { Unshared = v; }
  bool isUnshared() const { return Unshared; }
  void setLoadsCell(bool v = true) { LoadsCell = v; }
  bool loadsCell() const { return LoadsCell; }

  void setMovedFrom(const std::string *place, bool fromParam,
                    const Expr *into = nullptr) {
    MovedFrom = place;
    MovedFromParam = fromParam;
    MovedInto = into;
  }
  const std::string *getMovedFrom() const { return MovedFrom; }
  bool isMovedFromParam() const { return MovedFromParam; }
  /// The owned place a `mem::swap` put the value in; null for a call whose
  /// result is the value.
  const Expr *getMovedInto() const { return MovedInto; }

  void setMaterialize(QualForm form) { Materialize = form; }
  QualForm getMaterialize() const { return Materialize; }

  void setNewAtomicCell(Type *atomicTy) { NewAtomicCell = atomicTy; }
  Type *getNewAtomicCell() const { return NewAtomicCell; }

  void setResolvedType(Type *ty) { ResolvedType = ty; }
  Type *getResolvedType() const { return ResolvedType; }

  void setCoercedType(Type *ty) { CoercedType = ty; }
  Type *getCoercedType() const { return CoercedType; }

  void setResultCoercion(Type *ty) { ResultCoercion = ty; }
  Type *getResultCoercion() const { return ResultCoercion; }

  void setEditsReadInto(Type *ty) { EditsReadInto = ty; }
  Type *getEditsReadInto() const { return EditsReadInto; }

  void setInoutResult(bool inout) { InoutResult = inout; }
  bool isInoutResult() const { return InoutResult; }

  void setChangedByCall(bool changed) { ChangedByCall = changed; }
  bool isChangedByCall() const { return ChangedByCall; }

  void setViewedByCall(bool viewed) { ViewedByCall = viewed; }
  bool isViewedByCall() const { return ViewedByCall; }

  static bool classof(const ASTNode *N) {
    return N->getKind() >= NK_IntegerLiteral && N->getKind() <= NK_LambdaExpr;
  }
};

// -- Operator enums (at namespace scope so Type can reference them)

enum class UnaryOpcode {
  Neg,    // -
  Not,    // !
  BitNot, // ~ (docs/design/bitwise.md)
  Move,   // move x: x's value, which x no longer holds (the prototype)
  Await,  // await t: the result of task t, waited for (the prototype)
  Count,
};

enum class BinaryOpcode {
  // Arithmetic
  Add, // +
  Sub, // -
  Mul, // *
  Div, // /
  Mod, // %
  // Relational
  Lt, // <
  Gt, // >
  Le, // <=
  Ge, // >=
  Eq, // ==
  Ne, // !=
  // Logical
  And, // &&
  Or,  // ||
  // Bitwise, on the unsigned types (docs/design/bitwise.md)
  BitAnd, // &
  BitOr,  // |
  BitXor, // ^
  Shl,    // <<
  Shr,    // >>, logical
  Count,
};

// A type holds the operators it has as 32-bit masks (Type::UnaryOps and
// Type::BinaryOps).
static_assert(static_cast<unsigned>(UnaryOpcode::Count) <= 32 &&
              static_cast<unsigned>(BinaryOpcode::Count) <= 32);

/// How many times a struct, enum or class type has changed what it holds
/// or how it behaves so far (a field, a method, a variant, an opt-out, a
/// superclass): an answer about what a type holds lasts while this count is
/// the same (Sema::TypeQueryCache).
uint64_t typeChanges();
/// Counts one such change (typeChanges).
void noteTypeChange();

// Base for all types
class Type : public ASTNode {
  uint32_t UnaryOps = 0;  // bitmask of supported UnaryOpcode values
  uint32_t BinaryOps = 0; // bitmask of supported BinaryOpcode values

public:
  Type(NodeKind K, SourceLocation loc) : ASTNode(K, loc) {}

  /// Register a unary operator. Returns true if newly added, false if already
  /// present.
  bool addUnaryOp(UnaryOpcode op) {
    uint32_t bit = 1u << static_cast<unsigned>(op);
    if (UnaryOps & bit)
      return false;
    UnaryOps |= bit;
    return true;
  }

  /// Register a binary operator. Returns true if newly added, false if already
  /// present.
  bool addBinaryOp(BinaryOpcode op) {
    uint32_t bit = 1u << static_cast<unsigned>(op);
    if (BinaryOps & bit)
      return false;
    BinaryOps |= bit;
    return true;
  }

  /// Returns true if the unary operator is defined for this type.
  bool hasUnaryOp(UnaryOpcode op) const {
    return (UnaryOps >> static_cast<unsigned>(op)) & 1u;
  }

  /// Returns true if the binary operator is defined for (this, rhs).
  bool hasBinaryOp(BinaryOpcode op, const Type *rhs) const {
    return hasOp(op) && rhs->hasOp(op);
  }

  /// Returns true if this type supports the given binary operator at all.
  bool hasOp(BinaryOpcode op) const {
    return (BinaryOps >> static_cast<unsigned>(op)) & 1u;
  }

  /// The methods this type declares (MethodTable), or null for a type that
  /// declares none: every type but the three a program names, a class, a
  /// struct and an enum.  A class keeps its vtable on top of the table.
  virtual MethodTable *methods() { return nullptr; }
  const MethodTable *methods() const {
    return const_cast<Type *>(this)->methods();
  }

  static bool classof(const ASTNode *N) {
    return N->getKind() >= NK_BuiltinType && N->getKind() <= NK_GenericType;
  }
};

// Variable declaration with explicit type (x: int = 10), a `let` local
// (let x = 10;), which cannot be reassigned, or a `weak` local or field
// (y: weak Point? = x;), which holds a weak reference
// (docs/language/16-memory.md, "Weak references").
// How a parameter or a local is held
// (docs/language/03-functions.md, "Parameter modes"): by value (the
// default), `view` (read-only) or `edit` (another name for the caller's
// storage, or for a place).
enum class ParamMode : uint8_t { Value, View, Inout };

/// The keyword of @p m: "view" or "edit" ("" for Value).
const char *paramModeName(ParamMode m);

class VarDecl : public Decl {
private:
  const std::string *Name; // points into ASTContext::StringPool (stable)
  Type *VarType;
  Expr *InitExpr;
  bool Let = false;
  bool Weak = false;
  Qualifier Qual; // `x: shared view T = e;` (set by Sema; the prototype)
  ParamMode Mode = ParamMode::Value; // `x: view = e;`, `x: edit = p;`

public:
  VarDecl(SourceLocation loc, const std::string &internedName, Type *type,
          Expr *init)
      : Decl(NK_VarDecl, loc), Name(&internedName), VarType(type),
        InitExpr(init) {}

  const std::string &getName() const { return *Name; }
  Type *getType() const { return VarType; }
  /// Sema writes the canonical (resolved) type back over the parser's
  /// annotation so later passes never see a source-located stub or an
  /// unresolved generic type application (GenericType).
  void setType(Type *ty) { VarType = ty; }
  Expr *getInitExpr() const { return InitExpr; }

  /// Declared with `let`: the variable cannot be reassigned.
  bool isLet() const { return Let; }
  void setLet(bool let) { Let = let; }

  /// Declared with `weak`: the variable or field holds a weak reference to
  /// its object (its type is `T?` of a class `T`, and it reads as None once
  /// the object is destroyed).
  bool isWeak() const { return Weak; }
  void setWeak(bool weak) { Weak = weak; }

  /// The reference's qualifier (docs/design/concurrency.md), which Sema
  /// records from the annotation (or infers): how the lowering holds it.
  const Qualifier &getQualifier() const { return Qual; }
  void setQualifier(Qualifier q) { Qual = q; }
  bool isShared() const { return Qual.Form == QualForm::Shared; }

  /// A local borrow (docs/language/02-basics.md, "Local borrows"):
  /// `view` or `edit`; Value for any other declaration.
  ParamMode getMode() const { return Mode; }
  void setMode(ParamMode mode) { Mode = mode; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_VarDecl; }
};

// A single function parameter.
struct Param {
  const std::string *Name; // points into ASTContext::StringPool (stable)
  Type *ParamType;
  ParamMode Mode = ParamMode::Value; // `x: view int`, `x: edit int`
  Qualifier Qual;                    // `x: shared view T` (set by Sema)
  /// Where it is written, `x: int`: its function's location for one the
  /// compiler declares, or one read from an AST without it.
  SourceLocation Loc;

  const std::string &getName() const { return *Name; }
};

/// The modes of a callee's parameters, with their names for diagnostics.
/// Empty when every parameter is passed by value, as a callee's whose
/// declaration is not at hand (a builtin) is.
struct ParamModes {
  std::vector<ParamMode> Modes;
  std::vector<std::string> Names;
  /// How the result is returned: a copy, or a borrow (`-> view T`) of what
  /// the function was given as one (docs/language/03-functions.md,
  /// "Borrowed results").
  ParamMode Result = ParamMode::Value;

  bool empty() const { return Modes.empty(); }
  ParamMode mode(size_t i) const {
    return i < Modes.size() ? Modes[i] : ParamMode::Value;
  }
  std::string name(size_t i) const {
    return i < Names.size() ? Names[i] : std::string();
  }
  bool operator==(const ParamModes &) const = default;
};

/// The modes of @p params (empty when none has one).
ParamModes paramModes(const std::vector<Param> &params);

// Forward declaration for FuncDecl body.
class CompoundStmt;

/// The traits each type parameter must implement (`<T is Showable & Eq>`), as
/// written: empty, or one (possibly empty) list per type parameter.
using TypeParamBounds = std::vector<std::vector<Type *>>;

// Free function declaration:  fn name(params) -> retType { body }
//
// A generic function (`fn first<T>(xs: view [T]) -> T`) carries its type
// parameter names in TypeParams.  Such a declaration is a template: Sema never
// checks it directly but instantiates it per distinct type-argument tuple by
// cloning it with the type parameters substituted (see ASTClone.h).
class FuncDecl : public Decl {
private:
  const std::string *Name; // points into ASTContext::StringPool (stable)
  std::vector<Param> Params;
  Type *ReturnType; // nullptr means void
  CompoundStmt *Body;
  // Type parameter names (interned); empty for an ordinary function.
  std::vector<const std::string *> TypeParams;
  TypeParamBounds Bounds;
  // An instantiation's type arguments, in TypeParams order; empty for a
  // declaration written by hand.
  std::vector<Type *> TypeArgs;
  // An instance of a generic native function: the parameters, and whether
  // the result, its template typed by a bare type parameter (`x: view T`,
  // `-> T`), which cross into C by address.
  std::vector<bool> ByAddress;
  bool ResultByAddress = false;
  // The C symbol of a `native fn` (interned), which has no Body; nullptr for
  // an ordinary function (#198).
  const std::string *NativeSymbol = nullptr;
  bool View = false;   // `view fn`: a method that does not change `self`
  bool Static = false; // `static fn`: an `impl` block's function, no `self`
  bool Async = false;  // `async fn`: a task (docs/design/concurrency.md)
  bool Shared = false; // `shared fn`: a method whose `self` is shared
  // `atomic fn`: a method that writes its object's `atomic` fields and
  // nothing else of it, so an `atomic` receiver may call it where a plain
  // `fn`, which may write any field, is refused (docs/language/
  // 19-concurrency.md).
  bool AtomicMethod = false;
  // Written `___init__` (Names.h): the initializer, private to its module.
  bool ModulePrivateInit = false;
  bool InferredResult = false; // `fn double(x: int) => x * 2;`
  // The `clone` Sema derives for an empty `impl Cloneable for` block
  // (#369): no Body; the lowering emits it from the class's fields.
  bool DerivedClone = false;
  ParamMode ResultMode = ParamMode::Value; // `-> view T`
  Qualifier ResultQual;                    // `-> shared view T` (set by Sema)

public:
  FuncDecl(SourceLocation loc, const std::string &internedName,
           std::vector<Param> params, Type *retTy, CompoundStmt *body,
           std::vector<const std::string *> typeParams = {})
      : Decl(NK_FuncDecl, loc), Name(&internedName), Params(std::move(params)),
        ReturnType(retTy), Body(body), TypeParams(std::move(typeParams)) {}

  const std::string &getName() const { return *Name; }
  /// Sema names an `impl` block's `static fn` after its type (`A::make`).
  void setName(const std::string &internedName) { Name = &internedName; }
  const std::vector<Param> &getParams() const { return Params; }
  /// Mutable access for Sema's canonical-type write-back (see VarDecl).
  std::vector<Param> &getMutableParams() { return Params; }
  Type *getReturnType() const { return ReturnType; }
  void setReturnType(Type *ty) { ReturnType = ty; }
  CompoundStmt *getBody() const { return Body; }

  const std::vector<const std::string *> &getTypeParams() const {
    return TypeParams;
  }
  bool isGeneric() const { return !TypeParams.empty(); }
  const TypeParamBounds &getTypeParamBounds() const { return Bounds; }
  void setTypeParamBounds(TypeParamBounds b) { Bounds = std::move(b); }

  /// The type arguments Sema instantiated this function with (`first<int>`);
  /// a native one passes C a description of each.
  const std::vector<Type *> &getTypeArgs() const { return TypeArgs; }
  void setTypeArgs(std::vector<Type *> args) { TypeArgs = std::move(args); }

  /// For an instance of a generic native function: parameter @p i, or the
  /// result, crosses into C by address (its template typed it `T`).
  bool paramByAddress(size_t i) const {
    return i < ByAddress.size() && ByAddress[i];
  }
  bool resultByAddress() const { return ResultByAddress; }
  void setByAddress(std::vector<bool> params, bool result) {
    ByAddress = std::move(params);
    ResultByAddress = result;
  }

  bool isNative() const { return NativeSymbol != nullptr; }
  const std::string &getNativeSymbol() const { return *NativeSymbol; }
  void setNativeSymbol(const std::string &internedSymbol) {
    NativeSymbol = &internedSymbol;
  }

  /// Declared `view fn`: a method whose body does not change `self`
  /// (docs/language/05-classes.md, "Methods that don't change self").
  bool isView() const { return View; }
  void setView(bool view) { View = view; }

  /// Declared `shared fn` (or `shared view fn`): a method whose `self` is
  /// `shared T` (`shared view T`), a Copyable reference it may return, pass
  /// or store; called only on a receiver held that way
  /// (docs/language/05-classes.md, "Methods that hand on self").
  bool isShared() const { return Shared; }
  void setShared(bool shared) { Shared = shared; }
  /// `atomic fn`: writes its object's `atomic` fields and nothing else of it.
  bool isAtomicMethod() const { return AtomicMethod; }
  void setAtomicMethod(bool v) { AtomicMethod = v; }

  /// Declared `static fn` in an `impl` block: called as `Type::name()`.
  bool isStatic() const { return Static; }
  void setStatic(bool isStatic) { Static = isStatic; }
  /// Declared `async fn`: a call of it starts a task whose `await` is the
  /// function's result (the concurrency prototype).
  bool isAsync() const { return Async; }
  void setAsync(bool async) { Async = async; }
  /// Written `___init__`: the initializer, private to its module (Names.h).
  bool isModulePrivateInit() const { return ModulePrivateInit; }
  void setModulePrivateInit(bool v) { ModulePrivateInit = v; }

  /// `-> view T` (or `-> edit T`): the result is a borrow of what the
  /// function was given as one; Value for a copy.
  ParamMode getResultMode() const { return ResultMode; }
  void setResultMode(ParamMode mode) { ResultMode = mode; }
  /// `-> shared view T`: the result's qualifier (the concurrency prototype).
  const Qualifier &getResultQual() const { return ResultQual; }
  void setResultQual(Qualifier q) { ResultQual = q; }

  /// Written `fn double(x: int) => x * 2;`, with no result type: the result
  /// type is the type of the expression, which the parser makes the body's
  /// one `return` (docs/language/03-functions.md).  Sema sets the result
  /// type from it.
  bool hasInferredResult() const { return InferredResult; }
  void setInferredResult(bool v) { InferredResult = v; }
  bool isDerivedClone() const { return DerivedClone; }
  void setDerivedClone(bool v) { DerivedClone = v; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_FuncDecl; }
};

// Compound statement (block)
class CompoundStmt : public Stmt {
private:
  std::vector<Stmt *> Statements;

public:
  explicit CompoundStmt(SourceLocation loc) : Stmt(NK_CompoundStmt, loc) {}
  CompoundStmt(SourceLocation loc, std::vector<Stmt *> stmts)
      : Stmt(NK_CompoundStmt, loc), Statements(std::move(stmts)) {}

  void addStatement(Stmt *stmt) { Statements.push_back(stmt); }
  const std::vector<Stmt *> &getStatements() const { return Statements; }
  size_t size() const { return Statements.size(); }
  bool empty() const { return Statements.empty(); }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_CompoundStmt;
  }
};

// Return statement
class ReturnStmt : public Stmt {
private:
  Expr *ReturnValue;

public:
  ReturnStmt(SourceLocation loc, Expr *value = nullptr)
      : Stmt(NK_ReturnStmt, loc), ReturnValue(value) {}

  Expr *getReturnValue() const { return ReturnValue; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_ReturnStmt;
  }
};

// `raise e;` (docs/language/20-errors.md): the function leaves with the error
// @p error, as a `return` leaves with a value.  A statement of its own, not a
// flag on ReturnStmt: whatever takes a ReturnStmt for a success must not take
// a raise for one.
class RaiseStmt : public Stmt {
private:
  Expr *Error;

public:
  RaiseStmt(SourceLocation loc, Expr *error)
      : Stmt(NK_RaiseStmt, loc), Error(error) {}

  /// The error the function leaves with.
  Expr *getError() const { return Error; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_RaiseStmt; }
};

// Forward declaration — Identifier is defined below with the other Expr nodes.
class Identifier;

// Assignment statement
class AssignStmt : public Stmt {
public:
  /// What an assignment to an `atomic` variable or field does (the
  /// prototype): a store of the value, `x += e` / `x -= e` as one atomic
  /// add, or, for a field in `__init__`, the cell of an `atomic` handle.
  enum class AtomicKind : uint8_t { None, Store, Add, Sub, Cell };

private:
  Identifier *LHS; // preserves source location of the target variable
  Expr *Value;
  AtomicKind Atomic = AtomicKind::None;

public:
  AssignStmt(SourceLocation loc, Identifier *lhs, Expr *value)
      : Stmt(NK_AssignStmt, loc), LHS(lhs), Value(value) {}

  Identifier *getLHS() const { return LHS; }
  AtomicKind getAtomicKind() const { return Atomic; }
  void setAtomicKind(AtomicKind k) { Atomic = k; }
  // Convenience: callers that only need the name string.
  // Defined as inline below, after Identifier is fully declared.
  inline const std::string &getVarName() const;
  Expr *getValue() const { return Value; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_AssignStmt;
  }
};

// Declaration statement (wraps a Decl to use it in statement context)
class DeclStmt : public Stmt {
private:
  Decl *Declaration;

public:
  DeclStmt(SourceLocation loc, Decl *decl)
      : Stmt(NK_DeclStmt, loc), Declaration(decl) {}

  Decl *getDecl() const { return Declaration; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_DeclStmt; }
};

// Expression statement (wraps an Expr to use it in statement context)
class ExprStmt : public Stmt {
private:
  Expr *Expression;

public:
  ExprStmt(SourceLocation loc, Expr *expr)
      : Stmt(NK_ExprStmt, loc), Expression(expr) {}

  Expr *getExpr() const { return Expression; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_ExprStmt; }
};

// If statement (with optional else branch — else-if chains are nested IfStmts)
class IfStmt : public Stmt {
private:
  Expr *Condition;
  Stmt *ThenBranch;
  Stmt *ElseBranch; // nullptr if no else; IfStmt* for else-if chains

public:
  IfStmt(SourceLocation loc, Expr *cond, Stmt *thenBranch,
         Stmt *elseBranch = nullptr)
      : Stmt(NK_IfStmt, loc), Condition(cond), ThenBranch(thenBranch),
        ElseBranch(elseBranch) {}

  Expr *getCondition() const { return Condition; }
  Stmt *getThenBranch() const { return ThenBranch; }
  Stmt *getElseBranch() const { return ElseBranch; }
  bool hasElse() const { return ElseBranch != nullptr; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_IfStmt; }
};

// While loop
class WhileStmt : public Stmt {
private:
  Expr *Condition;
  Stmt *Body;

public:
  WhileStmt(SourceLocation loc, Expr *cond, Stmt *body)
      : Stmt(NK_WhileStmt, loc), Condition(cond), Body(body) {}

  Expr *getCondition() const { return Condition; }
  Stmt *getBody() const { return Body; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_WhileStmt; }
};

// Range loop (docs/language/02-basics.md, "for"):
//
//   for i in start..end { body }            -- start, start+1, ..., end-1
//   for i: u8 in start..=end step s { body } -- `..=` includes the end
//
// The loop variable is a VarDecl with no initializer: its name, and its type
// annotation or null (Sema writes the resolved type back).  The step is
// null when not written (1).  The start, end and step are evaluated once,
// in that order, before the first iteration.
class ForStmt : public Stmt {
public:
  /// A reduction of a `parallel for` (docs/design/concurrency.md): an
  /// outer numeric variable the body changes only by `s += e`, `s -= e` or
  /// `s *= e`.
  struct Reduction {
    const std::string *Name;
    BinaryOpcode Op; // Add, Sub or Mul
  };

private:
  VarDecl *Var;
  Expr *Start;
  Expr *End;
  Expr *Step; // may be null
  bool Inclusive;
  Stmt *Body;
  bool Parallel = false; // `parallel for` (the concurrency prototype)
  std::vector<Reduction> Reductions; // set by Sema

public:
  ForStmt(SourceLocation loc, VarDecl *var, Expr *start, Expr *end, Expr *step,
          bool inclusive, Stmt *body)
      : Stmt(NK_ForStmt, loc), Var(var), Start(start), End(end), Step(step),
        Inclusive(inclusive), Body(body) {}

  VarDecl *getVar() const { return Var; }
  Expr *getStart() const { return Start; }
  Expr *getEnd() const { return End; }
  Expr *getStep() const { return Step; }
  bool hasStep() const { return Step != nullptr; }
  /// `..=`: the end is one of the values.
  bool isInclusive() const { return Inclusive; }
  Stmt *getBody() const { return Body; }

  /// `parallel for`: the iterations are independent and may run on several
  /// threads (the concurrency prototype).
  bool isParallel() const { return Parallel; }
  void setParallel(bool parallel) { Parallel = parallel; }
  const std::vector<Reduction> &getReductions() const { return Reductions; }
  void addReduction(const std::string &internedName, BinaryOpcode op) {
    for (const Reduction &r : Reductions)
      if (r.Name == &internedName)
        return;
    Reductions.push_back({&internedName, op});
  }

  /// The step's value when it is a constant: 1 when not written, an integer
  /// literal, or a negated one.
  std::optional<int64_t> constantStep() const;

  static bool classof(const ASTNode *N) { return N->getKind() == NK_ForStmt; }
};

// Break statement
class BreakStmt : public Stmt {
public:
  explicit BreakStmt(SourceLocation loc) : Stmt(NK_BreakStmt, loc) {}
  static bool classof(const ASTNode *N) { return N->getKind() == NK_BreakStmt; }
};

// Continue statement
class ContinueStmt : public Stmt {
public:
  explicit ContinueStmt(SourceLocation loc) : Stmt(NK_ContinueStmt, loc) {}
  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_ContinueStmt;
  }
};

// Member field assignment: receiver.field = value  (e.g. self.x = 1)
class MemberAssignStmt : public Stmt {
private:
  Expr *Receiver;
  const std::string *FieldName; // points into ASTContext::StringPool (stable)
  Expr *Value;
  bool CompletesInit = false; // set by Sema (see completesInit)
  bool Compound = false;
  // Set by Sema on an assignment to an `atomic` field (the prototype).
  AssignStmt::AtomicKind Atomic = AssignStmt::AtomicKind::None;

public:
  MemberAssignStmt(SourceLocation loc, Expr *receiver,
                   const std::string &internedField, Expr *value)
      : Stmt(NK_MemberAssignStmt, loc), Receiver(receiver),
        FieldName(&internedField), Value(value) {}

  Expr *getReceiver() const { return Receiver; }
  const std::string &getFieldName() const { return *FieldName; }
  Expr *getValue() const { return Value; }
  /// Set by Sema in a class's `__init__`: this assignment gives the last
  /// field of the class's body its value, on every path that reaches it, so
  /// the object becomes one of the class here (docs/language/05-classes.md,
  /// "Every field before self").
  bool completesInit() const { return CompletesInit; }
  void setCompletesInit(bool completes) { CompletesInit = completes; }
  AssignStmt::AtomicKind getAtomicKind() const { return Atomic; }
  void setAtomicKind(AssignStmt::AtomicKind k) { Atomic = k; }
  /// `recv.field op= e`: the value is the BinaryExpr `recv.field op e`,
  /// whose left operand is a copy of the target.  The target's parts are
  /// evaluated once, for the read and the write.
  bool isCompound() const { return Compound; }
  void setCompound(bool compound) { Compound = compound; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_MemberAssignStmt;
  }
};

// Index-assignment statement: array[index] = value
class SubscriptAssignStmt : public Stmt {
private:
  Expr *Array;
  Expr *Index;
  Expr *Value;
  bool Compound = false;
  AssignStmt::AtomicKind Atomic = AssignStmt::AtomicKind::None;

public:
  SubscriptAssignStmt(SourceLocation loc, Expr *array, Expr *index, Expr *value)
      : Stmt(NK_SubscriptAssignStmt, loc), Array(array), Index(index),
        Value(value) {}

  Expr *getArray() const { return Array; }
  Expr *getIndex() const { return Index; }
  Expr *getValue() const { return Value; }

  /// An element of an `atomic` array: the one atomic operation it is.
  void setAtomicKind(AssignStmt::AtomicKind k) { Atomic = k; }
  AssignStmt::AtomicKind getAtomicKind() const { return Atomic; }
  /// `array[index] op= e`, as MemberAssignStmt::isCompound.
  bool isCompound() const { return Compound; }
  void setCompound(bool compound) { Compound = compound; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_SubscriptAssignStmt;
  }
};

// A single arm of a match statement.
//
//   TypeName { body }             -- type arm, no variable binding
//   binding: TypeName { body }    -- type arm, with variable binding
//   binding: view TypeName { }    -- type arm whose binding borrows the
//                                    subject (`view` or `edit`)
//   literal { body }              -- value arm (e.g. "Hi" { ... }, 42 { ... })
//   _ { body }                    -- wildcard (catch-all)
//   ! e: TypeName { body }        -- error arm: a type arm marked `!`, which
//                                    takes an error of a result, never its
//                                    value (docs/language/20-errors.md)
//
// An arm is exactly one of: type arm (ArmType != nullptr), value arm
// (LiteralPattern != nullptr), or wildcard (both nullptr).  ArmType and
// LiteralPattern are never both set.
class MatchArm : public ASTNode {
  const std::string
      *Binding;  // points into ASTContext::StringPool (stable); "" = no binding
  Type *ArmType; // type arm: the matched type; nullptr otherwise
  Expr *LiteralPattern; // value arm: the literal to compare against; nullptr
                        // otherwise
  CompoundStmt *Body;
  ParamMode Mode = ParamMode::Value;     // a binding's borrow of the subject
  size_t BindingUses = 0;                // set by Sema (see bindingUses)
  Type *BindType = nullptr;              // see getBindType
  bool Uncounted = false;                // set by Sema (see bindsUncounted)
  bool ErrorMark = false;                // written `!` (see hasErrorMark)
  bool TakesError = false;               // set by Sema (see takesError)
  const std::string *Spelling = nullptr; // see getSpelling

public:
  // Type arm (or wildcard when armType == nullptr).
  MatchArm(SourceLocation loc, const std::string &internedBinding,
           Type *armType, CompoundStmt *body)
      : ASTNode(NK_MatchArm, loc), Binding(&internedBinding), ArmType(armType),
        LiteralPattern(nullptr), Body(body) {}

  // Value arm: matches when the subject equals the literal pattern.
  MatchArm(SourceLocation loc, const std::string &internedBinding,
           Expr *literalPattern, CompoundStmt *body)
      : ASTNode(NK_MatchArm, loc), Binding(&internedBinding), ArmType(nullptr),
        LiteralPattern(literalPattern), Body(body) {}

  bool isWildcard() const {
    return ArmType == nullptr && LiteralPattern == nullptr;
  }
  bool isLiteral() const { return LiteralPattern != nullptr; }
  bool hasBinding() const { return !Binding->empty(); }
  const std::string &getBinding() const { return *Binding; }
  Type *getArmType() const { return ArmType; }
  void setArmType(Type *t) { ArmType = t; }
  /// The type of the binding: the arm's, but for an arm of a template's
  /// instantiation naming a type parameter `T` bound to an optional `X?`
  /// (ASTCloner), which matches an `X` and binds it as a `T` on an optional
  /// subject (docs/language/13-generics.md).  Sema settles it.
  Type *getBindType() const { return BindType ? BindType : ArmType; }
  void setBindType(Type *t) { BindType = t; }
  Expr *getLiteralPattern() const { return LiteralPattern; }
  CompoundStmt *getBody() const { return Body; }
  /// `n: view T` or `n: edit T`: how the binding holds the subject
  /// (docs/language/08-match.md, "Borrowing the subject").
  ParamMode getMode() const { return Mode; }
  void setMode(ParamMode mode) { Mode = mode; }
  /// Set by Sema for a binding that borrows the subject: how many of the
  /// body's statements, from its first, it is used in (its last use is in
  /// the last of them; 0 when the body never uses it).  An `edit` one is
  /// written back to the subject there.
  size_t bindingUses() const { return BindingUses; }
  void setBindingUses(size_t uses) { BindingUses = uses; }
  /// Set by Sema for a binding that is a `view` of a subject that is a
  /// borrow itself, `self` or a `view` parameter, local or binding (#368):
  /// it names what the subject does without counting it, and is never
  /// assigned, moved, stored or passed to an `edit` parameter.
  bool bindsUncounted() const { return Uncounted; }
  void setBindsUncounted(bool v) { Uncounted = v; }
  /// `! e: E { }`: a type arm written with the error mark, which takes an
  /// error of the subject, never its value.  In result mode every arm that
  /// takes an error is written with it, also in a template's instance.
  bool hasErrorMark() const { return ErrorMark; }
  void setErrorMark(bool v) { ErrorMark = v; }
  /// Set by Sema on a result-mode arm that takes an error (a marked arm,
  /// or an `e: _` left only errors).  The lowering tests the error's tag
  /// for it, not the value's.
  bool takesError() const { return TakesError; }
  void setTakesError(bool v) { TakesError = v; }
  /// Set by ASTCloner on a type arm of a template's copy: the arm's type as
  /// the template's own module writes it (`err::Status`, `W<U>`, `U`), for
  /// advice that is applied to the template's source.  Interned; null on
  /// an arm no template was copied into.
  const std::string *getSpelling() const { return Spelling; }
  void setSpelling(const std::string *s) { Spelling = s; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_MatchArm; }
};

// Match statement (downcasting switch):
//
//   match expr {
//       TypeA { body }
//       ty_b: TypeB { body }
//       _ { body }
//   }
//
// Each arm either names a class type, optionally giving it a local binding,
// or is the wildcard arm (_) that catches any unmatched value.
class MatchStmt : public Stmt {
private:
  Expr *Subject;
  std::vector<MatchArm *> Arms;

public:
  MatchStmt(SourceLocation loc, Expr *subject, std::vector<MatchArm *> arms)
      : Stmt(NK_MatchStmt, loc), Subject(subject), Arms(std::move(arms)) {}

  Expr *getSubject() const { return Subject; }
  std::vector<MatchArm *> &getArms() { return Arms; }
  const std::vector<MatchArm *> &getArms() const { return Arms; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_MatchStmt; }
};

// Integer literal
class IntegerLiteral : public Expr {
private:
  int64_t Value;
  bool AboveInt64Max;

public:
  /// @p value is the literal's bits.  A literal above INT64_MAX, which only
  /// an unsigned or float context takes (docs/design/bitwise.md), is
  /// flagged with @p aboveInt64Max: its value is getUnsignedValue(), 2^63 to
  /// 2^64-1.  Any other is getValue(), signed (a negative one comes only
  /// from a match pattern or the AST interchange format's `(int -5)`).
  IntegerLiteral(SourceLocation loc, int64_t value, bool aboveInt64Max = false)
      : Expr(NK_IntegerLiteral, loc), Value(value),
        AboveInt64Max(aboveInt64Max) {}

  int64_t getValue() const { return Value; }
  uint64_t getUnsignedValue() const { return static_cast<uint64_t>(Value); }
  bool isAboveInt64Max() const { return AboveInt64Max; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_IntegerLiteral;
  }
};

// Float literal
class FloatLiteral : public Expr {
private:
  double Value;

public:
  FloatLiteral(SourceLocation loc, double value)
      : Expr(NK_FloatLiteral, loc), Value(value) {}

  double getValue() const { return Value; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_FloatLiteral;
  }
};

// Bool literal
class BoolLiteral : public Expr {
private:
  bool Value;

public:
  BoolLiteral(SourceLocation loc, bool value)
      : Expr(NK_BoolLiteral, loc), Value(value) {}

  bool getValue() const { return Value; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_BoolLiteral;
  }
};

// Char literal  ('a', '\n', etc.)
class CharLiteral : public Expr {
  char Value;

public:
  CharLiteral(SourceLocation loc, char value)
      : Expr(NK_CharLiteral, loc), Value(value) {}

  char getValue() const { return Value; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_CharLiteral;
  }
};

// None literal (null reference for class types)
class NoneLiteral : public Expr {
public:
  explicit NoneLiteral(SourceLocation loc) : Expr(NK_NoneLiteral, loc) {}

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_NoneLiteral;
  }
};

// String literal
class StringLiteral : public Expr {
private:
  std::string Value;

public:
  StringLiteral(SourceLocation loc, const std::string &value)
      : Expr(NK_StringLiteral, loc), Value(value) {}

  const std::string &getValue() const { return Value; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_StringLiteral;
  }
};

// Binary expression
class BinaryExpr : public Expr {
private:
  BinaryOpcode Op;
  Expr *LHS;
  Expr *RHS;

public:
  BinaryExpr(SourceLocation loc, BinaryOpcode op, Expr *lhs, Expr *rhs)
      : Expr(NK_BinaryExpr, loc), Op(op), LHS(lhs), RHS(rhs) {}

  BinaryOpcode getOpcode() const { return Op; }
  Expr *getLHS() const { return LHS; }
  Expr *getRHS() const { return RHS; }

  const char *getOpcodeStr() const;

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_BinaryExpr;
  }
};

// Unary expression
class UnaryExpr : public Expr {
private:
  UnaryOpcode Op;
  Expr *Operand;
  // Set by Sema on `move x.f` in a template's code whose field holds a type
  // argument's Copyable form (#368: `f: T` with T = `shared view Node`): the
  // move is the copy, and leaves the field as it is.
  bool MoveIsCopy = false;
  // Set by Sema on `await t` of a future variable that keeps its value: a
  // statement's, or one whose value is Copyable.  The await stores the value
  // in the variable, which is then its value (and gives a copy when the
  // await's value is used); otherwise the value leaves it, as a move.
  bool AwaitStores = false;

public:
  UnaryExpr(SourceLocation loc, UnaryOpcode op, Expr *operand)
      : Expr(NK_UnaryExpr, loc), Op(op), Operand(operand) {}

  UnaryOpcode getOpcode() const { return Op; }
  Expr *getOperand() const { return Operand; }
  void setMoveIsCopy(bool v) { MoveIsCopy = v; }
  bool moveIsCopy() const { return MoveIsCopy; }
  void setAwaitStores(bool v) { AwaitStores = v; }
  bool awaitStores() const { return AwaitStores; }

  const char *getOpcodeStr() const;

  static bool classof(const ASTNode *N) { return N->getKind() == NK_UnaryExpr; }
};

// `try e` (docs/language/20-errors.md): a prefix operator at the level of
// `!`, `-`, `move` and `await`, whose operand is a unary operand (it extends
// over its postfix suffixes and no further).  Its value is the success of
// what it covers; an error leaves the function, as a raise of it.  Its own
// node, not a UnaryOpcode: it is control flow, and Sema records on it what
// it covers.
class TryExpr : public Expr {
private:
  Expr *Operand;
  /// Set by Sema: the expressions inside the operand whose results the
  /// `try` unwraps, in evaluation order, and the result type of each (the
  /// expression's own resolved type is then its success type: what its
  /// value is where it is used).  The operand itself is the last one when
  /// it is a result that is not a call (`try r`).
  std::vector<Expr *> Covered;
  std::vector<Type *> CoveredTypes;

public:
  TryExpr(SourceLocation loc, Expr *operand)
      : Expr(NK_TryExpr, loc), Operand(operand) {}

  Expr *getOperand() const { return Operand; }
  const std::vector<Expr *> &getCovered() const { return Covered; }
  const std::vector<Type *> &getCoveredTypes() const { return CoveredTypes; }
  void setCovered(std::vector<Expr *> covered, std::vector<Type *> types) {
    Covered = std::move(covered);
    CoveredTypes = std::move(types);
  }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_TryExpr; }
};

// Identifier expression
class Identifier : public Expr {
private:
  const std::string *Name; // points into ASTContext::StringPool (stable)
  // Set by Sema when the name is a function used as a value (`f = square;`,
  // docs/language/14-function-types.md): the function's name as the lowering
  // knows it (the spelling, or, inside another module's template, that
  // module's qualified name), of which the lowering makes a function value.
  const std::string *FunctionRef = nullptr;
  // Set by Sema when an `atomic` variable is read as its handle (passed to
  // an `atomic` parameter), not as its value (the prototype).
  bool AtomicHandle = false;

public:
  Identifier(SourceLocation loc, const std::string &internedName)
      : Expr(NK_Identifier, loc), Name(&internedName) {}

  const std::string &getName() const { return *Name; }
  bool isAtomicHandle() const { return AtomicHandle; }
  void setAtomicHandle(bool handle) { AtomicHandle = handle; }
  void setFunctionRef(const std::string &internedName) {
    FunctionRef = &internedName;
  }
  bool isFunctionRef() const { return FunctionRef != nullptr; }
  const std::string &getFunctionRef() const { return *FunctionRef; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_Identifier;
  }
};

// Deferred inline: AssignStmt::getVarName() requires complete Identifier type.
inline const std::string &AssignStmt::getVarName() const {
  return LHS->getName();
}

// Function call expression.
//
// Also covers constructor calls (`Point(1, 2)`) and, with TypeArgs, explicit
// generic calls: `first<int>(xs)` / `Box<int>(3)`.  Sema resolves a call to a
// generic function or class template to a concrete instantiation and rewrites
// the callee name to the instantiation's canonical name (`first<int>`), so
// the lowering only ever sees ordinary calls.
class CallExpr : public Expr {
private:
  const std::string *CalleeName; // points into ASTContext::StringPool (stable)
  std::vector<Expr *> Arguments;
  // The type arguments written after the function's name (`first<int>(xs)`,
  // `Point::make<int>(1)`, `Box<int>::withTag<Str>(7, "a")`'s `Str`, and a
  // generic type's constructor, `Box<int>(1)`); empty if none.
  std::vector<Type *> TypeArgs;
  // The type arguments written after the owner type of a `static fn` or of
  // an enum's variant (#353): `Box<int>::of(1)`, `Option<int>::Some(1)`,
  // `Box<int>::withTag<Str>(7, "a")`'s `int`.  The callee's name is spelled
  // without them (`Box::of`); empty if none.
  std::vector<Type *> OwnerTypeArgs;
  // Set by Sema when the callee is a variable or parameter of function type
  // (`f(1)` with `f: (int) -> int`): a call through a function value.
  bool CalleeIsValue = false;
  EnumType *VariantEnum = nullptr; // `E::V(a, b)` (Sema)
  size_t VariantIndex = 0;

public:
  CallExpr(SourceLocation loc, const std::string &internedCallee,
           std::vector<Expr *> args, std::vector<Type *> typeArgs = {},
           std::vector<Type *> ownerTypeArgs = {})
      : Expr(NK_CallExpr, loc), CalleeName(&internedCallee),
        Arguments(std::move(args)), TypeArgs(std::move(typeArgs)),
        OwnerTypeArgs(std::move(ownerTypeArgs)) {}

  const std::string &getCalleeName() const { return *CalleeName; }
  /// Rebind the callee (Sema: generic call -> instantiation name).
  void setCalleeName(const std::string &internedCallee) {
    CalleeName = &internedCallee;
  }
  const std::vector<Expr *> &getArguments() const { return Arguments; }
  size_t getNumArguments() const { return Arguments.size(); }
  const std::vector<Type *> &getTypeArgs() const { return TypeArgs; }
  bool hasTypeArgs() const { return !TypeArgs.empty(); }
  const std::vector<Type *> &getOwnerTypeArgs() const { return OwnerTypeArgs; }
  bool hasOwnerTypeArgs() const { return !OwnerTypeArgs.empty(); }
  void setCalleeIsValue(bool v) { CalleeIsValue = v; }
  bool calleeIsValue() const { return CalleeIsValue; }
  /// Set by Sema for `E::V(a, b)`: an enum's variant made with its fields.
  void setVariant(EnumType *e, size_t index) {
    VariantEnum = e;
    VariantIndex = index;
  }
  EnumType *getVariantEnum() const { return VariantEnum; }
  size_t getVariantIndex() const { return VariantIndex; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_CallExpr; }
};

// A call of a function value that is not named: `xs[0](1)`, `t.0(x)`,
// `make()(2)` (docs/language/14-function-types.md).  A call by name is a
// CallExpr (`f(1)`, a variable of function type) or a MethodCallExpr
// (`obj.cb(1)`, a field of function type); the callee here is any other
// expression, of function type.
class CallValueExpr : public Expr {
  Expr *Callee;
  std::vector<Expr *> Arguments;

public:
  CallValueExpr(SourceLocation loc, Expr *callee, std::vector<Expr *> args)
      : Expr(NK_CallValueExpr, loc), Callee(callee),
        Arguments(std::move(args)) {}

  Expr *getCallee() const { return Callee; }
  const std::vector<Expr *> &getArguments() const { return Arguments; }
  size_t getNumArguments() const { return Arguments.size(); }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_CallValueExpr;
  }
};

// Lambda expression: `fn(x: int) -> int { return x + 1; }`
// (docs/language/14-function-types.md).
//
// A function without a name, in expression position, whose value is a
// closure: its body may use the variables of the function it is written in,
// which it captures by copy when it is evaluated.  Sema records the captures
// (the names the body uses that resolve outside the lambda, in first-use
// order, with their types) and the lambda's function type; the lowering
// makes a class per lambda holding the captures.
class LambdaExpr : public Expr {
public:
  struct Capture {
    const std::string *Name; // interned
    Type *Ty;                // canonical
    bool Weak = false;       // a `weak` variable: captured as a weak reference
    const std::string &getName() const { return *Name; }
  };

private:
  std::vector<Param> Params;
  Type *ReturnType; // nullptr means void (or, inferred, not known yet)
  CompoundStmt *Body;
  std::vector<Capture> Captures; // set by Sema
  bool CapturesSelf = false;     // `self` of a class method is among them
  bool InferredResult = false;   // `fn(x: int) => x * 2`

public:
  LambdaExpr(SourceLocation loc, std::vector<Param> params, Type *retTy,
             CompoundStmt *body)
      : Expr(NK_LambdaExpr, loc), Params(std::move(params)), ReturnType(retTy),
        Body(body) {}

  const std::vector<Param> &getParams() const { return Params; }
  std::vector<Param> &getMutableParams() { return Params; }
  Type *getReturnType() const { return ReturnType; }
  void setReturnType(Type *ty) { ReturnType = ty; }
  CompoundStmt *getBody() const { return Body; }

  const std::vector<Capture> &getCaptures() const { return Captures; }
  void addCapture(const std::string &internedName, Type *ty,
                  bool weak = false) {
    Captures.push_back({&internedName, ty, weak});
  }
  bool capturesSelf() const { return CapturesSelf; }
  void setCapturesSelf(bool v) { CapturesSelf = v; }

  /// Written `fn(x: int) => x * 2`, with no result type: the result type is
  /// the type of the expression, which the parser makes the body's one
  /// `return` (docs/language/14-function-types.md).  Sema sets the result
  /// type from it.
  bool hasInferredResult() const { return InferredResult; }
  void setInferredResult(bool v) { InferredResult = v; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_LambdaExpr;
  }
};

// Method call expression: receiver.method(args)
class MethodCallExpr : public Expr {
private:
  Expr *Receiver;
  const std::string *MethodName; // points into ASTContext::StringPool (stable)
  std::vector<Expr *> Arguments;
  // The type arguments of a generic method's call, `b.map<float>(f)` (#353);
  // empty if none are written.
  std::vector<Type *> TypeArgs;
  // Set by Sema when the name is a field of function type, not a method
  // (`obj.cb(1)` with `cb: (int) -> int`): a call through the field's value.
  bool FieldCall = false;
  // Set by Sema on `x.clone()` of a value held `shared`, `atomic` or
  // `mutex` (#368): the clone is held so too, and every reference held so is
  // the same object in it.  A reference's clone is the copy; a result's (an
  // optional's of one) clones its other parts.
  bool CloneInForm = false;
  // Set by Sema on an awaited call of an async `view fn` of a struct whose
  // receiver is storage the function does not own (#368, "Borrows across a
  // wait"): the task is lent a copy made where the call is, as another task
  // may change the storage while this one waits.
  bool SnapshotReceiver = false;
  // Set by Sema on a call of an enum's method whose receiver is an `atomic`
  // cell of the enum: the receiver is the tag read from the cell, a
  // temporary, never the cell's storage.
  bool ReadsCellReceiver = false;

public:
  MethodCallExpr(SourceLocation loc, Expr *receiver,
                 const std::string &internedMethod, std::vector<Expr *> args,
                 std::vector<Type *> typeArgs = {})
      : Expr(NK_MethodCallExpr, loc), Receiver(receiver),
        MethodName(&internedMethod), Arguments(std::move(args)),
        TypeArgs(std::move(typeArgs)) {}

  Expr *getReceiver() const { return Receiver; }
  const std::string &getMethodName() const { return *MethodName; }
  /// Rebind the method (Sema: a generic method's call -> the instantiation's
  /// name, `map<Str>`).
  void setMethodName(const std::string &internedMethod) {
    MethodName = &internedMethod;
  }
  const std::vector<Type *> &getTypeArgs() const { return TypeArgs; }
  bool hasTypeArgs() const { return !TypeArgs.empty(); }
  const std::vector<Expr *> &getArguments() const { return Arguments; }
  size_t getNumArguments() const { return Arguments.size(); }
  void setFieldCall(bool v) { FieldCall = v; }
  bool isFieldCall() const { return FieldCall; }
  void setCloneInForm(bool v) { CloneInForm = v; }
  bool cloneInForm() const { return CloneInForm; }
  void setSnapshotReceiver(bool v) { SnapshotReceiver = v; }
  bool snapshotsReceiver() const { return SnapshotReceiver; }
  void setReadsCellReceiver(bool v = true) { ReadsCellReceiver = v; }
  bool readsCellReceiver() const { return ReadsCellReceiver; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_MethodCallExpr;
  }
};

// Ternary expression (cond ? then : else)
class TernaryExpr : public Expr {
private:
  Expr *Condition;
  Expr *TrueExpr;
  Expr *FalseExpr;

public:
  TernaryExpr(SourceLocation loc, Expr *cond, Expr *trueExpr, Expr *falseExpr)
      : Expr(NK_TernaryExpr, loc), Condition(cond), TrueExpr(trueExpr),
        FalseExpr(falseExpr) {}

  Expr *getCondition() const { return Condition; }
  Expr *getTrueExpr() const { return TrueExpr; }
  Expr *getFalseExpr() const { return FalseExpr; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_TernaryExpr;
  }
};

// Member field access expression: receiver.field  (e.g. self.x, obj.count)
class MemberAccessExpr : public Expr {
private:
  Expr *Receiver;
  const std::string *FieldName; // points into ASTContext::StringPool (stable)
  // Set by Sema when an `atomic` field is read as its handle (passed to an
  // `atomic` parameter, the receiver of `exchange`), not as its value (the
  // prototype).
  bool AtomicHandle = false;

public:
  MemberAccessExpr(SourceLocation loc, Expr *receiver,
                   const std::string &internedField)
      : Expr(NK_MemberAccessExpr, loc), Receiver(receiver),
        FieldName(&internedField) {}

  Expr *getReceiver() const { return Receiver; }
  const std::string &getFieldName() const { return *FieldName; }
  bool isAtomicHandle() const { return AtomicHandle; }
  void setAtomicHandle(bool handle) { AtomicHandle = handle; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_MemberAccessExpr;
  }
};

// Builtin type (int, void, etc.)
class BuiltinType : public Type {
public:
  enum Kind {
    Int,
    Float,
    Bool,
    Char,
    Void,
    // The sized numeric types (docs/design/sized-types.md).  `int` is the
    // 64-bit signed integer and `float` the 64-bit float (Int and Float
    // above); `unsigned` is U64.  Every one is held in an 8-byte slot.
    I8,
    I16,
    I32,
    U8,
    U16,
    U32,
    U64,
    F16,
    F32,
  };
  static constexpr unsigned kNumKinds = F32 + 1;

  /// Int and the sized integer kinds, signed and unsigned.
  static bool isIntegerKind(Kind k) {
    return k == Int || (k >= I8 && k <= U64);
  }
  /// U8 .. U64.
  static bool isUnsignedKind(Kind k) { return k >= U8 && k <= U64; }
  /// Float, F16 and F32.
  static bool isFloatKind(Kind k) { return k == Float || k == F16 || k == F32; }
  static bool isNumericKind(Kind k) {
    return isIntegerKind(k) || isFloatKind(k);
  }
  /// The width in bits of an integer kind, 0 for another kind.
  static unsigned integerBits(Kind k);
  /// The width in bits of a floating-point kind, 0 for another kind.
  static unsigned floatBits(Kind k);

private:
  Kind TypeKind;

  void initOps();

public:
  BuiltinType(SourceLocation loc, Kind kind)
      : Type(NK_BuiltinType, loc), TypeKind(kind) {
    initOps();
  }

  Kind getTypeKind() const { return TypeKind; }
  bool isInteger() const { return isIntegerKind(TypeKind); }
  bool isUnsigned() const { return isUnsignedKind(TypeKind); }
  bool isFloat() const { return isFloatKind(TypeKind); }
  bool isNumeric() const { return isNumericKind(TypeKind); }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_BuiltinType;
  }
};

/// The keyword a builtin kind is printed as: `int`, `unsigned`, `float`,
/// `i8`, ... (`i64`, `u64` and `f64` are other spellings of the first three).
const char *builtinKindName(BuiltinType::Kind k);
/// The kind a type keyword names, with its alternative spellings; false when
/// @p name is not a builtin type's.
bool builtinKindOfName(std::string_view name, BuiltinType::Kind &kind);
/// The kind the parse method @p method of `Str` (`toInt` ... `toBool`,
/// names::kStrParseMethods) parses into; false when it is not one.
bool strParseKind(std::string_view method, BuiltinType::Kind &kind);
/// The parse method of `Str` that parses into @p kind (`toInt` for `int`),
/// the inverse of strParseKind; nullptr when the type has none.
const char *strParseMethod(BuiltinType::Kind kind);

// Method declaration (name + signature + flags)
class MethodDecl : public Decl {
public:
  // A method's facts an importer reads, who has not its body.  Nine of
  // them, so the set is two bytes wide, as the `.pkm` interface writes it
  // (docs/design/pkm.md §3.5).
  enum Flags : uint16_t {
    None = 0,
    Private = 1 << 0,
    View = 1 << 1,   // `view fn`: does not change `self`
    Impl = 1 << 2,   // in an `impl` block: called directly, never overridden
    Shared = 1 << 3, // `shared fn`: `self` is a shared reference
    // Declared without a body in a class body (pure virtual): a vtable
    // slot with no definition.  The value of the `.pkm` design's PURE bit
    // (docs/design/pkm.md §3.5).
    Pure = 1 << 4,
    // A `parallel for` body may call it (Sema::checkParSafety): read by its
    // module's importers, who have not its body.
    ParSafe = 1 << 5,
    // `async fn`: a call starts a task; its return type is the task's.
    Async = 1 << 6,
    // A `lock` block cannot call it: it may wait, or runs what the compiler
    // cannot resolve (Sema::checkParSafety), as its module's importers read.
    Waits = 1 << 7,
    // `atomic fn`: writes its object's `atomic` fields and nothing else of
    // it, so an `atomic` receiver may call it where a plain `fn`, which may
    // write any field, may not.  Read by its module's importers, who have
    // not its body.
    Atomic = 1 << 8,
  };

private:
  const std::string *Name; // points into ASTContext::StringPool (stable)
  Type *ReturnType;
  std::vector<Type *> ParamTypes;
  uint16_t MethodFlags;
  ParamModes Modes;               // `n: edit int`
  bool ModulePrivateInit = false; // the type's `___init__` (Names.h)
  // An instance's method whose result is a result its template wrote as a
  // type parameter (`-> T` with `T = int ! E`), not with `!`: rule 2 does
  // not read it in an instance's body (docs/language/20-errors.md).
  bool ResultWrittenPlain = false;
  // The parameters' names as the declaration writes them, for diagnostics
  // (the calling convention is the Modes'): empty for a method declared
  // without them, a builtin's or an imported class's.
  std::vector<const std::string *> ParamNames;
  // The parameters' and the result's qualifiers (the concurrency
  // prototype): empty / unique for a builtin's or an imported class's.
  std::vector<Qualifier> ParamQuals;
  Qualifier ResultQual;

public:
  MethodDecl(SourceLocation loc, const std::string &internedName, Type *retTy,
             std::vector<Type *> params, uint16_t flags = None)
      : Decl(NK_MethodDecl, loc), Name(&internedName), ReturnType(retTy),
        ParamTypes(std::move(params)), MethodFlags(flags) {}

  const std::string &getName() const { return *Name; }
  Type *getReturnType() const { return ReturnType; }
  /// An `impl` block's method written `=> expression` gets its result type
  /// once its body is checked (Sema::inferMethodResult).
  void setReturnType(Type *ty) { ReturnType = ty; }
  const std::vector<Type *> &getParamTypes() const { return ParamTypes; }
  size_t getNumParams() const { return ParamTypes.size(); }
  const ParamModes &getParamModes() const { return Modes; }
  void setParamModes(ParamModes modes) { Modes = std::move(modes); }
  /// The name parameter @p i is declared with, or "" when the method has
  /// none at hand.
  std::string getParamName(size_t i) const {
    return i < ParamNames.size() ? *ParamNames[i] : std::string();
  }
  void setParamNames(std::vector<const std::string *> names) {
    ParamNames = std::move(names);
  }
  Qualifier getParamQual(size_t i) const {
    return i < ParamQuals.size() ? ParamQuals[i] : Qualifier{};
  }
  const std::vector<Qualifier> &getParamQuals() const { return ParamQuals; }
  void setParamQuals(std::vector<Qualifier> quals) {
    ParamQuals = std::move(quals);
  }
  const Qualifier &getResultQual() const { return ResultQual; }
  void setResultQual(Qualifier q) { ResultQual = q; }

  bool isPrivate() const { return MethodFlags & Private; }
  bool isVirtual() const { return !isPrivate() && !isImpl(); }
  /// Only reads its object, so it can be called through a `view`.
  bool isView() const { return MethodFlags & View; }
  /// `shared fn`: its `self` is shared, so only a shared receiver calls it.
  bool isShared() const { return MethodFlags & Shared; }
  /// Declared in an `impl` block: it has no vtable slot.
  bool isImpl() const { return MethodFlags & Impl; }
  /// Pure virtual: a vtable slot without a definition, which a subclass
  /// implements by overriding it (docs/language/05-classes.md).
  bool isPure() const { return MethodFlags & Pure; }
  bool isParSafe() const { return MethodFlags & ParSafe; }
  bool isAsync() const { return MethodFlags & Async; }
  bool waits() const { return MethodFlags & Waits; }
  /// `atomic fn`: writes its object's `atomic` fields and nothing else of
  /// it, so an `atomic` receiver may call it where a plain `fn` may not
  /// (Sema::checkMethodReceiver).
  bool isAtomicMethod() const { return MethodFlags & Atomic; }
  void setParSafe(bool v) {
    MethodFlags = v ? MethodFlags | ParSafe : MethodFlags & ~ParSafe;
  }
  void setWaits(bool v) {
    MethodFlags = v ? MethodFlags | Waits : MethodFlags & ~Waits;
  }
  bool isResultWrittenPlain() const { return ResultWrittenPlain; }
  void setResultWrittenPlain(bool v) { ResultWrittenPlain = v; }
  /// The type's `___init__`: constructed, and extended, by its module only
  /// (Sema::checkConstructible).
  bool isModulePrivateInit() const { return ModulePrivateInit; }
  void setModulePrivateInit(bool v) { ModulePrivateInit = v; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_MethodDecl;
  }
};

// The methods a named type declares: a class, a struct or an enum.
//
// The methods of its `impl` blocks, in declaration order, each called
// directly by name, with its `__init__` and `__deinit__` kept apart, since
// neither is called by name: the constructor is reached as the type's own
// name and the destructor by the code that destroys a value.  A class keeps
// its vtable on top of this table (ClassType), and a subclass inherits the
// table's methods through ClassType::findMethod.
class MethodTable {
  std::vector<MethodDecl *> ImplMethods;
  MethodDecl *InitMethod = nullptr;
  MethodDecl *DeinitMethod = nullptr;

public:
  /// Record @p m: the `__init__`, the `__deinit__`, or a method called by
  /// name.  A class keeps its virtual methods out of here, in its vtable
  /// (ClassType::addMethod).
  void add(MethodDecl *m);
  /// Take back an `impl` method add() took (one the archetype check made of
  /// a generic method, which is no method of the type).
  void dropImpl(const MethodDecl *m) {
    noteTypeChange();
    ImplMethods.erase(std::remove(ImplMethods.begin(), ImplMethods.end(), m),
                      ImplMethods.end());
  }
  /// Take back the `__init__` add() set: the default one, which a bounded
  /// block that joins later replaces (Sema::joinLateImpls).
  void dropInit() {
    noteTypeChange();
    InitMethod = nullptr;
  }
  /// The `impl` method named @p name, the `__init__` or the `__deinit__`,
  /// or null.
  MethodDecl *find(const std::string &name) const;
  const std::vector<MethodDecl *> &impls() const { return ImplMethods; }
  MethodDecl *init() const { return InitMethod; }
  MethodDecl *deinit() const { return DeinitMethod; }
};

// Class type (reference type with vtable)
//
// Holds the class name, optional superclass pointer, instance fields,
// all methods, and a flattened vtable of virtual methods in layout order.
//
// Vtable construction:
//   1. Copy the parent's vtable.
//   2. For each virtual method in this class:
//      - If a same-named method exists in the parent vtable, override that
//      slot.
//      - Otherwise, append a new slot.
// A slot that still holds a pure virtual method (MethodDecl::isPure) makes
// the class abstract.
//
class ClassType : public Type {
  const std::string *Name; // points into ASTContext::StringPool (stable)
  ClassType *SuperClass;

  // Instance fields: (name, type) pairs.
  std::vector<std::pair<std::string, Type *>> Fields;
  // The fields declared `weak` (docs/language/16-memory.md): they hold
  // a weak reference, and their type is `T?` of a class `T`.
  std::unordered_set<std::string> WeakFields;
  // The fields' qualifiers (the concurrency prototype): absent for unique.
  std::unordered_map<std::string, Qualifier> FieldQuals;

  // All virtual methods in layout order (vtable). __init__ is NOT here.
  std::vector<MethodDecl *> VTable;
  // O(1) index: method name -> vtable slot index. Kept in sync with VTable.
  std::unordered_map<std::string, int> VTableIndex;

  // Its `impl` methods, its `__init__` (a static function, not a virtual
  // method, so it has no vtable slot) and its `__deinit__` (the class's own
  // like `__init__`, called by the generated `destroy` and by nothing
  // else).
  MethodTable Methods;

  // When true, no user class may inherit from this type.
  bool Final = false;

  // When true, a vtable slot is still pure virtual (updateAbstract).
  bool Abstract = false;

  // When true, this type is a compiler builtin (Obj, Str, Array, File, Error,
  // Tuple) registered by the ASTContext bootstrap: its methods are
  // implemented in the C runtime rather than emitted from user code, and user
  // code may not declare a class, enum, or function with its name.
  bool Builtin = false;

  void rebuildVTableIndex() {
    VTableIndex.clear();
    for (int i = 0, n = static_cast<int>(VTable.size()); i < n; ++i)
      VTableIndex[VTable[i]->getName()] = i;
  }

  /// Inherit `parent`'s vtable and operator support.  Copying the parent's
  /// operator bitmasks means that, e.g., every class that descends from Obj
  /// automatically supports == and !=.
  void inheritFrom(const ClassType *parent) {
    VTable = parent->VTable;
    rebuildVTableIndex();
    for (int op = 0; op < static_cast<int>(UnaryOpcode::Count); ++op)
      if (parent->hasUnaryOp(static_cast<UnaryOpcode>(op)))
        addUnaryOp(static_cast<UnaryOpcode>(op));
    for (int op = 0; op < static_cast<int>(BinaryOpcode::Count); ++op)
      if (parent->hasOp(static_cast<BinaryOpcode>(op)))
        addBinaryOp(static_cast<BinaryOpcode>(op));
  }

public:
  ClassType(SourceLocation loc, const std::string &internedName,
            ClassType *superClass = nullptr)
      : Type(NK_ClassType, loc), Name(&internedName), SuperClass(superClass) {
    if (SuperClass)
      inheritFrom(SuperClass);
  }

  const std::string &getName() const { return *Name; }
  ClassType *getSuperClass() const { return SuperClass; }

  /// Returns true if no user class may inherit from this type.
  bool isFinal() const { return Final; }
  /// Mark this type as non-inheritable.
  void setFinal(bool v = true) { Final = v; }

  /// Returns true if this is a compiler-provided class type (see Builtin).
  bool isBuiltin() const { return Builtin; }
  /// Mark this type as a compiler builtin.
  void setBuiltin(bool v = true) { Builtin = v; }

  /// Set (or change) the superclass, inheriting its vtable and operator
  /// bitmasks. Used during ASTContext bootstrap to break the Obj/Str cycle.
  void setSuperClass(ClassType *sc) {
    noteTypeChange();
    SuperClass = sc;
    if (sc)
      inheritFrom(sc);
  }

  // -- Fields

  void addField(const std::string &name, Type *ty, bool weak = false,
                Qualifier qual = {}) {
    noteTypeChange();
    Fields.emplace_back(name, ty);
    if (weak)
      WeakFields.insert(name);
    if (!qual.isUnique())
      FieldQuals[name] = qual;
  }
  /// The qualifier of field @p name, this class's or an ancestor's (unique
  /// when it has none, or is not a field).
  Qualifier findFieldQualifier(const std::string &name) const {
    for (const ClassType *c = this; c; c = c->SuperClass)
      if (auto it = c->FieldQuals.find(name); it != c->FieldQuals.end())
        return it->second;
    return {};
  }
  const std::vector<std::pair<std::string, Type *>> &getFields() const {
    return Fields;
  }
  size_t getNumFields() const { return Fields.size(); }

  /// Whether field @p name, of this class or an ancestor, holds a weak
  /// reference (declared `weak`).
  bool isWeakField(const std::string &name) const {
    for (const ClassType *c = this; c; c = c->SuperClass)
      if (c->WeakFields.count(name))
        return true;
    return false;
  }

  /// Look up an instance field by name, searching this class and then each
  /// ancestor in turn.  Returns the field's type, or nullptr if no class in
  /// the hierarchy declares it.
  Type *findField(const std::string &name) const {
    for (const ClassType *c = this; c; c = c->SuperClass)
      for (const auto &[fname, fty] : c->Fields)
        if (fname == name)
          return fty;
    return nullptr;
  }

  // -- Methods

  void addMethod(MethodDecl *m);
  MethodTable *methods() override { return &Methods; }
  /// Take back an `impl` method added by addMethod (one the archetype
  /// check made of a generic method, which is no method of the type).
  void dropImplMethod(const MethodDecl *m) { Methods.dropImpl(m); }
  /// Take back the `__init__` addMethod set: the default one, which a
  /// bounded block that joins later replaces (Sema::joinLateImpls).
  void dropInitMethod() { Methods.dropInit(); }

  /// The superclass's vtable changed after this class copied it, from
  /// @p parentBefore (a block joined an instance late,
  /// Sema::joinLateImpls): this class's is the superclass's again, with its
  /// own methods in it, each in the slot the superclass has for its name or
  /// in a new one.
  void refreshVTable(const std::vector<MethodDecl *> &parentBefore);

  /// Reset the vtable to start with the parent's slots (re-inherit).
  /// Call this after the parent's methods are fully populated.
  void reinheritVTable(ClassType *parent) {
    VTable = parent->VTable;
    rebuildVTableIndex();
    // Do NOT inherit the parent's `__init__` — every class has its own or
    // none.
  }

  /// The `__deinit__` this class declares, or null.
  MethodDecl *getDeinitMethod() const { return Methods.deinit(); }
  const std::vector<MethodDecl *> &getVTable() const { return VTable; }
  size_t getVTableSize() const { return VTable.size(); }
  /// The `impl` methods this class declares (not its superclasses').
  const std::vector<MethodDecl *> &getImplMethods() const {
    return Methods.impls();
  }

  /// Whether the class is abstract: a slot of its vtable is pure virtual,
  /// declared without a body here or in a superclass and implemented by
  /// none of them.  It cannot be instantiated.  Never declared: recorded by
  /// updateAbstract once the vtable is complete.
  bool isAbstract() const { return Abstract; }
  /// Record whether the (complete) vtable has a pure virtual slot.
  void updateAbstract();
  /// The vtable's pure virtual slots, in slot order: what a subclass must
  /// implement to be instantiated.
  std::vector<const MethodDecl *> pureSlots() const;
  /// The class that declares the pure virtual slot @p name: the topmost
  /// one, from this class up, whose slot of that name is still pure.  (By
  /// name, not by MethodDecl: an imported class's vtable has a MethodDecl
  /// of its own per slot.)
  const ClassType *pureSlotOwner(const std::string &name) const;

  /// Find the vtable slot index for a method name, or -1 if not found.
  int getVTableIndex(const std::string &name) const;

  /// Look up a method by name (searches this class and parents).
  MethodDecl *findMethod(const std::string &name) const;

  /// The class, from this one up, whose `impl` block declares method
  /// @p name, or nullptr.
  ClassType *implOwner(const std::string &name);

  /// Returns true if this type is a subtype of (or equal to) Other.
  bool isSubtypeOf(const ClassType *other) const;

  static bool classof(const ASTNode *N) { return N->getKind() == NK_ClassType; }
};

// Import declaration:
//   import path::module;            one Module, Alias empty
//   import path::{a, b};            two Modules
//   import path::module as alias;   Alias = "alias"
//   import ::system_module;         IsSystem
class ImportDecl : public Decl {
public:
  /// A single module being imported, with an optional alias.
  /// qualifier() returns the name used at call sites (alias if set, else Name).
  struct Module {
    // Both point into ASTContext::StringPool (stable).
    const std::string *Name;  // bare module name (final path segment)
    const std::string *Alias; // empty = use Name as qualifier
    const std::string &qualifier() const {
      return Alias->empty() ? *Name : *Alias;
    }
  };

private:
  const std::string *BasePath; // directory portion, e.g. "path::to::file" (may
                               // be empty); interned
  std::vector<Module> Modules; // always ≥1 entry
  bool IsSystem;               // true for :: prefix (stdlib) imports

public:
  ImportDecl(SourceLocation loc, const std::string &internedBasePath,
             bool isSystem, std::vector<Module> modules)
      : Decl(NK_ImportDecl, loc), BasePath(&internedBasePath),
        Modules(std::move(modules)), IsSystem(isSystem) {}

  const std::string &getBasePath() const { return *BasePath; }
  const std::vector<Module> &getModules() const { return Modules; }
  bool isSystem() const { return IsSystem; }

  /// Full module path for module m: "base::name" (or just "name" if base is
  /// empty).
  std::string modulePath(const Module &m) const {
    return BasePath->empty() ? *m.Name : *BasePath + "::" + *m.Name;
  }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_ImportDecl;
  }
};

// Helper struct used during parsing to accumulate class body members.
struct ClassBody {
  std::vector<VarDecl *> Fields;
  std::vector<FuncDecl *> Methods;
};

// User-defined class declaration:
//   class Foo { field: Type; fn method(...) { ... } }
//
// Fields are stored as VarDecl nodes (no initializer).
// Methods are stored as FuncDecl nodes (fn keyword, full body).
// The optional superclass is recorded by name; Sema resolves it to a
// ClassType* and registers the fully-built ClassType in the ASTContext.  A
// superclass with type arguments (`class IntBox extn Base<int>`, `class
// W<T> extn Base<T>`) is also recorded as written, a GenericType, which Sema
// instantiates: the instance is the superclass, and its name the
// superclass name from then on.
//
// A generic class (`class Box<T> { ... }`) carries its type parameter names in
// TypeParams and is a template: Sema registers it separately and instantiates
// it per distinct type-argument tuple into an ordinary ClassDecl/ClassType
// named `Box<int>` (see SemaClass.cpp).
class ClassDecl : public Decl {
private:
  const std::string *Name; // points into ASTContext::StringPool (stable)
  const std::string *SuperClassName; // interned; "" = no explicit superclass
  // The superclass as written when it has type arguments (its name is
  // SuperClassName), until Sema instantiates it; null otherwise.
  GenericType *SuperGeneric = nullptr;
  std::vector<VarDecl *> Fields;
  std::vector<FuncDecl *> Methods;
  // Type parameter names (interned); empty for an ordinary class.
  std::vector<const std::string *> TypeParams;
  TypeParamBounds Bounds;
  // `final class Name { ... }`: no class extends it.
  bool Final = false;
  // `class B extn A is Named & Into<int>`: the traits of its `is` list, as
  // written.
  std::vector<Type *> Traits;
  std::vector<bool> NegatedTraits; // `is Cloneable & !Copyable`

public:
  ClassDecl(SourceLocation loc, const std::string &internedName,
            const std::string &internedSuperName, std::vector<VarDecl *> fields,
            std::vector<FuncDecl *> methods,
            std::vector<const std::string *> typeParams = {})
      : Decl(NK_ClassDecl, loc), Name(&internedName),
        SuperClassName(&internedSuperName), Fields(std::move(fields)),
        Methods(std::move(methods)), TypeParams(std::move(typeParams)) {}

  const std::string &getName() const { return *Name; }
  /// Sema names a module's own type by its module (canonicalTypeName).
  void setName(const std::string &internedName) { Name = &internedName; }
  void setSuperClassName(const std::string &internedName) {
    SuperClassName = &internedName;
  }
  const std::string &getSuperClassName() const { return *SuperClassName; }
  bool hasSuperClass() const { return !SuperClassName->empty(); }
  /// `extn Base<int>`: the superclass with its type arguments, as written
  /// (null for a superclass without them, or once Sema has instantiated
  /// it).
  GenericType *getSuperGeneric() const { return SuperGeneric; }
  void setSuperGeneric(GenericType *gt) { SuperGeneric = gt; }

  const std::vector<VarDecl *> &getFields() const { return Fields; }
  const std::vector<FuncDecl *> &getMethods() const { return Methods; }
  /// Sema adds the methods of the class's `impl` blocks.
  void addMethod(FuncDecl *m) { Methods.push_back(m); }
  /// And takes back the default `__init__` it added, which a bounded block
  /// that joins an instance later replaces (Sema::joinLateImpls).
  void dropMethod(const FuncDecl *m) {
    Methods.erase(std::remove(Methods.begin(), Methods.end(), m),
                  Methods.end());
  }
  size_t getNumFields() const { return Fields.size(); }
  size_t getNumMethods() const { return Methods.size(); }

  const std::vector<const std::string *> &getTypeParams() const {
    return TypeParams;
  }
  bool isGeneric() const { return !TypeParams.empty(); }
  const TypeParamBounds &getTypeParamBounds() const { return Bounds; }
  void setTypeParamBounds(TypeParamBounds b) { Bounds = std::move(b); }
  bool isFinal() const { return Final; }
  void setFinal(bool v = true) { Final = v; }
  /// The traits its `is` list names, in order (empty for none).
  const std::vector<Type *> &getTraits() const { return Traits; }
  void setTraits(std::vector<Type *> traits) { Traits = std::move(traits); }
  /// Parallel to the `is` list: whether each entry is an opt-out,
  /// `!Copyable` (empty when none is).
  const std::vector<bool> &getNegatedTraits() const { return NegatedTraits; }
  void setNegatedTraits(std::vector<bool> v) { NegatedTraits = std::move(v); }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_ClassDecl; }
};

// User-defined struct declaration (docs/language/11-structs.md):
//   struct Point { x: int; y: int; }
//
// Fields are VarDecl nodes (no initializer), at least one.  A struct body
// holds no methods: they come from its `impl` blocks, which Sema adds here
// (addMethod) so that the lowering emits them with the struct.  Sema
// registers the corresponding StructType in the ASTContext.  A generic
// struct (`struct Pair<T> { ... }`) carries its type parameter names in
// TypeParams and is a template that Sema instantiates per distinct
// type-argument list, like a generic class.
class StructDecl : public Decl {
  const std::string *Name; // points into ASTContext::StringPool (stable)
  std::vector<VarDecl *> Fields;
  std::vector<FuncDecl *> Methods; // the `impl` blocks' (Sema)
  std::vector<const std::string *> TypeParams;
  TypeParamBounds Bounds;
  std::vector<Type *> Traits;      // its `is` list, as written
  std::vector<bool> NegatedTraits; // `is Cloneable & !Copyable`

public:
  StructDecl(SourceLocation loc, const std::string &internedName,
             std::vector<VarDecl *> fields,
             std::vector<const std::string *> typeParams = {})
      : Decl(NK_StructDecl, loc), Name(&internedName),
        Fields(std::move(fields)), TypeParams(std::move(typeParams)) {}

  const std::string &getName() const { return *Name; }
  /// Sema names a module's own type by its module (canonicalTypeName).
  void setName(const std::string &internedName) { Name = &internedName; }
  const std::vector<VarDecl *> &getFields() const { return Fields; }
  size_t getNumFields() const { return Fields.size(); }
  const std::vector<FuncDecl *> &getMethods() const { return Methods; }
  /// Sema adds the methods of the struct's `impl` blocks.
  void addMethod(FuncDecl *m) { Methods.push_back(m); }
  /// And takes back the default `__init__` it added, which a bounded block
  /// that joins an instance later replaces (Sema::joinLateImpls).
  void dropMethod(const FuncDecl *m) {
    Methods.erase(std::remove(Methods.begin(), Methods.end(), m),
                  Methods.end());
  }

  const std::vector<const std::string *> &getTypeParams() const {
    return TypeParams;
  }
  bool isGeneric() const { return !TypeParams.empty(); }
  const TypeParamBounds &getTypeParamBounds() const { return Bounds; }
  void setTypeParamBounds(TypeParamBounds b) { Bounds = std::move(b); }
  /// The traits its `is` list names, in order (empty for none).
  const std::vector<Type *> &getTraits() const { return Traits; }
  void setTraits(std::vector<Type *> traits) { Traits = std::move(traits); }
  /// Parallel to the `is` list: whether each entry is an opt-out,
  /// `!Copyable` (empty when none is).
  const std::vector<bool> &getNegatedTraits() const { return NegatedTraits; }
  void setNegatedTraits(std::vector<bool> v) { NegatedTraits = std::move(v); }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_StructDecl;
  }
};

// Translation unit (top-level container)
//
// Generic (template) declarations are kept apart from ordinary ones: every
// downstream pass that walks ClassDecls / FuncDecls (Sema, the lowering,
// module export) sees only concrete declarations.  Sema appends the
// instantiations it creates to the concrete lists (addFuncDecl /
// setClassDecls) so they are lowered exactly like hand-written declarations.
class TranslationUnit : public ASTNode {
private:
  std::vector<ImportDecl *> Imports;
  std::vector<ClassDecl *> ClassDecls;
  std::vector<FuncDecl *> FuncDecls;
  std::vector<EnumDecl *> EnumDecls;
  std::vector<ClassDecl *> GenericClassDecls;
  std::vector<FuncDecl *> GenericFuncDecls;
  std::vector<ImplDecl *> ImplDecls;
  std::vector<TraitDecl *> TraitDecls;
  std::vector<StructDecl *> StructDecls;
  std::vector<StructDecl *> GenericStructDecls;
  std::vector<EnumDecl *> GenericEnumDecls;

public:
  TranslationUnit(SourceLocation loc, std::vector<ImportDecl *> imports,
                  std::vector<ClassDecl *> classes,
                  std::vector<FuncDecl *> funcs,
                  std::vector<EnumDecl *> enums = {},
                  std::vector<ClassDecl *> genericClasses = {},
                  std::vector<FuncDecl *> genericFuncs = {},
                  std::vector<ImplDecl *> impls = {},
                  std::vector<TraitDecl *> traits = {},
                  std::vector<StructDecl *> structs = {},
                  std::vector<StructDecl *> genericStructs = {},
                  std::vector<EnumDecl *> genericEnums = {})
      : ASTNode(NK_TranslationUnit, loc), Imports(std::move(imports)),
        ClassDecls(std::move(classes)), FuncDecls(std::move(funcs)),
        EnumDecls(std::move(enums)),
        GenericClassDecls(std::move(genericClasses)),
        GenericFuncDecls(std::move(genericFuncs)), ImplDecls(std::move(impls)),
        TraitDecls(std::move(traits)), StructDecls(std::move(structs)),
        GenericStructDecls(std::move(genericStructs)),
        GenericEnumDecls(std::move(genericEnums)) {}

  const std::vector<ImportDecl *> &getImports() const { return Imports; }
  const std::vector<ClassDecl *> &getClassDecls() const { return ClassDecls; }
  const std::vector<FuncDecl *> &getFuncDecls() const { return FuncDecls; }
  const std::vector<EnumDecl *> &getEnumDecls() const { return EnumDecls; }
  const std::vector<ClassDecl *> &getGenericClassDecls() const {
    return GenericClassDecls;
  }
  const std::vector<FuncDecl *> &getGenericFuncDecls() const {
    return GenericFuncDecls;
  }
  const std::vector<ImplDecl *> &getImplDecls() const { return ImplDecls; }
  const std::vector<TraitDecl *> &getTraitDecls() const { return TraitDecls; }
  const std::vector<StructDecl *> &getStructDecls() const {
    return StructDecls;
  }
  const std::vector<StructDecl *> &getGenericStructDecls() const {
    return GenericStructDecls;
  }
  /// The generic enums (`enum Option<T> { ... }`): templates, each
  /// instantiation of which Sema makes an enum of its own.
  const std::vector<EnumDecl *> &getGenericEnumDecls() const {
    return GenericEnumDecls;
  }
  /// Append an instantiated struct (Sema).
  void addStructDecl(StructDecl *sd) { StructDecls.push_back(sd); }
  void addEnumDecl(EnumDecl *ed) { EnumDecls.push_back(ed); }

  /// Append an instantiated function (Sema).
  void addFuncDecl(FuncDecl *fn) { FuncDecls.push_back(fn); }
  /// Replace the `impl` blocks (Sema: with those of the `is` lists,
  /// listImpls).
  void setImplDecls(std::vector<ImplDecl *> impls) {
    ImplDecls = std::move(impls);
  }
  /// Replace the concrete class list (Sema: hand-written classes plus the
  /// instantiations, ordered for the lowering; see Sema::injectInstantiations).
  void setClassDecls(std::vector<ClassDecl *> decls) {
    ClassDecls = std::move(decls);
  }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_TranslationUnit;
  }
};

// `[T]` as written (e.g. `view [int]`): the type of a `view` or `edit`
// parameter that is a slice, which Sema resolves to the canonical SliceType.
class ArrayType : public Type {
  Type *ElementType;
  /// The elements' mode: `[view Str]` is a slice of borrowed strings.
  ParamMode ElemMode;

public:
  ArrayType(SourceLocation loc, Type *elemTy,
            ParamMode elemMode = ParamMode::Value)
      : Type(NK_ArrayType, loc), ElementType(elemTy), ElemMode(elemMode) {}

  Type *getElementType() const { return ElementType; }
  ParamMode getElemMode() const { return ElemMode; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_ArrayType; }
};

// Fixed-size array type: `[T; n]`, n (at least 1) elements of T held inline.
// It is a value: copying one copies its elements, and it is not an Obj.  The
// parser allocates a source-located node per annotation and
// Sema resolves it to the canonical instance of
// ASTContext::getFixedArrayType, so these types compare by pointer.
class FixedArrayType : public Type {
  Type *ElementType;
  int64_t Length;
  /// The elements' qualifier (#368): `[shared view Node; 4]` is four `shared`
  /// references.  Unique unless the canonical type says otherwise.
  Qualifier ElemQual;
  /// The elements' mode: `[view Str; 2]` holds two borrowed strings, and
  /// `[edit int; 2]` names two places (docs/language/09-arrays.md).
  ParamMode ElemMode;

public:
  /// The length of `[T; _]`, which a variable declaration infers from its
  /// initializer (Sema replaces it with the initializer's).
  static constexpr int64_t kInferredLength = -1;

  FixedArrayType(SourceLocation loc, Type *elemTy, int64_t length,
                 Qualifier elemQual = {}, ParamMode elemMode = ParamMode::Value)
      : Type(NK_FixedArrayType, loc), ElementType(elemTy), Length(length),
        ElemQual(elemQual), ElemMode(elemMode) {
    // == / != compare element by element (PaykanTuple_equals of a tuple of
    // the one array).  Sema checks the elements are Equatable.
    addBinaryOp(BinaryOpcode::Eq);
    addBinaryOp(BinaryOpcode::Ne);
  }

  Type *getElementType() const { return ElementType; }
  int64_t getLength() const { return Length; }
  bool isInferred() const { return Length == kInferredLength; }
  const Qualifier &getElemQual() const { return ElemQual; }
  ParamMode getElemMode() const { return ElemMode; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_FixedArrayType;
  }
};

// Generic type application:  Box<int>, Pair<Str, int>, mod::Box<int>
//
// A parser-level reference to a generic class with type arguments.  It is not
// a type of its own: Sema's resolveType instantiates the named class template
// with the (resolved) arguments and yields the instantiation's canonical
// ClassType (`Box<int>`), then writes that ClassType back over the annotation
// slot that held this node.  The lowering therefore never sees a GenericType.
class GenericType : public Type {
  const std::string *Name; // template name (interned); may be qualified
  std::vector<Type *> Args;

public:
  GenericType(SourceLocation loc, const std::string &internedName,
              std::vector<Type *> args)
      : Type(NK_GenericType, loc), Name(&internedName), Args(std::move(args)) {}

  const std::string &getName() const { return *Name; }
  const std::vector<Type *> &getArgs() const { return Args; }
  size_t getNumArgs() const { return Args.size(); }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_GenericType;
  }
};

// Optional type: T?  (e.g. Node?, Str?, int?)
//
// Issue #5.  A `T?` holds either a value of type T or `None`.  For a
// reference type T (Sema rejects nested `T??`) a `T?` is at runtime the very
// same PaykanShared* box as a `T`, with a NULL box meaning `None` — no layout
// change, and every runtime entry point that touches boxes tolerates NULL.
// An optional primitive (`int?`, #66) is a value: the primitive and a
// presence flag held inline (#96, isValueOptional).
// The parser allocates a source-located node per annotation
// and Sema resolves it to the canonical instance interned by
// ASTContext::getOptionalType, so optional types compare by pointer identity.
class OptionalType : public Type {
  Type *InnerType;

public:
  OptionalType(SourceLocation loc, Type *inner)
      : Type(NK_OptionalType, loc), InnerType(inner) {
    // The only operators defined on an optional value are == / != (against
    // `None`, or against another optional of a compatible type).  Everything
    // else requires unwrapping with `match`.
    addBinaryOp(BinaryOpcode::Eq);
    addBinaryOp(BinaryOpcode::Ne);
  }

  Type *getInnerType() const { return InnerType; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_OptionalType;
  }
};

/// A cell `atomic` names (docs/design/concurrency.md, the prototype): one
/// heap object holding a number that any thread reads and changes by atomic
/// operations, held as a box (AtomicCellType).  `[atomic int; 4]` is an
/// array of four of them, each element a cell of its own.  `atomic Node` is
/// no cell at all and no AtomicType: a reference every thread holds is the
/// `atomic` *form*, QualForm::Atomic.
class AtomicType : public Type {
  Type *InnerType;

protected:
  AtomicType(NodeKind kind, SourceLocation loc, Type *inner)
      : Type(kind, loc), InnerType(inner) {}

public:
  /// The number the cell holds: the type the `atomic` was written over.
  Type *getInnerType() const { return InnerType; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_AtomicCellType;
  }
};

/// `atomic T` over a number (`atomic int`, `atomic bool`, `atomic char`,
/// `atomic float`): one cell, read as the number it holds wherever a number
/// is wanted and taken as a handle where a cell is.  Canonical per number
/// type (ASTContext::getAtomicCellType).
class AtomicCellType : public AtomicType {
public:
  AtomicCellType(SourceLocation loc, Type *inner)
      : AtomicType(NK_AtomicCellType, loc, inner) {}

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_AtomicCellType;
  }
};

/// The task an async call starts (the prototype): `await` yields its
/// result, of the inner type.  Canonical per result type
/// (ASTContext::getTaskType); never written by a program.
class TaskType : public Type {
  Type *InnerType;

public:
  TaskType(SourceLocation loc, Type *inner)
      : Type(NK_TaskType, loc), InnerType(inner) {}

  Type *getInnerType() const { return InnerType; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_TaskType; }
};

/// A qualified type as written (the concurrency prototype): `shared view T`,
/// `shared T`, `atomic T`, `mutex T`, or, in a
/// declaration, the qualifier alone (`x: shared view = e;`, Inner null).  Sema
/// resolves it to the inner type and records the qualifier on the place, or
/// on the part of a type it is (#368: a tuple's element, an array's
/// elements, a function type's parameter or result).
///
/// The canonical one (ASTContext::getQualifiedType, no location) is a
/// template's type argument only (`List<shared view Node>`'s argument, a Subst
/// value, what the cloner substitutes for `T`): a resolved type never is
/// one, so the lowering never sees it.
class QualifiedType : public Type {
  Qualifier Qual;
  Type *InnerType; // may be null: the type is inferred
  bool Canonical = false;

public:
  QualifiedType(SourceLocation loc, Qualifier qual, Type *inner,
                bool canonical = false)
      : Type(NK_QualifiedType, loc), Qual(qual), InnerType(inner),
        Canonical(canonical) {}

  const Qualifier &getQualifier() const { return Qual; }
  Type *getInnerType() const { return InnerType; }
  /// A type argument's (ASTContext::getQualifiedType), not one written.
  bool isCanonical() const { return Canonical; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_QualifiedType;
  }
};

/// A result (docs/language/20-errors.md): `T ! E`, `T ! A | B`, or `! E`,
/// which has no value (its success is the shared `void`).  Either the
/// success, a value of the success type, or one of the error types.  A parsed
/// one holds the error types as written, stubs with their locations; the
/// canonical one holds the canonical set (sorted, flattened, no duplicates).
/// A success that is itself a result stays one: `(int ! A) ! B` is never
/// `int ! A | B`.
class FallibleType : public Type {
  Type *Success;
  std::vector<Type *> Errors;

public:
  FallibleType(SourceLocation loc, Type *success, std::vector<Type *> errors)
      : Type(NK_FallibleType, loc), Success(success),
        Errors(std::move(errors)) {}

  /// The success type: `void` for `! E`.
  Type *getSuccessType() const { return Success; }
  const std::vector<Type *> &getErrorTypes() const { return Errors; }
  size_t getNumErrors() const { return Errors.size(); }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_FallibleType;
  }
};

/// A value of one of several error types, `A | B` (docs/language/20-errors.md):
/// what an `e: _` arm binds when the arms above leave more than one.  Only
/// Sema makes one, canonical, with at least two members; no program writes
/// one.
class ErrorSetType : public Type {
  std::vector<Type *> Members;

public:
  ErrorSetType(SourceLocation loc, std::vector<Type *> members)
      : Type(NK_ErrorSetType, loc), Members(std::move(members)) {}

  const std::vector<Type *> &getMembers() const { return Members; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_ErrorSetType;
  }
};

// Enum type (nominal value type backed by a 64-bit unsigned integer).
//
// Each enum is a distinct nominal type.  Variants are assigned implicit
// values 0, 1, 2, … in declaration order.  Enums are NOT convertible to or
// from any other type, and only support == / != against the *same* enum type.
class EnumType : public Type {
  const std::string *Name; // points into ASTContext::StringPool (stable)
  // Variant names in declaration order; index == underlying value.
  // Each entry points into ASTContext::StringPool (stable).
  std::vector<const std::string *> Variants;
  // Parallel to Variants: the struct of a variant's fields (its payload,
  // `V(x: int)`), or nullptr for a variant without fields.  An enum with a
  // payload is a tagged union, a value held in memory (isMemType): its tag,
  // then each payload in place (docs/language/07-enums.md).
  std::vector<StructType *> Payloads;
  // The methods of its `impl` blocks, as a struct's: called directly, with
  // the value for their `self`.
  MethodTable Methods;
  // `enum E is !Copyable` (Sema::OptOuts): a value of it moves.
  bool NotCopyable = false;

public:
  /// Whether it opts out of `Copyable`: one value, which a read moves.
  bool isNotCopyable() const { return NotCopyable; }
  void setNotCopyable() {
    noteTypeChange();
    NotCopyable = true;
  }
  EnumType(SourceLocation loc, const std::string &internedName)
      : Type(NK_EnumType, loc), Name(&internedName) {
    // Enums support only equality / inequality comparisons.
    addBinaryOp(BinaryOpcode::Eq);
    addBinaryOp(BinaryOpcode::Ne);
  }

  const std::string &getName() const { return *Name; }

  void addVariant(const std::string &internedVariant) {
    noteTypeChange();
    Variants.push_back(&internedVariant);
    Payloads.push_back(nullptr);
  }
  /// The struct of variant @p i's fields, or nullptr when it has none.
  StructType *getPayload(size_t i) const { return Payloads[i]; }
  void setPayload(size_t i, StructType *payload) {
    noteTypeChange();
    Payloads[i] = payload;
  }
  /// Whether a variant has fields: the enum is a tagged union.
  bool hasPayloads() const {
    for (const StructType *p : Payloads)
      if (p)
        return true;
    return false;
  }
  const std::vector<const std::string *> &getVariants() const {
    return Variants;
  }
  size_t getNumVariants() const { return Variants.size(); }

  // -- Methods

  /// Add an `impl` method, or the `__init__`.
  void addMethod(MethodDecl *m) { Methods.add(m); }
  MethodTable *methods() override { return &Methods; }
  /// Take back an `impl` method added by addMethod (one the archetype
  /// check made of a generic method, which is no method of the type).
  void dropImplMethod(const MethodDecl *m) { Methods.dropImpl(m); }
  /// The `impl` method named @p name, or nullptr.
  MethodDecl *findMethod(const std::string &name) const {
    return Methods.find(name);
  }
  const std::vector<MethodDecl *> &getImplMethods() const {
    return Methods.impls();
  }

  /// Return the underlying value (declaration index) of a variant, or -1 if
  /// the name is not a variant of this enum.
  int64_t findVariant(const std::string &name) const {
    for (size_t i = 0; i < Variants.size(); ++i)
      if (*Variants[i] == name)
        return static_cast<int64_t>(i);
    return -1;
  }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_EnumType; }
};

// Enum variant access expression:  MyEnum::Variant
//
// Resolves to the variant's implicit 64-bit value.  The EnumType pointer is
// filled in by Sema (the parser only records the spelled names).
class EnumValueExpr : public Expr {
  const std::string *EnumName;              // interned; spelled enum name
  const std::string *VariantName;           // interned; spelled variant name
  EnumType *ResolvedEnum = nullptr;         // set by Sema
  int64_t Value = -1;                       // set by Sema (variant index)
  const std::string *FunctionRef = nullptr; // set by Sema (see below)
  std::vector<Type *> TypeArgs;             // `Option<int>::Nothing`

public:
  EnumValueExpr(SourceLocation loc, const std::string &internedEnum,
                const std::string &internedVariant,
                std::vector<Type *> typeArgs = {})
      : Expr(NK_EnumValueExpr, loc), EnumName(&internedEnum),
        VariantName(&internedVariant), TypeArgs(std::move(typeArgs)) {}

  const std::string &getEnumName() const { return *EnumName; }
  /// Sema spells `Self::A` by the type `Self` names.
  void setEnumName(const std::string &internedEnum) {
    EnumName = &internedEnum;
  }
  const std::string &getVariantName() const { return *VariantName; }
  /// A generic enum's type arguments, `Option<int>::Nothing`; empty when
  /// none are written.
  const std::vector<Type *> &getTypeArgs() const { return TypeArgs; }
  bool hasTypeArgs() const { return !TypeArgs.empty(); }
  /// Set by Sema when `m::f` names an imported function used as a value
  /// (docs/language/14-function-types.md): the function's qualified name.
  void setFunctionRef(const std::string &internedName) {
    FunctionRef = &internedName;
  }
  const std::string *getFunctionRef() const { return FunctionRef; }

  void setResolvedEnum(EnumType *e) { ResolvedEnum = e; }
  int64_t getValue() const { return Value; }
  void setValue(int64_t v) { Value = v; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_EnumValueExpr;
  }
};

// Enum declaration:
//   enum MyEnum { One, Two(n: int, s: Str), Three }
//
// Variants are recorded in declaration order; their underlying values are
// their indices.  A variant may carry fields, its payload (a tagged union,
// docs/language/07-enums.md): Sema gives each such variant a struct type of
// its fields.  Sema registers a corresponding EnumType in the ASTContext.
class EnumDecl : public Decl {
  const std::string *Name; // points into ASTContext::StringPool (stable)
  std::vector<const std::string *> Variants; // each interned (stable)
  // Parallel to Variants: each variant's fields, none for a plain variant.
  std::vector<std::vector<VarDecl *>> Payloads;
  std::vector<const std::string *> TypeParams; // a generic enum's, interned
  TypeParamBounds Bounds;
  std::vector<Type *> Traits;      // its `is` list, as written
  std::vector<bool> NegatedTraits; // `is !Copyable`
  std::vector<FuncDecl *> Methods; // the `impl` blocks' (Sema)

public:
  EnumDecl(SourceLocation loc, const std::string &internedName,
           std::vector<const std::string *> variants,
           std::vector<std::vector<VarDecl *>> payloads = {},
           std::vector<const std::string *> typeParams = {})
      : Decl(NK_EnumDecl, loc), Name(&internedName),
        Variants(std::move(variants)), Payloads(std::move(payloads)),
        TypeParams(std::move(typeParams)) {
    Payloads.resize(Variants.size());
  }

  /// A generic enum's type parameters (`enum Option<T> { ... }`), which its
  /// variants' fields name; empty for any other enum.
  const std::vector<const std::string *> &getTypeParams() const {
    return TypeParams;
  }
  bool isGeneric() const { return !TypeParams.empty(); }
  const TypeParamBounds &getTypeParamBounds() const { return Bounds; }
  void setTypeParamBounds(TypeParamBounds b) { Bounds = std::move(b); }
  /// The traits its `is` list names, in order (empty for none): the ones an
  /// enum has by what it holds are checked here (checkEnumTraits), the rest
  /// by the `impl` block each entry stands for, as a struct's are.
  const std::vector<Type *> &getTraits() const { return Traits; }
  void setTraits(std::vector<Type *> traits) { Traits = std::move(traits); }
  /// Parallel to the `is` list: whether each entry is an opt-out,
  /// `!Copyable` (empty when none is).
  const std::vector<bool> &getNegatedTraits() const { return NegatedTraits; }
  void setNegatedTraits(std::vector<bool> v) { NegatedTraits = std::move(v); }

  const std::vector<FuncDecl *> &getMethods() const { return Methods; }
  /// Sema adds the methods of the enum's `impl` blocks, so that the
  /// lowering emits them with the enum.
  void addMethod(FuncDecl *m) { Methods.push_back(m); }
  void dropMethod(const FuncDecl *m) {
    Methods.erase(std::remove(Methods.begin(), Methods.end(), m),
                  Methods.end());
  }

  const std::string &getName() const { return *Name; }
  /// Sema names a module's own type by its module (canonicalTypeName).
  void setName(const std::string &internedName) { Name = &internedName; }
  const std::vector<const std::string *> &getVariants() const {
    return Variants;
  }
  size_t getNumVariants() const { return Variants.size(); }
  /// The fields of variant @p i: empty for a variant without a payload.
  const std::vector<VarDecl *> &getPayload(size_t i) const {
    return Payloads[i];
  }
  /// Whether any variant has fields (the enum is a tagged union).
  bool hasPayloads() const {
    for (const auto &p : Payloads)
      if (!p.empty())
        return true;
    return false;
  }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_EnumDecl; }
};

// `impl A { ... }` (#216): methods added to an existing type and dispatched
// statically, and its `static fn`s.  TypeName is the type as written
// (`A`, `geo::Point`).  `impl Showable for A { ... }` implements a trait, the
// annotation Trait (`Showable`, `Into<int>`); null for a plain `impl` block.
class ImplDecl : public Decl {
  const std::string *TypeName; // interned
  std::vector<FuncDecl *> Methods;
  Type *Trait;
  std::vector<const std::string *> TypeParams; // `impl Box<T>`
  // `impl List<T is Cloneable>`: the block is part of an instance only when
  // its type arguments meet these bounds (#369); empty when none.
  TypeParamBounds Bounds;
  // `impl !Copyable for T;`, or a `!Copyable` entry of its `is` list: the
  // type does not implement the trait, which its structure would give it.
  bool Negative = false;
  // The block an entry of a class's or struct's `is` list stands for
  // (listImpls): no source writes it.
  bool ListEntry = false;

public:
  ImplDecl(SourceLocation loc, const std::string &internedTypeName,
           std::vector<FuncDecl *> methods, Type *trait = nullptr,
           std::vector<const std::string *> typeParams = {})
      : Decl(NK_ImplDecl, loc), TypeName(&internedTypeName),
        Methods(std::move(methods)), Trait(trait),
        TypeParams(std::move(typeParams)) {}

  const std::string &getTypeName() const { return *TypeName; }
  /// Sema names a module's own type by its module (canonicalTypeName).
  void setTypeName(const std::string &internedName) {
    TypeName = &internedName;
  }
  const std::vector<FuncDecl *> &getMethods() const { return Methods; }
  Type *getTrait() const { return Trait; }
  /// The generic type's parameters, by the names the block gives them.
  const std::vector<const std::string *> &getTypeParams() const {
    return TypeParams;
  }
  const TypeParamBounds &getTypeParamBounds() const { return Bounds; }
  void setTypeParamBounds(TypeParamBounds b) { Bounds = std::move(b); }
  bool isNegative() const { return Negative; }
  void setNegative(bool v) { Negative = v; }
  /// Whether it is the bodiless `impl Trait for Type;` an entry of the type's
  /// `is` list stands for, located at the entry (listImpls): what the
  /// written block would be, but that a trait the type has by its
  /// structure, built in or from a superclass is a claim Sema checks.
  bool isListEntry() const { return ListEntry; }
  void setListEntry(bool v) { ListEntry = v; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_ImplDecl; }
};

// `trait Showable { view fn toString() -> Str; }` (#216): the methods a type
// implementing it must have.  Its methods are signatures only (no body);
// `Self` in them is the implementing type.
class TraitDecl : public Decl {
  const std::string *Name; // interned
  std::vector<const std::string *> TypeParams;
  std::vector<FuncDecl *> Methods;

public:
  TraitDecl(SourceLocation loc, const std::string &internedName,
            std::vector<const std::string *> typeParams,
            std::vector<FuncDecl *> methods)
      : Decl(NK_TraitDecl, loc), Name(&internedName),
        TypeParams(std::move(typeParams)), Methods(std::move(methods)) {}

  const std::string &getName() const { return *Name; }
  const std::vector<const std::string *> &getTypeParams() const {
    return TypeParams;
  }
  const std::vector<FuncDecl *> &getMethods() const { return Methods; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_TraitDecl; }
};

// -- `is` lists (docs/language/06-traits.md)
//
// `class B extn A is Named & Into<int> { ... }` declares the traits in the
// type's header.  Each entry means what a bodiless `impl Named for B;`
// written right after the declaration means, and a class's or struct's is
// that block (ImplDecl::isListEntry), which Sema adds to the unit's blocks
// (listImpls); an enum's, which has no blocks, Sema checks itself.  The
// declaration keeps the list as written, for the printer, the interchange
// format and the formatter.

/// The `is` list of a class, struct or enum declaration; empty for any
/// other declaration.
const std::vector<Type *> &traitListOf(const Decl *d);

/// Whether entry @p i of the `is` list of @p d is an opt-out, `!Copyable`:
/// the type does not implement the trait, which its structure would give
/// it.
bool traitEntryNegated(const Decl *d, size_t i);

/// Trait annotation @p t, of a block or declaration whose type parameters
/// are @p params, spelled with each type parameter by its position: two
/// annotations are spelled the same when their spellings are equal
/// (`Into<T>` of a `class Box<T>` is `Into<U>` of an `impl ... for
/// Box<U>`).
std::string traitSpelling(ASTContext &ctx, Type *t,
                          const std::vector<const std::string *> &params);

/// For each entry of @p list, an `is` list whose declaration's type
/// parameters are @p params, whether an entry before it is spelled the same
/// (traitSpelling).
std::vector<bool>
repeatedEntries(ASTContext &ctx, const std::vector<Type *> &list,
                const std::vector<const std::string *> &params);

/// The `impl ... for` blocks of a unit (not the ones an `is` list stands
/// for, nor a negative one), by the type they are for, their number of type
/// parameters and their trait's spelling (traitSpelling): what an `is`
/// list's entry is compared with, each block spelled once.
class TraitBlockIndex {
public:
  TraitBlockIndex(ASTContext &ctx, const std::vector<ImplDecl *> &impls);

  /// Whether a block for type @p name with @p arity type parameters
  /// declares a trait spelled @p spelling; only a bounded one (one whose
  /// type parameters have bounds) when @p boundedOnly.
  bool declares(const std::string &name, size_t arity,
                const std::string &spelling, bool boundedOnly) const;

private:
  // Type name, then "ARITY SPELLING": whether a block of them is bounded.
  std::unordered_map<std::string, std::unordered_map<std::string, bool>> Blocks;
};

/// @p impls, the unit's blocks in source order, with the blocks the `is`
/// lists of @p decls (classes and structs) stand for, each located at its
/// entry and placed where its declaration is written: the unit as it would
/// be with each list written as empty `impl ... for` blocks right after the
/// declaration.  An entry that names the trait an `impl ... for` block of
/// the type names (traitSpelling) stands for none, as the trait is
/// declared once (Sema reports it when the block is bounded), and so does
/// one that repeats an earlier entry of its list (Sema reports it).
std::vector<ImplDecl *> listImpls(ASTContext &ctx,
                                  const std::vector<ImplDecl *> &impls,
                                  const std::vector<const Decl *> &decls);

// Array literal expression: `[a, b, c]`, or `[v; n]`, `n` copies of one
// value (`n` an integer literal).
//
// Sema types it as a `[T; n]` (Sema rejects `[]`, which parses): the length is
// the number of elements, or the repeat count.  A Copyable repeated value is
// evaluated once and copied into each element; any other is evaluated for
// each element, first to last (isEachElement), so `[Node(); 3]` holds three
// objects.
class ArrayLiteralExpr : public Expr {
  std::vector<Expr *> Elements;
  // The `n` of `[v; n]` (its single element is `v`), or 0 for a list.
  int64_t RepeatCount;
  bool EachElement = false; // set by Sema

public:
  ArrayLiteralExpr(SourceLocation loc, std::vector<Expr *> elems,
                   int64_t repeatCount = 0)
      : Expr(NK_ArrayLiteralExpr, loc), Elements(std::move(elems)),
        RepeatCount(repeatCount) {}

  const std::vector<Expr *> &getElements() const { return Elements; }
  size_t getNumElements() const { return Elements.size(); }
  bool isEmpty() const { return Elements.empty(); }
  bool isRepeat() const { return RepeatCount != 0; }
  int64_t getRepeatCount() const { return RepeatCount; }
  /// `[v; n]` whose `v` is not Copyable: evaluated for each element.
  bool isEachElement() const { return EachElement; }
  void setEachElement(bool each) { EachElement = each; }
  // The array's length: the number of elements, or the repeat count.
  int64_t getLength() const {
    return isRepeat() ? RepeatCount : static_cast<int64_t>(Elements.size());
  }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_ArrayLiteralExpr;
  }
};

// Subscript expression: array[index]
class SubscriptExpr : public Expr {
  Expr *Array;
  Expr *Index;
  bool AtomicHandle = false;

public:
  SubscriptExpr(SourceLocation loc, Expr *array, Expr *index)
      : Expr(NK_SubscriptExpr, loc), Array(array), Index(index) {}

  Expr *getArray() const { return Array; }
  Expr *getIndex() const { return Index; }

  /// A cell element (`a[i]` of an `[atomic int; n]`) taken as its cell, not
  /// read as the number it holds (Sema): as a field's (MemberAccessExpr).
  bool isAtomicHandle() const { return AtomicHandle; }
  void setAtomicHandle(bool handle) { AtomicHandle = handle; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_SubscriptExpr;
  }
};

// Tuple type: (T1, T2, ...)  (e.g. (int, Str), [(int, (Str, bool)); 2])
//
// A fixed-arity (>= 2), heterogeneous, immutable product type.  A tuple is a
// value held in place (isMemType): its elements laid out like a C struct's
// fields, a reference element as its box.
// The parser allocates a source-located node per annotation; Sema resolves
// each one to the canonical instance interned by ASTContext::getTupleType, so
// resolved tuple types compare by pointer identity.
//
// A StructType is a TupleType too (isa<TupleType> holds for one): a struct's
// fields are laid out, copied, retained and released exactly as a tuple's
// elements are, so the lowering treats the two alike.  Where the language
// tells them apart -- a struct is nominal, its fields are named and mutable,
// it has methods -- Sema checks isa<StructType> first.
class TupleType : public Type {
  std::vector<Type *> ElementTypes;
  /// The elements' qualifiers (#368), parallel to ElementTypes, or empty
  /// when every one is unique.  A struct's are its FieldQuals instead.
  std::vector<Qualifier> ElemQuals;
  /// The elements' modes, parallel to ElementTypes, or empty when every one
  /// is a value: `(view Str, int)` borrows its first element.  A struct has
  /// none.
  std::vector<ParamMode> ElemModes;

protected:
  TupleType(NodeKind kind, SourceLocation loc, std::vector<Type *> elemTys)
      : Type(kind, loc), ElementTypes(std::move(elemTys)) {
    // == / != compare element-wise (PaykanTuple_equals).  Set on the
    // constructor: besides the canonical instances, the parser allocates a
    // node per annotation, so there is no single bootstrap point to set it on.
    addBinaryOp(BinaryOpcode::Eq);
    addBinaryOp(BinaryOpcode::Ne);
  }
  /// A struct's fields are added one by one as they are resolved.
  void addElementType(Type *ty) { ElementTypes.push_back(ty); }

public:
  TupleType(SourceLocation loc, std::vector<Type *> elemTys,
            std::vector<Qualifier> elemQuals = {},
            std::vector<ParamMode> elemModes = {})
      : TupleType(NK_TupleType, loc, std::move(elemTys)) {
    ElemQuals = std::move(elemQuals);
    ElemModes = std::move(elemModes);
  }

  const std::vector<Type *> &getElementTypes() const { return ElementTypes; }
  size_t getArity() const { return ElementTypes.size(); }
  Type *getElementType(size_t i) const { return ElementTypes[i]; }
  /// Element @p i's qualifier: unique unless the canonical type says so.
  Qualifier getElemQual(size_t i) const {
    return i < ElemQuals.size() ? ElemQuals[i] : Qualifier{};
  }
  const std::vector<Qualifier> &getElemQuals() const { return ElemQuals; }
  /// Element @p i's mode: a value unless the type says otherwise.
  ParamMode getElemMode(size_t i) const {
    return i < ElemModes.size() ? ElemModes[i] : ParamMode::Value;
  }
  const std::vector<ParamMode> &getElemModes() const { return ElemModes; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_TupleType || N->getKind() == NK_StructType;
  }
};

// Struct type: `struct Point { x: int; y: int; }`
// (docs/language/11-structs.md).
//
// A value type with named fields: a tuple of its field types (see TupleType)
// that is nominal -- two structs with the same fields are different types,
// and a struct is never a tuple of the same shape -- with mutable fields
// (`p.x = 1`), the methods of its `impl` blocks (called directly, there is no
// vtable and no inheritance) and a constructor, its `__init__` (the default
// one takes the fields in order).  Its `toString()` is `Point(x: 1, y: 2)`
// and `==` compares the fields.  One canonical instance per struct,
// registered by name in the ASTContext (registerStructType), so struct types
// compare by pointer identity.
class StructType : public TupleType {
  const std::string *Name; // points into ASTContext::StringPool (stable)
  std::vector<std::string> FieldNames; // parallel to the element types
  std::vector<Qualifier> FieldQuals;   // parallel too (the prototype)
  // The methods of its `impl` blocks (no vtable: each is called directly),
  // its `__init__`, and its `__deinit__` when it declares one (#378): that
  // runs where a value of the struct is destroyed, and a value of it has one
  // byte more, after its fields, that says whether it is one still (not
  // moved out).
  MethodTable Methods;
  // The payload of an enum's variant (`E::V` for `V(x: int)`): its enum and
  // the variant's index.  It has no constructor: `E::V(1)` makes the enum.
  EnumType *VariantEnum = nullptr;
  size_t VariantIndex = 0;
  // `struct H is !Copyable`, or `!Cloneable` (Sema::OptOuts): a value of it
  // moves however plain its fields are.
  bool NotCopyable = false;

public:
  StructType(SourceLocation loc, const std::string &internedName)
      : TupleType(NK_StructType, loc, {}), Name(&internedName) {}
  /// Whether it opts out of `Copyable`: one value, which a read moves.
  bool isNotCopyable() const { return NotCopyable; }
  void setNotCopyable() {
    noteTypeChange();
    NotCopyable = true;
  }

  const std::string &getName() const { return *Name; }

  void setVariantOf(EnumType *e, size_t index) {
    noteTypeChange();
    VariantEnum = e;
    VariantIndex = index;
  }
  /// The enum this struct is the payload of a variant of, or nullptr.
  EnumType *getVariantEnum() const { return VariantEnum; }
  size_t getVariantIndex() const { return VariantIndex; }

  // -- Fields (Sema adds them as it resolves their types)

  void addField(const std::string &name, Type *ty, Qualifier qual = {}) {
    noteTypeChange();
    FieldNames.push_back(name);
    FieldQuals.push_back(qual);
    addElementType(ty);
  }
  /// The qualifier of field @p name (unique when it has none, or is not a
  /// field).
  Qualifier findFieldQualifier(const std::string &name) const {
    int i = fieldIndex(name);
    return i < 0 || static_cast<size_t>(i) >= FieldQuals.size()
               ? Qualifier{}
               : FieldQuals[static_cast<size_t>(i)];
  }
  const std::vector<std::string> &getFieldNames() const { return FieldNames; }
  const std::string &getFieldName(size_t i) const { return FieldNames[i]; }
  size_t getNumFields() const { return FieldNames.size(); }
  /// The index of field @p name, or -1.
  int fieldIndex(const std::string &name) const {
    for (size_t i = 0; i < FieldNames.size(); ++i)
      if (FieldNames[i] == name)
        return static_cast<int>(i);
    return -1;
  }
  /// The type of field @p name, or nullptr.
  Type *findField(const std::string &name) const {
    int i = fieldIndex(name);
    return i < 0 ? nullptr : getElementType(static_cast<size_t>(i));
  }

  // -- Methods

  /// Add an `impl` method, or the `__init__`.
  void addMethod(MethodDecl *m) { Methods.add(m); }
  MethodTable *methods() override { return &Methods; }
  /// Take back an `impl` method added by addMethod (one the archetype
  /// check made of a generic method, which is no method of the type).
  void dropImplMethod(const MethodDecl *m) { Methods.dropImpl(m); }
  /// Take back the `__init__` addMethod set: the default one, which a
  /// bounded block that joins later replaces (Sema::joinLateImpls).
  void dropInitMethod() { Methods.dropInit(); }
  /// The `impl` method (or `__init__`) named @p name, or nullptr.
  MethodDecl *findMethod(const std::string &name) const {
    return Methods.find(name);
  }
  const std::vector<MethodDecl *> &getImplMethods() const {
    return Methods.impls();
  }
  MethodDecl *getInitMethod() const { return Methods.init(); }
  /// The `__deinit__` this struct declares, or null.
  MethodDecl *getDeinitMethod() const { return Methods.deinit(); }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_StructType;
  }
};

// Poison type: the type of a binder whose declaration failed (#89).
//
// When a declaration's initializer, type annotation, or pattern fails, Sema
// still binds the name -- to this type -- so that later uses of the name do
// not report a follow-on "use of undeclared variable".  A use of a
// poison-typed name is absorbed silently: the expression checker yields no
// type (counting a suppressed follow-on) and every enclosing check already
// stays quiet for an operand in error.  Only the original error is reported.
//
// It is not a type a program can name: a poisoned variable never type-checks
// as a valid value.  It has no spelling, so it can never be named in source;
// it lives only in Sema's symbol table and is never written into the AST, so
// it cannot reach the lowering (a program with a poisoned binder always has an
// error).  One canonical instance per ASTContext (ASTContext::getPoisonTy).
class PoisonType : public Type {
public:
  explicit PoisonType(SourceLocation loc) : Type(NK_PoisonType, loc) {}

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_PoisonType;
  }
};

// The type of a `None` that nothing has given its type yet (#394).
//
// `None` has no type of its own in the language: it is the absent value of
// the optional its context expects (`x: Node? = None;`, `return None;` from
// a function of a `T?`, `x == None`).  The expression checker types
// bottom-up, so a `None` literal starts with this placeholder, and the slot
// it flows into gives the literal its optional type (Sema::checkAssignable).
// A `None` that reaches no optional slot is an error (`x = None;`), so the
// placeholder never types a variable, a type argument or a result, and never
// reaches the lowering.  It has no spelling; diagnostics show it as `None`.
// One canonical instance per ASTContext (ASTContext::getNoneTy).
class NoneType : public Type {
public:
  explicit NoneType(SourceLocation loc) : Type(NK_NoneType, loc) {}

  static bool classof(const ASTNode *N) { return N->getKind() == NK_NoneType; }
};

// The type of a `view [T]` or `edit [T]` parameter: a slice, the address of
// a fixed-size array's elements and their number (docs/language/09-arrays.md,
// "Slices").  It is spelled `[T]` with the parameter's mode; Sema gives it to
// the parameter, so a slice is indexed, measured with `len()` and passed to
// another slice parameter, and nothing else.  One canonical instance per
// element type (ASTContext::getSliceType).
// Function type: `(int, view Str) -> bool`
// (docs/language/14-function-types.md).
//
// The type of a function value: a lambda or a named function used without
// calling it.  Its parameters have types and modes, as a function's do, and
// its result is a copy (never a borrow).  Structural: Sema resolves every
// annotation to the canonical instance of its shape
// (ASTContext::getFunctionType), so function types compare by pointer
// identity.  A value is a closure, a reference-counted object (isRefType).
class FunctionType : public Type {
  std::vector<Type *> ParamTypes;
  std::vector<ParamMode> Modes; // parallel to ParamTypes
  Type *ReturnType;             // never null: the builtin void for none
  /// The parameters' qualifiers (#368), parallel to ParamTypes or empty
  /// when every one is unique, and the result's.
  std::vector<Qualifier> ParamQuals;
  Qualifier ResultQual;

public:
  FunctionType(SourceLocation loc, std::vector<Type *> params,
               std::vector<ParamMode> modes, Type *retTy,
               std::vector<Qualifier> paramQuals = {},
               Qualifier resultQual = {})
      : Type(NK_FunctionType, loc), ParamTypes(std::move(params)),
        Modes(std::move(modes)), ReturnType(retTy),
        ParamQuals(std::move(paramQuals)), ResultQual(resultQual) {
    // == / != compare closures by identity, as objects without an `equals`
    // of their own do (so a function value is a `List<T>` element).
    addBinaryOp(BinaryOpcode::Eq);
    addBinaryOp(BinaryOpcode::Ne);
  }

  const std::vector<Type *> &getParamTypes() const { return ParamTypes; }
  const std::vector<ParamMode> &getModes() const { return Modes; }
  size_t getNumParams() const { return ParamTypes.size(); }
  Type *getParamType(size_t i) const { return ParamTypes[i]; }
  ParamMode getMode(size_t i) const { return Modes[i]; }
  Type *getReturnType() const { return ReturnType; }
  /// Parameter @p i's qualifier: unique unless the canonical type says so.
  Qualifier getParamQual(size_t i) const {
    return i < ParamQuals.size() ? ParamQuals[i] : Qualifier{};
  }
  const std::vector<Qualifier> &getParamQuals() const { return ParamQuals; }
  const Qualifier &getResultQual() const { return ResultQual; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_FunctionType;
  }
};

class SliceType : public Type {
  Type *ElementType;
  Qualifier ElemQual; // the elements' (#368), as a FixedArrayType's
  ParamMode ElemMode; // the elements' mode, as a FixedArrayType's

public:
  SliceType(SourceLocation loc, Type *elemTy, Qualifier elemQual = {},
            ParamMode elemMode = ParamMode::Value)
      : Type(NK_SliceType, loc), ElementType(elemTy), ElemQual(elemQual),
        ElemMode(elemMode) {}

  Type *getElementType() const { return ElementType; }
  const Qualifier &getElemQual() const { return ElemQual; }
  ParamMode getElemMode() const { return ElemMode; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_SliceType; }
};

// Tuple literal expression: (e1, e2, ...) — always >= 2 elements; a
// parenthesised single expression is just that expression.
class TupleLiteralExpr : public Expr {
  std::vector<Expr *> Elements;

public:
  TupleLiteralExpr(SourceLocation loc, std::vector<Expr *> elems)
      : Expr(NK_TupleLiteralExpr, loc), Elements(std::move(elems)) {}

  const std::vector<Expr *> &getElements() const { return Elements; }
  size_t getNumElements() const { return Elements.size(); }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_TupleLiteralExpr;
  }
};

// Tuple element access: t.0, t.1, ...  The index is a compile-time constant
// (scanned as one token at the dot, docs/grammar.md); Sema checks it
// against the tuple's arity.
class TupleIndexExpr : public Expr {
  Expr *Tuple;
  size_t Index;
  // Set by Sema when a cell element is read as the cell (passed to an
  // `atomic` parameter, the receiver of `exchange`), not as its value.
  bool AtomicHandle = false;

public:
  TupleIndexExpr(SourceLocation loc, Expr *tuple, size_t index)
      : Expr(NK_TupleIndexExpr, loc), Tuple(tuple), Index(index) {}

  Expr *getTuple() const { return Tuple; }
  size_t getIndex() const { return Index; }
  bool isAtomicHandle() const { return AtomicHandle; }
  void setAtomicHandle(bool handle) { AtomicHandle = handle; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_TupleIndexExpr;
  }
};

// Destructuring statement:  a, b = expr;   a: int, _ = expr;
//
// Binds each element of a tuple-valued expression to a target, left to
// right.  A target is a name (declared on first assignment or re-assigned if
// already in scope — the same implicit-declaration rule as AssignStmt), a
// name with an explicit type annotation (always a fresh declaration, like
// VarDecl), or `_` to skip the element.  At least two targets are required.
/// `lock <cell> as <name>: edit|view { body }` (docs/design/concurrency.md,
/// "`mutex` and `lock` blocks", the prototype): the cell, a `mutex` place, is
/// locked for the block, whose binding names its contents, a local borrow
/// (`view`: read-only).  The block holds the lock to its end: it cannot be
/// left by `return`, `break` or `continue`, and cannot `await`.
class LockStmt : public Stmt {
  Expr *Cell;
  VarDecl *Binding; // the name and mode; Sema writes the contents' type
  CompoundStmt *Body;

public:
  LockStmt(SourceLocation loc, Expr *cell, VarDecl *binding, CompoundStmt *body)
      : Stmt(NK_LockStmt, loc), Cell(cell), Binding(binding), Body(body) {}

  Expr *getCell() const { return Cell; }
  VarDecl *getBinding() const { return Binding; }
  CompoundStmt *getBody() const { return Body; }

  static bool classof(const ASTNode *N) { return N->getKind() == NK_LockStmt; }
};

class DestructureStmt : public Stmt {
public:
  struct Target {
    const std::string *Name; // interned; empty string == `_` (skip)
    Type *DeclType;          // explicit annotation, or nullptr
    SourceLocation Loc;
    /// `w: weak view Node?` (or `w: weak view`): a new weak variable, whose
    /// DeclType is the `shared` (`shared`) form of its type, as a weak
    /// VarDecl's is.
    bool Weak = false;

    bool isSkip() const { return Name->empty(); }
    const std::string &getName() const { return *Name; }
  };

private:
  std::vector<Target> Targets;
  Expr *Value;

public:
  DestructureStmt(SourceLocation loc, std::vector<Target> targets, Expr *value)
      : Stmt(NK_DestructureStmt, loc), Targets(std::move(targets)),
        Value(value) {}

  const std::vector<Target> &getTargets() const { return Targets; }
  size_t getNumTargets() const { return Targets.size(); }
  Expr *getValue() const { return Value; }

  static bool classof(const ASTNode *N) {
    return N->getKind() == NK_DestructureStmt;
  }
};

/// The operand of a link of a chain (paykan::frontend::kMaxChain), which the
/// link's visitors take first: a binary operator's left operand, and the
/// expression a postfix suffix applies to (a call of a function value, a
/// field or method access, a tuple index, a subscript); null for any other
/// expression.  A long chain nests its links down these operands, so a pass
/// over it walks them in a loop (Sema's and the lowering's visitors type and
/// emit a long chain from its innermost link out).
inline Expr *chainOperand(const Expr *e) {
  if (const auto *b = dyn_cast<BinaryExpr>(e))
    return b->getLHS();
  if (const auto *m = dyn_cast<MethodCallExpr>(e))
    return m->getReceiver();
  if (const auto *m = dyn_cast<MemberAccessExpr>(e))
    return m->getReceiver();
  if (const auto *t = dyn_cast<TupleIndexExpr>(e))
    return t->getTuple();
  if (const auto *s = dyn_cast<SubscriptExpr>(e))
    return s->getArray();
  if (const auto *c = dyn_cast<CallValueExpr>(e))
    return c->getCallee();
  return nullptr;
}

/// Returns true for an enum whose variants carry fields, a tagged union
/// (`enum E { A, B(x: int) }`): a value held in memory, its tag and then
/// each payload in place.  An enum without fields is a 64-bit integer.
inline bool isPayloadEnum(const Type *ty) {
  const auto *et = dyn_cast<EnumType>(ty);
  return et && et->hasPayloads();
}

/// Returns true for a value held as a tagged union: a payload enum, a result
/// (`T ! E`, `! E`) or an error-set value (`A | B`), whose carrier is laid out
/// as an enum's (docs/language/20-errors.md).
inline bool isTaggedUnion(const Type *ty) {
  return ty &&
         (isPayloadEnum(ty) || isa<FallibleType>(ty) || isa<ErrorSetType>(ty));
}

/// Returns true for an optional of a scalar, `int?`, `float?`, `bool?`,
/// `char?` (#96) or an enum's (`Suit?`, its ordinal): a value, the payload and
/// a presence flag held inline (PIR `opt_i64` & co.), with no box and no
/// reference count.
inline bool isValueOptional(const Type *ty) {
  auto *ot = dyn_cast<OptionalType>(ty);
  return ot && (isa<BuiltinType>(ot->getInnerType()) ||
                (isa<EnumType>(ot->getInnerType()) &&
                 !isPayloadEnum(ot->getInnerType())));
}

/// Returns true for an optional of a value held in memory, a tuple's, a
/// struct's, a tagged union's or a fixed-size array's (`(int, Str)?`,
/// `Point?`, `[int; 3]?`): held in place as a presence flag and the value
/// (laid out as the tuple `(bool, T)`), None all zeros.
inline bool isMemOptional(const Type *ty) {
  auto *ot = dyn_cast<OptionalType>(ty);
  return ot && (isa<TupleType>(ot->getInnerType()) ||
                isa<FixedArrayType>(ot->getInnerType()) ||
                isTaggedUnion(ot->getInnerType()));
}

/// Returns true for a function value (docs/design/function-types.md): a
/// function type or the optional of one.  It is held in place, as the code
/// to run and the closure holding its captures, so it is a value (isMemType)
/// and not a reference.
inline bool isFunctionValue(const Type *ty) {
  if (const auto *ot = dyn_cast<OptionalType>(ty))
    ty = ot->getInnerType();
  return ty && isa<FunctionType>(ty);
}

/// Returns true for any type whose values are heap-allocated and
/// reference-counted at runtime: ClassType and the OptionalType of one (a
/// possibly-NULL PaykanShared* box: it shares the class's box).  An optional
/// of a value type is a value (isValueOptional), as is a function value.
/// Use this instead of spelling out the `||` condition everywhere.
inline bool isRefType(const Type *ty) {
  return ty && !isFunctionValue(ty) && !isMemOptional(ty) &&
         (isa<ClassType>(ty) ||
          (isa<OptionalType>(ty) && !isValueOptional(ty)));
}

/// Whether a slot of type @p ty holds a counted reference: a reference, or
/// the handle to an `atomic` cell.
inline bool isCountedRef(const Type *ty) {
  return isRefType(ty) || (ty && isa<AtomicType>(ty));
}

/// Returns true for a type whose values are held in memory, in place: a
/// fixed-size array (`[T; n]`), a tuple (a struct is one), a function value,
/// or the optional of a tuple.  A copy copies its bytes and retains the
/// references among them.
inline bool isMemType(const Type *ty) {
  return ty && (isa<FixedArrayType>(ty) || isa<TupleType>(ty) ||
                isFunctionValue(ty) || isMemOptional(ty) || isTaggedUnion(ty));
}

/// Whether @p ty is an array, a slice or a tuple with a borrowed element
/// (`[view Str; 2]`, `[edit int]`, `(view Str, int)`), at any depth of
/// arrays, slices and tuples (docs/language/09-arrays.md, "Borrowed
/// elements").  Nothing else holds a borrow: a struct's field, an optional
/// and a type argument never does.
bool holdsBorrow(const Type *ty);
/// Whether one of them is an `edit` element: holdsBorrow, of that mode.
bool holdsEditElement(const Type *ty);

/// Whether a value of @p ty runs a struct's `__deinit__` when it is
/// destroyed (#378): a struct that declares one, or a struct, tuple,
/// fixed-size array, optional, result, set value or tagged union that
/// holds such a struct in place.  (An object runs its own, in its
/// `destroy`.)  TypeQueries.h keeps the answers.
bool holdsDeinit(const Type *ty);

/// If @p ty is an optional type, return its inner type; otherwise @p ty.
inline Type *stripOptional(Type *ty) {
  if (auto *ot = dyn_cast<OptionalType>(ty))
    return ot->getInnerType();
  return ty;
}

/// The value of a result, or of an optional of one, through nested results
/// and optionals of them, when it is a reference (`Node` of `Node ! E`,
/// `Node?` of `(Node? ! A)? ! B`); null for any other type.  Its place's
/// qualifier is that reference's form (the place keeps the `shared` of
/// `shared view Node ! E`): it converts as the reference does, and a cell or a
/// frozen object is made of it, in the success.
inline Type *resultReference(Type *ty) {
  Type *t = ty;
  bool result = false;
  while (t)
    if (auto *ft = dyn_cast<FallibleType>(stripOptional(t))) {
      result = true;
      t = ft->getSuccessType();
    } else {
      break;
    }
  return result && isRefType(t) ? t : nullptr;
}

/// Whether a value of type @p ty may be a string literal's static object
/// (#363, Expr::isUnshared): a `Str`, or the `Obj` a `Str` is seen as, also
/// under an optional.  @p str and @p obj are the context's two types.
inline bool mayBeStringLiteral(Type *ty, const Type *str, const Type *obj) {
  if (!ty)
    return false;
  const Type *t = stripOptional(ty);
  return t == str || t == obj;
}

/// Returns true when a value of type @p src stored into a slot of type
/// @p dst becomes the present value of an optional first: a plain primitive
/// (`int`) or an enum flowing into an optional of one (`int?`, `float?`
/// after int -> float promotion, `Suit?`), or a tuple, a struct, a fixed-size
/// array or a tagged union into the optional of it.
inline bool wrapsInOptional(const Type *dst, const Type *src) {
  if (!src)
    return false;
  if (isValueOptional(dst))
    return isa<BuiltinType>(src) || isa<EnumType>(src);
  return isMemOptional(dst) && (isa<TupleType>(src) ||
                                isa<FixedArrayType>(src) || isTaggedUnion(src));
}

} // namespace ast
} // namespace paykan