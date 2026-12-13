// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Deep-copy of declarations with type-parameter substitution (generics).

#pragma once

#include "AST.h"
#include "ASTContext.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace paykan {
namespace ast {

/// Which of the type parameters an instantiation's copy substitutes each
/// type argument written in the copy names (ASTCloner::recordTypeArgs): in
/// the copy of `L7<T>`, `X<T>` names `T`, and `L0<int>` none.
struct WrittenTypeArgs {
  /// The copy's name (interned): the parameters are its instantiation's.
  const std::string *Copy = nullptr;
  /// Per argument, bit i for the i-th type parameter.
  std::vector<uint64_t> Params;
  /// The same for the arguments written after a call's owner type
  /// (CallExpr::getOwnerTypeArgs, #353).
  std::vector<uint64_t> OwnerParams;
};
/// By type application of a copy: a GenericType, or the CallExpr or
/// EnumValueExpr whose written type arguments they are.
using WrittenTypeArgMap = std::unordered_map<const ASTNode *, WrittenTypeArgs>;

/// A list of @p T shared by its copies until one of them changes it: a
/// record of what a value writes holds the records of its parts, and a
/// chain of values made of one another (`x2 = (move x1, 0)`) shares them
/// instead of copying each one deeper.
template <typename T> class SharedList {
  std::shared_ptr<std::vector<T>> Items;
  static const std::vector<T> &none() {
    static const std::vector<T> empty;
    return empty;
  }
  /// The list, this copy's own.
  std::vector<T> &own() {
    if (!Items)
      Items = std::make_shared<std::vector<T>>();
    else if (Items.use_count() > 1)
      Items = std::make_shared<std::vector<T>>(*Items);
    return *Items;
  }

public:
  const std::vector<T> &items() const { return Items ? *Items : none(); }
  size_t size() const { return items().size(); }
  bool empty() const { return items().empty(); }
  const T &operator[](size_t i) const { return items()[i]; }
  T &operator[](size_t i) { return own()[i]; }
  const T &front() const { return items().front(); }
  typename std::vector<T>::const_iterator begin() const {
    return items().begin();
  }
  typename std::vector<T>::const_iterator end() const { return items().end(); }
  void push_back(T item) { own().push_back(std::move(item)); }
  template <typename... Args> void emplace_back(Args &&...args) {
    own().emplace_back(std::forward<Args>(args)...);
  }
};

/// What the type annotation of a copy's declaration writes with the type
/// parameters the substitutions that made it replace
/// (ASTCloner::recordWrittenDecls): an instance reads by these which
/// values its template writes as a type parameter, where the types
/// themselves cannot say (`s: S` and `t: T` are the same type at `T = S`),
/// so that a call goes through a bound only on those (Sema::typeIsParam).
struct WrittenDecl {
  /// The type parameter it is, a qualifier and an optional aside
  /// (`t: view T?`): interned; null where it is none.
  const std::string *Head = nullptr;
  /// The same for the parts the annotation writes, a qualifier aside: a
  /// tuple's elements (`p: (S, T)`), an array's element, alone
  /// (`xs: T[]`, with Array set), a result's success, alone
  /// (`r: S ! A`, with Result set), or a function's result, alone
  /// (`f: fn(S) -> S`, with Function set).  None where it writes none: a
  /// type parameter whose argument is a tuple has no parts.
  SharedList<WrittenDecl> Parts;
  bool Array = false;
  bool Result = false;
  bool Function = false;
  /// The template a generic class or struct the annotation applies is
  /// named by, as written (`b: Box<S>`: interned), its type arguments the
  /// parts, one each; `Self` for `o: Self`, the class itself; null where
  /// it is none.
  const std::string *Class = nullptr;
};
/// By declaration of a copy: a parameter (its address in its function's or
/// lambda's list), a VarDecl (a local or a field) or a MatchArm (its
/// binding).  Also by a copy's LambdaExpr, its written result (as a
/// function type's, Function set), and by a copy's CallExpr or
/// MethodCallExpr, its written
/// type arguments (`id<S>(s)`, `h.m<S>(s)`: one part each, no flag set),
/// and by a copy's CallExpr's owner type arguments (their list's address),
/// those (`Box<S>::make(s)`).
using WrittenDeclMap = std::unordered_map<const void *, WrittenDecl>;

// Clones a generic declaration into a concrete one.
//
// Monomorphisation works on the AST: a class or function template is never
// type-checked itself; each instantiation is a fresh deep copy of the
// declaration in which every type annotation naming a type parameter is
// replaced by the corresponding type argument.  The copy is then registered
// and checked by Sema exactly like a hand-written declaration, and lowered
// without any generics-specific code path.
//
// Substitution rules for a type annotation:
//   * ClassType stub whose name is a type parameter  -> the argument type
//   * ArrayType, FixedArrayType                      -> element substituted
//   * GenericType (Box<T>)                           -> arguments substituted
//   * OptionalType (T?)                              -> inner type substituted
//     (T's argument itself when it is optional, and a match arm naming T
//     then names what that optional wraps)
//   * TupleType ((T, int))                           -> elements substituted
//   * StructType (a resolved struct)                 -> a stub by its name
//   * anything else (builtin, enum, other class)     -> shared, not copied
// Source locations are preserved on every cloned node, so a diagnostic inside
// an instantiation points at the template's source text.
//
// Expressions and statements are copied node by node; every node of the copy
// is fresh, so Sema's per-node annotations (resolved types, rewritten callee
// names, canonical match-arm types) never leak from one instantiation into
// another or into the template.
//
// A template of another module (docs/design/pkm.md §4) is copied twice.  Its
// module copies it once with a Renamer, which spells every name the module
// declares or imports as the hidden qualified name an importer registers
// (Sema::exportTemplates).  The importer copies that from the other
// module's ASTContext into its own (`Foreign`): every name is interned anew
// and every type is rebuilt, a class or an enum as a stub by its name, so
// nothing of the other context leaks into the copy.
class ASTCloner {
public:
  /// How a template's module spells the names of its own and its imports'
  /// declarations for an importer; a name returned unchanged stays as it is.
  struct Renamer {
    virtual ~Renamer() = default;
    /// A class or an enum, in a type annotation or an `Enum::Variant`.
    virtual std::string type(const std::string &name) const = 0;
    /// A generic class, in `Box<T>`.
    virtual std::string generic(const std::string &name) const = 0;
    /// The callee of a call: a function, a constructor or a template.
    virtual std::string callee(const std::string &name) const = 0;
  };

private:
  ASTContext &Ctx;
  std::unordered_map<std::string, Type *> Subst;
  const Renamer *Names;
  bool Foreign;
  /// Where recordTypeArgs records (null: nowhere), the parameters its
  /// substitution replaces, in order, and the copy's name.
  WrittenTypeArgMap *Written = nullptr;
  std::vector<const std::string *> WrittenParams;
  const std::string *WrittenCopy = nullptr;
  /// Where recordWrittenDecls records (null: nowhere).
  WrittenDeclMap *Decls = nullptr;
  /// The names the records give the substitution's parameters, where they
  /// are not their own (writeParamsAs).
  std::unordered_map<std::string, const std::string *> WrittenAs;

