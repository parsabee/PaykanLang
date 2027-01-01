// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Arena-style AST node pool and canonical type cache

#pragma once

#include "AST.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace paykan {
namespace ast {

// Arena-style memory pool that owns every AST node.
// All nodes are destroyed when the ASTContext goes out of scope.
class ASTContext {
  std::vector<std::unique_ptr<ASTNode>> Pool;

  // Stable string intern pool.  std::set guarantees that references to stored
  // elements are never invalidated by subsequent insertions.
  std::set<std::string> StringPool;

  // Canonical builtin types -- created once in the constructor.
  BuiltinType *IntTy;
  BuiltinType *FloatTy;
  BuiltinType *BoolTy;
  BuiltinType *CharTy;
  BuiltinType *VoidTy;
  // Every builtin type by kind: the five above and the sized numeric types.
  BuiltinType *BuiltinTys[BuiltinType::kNumKinds];

  // The internal poison type of a binder whose declaration failed (#89); not
  // a source type (see ast::PoisonType).
  PoisonType *PoisonTy;
  // The placeholder type of a `None` no slot has typed yet (#394); not a
  // source type (see ast::NoneType).
  NoneType *NoneTy;

  // Canonical class types.
  ClassType *ObjTy;
  ClassType *StrTy;
  // Canonical file type (ClassType inheriting Obj).
  // Canonical error type (ClassType inheriting Obj, returned by open() on
  // failure).

  // Registry of all class types, keyed by name.
  std::unordered_map<std::string, ClassType *> ClassTypes;
  /// See setOwnTypeQualifier.
  std::string OwnTypeQualifier;
  // The same classes, each once, in the order they entered the registry
  // (orderClasses may change it), with each one's place in it, and the
  // classes directly derived from each.
  std::vector<ClassType *> ClassOrder;
  std::unordered_map<const ClassType *, size_t> ClassIndex;
  std::unordered_map<const ClassType *, std::vector<ClassType *>>
      DirectSubclasses;
  // Where the module being checked declares, or first names, each of the
  // classes placeClass was given, and the place in ClassOrder of the first
  // of them, where they all go (classBefore).
  std::unordered_map<const ClassType *, SourceLocation> ClassPlaces;
  size_t PlacedAt = 0;
  // getDerivedClasses's answers, until the order changes.
  mutable std::unordered_map<const ClassType *, std::vector<ClassType *>>
      DerivedClasses;
  /// Note @p ct, entering the registry, in ClassOrder.
  void noteClassOrder(ClassType *ct);
  /// Whether @p a comes before @p b in getClassesInOrder.
  bool classBefore(const ClassType *a, const ClassType *b) const;

  // Registry of all enum types, keyed by name.  Enum types are nominal value
  // types backed by i64; they are NOT class types and live in their own map.
  std::unordered_map<std::string, EnumType *> EnumTypes;

  // Registry of all struct types, keyed by name (and by any qualified
  // import alias, see addStructTypeAlias).  A struct is a value type held in
  // place; it is not a class type and lives in its own map.
  std::unordered_map<std::string, StructType *> StructTypes;

  // Canonical FixedArrayType per (element type, length), lazily created by
  // getFixedArrayType.  Keys are canonical within this ASTContext, so
  // identity holds at any nesting depth.
  // The elements' qualifier (#368) and mode are part of the key.
  std::map<std::tuple<Type *, int64_t, uint8_t, ParamMode>, FixedArrayType *>
      FixedArrayTypes;

  // Canonical SliceType per element type, its qualifier and its mode.
  std::map<std::tuple<Type *, uint8_t, ParamMode>, SliceType *> SliceTypes;

  // Canonical QualifiedType per (qualifier, inner type): a template's type
  // argument only (#368; see ast::QualifiedType).
  std::map<std::pair<uint8_t, Type *>, QualifiedType *> QualifiedTypes;

  // Canonical OptionalType per inner type (lazily created by getOptionalType).
  // The inner Type* must be canonical, so `Node?`
  // resolves to one node everywhere and identity is pointer identity.
  std::unordered_map<Type *, OptionalType *> OptionalTypes;
  // Canonical AtomicType and TaskType per inner type (the prototype).
  std::unordered_map<Type *, AtomicType *> AtomicTypes;
  std::unordered_map<Type *, TaskType *> TaskTypes;

  // -- Tuples
  // Canonical TupleType per element-type list (lazily created by
  // getTupleType).  Key: the element Type* pointers, each canonical, so that
  // `(int, (Str, bool))` resolves to one node everywhere.
  // The elements' qualifiers (#368) and modes are part of the key, each
  // empty when every one is unique, or a value.
  std::map<std::tuple<std::vector<Type *>, std::vector<uint8_t>,
                      std::vector<ParamMode>>,
           TupleType *>
      TupleTypes;