  /// @p s interned in this context (a no-op for a name already there).
  const std::string &in(const std::string &s) { return Ctx.intern(s); }
  /// A class or enum annotation named @p name: shared, or a stub by its
  /// (renamed) name.
  Type *named(Type *ty, const std::string &name);
  /// The bits of the WrittenParams the type annotation @p ty names.
  uint64_t paramsNamed(const Type *ty) const;
  /// What the annotation @p ty writes with the type parameters the
  /// substitution replaces, and its parts.
  WrittenDecl describe(const Type *ty);
  /// Record what the annotation @p ty of the declaration @p orig writes,
  /// for its copy @p copy (recordWrittenDecls).
  void noteDecl(const void *copy, const void *orig, const Type *ty);
  /// Record @p here, what the original @p orig of @p copy writes with this
  /// substitution's parameters (noteDecl).
  void noteWritten(const void *copy, const void *orig, WrittenDecl here);
  /// Record what the written type arguments @p args of the call @p orig
  /// write, one part each, for its copy @p copy (recordWrittenDecls).
  void noteCallTypeArgs(const void *copy, const void *orig,
                        const std::vector<Type *> &args);
  /// The type parameter the annotation @p ty is, a qualifier and an
  /// optional aside: null where it is none.
  const std::string *headParam(const Type *ty);
  /// Record the written type arguments @p args of @p node, a type
  /// application of the copy.
  void noteTypeArgs(const ASTNode *node, const std::vector<Type *> &args,
                    bool owner = false);

public:
  ASTCloner(ASTContext &ctx, std::unordered_map<std::string, Type *> subst,
            const Renamer *names = nullptr, bool foreign = false)
      : Ctx(ctx), Subst(std::move(subst)), Names(names), Foreign(foreign) {}