  // -- Function types
  // Canonical FunctionType per (parameter types, modes, result type), lazily
  // created by getFunctionType; the parts are canonical, so a function type's
  // identity is pointer identity.
  // The parameters' and the result's qualifiers (#368) are part of the key.
  std::map<std::tuple<std::vector<Type *>, std::vector<ParamMode>, Type *,
                      std::vector<uint8_t>, uint8_t>,
           FunctionType *>
      FunctionTypes;

  // -- Error results (docs/language/20-errors.md)
  // Canonical FallibleType per (success, canonical members) and
  // ErrorSetType per canonical member list, lazily created by
  // getFallibleType / getErrorSetType; the parts are canonical, so identity
  // is pointer identity.
  std::map<std::pair<Type *, std::vector<Type *>>, FallibleType *>
      FallibleTypes;
  std::map<std::vector<Type *>, ErrorSetType *> ErrorSetTypes;
  /// The interned nodes of the two maps above: a FallibleType that is not
  /// one is a parsed annotation (or a template's copy of one).
  std::set<const Type *> InternedResultTypes;

  // -- Bootstrap helpers (called from the constructor)
  void buildObjectType();
  void buildStringType();

public:
  ASTContext();
  /// Its types go: counted as a change of types (ast::typeChanges), so no
  /// answer about one is taken for a type made later at its address.
  ~ASTContext();
  ASTContext(const ASTContext &) = delete;
  ASTContext &operator=(const ASTContext &) = delete;
  ASTContext(ASTContext &&) = delete;
  ASTContext &operator=(ASTContext &&) = delete;

  /// Intern a string and return a stable reference into the pool.
  /// The reference is valid for the lifetime of this ASTContext.
  const std::string &intern(const std::string &s) {
    return *StringPool.insert(s).first;
  }

  /// Create an AST node of type T, store it in the pool, return a raw pointer.
  template <ASTNodeType T, typename... Args> T *make(Args &&...args) {
    auto node = std::make_unique<T>(std::forward<Args>(args)...);
    T *ptr = node.get();
    Pool.push_back(std::move(node));
    return ptr;
  }

  // -- ClassTypeBuilder
  //
  // Fluent API for constructing ClassType nodes with methods, fields, and
  // operators in a declarative style.  Usage:
  //
  //   auto *ty = ctx.buildClassType("Foo", parentTy)
  //                  .addOp(BinaryOpcode::Eq)
  //                  .method("bar", retTy, {paramTy})
  //                  .field("x", intTy)
  //                  .build();
  //
  class ClassTypeBuilder {
    ASTContext &Ctx;
    ClassType *Ty;

  public:
    ClassTypeBuilder(ASTContext &ctx, ClassType *ty);

    /// Add a supported binary operator.
    ClassTypeBuilder &addOp(BinaryOpcode op);

    /// Add a supported unary operator.
    ClassTypeBuilder &addOp(UnaryOpcode op);

    /// Obj's operators (== !=) and vtable slots (destroy, toString, equals:
    /// slots 0-2, Runtime.h), which every builtin class starts with.
    ClassTypeBuilder &objectSlots();

    /// Declare a virtual method and add it to the class (updates the vtable).
    ClassTypeBuilder &method(const std::string &name, Type *retTy,
                             std::vector<Type *> params = {},
                             uint16_t flags = MethodDecl::None,
                             ParamModes modes = {});

    /// Add an instance field.
    ClassTypeBuilder &field(const std::string &name, Type *ty,
                            bool weak = false, Qualifier qual = {});

    /// Finish building, register in the context's class type registry, and
    /// return the ClassType.
    ClassType *build();
  };

  /// Start building a new ClassType owned by this context.
  ClassTypeBuilder buildClassType(const std::string &name,
                                  ClassType *superClass = nullptr);

  // Canonical builtin type accessors.
  BuiltinType *getIntTy() const { return IntTy; }
  BuiltinType *getFloatTy() const { return FloatTy; }
  BuiltinType *getBoolTy() const { return BoolTy; }
  BuiltinType *getCharTy() const { return CharTy; }
  BuiltinType *getVoidTy() const { return VoidTy; }

  /// The canonical poison type (see ast::PoisonType).  Sema-internal: it has
  /// no name, so lookupType never returns it.
  PoisonType *getPoisonTy() const { return PoisonTy; }
  /// The canonical placeholder type of a `None` nothing has typed yet (see
  /// ast::NoneType).  Sema-internal: it has no name.
  NoneType *getNoneTy() const { return NoneTy; }

  // Canonical class type accessors.
  ClassType *getObjTy() const { return ObjTy; }
  ClassType *getStrTy() const { return StrTy; }

  /// Return the canonical FixedArrayType of @p length elements of type
  /// @p elemTy (`[int; 3]`), creating it on first use.  @p elemTy must itself
  /// be canonical (a builtin singleton, a registered ClassType/EnumType, or
  /// another canonical type), so that type identity is pointer identity.
  /// @p elemQual is the elements' qualifier (#368): `[shared view Node; 4]`,
  /// and @p elemMode their mode: `[view Str; 2]`.
  FixedArrayType *getFixedArrayType(Type *elemTy, int64_t length,
                                    Qualifier elemQual = {},
                                    ParamMode elemMode = ParamMode::Value);
  /// The canonical slice of @p elemTy (see ast::SliceType); Sema-internal.
  SliceType *getSliceType(Type *elemTy, Qualifier elemQual = {},
                          ParamMode elemMode = ParamMode::Value);
  /// The canonical `q T` of a template's type argument (#368; see
  /// ast::QualifiedType): @p innerTy canonical and not itself qualified.
  /// A unique @p q is no qualifier: @p innerTy itself.
  Type *getQualifiedType(Qualifier q, Type *innerTy);

  /// Return the canonical OptionalType wrapping @p innerTy, creating it on
  /// first use.  @p innerTy must itself be canonical (see getFixedArrayType).
  /// Sema resolves every parser-emitted (source-located) OptionalType to this
  /// node.
  OptionalType *getOptionalType(Type *innerTy);
  /// The canonical `atomic T` / task of @p innerTy (canonical), created on
  /// first use (the concurrency prototype).
  AtomicType *getAtomicType(Type *innerTy);
  TaskType *getTaskType(Type *innerTy);

  /// Return the canonical TupleType with the given element types, creating
  /// it on first use.  Each element must itself be canonical (see
  /// getFixedArrayType) so that tuple type identity is pointer identity.
  /// @p elemQuals are the elements' qualifiers (#368), parallel to
  /// @p elemTys or empty; all unique is the same as empty.  @p elemModes
  /// are the elements' modes, the same way: all values is empty.
  TupleType *getTupleType(std::vector<Type *> elemTys,
                          std::vector<Qualifier> elemQuals = {},
                          std::vector<ParamMode> elemModes = {});

  /// Return the canonical FunctionType of the given parameter types and
  /// modes and result type (each canonical), creating it on first use.
  /// @p paramQuals and @p resultQual are the parts' qualifiers (#368):
  /// only a by-value parameter's and the result's shared forms are kept,
  /// a borrow's being the function's own business; all unique is
  /// the same as none.
  FunctionType *getFunctionType(std::vector<Type *> paramTys,
                                std::vector<ParamMode> modes, Type *retTy,
                                std::vector<Qualifier> paramQuals = {},
                                Qualifier resultQual = {});

  /// An error set's canonical member list (docs/language/20-errors.md):
  /// @p members (each canonical, a single error type or an ErrorSetType,
  /// whose members are put in its place) sorted bytewise by their typeName
  /// spelling, with duplicates removed.  The order is the ABI: every module
  /// computes the same one for the same set.
  static std::vector<Type *>
  canonicalMembers(const std::vector<Type *> &members);
  /// The canonical result `success ! members` (members canonicalised as
  /// above): @p success itself when no member is left (`T ! never` is `T`),
  /// else the interned FallibleType.  A success that is itself a result
  /// stays the success: `(int ! A) ! B` is never `int ! A | B`.
  Type *getFallibleType(Type *success, std::vector<Type *> members);
  /// The canonical error-set value of @p members (canonicalised as above):
  /// the member itself when there is one, else the interned ErrorSetType
  /// (nullptr for none: an empty set is PR 2's `never`).
  Type *getErrorSetType(std::vector<Type *> members);
  /// Whether @p ty is a result or a set value made by the two functions
  /// above, not a parsed annotation.
  bool isInternedResultType(const Type *ty) const {
    return InternedResultTypes.count(ty) != 0;
  }
  /// Whether the program has a result or a set value anywhere.
  bool hasResultTypes() const { return !InternedResultTypes.empty(); }

  /// Return the canonical BuiltinType* for a given Kind.
  BuiltinType *getBuiltinType(BuiltinType::Kind k) const;

  /// Register a class type in the name -> type registry.
  void registerClassType(ClassType *ct);

  /// Pre-register a ClassType stub (name + superclass; no fields/methods yet).
  /// Places the type in the registry immediately so that forward field-type
  /// references within the same compilation unit resolve correctly.
  /// Fields and methods may be added via addField() / addMethod() afterwards.
  ClassType *preRegisterClassType(const std::string &name,
                                  ClassType *superClass = nullptr);