  /// Record in @p out, for each type application of the copies made from
  /// now on, which of @p params, the type parameters the substitution
  /// replaces, in order, each of its written type arguments names, for the
  /// copy named @p copy.  Nothing is recorded for more than 64 parameters.
  void recordTypeArgs(WrittenTypeArgMap &out,
                      const std::vector<const std::string *> &params,
                      const std::string &copy);

  /// Record in @p out, for each declaration of the copies made from now on
  /// (a parameter, a local, a field, a match arm's binding), what its type
  /// annotation writes with the type parameters the substitution replaces;
  /// a copy of a copy keeps what its original's record says too.
  void recordWrittenDecls(WrittenDeclMap &out) { Decls = &out; }
  /// Record each of @p params, parameters the substitution replaces, as
  /// the same of @p as, in order: an `impl` block names its type's
  /// parameters by position, under any names (`impl P<Y, X>` of a
  /// `class P<X, Y>`), and its records name them as the type does.
  void writeParamsAs(const std::vector<const std::string *> &params,
                     const std::vector<const std::string *> &as);

  /// Substitute type parameters inside @p ty.  Returns @p ty itself when
  /// nothing inside it changes.
  Type *cloneType(Type *ty);

  Expr *cloneExpr(Expr *e);
  Stmt *cloneStmt(Stmt *s);
  /// The copy of the link of a chain @p link (chainOperand) whose operand's
  /// copy is @p operand.  cloneExpr copies a chain from its innermost link
  /// out, in a loop, so that a chain of any length costs no stack.
  Expr *cloneLink(Expr *link, Expr *operand);
  CompoundStmt *cloneCompound(CompoundStmt *cs);

  /// Copy a function (or method) under a new name.  The copy has no type
  /// parameters.
  FuncDecl *cloneFuncDecl(FuncDecl *fn, const std::string &newName);

  /// Copy a class under a new name (fields, methods, superclass name).  The
  /// copy has no type parameters.
  ClassDecl *cloneClassDecl(ClassDecl *cd, const std::string &newName);

  /// Copy a struct under a new name (fields, and the `impl` methods Sema
  /// added).  The copy has no type parameters.
  StructDecl *cloneStructDecl(StructDecl *sd, const std::string &newName);

  /// Copy an `impl` block for the type named @p newTypeName.  The copy has
  /// no type parameters.
  /// Copy an `impl` block for the type @p newTypeName.  A generic method
  /// (one with type parameters of its own, #353) is left out of an
  /// instantiation's copy, whose methods are concrete: its instantiations
  /// are made from the template.  With @p keepGeneric (a template's copy)
  /// it is copied as a template, its type parameters kept.
  ImplDecl *cloneImplDecl(ImplDecl *im, const std::string &newTypeName,
                          bool keepGeneric = false);

  /// Copy an enum under a new name (its variants and their fields).  The
  /// copy has no type parameters.
  EnumDecl *cloneEnumDecl(EnumDecl *ed, const std::string &newName);

  /// Copy a template as a template: same name, same type parameters, and
  /// its `is` list (an instance's copy, above, has none: its template's is
  /// its blocks).
  FuncDecl *cloneTemplate(FuncDecl *fn);
  ClassDecl *cloneTemplate(ClassDecl *cd);
  StructDecl *cloneTemplate(StructDecl *sd);
  ImplDecl *cloneTemplate(ImplDecl *im);
  EnumDecl *cloneTemplate(EnumDecl *ed);
  /// A trait with its requirements: the names its requirements' annotations
  /// spell are renamed like a body's, its own name is not (an importer
  /// qualifies it, injectTemplates).
  TraitDecl *cloneTemplate(TraitDecl *td);
  /// The type parameters' bounds of a template, cloned.
  TypeParamBounds cloneBounds(const TypeParamBounds &bounds);
  /// A declaration's `is` list, cloned.
  std::vector<Type *> cloneTraits(const std::vector<Type *> &traits);
};

} // namespace ast
} // namespace paykan