  /// Look up a registered class type by name.  Returns nullptr if not found.
  /// A module's own type is registered under its canonical name
  /// (`$lib::tree::Node`, Sema::canonicalTypeName); the module's code spells
  /// it bare, so a name found nowhere is looked up again under the
  /// module's own qualifier (setOwnTypeQualifier).  The same holds for
  /// enums and structs.
  ClassType *lookupClassType(const std::string &name) const;

  /// The hidden qualifier (`$lib::tree`) under which the module this
  /// context holds registers its own types; empty for a program's main
  /// module, whose types keep their bare names.
  void setOwnTypeQualifier(std::string qualifier) {
    OwnTypeQualifier = std::move(qualifier);
  }
  const std::string &getOwnTypeQualifier() const { return OwnTypeQualifier; }
  /// @p name under the own qualifier, or "" when there is none or @p name
  /// is qualified already.
  std::string ownTypeName(const std::string &name) const;

  /// Create and register a new (empty) EnumType.  Variants are added to the
  /// returned type via addVariant().  Returns nullptr if the name is taken.
  EnumType *registerEnumType(const std::string &name, SourceLocation loc);

  /// Look up a registered enum type by name.  Returns nullptr if not found.
  EnumType *lookupEnumType(const std::string &name) const;

  /// Read-only view of the enum type registry.
  const std::unordered_map<std::string, EnumType *> &getEnumTypes() const {
    return EnumTypes;
  }

  /// Create and register a new (empty) StructType.  Fields are added to the
  /// returned type via addField().  Returns nullptr if the name is taken.
  StructType *registerStructType(const std::string &name, SourceLocation loc);

  /// Look up a registered struct type by name.  Returns nullptr if not found.
  StructType *lookupStructType(const std::string &name) const;

  /// Register an additional name that resolves to an already-registered
  /// StructType (a qualified alias like "module::Point").  Has no effect if
  /// the alias is already present.
  void addStructTypeAlias(const std::string &alias, StructType *st);

  /// Read-only view of the struct type registry.
  const std::unordered_map<std::string, StructType *> &getStructTypes() const {
    return StructTypes;
  }

  /// Register an additional name that resolves to an already-registered
  /// ClassType (e.g. a qualified alias like "module::Foo" -> Foo's ClassType).
  /// Has no effect if the alias is already present.
  void addClassTypeAlias(const std::string &alias, ClassType *ct);

  /// Register an additional name that resolves to an already-registered
  /// EnumType (e.g. a qualified alias like "module::Color" -> Color's
  /// EnumType). Has no effect if the alias is already present.
  void addEnumTypeAlias(const std::string &alias, EnumType *et);

  /// Look up any type by name: builtins (int, float, bool, void) first,
  /// then the enum, struct and class type registries.  Returns nullptr if
  /// not found.
  Type *lookupType(const std::string &name) const;

  /// Read-only view of the class type registry (used by Sema to export types
  /// across module boundaries).
  const std::unordered_map<std::string, ClassType *> &getClassTypes() const {
    return ClassTypes;
  }

  /// Every class in the registry, each once, in the order of declaration:
  /// imported classes in import order, each module's in the order it
  /// declares them, then the module's own classes in source order, an
  /// instance of a generic class where the module first names it.  A class
  /// the module did not declare or name enters the order where it entered
  /// the registry.  Unlike getClassTypes, a walk over it does not depend on
  /// the standard library's hash.
  std::vector<ClassType *> getClassesInOrder() const;

  /// The classes derived from @p ct at any depth, in getClassesInOrder's
  /// order.
  std::vector<ClassType *> getDerivedClasses(const ClassType *ct) const;

  /// Put @p classes, each registered, in this order among the places they
  /// hold in the order (an imported module's classes in the order it
  /// declares them, whatever order their superclasses made them enter in).
  void orderClasses(const std::vector<ClassType *> &classes);

  /// Make @p super the superclass of @p ct, which was registered on another
  /// (Obj, until Sema instantiated `Base<int>` of `class C extn
  /// Base<int>`): its vtable is @p super's, and it is among @p super's
  /// subclasses.
  void setClassSuper(ClassType *ct, ClassType *super);

  /// Note that the module being checked declares @p ct, or first names it
  /// (an instance of a generic class), at @p at.  The classes noted go
  /// together, at the place of the first one noted, in source order.
  void placeClass(ClassType *ct, SourceLocation at);
};

/// Canonical display name for a type: builtin keyword ("int", "float", …),
/// class, struct or enum name, element name plus "[]" for arrays, inner name
/// plus "?" for optionals, and "unknown" for null or unrecognised types.  The
/// single source of truth shared by Sema diagnostics, module-export
/// serialisation (SemaImport, which parses the "[]" / "?" suffixes back), and
/// specialized array-type naming.
std::string typeName(Type *ty);

} // namespace ast
} // namespace paykan
