// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0

#include "Sema.h"
#include "ASTClone.h"
#include "Names.h"
#include "NativeABI.h"
#include "SemaInternal.h"
#include "TypeQueries.h"
#include "paykan/modules/ModuleResolver.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

namespace paykan {
namespace sema {

// Static module cache.
StringMap<Sema::ModuleInfo> Sema::ModuleCache;
StringMap<std::shared_ptr<SemaContext>> Sema::ModuleContextCache;

// -- Scope / ScopeGuard

Sema::Scope::Scope(Scope *parent) : Parent(parent) {}

ast::Type *Sema::Scope::lookup(std::string_view name) const {
  auto it = Locals.find(name);
  if (it != Locals.end())
    return it->second;
  return Parent ? Parent->lookup(name) : nullptr;
}

// Whether @p q says more than a plain unique binding: a form, a read-only
// unique one (a `view` lock binding), or a type argument's mark.
static bool saysMore(const ast::Qualifier &q) {
  return !q.isUnique() || !q.Mutable || q.FromArgument;
}

bool Sema::Scope::declare(std::string_view name, ast::Type *ty,
                          ast::Qualifier q) {
  if (!Locals.try_emplace(std::string(name), ty).second)
    return false;
  if (saysMore(q))
    Quals[std::string(name)] = q;
  return true;
}

void Sema::Scope::set(std::string_view name, ast::Type *ty, ast::Qualifier q) {
  Locals[std::string(name)] = ty;
  if (saysMore(q))
    Quals[std::string(name)] = q;
  else if (auto it = Quals.find(name); it != Quals.end())
    Quals.erase(it);
}

void Sema::Scope::retype(std::string_view name, ast::Type *ty) {
  Locals[std::string(name)] = ty;
}

const ast::Qualifier *Sema::Scope::formHere(std::string_view name) const {
  if (!Locals.count(name))
    return nullptr;
  static const ast::Qualifier unique;
  auto it = Quals.find(name);
  return it == Quals.end() ? &unique : &it->second;
}

bool Sema::Scope::contains(std::string_view name) const {
  return Locals.count(name);
}

Sema::Scope *Sema::Scope::findOwner(std::string_view name) {
  if (Locals.count(name))
    return this;
  return Parent ? Parent->findOwner(name) : nullptr;
}

Sema::ScopeGuard::ScopeGuard(Sema &s)
    : S(s), ScopeObj(std::make_unique<Scope>(s.CurrentScope)) {
  ScopeObj->Id = S.NextScopeId++;
  S.CurrentScope = ScopeObj.get();
}

Sema::ScopeGuard::~ScopeGuard() { S.CurrentScope = ScopeObj->Parent; }

// -- Helpers

Sema::Sema(ast::ASTContext &ctx, DiagEngine &diags,
           const std::string &projectRoot, const std::string &frontendName)
    : Diags(diags), Ctx(ctx), ProjectRoot(projectRoot),
      FrontendName(frontendName) {}

void Sema::declareFunction(std::string_view name, ast::Type *retTy,
                           std::vector<ast::Type *> paramTys, bool isBuiltin) {
  FunctionSig sig;
  sig.ReturnType = retTy;
  sig.ParamTypes = std::move(paramTys);
  sig.IsBuiltin = isBuiltin;
  FunctionTable[std::string(name)] = std::move(sig);
}

const Sema::FunctionSig *Sema::lookupFunction(std::string_view name) const {
  // A function named after one of the module's own types (its constructor,
  // a `static fn`), as the module's code spells it, is the type's.
  auto it = FunctionTable.find(name);
  if (it == FunctionTable.end())
    it = FunctionTable.find(functionKey(name));
  return it != FunctionTable.end() ? &it->second : nullptr;
}

bool Sema::checkDeclNameAvailable(const std::string &declared,
                                  ast::SourceLocation loc, DeclKind kind) {
  // A type of the module's own by the name the module writes, which is the
  // one a builtin, a trait or a template would take; the module's own
  // types are found by it too (ASTContext::ownTypeName).
  const std::string name =
      isOwnTypeName(declared) ? shortTypeName(declared) : declared;
  // A builtin type's name (`int`, `u8`, `void`, ...; the parser resolves
  // them before any declaration is seen) is nobody's to declare.
  if (ast::BuiltinType::Kind builtin; ast::builtinKindOfName(name, builtin)) {
    error(loc, "'" + name + "' is a builtin type and cannot be redeclared");
    return false;
  }
  // A type an import reached is named by its module (canonicalTypeName),
  // but an instantiation of a generic type by its template's short name
  // (#428): a declaration named like one conflicts with it, whatever it
  // declares (`Result<int, int>`, an instance of a generic function).
  const bool imported = ImportedTypeOrigins.count(name) != 0;
  const auto importConflict = [&] {
    const char *what = "function";
    switch (kind) {
    case DeclKind::Function:
      break;
    case DeclKind::Class:
      what = "class";
      break;
    case DeclKind::Enum:
      what = "enum";
      break;
    case DeclKind::Trait:
      what = "trait";
      break;
    case DeclKind::Struct:
      what = "struct";
      break;
    }
    error(loc, std::string(what) + " '" + name +
                   "' conflicts with an imported type of the same name");
    // Its uses mean this declaration, and are follow-ons of this error.
    ErroneousNames.insert(name);
    return false;
  };
  // Compiler builtins are registered before any user declaration and must
  // never be replaced.  Which names are builtin is not spelled out here: a
  // class is builtin iff the ASTContext bootstrap flagged it
  // (ClassType::Builtin), and a function iff run() registered it so
  // (FunctionSig::IsBuiltin).  Classes are checked first so a name that is
  // both (`Str` is a class and a conversion function) reports as a class.
  if (auto *ct = Ctx.lookupClassType(name)) {
    if (ct->isBuiltin())
      error(loc, "'" + name + "' is a builtin class and cannot be redeclared");
    else if (imported)
      return importConflict();
    else
      error(loc, "'" + name + "' is already declared as a class");
    return false;
  }
  if (const auto *sig = lookupFunction(name); sig && sig->IsBuiltin) {
    error(loc, "'" + name + "' is a builtin function and cannot be redeclared");
    return false;
  }
  if (Ctx.lookupStructType(name)) {
    if (imported)
      return importConflict();
    if (kind == DeclKind::Class)
      error(loc,
            "class '" + name + "' conflicts with a struct of the same name");
    else
      error(loc, "'" + name + "' is already declared as a struct");
    return false;
  }
  if (Ctx.lookupEnumType(name)) {
    if (imported)
      return importConflict();
    if (kind == DeclKind::Enum)
      error(loc, "redefinition of enum '" + name + "'");
    else if (kind == DeclKind::Class)
      error(loc,
            "class '" + name + "' conflicts with an enum of the same name");
    else
      error(loc, "'" + name + "' is already declared as an enum");
    return false;
  }
  if (lookupFunction(name)) {
    if (kind == DeclKind::Function)
      error(loc, "redefinition of function '" + name + "'");
    else
      error(loc, "'" + name + "' is already declared as a function");
    return false;
  }
  if (auto t = Traits.find(name); t != Traits.end()) {
    error(loc,
          t->second.IsBuiltin
              ? "'" + name + "' is a builtin trait and cannot be redeclared"
              : "'" + name + "' is already declared as a trait");
    return false;
  }
  // Generic templates share the namespace: a class name is also its
  // constructor, and a generic function is called like any other.
  if (ClassTemplates.count(name)) {
    error(loc, "'" + name + "' is already declared as a generic class");
    return false;
  }
  if (StructTemplates.count(name)) {
    error(loc, "'" + name + "' is already declared as a generic struct");
    return false;
  }
  if (EnumTemplates.count(name)) {
    error(loc, "'" + name + "' is already declared as a generic enum");
    return false;
  }
  if (FuncTemplates.count(name)) {
    error(loc, "'" + name + "' is already declared as a generic function");
    return false;
  }
  return true;
}

bool Sema::isImportClashUse(std::string_view name) {
  const std::string_view type = name.substr(0, name.find(names::kQualSep));
  if (!ErroneousNames.count(type) || !ImportedTypeOrigins.count(type))
    return false;
  ++SuppressedFollowOns;
  return true;
}

void Sema::error(ast::SourceLocation loc, const std::string &msg) {
  // Another module's names as the program spells them (displayName),
  // whichever part of the message spelled them.
  const std::string shown = displayName(msg);
  // A conditional's branches are checked against one slot's location: the
  // same error from another branch is the one already reported (in the
  // same file, with the same instantiation notes).
  if (BranchErrors) {
    std::string key = Diags.getSourceName() + '\0' +
                      std::to_string(loc.getLineStart()) + ":" +
                      std::to_string(loc.getColumnStart()) + ":" + shown;
    // (Each part of a requirement a block resolves is a place of its own.)
    if (ResolvingRequirement)
      key.append(1, '\0')
          .append(std::to_string(ResolvingRequirement->PartLoc.getLineStart()))
          .append(1, ':')
          .append(
              std::to_string(ResolvingRequirement->PartLoc.getColumnStart()));
    for (const InstantiationFrame &f : InstantiationStack)
      key.append(1, '\0')
          .append(f.Name)
          .append(1, '\0')
          .append(f.File)
          .append(1, '\0')
          .append(std::to_string(f.RequestLoc.getLineStart()))
          .append(1, ':')
          .append(std::to_string(f.RequestLoc.getColumnStart()));
    if (!BranchErrors->insert(std::move(key)).second)
      return;
  }
  Diags.error(loc, shown);
  // An error inside an instantiation points at the template's source text
  // (clones keep their locations); say which instantiation was being checked
  // and where it was requested, innermost first, like a C++ compiler.  A
  // request in another module's template is shown in that module's file.
  // An error in a requirement resolved for a block is the block's: say which
  // part of which requirement, where it is written, in its place among them.
  const BlockRequirement *req =
      ResolvingRequirement &&
              ResolvingRequirement->Depth <= InstantiationStack.size()
          ? ResolvingRequirement
          : nullptr;
  if (InstantiationStack.empty() && !req)
    return;
  const std::string file = Diags.getSourceName();
  const std::vector<std::string> *lines = Diags.getSourceLines();
  for (size_t i = InstantiationStack.size();; --i) {
    if (req && i == req->Depth) {
      Diags.setSourceInfo(req->File, req->Lines);
      Diags.note(req->PartLoc, "in " + displayName(req->Part));
    }
    if (i == 0)
      break;
    const InstantiationFrame &f = InstantiationStack[i - 1];
    Diags.setSourceInfo(f.File, f.Lines);
    Diags.note(f.RequestLoc, "in instantiation of '" + displayName(f.Name) +
                                 "' requested here");
  }
  Diags.setSourceInfo(file, lines);
}

void Sema::warning(ast::SourceLocation loc, const std::string &msg) {
  Diags.warning(loc, displayName(msg));
}

void Sema::note(ast::SourceLocation loc, const std::string &msg) {
  Diags.note(loc, displayName(msg));
}

// Type equality.  Every type Sema compares is canonical -- builtin singletons,
// registered ClassType/EnumType instances, and the types ASTContext interns
// per element (arrays, slices, optionals, tuples) -- so pointer identity is
// the whole test; the structural fallback never fires for resolved types.
bool Sema::typesEqual(ast::Type *a, ast::Type *b) {
  if (a == b)
    return true;
  if (!a || !b)
    return false;
  if (a->getKind() != b->getKind())
    return false;
  // A struct is nominal: equal to itself only (the identity test above).
  if (ast::isa<ast::StructType>(a))
    return false;
  if (auto *ao = ast::dyn_cast<ast::OptionalType>(a))
    return typesEqual(ao->getInnerType(),
                      ast::cast<ast::OptionalType>(b)->getInnerType());
  if (auto *ta = ast::dyn_cast<ast::TupleType>(a)) {
    auto *tb = ast::cast<ast::TupleType>(b);
    if (ta->getArity() != tb->getArity())
      return false;
    for (size_t i = 0; i < ta->getArity(); ++i)
      if (!typesEqual(ta->getElementType(i), tb->getElementType(i)) ||
          !(ta->getElemQual(i) == tb->getElemQual(i)))
        return false;
    return true;
  }
  return false;
}

ast::Type *Sema::promotedOperandType(const ast::Type *lhs,
                                     const ast::Type *rhs) const {
  const ast::Type *intTy = Ctx.getIntTy();
  ast::Type *floatTy = Ctx.getFloatTy();
  if ((lhs == intTy && rhs == floatTy) || (lhs == floatTy && rhs == intTy))
    return floatTy;
  return nullptr;
}

namespace {

/// Whether an element borrowed as @p src goes where one is @p dst
/// (docs/language/09-arrays.md, "Borrowed elements"): as it is, viewed (an
/// owned element into a `view` one, `[Str; 2]` into `[view Str; 2]`), or
/// copied out of a `view` or an `edit` one (which checkAssignable asks be
/// Copyable), or an `edit` one's place viewed.  An `edit` element names a
/// place, and only one does.
bool elementModeConverts(ast::ParamMode dst, ast::ParamMode src) {
  using M = ast::ParamMode;
  return dst == src || (dst == M::View && src == M::Value) ||
         (dst == M::Value && src == M::View) ||
         (src == M::Inout && dst != M::Inout);
}

/// Whether a value of type @p src, assignable to @p dst, has an `edit`
/// element where @p dst holds a value (or a `view` of one).
bool readsAnEdit(const ast::Type *dst, const ast::Type *src) {
  if (dst == src)
    return false;
  if (const auto *sf = ast::dyn_cast<ast::FixedArrayType>(src)) {
    const auto *df = ast::dyn_cast<ast::FixedArrayType>(dst);
    return df && ((sf->getElemMode() == ast::ParamMode::Inout &&
                   df->getElemMode() != ast::ParamMode::Inout) ||
                  readsAnEdit(df->getElementType(), sf->getElementType()));
  }
  if (const auto *ss = ast::dyn_cast<ast::SliceType>(src)) {
    const auto *ds = ast::dyn_cast<ast::SliceType>(dst);
    return ds && ((ss->getElemMode() == ast::ParamMode::Inout &&
                   ds->getElemMode() != ast::ParamMode::Inout) ||
                  readsAnEdit(ds->getElementType(), ss->getElementType()));
  }
  const auto *st = ast::dyn_cast<ast::TupleType>(src);
  const auto *dt = ast::dyn_cast<ast::TupleType>(dst);
  if (!st || !dt || st->getArity() != dt->getArity())
    return false;
  for (size_t i = 0; i < st->getArity(); ++i)
    if ((st->getElemMode(i) == ast::ParamMode::Inout &&
         dt->getElemMode(i) != ast::ParamMode::Inout) ||
        readsAnEdit(dt->getElementType(i), st->getElementType(i)))
      return true;
  return false;
}

/// What a slot of type @p dst takes of a value of type @p src that reads an
/// `edit` element out of its place (ast::Expr::getEditsReadInto): the slot's
/// value, the present value of an optional one, or the array a slice views;
/// nullptr for none.
ast::Type *editsReadInto(ast::ASTContext &ctx, ast::Type *dst, ast::Type *src) {
  if (!dst || !src || !ast::holdsEditElement(src))
    return nullptr;
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(dst);
      ot && !ast::isa<ast::OptionalType>(src))
    dst = ot->getInnerType();
  if (auto *ds = ast::dyn_cast<ast::SliceType>(dst))
    if (auto *sf = ast::dyn_cast<ast::FixedArrayType>(src))
      dst = ctx.getFixedArrayType(ds->getElementType(), sf->getLength(),
                                  ds->getElemQual(), ds->getElemMode());
  return readsAnEdit(dst, src) ? dst : nullptr;
}

} // namespace

bool Sema::isAssignable(ast::Type *dst, ast::Type *src) const {
  if (dst == src)
    return true;

  // A result or a set value (docs/language/20-errors.md, "Conversions").
  if (ast::isa<ast::FallibleType>(dst) || ast::isa<ast::ErrorSetType>(dst))
    return resultAssignable(dst, src);
  // Nothing else takes one: a result is unwrapped by `try` or `match`.
  if ((ast::isa<ast::FallibleType>(src) || ast::isa<ast::ErrorSetType>(src)) &&
      !ast::isa<ast::OptionalType>(dst))
    return false;

  // A slice takes a fixed-size array of exactly its element type, of any
  // length (and another slice, the same type).  Its elements may be viewed
  // (`[Str; 3]` into `view [view Str]`), or seen as the owned ones they
  // view, which it only reads (`[view Str; 2]` into `view [Str]`; an
  // `edit` slice takes its elements as they are, checkInoutArgs).
  if (auto *dstST = ast::dyn_cast<ast::SliceType>(dst)) {
    if (auto *srcST = ast::dyn_cast<ast::SliceType>(src))
      return srcST->getElementType() == dstST->getElementType() &&
             srcST->getElemQual() == dstST->getElemQual() &&
             elementModeConverts(dstST->getElemMode(), srcST->getElemMode());
    auto *srcFT = ast::dyn_cast<ast::FixedArrayType>(src);
    // Its elements' form as they are, or a unique one into a `shared` one
    // (#368: a fresh array only, checkAssignable).
    const ast::Qualifier dq = dstST->getElemQual();
    const ast::Qualifier sq = srcFT ? srcFT->getElemQual() : ast::Qualifier{};
    if (!srcFT ||
        !(sq == dq || (sq.isUnique() && dq.Form == ast::QualForm::Shared)) ||
        !elementModeConverts(dstST->getElemMode(), srcFT->getElemMode()))
      return false;
    ast::Type *d = dstST->getElementType();
    ast::Type *s = srcFT->getElementType();
    return d == s ||
           (ast::isa<ast::TupleType>(d) && ast::isa<ast::TupleType>(s) &&
            !ast::isa<ast::StructType>(d) &&
            dstST->getElemMode() != ast::ParamMode::Inout &&
            isAssignable(d, s));
  }

  // int -> float promotion.
  if (dst == Ctx.getFloatTy() && src == Ctx.getIntTy())
    return true;

  // Optional destinations (issue #5):
  //   T  -> T?   implicit widening (a present value);
  //   S? -> T?   when S -> T (covariant in the wrapped type).
  // The `None` literal is handled by checkAssignable, which sees the
  // expression and gives it the slot's type (#394).
  //   An optional primitive `int?` holds its value inline, so a plain `int`
  //   (or, for `float?`, an `int` after promotion) widens to a present
  //   value, but an `S?` only converts to `T?` when the representation is
  //   the same: `int?` -> `float?` would have to convert and is rejected.
  //   So is the optional of a result or of a set value: converting into
  //   one rebuilds its carrier, which only a present value's conversion
  //   does (checkAssignable), so `S?` -> `T?` needs one of the same set.
  if (auto *dstOT = ast::dyn_cast<ast::OptionalType>(dst)) {
    ast::Type *inner = dstOT->getInnerType();
    if (ast::isa<ast::BuiltinType>(inner))
      if (auto *srcOT = ast::dyn_cast<ast::OptionalType>(src))
        return srcOT->getInnerType() == inner;
    if (ast::isa<ast::FallibleType>(inner) ||
        ast::isa<ast::ErrorSetType>(inner))
      if (auto *srcOT = ast::dyn_cast<ast::OptionalType>(src)) {
        ast::Type *from = srcOT->getInnerType();
        return from == inner ||
               (isAssignable(inner, from) && isAssignable(from, inner));
      }
    return isAssignable(inner, ast::stripOptional(src));
  }

  // An optional never flows into a non-optional slot: `T?` -> `T` requires a
  // `match`, and an optional is not an object, so not an `Obj` either (#96;
  // the print builtins take one, see visitCallExpr).
  if (ast::isa<ast::OptionalType>(src))
    return false;

  // A struct is nominal: only itself flows into it (the identity test
  // above), and it is never a tuple of the same shape.  (Its fields can be
  // assigned, so a covariant copy would let a `Point` holding a `Dog`
  // become one holding a `Cat` through an `Animal`-typed field.)
  if (ast::isa<ast::StructType>(dst) || ast::isa<ast::StructType>(src))
    return false;

  // Tuples: assignability is element-wise and *representation-preserving*:
  // a copy is the tuple's bytes, so value elements must match exactly (no int
  // -> float promotion), while reference-typed elements may be covariant
  // (`(int, Str)` is assignable to `(int, Obj)`) because tuples are
  // immutable and every reference slot holds a box regardless of its static
  // type.
  if (auto *srcTT = ast::dyn_cast<ast::TupleType>(src)) {
    auto *dstTT = ast::dyn_cast<ast::TupleType>(dst);
    if (!dstTT || dstTT->getArity() != srcTT->getArity())
      return false;
    for (size_t i = 0; i < dstTT->getArity(); ++i) {
      ast::Type *d = dstTT->getElementType(i);
      ast::Type *s = srcTT->getElementType(i);
      // An element's form (#368): a unique reference converts into a
      // `shared` one, as a whole one does (a place's moves, under the copy
      // rule); nothing converts back.
      const ast::Qualifier dq = dstTT->getElemQual(i);
      const ast::Qualifier sq = srcTT->getElemQual(i);
      if (!(dq == sq) && !(sq.isUnique() && dq.Form == ast::QualForm::Shared))
        return false;
      // A borrowed element's mode (docs/language/09-arrays.md): an `edit`
      // one names storage of exactly its type.
      const ast::ParamMode dm = dstTT->getElemMode(i);
      const ast::ParamMode sm = srcTT->getElemMode(i);
      if (!elementModeConverts(dm, sm))
        return false;
      if (d == s)
        continue;
      if (dm == ast::ParamMode::Inout)
        return false;
      const bool sameShape =
          (ast::isRefType(d) && ast::isRefType(s)) ||
          (ast::isa<ast::TupleType>(d) && ast::isa<ast::TupleType>(s));
      if (!sameShape || !isAssignable(d, s))
        return false;
    }
    return true;
  }

  // A fixed-size array's elements convert as a tuple's do (#368): a unique
  // reference into a `shared` one, of the same type, nothing back.
  if (auto *srcFT = ast::dyn_cast<ast::FixedArrayType>(src))
    if (auto *dstFT = ast::dyn_cast<ast::FixedArrayType>(dst);
        dstFT && dstFT->getLength() == srcFT->getLength()) {
      const ast::Qualifier dq = dstFT->getElemQual();
      const ast::Qualifier sq = srcFT->getElemQual();
      if (!(dq == sq) && !(sq.isUnique() && dq.Form == ast::QualForm::Shared))
        return false;
      if (!elementModeConverts(dstFT->getElemMode(), srcFT->getElemMode()))
        return false;
      ast::Type *d = dstFT->getElementType();
      ast::Type *s = srcFT->getElementType();
      if (dstFT->getElemMode() == ast::ParamMode::Inout)
        return d == s;
      return d == s ||
             (((ast::isa<ast::FixedArrayType>(d) &&
                ast::isa<ast::FixedArrayType>(s)) ||
               (ast::isa<ast::TupleType>(d) && ast::isa<ast::TupleType>(s))) &&
              isAssignable(d, s));
    }

  // ClassType subtyping: src <: dst.
  if (auto *dstCT = ast::dyn_cast<ast::ClassType>(dst))
    if (auto *srcCT = ast::dyn_cast<ast::ClassType>(src))
      return srcCT->isSubtypeOf(dstCT);

  return false;
}

bool Sema::checkAssignable(ast::Type *dst, ast::Type *srcTy, ast::Expr *src) {
  // A value into a result is its success (docs/language/20-errors.md,
  // "Conversions"): checked as into the success type, `None` and literals
  // included.  A result or a set value converts by isAssignable.
  if (auto *df = dst ? ast::dyn_cast<ast::FallibleType>(dst) : nullptr;
      df && srcTy && !ast::isa<ast::FallibleType>(srcTy) &&
      !ast::isa<ast::ErrorSetType>(srcTy) &&
      df->getSuccessType() != Ctx.getVoidTy()) {
    const bool ok = checkAssignable(df->getSuccessType(), srcTy, src);
    // The lowering makes the result's success of the value.
    if (ok && src)
      src->setResultCoercion(dst);
    return ok;
  }
  // A value into a slot of an `atomic` type (the prototype): the slot takes
  // a new cell holding it (an `atomic` place's handle is passed as it is).
  // A cell keeps the class it was made with: through a handle of a wider
  // one, an `edit` block could replace its contents with another class.
  if (auto *te = src ? ast::dyn_cast<ast::TernaryExpr>(src) : nullptr)
    for (ast::Expr *b : conditionalBranches(te))
      if (ast::Type *bt = b->getResolvedType();
          dst && bt && ast::isRefType(ast::stripOptional(bt)) &&
          ast::stripOptional(dst) != ast::stripOptional(bt) &&
          qualifierOf(b).Form == ast::QualForm::Mutex) {
        error(b->getLocation(),
              "a 'mutex' keeps the class it was made with: cannot store "
              "'" +
                  typeName(bt) + "' in '" + typeName(dst) + "'");
        return false;
      }
  if (dst && srcTy && src &&
      ast::stripOptional(dst) != ast::stripOptional(srcTy) &&
      ast::isRefType(ast::stripOptional(srcTy)) &&
      qualifierOf(src).Form == ast::QualForm::Mutex) {
    error(src->getLocation(),
          "a 'mutex' keeps the class it was made with: cannot store '" +
              typeName(srcTy) + "' in '" + typeName(dst) + "'");
    return false;
  }
  if (auto *at = cellSlot(dst); at && srcTy &&
                                !ast::isa<ast::AtomicType>(srcTy) &&
                                isAssignable(at->getInnerType(), srcTy)) {
    // Checked without its expression: no cell to make.
    if (!src)
      return true;
    src->setNewAtomicCell(at);
    return true;
  }
  // `None` (or a conditional of Nones) is the absent value of the optional
  // slot it flows into (#394): the slot's type is recorded on the literal,
  // for the lowering.  It is a value of no other type, `Obj` included.
  if (srcTy == Ctx.getNoneTy()) {
    if (!src || !dst || !ast::isa<ast::OptionalType>(dst))
      return false;
    giveNoneType(src, dst);
    return true;
  }
  // No slot type (one already reported) takes nothing.
  if (!dst)
    return false;
  // A literal whose elements take the destination's element types (`[1, 2]`
  // into `[int?]`, `(None, "a")` into `(int?, Str)`, nested literals): retype
  // the literal and mark each element that is wrapped.
  srcTy = adoptLiteralElements(dst, srcTy, src);
  // An array of values into an array of cells (`xs` into `[atomic int;
  // 3]`): a new cell holding each element, as one value into a cell.
  if (cellsFor(dst, srcTy)) {
    if (src)
      src->setNewAtomicCell(dst);
    return true;
  }
  if (!isAssignable(dst, srcTy)) {
    if (!lostSuperclassMismatch(dst, srcTy))
      return false;
    ++SuppressedFollowOns;
  }
  // A tuple's or an array's unique element converts into a `shared` one
  // (#368) only out of a fresh value (a literal, a result by value, `move
  // x`): a place's value, borrowed by a `view` or reached through a
  // conditional, would still own the object the `shared` copy names.
  if (src && !isFreshValue(src) && !sameElementForms(dst, srcTy))
    return false;
  // `int` -> `int?` (and `int` -> `float?`): the lowering makes the value
  // the optional's present value.  A fixed-size array into a slice is
  // passed as its address and length.
  if (src &&
      (ast::wrapsInOptional(dst, srcTy) || ast::dyn_cast<ast::SliceType>(dst)))
    src->setCoercedType(dst);
  // An `edit` element into a slot that holds a value: its place's value,
  // read out at this use.
  if (src)
    src->setEditsReadInto(editsReadInto(Ctx, dst, srcTy));
  // A result widened, an error into a set value, a set value into a larger
  // one: the lowering rebuilds the destination's carrier from the value.
  if (src)
    src->setResultCoercion(dst &&
                                   (ast::isa<ast::FallibleType>(dst) ||
                                    ast::isa<ast::ErrorSetType>(dst)) &&
                                   dst != srcTy
                               ? dst
                               : nullptr);
  // Into the optional of one (`(int ! A | B)?` of an error): the present value
  // is the converted one.
  if (auto *ot = dst ? ast::dyn_cast<ast::OptionalType>(dst) : nullptr;
      src && ot &&
      (ast::isa<ast::FallibleType>(ot->getInnerType()) ||
       ast::isa<ast::ErrorSetType>(ot->getInnerType())) &&
      srcTy != dst && srcTy != ot->getInnerType() &&
      !ast::isa<ast::OptionalType>(srcTy)) {
    src->setCoercedType(dst);
    src->setResultCoercion(ot->getInnerType());
  }
  return true;
}

bool Sema::sameShapeOfParts(const ast::Type *a, const ast::Type *b) {
  if (a == b)
    return true;
  if (!a || !b || a->getKind() != b->getKind() || ast::isa<ast::StructType>(a))
    return false;
  if (const auto *oa = ast::dyn_cast<ast::OptionalType>(a))
    return sameShapeOfParts(oa->getInnerType(),
                            ast::cast<ast::OptionalType>(b)->getInnerType());
  if (const auto *fa = ast::dyn_cast<ast::FixedArrayType>(a)) {
    const auto *fb = ast::cast<ast::FixedArrayType>(b);
    return fa->getLength() == fb->getLength() &&
           sameShapeOfParts(fa->getElementType(), fb->getElementType());
  }
  if (const auto *ta = ast::dyn_cast<ast::TupleType>(a)) {
    const auto *tb = ast::cast<ast::TupleType>(b);
    if (ta->getArity() != tb->getArity())
      return false;
    for (size_t i = 0; i < ta->getArity(); ++i)
      if (!sameShapeOfParts(ta->getElementType(i), tb->getElementType(i)))
        return false;
    return true;
  }
  return false;
}

bool Sema::sameElementForms(const ast::Type *dst, const ast::Type *src) {
  // Through an optional on either side (`T` flows into `T?`).
  if (const auto *d = ast::dyn_cast<ast::OptionalType>(dst))
    return sameElementForms(d->getInnerType(),
                            ast::stripOptional(const_cast<ast::Type *>(src)));
  if (const auto *o = ast::dyn_cast<ast::OptionalType>(src))
    return sameElementForms(dst, o->getInnerType());
  if (const auto *da = ast::dyn_cast<ast::FixedArrayType>(dst))
    if (const auto *sa = ast::dyn_cast<ast::FixedArrayType>(src))
      return da->getElemQual() == sa->getElemQual() &&
             sameElementForms(da->getElementType(), sa->getElementType());
  if (const auto *ds = ast::dyn_cast<ast::SliceType>(dst))
    if (const auto *sa = ast::dyn_cast<ast::FixedArrayType>(src))
      return ds->getElemQual() == sa->getElemQual() &&
             sameElementForms(ds->getElementType(), sa->getElementType());
  const auto *d = ast::dyn_cast<ast::TupleType>(dst);
  const auto *t = ast::dyn_cast<ast::TupleType>(src);
  if (!d || !t || ast::isa<ast::StructType>(d) ||
      d->getArity() != t->getArity())
    return true;
  for (size_t i = 0; i < d->getArity(); ++i)
    if (!(d->getElemQual(i) == t->getElemQual(i)) ||
        !sameElementForms(d->getElementType(i), t->getElementType(i)))
      return false;
  return true;
}

bool Sema::lostSuperclassMismatch(ast::Type *dst, ast::Type *srcTy) const {
  auto *dstCT = ast::dyn_cast<ast::ClassType>(ast::stripOptional(dst));
  auto *srcCT = ast::dyn_cast<ast::ClassType>(ast::stripOptional(srcTy));
  // Whether a class is a subclass of the destination never depends on the
  // destination's own superclass, and a final one (`Str`) has none.  An
  // optional into a plain class is no question of subclasses.
  if (!dstCT || !srcCT || dstCT->isFinal() ||
      (ast::isa<ast::OptionalType>(srcTy) && !ast::isa<ast::OptionalType>(dst)))
    return false;
  for (const ast::ClassType *c = srcCT; c; c = c->getSuperClass())
    if (SuperclassLost.count(c->getName()))
      return true;
  return false;
}

bool Sema::cellsFor(ast::Type *dst, ast::Type *srcTy) {
  auto *d = dst ? ast::dyn_cast<ast::FixedArrayType>(dst) : nullptr;
  auto *s = srcTy ? ast::dyn_cast<ast::FixedArrayType>(srcTy) : nullptr;
  for (; d && s; d = ast::dyn_cast<ast::FixedArrayType>(d->getElementType()),
                 s = ast::dyn_cast<ast::FixedArrayType>(s->getElementType())) {
    if (d->getLength() != s->getLength() || !s->getElemQual().isUnique())
      return false;
    auto *cell = ast::dyn_cast<ast::AtomicType>(d->getElementType());
    if (cell)
      return isAtomicContents(s->getElementType()) &&
             isAssignable(cell->getInnerType(), s->getElementType());
  }
  return false;
}

ast::Type *Sema::adoptLiteralElements(ast::Type *dst, ast::Type *srcTy,
                                      ast::Expr *src) {
  // Only an element that needs it is touched; the literal's other elements
  // keep their own types (the usual representation-preserving rules then
  // decide assignability).
  auto boxes = [&](ast::Type *d, ast::Type *s) {
    return ast::wrapsInOptional(d, s) && isAssignable(ast::stripOptional(d), s);
  };
  // One element flowing into slot type @p d: a nested literal is adopted
  // recursively, `None` takes an optional slot's type (as in
  // checkAssignable), and a primitive is wrapped for an optional primitive
  // slot.  Returns the element's (possibly new) type.
  auto adoptOperand = [&](ast::Type *d, ast::Expr *e) -> ast::Type * {
    ast::Type *t = e->getResolvedType();
    if (!t)
      return t;
    // A value, an error or a result converted into a result or a set
    // value slot (docs/language/20-errors.md, "Conversions"), `None` into
    // a `T? ! E` too.
    if ((ast::isa<ast::FallibleType>(d) || ast::isa<ast::ErrorSetType>(d)) &&
        t != d && (isAssignable(d, t) || t == Ctx.getNoneTy()) &&
        checkAssignable(d, t, e))
      return d;
    // A value or an error into the optional of one (`True` into `(bool !
    // E)?`): its present value, converted, as in checkAssignable.
    if (auto *od = ast::dyn_cast<ast::OptionalType>(d);
        od &&
        (ast::isa<ast::FallibleType>(od->getInnerType()) ||
         ast::isa<ast::ErrorSetType>(od->getInnerType())) &&
        t != d && t != Ctx.getNoneTy() && !ast::isa<ast::OptionalType>(t) &&
        isAssignable(d, t) && checkAssignable(d, t, e))
      return d;
    // A value into a cell element (`(1, 2)` into `(int, atomic int)`): a new
    // cell holding it, as into any `atomic` slot, which checkAssignable
    // marks the element for.
    if (auto *at = cellSlot(d); at && !ast::isa<ast::AtomicType>(t) &&
                                isAssignable(at->getInnerType(), t) &&
                                checkAssignable(d, t, e))
      return d;
    if (t == Ctx.getNoneTy()) {
      if (!ast::isa<ast::OptionalType>(d))
        return t;
      giveNoneType(e, d);
      return d;
    }
    if (ast::isa<ast::ArrayLiteralExpr>(e) ||
        ast::isa<ast::TupleLiteralExpr>(e) || ast::isa<ast::TernaryExpr>(e)) {
      ast::Type *adopted = adoptLiteralElements(d, t, e);
      // The adopted literal is the present value of an optional slot
      // (`(1, ("x", "y"))` into `(int, (Str, Str)?)`): wrapped as a call's
      // result would be.
      if (adopted && boxes(d, adopted)) {
        e->setCoercedType(d);
        return d;
      }
      return adopted;
    }
    if (!boxes(d, t))
      return t;
    e->setCoercedType(d);
    return d;
  };

  if (auto *lit = ast::dyn_cast<ast::TupleLiteralExpr>(src)) {
    auto *dstTT = ast::dyn_cast<ast::TupleType>(ast::stripOptional(dst));
    auto *litTT = ast::dyn_cast<ast::TupleType>(srcTy);
    // A tuple literal never flows into a struct (nominal typing).
    if (!dstTT || ast::isa<ast::StructType>(dstTT) || !litTT ||
        dstTT->getArity() != litTT->getArity() ||
        litTT->getArity() != lit->getNumElements())
      return srcTy;
    std::vector<ast::Type *> elems = litTT->getElementTypes();
    std::vector<ast::Qualifier> quals;
    quals.reserve(elems.size());
    for (size_t i = 0; i < elems.size(); ++i)
      quals.push_back(litTT->getElemQual(i));
    bool changed = false;
    for (size_t i = 0; i < elems.size(); ++i) {
      ast::Expr *e = lit->getElements()[i];
      // A unique reference into a cell or an `atomic` part (a conditional's
      // or an array literal's join): what it becomes there, as into a
      // slot's (checkQualifiedFlow reports one it cannot become).
      if (const ast::Qualifier dq = dstTT->getElemQual(i);
          quals[i].isUnique() && (dq.Form == ast::QualForm::Mutex ||
                                  dq.Form == ast::QualForm::Atomic)) {
        checkQualifiedFlow(dq, e, "an element of the tuple", e->getLocation(),
                           /*implicitMove=*/false, /*materialize=*/true,
                           /*stored=*/true);
        quals[i] = dq;
        changed = true;
      }
      ast::Type *t = adoptOperand(dstTT->getElementType(i), e);
      if (!t || t == elems[i])
        continue;
      elems[i] = t;
      changed = true;
    }
    if (!changed)
      return srcTy;
    auto *retyped = Ctx.getTupleType(std::move(elems), std::move(quals),
                                     litTT->getElemModes());
    lit->setResolvedType(retyped);
    return retyped;
  }
  // An array literal typed on its own takes the slot's element type when
  // each element converts into it: `[Sub()]` into a `[Base; 1]` (a
  // conditional's arm, #538), `[1, 2]` into an `[int?; 2]`.
  if (auto *lit = ast::dyn_cast<ast::ArrayLiteralExpr>(src)) {
    auto *dstFT = ast::dyn_cast<ast::FixedArrayType>(ast::stripOptional(dst));
    auto *litFT = ast::dyn_cast<ast::FixedArrayType>(srcTy);
    if (!dstFT || !litFT || dstFT->getLength() != litFT->getLength() ||
        dstFT->getElementType() == litFT->getElementType())
      return srcTy;
    ast::Type *d = dstFT->getElementType();
    for (ast::Expr *e : lit->getElements())
      if (ast::Type *t = adoptOperand(d, e); !t || !isAssignable(d, t))
        return srcTy;
    auto *retyped = Ctx.getFixedArrayType(
        d, litFT->getLength(), litFT->getElemQual(), litFT->getElemMode());
    lit->setResolvedType(retyped);
    return retyped;
  }
  // A conditional typed on its own (an outer conditional's arm typed first,
  // `if c then (if d then [Sub()] else [Sub()]) else [Base()]`) takes the
  // slot's type when each of its arms converts into it, as each would alone.
  if (auto *te = ast::dyn_cast<ast::TernaryExpr>(src)) {
    auto *parts = ast::stripOptional(dst);
    if (isAssignable(dst, srcTy) || !(ast::isa<ast::FixedArrayType>(parts) ||
                                      (ast::isa<ast::TupleType>(parts) &&
                                       !ast::isa<ast::StructType>(parts))))
      return srcTy;
    for (ast::Expr *arm : {te->getTrueExpr(), te->getFalseExpr()})
      if (!checkAssignable(
              dst, isNoneValue(arm) ? Ctx.getNoneTy() : arm->getResolvedType(),
              arm))
        return srcTy;
    te->setResolvedType(dst);
    return dst;
  }
  return srcTy;
}

bool Sema::diagnoseOptionalNarrowing(ast::SourceLocation loc, ast::Type *dst,
                                     ast::Type *srcTy) {
  // `None` where no optional is due (#394): it is no value of the slot's
  // type.
  if (srcTy == Ctx.getNoneTy() && dst != Ctx.getVoidTy()) {
    error(loc, "None is not a value of type '" + typeName(dst) +
                   "': it is the absent value of an optional" +
                   (makesOptional(dst)
                        ? " ('" + typeName(Ctx.getOptionalType(dst)) + "')"
                        : ""));
    return true;
  }
  auto *srcOT = ast::dyn_cast<ast::OptionalType>(srcTy);
  if (!srcOT || ast::isa<ast::OptionalType>(dst))
    return false;
  // An optional is not an object (#96): it does not become an `Obj`.
  if (dst == Ctx.getObjTy()) {
    bool unwrapHelps = isAssignable(dst, srcOT->getInnerType());
    error(loc, "cannot use optional '" + typeName(srcOT) +
                   "' as 'Obj': an optional is not an object" +
                   (unwrapHelps ? "; unwrap it with match" : ""));
    return true;
  }
  // Only report the unwrap hint when unwrapping would actually help, i.e. the
  // wrapped type itself fits the destination; otherwise it is an ordinary
  // type mismatch and the generic diagnostic is more accurate.
  if (!isAssignable(dst, srcOT->getInnerType()))
    return false;
  errorOptionalUnwrap(loc, srcOT);
  return true;
}

bool Sema::isNoneValue(const ast::Expr *e) {
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(e))
    return isNoneValue(te->getTrueExpr()) && isNoneValue(te->getFalseExpr());
  return ast::isa<ast::NoneLiteral>(e);
}

void Sema::errorNoneAlone(ast::SourceLocation loc, const std::string &what) {
  error(loc, "cannot " + what +
                 " None: it is the absent value of an optional, and no "
                 "value until a slot of an optional type takes it");
}

void Sema::giveNoneType(ast::Expr *e, ast::Type *optTy) {
  if (auto *te = ast::dyn_cast<ast::TernaryExpr>(e)) {
    giveNoneType(te->getTrueExpr(), optTy);
    giveNoneType(te->getFalseExpr(), optTy);
  }
  e->setResolvedType(optTy);
}

bool Sema::holdsUntypedNone(const ast::Type *ty) {
  if (!ty || ty == Ctx.getNoneTy())
    return ty != nullptr;
  // A struct's fields have the types it declares them with, and no other
  // type has parts a literal's None could be.
  const bool structural =
      ast::isa<ast::OptionalType>(ty) || ast::isa<ast::QualifiedType>(ty) ||
      ast::isa<ast::FixedArrayType>(ty) || ast::isa<ast::SliceType>(ty) ||
      ast::isa<ast::FunctionType>(ty) ||
      (ast::isa<ast::TupleType>(ty) && !ast::isa<ast::StructType>(ty));
  if (!structural || NoneFreeTypes.count(ty))
    return false;
  bool holds = false;
  if (const auto *ot = ast::dyn_cast<ast::OptionalType>(ty)) {
    holds = holdsUntypedNone(ot->getInnerType());
  } else if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(ty)) {
    holds = holdsUntypedNone(qt->getInnerType());
  } else if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty)) {
    holds = holdsUntypedNone(ft->getElementType());
  } else if (const auto *st = ast::dyn_cast<ast::SliceType>(ty)) {
    holds = holdsUntypedNone(st->getElementType());
  } else if (const auto *fn = ast::dyn_cast<ast::FunctionType>(ty)) {
    holds = holdsUntypedNone(fn->getReturnType());
    for (size_t i = 0; !holds && i < fn->getNumParams(); ++i)
      holds = holdsUntypedNone(fn->getParamType(i));
  } else {
    const auto *tt = ast::cast<ast::TupleType>(ty);
    for (size_t i = 0; !holds && i < tt->getArity(); ++i)
      holds = holdsUntypedNone(tt->getElementType(i));
  }
  // A canonical type is what it is for good.
  if (!holds)
    NoneFreeTypes.insert(ty);
  return holds;
}

bool Sema::checkNotUntypedNone(ast::Type *ty, const std::string &name,
                               ast::SourceLocation loc) {
  if (!holdsUntypedNone(ty))
    return true;
  if (ty == Ctx.getNoneTy())
    error(loc, "cannot infer the type of '" + name +
                   "' from None: write the optional it is, as in '" + name +
                   ": T? = None'");
  else
    error(loc, "cannot infer the type of '" + name + "' from '" + typeName(ty) +
                   "': a None takes the type of the optional it flows into, "
                   "so write the variable's type");
  return false;
}

bool Sema::makesOptional(const ast::Type *ty) const {
  return ty &&
         (ast::isRefType(ty) || ast::isFunctionValue(ty) ||
          ast::isa<ast::EnumType>(ty) || ast::isa<ast::TupleType>(ty) ||
          ast::isa<ast::FixedArrayType>(ty) || ast::isTaggedUnion(ty) ||
          (ast::isa<ast::BuiltinType>(ty) && ty != Ctx.getVoidTy())) &&
         !ast::isa<ast::OptionalType>(ty);
}

void Sema::reportUntypedNones() {
  // After another error a slot may not have been reached (an import's
  // failure another import reported counts none here, and poisons what
  // this module takes from it).
  if (hasErrors() || RepeatedImportFailures != 0)
    return;
  // The literals by address: one visited twice is reported once.
  std::unordered_set<const ast::NoneLiteral *> reported;
  for (const VisitedNone &none : NoneLiterals) {
    if (none.Literal->getResolvedType() != Ctx.getNoneTy() ||
        !reported.insert(none.Literal).second)
      continue;
    // In the file, and under the instantiations, it was visited in.
    std::vector<InstantiationFrame> savedStack = std::move(InstantiationStack);
    InstantiationStack = none.Frames;
    {
      OriginSource inOrigin(*this, none.Origin);
      error(none.Literal->getLocation(),
            "None has no type here: it is the absent value of an optional, "
            "and nothing says which (write the type where the value goes, "
            "as in 'x: T? = None')");
    }
    InstantiationStack = std::move(savedStack);
  }
}

void Sema::errorOptionalUnwrap(ast::SourceLocation loc,
                               ast::OptionalType *optTy) {
  error(loc, "cannot use optional '" + typeName(optTy) + "' as '" +
                 typeName(optTy->getInnerType()) +
                 "' without unwrapping (use match)");
}

void Sema::errorNoToString(ast::SourceLocation loc, ast::Type *ty,
                           const std::string &why) {
  error(loc, "no method '" + std::string(names::kMethodToString) +
                 "' on type '" + typeName(ty) +
                 "', which does not implement trait '" + names::kTraitShowable +
                 "'" + (why.empty() ? "" : ": " + why));
}

/// The alignment of a value of @p ty held in memory: a scalar's or a box's
/// is its size, an optional value's its payload's, an array's its element's,
/// a tuple's its most aligned element's.  An `edit` element is its place's
/// address (8 bytes).
static int64_t elementAlign(const ast::Type *ty) {
  if (const auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    int64_t align = 1;
    for (size_t i = 0; i < tt->getArity(); ++i)
      align = std::max(align, tt->getElemMode(i) == ast::ParamMode::Inout
                                  ? int64_t(8)
                                  : elementAlign(tt->getElementType(i)));
    return align;
  }
  if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty))
    return ft->getElemMode() == ast::ParamMode::Inout
               ? 8
               : elementAlign(ft->getElementType());
  if (ast::isValueOptional(ty) || ast::isMemOptional(ty))
    return elementAlign(ast::cast<ast::OptionalType>(ty)->getInnerType());
  if (const auto *bt = ast::dyn_cast<ast::BuiltinType>(ty))
    return bt->getTypeKind() == ast::BuiltinType::Bool ||
                   bt->getTypeKind() == ast::BuiltinType::Char
               ? 1
               : 8;
  return 8; // an enum value, or a box
}

int64_t Sema::fixedElementBytes(const ast::Type *ty) {
  // A tagged union, a result's or a set value's carrier too: its tag, then
  // its variants' fields in place.
  if (ast::isTaggedUnion(ty))
    return valueSize(ty);
  if (ast::isa<ast::EnumType>(ty))
    return 8;
  if (const auto *bt = ast::dyn_cast<ast::BuiltinType>(ty)) {
    switch (bt->getTypeKind()) {
    case ast::BuiltinType::Int:
    case ast::BuiltinType::Float:
    case ast::BuiltinType::I8:
    case ast::BuiltinType::I16:
    case ast::BuiltinType::I32:
    case ast::BuiltinType::U8:
    case ast::BuiltinType::U16:
    case ast::BuiltinType::U32:
    case ast::BuiltinType::U64:
    case ast::BuiltinType::F16:
    case ast::BuiltinType::F32:
      return 8; // every numeric type takes an 8-byte slot
    case ast::BuiltinType::Bool:
    case ast::BuiltinType::Char:
      return 1;
    case ast::BuiltinType::Void:
      return -1;
    }
  }
  // A reference is held as its box, a cell as its handle; a function value
  // as its code and its closure's box (an optional one the same: None has
  // no code).
  if (ast::isCountedRef(ty))
    return 8;
  if (ast::isFunctionValue(ty))
    return 16;
  // An optional tuple or struct: a presence flag, padded to the value's
  // alignment, then the value (Lowering's `(bool, T)`).
  if (ast::isMemOptional(ty)) {
    const ast::Type *inner = ast::cast<ast::OptionalType>(ty)->getInnerType();
    int64_t bytes = fixedElementBytes(inner);
    if (bytes < 0)
      return -1;
    int64_t align = elementAlign(inner);
    return ((align + bytes) + align - 1) / align * align;
  }
  // An optional value is a presence flag padded to its value's alignment,
  // then the value (`int?` takes 16 bytes, `bool?` 2).
  if (ast::isValueOptional(ty))
    return 2 *
           fixedElementBytes(ast::cast<ast::OptionalType>(ty)->getInnerType());
  if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty)) {
    // Its elements, counted across its rows (an `edit` element is its
    // place's address, 8 bytes, whatever the place holds).
    const auto edits = [](const ast::FixedArrayType *f) {
      return f->getElemMode() == ast::ParamMode::Inout;
    };
    int64_t count = 1;
    for (const auto *f = ft; f;
         f = edits(f)
                 ? nullptr
                 : ast::dyn_cast<ast::FixedArrayType>(f->getElementType())) {
      if (f->getLength() > kMaxFixedArrayElements / count)
        return -1;
      count *= f->getLength();
    }
    int64_t elem = edits(ft) ? 8 : fixedElementBytes(ft->getElementType());
    return elem < 0 ? -1 : elem * ft->getLength();
  }
  // A tuple: its elements at their alignments, like a C struct's fields.
  if (const auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    auto alignUp = [](int64_t n, int64_t a) { return (n + a - 1) / a * a; };
    int64_t size = 0;
    for (size_t i = 0; i < tt->getArity(); ++i) {
      const ast::Type *e = tt->getElementType(i);
      const bool edit = tt->getElemMode(i) == ast::ParamMode::Inout;
      int64_t bytes = edit ? 8 : fixedElementBytes(e);
      if (bytes < 0)
        return -1;
      size = alignUp(size, edit ? 8 : elementAlign(e)) + bytes;
    }
    return alignUp(size, elementAlign(tt));
  }
  return -1;
}

std::string Sema::sliceArgNote(const ast::Type *param, const ast::Type *arg) {
  if (!ast::dyn_cast<ast::SliceType>(param))
    return "";
  if (ast::dyn_cast<ast::FixedArrayType>(arg))
    return " (a slice takes a fixed-size array of exactly its element type)";
  return "";
}

bool Sema::hasInferredLength(const ast::Type *ty) {
  for (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty); ft;
       ft = ast::dyn_cast<ast::FixedArrayType>(ft->getElementType()))
    if (ft->isInferred())
      return true;
  return false;
}

ast::Type *Sema::fillLengths(ast::Type *ty, ast::Type *from) {
  auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty);
  if (!ft || !hasInferredLength(ft))
    return ty;
  auto *fromFT = ast::dyn_cast<ast::FixedArrayType>(from);
  if (!fromFT)
    return nullptr;
  ast::Type *elem = fillLengths(ft->getElementType(), fromFT->getElementType());
  if (!elem)
    return nullptr;
  return Ctx.getFixedArrayType(
      elem, ft->isInferred() ? fromFT->getLength() : ft->getLength(),
      ft->getElemQual(), ft->getElemMode());
}

void Sema::errorNoLengths(ast::SourceLocation loc, ast::Type *ty,
                          ast::Type *from) {
  error(loc, "'" + typeName(ty) +
                 "' takes its lengths from a fixed-size array of its shape, "
                 "not from '" +
                 typeName(from) + "'");
}

bool Sema::errorSliceHere(ast::SourceLocation loc, ast::Type *ty,
                          const std::string &where) {
  error(loc, where + ": a slice ('" + typeName(ty) +
                 "') can only be indexed, measured with 'len()' or passed "
                 "to a 'view' or 'edit' array parameter");
  return false;
}

bool Sema::checkTypeArgs(const std::string &name,
                         const std::vector<ast::Type *> &args,
                         ast::SourceLocation loc) {
  for (size_t i = 0; i < args.size(); ++i)
    if (!checkTypeArg(name, i, args[i], loc))
      return false;
  return true;
}

bool Sema::checkTypeArg(const std::string &name, size_t i, ast::Type *arg,
                        ast::SourceLocation loc) {
  const std::string what =
      "type argument " + std::to_string(i + 1) + " of '" + name + "'";
  if (ast::isa<ast::SliceType>(arg))
    return errorSliceHere(loc, arg, what);
  if (arg == Ctx.getVoidTy()) {
    error(loc, what + " cannot be 'void': it has no value (it is a "
                      "function's result type only)");
    return false;
  }
  if (ast::isa<ast::TaskType>(arg)) {
    error(loc, what + " cannot be a future: a future is held by a variable, "
                      "a parameter or a result");
    return false;
  }
  // A type parameter stands for a type a value of owns: one with borrowed
  // elements is held only by a parameter or a local.
  if (ast::holdsBorrow(arg)) {
    error(loc, what + " cannot be '" + typeName(arg) +
                   "': its borrowed elements are held only by a parameter "
                   "or a local");
    return false;
  }
  return true;
}

bool Sema::isEditElement(const ast::TupleIndexExpr *ti) {
  const ast::Type *ty = ti ? ti->getTuple()->getResolvedType() : nullptr;
  const auto *tt = ty ? ast::dyn_cast<ast::TupleType>(ty) : nullptr;
  return tt && ti->getIndex() < tt->getArity() &&
         tt->getElemMode(ti->getIndex()) == ast::ParamMode::Inout;
}

const ast::Expr *Sema::editElementHolder(const ast::Expr *place) {
  if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(place))
    return isEditElement(ti) ? ti->getTuple() : nullptr;
  const auto *se = ast::dyn_cast<ast::SubscriptExpr>(place);
  const ast::Type *arrTy = se ? se->getArray()->getResolvedType() : nullptr;
  if (const auto *ft =
          arrTy ? ast::dyn_cast<ast::FixedArrayType>(arrTy) : nullptr)
    return ft->getElemMode() == ast::ParamMode::Inout ? se->getArray()
                                                      : nullptr;
  if (const auto *st = arrTy ? ast::dyn_cast<ast::SliceType>(arrTy) : nullptr)
    return st->getElemMode() == ast::ParamMode::Inout ? se->getArray()
                                                      : nullptr;
  return nullptr;
}

const ast::TupleIndexExpr *Sema::tupleElementHolding(const ast::Expr *e) {
  for (;;) {
    if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e))
      return isEditElement(ti) ? nullptr : ti;
    const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e);
    if (!ma || !ast::isa<ast::StructType>(ma->getReceiver()->getResolvedType()))
      return nullptr;
    e = ma->getReceiver();
  }
}

std::string Sema::letValueRoot(const ast::Expr *e) {
  for (;;) {
    if (const auto *id = ast::dyn_cast<ast::Identifier>(e)) {
      if (varKind(id->getName()) != VarKind::Let)
        return "";
      // An arm binding part of a `let` is a `let` of its own; the name to
      // blame is the one the `let` was written on.
      const std::string subject = letSubject(id->getName());
      return subject.empty() ? id->getName() : subject;
    }
    // An element of a fixed-size array, a field of a struct or an element
    // of a tuple is part of the value that holds it.
    if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
      const ast::Type *base = se->getArray()->getResolvedType();
      if (!base || !ast::isa<ast::FixedArrayType>(base))
        return "";
      e = se->getArray();
    } else if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
      const ast::Type *base = ma->getReceiver()->getResolvedType();
      if (!base || !ast::isa<ast::StructType>(base))
        return "";
      e = ma->getReceiver();
    } else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
      e = ti->getTuple();
    } else {
      return "";
    }
  }
}

Sema::TypeContext::TypeContext(const TypeContext *parent,
                               std::initializer_list<std::string_view> pieces)
    : Parent(parent), NumPieces(pieces.size()),
      NoTypeParam(parent && parent->NoTypeParam),
      Fn(parent ? parent->Fn : nullptr) {
  assert(NumPieces <= kMaxPieces && "a TypeContext holds kMaxPieces pieces");
  std::copy(pieces.begin(), pieces.end(), Pieces.begin());
}

std::string Sema::TypeContext::str() const {
  std::string s = Parent ? Parent->str() : Text;
  for (size_t i = 0; i < NumPieces; ++i)
    s += Pieces[i];
  return s;
}

ast::Type *Sema::resolveType(ast::Type *ty, ast::SourceLocation loc,
                             const TypeContext &context) {
  // Each kind of annotation in a function of its own, so that a type
  // nested to the limit (docs/grammar.md section 9) recurses through small
  // frames.
  const TypeFlags flags{std::exchange(InferredLengthAllowed, false),
                        std::exchange(SliceAllowed, false),
                        std::exchange(FutureAllowed, false),
                        std::exchange(FutureMode, ast::ParamMode::Value),
                        std::exchange(BorrowsAllowed, false)};
  // Where this annotation's qualifier goes: a whole place's to its
  // declaration (resolveSlot), a part's to the composite holding it
  // (resolvePart).  Cleared first, so a qualifier no declaration took (an
  // error's, a cast's) is gone by the next annotation.
  typeSlot() = {};
  // Made here before, and checked then (ResolvedTypes).
  if (ResolvedTypes.count(ty))
    return ty;
  // A qualified type: the inner type, its qualifier left in the slot.
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ty))
    return resolveQualifiedAnnotation(qt, loc, context, flags);
  if (auto *bt = ast::dyn_cast<ast::BuiltinType>(ty))
    return Ctx.getBuiltinType(bt->getTypeKind());
  // `atomic T`: T is a number, a `bool`, a `char` or an enum without
  // fields; an array of such cells is `[atomic T; n]`.
  if (auto *at = ast::dyn_cast<ast::AtomicType>(ty))
    return resolveAtomicAnnotation(at, loc, context, flags);
  if (auto *tt = ast::dyn_cast<ast::TaskType>(ty))
    return resolveTaskAnnotation(tt, loc, context, flags);
  // A result or a set value (docs/language/20-errors.md).
  if (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::ErrorSetType>(ty))
    return resolveResultAnnotation(ty, loc, context);
  // A parameter's slice, resolved already.
  if (ast::isa<ast::SliceType>(ty))
    return ty;

  if (auto *et = ast::dyn_cast<ast::EnumType>(ty))
    return Ctx.lookupEnumType(et->getName());

  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty))
    return resolveClassNameAnnotation(ct, loc, context, flags);

  // `[T]` is a slice, the type of a `view` or `edit` parameter only.
  if (auto *at = ast::dyn_cast<ast::ArrayType>(ty))
    return resolveSliceAnnotation(at, loc, context, flags);

  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty))
    return resolveFixedArrayAnnotation(ft, loc, context, flags);

  if (auto *gt = ast::dyn_cast<ast::GenericType>(ty))
    return resolveGenericAnnotation(gt, loc, context, flags);

  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return resolveOptionalAnnotation(ot, loc, context);

  // A struct type is canonical already (a resolved annotation, or a type
  // argument put into a template); before the tuple case, which it is too.
  if (ast::isa<ast::StructType>(ty))
    return ty;

  if (auto *fnt = ast::dyn_cast<ast::FunctionType>(ty))
    return resolveFunctionAnnotation(fnt, loc, context);

  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty))
    return resolveTupleAnnotation(tt, loc, context, flags);

  error(loc, context.str() + " has unknown type");
  return nullptr;
}

ast::Type *Sema::checkedType(ast::Type *canonical) {
  // The canonical tuple, optional or function type made of what an
  // annotation resolved, remembered as checked.
  ResolvedTypes.insert(canonical);
  return canonical;
}

// A qualified type: the inner type, its qualifier left in the slot.
ast::Type *Sema::resolveQualifiedAnnotation(ast::QualifiedType *qt,
                                            ast::SourceLocation loc,
                                            const TypeContext &context,
                                            const TypeFlags &flags) {
  ast::Qualifier &slot = typeSlot();
  const ast::Qualifier written = qt->getQualifier();
  if (!qt->getInnerType()) {
    error(loc, std::string("'") + written.spelling() +
                   "' needs a type here ('" + written.spelling() +
                   " T'); only a variable declaration infers it");
    return nullptr;
  }
  InferredLengthAllowed = flags.Inferred;
  SliceAllowed = flags.Slice;
  FutureAllowed = flags.Future;
  FutureMode = flags.FutureMode;
  BorrowsAllowed = flags.Borrows;
  ast::Type *inner = resolveType(qt->getInnerType(), loc, context);
  if (!inner)
    return nullptr;
  // An array is a value, and its qualifier is in its brackets: the
  // elements' (`[shared view Node; 4]`, `[atomic int; 4]`).
  if (std::string why = arrayQualifierRefusal(written, inner); !why.empty()) {
    error(loc, why);
    return nullptr;
  }
  // `atomic int`, `atomic bool`: over a number, `atomic` is a cell, which
  // no qualifier slot holds.  Over a reference it is the object form: every
  // thread holds it, its count is atomic, and nothing is written through it
  // but its own `atomic` fields.
  if (written.Form == ast::QualForm::Atomic && !ast::isRefType(inner) &&
      isAtomicContents(inner) && typeSlot().isUnique())
    return Ctx.getAtomicType(inner);
  // `atomic int?`: the optional of a cell.  The `?` is written outside the
  // qualifier either way -- `atomic C?` is the optional of an `atomic`
  // reference -- so over a value it names the optional of the cell.
  if (written.Form == ast::QualForm::Atomic && typeSlot().isUnique())
    if (auto *ot = ast::dyn_cast<ast::OptionalType>(inner);
        ot && !ast::isRefType(ot->getInnerType()) &&
        isAtomicContents(ot->getInnerType()))
      return Ctx.getOptionalType(Ctx.getAtomicType(ot->getInnerType()));
  // What the inner annotation held: a template's type argument (`T` with
  // T = `shared Node`, `T?` with T = `shared view Node`).  A qualifier
  // written on T joins it (#368).
  const ast::Qualifier held = std::exchange(slot, ast::Qualifier{});
  // Marked as a type argument's when the argument gave the form: `T` with
  // T = `shared view Node` is, `shared view T` with T = `Node` is the
  // template's own.
  bool substituted = qt->isCanonical() || held.FromArgument;
  ast::Qualifier q = written;
  if (!joinQualifiers(written, held, q)) {
    // `weak view T` with T = `shared view Node`: the declaration's form.
    if (ResolvingWeakDecl) {
      error(loc, std::string("a '") + (written.Mutable ? "weak" : "weak view") +
                     "' reference names a '" + written.spelling() +
                     "' object, and the type argument is '" +
                     qualifiedName(held, inner) + "'" +
                     (held == ast::Qualifier{ast::QualForm::Shared, true}
                          ? ": write 'weak'"
                          : ""));
      return nullptr;
    }
    error(loc, std::string("'") + written.spelling() +
                   "' cannot qualify the type argument '" +
                   qualifiedName(held, inner) +
                   "': a type takes one qualifier, and '" + written.spelling() +
                   "' and '" + held.spelling() + "' are two");
    return nullptr;
  }
  if (!qt->isCanonical() && !(q == held))
    substituted = false; // the written qualifier gave the form
  if (!checkQualifierApplies(q, inner, loc))
    return nullptr;
  if (inTypePart() && !checkPartQualifier(q, PartFrames.back().Kind, loc))
    return nullptr;
  q.FromArgument = substituted;
  slot = q;
  return inner;
}

// `future T`: the handle of a task, which owns the T it gives its `await`.
ast::Type *Sema::resolveTaskAnnotation(ast::TaskType *tt,
                                       ast::SourceLocation loc,
                                       const TypeContext &context,
                                       const TypeFlags &flags) {
  // The type of a call of an `async fn` (taskOf), an interface's or a
  // checked one's: canonical, its value checked where it was made.
  if (!tt->getLocation().isValid())
    return tt;
  if (!flags.Future) {
    error(loc, context.str() +
                   " cannot be a future: a future is held by a variable, a "
                   "parameter or a result");
    return nullptr;
  }
  if (flags.FutureMode != ast::ParamMode::Value) {
    error(loc, "a future has one owner: " + context.str() +
                   " takes it by value ('future T'), not '" +
                   ast::paramModeName(flags.FutureMode) + "'");
    return nullptr;
  }
  if (!tt->getInnerType()) {
    error(loc, "'future' needs a type here ('future T'); only a variable "
               "declaration infers it");
    return nullptr;
  }
  if (auto *nested = ast::dyn_cast<ast::TaskType>(tt->getInnerType())) {
    error(loc, "a future cannot hold a future: '" + typeName(nested) +
                   "' is awaited in the task, and its value returned");
    return nullptr;
  }
  ast::Type *inner = resolveType(tt->getInnerType(), loc, context);
  if (!inner)
    return nullptr;
  // What it owns is unique: a form that other places share is made once the
  // value is awaited, as a unique value converts into it.
  const ast::Qualifier q = std::exchange(typeSlot(), ast::Qualifier{});
  if (std::string why = futureValueRefusal(q, inner); !why.empty()) {
    error(loc, why);
    return nullptr;
  }
  return Ctx.getTaskType(inner);
}

std::string Sema::futureValueRefusal(ast::Qualifier q, ast::Type *inner) {
  if (q.isUnique() && !ast::isa<ast::AtomicType>(inner))
    return {};
  ast::Type *value = inner;
  std::string form(q.spelling());
  if (auto *at = ast::dyn_cast<ast::AtomicType>(inner)) {
    value = at->getInnerType();
    form = "atomic";
  }
  const std::string held = ast::isa<ast::AtomicType>(inner)
                               ? typeName(inner)
                               : qualifiedName(q, inner);
  return "a future owns its value, and " + detail::article(held) + " " +
         (q.Form == ast::QualForm::Shared ? "has other owners"
                                          : "is a handle every thread holds") +
         ": write 'future " + typeName(value) + "', and make it '" + form +
         "' once it is awaited";
}

bool Sema::isAtomicContents(ast::Type *ty) {
  // An enum whose variants hold nothing is its tag, a number the cell holds
  // as it holds an `int`.
  if (const auto *et = ast::dyn_cast<ast::EnumType>(ty))
    return !et->hasPayloads();
  const auto *bt = ast::dyn_cast<ast::BuiltinType>(ty);
  return bt && bt->getTypeKind() != ast::BuiltinType::Void;
}

std::string Sema::arrayQualifierRefusal(ast::Qualifier q, ast::Type *inner) {
  if (q.isUnique() || !inner ||
      !(ast::isa<ast::FixedArrayType>(inner) ||
        ast::isa<ast::SliceType>(inner)))
    return {};
  // The elements, under every length: what the brackets would hold.
  ast::Type *elem = inner;
  std::vector<std::string> lengths;
  for (;;) {
    if (auto *f = ast::dyn_cast<ast::FixedArrayType>(elem)) {
      if (!f->getElemQual().isUnique())
        return {}; // its elements have a form of their own: the slot's error
      lengths.push_back(f->isInferred() ? "_" : std::to_string(f->getLength()));
      elem = f->getElementType();
    } else if (auto *s = ast::dyn_cast<ast::SliceType>(elem)) {
      if (!s->getElemQual().isUnique())
        return {};
      lengths.emplace_back();
      elem = s->getElementType();
    } else {
      break;
    }
  }
  auto bracketed = [&](std::string each) {
    for (auto it = lengths.rbegin(); it != lengths.rend(); ++it) {
      std::string wrapped = "[";
      wrapped += each;
      if (!it->empty()) {
        wrapped += "; ";
        wrapped += *it;
      }
      wrapped += "]";
      each = std::move(wrapped);
    }
    return each;
  };
  const std::string each =
      bracketed(std::string(q.spelling()) + " " + typeName(elem));
  const std::string name = typeName(inner);
  const std::string box = "mem::Box<" + name + ">";
  const std::string spelled(q.spelling());
  // Whether the element takes the form: as a whole declaration would (a
  // number's cell is `atomic`'s other meaning).  A cell is shared by what
  // holds it, so an array of cells is offered only the box.
  const bool elementTakes =
      !ast::isa<ast::AtomicType>(elem) &&
      ((q.Form == ast::QualForm::Atomic && isAtomicContents(elem)) ||
       qualifierRefusal(q, elem).empty());
  // A slice borrows an array, which no box holds: only its elements take
  // the form.
  const bool slice = ast::isa<ast::SliceType>(inner);
  const std::string what = slice ? "a slice" : "an array";
  std::string why = "'" + spelled + "' cannot qualify " +
                    (slice ? "a slice, which borrows an array"
                           : "an array, which is a value") +
                    " ('" + name + "')";
  std::string offer; // the elements' form
  if (elementTakes)
    offer = "'" + each + "' for " + what + " of " +
            (q.Form == ast::QualForm::Atomic && !ast::isRefType(elem)
                 ? std::string("cells")
                 : "'" + spelled + "' elements");
  else if (q.Form == ast::QualForm::Mutex && isAtomicContents(elem))
    // Numbers are shared as cells, as one is (qualifierRefusal).
    offer = "'" + bracketed("atomic " + typeName(elem)) + "' for " + what +
            " of cells";
  if (slice)
    return offer.empty() ? why : why + ": write " + offer;
  why += ": write ";
  if (!offer.empty())
    why += offer + ", or ";
  why +=
      "'" +
      std::string(q.Form == ast::QualForm::Mutex ? "mutex " : spelled + " ") +
      box + "' to " +
      (q.Form == ast::QualForm::Atomic  ? "share it frozen"
       : q.Form == ast::QualForm::Mutex ? "lock it"
                                        : "share it");
  return why;
}

// `atomic T`: T is a number, a `bool`, a `char` or an enum without fields.
// (A written `atomic T` is a QualifiedType, which resolves to this where T
// is a value; an AtomicType annotation comes from a module's interface, a
// template's copy or the AST format.)
ast::Type *Sema::resolveAtomicAnnotation(ast::AtomicType *at,
                                         ast::SourceLocation loc,
                                         const TypeContext &context,
                                         const TypeFlags & /*flags*/) {
  ast::Type *inner = resolveType(at->getInnerType(), loc, context);
  if (!inner)
    return nullptr;
  if (!isAtomicContents(inner)) {
    error(loc, notAtomicContentsError(typeName(inner), ast::isRefType(inner)));
    return nullptr;
  }
  return Ctx.getAtomicType(inner);
}

std::string Sema::notAtomicContentsError(const std::string &type, bool object) {
  std::string msg = "'atomic' holds a number, a 'bool', a 'char' or an enum "
                    "whose variants have no fields, not '";
  msg += type;
  msg += "'";
  if (object) {
    // An object crosses threads counted atomically or behind a lock.
    msg += ": an object crosses threads as 'atomic ";
    msg += type;
    msg += "' (read, its 'atomic' fields its cells) or 'mutex ";
    msg += type;
    msg += "'";
  }
  return msg;
}

ast::Type *Sema::selfTypeHere() const {
  if (SelfType || SelfFixed)
    return SelfType;
  if (!CurrentClassCtx)
    return nullptr;
  return CurrentClassCtx->ClassType
             ? static_cast<ast::Type *>(CurrentClassCtx->ClassType)
             : CurrentClassCtx->value();
}

ast::Type *Sema::staticFnOwner(const ast::FuncDecl *fn) const {
  // The last `::` outside type arguments: `P::make`, `$m::P::make`,
  // `P::mk<$m::T>`, `Box<(int) -> int>::of`.
  const std::string &name = fn->getName();
  size_t sep = std::string::npos;
  int depth = 0;
  for (size_t i = 0; i + 1 < name.size(); ++i) {
    if (name[i] == '<') {
      ++depth;
    } else if (name[i] == '>' && (i == 0 || name[i - 1] != '-')) {
      --depth;
    } else if (depth == 0 && name[i] == ':' && name[i + 1] == ':') {
      sep = i;
      ++i;
    }
  }
  if (sep == std::string::npos)
    return nullptr;
  const std::string owner = name.substr(0, sep);
  if (auto *ct = Ctx.lookupClassType(owner))
    return ct;
  if (auto *st = Ctx.lookupStructType(owner))
    return st;
  return Ctx.lookupEnumType(owner);
}

const std::string *Sema::spellSelf(const std::string &name) {
  const std::string_view self(names::kSelfType);
  const bool bare = name == self;
  if (!bare &&
      !(name.size() > self.size() + 2 &&
        std::string_view(name).substr(0, self.size()) == self &&
        std::string_view(name).substr(self.size(), 2) == names::kQualSep))
    return nullptr;
  ast::Type *ty = selfTypeHere();
  if (!ty || !(ast::isa<ast::ClassType>(ty) || ast::isa<ast::StructType>(ty) ||
               ast::isa<ast::EnumType>(ty)))
    return nullptr;
  return &Ctx.intern(ast::typeName(ty) + name.substr(self.size()));
}

ast::Type *Sema::resolveClassNameAnnotation(ast::ClassType *ct,
                                            ast::SourceLocation loc,
                                            const TypeContext &context,
                                            const TypeFlags & /*flags*/) {
  // `Self` in a method or a `static fn` is its class, struct or enum (in a
  // trait, the implementing type).
  if (ct->getName() == names::kSelfType)
    if (ast::Type *self = selfTypeHere())
      return self;
  if (isImportClashUse(ct->getName()))
    return nullptr;
  const std::string &name = ct->getName();
  auto unknown = [&]() -> ast::Type * {
    if (!reportPrivateImport(name, loc) && !isFailedImportUse(name))
      error(loc, context.str() + " has unknown class type '" + name + "'");
    return nullptr;
  };
  // In another module's template, a name of this file's is none.  (A type
  // argument there is the type itself, which no stub the body writes is.)
  if (hiddenFromTemplate(name) && Ctx.lookupClassType(name) != ct)
    return unknown();
  // The parser emits a ClassType stub for any unknown type name; it may in
  // fact be an enum or a struct, which are resolved here before falling
  // back to classes.
  if (auto *enumTy = Ctx.lookupEnumType(name))
    return enumTy;
  if (auto *structTy = Ctx.lookupStructType(name))
    return structTy;
  if (auto *canonical = Ctx.lookupClassType(name))
    return canonical;
  if (ClassTemplates.count(name) || StructTemplates.count(name) ||
      EnumTemplates.count(name)) {
    // (The advice as code writes the name, which another module's template
    // spells under a hidden qualifier: adviceName.)
    error(loc, context.str() + " names generic " +
                   (ClassTemplates.count(name)    ? "class '"
                    : StructTemplates.count(name) ? "struct '"
                                                  : "enum '") +
                   name + "' without type arguments (write '" +
                   adviceName(name) + "<...>')");
    return nullptr;
  }
  if (Traits.count(name)) {
    error(loc, context.str() + " names trait '" + name +
                   "', which is not a type" + traitTypeAdvice(name, context));
    return nullptr;
  }
  return unknown();
}

std::string Sema::traitTypeAdvice(const std::string &trait,
                                  const TypeContext &context) const {
  if (context.noTypeParam())
    return "";
  const ast::FuncDecl *decl = context.function();
  const ast::ImplDecl *block = decl ? blockOfFunction(decl, decl) : nullptr;
  // A method of a class body has no type parameters of its own, nor has a
  // method of an `impl ... for` block: a trait's requirements have none.
  // Nor has an `__init__`, which takes its type's, or a `__deinit__`, which
  // takes nothing.
  if (decl && (ClassBodyMethods.count(decl) || (block && block->getTrait()) ||
               decl->getName() == names::kMethodInit ||
               decl->getName() == names::kMethodDeinit))
    return "";
  // One by a name that the block, the function and the template being
  // instantiated do not have, and no type or trait of the module has.
  const auto among = [](const std::vector<const std::string *> *params,
                        const std::string &name) {
    return params &&
           std::any_of(params->begin(), params->end(),
                       [&](const std::string *p) { return *p == name; });
  };
  const ast::Decl *tmpl = InstantiatingTemplates.empty()
                              ? nullptr
                              : InstantiatingTemplates.back().Template;
  auto taken = [&](const std::string &name) {
    return among(block ? &block->getTypeParams() : nullptr, name) ||
           among(decl ? &decl->getTypeParams() : nullptr, name) ||
           among(tmpl ? detail::typeParamsOf(tmpl) : nullptr, name) ||
           Traits.count(name) || Ctx.lookupType(name) ||
           LocalClassNames.count(name) || ClassTemplates.count(name) ||
           StructTemplates.count(name) || EnumTemplates.count(name);
  };
  std::string param = "T";
  for (size_t n = 1; taken(param); ++n)
    param = n < 4 ? std::string(1, "TUVW"[n]) : "T" + std::to_string(n - 3);
  return " (use a type parameter bounded by it: '<" + param + " is " +
         adviceName(trait) + ">')";
}

const ast::ImplDecl *Sema::blockOfFunction(const ast::FuncDecl *fn,
                                           const ast::FuncDecl *&decl) const {
  decl = fn;
  // An instance's copy of a block's method or `static fn`.
  if (auto it = ImplMethodBlocks.find(fn); it != ImplMethodBlocks.end())
    return it->second;
  auto original = [&](const ast::ImplDecl *im) {
    auto of = ImplCopyOf.find(im);
    return of == ImplCopyOf.end() ? im : of->second;
  };
  // An instance of a generic member, which has its template's own type
  // parameters.
  if (auto it = MemberInstanceOf.find(fn); it != MemberInstanceOf.end()) {
    decl = it->second.Fn;
    return original(it->second.Impl);
  }
  // One of a block as written: of a type that is not generic (or of an
  // instance's copy), or of a template.
  auto holds = [&](const ast::ImplDecl *im) {
    return std::find(im->getMethods().begin(), im->getMethods().end(), fn) !=
           im->getMethods().end();
  };
  for (const auto &[owner, blocks] : ImplsByClass)
    for (const ast::ImplDecl *im : blocks)
      if (holds(im))
        return original(im);
  for (const auto &[tmpl, blocks] : TemplateImpls)
    for (const ast::ImplDecl *im : blocks)
      if (holds(im))
        return im;
  return nullptr;
}

const ast::FuncDecl *Sema::enclosingFunction() const {
  // A lambda's code is the function's it is written in, through the
  // lambdas around it (whose bodies have no function of their own).
  const ast::FuncDecl *fn = CurrentResult.Fn;
  for (auto it = LambdaStack.rbegin(); !fn && it != LambdaStack.rend(); ++it)
    fn = it->OuterFn;
  return fn;
}

// `[T]` is a slice, the type of a `view` or `edit` parameter only.
ast::Type *Sema::resolveSliceAnnotation(ast::ArrayType *at,
                                        ast::SourceLocation loc,
                                        const TypeContext &context,
                                        const TypeFlags &flags) {
  if (!flags.Slice) {
    error(loc, context.str() + " has type '" + typeName(at) +
                   "': a slice can only be a 'view' or 'edit' parameter, "
                   "and an array has a length ('[" +
                   typeName(at->getElementType()) + "; 3]')");
    return nullptr;
  }
  const TypeContext element(context, {" element"});
  ast::Qualifier elemQual;
  BorrowsAllowed = flags.Borrows; // nested: `view [[view Str; 2]]`
  auto *elemTy = resolvePart(at->getElementType(), loc, element,
                             PartKind::ArrayElement, elemQual);
  if (!elemTy)
    return nullptr;
  if (elemTy == Ctx.getVoidTy()) { // it has no value (resolveValueType)
    error(loc, context.str() + " has type '[void]': an array element "
                               "cannot have type 'void'");
    return nullptr;
  }
  ast::SliceType *slice = Ctx.getSliceType(elemTy, elemQual, at->getElemMode());
  if (!checkElementMode(at->getElemMode(), elemTy, at->getElementType(),
                        elemQual, flags, element.str(), slice, context, loc))
    return nullptr;
  if (fixedElementBytes(elemTy) < 0) {
    error(loc, context.str() + " has type '" + typeName(slice) +
                   "': a slice of '" + typeName(elemTy) +
                   "' is not supported yet");
    return nullptr;
  }
  return slice;
}

ast::Type *Sema::resolveFixedArrayAnnotation(ast::FixedArrayType *ft,
                                             ast::SourceLocation loc,
                                             const TypeContext &context,
                                             const TypeFlags &flags) {
  // An array of arrays is one type, checked as a whole; the innermost
  // array holds its elements' qualifier (a resolved one's is kept).  A
  // level whose elements are borrowed (`[view [Str; 2]; 3]`) is the
  // innermost: what it borrows is resolved as a part of its own.
  std::vector<int64_t> lengths;
  std::vector<ast::ParamMode> modes;
  ast::Type *elem = ft;
  ast::Qualifier held;
  while (auto *f = ast::dyn_cast<ast::FixedArrayType>(elem)) {
    lengths.push_back(f->getLength());
    modes.push_back(f->getElemMode());
    held = f->getElemQual();
    elem = f->getElementType();
    if (f->getElemMode() != ast::ParamMode::Value)
      break;
  }
  const ast::Type *writtenElem = elem;
  elem = Ctx.getQualifiedType(held, elem);
  const TypeContext element(context, {" element"});
  ast::Qualifier elemQual;
  BorrowsAllowed = flags.Borrows; // nested: `[(view Str, int); 2]`
  auto *base =
      resolvePart(elem, loc, element, PartKind::ArrayElement, elemQual);
  if (!base)
    return nullptr;
  ast::Type *fixed = base;
  for (size_t k = lengths.size(); k-- > 0;)
    fixed = Ctx.getFixedArrayType(
        fixed, lengths[k],
        k + 1 == lengths.size() ? elemQual : ast::Qualifier{}, modes[k]);
  if (!checkElementMode(modes.back(), base, writtenElem, elemQual, flags,
                        element.str(), fixed, context, loc))
    return nullptr;
  if (base == Ctx.getVoidTy()) { // it has no value (resolveValueType)
    error(loc, context.str() + " has type '" + typeName(fixed) +
                   "': an array element cannot have type 'void'");
    return nullptr;
  }
  if (fixedElementBytes(base) < 0) {
    error(loc, context.str() + " has type '" + typeName(fixed) +
                   "': a fixed-size array of '" + typeName(base) +
                   "' is not supported yet");
    return nullptr;
  }
  // Its size is checked once its lengths are inferred (visitVarDecl).
  if (hasInferredLength(fixed)) {
    if (flags.Inferred)
      return fixed;
    error(loc, context.str() + " has type '" + typeName(fixed) +
                   "': a length can be '_' only in a variable declaration "
                   "with an initializer, which gives it");
    return nullptr;
  }
  if (fixedElementBytes(fixed) < 0) {
    error(loc, context.str() + " has type '" + typeName(fixed) +
                   "', which is too big: a fixed-size array holds at most " +
                   std::to_string(kMaxFixedArrayElements) + " elements");
    return nullptr;
  }
  return fixed;
}

ast::Type *Sema::resolveGenericAnnotation(ast::GenericType *gt,
                                          ast::SourceLocation loc,
                                          const TypeContext &context,
                                          const TypeFlags & /*flags*/) {
  // Generic type application `Box<int>`: resolve the arguments to canonical
  // types, then instantiate (or fetch the cached instantiation of) the class
  // template.  The result is an ordinary ClassType.
  std::vector<ast::Type *> args;
  for (size_t i = 0; i < gt->getNumArgs(); ++i) {
    const std::string n = std::to_string(i + 1);
    const TypeContext argument(
        context, {" type argument ", n, " of '", gt->getName(), "'"});
    // A qualified argument is part of the instance (#368):
    // `List<shared view Node>` is not `List<Node>`.
    auto *arg = resolveTypeArgument(gt->getArgs()[i], loc, argument);
    if (!arg)
      return nullptr;
    args.push_back(arg);
  }
  // In another module's template, a name of this file's is none.
  if (hiddenFromTemplate(gt->getName())) {
    if (!reportPrivateImport(gt->getName(), loc))
      error(loc, "unknown generic class '" + gt->getName() + "'");
    return nullptr;
  }
  // The template's own declarations are no part of this type: their
  // qualifiers stand (`fn put(o: shared Obj)` of a `Tag<int>` in a tuple),
  // and are theirs, not this annotation's.
  const size_t savedBase = std::exchange(PartBase, PartFrames.size());
  const size_t savedSlotBase = std::exchange(SlotBase, SlotForms.size());
  ast::Type *inst = nullptr;
  if (StructTemplates.count(gt->getName()))
    inst = instantiateStruct(gt->getName(), args, loc, gt);
  else if (EnumTemplates.count(gt->getName()))
    inst = instantiateEnum(gt->getName(), args, loc, gt);
  else
    inst = instantiateClass(gt->getName(), args, loc, gt);
  PartBase = savedBase;
  SlotBase = savedSlotBase;
  return inst;
}

ast::Type *Sema::resolveOptionalAnnotation(ast::OptionalType *ot,
                                           ast::SourceLocation loc,
                                           const TypeContext &context) {
  auto *inner = resolveType(ot->getInnerType(), loc, context);
  if (!inner)
    return nullptr;
  // A `T?` of a reference type is T's own PaykanShared* box with NULL
  // meaning None; a primitive's (`int?`, `float?`, `bool?`, `char?`) or an
  // enum's is a value, the payload and a presence flag (#96); a tuple's or
  // a struct's is held in place, a presence flag and the value.  `void` has
  // no value (the parser rejects the spelled `void?`; a type argument can
  // still produce it).  Nested optionals are rejected because a `T??` would
  // need a second None to distinguish `None` from `Some(None)` (a
  // template's `T?` of an optional T is that optional: ASTCloner).
  if (inner == Ctx.getVoidTy()) {
    error(loc, context.str() + " has type 'void?': optional type 'void?' "
                               "is not supported");
    return nullptr;
  }
  if (ast::isa<ast::OptionalType>(inner)) {
    error(loc, context.str() + " has nested optional type '" + typeName(inner) +
                   "?', which is not supported");
    return nullptr;
  }
  // Resolve to the context's canonical (interned) instance, as for arrays.
  return checkedType(Ctx.getOptionalType(inner));
}

ast::Type *Sema::resolveFunctionAnnotation(ast::FunctionType *fnt,
                                           ast::SourceLocation loc,
                                           const TypeContext &context) {
  // `(int, view Str) -> bool`: the parameters as a function's (a slice
  // for a `view` or `edit` one, a fixed-size array for any), the result
  // any type but a fixed-size array; then the canonical instance.
  // Each part's qualifier is part of the type (#368): a resolved one's
  // are kept.
  std::vector<ast::Type *> params;
  std::vector<ast::ParamMode> modes;
  std::vector<ast::Qualifier> paramQuals;
  for (size_t i = 0; i < fnt->getNumParams(); ++i) {
    const std::string n = std::to_string(i + 1);
    const TypeContext what(context, {" parameter ", n});
    SliceAllowed = fnt->getMode(i) != ast::ParamMode::Value;
    BorrowsAllowed = true;
    allowFuture(fnt->getMode(i));
    ast::Qualifier q;
    auto *pty = resolvePart(
        Ctx.getQualifiedType(fnt->getParamQual(i), fnt->getParamType(i)), loc,
        what, PartKind::FunctionPart, q);
    if (!pty)
      return nullptr;
    if (pty == Ctx.getVoidTy()) {
      error(loc, what.str() + " cannot have type 'void'");
      return nullptr;
    }
    // A borrow is written with no qualifier, as a function's parameter
    // is; a template's `view T` keeps T's.
    if (!checkBorrowQualifier(q, fnt->getParamType(i), fnt->getMode(i),
                              what.str(), loc) ||
        !checkNoInoutCell(fnt->getMode(i), pty, what.str(), loc))
      return nullptr;
    params.push_back(pty);
    modes.push_back(fnt->getMode(i));
    paramQuals.push_back(q);
  }
  const TypeContext result(context, {" result"});
  ast::Qualifier resultQual;
  allowFuture();
  auto *ret = resolvePart(
      Ctx.getQualifiedType(fnt->getResultQual(), fnt->getReturnType()), loc,
      result, PartKind::FunctionPart, resultQual);
  if (!ret)
    return nullptr;
  return checkedType(Ctx.getFunctionType(std::move(params), std::move(modes),
                                         ret, std::move(paramQuals),
                                         resultQual));
}

ast::Type *Sema::resolveTupleAnnotation(ast::TupleType *tt,
                                        ast::SourceLocation loc,
                                        const TypeContext &context,
                                        const TypeFlags &flags) {
  std::vector<ast::Type *> elems;
  std::vector<ast::Qualifier> quals;
  elems.reserve(tt->getArity());
  quals.reserve(tt->getArity());
  for (size_t i = 0; i < tt->getArity(); ++i) {
    const std::string n = std::to_string(i);
    const TypeContext element(context, {" element ", n});
    ast::Qualifier q;
    BorrowsAllowed = flags.Borrows; // nested: `([view Str; 2], int)`
    auto *elemTy = resolvePart(
        Ctx.getQualifiedType(tt->getElemQual(i), tt->getElementType(i)), loc,
        element, PartKind::TupleElement, q);
    if (!elemTy)
      return nullptr;
    if (elemTy == Ctx.getVoidTy()) {
      error(loc, element.str() + " cannot have type 'void'");
      return nullptr;
    }
    elems.push_back(elemTy);
    quals.push_back(q);
  }
  // Same canonicalisation as arrays: the interned per-element-list node,
  // its elements' qualifiers and modes part of it (#368).
  ast::TupleType *tuple =
      Ctx.getTupleType(std::move(elems), std::move(quals), tt->getElemModes());
  for (size_t i = 0; i < tt->getArity(); ++i)
    if (!checkElementMode(
            tt->getElemMode(i), tuple->getElementType(i), tt->getElementType(i),
            tuple->getElemQual(i), flags,
            TypeContext(context, {" element ", std::to_string(i)}).str(), tuple,
            context, loc))
      return nullptr;
  return checkedType(tuple);
}

bool Sema::checkElementMode(ast::ParamMode mode, ast::Type *ty,
                            const ast::Type *written, ast::Qualifier q,
                            const TypeFlags &flags, const std::string &what,
                            ast::Type *whole, const TypeContext &context,
                            ast::SourceLocation loc) {
  if (mode == ast::ParamMode::Value)
    return true;
  // A borrow lasts no longer than the call or the block that takes it, so
  // only a parameter and a local hold one (docs/language/09-arrays.md,
  // "Borrowed elements").
  if (!flags.Borrows) {
    error(loc, context.str() + " has type '" + typeName(whole) + "': its '" +
                   ast::paramModeName(mode) +
                   "' element is a borrow, which only a parameter or a local "
                   "can hold");
    return false;
  }
  // As a borrowed parameter is written: with no qualifier, of no cell.
  if (!checkBorrowQualifier(q, written, mode, what, loc))
    return false;
  if (ast::isa<ast::AtomicType>(ast::stripOptional(ty))) {
    error(loc, what + " is '" + ast::paramModeName(mode) +
                   "' of an 'atomic' cell: an element borrows no cell; "
                   "borrow the cell with a 'view' parameter or local");
    return false;
  }
  return true;
}

bool Sema::checkNotVoidValue(ast::Type *ty, const std::string &name,
                             ast::SourceLocation loc) {
  if (ty != Ctx.getVoidTy())
    return true;
  error(loc, "variable '" + name +
                 "' cannot have type 'void' (the expression produces no "
                 "value)");
  return false;
}

Sema::SlotType Sema::resolveSlot(ast::Type *ty, ast::SourceLocation loc,
                                 const TypeContext &context) {
  // Its own frame, above any part being resolved: the place is whole.
  const size_t savedPartBase = std::exchange(PartBase, PartFrames.size());
  const size_t savedSlotBase = std::exchange(SlotBase, SlotForms.size());
  SlotForms.emplace_back();
  SlotType out;
  out.Ty = resolveType(ty, loc, context);
  out.Qual = SlotForms.back();
  SlotForms.pop_back();
  PartBase = savedPartBase;
  SlotBase = savedSlotBase;
  return out;
}

Sema::SlotType Sema::resolveValueSlot(ast::Type *ty, ast::SourceLocation loc,
                                      const TypeContext &context) {
  SlotType out = resolveSlot(ty, loc, context);
  if (out.Ty != Ctx.getVoidTy())
    return out;
  error(loc, context.str() + " cannot have type 'void'");
  return {};
}

ast::Type *Sema::resolveValueType(ast::Type *ty, ast::SourceLocation loc,
                                  const TypeContext &context) {
  ast::Type *resolved = resolveType(ty, loc, context);
  if (resolved != Ctx.getVoidTy())
    return resolved;
  error(loc, context.str() + " cannot have type 'void'");
  return nullptr;
}

// Check that a variable is declared.
ast::Type *Sema::checkIdentLive(std::string_view name,
                                ast::SourceLocation loc) {
  auto *ty = CurrentScope->lookup(name);
  if (!ty) {
    error(loc, "use of undeclared variable '" + std::string(name) + "'");
    return nullptr;
  }
  // A poisoned variable: its declaration failed and was reported there.  The
  // use is absorbed silently, and so is every expression built on it (each
  // check already stays quiet for an operand that has no type).
  if (ast::isa<ast::PoisonType>(ty)) {
    ++SuppressedFollowOns;
    return nullptr;
  }
  return ty;
}

void Sema::declarePoisoned(Scope *scope, std::string_view name) {
  scope->set(name, Ctx.getPoisonTy(), {});
  ++PoisonedBindings;
}

bool Sema::checkBinderName(const std::string &name, ast::SourceLocation loc,
                           bool binds, std::string_view what) {
  if (isTypeNameForVariable(name)) {
    error(loc, "'" + name + "' is a type name and cannot be used as " +
                   std::string(what));
    return false;
  }
  if (binds && isFunctionNameForVariable(name)) {
    error(loc, "'" + name +
                   "' is a function of this module and cannot be used as " +
                   std::string(what));
    return false;
  }
  return true;
}

bool Sema::checkNotSelf(const std::string &name, ast::SourceLocation loc) {
  if (name != names::kSelf || !CurrentClassCtx ||
      CurrentClassCtx->MethodName.empty())
    return true;
  ast::Type *owner = CurrentClassCtx->ClassType;
  if (!owner)
    owner = CurrentClassCtx->value();
  error(loc, "'" + std::string(names::kSelf) +
                 "' cannot be used as a variable name in method '" +
                 CurrentClassCtx->MethodName + "' of " + typeKindWord(owner) +
                 " '" + typeName(owner) + "'; it is the implicit receiver");
  return false;
}

bool Sema::checkDistinctParams(const ast::FuncDecl *fn,
                               const std::string &what) {
  StringSet seen;
  for (const ast::Param &p : fn->getParams())
    // (`_` names nothing, so a signature may have several.)
    if (p.getName() != "_" && !seen.insert(p.getName()).second) {
      error(p.Loc, "duplicate parameter '" + p.getName() + "' in " + what);
      return false;
    }
  return true;
}

/// Whether @p e, the value of a `[v; n]` literal, holds no reference that n
/// copies would share: None, or an enum's variant without fields.
static bool holdsNothingToCopy(const ast::Expr *e) {
  if (ast::isa<ast::NoneLiteral>(e))
    return true;
  const auto *ev = ast::dyn_cast<ast::EnumValueExpr>(e);
  ast::Type *ty =
      ev ? const_cast<ast::EnumValueExpr *>(ev)->getResolvedType() : nullptr;
  const auto *et = ty ? ast::dyn_cast<ast::EnumType>(ty) : nullptr;
  if (!et)
    return false;
  const int64_t i = et->findVariant(ev->getVariantName());
  return i >= 0 && !et->getPayload(static_cast<size_t>(i));
}

bool Sema::repeatsAPlace(const ast::ArrayLiteralExpr *node, ast::Type *elemTy) {
  if (!node->isRepeat() || node->getLength() <= 1)
    return false;
  // A place in a form that copies (a `shared` reference) is the copy
  // rule's: it may not be an element (checkQualifiedFlow).
  const ast::Expr *v = node->getElements().front();
  return isCopyPlace(v) && !holdsNothingToCopy(v) && !isCopyable(elemTy) &&
         !isCopyablePart(elemTy, qualifierOf(v));
}

bool Sema::checkRepeatValue(ast::ArrayLiteralExpr *node, ast::Type *elemTy,
                            const MovedMap &before, ast::ParamMode elemMode) {
  if (!node->isRepeat() || node->getLength() <= 1)
    return true;
  ast::Expr *v = node->getElements().front();
  // Borrowed elements name the value where it is: a `view` may be viewed
  // again, an `edit` place is named once.
  if (elemMode == ast::ParamMode::Inout) {
    error(v->getLocation(),
          "an 'edit' element names its place once: '[" + placeText(v) + "; " +
              std::to_string(node->getLength()) + "]' would name it " +
              std::to_string(node->getLength()) + " times");
    return false;
  }
  if (elemMode == ast::ParamMode::View || ast::holdsBorrow(elemTy))
    return true;
  // A number into cells (`[v; 4]` into `[atomic int; 4]`): read once, and a
  // new cell holding it for each element.
  if (ast::isa<ast::AtomicType>(elemTy) && v->getResolvedType() &&
      !ast::isa<ast::AtomicType>(v->getResolvedType()))
    return true;
  if (holdsNothingToCopy(v) || isCopyable(elemTy) ||
      (isCopyPlace(v) && isCopyablePart(elemTy, qualifierOf(v))))
    return true; // evaluated once, and copied (or not an element's form)
  node->setEachElement(true);
  const std::string n = std::to_string(node->getLength());
  const std::string each =
      "'[v; n]' evaluates its value for each of its " + n + " elements";
  if (repeatsAPlace(node, elemTy)) {
    noteArchetypeCopy(v->getLocation(), elemTy, "to repeat it");
    std::string msg = each + ", and '" + placeText(v) + "' (a '" +
                      typeName(elemTy) +
                      "') is not Copyable: write a value made for each";
    if (isCloneable(elemTy))
      msg += ", such as '[" + placeText(v) + ".clone(); " + n + "]'";
    error(v->getLocation(), msg);
    return false;
  }
  // A `move` in it would move its variable once per element.
  const ast::Expr *moved = nullptr;
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(v);
      u && u->getOpcode() == ast::UnaryOpcode::Move)
    moved = u->getOperand();
  std::string name = moved ? placeText(moved) : std::string();
  ast::SourceLocation at = v->getLocation();
  for (const auto &[key, state] : MovedVars) {
    if (!name.empty())
      break;
    auto it = before.find(key);
    if (it == before.end() || it->second.At != state.At) {
      name = std::string(keyName(key));
      at = state.At;
    }
  }
  if (!name.empty()) {
    noteArchetypeCopy(at, elemTy, "to repeat it");
    error(at, each + ", so it cannot move '" + name + "' (that would move it " +
                  n + " times)");
    return false;
  }
  return true;
}

/// Whether @p e names storage: a variable, a field, an element or a tuple's
/// element (not a temporary, and not `move x`).
static bool isPlaceExpr(const ast::Expr *e) {
  if (const auto *id = ast::dyn_cast<ast::Identifier>(e))
    return !id->isFunctionRef();
  return ast::isa<ast::MemberAccessExpr>(e) ||
         ast::isa<ast::SubscriptExpr>(e) || ast::isa<ast::TupleIndexExpr>(e);
}

/// Whether a `match` on @p e reads storage (#368): a place, a call's
/// `edit` or `view` result, or a conditional with a branch that is one.
/// A binding of a move-only part of it is a borrow of that storage, never
/// a copy, and none of it is a new value.
bool Sema::readsStorage(const ast::Expr *e) const {
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(e))
    return readsStorage(te->getTrueExpr()) || readsStorage(te->getFalseExpr());
  return isPlaceExpr(e) || e->isInoutResult() || borrowResultOf(e);
}

bool Sema::bindArmName(ast::MatchArm *arm, const ast::Expr *subject,
                       ast::Type *bindTy, ast::Qualifier written) {
  const std::string &name = arm->getBinding();
  auto declare = [&](ast::Qualifier form) {
    if (CurrentScope->declare(name, bindTy, form))
      return true;
    error(arm->getLocation(), "redeclaration of '" + name + "' in match arm");
    return false;
  };
  std::string msg;
  arm->setBindsUncounted(false);
  // The binding holds its subject's form (#368: on a `shared view Obj`, `p:
  // Node` binds a `shared Node`), which a qualifier written on the arm must
  // be; a borrow's arm takes none written, but a type argument's.
  // A result's or a set value's arm that binds errors holds them unique,
  // whatever the success's form: a set member takes no qualifier.
  const ast::Type *taggedTy =
      const_cast<ast::Expr *>(subject)->getResolvedType();
  if (const auto *qt =
          taggedTy ? ast::dyn_cast<ast::QualifiedType>(taggedTy) : nullptr)
    taggedTy = qt->getInnerType();
  const auto *taggedFt =
      taggedTy ? ast::dyn_cast<ast::FallibleType>(taggedTy) : nullptr;
  // (An error of the value's type, `! e: Status` on a `Status ! Status`, is
  // known by its side: checkResultMatch sets it.)
  const bool bindsError =
      (taggedFt &&
       (arm->takesError() || (bindTy != taggedFt->getSuccessType() &&
                              !ast::isa<ast::FallibleType>(bindTy)))) ||
      (taggedTy && ast::isa<ast::ErrorSetType>(taggedTy));
  const ast::Qualifier form =
      bindsError ? ast::Qualifier{} : qualifierOf(subject);
  if (!written.isUnique() && arm->getMode() != ast::ParamMode::Value &&
      !written.FromArgument) {
    error(arm->getLocation(),
          std::string("'") + ast::paramModeName(arm->getMode()) + "' arm '" +
              name + "' takes no qualifier ('" + written.spelling() +
              "'): a borrow binds the subject whatever its form");
    declarePoisoned(CurrentScope, name);
    return false;
  }
  if (!checkArmForm(subject, bindTy, written, "'" + name + "' binds",
                    arm->getLocation())) {
    declarePoisoned(CurrentScope, name);
    return false;
  }
  // A name that cannot be bound at all is reported before how it binds: the
  // form is no help when the binding itself is refused.
  if (!checkBinderName(name, arm->getLocation()) ||
      !checkNotSelf(name, arm->getLocation())) {
    declarePoisoned(CurrentScope, name);
    return false;
  }
  // How the arm spells what it binds, as it is written: a wildcard arm
  // writes `_` for whatever the arms above leave, an arm of an instance as
  // its template writes it (`T`, not the `A | B` it stands for), a variant's
  // arm its bare name (`Words`, not `Tag::Words`), and an error arm keeps
  // its `!`.
  const std::string spelt = arm->isWildcard()    ? "_"
                            : arm->getSpelling() ? *arm->getSpelling()
                            : arm->getArmType()  ? typeName(arm->getArmType())
                                                 : typeName(bindTy);
  const std::string mark = arm->hasErrorMark() ? "! " : "";
  // A borrow reads storage, and a subject the `match` owns (`match move x`,
  // or a temporary) has none to lend: there the bare spelling is the owning
  // one, whatever the arm binds -- an error included, which takes no
  // qualifier but is owned all the same.  (An `edit` arm of one is refused
  // below, for wanting a variable or a field to match on.)
  if (!MatchSubjectIsView && arm->getMode() == ast::ParamMode::View &&
      !readsStorage(subject)) {
    error(arm->getLocation(),
          "'view' arm '" + name +
              "' borrows what the 'match' owns: bind it by its own name ('" +
              mark + name + ": " + spelt + "')");
    declarePoisoned(CurrentScope, name);
    return false;
  }
  // An arm says how it binds a place: `view` to read it, `edit` to change
  // it, or a form the subject has, to copy the reference in it.  A part that
  // copies on its own out of a unique place (a number, a Copyable value) is
  // no choice, and keeps the bare spelling.  An error arm says it too: the
  // `!` names the side it binds, which is no word about how, so an arm of an
  // error is an arm like any other.  So does an arm of a subject reached
  // through a `view` (`self.msg` in a `view fn`): reading is all it can do,
  // and the arm says so as it does anywhere else, where the bare spelling
  // would read as the owning one.
  if (!ArmSideUnmarked && written.isUnique() &&
      arm->getMode() == ast::ParamMode::Value && readsStorage(subject) &&
      (!isCopyablePart(bindTy, form) || !form.isUnique())) {
    std::vector<std::string> ways{"'" + mark + name + ": view " + spelt +
                                  "' to read it"};
    // (Through a `view`, nothing is changed.)
    if (!MatchSubjectIsView && (form.isUnique() || form.Mutable))
      ways.push_back("'" + mark + name + ": edit " + spelt + "' to change it");
    // An error takes no qualifier, and a `_` binding none yet: only a mode.
    if (!form.isUnique() && !arm->isWildcard() && !bindsError)
      ways.push_back("'" + name + ": " + formName(form.form(), bindTy) +
                     "' to copy it");
    std::string msg = "'" + name + "' binds part of '" + placeText(subject) +
                      "', which the 'match' reads: write ";
    for (size_t i = 0; i < ways.size(); ++i)
      msg += (i == 0 ? "" : i + 1 == ways.size() ? ", or " : ", ") + ways[i];
    error(arm->getLocation(), msg);
    declarePoisoned(CurrentScope, name);
    return false;
  }
  // A conditional is held in its true branch's form (qualifierOf), which
  // each branch must have, a `None` aside: a frozen object is never bound
  // `shared`, a `shared` one never `atomic`.  A new
  // object may become `shared` (only a whole conditional is made a cell or
  // frozen); storage of a unique one never does.
  if (ast::isRefType(bindTy) && ast::isa<ast::TernaryExpr>(subject)) {
    std::string other;
    std::function<void(const ast::Expr *)> branches = [&](const ast::Expr *b) {
      if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(b)) {
        branches(te->getTrueExpr());
        branches(te->getFalseExpr());
        return;
      }
      if (ast::isa<ast::NoneLiteral>(b) || !other.empty())
        return;
      const ast::Qualifier q = qualifierOf(b);
      const bool same =
          q.Form == form.Form &&
          (q.Form == ast::QualForm::Unique || q.Mutable == form.Mutable);
      const bool fresh = q.Form == ast::QualForm::Unique &&
                         form.Form == ast::QualForm::Shared && !readsStorage(b);
      if (!same && !fresh)
        other = qualifiedName(q, const_cast<ast::Expr *>(b)->getResolvedType());
    };
    branches(subject);
    if (!other.empty()) {
      error(arm->getLocation(),
            "'" + name +
                "' binds part of a conditional whose branches have two "
                "forms, '" +
                qualifiedName(
                    form, const_cast<ast::Expr *>(subject)->getResolvedType()) +
                "' and '" + other + "': a binding holds one");
      declarePoisoned(CurrentScope, name);
      return false;
    }
  }
  if (arm->getMode() == ast::ParamMode::Inout) {
    // `n: edit T` is another name for the subject's storage, as an `edit`
    // local is for what it names, a call's `edit` result too; a T written
    // through it fits there.
    const std::string what = "'edit' arm '" + name + "'";
    // A `let` subject lends its storage as a `let`: the arm reaches the
    // objects it holds, which are their own, while what the subject holds in
    // its own value stays frozen.  Nothing is reassigned through the
    // binding, which is read-only itself, so the `let` travels with it
    // rather than refusing it -- an arm's body is right here, unlike a
    // parameter's, which is compiled apart and can take no restriction with
    // it (so `grow(p.left)` keeps the `let`).
    const std::string letRoot = letValueRoot(subject);
    // A result's (or an error set value's) arm goes back as its case,
    // whatever it binds, and an optional's as its present value.
    if (!ast::isa<ast::Identifier>(subject) &&
        !ast::isa<ast::MemberAccessExpr>(subject) &&
        !ast::isa<ast::SubscriptExpr>(subject) && !isInoutResult(subject))
      msg = what + " needs a variable or a field to match on";
    else {
      const bool saved = std::exchange(InoutArmBindsError, bindsError);
      msg = inoutPlaceError(subject, "bound by " + what, !letRoot.empty());
      InoutArmBindsError = saved;
    }
    if (msg.empty() && !checkParallelWrite(subject, nullptr, "bound 'edit'",
                                           arm->getLocation())) {
      // Reported.
    } else if (msg.empty()) {
      // The storage's writes; a `shared` subject's binding is that
      // form (#368), so `mem::replace` through it trades shared references.
      CurrentScope->Kinds[name] =
          letRoot.empty() ? VarKind::Inout : VarKind::Let;
      if (!letRoot.empty())
        CurrentScope->LetSubjects[name] = letRoot;
      return declare(form.Form == ast::QualForm::Unique ? ast::Qualifier{}
                                                        : form);
    }
    if (!msg.empty())
      error(subject->getLocation(), msg);
  } else {
    // `n: view T` is a `view` local of the subject, whatever the subject is,
    // reading it in its form (#368).
    bool view = true;
    if (arm->getMode() == ast::ParamMode::View) {
      CurrentScope->Kinds[name] = VarKind::ViewLocal;
      // It views the subject's storage, as a plain binding of a place does:
      // `n: view Node` on `self.head` reads part of `self`, so a `view`
      // result of it is part of `self` too.
      if (readsStorage(subject))
        CurrentScope->ViewSubjects[name] = subject;
    } else if (MatchSubjectIsView ||
               (readsStorage(subject) && !isCopyablePart(bindTy, form))) {
      // A binding of a `view` subject is a `view`; so is a plain binding of
      // a move-only part of a place (the copy rule): the place keeps its
      // value, and `match move x` binds owned parts instead.
      CurrentScope->Kinds[name] = VarKind::ViewBinding;
      CurrentScope->ViewSubjects[name] = subject;
    } else {
      view = false;
    }
    // A `view` of a subject that is a borrow itself counts nothing (#368):
    // the subject's holder keeps the object for the whole arm.  A binding
    // that is a copy (a `shared` part, of a `shared fn`'s `self` too) may
    // be assigned, moved or passed `edit`, and is counted.
    if (view)
      if (const auto *id = ast::dyn_cast<ast::Identifier>(subject)) {
        const VarKind k = varKind(id->getName());
        arm->setBindsUncounted((id->getName() == names::kSelf &&
                                CurrentClassCtx && !CurrentClassCtx->value()) ||
                               k == VarKind::View || k == VarKind::ViewLocal ||
                               k == VarKind::ViewBinding);
      }
    // A plain binding is a copy of the subject's reference and keeps its
    // form (the prototype): a `shared` subject's object stays writable.  A
    // borrow's keeps it too, for what it reads (a type argument's form, a
    // clone of which is its copy in a template's code).
    return declare(form.isUnique() ? ast::Qualifier{} : form);
  }
  // Its uses in the arm's body are follow-ons of the reported error.
  declarePoisoned(CurrentScope, arm->getBinding());
  return false;
}

bool Sema::checkArmForm(const ast::Expr *subject, ast::Type *bindTy,
                        ast::Qualifier written, const std::string &who,
                        ast::SourceLocation loc) {
  // A result's form is its success's, a reference's at any depth
  // (`shared view K ! N`, `(shared view K ! N) ! B`), as an optional's is.
  const auto holdsRef = [](ast::Type *ty) {
    for (auto *ft = ast::dyn_cast<ast::FallibleType>(ty); ft;
         ft = ast::dyn_cast<ast::FallibleType>(ty)) {
      ty = ast::stripOptional(ft->getSuccessType());
      if (ast::isRefType(ty))
        return true;
    }
    return false;
  };
  // A binding that writes no qualifier takes the subject whatever its form.
  if (written.isUnique() || (!ast::isRefType(bindTy) && !holdsRef(bindTy)))
    return true;
  const ast::Qualifier form = qualifierOf(subject);
  // Narrowing is the arm's to ask for: a `shared` subject binds as
  // `shared`, which buys fewer writes than the subject has, never more.
  // Asking for writes it has not is what the message below refuses.
  if (written.Form == form.Form && (form.Mutable || !written.Mutable))
    return true;
  error(loc, who + " part of a '" +
                 formName(form,
                          const_cast<ast::Expr *>(subject)->getResolvedType()) +
                 "': its type is '" + formName(form.form(), bindTy) +
                 "', not '" + formName(written.form(), bindTy) + "'");
  return false;
}

bool Sema::isTypeNameForVariable(const std::string &name) const {
  ast::BuiltinType::Kind kind;
  return Ctx.lookupClassType(name) || Ctx.lookupEnumType(name) ||
         Ctx.lookupStructType(name) || ClassTemplates.count(name) ||
         StructTemplates.count(name) || EnumTemplates.count(name) ||
         (CurrentTypeParams && CurrentTypeParams->count(name)) ||
         name == names::kObj || name == names::kString ||
         (ast::builtinKindOfName(name, kind) && kind != ast::BuiltinType::Void);
}

bool Sema::rebindsPoisonedFunctionName(const std::string &name) {
  if (!isFunctionNameForVariable(name))
    return false;
  Scope *owner = CurrentScope->findOwner(name);
  if (!owner || !ast::isa<ast::PoisonType>(owner->lookup(name)))
    return false;
  ++SuppressedFollowOns;
  return true;
}

bool Sema::isFunctionNameForVariable(const std::string &name) const {
  // Another module's template names its own module's functions under that
  // module's hidden qualifier; this module's are unqualified.
  if (!CurrentOrigin)
    return ModuleFunctionNames.count(name) != 0;
  const std::string key =
      hiddenQualifier(CurrentOrigin->Module) + names::kQualSep + name;
  return FunctionTable.count(key) || FuncTemplates.count(key);
}

// Visit an expression and return its resolved type (nullptr on error).
ast::Type *Sema::resolveExprType(ast::Expr *expr) { return EC.visit(expr); }
ast::Type *Sema::resolveExprType(ast::Expr *expr, ast::Type *expected) {
  return EC.visitExpecting(expr, expected);
}

// -- ExprVisitor

bool Sema::ExprChecker::isNumericLiteral(const ast::Expr *e) {
  // `~5` is one, as `-5` is, but not `-~5` or `~~5`
  // (docs/design/bitwise.md).
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
      u && u->getOpcode() == ast::UnaryOpcode::BitNot)
    return ast::isa<ast::IntegerLiteral>(u->getOperand());
  for (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e); u;
       u = ast::dyn_cast<ast::UnaryExpr>(e)) {
    if (u->getOpcode() != ast::UnaryOpcode::Neg)
      return false;
    e = u->getOperand();
  }
  return ast::isa<ast::IntegerLiteral>(e) || ast::isa<ast::FloatLiteral>(e);
}

ast::Type *Sema::ExprChecker::sizedLiteralTarget(const ast::Expr *e,
                                                 ast::Type *expected) {
  if (!expected || !isNumericLiteral(e))
    return nullptr;
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(expected))
    expected = ot->getInnerType();
  auto *bt = ast::dyn_cast<ast::BuiltinType>(expected);
  if (!bt || !bt->isNumeric() || bt->getTypeKind() == ast::BuiltinType::Int)
    return nullptr;
  const ast::Expr *lit = e;
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(lit)) {
    // Only an unsigned slot gives `~5` a type: elsewhere it is `~` of an
    // `int`, an error (docs/design/bitwise.md).
    if (u->getOpcode() == ast::UnaryOpcode::BitNot)
      return bt->isUnsigned() ? bt : nullptr;
    lit = u->getOperand();
  }
  // A `float` slot leaves a literal its own type, which `int` promotes to,
  // but for one above INT64_MAX, which is no `int`: that is the `float`
  // (docs/design/bitwise.md).
  if (bt->getTypeKind() == ast::BuiltinType::Float) {
    const auto *il = ast::dyn_cast<ast::IntegerLiteral>(lit);
    return il && il->isAboveInt64Max() ? bt : nullptr;
  }
  // A float literal is never an integer.
  if (bt->isInteger() && ast::isa<ast::FloatLiteral>(lit))
    return nullptr;
  return bt;
}

namespace {

/// What a use of @p recv, of type @p ty, as its value needs first when it
/// is a future: its `await`.  Empty for any other type.
std::string awaitFirst(const ast::Type *ty, const ast::Expr *recv) {
  const auto *tt = ast::dyn_cast<ast::TaskType>(ty);
  if (!tt)
    return "";
  const auto *id = ast::dyn_cast<ast::Identifier>(recv);
  if (!id || !tt->getInnerType())
    return ": await it first";
  return ": 'await " + id->getName() + ";' makes '" + id->getName() +
         "' its '" + typeName(tt->getInnerType()) + "'";
}

/// The range of the integer kind @p k as magnitudes: -@p loMagnitude to
/// @p hi (@p loMagnitude is 0 for an unsigned kind).
void integerRange(ast::BuiltinType::Kind k, uint64_t &loMagnitude,
                  uint64_t &hi) {
  const unsigned bits = ast::BuiltinType::integerBits(k);
  if (ast::BuiltinType::isUnsignedKind(k)) {
    loMagnitude = 0;
    hi = bits == 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1;
  } else {
    loMagnitude = uint64_t{1} << (bits - 1);
    hi = loMagnitude - 1;
  }
}

/// The text of the range of the integer kind @p k for a diagnostic:
/// `0 to 255`, `-128 to 127`, `0 to 18446744073709551615`.
std::string integerRangeText(ast::BuiltinType::Kind k) {
  uint64_t lo, hi;
  integerRange(k, lo, hi);
  return (lo ? "-" : "") + std::to_string(lo) + " to " + std::to_string(hi);
}

/// The value of the integer literal @p lit as a sign and a magnitude: a
/// literal above INT64_MAX is its unsigned value, a negative one (a match
/// pattern's, or the AST interchange format's `(int -5)`) its magnitude.
std::pair<bool, uint64_t> literalMagnitude(const ast::IntegerLiteral *lit) {
  if (lit->isAboveInt64Max())
    return {false, lit->getUnsignedValue()};
  if (lit->getValue() < 0)
    return {true, 0 - lit->getUnsignedValue()};
  return {false, lit->getUnsignedValue()};
}

/// The error of the literal @p magnitude, above INT64_MAX, where an `int` is
/// expected: `the literal N does not fit in 'int' (... ; hint)`, with the
/// @p hint after the range when there is one.
std::string wideLiteralText(uint64_t magnitude, const std::string &hint) {
  return "the literal " + std::to_string(magnitude) +
         " does not fit in 'int' (" + integerRangeText(ast::BuiltinType::Int) +
         (hint.empty() ? "" : "; " + hint) + ")";
}

/// The text of a float literal for a diagnostic.
std::string floatText(double value) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%g", value);
  return buf;
}

/// The value of @p e, an integer literal or a negation of one, in decimal
/// for a hint (`1`, `-1`); empty for any other expression.
std::string intLiteralText(const ast::Expr *e) {
  bool negated = false;
  for (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
       u && u->getOpcode() == ast::UnaryOpcode::Neg;
       u = ast::dyn_cast<ast::UnaryExpr>(e)) {
    negated = !negated;
    e = u->getOperand();
  }
  const auto *il = ast::dyn_cast<ast::IntegerLiteral>(e);
  if (!il)
    return {};
  const auto [negative, magnitude] = literalMagnitude(il);
  return (negative != negated && magnitude ? "-" : "") +
         std::to_string(magnitude);
}

/// What an operand of a bitwise operator is, for its error's hint.
enum class BitOperand { Unsigned, SignedOrChar, Float, Bool, Other };

BitOperand bitOperand(const ast::Type *ty) {
  const auto *bt = ast::dyn_cast<ast::BuiltinType>(ty);
  if (!bt)
    return BitOperand::Other;
  if (bt->isUnsigned())
    return BitOperand::Unsigned;
  if (bt->isInteger() || bt->getTypeKind() == ast::BuiltinType::Char)
    return BitOperand::SignedOrChar;
  if (bt->isFloat())
    return BitOperand::Float;
  if (bt->getTypeKind() == ast::BuiltinType::Bool)
    return BitOperand::Bool;
  return BitOperand::Other;
}

/// The unsigned type as wide as the signed integer or `char` type @p ty,
/// which a bitwise operator's hint converts it with: `int` gives
/// `unsigned`, `i32` `u32`, `i16` `u16`, `i8` and `char` `u8`.
std::string unsignedOfWidth(const ast::Type *ty) {
  switch (ast::BuiltinType::integerBits(
      ast::cast<ast::BuiltinType>(ty)->getTypeKind())) {
  case 64:
    return ast::builtinKindName(ast::BuiltinType::U64);
  case 32:
    return ast::builtinKindName(ast::BuiltinType::U32);
  case 16:
    return ast::builtinKindName(ast::BuiltinType::U16);
  default: // `i8`, and `char`, which has no integer width
    return ast::builtinKindName(ast::BuiltinType::U8);
  }
}

/// The hint of `unary '~' is not defined for type 'A'`, for an operand of
/// type @p ty (docs/design/bitwise.md, "Errors").
std::string complementHint(const ast::Type *ty) {
  switch (bitOperand(ty)) {
  case BitOperand::Bool:
    return " (to negate a bool, write 'not')";
  case BitOperand::SignedOrChar:
    return " (the bitwise operators take unsigned operands: convert with '" +
           unsignedOfWidth(ty) + "(...)')";
  case BitOperand::Float:
    return " (the bitwise operators take unsigned operands, not floats)";
  case BitOperand::Unsigned:
  case BitOperand::Other:
    break;
  }
  return {};
}

/// The hint of `operator 'OP' is not defined for types 'A' and 'B'` for
/// @p node, a bitwise operator whose operands have types @p lhsTy and
/// @p rhsTy: the first of docs/design/bitwise.md, "Errors", that applies;
/// empty when none does.
std::string bitwiseHint(const ast::BinaryExpr *node, ast::Type *lhsTy,
                        ast::Type *rhsTy) {
  const ast::BinaryOpcode op = node->getOpcode();
  const BitOperand l = bitOperand(lhsTy);
  const BitOperand r = bitOperand(rhsTy);
  const bool shift =
      op == ast::BinaryOpcode::Shl || op == ast::BinaryOpcode::Shr;
  // `^` of two numbers neither of which is unsigned may be meant as a power.
  auto numericNotUnsigned = [](const ast::Type *ty) {
    const auto *bt = ast::dyn_cast<ast::BuiltinType>(ty);
    return bt && bt->isNumeric() && !bt->isUnsigned();
  };
  const std::string power = op == ast::BinaryOpcode::BitXor &&
                                    numericNotUnsigned(lhsTy) &&
                                    numericNotUnsigned(rhsTy)
                                ? "; '^' is exclusive or, not a power"
                                : "";
  const std::string unsignedOnly =
      " (the bitwise operators take unsigned operands: convert ";
  if (!shift && (l == BitOperand::Bool || r == BitOperand::Bool)) {
    switch (op) {
    case ast::BinaryOpcode::BitAnd:
      return " (for a logical and, write 'and')";
    case ast::BinaryOpcode::BitOr:
      return " (for a logical or, write 'or')";
    default:
      return " (for a logical exclusive or, write '!=')";
    }
  }
  if (shift && l == BitOperand::Unsigned && r == BitOperand::SignedOrChar)
    return " (a shift count is unsigned: convert it with 'unsigned(...)')";
  const std::string lhsLiteral = intLiteralText(node->getLHS());
  const std::string rhsLiteral = intLiteralText(node->getRHS());
  if (shift && !lhsLiteral.empty() && r == BitOperand::Unsigned)
    return " (the value shifted takes no type from the count: write its "
           "type, as in 'unsigned(" +
           lhsLiteral + ")')";
  if (!lhsLiteral.empty() && !rhsLiteral.empty())
    return " (two literals are 'int': give one a type, as in 'unsigned(" +
           lhsLiteral + ") " + node->getOpcodeStr() + " " + rhsLiteral + "'" +
           power + ")";
  // A shift's count never decides its result's type, so a signed value
  // takes the unsigned type of its own width (below), never the count's.
  if (!shift && l == BitOperand::Unsigned && r == BitOperand::SignedOrChar)
    return unsignedOnly + "the '" + typeName(rhsTy) + "' with '" +
           typeName(lhsTy) + "(...)')";
  if (!shift && r == BitOperand::Unsigned && l == BitOperand::SignedOrChar)
    return unsignedOnly + "the '" + typeName(lhsTy) + "' with '" +
           typeName(rhsTy) + "(...)')";
  if (l == BitOperand::SignedOrChar || r == BitOperand::SignedOrChar)
    return unsignedOnly + "with '" +
           unsignedOfWidth(l == BitOperand::SignedOrChar ? lhsTy : rhsTy) +
           "(...)'" + power + ")";
  if (l == BitOperand::Float || r == BitOperand::Float)
    return op == ast::BinaryOpcode::BitXor
               ? " ('^' is exclusive or, not a power)"
               : " (the bitwise operators take unsigned operands, not "
                 "floats)";
  return {};
}

/// The hint for a parse method of `Str` spelled with another name of its
/// type (`toI64` for `toInt`): there is one method per type, under its
/// canonical name.  Empty for any other method.
std::string parseAliasHint(const std::string &method) {
  struct Alias {
    const char *Method;
    const char *Hint;
  };
  static constexpr Alias kAliases[] = {
      {"toI64", " (an 'i64' is an 'int': parse it with 'toInt()')"},
      {"toU64", " (a 'u64' is an 'unsigned': parse it with 'toUnsigned()')"},
      {"toF64", " (an 'f64' is a 'float': parse it with 'toFloat()')"},
  };
  for (const Alias &a : kAliases)
    if (method == a.Method)
      return a.Hint;
  return {};
}

/// Whether the finite @p value, rounded to the float kind @p k, stays finite.
bool floatFits(ast::BuiltinType::Kind k, double value) {
  if (std::isinf(value) || std::isnan(value))
    return true; // `inf` and `nan` are not literals; nothing to check
  switch (k) {
  case ast::BuiltinType::F32:
    // Below 2^128 - 2^103, the f32 maximum plus half an ulp: that midpoint
    // itself is a tie, which rounds to even, that is to infinity.
    return std::fabs(value) < 0x1.ffffffp+127;
  case ast::BuiltinType::F16:
    return std::fabs(value) < 65520.0; // rounds to the f16 maximum, 65504
  default:
    return true;
  }
}

} // namespace

ast::Type *Sema::ExprChecker::checkSizedLiteral(ast::Expr *node,
                                                ast::Type *target,
                                                bool isInteger, bool negative,
                                                uint64_t magnitude,
                                                double floatValue) {
  auto *bt = ast::cast<ast::BuiltinType>(target);
  const ast::BuiltinType::Kind k = bt->getTypeKind();
  if (bt->isInteger()) {
    uint64_t lo, hi;
    integerRange(k, lo, hi);
    if (negative ? magnitude > lo : magnitude > hi) {
      S.error(node->getLocation(),
              "the literal " + std::string(negative ? "-" : "") +
                  std::to_string(magnitude) + " does not fit in '" +
                  typeName(bt) + "' (" + integerRangeText(k) + ")");
      return nullptr;
    }
    return bt;
  }
  const double value = !isInteger ? floatValue
                       : negative ? -static_cast<double>(magnitude)
                                  : static_cast<double>(magnitude);
  if (!floatFits(k, value)) {
    S.error(node->getLocation(), "the literal " + floatText(value) +
                                     " does not fit in '" + typeName(bt) + "'");
    return nullptr;
  }
  return bt;
}

ast::Type *Sema::ExprChecker::visitIntegerLiteral(ast::IntegerLiteral *node) {
  if (ast::Type *target = std::exchange(S.LiteralExpectation, nullptr)) {
    const auto [negative, magnitude] = literalMagnitude(node);
    return checkSizedLiteral(node, target, true, negative, magnitude, 0.0);
  }
  // Without a sized context a literal is an `int`, which one above INT64_MAX
  // is not (docs/design/bitwise.md).
  if (node->isAboveInt64Max()) {
    const std::string value = std::to_string(node->getUnsignedValue());
    S.error(node->getLocation(),
            wideLiteralText(node->getUnsignedValue(),
                            "a literal above 9223372036854775807 needs an "
                            "unsigned context, as in 'u: unsigned = " +
                                value + "'"));
    return nullptr;
  }
  return S.Ctx.getIntTy();
}

ast::Type *Sema::ExprChecker::visitFloatLiteral(ast::FloatLiteral *node) {
  if (ast::Type *target = std::exchange(S.LiteralExpectation, nullptr))
    return checkSizedLiteral(node, target, false, false, 0, node->getValue());
  return S.Ctx.getFloatTy();
}

ast::Type *Sema::ExprChecker::visitBoolLiteral(ast::BoolLiteral *) {
  return S.Ctx.getBoolTy();
}

ast::Type *Sema::ExprChecker::visitCharLiteral(ast::CharLiteral *) {
  return S.Ctx.getCharTy();
}

ast::Type *Sema::ExprChecker::visitNoneLiteral(ast::NoneLiteral *node) {
  // No type of its own (#394): the optional slot it flows into gives it
  // one (giveNoneType), and one no slot typed is an error
  // (reportUntypedNones).
  S.NoneLiterals.push_back({node, S.CurrentOrigin, S.InstantiationStack});
  return S.Ctx.getNoneTy();
}

ast::Type *Sema::ExprChecker::visitStringLiteral(ast::StringLiteral *) {
  return S.Ctx.getStrTy();
}

ast::Type *Sema::ExprChecker::visitIdentifier(ast::Identifier *node) {
  // Inside an instantiation body, a bare type parameter name is a type, not a
  // value (a local variable of the same name shadows it, as usual).
  if (S.CurrentTypeParams && S.CurrentTypeParams->count(node->getName()) &&
      !(S.CurrentScope && S.CurrentScope->lookup(node->getName()))) {
    S.error(node->getLocation(), "type parameter '" + node->getName() +
                                     "' cannot be used as a value");
    return nullptr;
  }
  // A function used as a value (`f = square;`): its function type.  Inside
  // another module's template, a bare name is that module's function first,
  // as a call's is (ModuleTemplates' Names), not one the importer declares.
  if (!S.CurrentScope->lookup(node->getName())) {
    std::string fnName = node->getName();
    if (S.CurrentOrigin) {
      std::string home = Sema::hiddenQualifier(S.CurrentOrigin->Module) +
                         names::kQualSep + fnName;
      if (S.lookupFunction(home))
        fnName = std::move(home);
    }
    // (A name of this file's is none there.)
    const bool hidden = S.hiddenFromTemplate(fnName);
    if (const FunctionSig *sig = hidden ? nullptr : S.lookupFunction(fnName)) {
      if (!S.checkFunctionValue(fnName, *sig, node->getLocation()) ||
          !S.inferResultOf(fnName, node->getLocation()))
        return nullptr;
      node->setFunctionRef(S.Ctx.intern(fnName));
      auto *fnt = S.functionTypeOf(*sig);
      node->setResolvedType(fnt);
      return fnt;
    }
    if (!hidden && S.FuncTemplates.count(node->getName())) {
      S.errorGenericFunctionValue(node->getName(), node->getLocation());
      return nullptr;
    }
  }
  S.checkNotBorrowed(node->getName(), node->getLocation());
  ast::Type *ty = S.checkIdentLive(node->getName(), node->getLocation());
  // The concurrency prototype: not after a `move`, only values and handles
  // in a `parallel for` body, and an `atomic` variable's read is its
  // value unless its handle is wanted.
  if (ty && !S.checkNotMoved(node->getName(), node->getLocation(), node))
    return nullptr;
  // A future its `await` made its value (on every path) reads as the value.
  ty = S.awaitedValueOf(node->getName(), ty);
  if (ty && !S.ParallelStack.empty() &&
      !S.checkParallelRead(node, node->getName(), ty, node->getLocation()))
    return nullptr;
  // Inside a lambda, a variable of the function it is written in is
  // captured (by copy) when it is first used; an `atomic` one too (before
  // its handle or value is taken below).
  if (ty && !S.LambdaStack.empty() &&
      !S.captureVariable(node->getName(), ty,
                         S.CurrentScope->findOwner(node->getName()),
                         node->getLocation()))
    return nullptr;
  if (auto *at = ast::dyn_cast<ast::AtomicType>(ty)) {
    if (std::exchange(S.WantAtomicHandle, false)) {
      node->setAtomicHandle(true);
      return at;
    }
    return at->getInnerType();
  }
  return ty;
}

ast::Type *Sema::ExprChecker::visitLambdaExpr(ast::LambdaExpr *node) {
  return S.checkLambda(node);
}

ast::Type *Sema::ExprChecker::visitCallValueExpr(ast::CallValueExpr *node) {
  // `xs[0](1)`: the callee is any expression of function type.
  ast::Type *calleeTy = visit(node->getCallee());
  if (!calleeTy)
    return nullptr;
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(calleeTy)) {
    S.errorOptionalUnwrap(node->getLocation(), ot);
    return nullptr;
  }
  auto *fnt = ast::dyn_cast<ast::FunctionType>(calleeTy);
  if (!fnt) {
    S.error(node->getLocation(), "a value of type '" + typeName(calleeTy) +
                                     "' is not a function value; it cannot "
                                     "be called");
    return nullptr;
  }
  // Named by its type: the callee is an expression.
  ast::Type *ret =
      S.checkFunctionValueCall(fnt, node->getArguments(), typeName(fnt), node);
  if (!ret)
    return nullptr;
  node->setResolvedType(ret);
  return ret;
}

ast::Type *Sema::ExprChecker::visitEnumValueExpr(ast::EnumValueExpr *node) {
  ast::Type *expected = std::exchange(S.VariantExpectation, nullptr);
  // `Self::A`, `Self::make`: its type's variant or `static fn`.
  if (const std::string *spelled = S.spellSelf(node->getEnumName()))
    node->setEnumName(*spelled);
  if (S.isImportClashUse(node->getEnumName()))
    return nullptr;
  // In another module's template, a name of this file's is none.
  const bool hidden = S.hiddenFromTemplate(node->getEnumName());
  ast::EnumType *enumTy = nullptr;
  if (!hidden && S.EnumTemplates.count(node->getEnumName())) {
    // `Maybe<int>::Nothing`, or `Maybe::Nothing` flowing into a
    // `Maybe<int>`.
    enumTy =
        genericVariantEnum(node, node->getEnumName(), node->getVariantName(),
                           node->getTypeArgs(), expected, nullptr);
    if (!enumTy)
      return nullptr;
  } else if (node->hasTypeArgs()) {
    // `Box<int>::of` without a call: only a variant is a value with type
    // arguments.
    const std::string &name = node->getEnumName();
    if (S.reportPrivateImport(name, node->getLocation()) ||
        S.isFailedImportUse(name))
      return nullptr;
    if (S.ErroneousNames.count(name)) {
      ++S.SuppressedFollowOns; // a template refused where it is declared
      return nullptr;
    }
    std::string msg = "'";
    msg += name;
    if (!hidden && S.Ctx.lookupEnumType(name)) {
      msg += "' is not a generic enum and takes no type arguments";
    } else {
      msg += "' is not a generic enum: only a generic enum's variant takes "
             "type arguments without a call ('";
      msg += name;
      msg += "<...>";
      msg += names::kQualSep;
      msg += node->getVariantName();
      msg += "(...)' calls a function)";
    }
    S.error(node->getLocation(), msg);
    return nullptr;
  } else if (!hidden) {
    enumTy = S.Ctx.lookupEnumType(node->getEnumName());
    if (enumTy &&
        !S.checkVariantNotAFunction(node->getEnumName(), node->getVariantName(),
                                    node->getLocation()))
      return nullptr;
  }
  if (!enumTy) {
    // `m::f` or `S::f`, an imported function or a `static fn` used as a
    // value: its function type.
    const std::string qualified =
        node->getEnumName() + names::kQualSep + node->getVariantName();
    if (!hidden && (!S.checkStaticMemberUse(qualified, node->getLocation()) ||
                    !S.checkUnambiguousImport(qualified, node->getLocation())))
      return nullptr;
    if (const FunctionSig *sig =
            hidden ? nullptr : S.lookupFunction(qualified)) {
      if (!S.checkFunctionValue(qualified, *sig, node->getLocation()) ||
          !S.inferResultOf(qualified, node->getLocation()))
        return nullptr;
      node->setFunctionRef(S.Ctx.intern(qualified));
      auto *fnt = S.functionTypeOf(*sig);
      node->setResolvedType(fnt);
      return fnt;
    }
    if (!hidden &&
        (S.FuncTemplates.count(qualified) || S.isGenericStatic(qualified))) {
      S.errorGenericFunctionValue(qualified, node->getLocation());
      return nullptr;
    }
    if (S.reportPrivateImport(qualified, node->getLocation()) ||
        S.reportPrivateImport(node->getEnumName(), node->getLocation()) ||
        S.isFailedImportUse(node->getEnumName()))
      return nullptr;
    if (S.ErroneousNames.count(node->getEnumName())) {
      ++S.SuppressedFollowOns; // a template refused where it is declared
      return nullptr;
    }
    // Under an import's qualifier, a value is one of the module's
    // functions.
    if (auto q = S.ImportQualifiers.find(node->getEnumName());
        !hidden && q != S.ImportQualifiers.end())
      S.error(node->getLocation(), "'" + qualified +
                                       "' is not a function of module '" +
                                       q->second.Module + "'");
    else
      S.error(node->getLocation(),
              "unknown enum type '" + node->getEnumName() + "'");
    return nullptr;
  }
  int64_t idx = enumTy->findVariant(node->getVariantName());
  if (idx < 0) {
    S.error(node->getLocation(), "enum '" + node->getEnumName() +
                                     "' has no variant '" +
                                     node->getVariantName() + "'");
    return nullptr;
  }
  // A variant with fields is made with them: `E::V(1, "a")`.
  if (const ast::StructType *p = enumTy->getPayload(static_cast<size_t>(idx))) {
    std::string fields;
    for (size_t i = 0; i < p->getNumFields(); ++i)
      fields += (i ? ", " : "") + p->getFieldName(i);
    S.error(node->getLocation(),
            "variant '" + node->getVariantName() + "' of enum '" +
                enumTy->getName() + "' has fields: write '" +
                S.adviceName(node->getEnumName()) + names::kQualSep +
                node->getVariantName() + "(" + fields + ")'");
    return nullptr;
  }
  node->setResolvedEnum(enumTy);
  node->setValue(idx);
  node->setResolvedType(enumTy);
  return enumTy;
}

ast::EnumType *Sema::ExprChecker::genericVariantEnum(
    ast::Expr *node, const std::string &tmplName, const std::string &variant,
    const std::vector<ast::Type *> &typeArgAnns, ast::Type *expected,
    std::optional<std::vector<ast::Type *>> *argTypes) {
  const ast::SourceLocation loc = node->getLocation();
  const ast::EnumDecl *tmpl = S.EnumTemplates.find(tmplName)->second;
  // The messages name it as the program spells it, not by another module's
  // hidden qualifier (a variant made in that module's template).
  const std::string shown = S.displayName(tmplName);
  const std::string spelled = shown + names::kQualSep + variant;
  // What their advice says to write, as code writes it.
  const std::string code = S.adviceName(tmplName);
  // Written: `Maybe<int>::Just(1)`.
  if (!typeArgAnns.empty()) {
    std::vector<ast::Type *> typeArgs;
    for (size_t i = 0; i < typeArgAnns.size(); ++i) {
      TypeContext what("type argument " + std::to_string(i + 1) + " of '" +
                       spelled + "'");
      what.setFunction(S.enclosingFunction());
      auto *t = S.resolveTypeArgument(typeArgAnns[i], loc, what);
      if (!t)
        return nullptr;
      typeArgs.push_back(t);
    }
    return S.instantiateEnum(tmplName, typeArgs, loc, node);
  }
  // The slot's: `m: Maybe<int> = Maybe::Nothing` (or a `Maybe<int>?`).
  if (auto *ot =
          expected ? ast::dyn_cast<ast::OptionalType>(expected) : nullptr)
    expected = ot->getInnerType();
  if (auto *et = expected ? ast::dyn_cast<ast::EnumType>(expected) : nullptr)
    if (const EnumInstantiationInfo *info = S.enumInstantiationInfo(et);
        info && info->Template == tmpl)
      return et;
  // Inferred from the fields: `Maybe::Just(1)` unifies the variant's field
  // types with the arguments' types, as a generic struct's constructor
  // does.
  const auto &variants = tmpl->getVariants();
  size_t idx = 0;
  while (idx < variants.size() && *variants[idx] != variant)
    ++idx;
  if (idx == variants.size()) {
    S.error(loc, "enum '" + shown + "' has no variant '" + variant + "'");
    return nullptr;
  }
  const auto &fields = tmpl->getPayload(idx);
  if (fields.empty()) {
    if (argTypes)
      S.error(loc, "variant '" + variant + "' of enum '" + shown +
                       "' has no fields: write '" + code + names::kQualSep +
                       variant + "' without arguments");
    else
      S.error(loc, "cannot infer the type arguments of generic enum '" + shown +
                       "' for '" + spelled + "': write them ('" + code +
                       "<...>" + names::kQualSep + variant +
                       "'), or give the value a type ('x: " + code +
                       "<...> = " + code + names::kQualSep + variant + "')");
    return nullptr;
  }
  // Named without its call (`Maybe::Just`): a variant with fields is made
  // with them, as a plain enum's is.
  if (!argTypes) {
    std::string fieldNames;
    for (size_t i = 0; i < fields.size(); ++i)
      fieldNames += (i ? ", " : "") + fields[i]->getName();
    S.error(loc, "variant '" + variant + "' of enum '" + shown +
                     "' has fields: write '" + code + names::kQualSep +
                     variant + "(" + fieldNames + ")'");
    return nullptr;
  }
  auto *call = ast::cast<ast::CallExpr>(node);
  const auto &args = call->getArguments();
  std::vector<ast::Type *> &tys = argTypes->emplace();
  bool ok = true;
  for (auto *a : args) {
    tys.push_back(visit(a));
    if (!tys.back())
      ok = false;
  }
  if (!ok)
    return nullptr;
  if (args.size() != fields.size()) {
    std::string list;
    for (size_t i = 0; i < fields.size(); ++i)
      list += (i ? ", " : "") + fields[i]->getName() + ": " +
              typeName(fields[i]->getType());
    S.error(loc, "variant '" + variant + "' of enum '" + shown + "' has " +
                     std::to_string(fields.size()) + " field(s) (" + list +
                     "), got " + std::to_string(args.size()) + " argument(s)");
    return nullptr;
  }
  // A field type of another module's template, as this context spells it.
  std::vector<ast::Type *> paramTypes;
  paramTypes.reserve(fields.size());
  for (auto *f : fields)
    paramTypes.push_back(
        S.foreignOrigin(tmpl)
            ? ast::ASTCloner(S.Ctx, {}, nullptr, /*foreign=*/true)
                  .cloneType(f->getType())
            : f->getType());
  std::vector<ast::Type *> typeArgs;
  if (!S.inferTypeArgs(
          tmplName, tmpl->getTypeParams(), paramTypes, tys, loc, typeArgs,
          code + "<...>" + names::kQualSep + variant + "(...)", nullptr,
          nullptr,
          S.inferenceForms(args, [](size_t) { return ast::ParamMode::Value; }),
          &args))
    return nullptr;
  return S.instantiateEnum(tmplName, typeArgs, loc);
}

ast::Type *
Sema::ExprChecker::checkVariantCall(ast::CallExpr *node, ast::EnumType *enumTy,
                                    const std::string &variant,
                                    const std::vector<ast::Type *> *argTypes) {
  // For the messages only: as the program spells it, not by another
  // module's hidden qualifier (a call in that module's template).
  const std::string callee = S.displayName(node->getCalleeName());
  int64_t idx = enumTy->findVariant(variant);
  if (idx < 0) {
    S.error(node->getLocation(), "enum '" + enumTy->getName() +
                                     "' has no variant '" + variant + "'");
    return nullptr;
  }
  ast::StructType *payload = enumTy->getPayload(static_cast<size_t>(idx));
  if (!payload) {
    S.error(node->getLocation(),
            "variant '" + variant + "' of enum '" + enumTy->getName() +
                "' has no fields: write '" +
                S.adviceName(node->getCalleeName()) + "' without arguments");
    return nullptr;
  }
  if (S.ErroneousClasses.count(payload->getName())) {
    ++S.SuppressedFollowOns; // its fields were reported
    return nullptr;
  }
  // The arguments are its fields, in order, as a struct's constructor
  // takes them (visited already when they gave its type arguments).
  const std::vector<ast::Type *> &fieldTys = payload->getElementTypes();
  const auto &args = node->getArguments();
  std::vector<ast::Type *> visited;
  if (!argTypes) {
    visited.reserve(args.size());
    for (size_t i = 0; i < args.size(); ++i)
      visited.push_back(
          visitExpecting(args[i], i < fieldTys.size() ? fieldTys[i] : nullptr));
    argTypes = &visited;
  }
  if (args.size() != fieldTys.size()) {
    std::string fields;
    for (size_t i = 0; i < payload->getNumFields(); ++i)
      fields += (i ? ", " : "") + payload->getFieldName(i) + ": " +
                typeName(fieldTys[i]);
    S.error(node->getLocation(),
            "variant '" + variant + "' of enum '" + enumTy->getName() +
                "' has " + std::to_string(fieldTys.size()) + " field(s) (" +
                fields + "), got " + std::to_string(args.size()) +
                " argument(s)");
    return nullptr;
  }
  bool ok = true;
  for (size_t i = 0; i < args.size(); ++i) {
    if (!(*argTypes)[i]) {
      ok = false;
      continue;
    }
    if (!S.checkAssignable(fieldTys[i], (*argTypes)[i], args[i]) &&
        !S.diagnoseOptionalNarrowing(args[i]->getLocation(), fieldTys[i],
                                     (*argTypes)[i])) {
      S.error(args[i]->getLocation(), "field '" + payload->getFieldName(i) +
                                          "' of '" + callee + "' has type '" +
                                          typeName(fieldTys[i]) + "', got '" +
                                          typeName((*argTypes)[i]) + "'");
      ok = false;
    }
  }
  // A `view` is never stored: the fields are values.
  if (!ok || !S.checkViewArgs({}, args, callee))
    return nullptr;
  // Each field owns what it is given (#369): its qualifier, and the copy
  // rule.
  for (size_t i = 0; i < args.size(); ++i)
    if (!S.checkQualifiedFlow(
            payload->findFieldQualifier(payload->getFieldName(i)), args[i],
            "field '" + payload->getFieldName(i) + "' of '" + callee + "'",
            args[i]->getLocation(), /*implicitMove=*/false,
            /*materialize=*/true, /*stored=*/true))
      ok = false;
  if (!ok)
    return nullptr;
  node->setVariant(enumTy, static_cast<size_t>(idx));
  node->setResolvedType(enumTy);
  return enumTy;
}

ast::Type *Sema::ExprChecker::visitUnaryExpr(ast::UnaryExpr *node) {
  ast::Expr *operand = node->getOperand();
  // The concurrency prototype: `await t` is the task's result, `move x`
  // x's value, which x no longer holds.
  if (node->getOpcode() == ast::UnaryOpcode::Await) {
    S.LiteralExpectation = nullptr;
    S.VariantExpectation = nullptr;
    // The future awaited (`await t`, `await move t`).  Where the `await`
    // is refused, it is its value after (noteAwaitRefused), never reported
    // again as a future.
    const ast::Expr *named = operand;
    if (const auto *mv = ast::dyn_cast<ast::UnaryExpr>(operand);
        mv && mv->getOpcode() == ast::UnaryOpcode::Move)
      named = mv->getOperand();
    if (!S.ParallelStack.empty()) {
      S.error(node->getLocation(),
              "'await' cannot be used in a 'parallel for' body");
      S.noteAwaitRefused(named);
      return nullptr;
    }
    if (S.LockDepth > 0) {
      S.error(node->getLocation(), "'await' cannot be used in a 'lock' "
                                   "block: the task would wait while it "
                                   "holds the lock");
      S.noteAwaitRefused(named);
      return nullptr;
    }
    if (S.CurrentClassCtx &&
        S.CurrentClassCtx->MethodName == names::kMethodDeinit) {
      S.error(node->getLocation(),
              std::string("'await' cannot be used in '__deinit__': ") +
                  (S.CurrentClassCtx->value()
                       ? "a value is destroyed where its storage ends"
                       : "an object is destroyed where its last reference "
                         "goes") +
                  ", which waits for no task");
      S.noteAwaitRefused(named);
      return nullptr;
    }
    // A task variable awaited in an operand that runs on some paths only
    // (`await t`, `await move t`) is left running on the others.
    if (const auto *task = ast::dyn_cast<ast::Identifier>(named);
        task && S.ConditionalOperand > 0 && !task->isFunctionRef()) {
      ast::Type *held = S.CurrentScope->lookup(task->getName());
      if (held && ast::isa<ast::TaskType>(held)) {
        S.error(node->getLocation(),
                "future '" + task->getName() +
                    "' would be awaited on some paths only: 'await' it "
                    "before the condition");
        S.noteFutureReported(task);
        return nullptr;
      }
    }
    // A future its `await` made its value is the value now.
    if (const auto *id = ast::dyn_cast<ast::Identifier>(operand);
        id && !id->isFunctionRef()) {
      if (ast::Type *held = S.CurrentScope->lookup(id->getName());
          held && ast::isa<ast::TaskType>(held) &&
          S.CurrentScope->findOwner(id->getName()) &&
          !S.checkNotAwaited(id->getName(), node->getLocation(), node))
        return nullptr;
    }
    const bool statement = std::exchange(S.AwaitStatement, nullptr) == node;
    const ast::Expr *savedOperand = std::exchange(S.AwaitOperand, operand);
    ast::Type *t = visit(operand);
    S.AwaitOperand = savedOperand;
    if (!t)
      return nullptr;
    auto *tt = ast::dyn_cast<ast::TaskType>(t);
    if (!tt) {
      S.error(node->getLocation(),
              "'await' takes a future (the result of calling an 'async "
              "fn'), "
              "not a '" +
                  typeName(t) + "'");
      return nullptr;
    }
    // Other tasks run while this one waits: what it borrowed `edit` from
    // storage it does not own may change under it.
    S.checkBorrowsAcrossWait(node);
    ast::Type *value = tt->getInnerType();
    if (auto *qt = ast::dyn_cast<ast::QualifiedType>(value))
      value = qt->getInnerType();
    // `await t` makes the future variable its value: what `t` reads after
    // is the value (visitIdentifier), and a second `await` is an error.  A
    // statement's keeps it there, as does one whose value is Copyable (its
    // value is a copy); any other gives the value on, which leaves `t` as a
    // move does.
    if (const auto *id = ast::dyn_cast<ast::Identifier>(operand);
        id && !id->isFunctionRef() && id->getName() != names::kSelf &&
        S.CurrentScope->findOwner(id->getName())) {
      if (!S.checkMovable(id->getName(), node->getLocation(), "await"))
        return nullptr;
      if (std::string why = S.viewedBy(id->getName()); !why.empty()) {
        S.error(node->getLocation(), why + "; it cannot be awaited");
        return nullptr;
      }
      const bool keeps = statement || S.isCopyable(value);
      S.MovedVars[S.varKey(id->getName())] = Sema::MovedState{
          node->getLocation(), false, keeps ? "await" : "await-out"};
      node->setAwaitStores(keeps);
    }
    return value;
  }
  if (node->getOpcode() == ast::UnaryOpcode::Move) {
    S.LiteralExpectation = nullptr;
    S.VariantExpectation = nullptr;
    return S.checkMove(node);
  }
  const bool negation = node->getOpcode() == ast::UnaryOpcode::Neg;
  // `-5` flowing into a sized numeric slot: the negated literal takes the
  // slot's type when it fits (`-128` fits an `i8`, `-1` no `u8`).
  if (ast::Type *target = std::exchange(S.LiteralExpectation, nullptr);
      target && negation) {
    if (auto *il = ast::dyn_cast<ast::IntegerLiteral>(operand)) {
      const auto [negative, magnitude] = literalMagnitude(il);
      ast::Type *ty =
          checkSizedLiteral(node, target, true, !negative, magnitude, 0.0);
      if (!ty)
        return nullptr;
      operand->setResolvedType(ty);
      return ty;
    }
    if (auto *fl = ast::dyn_cast<ast::FloatLiteral>(operand)) {
      ast::Type *ty =
          checkSizedLiteral(node, target, false, false, 0, -fl->getValue());
      if (!ty)
        return nullptr;
      operand->setResolvedType(ty);
      return ty;
    }
    // `-(-5)`: the inner negation takes the slot's type.
    S.LiteralExpectation = target;
  } else if (target && node->getOpcode() == ast::UnaryOpcode::BitNot) {
    // `~0x0F` in an unsigned slot (sizedLiteralTarget): the literal is
    // checked against the slot's type, and its complement is within that
    // type's width (docs/design/bitwise.md).
    S.LiteralExpectation = target;
  } else if (auto *il = ast::dyn_cast<ast::IntegerLiteral>(operand);
             il && negation && il->isAboveInt64Max()) {
    // No sized context: a literal above INT64_MAX is no `int`, INT64_MIN's
    // magnitude neither, which is written `-9223372036854775807 - 1`
    // (docs/design/bitwise.md).
    const bool int64Min =
        il->getUnsignedValue() == static_cast<uint64_t>(INT64_MAX) + 1;
    S.error(il->getLocation(),
            wideLiteralText(il->getUnsignedValue(),
                            int64Min ? "write the most negative 'int' as "
                                       "'-9223372036854775807 - 1'"
                                     : ""));
    return nullptr;
  }
  auto *operandTy = visit(node->getOperand());
  if (!operandTy)
    return nullptr;

  // No unary operator is defined on an optional value; point at `match`.
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(operandTy)) {
    S.errorOptionalUnwrap(node->getLocation(), ot);
    return nullptr;
  }

  if (!operandTy->hasUnaryOp(node->getOpcode())) {
    S.error(node->getLocation(),
            "unary '" + std::string(node->getOpcodeStr()) +
                "' is not defined for type '" + typeName(operandTy) + "'" +
                (node->getOpcode() == ast::UnaryOpcode::BitNot
                     ? complementHint(operandTy)
                     : ""));
    return nullptr;
  }

  switch (node->getOpcode()) {
  case ast::UnaryOpcode::Neg:
  case ast::UnaryOpcode::BitNot:
    return operandTy;
  case ast::UnaryOpcode::Not:
    return S.Ctx.getBoolTy();
  case ast::UnaryOpcode::Move:  // handled above
  case ast::UnaryOpcode::Await: // handled above
  case ast::UnaryOpcode::Count:
    break;
  }
  PAYKAN_UNREACHABLE("unknown UnaryOpcode");
}

void Sema::ExprChecker::typeChainBelow(ast::Expr *e) {
  ast::Expr *operand = ast::chainOperand(e);
  if (!operand || !ast::chainOperand(operand) || ChainTypes.count(operand))
    return;
  std::vector<ast::Expr *> links;
  for (ast::Expr *x = operand; ast::chainOperand(x); x = ast::chainOperand(x))
    links.push_back(x);
  // What the caller wants is of the chain's top, typed after these.
  const bool wanted = S.WantAtomicHandle;
  for (auto it = links.rbegin(); it != links.rend(); ++it) {
    // The link that takes this one: a method call on an `atomic` place
    // takes its handle (the prototype).
    ast::Expr *outer = std::next(it) == links.rend() ? e : *std::next(it);
    S.WantAtomicHandle =
        (ast::isa<ast::SubscriptExpr>(outer) && Sema::isPlaceChain(*it)) ||
        (ast::isa<ast::MethodCallExpr>(outer) && Sema::receiverTakesCell(*it));
    ChainTypes[*it] = visit(*it);
    S.WantAtomicHandle = false;
  }
  S.WantAtomicHandle = wanted;
}

// A call whose T only an `[atomic T; 2]` gives is so typed before the other
// operand of `==` or the other arm of a conditional, as `first<u8>(b)` is
// (#436): the arms are checked from the moves after the condition,
// whichever is typed first, and the moves in the operands of `==` in the
// order the operands run (MovesInRunOrder).
void Sema::inferableNames(ast::Type *t, StringSet &out) {
  if (!t)
    return;
  if (auto *ct = ast::dyn_cast<ast::ClassType>(t)) {
    out.insert(ct->getName());
  } else if (auto *at = ast::dyn_cast<ast::ArrayType>(t)) {
    inferableNames(at->getElementType(), out);
  } else if (auto *fa = ast::dyn_cast<ast::FixedArrayType>(t)) {
    inferableNames(fa->getElementType(), out);
  } else if (auto *qt = ast::dyn_cast<ast::QualifiedType>(t)) {
    inferableNames(qt->getInnerType(), out);
  } else if (auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
    inferableNames(rt->getSuccessType(), out);
  } else if (auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
    for (ast::Type *el : tt->getElementTypes())
      inferableNames(el, out);
  } else if (auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
    inferableNames(ot->getInnerType(), out);
  } else if (auto *ft = ast::dyn_cast<ast::FunctionType>(t)) {
    for (ast::Type *p : ft->getParamTypes())
      inferableNames(p, out);
    inferableNames(ft->getReturnType(), out);
  } else if (auto *gt = ast::dyn_cast<ast::GenericType>(t)) {
    for (ast::Type *arg : gt->getArgs())
      inferableNames(arg, out);
  }
}

bool Sema::inferableFrom(const std::vector<const std::string *> &params,
                         const std::vector<ast::Type *> &types) {
  StringSet named;
  for (ast::Type *t : types)
    inferableNames(t, named);
  return std::all_of(params.begin(), params.end(),
                     [&](const std::string *p) { return named.count(*p); });
}

/// Whether the literal @p e holds a `None` that its own type leaves untyped:
/// a tuple literal's element (`(None, 1)`), at any depth, or every element of
/// an array literal (`[None]`).
static bool holdsOpenNone(const ast::Expr *e) {
  const auto none = [](const ast::Expr *x) {
    return ast::isa<ast::NoneLiteral>(x);
  };
  if (const auto *tl = ast::dyn_cast<ast::TupleLiteralExpr>(e))
    return std::any_of(
        tl->getElements().begin(), tl->getElements().end(),
        [&](const ast::Expr *x) { return none(x) || holdsOpenNone(x); });
  if (const auto *al = ast::dyn_cast<ast::ArrayLiteralExpr>(e))
    return std::all_of(al->getElements().begin(), al->getElements().end(),
                       none) ||
           std::any_of(al->getElements().begin(), al->getElements().end(),
                       [](const ast::Expr *x) { return holdsOpenNone(x); });
  return false;
}

Sema::ExprChecker::OtherSide
Sema::ExprChecker::needsOtherSide(const ast::Expr *e) const {
  if (const auto *t = ast::dyn_cast<ast::TernaryExpr>(e))
    return std::min(needsOtherSide(t->getTrueExpr()),
                    needsOtherSide(t->getFalseExpr()));
  // A literal takes the other side's element types and forms (#368: `if c
  // then (1, Node(3)) else (2, s)` holds a `shared` element), and a number
  // literal its sized type (`if c then 5 else x` with `x: u8`).  One with a
  // `None` its own type leaves open has none without it (`if c then [(None,
  // 1)] else [(Base(), 3)]`).
  if (ast::isa<ast::TupleLiteralExpr>(e) ||
      ast::isa<ast::ArrayLiteralExpr>(e) || isNumericLiteral(e))
    return holdsOpenNone(e) ? OtherSide::Needed : OtherSide::Helps;
  if (const auto *ev = ast::dyn_cast<ast::EnumValueExpr>(e))
    return S.EnumTemplates.count(ev->getEnumName()) && !ev->hasTypeArgs()
               ? OtherSide::Needed
               : OtherSide::NotNeeded;
  const auto *call = ast::dyn_cast<ast::CallExpr>(e);
  if (!call || call->hasTypeArgs())
    return OtherSide::NotNeeded;
  const std::string &callee = call->getCalleeName();
  // `Point::none()`, `Box<int>::none()`: a generic `static fn` (#353),
  // whose own type parameters its parameters may leave open.
  if (const ast::FuncDecl *fn = S.genericStaticNamed(callee)) {
    std::vector<ast::Type *> paramTypes;
    for (const ast::Param &p : fn->getParams())
      paramTypes.push_back(p.ParamType);
    return inferableFrom(fn->getTypeParams(), paramTypes) ? OtherSide::NotNeeded
                                                          : OtherSide::Needed;
  }
  if (call->hasOwnerTypeArgs())
    return OtherSide::NotNeeded;
  // `none()`, `paired(1)`: a generic function's type parameters that its
  // parameters leave open come from the type its result flows into.
  if (auto fn = S.FuncTemplates.find(callee); fn != S.FuncTemplates.end()) {
    std::vector<ast::Type *> paramTypes;
    for (const ast::Param &p : fn->second->getParams())
      paramTypes.push_back(p.ParamType);
    return inferableFrom(fn->second->getTypeParams(), paramTypes)
               ? OtherSide::NotNeeded
               : OtherSide::Needed;
  }
  // `Maybe::Just(n)`: a generic enum's variant made with fields, which its
  // arguments are typed for without the other side's type.  It needs that
  // type when the fields leave a type parameter open (`Pair::Left(1)` of a
  // `Pair<A, B>`, `Result::Ok(1)`) or an argument needs it
  // (`Maybe::Just(Maybe::Nothing)`); otherwise it may infer them.
  const size_t sep = callee.rfind(names::kQualSep);
  if (sep == std::string::npos)
    return OtherSide::NotNeeded;
  auto tmpl = S.EnumTemplates.find(callee.substr(0, sep));
  if (tmpl == S.EnumTemplates.end())
    return OtherSide::NotNeeded;
  const ast::EnumDecl *ed = tmpl->second;
  const std::string_view variant = std::string_view(callee).substr(sep + 2);
  for (size_t v = 0; v < ed->getNumVariants(); ++v) {
    if (*ed->getVariants()[v] != variant)
      continue;
    std::vector<ast::Type *> fieldTypes;
    for (const ast::VarDecl *f : ed->getPayload(v))
      fieldTypes.push_back(f->getType());
    if (!inferableFrom(ed->getTypeParams(), fieldTypes))
      return OtherSide::Needed;
  }
  for (const ast::Expr *arg : call->getArguments())
    if (needsOtherSide(arg) == OtherSide::Needed)
      return OtherSide::Needed;
  return OtherSide::Helps;
}

ast::Type *Sema::ExprChecker::visitBinaryExpr(ast::BinaryExpr *node) {
  if (node->getOpcode() == ast::BinaryOpcode::Shl ||
      node->getOpcode() == ast::BinaryOpcode::Shr)
    return visitShift(node);
  // A numeric literal operand takes the other operand's sized type (`x + 1`
  // with `x: u8` adds two `u8`), so the non-literal operand is typed first,
  // and so is the operand of `==` or `!=` a generic enum's variant or a
  // generic function's call without type arguments takes them from
  // (`Maybe::Nothing == m`, `none() == s`; needsOtherSide).  The left
  // operand runs first all the same (docs/language/02-basics.md,
  // "Evaluation order"): a literal reads and moves nothing, and the moves
  // of the others are checked in the order they run (`Maybe::Just(move a)
  // == f(a)` reads a moved `a`).
  ast::Type *lhsTy = nullptr;
  ast::Type *rhsTy = nullptr;
  const bool equality = node->getOpcode() == ast::BinaryOpcode::Eq ||
                        node->getOpcode() == ast::BinaryOpcode::Ne;
  if (isNumericLiteral(node->getLHS()) && !isNumericLiteral(node->getRHS())) {
    rhsTy = visit(node->getRHS());
    lhsTy = visitOperand(node->getLHS(), rhsTy);
  } else if (equality &&
             needsOtherSide(node->getLHS()) > needsOtherSide(node->getRHS())) {
    Sema::MovesInRunOrder order(S, node->getLHS());
    rhsTy = visit(node->getRHS());
    order.typedSecond();
    lhsTy = visitOperand(node->getLHS(), rhsTy);
    order.finish();
  } else {
    lhsTy = visit(node->getLHS());
    const bool someOnly = node->getOpcode() == ast::BinaryOpcode::And ||
                          node->getOpcode() == ast::BinaryOpcode::Or;
    S.ConditionalOperand += someOnly;
    rhsTy = visitOperand(node->getRHS(), lhsTy);
    S.ConditionalOperand -= someOnly;
  }
  // No operator takes a mutex: what it compares, joins or computes is the
  // contents, reached in a `lock` block (`==` too, whose `equals` is the
  // contents' one).
  if (!S.checkNotMutex(node->getLHS(), node->getLocation()) ||
      !S.checkNotMutex(node->getRHS(), node->getLocation()))
    return nullptr;
  if (!lhsTy || !rhsTy)
    return nullptr;

  // No binary operator takes a cell as a cell: an operand of one is the
  // number it holds.  A place loads where it is typed; a cell that is no
  // place -- a `view atomic int` result -- loads here.
  const auto loadCellOperand = [&](ast::Expr *e, ast::Type *&ty) {
    if (auto *at = ast::dyn_cast<ast::AtomicType>(ty)) {
      e->setLoadsCell();
      ty = at->getInnerType();
    }
  };
  loadCellOperand(node->getLHS(), lhsTy);
  loadCellOperand(node->getRHS(), rhsTy);

  // Record operand types so the lowering can distinguish reference-typed
  // equality (lowered to a virtual `equals` call) from primitive/enum equality
  // without re-deriving the type.
  node->getLHS()->setResolvedType(lhsTy);
  node->getRHS()->setResolvedType(rhsTy);

  // `x == None`, `None != x` (#394): None is the absent value of the other
  // operand's optional, which only an optional has.
  if (const bool lhsNone = lhsTy == S.Ctx.getNoneTy();
      equality && (lhsNone || rhsTy == S.Ctx.getNoneTy())) {
    ast::Type *other = lhsNone ? rhsTy : lhsTy;
    if (!ast::isa<ast::OptionalType>(other)) {
      S.error(node->getLocation(),
              other == S.Ctx.getNoneTy()
                  ? std::string("cannot compare None with None: it is the "
                                "absent value of an optional, and neither "
                                "operand is one")
                  : "cannot compare '" + typeName(other) +
                        "' with None: only an optional is ever None");
      return nullptr;
    }
    S.giveNoneType(lhsNone ? node->getLHS() : node->getRHS(), other);
    return S.Ctx.getBoolTy();
  }

  // Optional operands (issue #5).  The only operators defined on a
  // `T?` are == and !=, in exactly two forms:
  //   x == None / None != x   — a test of absence, above (the lowering
  //                             never dispatches `equals` for this form);
  //   a == b, both optional   — both None: equal; one None: not equal;
  //                             otherwise the usual `equals` dispatch.
  // Anything else needs the value unwrapped with `match`.
  auto *lhsOpt = ast::dyn_cast<ast::OptionalType>(lhsTy);
  auto *rhsOpt = ast::dyn_cast<ast::OptionalType>(rhsTy);
  if (lhsOpt || rhsOpt) {
    bool isEquality = node->getOpcode() == ast::BinaryOpcode::Eq ||
                      node->getOpcode() == ast::BinaryOpcode::Ne;
    if (!isEquality) {
      S.errorOptionalUnwrap(node->getLocation(), lhsOpt ? lhsOpt : rhsOpt);
      return nullptr;
    }
    if (lhsOpt && rhsOpt) {
      ast::Type *li = lhsOpt->getInnerType();
      ast::Type *ri = rhsOpt->getInnerType();
      bool compatible = typesEqual(li, ri) || sameShapeOfParts(li, ri);
      if (!compatible) {
        auto *lc = ast::dyn_cast<ast::ClassType>(li);
        auto *rc = ast::dyn_cast<ast::ClassType>(ri);
        compatible = lc && rc && (lc->isSubtypeOf(rc) || rc->isSubtypeOf(lc));
      }
      if (!compatible) {
        S.error(node->getLocation(),
                "operands of '" + std::string(node->getOpcodeStr()) +
                    "' have mismatched types '" + typeName(lhsTy) + "' and '" +
                    typeName(rhsTy) + "'");
        return nullptr;
      }
      // Present, they compare as their values do.
      if (!S.checkEquatable(node, li))
        return nullptr;
      return S.Ctx.getBoolTy();
    }
    // Exactly one side is optional and the other is a present value.
    S.error(node->getLocation(),
            "cannot compare optional '" + typeName(lhsOpt ? lhsTy : rhsTy) +
                "' with non-optional '" + typeName(lhsOpt ? rhsTy : lhsTy) +
                "'; compare against None or unwrap it with match");
    return nullptr;
  }

  // `+` joins two strings: of a `Str` and another value with a text, the
  // error says how to make the other one a `Str`.
  auto concatHint = [&]() -> std::string {
    if (node->getOpcode() != ast::BinaryOpcode::Add ||
        (lhsTy == S.Ctx.getStrTy()) == (rhsTy == S.Ctx.getStrTy()))
      return {};
    ast::Type *other = lhsTy == S.Ctx.getStrTy() ? rhsTy : lhsTy;
    if (!S.hasText(other))
      return {};
    return " (convert the '" + typeName(other) + "' with 'Str(...)')";
  };
  // A result or a set value compares only with one of its own type, as its
  // parts do.
  if (ast::Type *t = nullptr; S.resultEquality(node, lhsTy, rhsTy, t))
    return S.checkEquatable(node, lhsTy) ? t : nullptr;
  if (!lhsTy->hasBinaryOp(node->getOpcode(), rhsTy)) {
    const bool bitwise = node->getOpcode() == ast::BinaryOpcode::BitAnd ||
                         node->getOpcode() == ast::BinaryOpcode::BitOr ||
                         node->getOpcode() == ast::BinaryOpcode::BitXor;
    // Two results or set values of one type have `==` and `!=` alone.
    const ast::BinaryOpcode op = node->getOpcode();
    const bool ordering =
        lhsTy == rhsTy &&
        (op == ast::BinaryOpcode::Lt || op == ast::BinaryOpcode::Gt ||
         op == ast::BinaryOpcode::Le || op == ast::BinaryOpcode::Ge);
    std::string orderHint;
    if (ordering && ast::isa<ast::FallibleType>(lhsTy))
      orderHint = " (a result has no order, only '==' and '!='; take its "
                  "value with 'match' to order it)";
    else if (ordering && ast::isa<ast::ErrorSetType>(lhsTy))
      orderHint = " (a set value has no order, only '==' and '!='; take its "
                  "member with 'match' to order it)";
    S.error(node->getLocation(),
            "operator '" + std::string(node->getOpcodeStr()) +
                "' is not defined for types '" + typeName(lhsTy) + "' and '" +
                typeName(rhsTy) + "'" +
                (bitwise              ? bitwiseHint(node, lhsTy, rhsTy)
                 : !orderHint.empty() ? orderHint
                                      : concatHint()));
    return nullptr;
  }

  // Two numeric operands have one type; the one promotion is `int` with
  // `float` (docs/design/sized-types.md).
  auto *lhsBT = ast::dyn_cast<ast::BuiltinType>(lhsTy);
  auto *rhsBT = ast::dyn_cast<ast::BuiltinType>(rhsTy);
  const bool numericPair =
      lhsBT && rhsBT && lhsBT->isNumeric() && rhsBT->isNumeric();
  ast::Type *promoted = S.promotedOperandType(lhsTy, rhsTy);
  if (numericPair && lhsTy != rhsTy && !promoted) {
    S.error(node->getLocation(),
            "operator '" + std::string(node->getOpcodeStr()) +
                "' is not defined for types '" + typeName(lhsTy) + "' and '" +
                typeName(rhsTy) +
                "' (the operands must have one type: convert one with '" +
                typeName(lhsTy) + "(...)' or '" + typeName(rhsTy) + "(...)')");
    return nullptr;
  }

  // A comparison takes two operands of one type (types are canonical, so
  // `(int, Str) == (int, Str)` unifies while `(int, Str) == (Str, int)`
  // stays an error), or `int` with `float`, compared as floats (`2 ==
  // 2.0`), and equality two classes one of which is the other's subclass.
  // Not two tuples whose elements differ so (`(1, 2) == (1, 2.0)`), nor a
  // char with a number, for `<` as for `==` (`c < 100`).
  const ast::BinaryOpcode op = node->getOpcode();
  const bool comparison =
      op == ast::BinaryOpcode::Lt || op == ast::BinaryOpcode::Gt ||
      op == ast::BinaryOpcode::Le || op == ast::BinaryOpcode::Ge || equality;
  // Values whose parts differ only in their forms compare as their parts
  // do (#368: `(1, s) == (1, Node(1))`): a comparison only reads them.
  if (comparison && !typesEqual(lhsTy, rhsTy) && !promoted &&
      !sameShapeOfParts(lhsTy, rhsTy)) {
    auto *lhsCT = ast::dyn_cast<ast::ClassType>(lhsTy);
    auto *rhsCT = ast::dyn_cast<ast::ClassType>(rhsTy);
    if (!equality || !lhsCT || !rhsCT ||
        (!lhsCT->isSubtypeOf(rhsCT) && !rhsCT->isSubtypeOf(lhsCT))) {
      S.error(node->getLocation(),
              "operands of '" + std::string(node->getOpcodeStr()) +
                  "' have mismatched types '" + typeName(lhsTy) + "' and '" +
                  typeName(rhsTy) + "'");
      return nullptr;
    }
  }
  // `==` and `!=` are Equatable's (docs/language/06-traits.md).
  if (equality && !S.checkEquatable(node, promoted ? promoted : lhsTy))
    return nullptr;

  switch (node->getOpcode()) {
  // Arithmetic: result is float if either operand is float, else int.
  case ast::BinaryOpcode::Add:
    // String concatenation: String + String -> String.
    if (lhsTy == S.Ctx.getStrTy() && rhsTy == S.Ctx.getStrTy())
      return S.Ctx.getStrTy();
    // `+` is both Str's and the numbers', but never between them.
    if (lhsTy == S.Ctx.getStrTy() || rhsTy == S.Ctx.getStrTy()) {
      S.error(node->getLocation(), "operator '+' is not defined for types '" +
                                       typeName(lhsTy) + "' and '" +
                                       typeName(rhsTy) + "'" + concatHint());
      return nullptr;
    }
    [[fallthrough]];
  case ast::BinaryOpcode::Sub:
  case ast::BinaryOpcode::Mul:
  case ast::BinaryOpcode::Div:
  case ast::BinaryOpcode::Mod:
    // One numeric type gives that type; `int` with `float` gives `float`.
    return promoted ? promoted : lhsTy;

  // Relational / Equality: result is bool.
  case ast::BinaryOpcode::Lt:
  case ast::BinaryOpcode::Gt:
  case ast::BinaryOpcode::Le:
  case ast::BinaryOpcode::Ge:
  case ast::BinaryOpcode::Eq:
  case ast::BinaryOpcode::Ne:
    return S.Ctx.getBoolTy();

  // Logical: both operands must be bool, result is bool.
  case ast::BinaryOpcode::And:
  case ast::BinaryOpcode::Or:
    if (lhsTy != S.Ctx.getBoolTy()) {
      S.error(node->getLHS()->getLocation(),
              "left operand of '" + std::string(node->getOpcodeStr()) +
                  "' must be 'bool', got '" + typeName(lhsTy) + "'");
      return nullptr;
    }
    if (rhsTy != S.Ctx.getBoolTy()) {
      S.error(node->getRHS()->getLocation(),
              "right operand of '" + std::string(node->getOpcodeStr()) +
                  "' must be 'bool', got '" + typeName(rhsTy) + "'");
      return nullptr;
    }
    return S.Ctx.getBoolTy();

  // Bitwise: the operands' one type (docs/design/bitwise.md).
  case ast::BinaryOpcode::BitAnd:
  case ast::BinaryOpcode::BitOr:
  case ast::BinaryOpcode::BitXor:
    return lhsTy;
  case ast::BinaryOpcode::Shl: // visitShift's
  case ast::BinaryOpcode::Shr:
  case ast::BinaryOpcode::Count:
    break;
  }
  PAYKAN_UNREACHABLE("unknown BinaryOpcode");
}

ast::Type *Sema::ExprChecker::visitShift(ast::BinaryExpr *node) {
  // The value is typed first and takes no type from the count, so a
  // literal value is an `int`; a literal count is an `unsigned` when the
  // value is unsigned (`x << 3`, `x << ~0`).  The count may have any
  // unsigned type, of any width: the one-type rule does not apply, and the
  // result has the value's type (docs/design/bitwise.md, "Shifts").
  ast::Expr *value = node->getLHS();
  ast::Expr *count = node->getRHS();
  ast::Type *lhsTy = visit(value);
  if (!lhsTy)
    return nullptr;
  const auto *valueBT = ast::dyn_cast<ast::BuiltinType>(lhsTy);
  ast::Type *rhsTy =
      valueBT && valueBT->isUnsigned() && isNumericLiteral(count)
          ? visitExpecting(count, S.Ctx.getBuiltinType(ast::BuiltinType::U64))
          : visit(count);
  if (!rhsTy)
    return nullptr;
  value->setResolvedType(lhsTy);
  count->setResolvedType(rhsTy);

  // As for any operator but `==` and `!=`: an optional is unwrapped first.
  auto *lhsOpt = ast::dyn_cast<ast::OptionalType>(lhsTy);
  if (auto *opt = lhsOpt ? lhsOpt : ast::dyn_cast<ast::OptionalType>(rhsTy)) {
    S.errorOptionalUnwrap(node->getLocation(), opt);
    return nullptr;
  }
  if (!lhsTy->hasBinaryOp(node->getOpcode(), rhsTy)) {
    S.error(node->getLocation(),
            "operator '" + std::string(node->getOpcodeStr()) +
                "' is not defined for types '" + typeName(lhsTy) + "' and '" +
                typeName(rhsTy) + "'" + bitwiseHint(node, lhsTy, rhsTy));
    return nullptr;
  }

  // A literal count at or above the width is valid and always gives 0:
  // a warning, once per place though several instantiations of a generic
  // body reach it.
  if (const auto *lit = ast::dyn_cast<ast::IntegerLiteral>(count)) {
    const uint64_t n = literalMagnitude(lit).second;
    const unsigned width = ast::BuiltinType::integerBits(
        ast::cast<ast::BuiltinType>(lhsTy)->getTypeKind());
    const ast::SourceLocation loc = count->getLocation();
    if (n >= width && S.WarnedShiftCounts
                          .insert({S.Diags.getSourceName(), loc.getLineStart(),
                                   loc.getColumnStart()})
                          .second)
      S.warning(loc, "the shift count " + std::to_string(n) +
                         " is not less than the width of '" + typeName(lhsTy) +
                         "' (" + std::to_string(width) +
                         " bits): the result is always 0");
  }
  return lhsTy;
}

ast::Type *Sema::ExprChecker::visitCallExpr(ast::CallExpr *node) {
  ast::Type *expected = std::exchange(S.VariantExpectation, nullptr);
  // A call nested in an argument recurses through this frame, which holds
  // only what typing the arguments takes: the rest of the check is in frames
  // of its own (checkCallBeforeArgs, checkCallAfterArgs), not on the stack
  // a level per call (nesting at the limit fits a quarter of it).
  std::vector<ast::Type *> expectedArgs;
  bool inferred = false;
  if (std::optional<ast::Type *> settled =
          checkCallBeforeArgs(node, expected, expectedArgs, inferred))
    return *settled;
  std::vector<ast::Type *> argTypes;
  for (size_t i = 0; i < node->getNumArguments(); ++i) {
    // An `atomic` parameter takes an `atomic` place's handle (the
    // prototype); any other value makes a new cell (checkAssignable).
    S.WantAtomicHandle = i < expectedArgs.size() &&
                         Sema::cellSlot(expectedArgs[i]) &&
                         Sema::isPlaceChain(node->getArguments()[i]);
    // A generic call's parameters are not known here, so a place gives its
    // cell, once: inference takes what it holds, or the cell where the
    // slot or another argument says so, and the instance's parameter then
    // keeps the handle or reads the number (inferTypeArgs,
    // checkCallAfterArgs, #435).  `move c` hands the cell over, the only
    // thing a `move` of one can mean (`_set(b, i, move v)` of a
    // `Buffer<atomic int>` is `_set<atomic int>`).  A conversion reads it.
    if (inferred && (Sema::movesPlace(node->getArguments()[i]) ||
                     (!S.isConversionTarget(node->getCalleeName()) &&
                      Sema::isPlaceChain(node->getArguments()[i]))))
      S.WantAtomicHandle = true;
    // A literal for a generic parameter with borrowed elements takes their
    // modes from it (its types are the inference's).
    if (inferred && i >= expectedArgs.size() &&
        (ast::isa<ast::ArrayLiteralExpr>(node->getArguments()[i]) ||
         ast::isa<ast::TupleLiteralExpr>(node->getArguments()[i])))
      S.LiteralModes = S.templateParamModes(node->getCalleeName(), i);
    auto *ty =
        visitExpecting(node->getArguments()[i],
                       i < expectedArgs.size() ? expectedArgs[i] : nullptr);
    S.LiteralModes = nullptr;
    S.WantAtomicHandle = false;
    // `Str(x)` of a mutex is its contents' text.
    if (node->getCalleeName() == S.Ctx.getStrTy()->getName() &&
        !S.checkNotMutex(node->getArguments()[i], node->getLocation()))
      return nullptr;
    argTypes.push_back(ty);
  }
  return checkCallAfterArgs(node, expected, argTypes, inferred);
}

std::optional<ast::Type *>
Sema::ExprChecker::checkCallBeforeArgs(ast::CallExpr *node, ast::Type *expected,
                                       std::vector<ast::Type *> &expectedArgs,
                                       bool &inferred) {
  // `Self(...)` and `Self::f(...)` in a method or a `static fn`: its type's
  // constructor and its `static fn` or variant.
  if (const std::string *spelled = S.spellSelf(node->getCalleeName()))
    node->setCalleeName(*spelled);
  // In another module's template, a name of this file's is none, as in the
  // module (a local's is the local): its arguments are checked, and then
  // it is an undeclared one (checkCallAfterArgs).
  if (S.hiddenFromTemplate(node->getCalleeName()) &&
      !S.CurrentScope->lookup(node->getCalleeName()))
    return std::nullopt;
  // `lib::Node::mk` of two modules (#529).
  if (!S.checkUnambiguousImport(node->getCalleeName(), node->getLocation()))
    return nullptr;
  // `E::V(a, b)`: an enum's variant, made with its fields; `G<int>::V(a)`
  // or `G::V(a)` a generic enum's.
  if (const std::string &callee = node->getCalleeName();
      callee.find(names::kQualSep) != std::string::npos) {
    const size_t sep = callee.rfind(names::kQualSep);
    const std::string owner = callee.substr(0, sep);
    const std::string variant =
        callee.substr(sep + std::string_view(names::kQualSep).size());
    if (!S.checkVariantNotAFunction(owner, variant, node->getLocation()))
      return nullptr;
    // A `static fn` of an enum is the function `E::name` (#578), which a
    // variant is written like; the two cannot share a name, so the variant
    // comes first and a name that is none is the function.
    const bool enumStatic = S.lookupFunction(callee) ||
                            S.isGenericStatic(callee) ||
                            S.enumTemplateStatic(owner, variant);
    if (auto *et = S.Ctx.lookupEnumType(owner);
        et && !(enumStatic && et->findVariant(variant) < 0)) {
      if (!node->hasTypeArgs() && !node->hasOwnerTypeArgs())
        return checkVariantCall(node, et, variant);
      S.error(node->getLocation(), "'" + owner +
                                       "' is not a generic enum and takes no "
                                       "type arguments");
      return nullptr;
    }
    if (S.EnumTemplates.count(owner) && !enumStatic) {
      // The enum's arguments go after the enum (`Maybe<int>::Just(1)`), as
      // an owner's do (#353): a variant has none of its own.  A name that is
      // no variant is said to be none, as without them.
      const ast::EnumDecl *tmpl = S.EnumTemplates[owner];
      const auto &variants = tmpl->getVariants();
      const auto at =
          std::find_if(variants.begin(), variants.end(),
                       [&](const std::string *v) { return *v == variant; });
      if (node->hasTypeArgs() && at != variants.end()) {
        // (One without fields is written without a call.)
        const char *call =
            tmpl->getPayload(at - variants.begin()).empty() ? "" : "(...)";
        if (!node->hasOwnerTypeArgs()) {
          S.error(node->getLocation(),
                  "'" + S.displayName(callee) +
                      "' is a variant of the generic enum '" +
                      S.displayName(owner) + "': write '" +
                      S.adviceName(owner) + "<...>::" + variant + call +
                      "' with its type arguments");
          return nullptr;
        }
        const ast::ASTNode *outer = std::exchange(S.OwnerListOf, node);
        ast::EnumType *et = genericVariantEnum(
            node, owner, variant, node->getOwnerTypeArgs(), expected, nullptr);
        S.OwnerListOf = outer;
        if (et)
          S.error(node->getLocation(),
                  "'" + S.displayName(typeName(et)) + names::kQualSep +
                      variant +
                      "' is a variant, which takes no type arguments of its " +
                      "own: write '" + S.adviceName(typeName(et)) +
                      names::kQualSep + variant + call + "'");
        return nullptr;
      }
      std::optional<std::vector<ast::Type *>> argTypes;
      const ast::ASTNode *outer = std::exchange(S.OwnerListOf, node);
      ast::EnumType *et = genericVariantEnum(
          node, owner, variant, node->getOwnerTypeArgs(), expected, &argTypes);
      S.OwnerListOf = outer;
      if (!et)
        return nullptr;
      return checkVariantCall(node, et, variant,
                              argTypes ? &*argTypes : nullptr);
    }
  }
  // `C::__m(...)`: a private static method is its type's own.
  if (!S.checkStaticMemberUse(node->getCalleeName(), node->getLocation()))
    return nullptr;
  // A call through a function value (`f(1)` with `f: (int) -> int`): the
  // variable, which shadows a function of the same name, is read as any
  // other (its liveness, borrows and capture checked), then called.
  if (ast::Type *varTy = S.CurrentScope->lookup(node->getCalleeName());
      varTy && !node->hasTypeArgs()) {
    const std::string &name = node->getCalleeName();
    S.checkNotBorrowed(name, node->getLocation());
    varTy = S.checkIdentLive(name, node->getLocation());
    if (!varTy)
      return nullptr;
    // Not after a `move` of it, as any other read of the variable is: a
    // function value is copied, so the call runs, but the variable is
    // spent (`takeF(move f); f();`).
    if (!S.checkNotMoved(name, node->getLocation(), node))
      return nullptr;
    if (!S.LambdaStack.empty() &&
        !S.captureVariable(name, varTy, S.CurrentScope->findOwner(name),
                           node->getLocation()))
      return nullptr;
    if (auto *ot = ast::dyn_cast<ast::OptionalType>(varTy)) {
      S.errorOptionalUnwrap(node->getLocation(), ot);
      return nullptr;
    }
    auto *fnt = ast::dyn_cast<ast::FunctionType>(varTy);
    if (!fnt) {
      S.error(node->getLocation(), "'" + name + "' has type '" +
                                       typeName(varTy) +
                                       "', which is not a function type; it "
                                       "cannot be called");
      return nullptr;
    }
    ast::Type *ret =
        S.checkFunctionValueCall(fnt, node->getArguments(), name, node);
    if (!ret)
      return nullptr;
    node->setCalleeIsValue(true);
    node->setResolvedType(ret);
    return ret;
  }

  // Type-check all arguments first.  A plain call to a known function gives
  // each argument its parameter's type as the expected type (a generic call
  // infers from the arguments, so they come first there).
  const FunctionSig *known = nullptr;
  // Explicit type arguments (`Box<int>(...)`) need no argument types: the
  // instance is known first, and so are its parameters.
  // A generic `static fn` (#353) is one once its own are written, and a
  // template's owner's too; the owner's alone leave them to the arguments,
  // and its own alone leave the owner's (#479).
  const bool genericStatic = S.isGenericStatic(node->getCalleeName());
  const bool templateStatic = S.isTemplateStatic(node->getCalleeName());
  const bool explicitInstance =
      !S.isConversionTarget(node->getCalleeName()) &&
      ((node->hasTypeArgs() && S.isTemplate(node->getCalleeName())) ||
       (genericStatic ? node->hasTypeArgs() &&
                            (!templateStatic || node->hasOwnerTypeArgs())
                      : (node->hasTypeArgs() || node->hasOwnerTypeArgs()) &&
                            templateStatic));
  if (std::vector<ast::Type *> none;
      explicitInstance && !S.resolveGenericCall(node, none))
    return nullptr;
  // A conversion's argument flows into no one type (`Str(x)` takes any
  // `Showable`), so it gives none to a generic call in it (#435): the `Str`
  // constructor's parameter is no expected type.
  if (explicitInstance ||
      (!node->hasTypeArgs() && !S.isTemplate(node->getCalleeName()) &&
       !S.isConversionTarget(node->getCalleeName())))
    if (const auto *sig = S.lookupFunction(node->getCalleeName());
        sig && sig->ParamTypes.size() == node->getNumArguments())
      known = sig;
  // `unsigned(0xFFFF_FFFF_FFFF_FFFF)`, `Str(0x8000_0000_0000_0000)`: an
  // inferred conversion of a literal above INT64_MAX converts it as the
  // `unsigned` it is (docs/design/bitwise.md).
  const auto *wide =
      !node->hasTypeArgs() && node->getNumArguments() == 1 &&
              S.isConversionTarget(node->getCalleeName())
          ? ast::dyn_cast<ast::IntegerLiteral>(node->getArguments()[0])
          : nullptr;
  if (wide && wide->isAboveInt64Max())
    expectedArgs = {S.Ctx.getBuiltinType(ast::BuiltinType::U64)};
  else if (known)
    expectedArgs = known->ParamTypes;
  // `Str<u16>(3)`: the argument of an explicit conversion flows into the
  // written source type, so a literal takes that sized type.
  else if (node->hasTypeArgs() && node->getTypeArgs().size() == 1 &&
           S.isConversionTarget(node->getCalleeName()) &&
           ast::isa<ast::BuiltinType>(node->getTypeArgs()[0]))
    expectedArgs = {node->getTypeArgs()[0]};
  // `__super__(...)`: the superclass `__init__`'s parameters (checked below).
  else if (node->getCalleeName() == names::kMethodSuper && S.CurrentClassCtx &&
           S.CurrentClassCtx->ClassType)
    if (auto *sc = S.CurrentClassCtx->ClassType->getSuperClass();
        sc && !S.isErroneousClass(sc))
      if (auto *init = sc->findMethod(names::kMethodInit);
          init && init->getParamTypes().size() == node->getNumArguments())
        expectedArgs = init->getParamTypes();
  // A generic call whose type arguments are inferred (below) types its
  // arguments before its instance, and so its parameters, are known: a
  // place gives its cell there, which the inference reads or keeps
  // (inferTypeArgs).
  inferred = !explicitInstance &&
             (node->hasTypeArgs() || node->hasOwnerTypeArgs() ||
              genericStatic || S.isTemplate(node->getCalleeName()) ||
              S.isTemplateStatic(node->getCalleeName()));
  // A lambda passed as a function type is that type (rule 1's reason).
  if (known)
    S.noteLambdaArgs(node, known, expectedArgs);
  return std::nullopt;
}

ast::Type *
Sema::ExprChecker::checkCallAfterArgs(ast::CallExpr *node, ast::Type *expected,
                                      std::vector<ast::Type *> &argTypes,
                                      bool inferred) {
  if (const std::string &callee = node->getCalleeName();
      S.hiddenFromTemplate(callee)) {
    // (As resolveGenericCall reports one with type arguments.)
    const bool generic = node->hasTypeArgs() || node->hasOwnerTypeArgs();
    const size_t sep = callee.rfind(names::kQualSep);
    if (!S.reportPrivateImport(callee, node->getLocation()) &&
        !(generic && sep != std::string::npos &&
          S.reportPrivateImport(callee.substr(0, sep), node->getLocation())))
      S.error(node->getLocation(),
              std::string(generic ? "call to undeclared generic function or "
                                    "class '"
                                  : "call to undeclared function '") +
                  callee + "'");
    return nullptr;
  }
  // -- __super__(args): superclass initializer call
  if (node->getCalleeName() == names::kMethodSuper) {
    if (!S.CurrentClassCtx ||
        S.CurrentClassCtx->MethodName != names::kMethodInit) {
      S.error(node->getLocation(), std::string("'") + names::kMethodSuper +
                                       "' can only be called inside '" +
                                       names::kMethodInit + "'");
      return nullptr;
    }
    if (!S.CurrentClassCtx->ClassType) {
      ast::Type *owner = S.CurrentClassCtx->value();
      const std::string kind = Sema::typeKindWord(owner);
      S.error(node->getLocation(),
              std::string("'") + names::kMethodSuper + "' called in " + kind +
                  " '" + typeName(owner) + "', which has no superclass (a " +
                  kind + " does not inherit)");
      return nullptr;
    }
    auto *superClass = S.CurrentClassCtx->ClassType->getSuperClass();
    if (superClass && S.isErroneousClass(superClass)) {
      ++S.SuppressedFollowOns; // its initializer may be missing
      return nullptr;
    }
    if (!superClass || superClass == S.Ctx.getObjTy()) {
      S.error(node->getLocation(), std::string("'") + names::kMethodSuper +
                                       "' called in class '" +
                                       S.CurrentClassCtx->ClassType->getName() +
                                       "' which has no explicit superclass");
      return nullptr;
    }
    // It assigns the superclass's fields, which are unassigned only before
    // anything else has run: a second call would store over the first's.
    if (node != S.CurrentClassCtx->FrontSuperCall) {
      S.error(node->getLocation(), std::string("'") + names::kMethodSuper +
                                       "' may be called only once, as the "
                                       "first statement of '" +
                                       names::kMethodInit + "'");
      return nullptr;
    }
    auto *superInit = superClass->findMethod(names::kMethodInit);
    // A superclass whose initializer is `___init__` is extended by its
    // module only.
    if (!S.checkConstructible(superClass->getName(), superClass->getName(),
                              superInit, "extended", node->getLocation()))
      return nullptr;
    std::vector<ast::Type *> expectedParams;
    if (superInit)
      expectedParams = superInit->getParamTypes();
    if (argTypes.size() != expectedParams.size()) {
      S.error(node->getLocation(),
              std::string("'") + names::kMethodSuper + "' expects " +
                  std::to_string(expectedParams.size()) + " argument(s), got " +
                  std::to_string(argTypes.size()));
    } else {
      for (size_t i = 0; i < argTypes.size(); ++i) {
        if (!argTypes[i])
          continue;
        auto *argExpr = node->getArguments()[i];
        if (!S.checkAssignable(expectedParams[i], argTypes[i], argExpr) &&
            !S.diagnoseOptionalNarrowing(argExpr->getLocation(),
                                         expectedParams[i], argTypes[i]))
          S.error(argExpr->getLocation(),
                  "argument " + std::to_string(i + 1) + " of '" +
                      names::kMethodSuper + "' has type '" +
                      typeName(argTypes[i]) + "', expected '" +
                      typeName(expectedParams[i]) + "'" +
                      sliceArgNote(expectedParams[i], argTypes[i]));
      }
    }
    if (superInit && argTypes.size() == expectedParams.size()) {
      // A by-value parameter owns what it is given: the copy rule (#369).
      for (size_t i = 0; i < argTypes.size(); ++i)
        if (argTypes[i] &&
            superInit->getParamModes().mode(i) == ast::ParamMode::Value &&
            ast::holdsBorrow(expectedParams[i]))
          S.checkPassedOn(node->getArguments()[i]);
        else if (argTypes[i] &&
                 superInit->getParamModes().mode(i) == ast::ParamMode::Value)
          S.checkQualifiedFlow(superInit->getParamQual(i),
                               node->getArguments()[i],
                               "parameter " + std::to_string(i + 1) + " of '" +
                                   names::kMethodSuper + "'",
                               node->getArguments()[i]->getLocation());
      S.checkInoutArgs(node, superInit->getParamModes(), expectedParams,
                       node->getArguments(), names::kMethodSuper);
      S.checkViewArgs(superInit->getParamModes(), node->getArguments(),
                      names::kMethodSuper);
    }
    return S.Ctx.getVoidTy();
  }

  // -- Conversion constructor: Target<Source>(value) (#64)
  if (node->hasTypeArgs() && S.isConversionTarget(node->getCalleeName()))
    return S.checkConversion(node, argTypes);

  // -- Inferred conversion: Target(value) picks Target<typeof value> (#88)
  // `Str(s)` with a `Str` is the `Str` constructor, not a conversion.
  if (!node->hasTypeArgs() && S.isConversionTarget(node->getCalleeName()) &&
      !S.isStrConstruction(node, argTypes))
    return S.inferConversion(node, argTypes);

  // -- Generic call: instantiate the template and rebind the callee
  if (inferred) {
    for (auto *ty : argTypes)
      if (!ty)
        return nullptr; // argument errors already reported; cannot infer
    if (!S.resolveGenericCall(node, argTypes, expected))
      return nullptr;
    // A place gave its cell for the inference: an `atomic` parameter of
    // the instance keeps it, any other reads the number it holds.
    if (const FunctionSig *made = S.lookupFunction(node->getCalleeName()))
      for (size_t i = 0; i < argTypes.size() && i < made->ParamTypes.size();
           ++i) {
        ast::Expr *arg = node->getArguments()[i];
        if (auto *at = ast::dyn_cast<ast::AtomicType>(argTypes[i]);
            at && !Sema::cellSlot(made->ParamTypes[i]) &&
            Sema::isPlaceChain(arg)) {
          // A place's cell, given for the inference, to a parameter that
          // wants a value: the number it holds goes in, as in a call that
          // is not generic.  (It is typed once, and read where it stands.)
          argTypes[i] = S.readCellArg(arg, at);
          if (!argTypes[i])
            return nullptr;
        }
      }
  } else if (S.CurrentTypeParams &&
             S.CurrentTypeParams->count(node->getCalleeName())) {
    S.error(node->getLocation(),
            "type parameter '" + node->getCalleeName() +
                "' cannot be used as a value (a type parameter cannot be "
                "constructed)");
    return nullptr;
  }

  const auto *sig = S.lookupFunction(node->getCalleeName());
  if (sig && !S.inferResultOf(node->getCalleeName(), node->getLocation()))
    return nullptr;
  // A call by the name of a rejected declaration, or to the constructor of
  // an erroneous class, was already reported at the declaration.  (A builtin
  // keeps its name, and its calls are checked as usual.)
  if (S.ErroneousNames.count(S.functionKey(node->getCalleeName())) &&
      !(sig && sig->IsBuiltin)) {
    ++S.SuppressedFollowOns;
    return sig ? sig->ReturnType : nullptr;
  }
  if (sig && !sig->IsBuiltin)
    if (auto *ct = S.Ctx.lookupClassType(node->getCalleeName());
        ct && S.isErroneousClass(ct)) {
      // Its signature may be incomplete: check no arguments, but keep the
      // class type flowing so its uses are not reported either.
      node->setResolvedType(sig->ReturnType);
      ++S.SuppressedFollowOns;
      return sig->ReturnType;
    }
  if (!sig) {
    // A struct whose declaration was rejected has no constructor: the
    // declaration's error is the one to report, and the struct's type
    // keeps flowing (its field accesses are follow-ons too).
    if (auto *st = S.Ctx.lookupStructType(node->getCalleeName());
        st && S.ErroneousClasses.count(st->getName())) {
      ++S.SuppressedFollowOns;
      node->setResolvedType(st);
      return st;
    }
    if (S.reportPrivateImport(node->getCalleeName(), node->getLocation()))
      return nullptr;
    // `m::E::V(x)` names a variant of an enum of the failed module `m`.
    const std::string &callee = node->getCalleeName();
    // `Obj()` (#394): the root of the hierarchy has no object of its own.
    if (callee == names::kObj) {
      S.error(node->getLocation(),
              "cannot make an 'Obj': it is the root of the class hierarchy, "
              "and every object is one of a class");
      return nullptr;
    }
    const auto sep = callee.rfind(names::kQualSep);
    // `E::One(1)` of a template refused where it is declared.
    if (sep != std::string::npos &&
        S.ErroneousNames.count(callee.substr(0, sep))) {
      ++S.SuppressedFollowOns;
      return nullptr;
    }
    if (!S.isFailedImportUse(callee) && !S.isImportClashUse(callee) &&
        (sep == std::string::npos ||
         !S.isFailedImportUse(callee.substr(0, sep))) &&
        !S.reportNoStatic(callee, node->getLocation()))
      S.error(node->getLocation(),
              "call to undeclared function '" + S.displayName(callee) + "'");
    return nullptr;
  }

  // Record "class A constructs class B" edges for instantiation ordering.
  if (S.CurrentClassCtx && S.CurrentClassCtx->ClassType &&
      S.Ctx.lookupClassType(node->getCalleeName()))
    S.ConstructsEdges[S.CurrentClassCtx->ClassType->getName()].insert(
        node->getCalleeName());

  // A type whose initializer is `___init__` is constructed by its module.
  // An abstract class is never constructed (every construction is a call by
  // its name: a constructor is not a function value); the arguments are
  // still checked.
  if (auto *ct = S.Ctx.lookupClassType(node->getCalleeName())) {
    if (!S.checkConstructible(ct->getName(), node->getCalleeName(),
                              ct->findMethod(names::kMethodInit), "constructed",
                              node->getLocation()))
      return nullptr;
    if (ct->isAbstract())
      S.reportAbstractConstruction(ct, node->getLocation());
  } else if (auto *st = S.Ctx.lookupStructType(node->getCalleeName())) {
    if (!S.checkConstructible(st->getName(), node->getCalleeName(),
                              st->findMethod(names::kMethodInit), "constructed",
                              node->getLocation()))
      return nullptr;
  }

  if (argTypes.size() != sig->ParamTypes.size()) {
    std::string msg = "function '" + S.displayName(node->getCalleeName()) +
                      "' expects " + std::to_string(sig->ParamTypes.size()) +
                      " argument(s), got " + std::to_string(argTypes.size());
    if (auto d = S.DefaultInits.find(S.functionKey(node->getCalleeName()));
        d != S.DefaultInits.end()) {
      msg += " (it has no '";
      msg += names::kMethodInit;
      // An instance's template may have one in a block whose bounds it
      // does not meet.
      msg += "'";
      msg += S.unmetBlockOf(node->getCalleeName(), names::kMethodInit,
                            /*statics=*/false);
      msg += ", so it takes ";
      msg += d->second->getParams().empty() ? "nothing"
                                            : Sema::paramList(d->second);
      msg += ")";
    }
    S.error(node->getLocation(), msg);
    return sig->ReturnType;
  }

  // Check argument types.
  for (size_t i = 0; i < argTypes.size(); ++i) {
    if (!argTypes[i])
      continue; // already reported
    auto *argExpr = node->getArguments()[i];
    if (!S.checkAssignable(sig->ParamTypes[i], argTypes[i], argExpr) &&
        !S.diagnoseOptionalNarrowing(argExpr->getLocation(), sig->ParamTypes[i],
                                     argTypes[i])) {
      S.error(argExpr->getLocation(),
              "argument " + std::to_string(i + 1) + " of '" +
                  S.displayName(node->getCalleeName()) + "' has type '" +
                  typeName(argTypes[i]) + "', expected '" +
                  typeName(sig->ParamTypes[i]) + "'" +
                  sliceArgNote(sig->ParamTypes[i], argTypes[i]));
    }
  }
  // An async call starts a task: what it takes across is moved or copied
  // (the concurrency prototype's send check).
  if (sig->Async && !S.checkSendArgs(node, *sig))
    return nullptr;
  const std::string callee = S.displayName(node->getCalleeName());
  // A by-value parameter is an owning slot (the prototype): what flows
  // into it converts and, under the copy rule, moves.  A builtin borrows;
  // an imported function of Paykan code does not.
  const bool owns = !sig->IsBuiltin || (sig->Imported && !sig->Native);
  if (owns)
    for (size_t i = 0; i < argTypes.size() && i < sig->ParamTypes.size(); ++i)
      if (argTypes[i] && sig->Modes.mode(i) == ast::ParamMode::Value &&
          (ast::holdsBorrow(sig->ParamTypes[i])
               ? !S.checkPassedOn(node->getArguments()[i])
               : !S.checkQualifiedFlow(
                     i < sig->ParamQuals.size() ? sig->ParamQuals[i]
                                                : ast::Qualifier{},
                     node->getArguments()[i],
                     "parameter " + std::to_string(i + 1) + " of '" + callee +
                         "'",
                     node->getArguments()[i]->getLocation(),
                     /*implicitMove=*/false, /*materialize=*/true,
                     /*stored=*/sig->Native)))
        return nullptr;
  // A borrow takes the qualifier its parameter says (the prototype).
  if (owns && !S.checkBorrowQualifiers(sig->Modes, sig->ParamQuals,
                                       node->getArguments(), callee))
    return nullptr;
  S.checkInoutArgs(node, sig->Modes, sig->ParamTypes, node->getArguments(),
                   callee);
  S.checkViewArgs(sig->Modes, node->getArguments(), callee);
  S.noteBorrowResult(node, callee, sig->Modes, sig->ParamTypes, sig->ReturnType,
                     node->getArguments(), nullptr);

  node->setResolvedType(sig->ReturnType);
  return sig->ReturnType;
}

ast::Type *Sema::ExprChecker::visitMethodCallExpr(ast::MethodCallExpr *node) {
  // Type arguments are a generic method's (#353), whose call is rebound to
  // its instantiation: any other method takes none, a builtin's too
  // (`n.toString<int>()`).
  const bool written = node->hasTypeArgs();
  const std::string name = node->getMethodName();
  ast::Type *ty = checkMethodCall(node);
  if (ty && written && node->getMethodName() == name) {
    ast::Type *recv = node->getReceiver()->getResolvedType();
    S.error(node->getLocation(),
            "method '" + name + "' of '" + (recv ? typeName(recv) : "?") +
                "' is not generic and takes no type arguments");
    return nullptr;
  }
  return ty;
}

ast::Type *Sema::ExprChecker::checkMethodCall(ast::MethodCallExpr *node) {
  // The type the call flows into, if known: a generic method's own type
  // parameters may come from it (visitExpecting).
  ast::Type *expected = nullptr;
  if (auto it = S.MethodExpectations.find(node);
      it != S.MethodExpectations.end()) {
    expected = it->second;
    S.MethodExpectations.erase(it);
  }
  // Resolve receiver type.  A method call on an `atomic` place (the
  // prototype) takes its handle, not its value: a field's or an element's
  // of a temporary too (`mk().state.num()`).
  S.WantAtomicHandle = Sema::receiverTakesCell(node->getReceiver());
  auto *recvTy = visit(node->getReceiver());
  S.WantAtomicHandle = false;
  if (!recvTy)
    return nullptr;
  // `None.clone()` (#394): no optional's absent value yet, so no receiver.
  if (recvTy == S.Ctx.getNoneTy()) {
    S.errorNoneAlone(node->getLocation(),
                     "call '" + node->getMethodName() + "' on");
    return nullptr;
  }
  if (auto *at = ast::dyn_cast<ast::AtomicType>(recvTy)) {
    if (!S.readsCellForMethod(node, at))
      return S.checkAtomicMethodCall(node, at);
    // An enum's own method runs on the tag the cell holds, read once: the
    // cell changes by its own operations only (checkMethodReceiver).
    ast::Expr *recv = node->getReceiver();
    if (Sema::receiverTakesCell(recv)) {
      if (!S.readCellArg(recv, at))
        return nullptr;
    } else {
      recv->setLoadsCell();
      recv->setResolvedType(at->getInnerType());
    }
    node->setReadsCellReceiver();
    recvTy = at->getInnerType();
  }
  if (!S.checkNotMutex(node->getReceiver(), node->getLocation()))
    return nullptr;
  // A `mem::Buffer<T>` of the enclosing function in a `parallel for` body
  // (the prototype): reads, and `set` at the loop's variable.
  if (!S.ParallelStack.empty() && S.bufferElementType(recvTy))
    if (const auto *rid = ast::dyn_cast<ast::Identifier>(node->getReceiver());
        rid && S.isOuterScope(S.CurrentScope->findOwner(rid->getName())) &&
        !S.checkParallelBufferCall(node, rid->getName()))
      return nullptr;

  // `x.clone()` in a template's code of a reference whose form a type
  // argument gave, `shared`, `atomic` or `mutex` (#368: a `T` with
  // T = `shared view Node`, an element of a `[T]`): T is Copyable, and a
  // Copyable type's clone is its copy, the same object.  A form the
  // template or the program writes (`s: shared view Node`) is cloned by its
  // class, into a new unique object.
  // A conditional's is each branch's: qualifierOf joins a unique one into
  // the other's form.
  const ast::Qualifier joined = S.qualifierOf(node->getReceiver());
  std::function<bool(const ast::Expr *)> eachFromArgument =
      [&](const ast::Expr *e) -> bool {
    if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(e))
      return eachFromArgument(te->getTrueExpr()) &&
             eachFromArgument(te->getFalseExpr());
    if (ast::isa<ast::NoneLiteral>(e))
      return true;
    const ast::Qualifier q = S.qualifierOf(e);
    return q.FromArgument && q.Form == joined.Form &&
           q.Mutable == joined.Mutable;
  };
  if (const ast::Qualifier q = S.qualifierOf(node->getReceiver());
      node->getMethodName() == names::kMethodClone &&
      node->getNumArguments() == 0 && S.inInstanceCode() && q.FromArgument &&
      eachFromArgument(node->getReceiver()) && ast::isRefType(recvTy) &&
      S.isCopyablePart(recvTy, q)) {
    node->setCloneInForm(true);
    node->setResolvedType(recvTy);
    return recvTy;
  }
  // `r.clone()` of a result whose value is held `shared` (the place keeps
  // the form, resolveFallibleAnnotation), or of an optional of one: held as
  // the receiver is (qualifierOf), a cell's handle, a frozen object or a
  // `shared` reference is the same in the clone, and its other parts are
  // cloned.
  if (node->getMethodName() == names::kMethodClone &&
      node->getNumArguments() == 0 &&
      ast::isa<ast::FallibleType>(ast::stripOptional(recvTy))) {
    const ast::Qualifier q = S.qualifierOf(node->getReceiver());
    if (q.Form != ast::QualForm::Unique) {
      if (std::string why; !S.isCloneablePart(recvTy, q, &why)) {
        S.error(node->getLocation(),
                "'" + Sema::formName(q, recvTy) + "' is not Cloneable: " + why);
        return nullptr;
      }
      node->setCloneInForm(true);
      node->setResolvedType(recvTy);
      return recvTy;
    }
  }

  // A method cannot be called on an optional receiver (it may be None),
  // but for the builtin `Showable`'s `toString()` of an optional whose value
  // has a text: "None", or the value's text.
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(recvTy)) {
    // `o.clone()`: None, or the value's clone (the builtin `Cloneable`).
    if (node->getMethodName() == names::kMethodClone &&
        node->getNumArguments() == 0) {
      std::string why;
      if (!S.isCloneable(ot, &why)) {
        S.error(node->getLocation(),
                "'" + typeName(ot) + "' is not Cloneable: " + why);
        return nullptr;
      }
      node->setResolvedType(ot);
      return ot;
    }
    if (node->getMethodName() == names::kMethodToString &&
        node->getNumArguments() == 0) {
      if (S.hasText(ot)) {
        node->setResolvedType(S.Ctx.getStrTy());
        return S.Ctx.getStrTy();
      }
      if (std::string why = S.noTextReason(ot); !why.empty()) {
        S.errorNoToString(node->getLocation(), ot, why);
        return nullptr;
      }
    }
    S.errorOptionalUnwrap(node->getLocation(), ot);
    return nullptr;
  }

  // A fixed-size array, and a slice of one, has one method, `len()`, its
  // length.
  if (ast::isa<ast::FixedArrayType>(recvTy) &&
      node->getMethodName() == names::kMethodClone &&
      node->getNumArguments() == 0) {
    std::string why;
    if (!S.isCloneable(recvTy, &why)) {
      S.error(node->getLocation(),
              "'" + typeName(recvTy) + "' is not Cloneable: " + why);
      return nullptr;
    }
    node->setResolvedType(recvTy);
    return recvTy;
  }
  // (`a.equals(b)` of a fixed-size array is the builtin Equatable's,
  // below.)
  const bool arrayEquals = ast::isa<ast::FixedArrayType>(recvTy) &&
                           node->getMethodName() == names::kMethodEquals &&
                           node->getNumArguments() == 1;
  if ((ast::dyn_cast<ast::FixedArrayType>(recvTy) ||
       ast::dyn_cast<ast::SliceType>(recvTy)) &&
      !arrayEquals) {
    if (node->getMethodName() != names::kLen || node->getNumArguments() != 0) {
      S.error(node->getLocation(),
              "'" + typeName(recvTy) + "' has no method '" +
                  node->getMethodName() + "' with these arguments (a " +
                  (ast::isa<ast::SliceType>(recvTy)
                       ? "slice has 'len()'"
                       : "fixed-size array has 'len()' and 'equals'") +
                  ")");
      return nullptr;
    }
    if (!S.ParallelStack.empty())
      S.noteParallelNoElementRead(node->getReceiver());
    node->setResolvedType(S.Ctx.getIntTy());
    return S.Ctx.getIntTy();
  }

  // Resolve the ClassType, or the StructType, to look up the method on.
  ast::ClassType *ct = ast::dyn_cast<ast::ClassType>(recvTy);
  ast::StructType *st = ast::dyn_cast<ast::StructType>(recvTy);
  ast::EnumType *et = ast::dyn_cast<ast::EnumType>(recvTy);
  // A value type whose methods are its `impl` blocks', called directly on
  // the receiver's storage: a struct, or an enum (#578).
  ast::Type *vt =
      st ? static_cast<ast::Type *>(st) : static_cast<ast::Type *>(et);

  // `n.toString()` on an int, float, bool or char, on a tuple or a struct,
  // or on an enum (its variant, and its fields), each part of which has a
  // text: the builtin `Showable`; `n.hash()` on an int, bool or char, and
  // `s.hash()` on a Str: the builtin `Hashable`; `s.toInt()` & co. on a Str:
  // its parses, each the optional of its type; `u.toInt()` on an `unsigned`:
  // its value as an `int?`, None above the `int` range.
  const std::string &mname = node->getMethodName();
  ast::Type *builtinResult = nullptr;
  ast::BuiltinType::Kind parsed = ast::BuiltinType::Void;
  // `x.equals(y)` compares as `==` does: a type parameter's values only
  // under `T is Equatable` (noteArchetypeEquality).
  if (mname == names::kMethodEquals && node->getNumArguments() == 1)
    S.noteArchetypeEquality(node->getLocation(), recvTy);
  // (A struct's or an enum's own `toString` or `equals` is its block's.)
  const bool partwise =
      !ct &&
      ((ast::isa<ast::BuiltinType>(recvTy) && recvTy != S.Ctx.getVoidTy()) ||
       ast::isa<ast::TupleType>(recvTy) || ast::isa<ast::EnumType>(recvTy) ||
       arrayEquals) &&
      !(vt && Sema::methodOf(vt, mname));
  if (partwise && mname == names::kMethodToString) {
    if (!S.hasText(recvTy)) {
      S.errorNoToString(node->getLocation(), recvTy, S.noTextReason(recvTy));
      return nullptr;
    }
    builtinResult = S.Ctx.getStrTy();
  } else if (partwise && mname == names::kMethodEquals &&
             node->getNumArguments() == 1) {
    // `x.equals(y)` (the builtin `Equatable`): `x == y`, its argument lent.
    if (std::string why = S.notEquatableReason(recvTy); !why.empty()) {
      S.error(node->getLocation(),
              "'" + typeName(recvTy) + "' has no method 'equals': " + why);
      return nullptr;
    }
    ast::Expr *arg = node->getArguments()[0];
    ast::Type *argTy = visitExpecting(arg, recvTy);
    if (!argTy)
      return nullptr;
    if (!S.checkAssignable(recvTy, argTy, arg)) {
      S.error(arg->getLocation(), "argument 1 of 'equals' has type '" +
                                      typeName(argTy) + "', expected '" +
                                      typeName(recvTy) + "'");
      return nullptr;
    }
    node->setResolvedType(S.Ctx.getBoolTy());
    return S.Ctx.getBoolTy();
  } else if (mname == names::kMethodHash &&
             ((ast::isa<ast::BuiltinType>(recvTy) &&
               (ast::cast<ast::BuiltinType>(recvTy)->isInteger() ||
                recvTy == S.Ctx.getBoolTy() || recvTy == S.Ctx.getCharTy())) ||
              ct == S.Ctx.getStrTy())) {
    builtinResult = S.Ctx.getIntTy();
  } else if (Sema::FoundMethodTemplate own;
             mname == names::kMethodClone && (!ct || ct == S.Ctx.getStrTy()) &&
             !Sema::methodOf(vt, mname) &&
             !(vt && S.findMethodTemplate(nullptr, vt, mname, own))) {
    // `x.clone()` (the builtin `Cloneable`, #369): a copy of a Copyable
    // value, a new `Str`, and part by part for a struct or a tuple.
    std::string why;
    if (!S.isCloneable(recvTy, &why)) {
      S.error(node->getLocation(),
              "'" + typeName(recvTy) + "' is not Cloneable: " + why);
      return nullptr;
    }
    builtinResult = recvTy;
  } else if (ct == S.Ctx.getStrTy() && ast::strParseKind(mname, parsed)) {
    builtinResult = S.Ctx.getOptionalType(S.Ctx.getBuiltinType(parsed));
  } else if (recvTy == S.Ctx.getBuiltinType(ast::BuiltinType::U64) &&
             mname == names::kMethodToInt) {
    builtinResult = S.Ctx.getOptionalType(S.Ctx.getIntTy());
  }
  if (builtinResult) {
    if (node->getNumArguments() != 0) {
      S.error(node->getLocation(), "method '" + mname +
                                       "' expects 0 argument(s), got " +
                                       std::to_string(node->getNumArguments()));
      return nullptr;
    }
    node->setResolvedType(builtinResult);
    return builtinResult;
  }
  // A result's or a set value's methods (docs/language/20-errors.md).
  if (ast::Type *out = nullptr; S.resultMethodCall(node, recvTy, out))
    return out;
  if (!ct && !vt) {
    S.error(node->getLocation(), "method call on non-class type '" +
                                     typeName(recvTy) + "'" +
                                     awaitFirst(recvTy, node->getReceiver()));
    return nullptr;
  }

  // `__deinit__` runs once, when the object is destroyed: run by name it
  // would run again then, on an object that is in use until it does.
  if (node->getMethodName() == names::kMethodDeinit) {
    S.error(node->getLocation(),
            std::string("'__deinit__' cannot be called directly; it runs "
                        "when the ") +
                (vt ? "value" : "object") + " is destroyed");
    return nullptr;
  }
  // The name as the call wrote it: a generic method's call is rebound to
  // its instantiation's below.
  const std::string writtenName = node->getMethodName();
  // A struct's and an enum's methods are those of its `impl` blocks, called
  // directly.
  ast::MethodDecl *method = ct ? ct->findMethod(node->getMethodName())
                               : Sema::methodOf(vt, node->getMethodName());
  std::string ownerName = ct   ? ct->getName()
                          : st ? st->getName()
                               : et->getName();
  // A generic method of an `impl` block (#353): the call names one of its
  // instantiations, by the type arguments written or inferred from the
  // arguments, which are typed first for that.
  // Written type arguments name the instance before the arguments are
  // checked, which then flow into its parameters as into any method's.
  std::vector<ast::Type *> inferredFrom;
  bool genericCall = false;
  if (!method) {
    Sema::FoundMethodTemplate probe;
    if (S.findMethodTemplate(ct, vt, node->getMethodName(), probe)) {
      if (!node->hasTypeArgs()) {
        bool argsOk = true;
        for (ast::Expr *arg : node->getArguments()) {
          // (A place gives its cell, once, as in visitCallExpr.)
          S.WantAtomicHandle = Sema::isPlaceChain(arg);
          inferredFrom.push_back(visit(arg));
          S.WantAtomicHandle = false;
          argsOk = argsOk && inferredFrom.back();
        }
        if (!argsOk)
          return nullptr; // reported
        genericCall = true;
      }
      bool failed = false;
      method = S.resolveGenericMethodCall(node, ct, vt, inferredFrom, expected,
                                          failed);
      if (!method)
        return nullptr; // reported (the template was found)
    }
  } else if (node->hasTypeArgs()) {
    S.error(node->getLocation(),
            "method '" + node->getMethodName() + "' of '" + ownerName +
                "' is not generic and takes no type arguments");
    return nullptr;
  }

  if (!method && ct && node->getMethodName() == names::kMethodClone &&
      node->getNumArguments() == 0 && !S.isErroneousClass(ct)) {
    // An instance whose template is Cloneable under a bound it does not
    // meet says so: there is no block to write for it.
    const std::string unmet =
        S.unmetBlockOf(ct->getName(), names::kMethodClone);
    // (An instance is declared by its generic class, whose list it has.)
    const size_t lt = ct->getName().find('<');
    const std::string fix = S.isListFix(ct->getName(), names::kTraitCloneable);
    const std::string field = S.underivableField(ct);
    const std::string out = S.optOutReason(ct, names::kTraitCloneable);
    std::string why =
        !out.empty() ? out
        : !field.empty()
            ? "it cannot derive a 'clone' (" + field + "): write one"
        : !fix.empty() ? fix + " to derive its 'clone', or write one"
        : lt == std::string::npos
            ? "it is not declared Cloneable and has no 'clone'"
            : "its generic class '" +
                  S.displayName(ct->getName().substr(0, lt)) +
                  "' is not declared Cloneable";
    S.error(node->getLocation(),
            !unmet.empty()
                ? "no method 'clone' on type '" + ct->getName() + "'" + unmet
                : "class '" + ct->getName() + "' is not Cloneable: " + why);
    return nullptr;
  }
  if (!method) {
    if (ct ? S.isErroneousClass(ct)
           : S.ErroneousClasses.count(ownerName) != 0) {
      ++S.SuppressedFollowOns; // the type's declaration was already reported
      return nullptr;
    }
    // `obj.cb(args)` with `cb` a field of function type: a call through
    // the field's value (the receiver is read, not changed).  An enum has
    // no fields of its own: its payloads' are a variant's.
    ast::Type *fieldTy = ct   ? ct->findField(node->getMethodName())
                         : st ? st->findField(node->getMethodName())
                              : nullptr;
    auto *fnt = fieldTy ? ast::dyn_cast<ast::FunctionType>(fieldTy) : nullptr;
    if (fnt && node->hasTypeArgs()) {
      S.error(node->getLocation(),
              "'" + node->getMethodName() +
                  "' is a field of function type; a call through it takes no "
                  "type arguments");
      return nullptr;
    }
    if (fnt) {
      if (!S.checkMemberAccess(ct ? static_cast<ast::Type *>(
                                        S.fieldOwner(ct, node->getMethodName()))
                                  : vt,
                               node->getMethodName(), node->getLocation()))
        return nullptr;
      ast::Type *ret = S.checkFunctionValueCall(fnt, node->getArguments(),
                                                node->getMethodName(), node);
      if (!ret)
        return nullptr;
      node->setFieldCall(true);
      node->setResolvedType(ret);
      return ret;
    }
    if (fieldTy) {
      S.error(node->getLocation(),
              "no method '" + node->getMethodName() + "' on type '" +
                  ownerName + "' (its field '" + node->getMethodName() +
                  "' has type '" + typeName(fieldTy) +
                  "', which is not a function type)");
      return nullptr;
    }
    if (S.isRefusedMemberTemplate(ownerName, node->getMethodName())) {
      ++S.SuppressedFollowOns; // refused where it is declared
      return nullptr;
    }
    S.error(node->getLocation(),
            "no method '" + node->getMethodName() + "' on type '" + ownerName +
                "'" +
                (ct == S.Ctx.getStrTy()
                     ? parseAliasHint(node->getMethodName())
                     : S.unmetBlockOf(ownerName, node->getMethodName())));
    return nullptr;
  }

  // A private method is its type's own (a generic one by its template's
  // name, which starts its instantiation's).
  if (!S.checkMemberAccess(ct ? static_cast<ast::Type *>(
                                    S.declaringClass(ct, node->getMethodName()))
                              : vt,
                           writtenName, node->getLocation()))
    return nullptr;
  // A result inferred from the method's expression is known once its body
  // is checked (#480).
  if (!S.inferMethodResult(method, node->getLocation()))
    return nullptr;

  // `destroy` is the compiler-generated ARC destructor; it runs automatically
  // when the last reference is released. Calling it directly would free a
  // still-referenced object and lead to a use-after-free, so reject it.
  if (node->getMethodName() == names::kMethodDestroy) {
    S.error(node->getLocation(),
            "'destroy' cannot be called directly; an object is destroyed "
            "automatically when its last reference is released");
    return method->getReturnType();
  }
  // `__init__` runs once, on construction (`P(...)`); run again by name it
  // would re-initialise a value that is in use.
  if (node->getMethodName() == names::kMethodInit) {
    S.error(node->getLocation(),
            "'__init__' cannot be called directly; it runs when a value is "
            "constructed ('" +
                ownerName + "(...)')");
    return nullptr;
  }

  // A `shared fn` takes a shared receiver; only a `view fn` may be called
  // on a `view`.
  if (S.checkSharedReceiver(node, method))
    S.checkMethodReceiver(node, method);
  // `concat` changes its string in place, also a temporary's (a result, a
  // literal, `move s`), which may be a literal's shared object: that one
  // is made a string of its own first (#363).  A place's is its own
  // already.
  if (ct == S.Ctx.getStrTy() && !method->isView())
    S.unshareTemporary(node->getReceiver());
  // Another module's instantiation: what the method does is read from its
  // template.
  S.copyImportedInstance(recvTy, node->getLocation());

  // Type-check arguments (receiver is implicit — not in getArguments()).
  const auto &paramTys = method->getParamTypes();
  if (node->getNumArguments() != paramTys.size()) {
    S.error(node->getLocation(),
            "method '" + node->getMethodName() + "' expects " +
                std::to_string(paramTys.size()) + " argument(s), got " +
                std::to_string(node->getNumArguments()));
    return method->getReturnType();
  }
  for (size_t i = 0; i < node->getNumArguments(); ++i) {
    auto *argExpr = node->getArguments()[i];
    // An `atomic` parameter takes an `atomic` place's handle (the
    // prototype); any other value makes a new cell (checkAssignable).
    // (A generic method's arguments were typed, once, to infer its own: a
    // place gave its cell, which an `atomic` parameter keeps.)
    S.WantAtomicHandle = !genericCall && Sema::cellSlot(paramTys[i]) &&
                         Sema::isPlaceChain(argExpr);
    auto *argTy =
        genericCall ? inferredFrom[i] : visitExpecting(argExpr, paramTys[i]);
    S.WantAtomicHandle = false;
    if (!argTy)
      continue;
    // A cell given for the inference, to a parameter that wants a value:
    // the number it holds goes in (readCellArg, as a free function's call
    // does).
    if (auto *at = ast::dyn_cast<ast::AtomicType>(argTy);
        at && genericCall && !Sema::cellSlot(paramTys[i]) &&
        Sema::isPlaceChain(argExpr)) {
      argTy = S.readCellArg(argExpr, at);
      if (!argTy)
        return nullptr;
    }
    if (!S.checkAssignable(paramTys[i], argTy, argExpr) &&
        !S.diagnoseOptionalNarrowing(argExpr->getLocation(), paramTys[i],
                                     argTy)) {
      S.error(argExpr->getLocation(),
              "argument " + std::to_string(i + 1) + " of '" +
                  node->getMethodName() + "' has type '" + typeName(argTy) +
                  "', expected '" + typeName(paramTys[i]) + "'" +
                  sliceArgNote(paramTys[i], argTy));
    }
  }
  // An async method starts a task: what it takes across is moved or copied,
  // the send check a free function's call makes first too.
  if (method->isAsync() && !S.checkSendArgs(node, method))
    return nullptr;
  // `equals` is lent its argument, as `==` lends it: comparing keeps
  // nothing.  Not one whose parameter is of another form, a handle its
  // method may keep: that argument converts as any other does.
  const bool equals = node->getMethodName() == names::kMethodEquals;
  for (size_t i = 0; i < node->getNumArguments(); ++i)
    if (!(equals && method->getParamQual(i).Form == ast::QualForm::Unique) &&
        node->getArguments()[i]->getResolvedType() &&
        method->getParamModes().mode(i) == ast::ParamMode::Value &&
        (ast::holdsBorrow(paramTys[i])
             ? !S.checkPassedOn(node->getArguments()[i])
             : !S.checkQualifiedFlow(method->getParamQual(i),
                                     node->getArguments()[i],
                                     "parameter " + std::to_string(i + 1) +
                                         " of '" + node->getMethodName() + "'",
                                     node->getArguments()[i]->getLocation())))
      return nullptr;
  // A borrow takes the qualifier its parameter says (the prototype).
  if (!S.checkBorrowQualifiers(method->getParamModes(), method->getParamQuals(),
                               node->getArguments(), node->getMethodName()))
    return nullptr;
  S.checkInoutArgs(node, method->getParamModes(), paramTys,
                   node->getArguments(), node->getMethodName(),
                   node->getReceiver(), method);
  // A builtin method reads its arguments; `equals`, like `==`, only
  // compares.
  if (!(ct && ct->isBuiltin()) && node->getMethodName() != names::kMethodEquals)
    S.checkViewArgs(method->getParamModes(), node->getArguments(),
                    node->getMethodName());
  S.noteBorrowResult(node, node->getMethodName(), method->getParamModes(),
                     paramTys, method->getReturnType(), node->getArguments(),
                     node->getReceiver());
  // An `edit` result is part of the receiver, which must outlive the call.
  if (method->getParamModes().Result == ast::ParamMode::Inout &&
      !S.placeRoot(node->getReceiver()) &&
      !S.isInoutResult(S.placeBase(node->getReceiver())))
    S.error(node->getReceiver()->getLocation(),
            "the receiver of '" + node->getMethodName() +
                "' must be a variable or a field: its 'edit' result is part "
                "of it");

  if (method->isAsync() && !S.checkAsyncMethodCall(node, method))
    return nullptr;
  node->setResolvedType(method->getReturnType());
  return method->getReturnType();
}

// static
ast::ClassType *Sema::findLowestCommonAncestor(ast::ClassType *a,
                                               ast::ClassType *b) {
  std::unordered_set<ast::ClassType *> aAncestors;
  for (auto *c = a; c; c = c->getSuperClass())
    aAncestors.insert(c);
  for (auto *c = b; c; c = c->getSuperClass())
    if (aAncestors.count(c))
      return c;
  return nullptr;
}

template <typename Node>
ast::Type *Sema::ExprChecker::cellField(Node *node, ast::AtomicType *at) {
  if (std::exchange(S.WantAtomicHandle, false)) {
    node->setAtomicHandle(true);
    node->setResolvedType(at);
    return at;
  }
  node->setResolvedType(at->getInnerType());
  return at->getInnerType();
}

ast::Type *
Sema::ExprChecker::visitMemberAccessExpr(ast::MemberAccessExpr *node) {
  // (WantAtomicHandle is the field's: the receiver, typed first, is no
  // cell, and a call there would take it.)
  const bool cellHandle = std::exchange(S.WantAtomicHandle, false);
  auto *recvTy = visit(node->getReceiver());
  S.WantAtomicHandle = cellHandle;
  if (!recvTy)
    return nullptr;
  if (!S.checkNotMutex(node->getReceiver(), node->getLocation()))
    return nullptr;

  // A field cannot be read through an optional receiver (it may be None).
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(recvTy)) {
    S.errorOptionalUnwrap(node->getLocation(), ot);
    return nullptr;
  }

  // A struct's field, by name.
  if (auto *st = ast::dyn_cast<ast::StructType>(recvTy)) {
    if (auto *fty = st->findField(node->getFieldName())) {
      if (!S.checkMemberAccess(st, node->getFieldName(), node->getLocation()))
        return nullptr;
      // A cell field: the cell where one is wanted, otherwise its value,
      // read atomically (as a class's cell field below).
      if (auto *at = ast::dyn_cast<ast::AtomicType>(fty))
        return cellField(node, at);
      node->setResolvedType(fty);
      return fty;
    }
    if (S.ErroneousClasses.count(st->getName()))
      ++S.SuppressedFollowOns; // the struct declaration was already reported
    else
      S.error(node->getLocation(), "no field '" + node->getFieldName() +
                                       "' in " + describeStruct(st));
    return nullptr;
  }

  auto *ct = ast::dyn_cast<ast::ClassType>(recvTy);
  if (!ct) {
    S.error(node->getLocation(), "member access '." + node->getFieldName() +
                                     "' on non-class type '" +
                                     typeName(recvTy) + "'" +
                                     awaitFirst(recvTy, node->getReceiver()));
    return nullptr;
  }

  // Walk the class hierarchy (this class + all ancestors) for the field.
  if (auto *fty = ct->findField(node->getFieldName())) {
    if (!S.checkMemberAccess(S.fieldOwner(ct, node->getFieldName()),
                             node->getFieldName(), node->getLocation()))
      return nullptr;
    // An `atomic` field: the cell where one is wanted, otherwise its value,
    // read atomically.
    if (auto *at = ast::dyn_cast<ast::AtomicType>(fty))
      return cellField(node, at);
    node->setResolvedType(fty);
    return fty;
  }

  if (S.isErroneousClass(ct)) // the class declaration was already reported
    ++S.SuppressedFollowOns;
  else
    S.error(node->getLocation(), "no field '" + node->getFieldName() +
                                     "' in class '" + ct->getName() + "'");
  return nullptr;
}

const ast::Type *Sema::templateParamModes(const std::string &callee,
                                          size_t i) const {
  const std::vector<ast::Param> *params = nullptr;
  if (auto it = FuncTemplates.find(callee); it != FuncTemplates.end())
    params = &it->second->getParams();
  else if (auto ct = ClassTemplates.find(callee); ct != ClassTemplates.end())
    if (const ast::FuncDecl *init = templateInit(ct->second).first)
      params = &init->getParams();
  if (!params || i >= params->size())
    return nullptr;
  const ast::Type *ty = (*params)[i].ParamType;
  return ty && ast::holdsBorrow(ty) ? ty : nullptr;
}

ast::ParamMode Sema::literalElementMode(const ast::Type *modes, size_t i) {
  if (!modes)
    return ast::ParamMode::Value;
  if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(modes))
    return ft->getElemMode();
  if (const auto *st = ast::dyn_cast<ast::SliceType>(modes))
    return st->getElemMode();
  if (const auto *at = ast::dyn_cast<ast::ArrayType>(modes))
    return at->getElemMode();
  if (const auto *tt = ast::dyn_cast<ast::TupleType>(modes);
      tt && !ast::isa<ast::StructType>(modes) && i < tt->getArity())
    return tt->getElemMode(i);
  return ast::ParamMode::Value;
}

const ast::Type *Sema::literalElementModes(const ast::Type *modes, size_t i) {
  const ast::Type *elem = nullptr;
  if (!modes)
    return nullptr;
  if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(modes))
    elem = ft->getElementType();
  else if (const auto *st = ast::dyn_cast<ast::SliceType>(modes))
    elem = st->getElementType();
  else if (const auto *at = ast::dyn_cast<ast::ArrayType>(modes))
    elem = at->getElementType();
  else if (const auto *tt = ast::dyn_cast<ast::TupleType>(modes);
           tt && !ast::isa<ast::StructType>(modes) && i < tt->getArity())
    elem = tt->getElementType(i);
  return elem && ast::holdsBorrow(elem) ? elem : nullptr;
}

ast::Type *
Sema::ExprChecker::visitArrayLiteralExpr(ast::ArrayLiteralExpr *node) {
  // The slot this literal flows into, if known (see visitExpecting).
  ast::Type *expected = std::exchange(S.LiteralExpectation, nullptr);
  const bool soft = std::exchange(S.SoftExpectation, false);
  // With no slot, a generic parameter's borrowed elements, as written.
  const ast::Type *modes = std::exchange(S.LiteralModes, nullptr);
  const ast::ParamMode hinted =
      expected ? ast::ParamMode::Value : Sema::literalElementMode(modes);
  const ast::Type *elemModes =
      expected ? nullptr : Sema::literalElementModes(modes);
  // Into an array, or the optional of one, whose present value it is.
  if (auto *fixed = expected ? ast::dyn_cast<ast::FixedArrayType>(
                                   ast::stripOptional(expected))
                             : nullptr)
    return checkFixedArrayLiteral(node, fixed, soft);
  if (node->isEmpty()) {
    S.error(node->getLocation(), "an empty array literal has no type: an "
                                 "array has at least one element");
    return nullptr;
  }
  const int64_t n = node->getLength();
  // Into a slice: a fixed-size array of the literal's own length.
  if (auto *slice = ast::dyn_cast<ast::SliceType>(expected))
    return checkFixedArrayLiteral(
        node,
        S.Ctx.getFixedArrayType(slice->getElementType(), n,
                                slice->getElemQual(), slice->getElemMode()));

  // Anywhere else, an array of its own length of its elements' common type.
  const size_t count = node->getNumElements();
  std::vector<ast::Type *> elemTys(count, nullptr);
  const MovedMap movedBefore =
      node->isRepeat() ? S.MovedVars : MovedMap{}; // checkRepeatValue's
  auto visitElement = [&](size_t i, ast::Type *want) {
    ast::Expr *elem = node->getElements()[i];
    // A place's cell is the element, as it is an untyped variable's
    // initializer (givesCell): `[move c, move d]` is an array of the two
    // cells, and `[c, d]` no quiet snapshot of the numbers they hold.
    S.WantAtomicHandle = Sema::givesCell(nullptr, elem);
    S.LiteralModes = want ? nullptr : elemModes;
    auto *ty = want ? visitInto(elem, want) : visit(elem);
    S.LiteralModes = nullptr;
    S.WantAtomicHandle = false;
    if (!ty)
      return false;
    if (ty == S.Ctx.getVoidTy()) {
      S.error(elem->getLocation(),
              "array element " + std::to_string(i) +
                  " has type 'void' (the expression produces no value)");
      return false;
    }
    elemTys[i] = ty;
    return true;
  };
  // A literal of numbers takes the type of the rest, as an operator's
  // literal operand takes the other operand's (`[y, 5]` with `y: u8` is a
  // `[u8; 2]`, as `y + 5` is a `u8`): typed after them, which it can be, as it
  // reads and moves nothing; so do the literal parts of a tuple literal
  // (`[p, (x, 5)]` with `p: (i32, u8)`).  The type is the first's of the
  // rest that holds no literal (none is no type), else of the first of
  // them.
  const auto &elems = node->getElements();
  for (size_t i = 0; i < count; ++i)
    if (!Sema::isLiteralOfNumbers(elems[i]) && !visitElement(i, nullptr))
      return nullptr;
  ast::Type *rest = nullptr;
  for (const bool holding : {false, true})
    for (size_t i = 0; !rest && i < count; ++i)
      if (elemTys[i] && elemTys[i] != S.Ctx.getNoneTy() &&
          Sema::holdsLiteralOfNumbers(elems[i]) == holding)
        rest = elemTys[i];
  for (size_t i = 0; i < count; ++i) {
    if (Sema::isLiteralOfNumbers(elems[i])) {
      if (!visitElement(i, rest))
        return nullptr;
    } else if (rest && Sema::holdsLiteralOfNumbers(elems[i])) {
      ast::Type *typed = S.typeLiteralParts(elems[i], rest);
      if (!typed)
        return nullptr;
      elemTys[i] = typed;
    }
  }
  // A None element is the absent value of the others' common type, as an
  // optional (#394): `[None, Node(1)]` is a `[Node?; 2]`.
  ast::Type *elemTy = nullptr;
  bool anyNone = false;
  for (size_t i = 0; i < elemTys.size(); ++i) {
    auto *ty = elemTys[i];
    if (ty == S.Ctx.getNoneTy()) {
      anyNone = true;
      continue;
    }
    if (!elemTy) {
      elemTy = ty;
      continue;
    }
    if (!typesEqual(elemTy, ty)) {
      // A cell and numbers join to the cell (`[move c, 5]`): each number
      // makes a new cell, below.
      auto *cellA = ast::dyn_cast<ast::AtomicType>(elemTy);
      auto *cellB = ast::dyn_cast<ast::AtomicType>(ty);
      if (cellA && !cellB && S.isAssignable(cellA->getInnerType(), ty))
        continue;
      if (cellB && !cellA && S.isAssignable(cellB->getInnerType(), elemTy)) {
        elemTy = ty;
        continue;
      }
      // int <-> float promotion across elements.
      if (elemTy == S.Ctx.getIntTy() && ty == S.Ctx.getFloatTy()) {
        elemTy = S.Ctx.getFloatTy();
      } else if (elemTy == S.Ctx.getFloatTy() && ty == S.Ctx.getIntTy()) {
        // keep elemTy = float
      } else {
        // Classes join to their nearest common ancestor, at the top or as
        // parts (#538): `[(Base(), 1), (Sub(), 2)]` is a `[(Base, int); 2]`,
        // and `[move m, Base()]` with `m: Sub?` a `[Base?; 2]`.  Values whose
        // parts differ only in their forms join to the stronger (#368):
        // `[(1, s), (2, Node(2))]` holds `shared` parts.  Each element then
        // converts into the join (checkAssignable).
        if (ast::Type *joined = S.joinPartForms(elemTy, ty, /*values=*/true)) {
          elemTy = joined;
          continue;
        }
        // Results and set values join as a conditional's arms do (#500):
        // `[h(), g()]` of an `int ! Base` and an `int ! Sub` is an
        // `[int ! Base; 2]`, and `[move e, A()]` with `e` an `A | B` an
        // `(A | B)[2]`; each element converts into it.  Sets are never
        // unioned, but this element or a later one may be the one every
        // element so far converts into: `[fa(), fb(), fab()]` with
        // `fab() -> int ! A | B`, or `[A(), B(), move e]`, whose first two
        // joined to their common class.  A plain value never takes a
        // result's success: the elements agree on their own.
        const auto carrier = [](ast::Type *t) {
          return ast::isa<ast::FallibleType>(t) ||
                 ast::isa<ast::ErrorSetType>(t);
        };
        const auto joinsInto = [&](ast::Type *to, ast::Type *from) {
          if (from == S.Ctx.getNoneTy() || typesEqual(to, from))
            return true;
          return S.joinResultArms(to, from) == to &&
                 (carrier(from) || ast::isa<ast::ErrorSetType>(to));
        };
        ast::Type *joined = joinsInto(elemTy, ty)   ? elemTy
                            : joinsInto(ty, elemTy) ? ty
                                                    : nullptr;
        for (size_t k = i; !joined && k < elemTys.size(); ++k) {
          if (!carrier(elemTys[k]) || (k > i && elemTys[k] == elemTys[k - 1]))
            continue;
          bool all = true;
          for (size_t j = 0; all && j <= i; ++j)
            all = (j > 0 && elemTys[j] == elemTys[j - 1]) ||
                  joinsInto(elemTys[k], elemTys[j]);
          if (all)
            joined = elemTys[k];
        }
        if (joined) {
          elemTy = joined;
          continue;
        }
        S.error(node->getElements()[i]->getLocation(),
                "array literal has inconsistent element types: '" +
                    typeName(elemTy) + "' and '" + typeName(ty) + "'");
        return nullptr;
      }
    }
  }
  if (!elemTy) {
    S.error(node->getLocation(),
            "an array literal of None alone has no element type: write the "
            "array's type, as in 'xs: [T?; " +
                std::to_string(n) + "] = ...'");
    return nullptr;
  }
  if (ast::isa<ast::SliceType>(elemTy)) {
    S.errorSliceHere(node->getLocation(), elemTy, "an array element");
    return nullptr;
  }
  if (anyNone && !ast::isa<ast::OptionalType>(elemTy)) {
    if (!S.makesOptional(elemTy)) {
      S.error(node->getLocation(),
              "an array of '" + typeName(elemTy) +
                  "' has no None element: there is no optional of '" +
                  typeName(elemTy) + "'");
      return nullptr;
    }
    elemTy = S.Ctx.getOptionalType(elemTy);
  }
  // Elements that hold a None no slot typed (`[(None, 1), (None, 2)]`).
  if (S.holdsUntypedNone(elemTy)) {
    S.error(node->getLocation(),
            "cannot infer the array's element type from '" + typeName(elemTy) +
                "': a None takes the type of the optional it flows into, so "
                "write the array's type");
    return nullptr;
  }
  if (fixedElementBytes(elemTy) < 0) {
    S.error(node->getLocation(),
            "an array of '" + typeName(elemTy) + "' is not supported yet");
    return nullptr;
  }
  // Numbers among cells: each a new cell holding it (checkAssignable).
  if (ast::isa<ast::AtomicType>(elemTy))
    for (size_t i = 0; i < count; ++i)
      if (elemTys[i] && !ast::isa<ast::AtomicType>(elemTys[i]) &&
          !S.checkAssignable(elemTy, elemTys[i], node->getElements()[i]))
        return nullptr;
  // The elements' form (#368): `[s, t]` of `shared` references is an
  // array of them, which a unique temporary joins as a variable would; so
  // is one of results whose value is such a reference (#494), and one of
  // `atomic` or `mutex` objects.
  ast::Qualifier elemQual;
  if (ast::isRefType(elemTy) || ast::resultReference(elemTy))
    for (ast::Expr *e : node->getElements()) {
      const ast::Qualifier q = S.qualifierOf(e);
      if ((q.Form != ast::QualForm::Shared && q.Form != ast::QualForm::Atomic &&
           q.Form != ast::QualForm::Mutex) ||
          q == elemQual)
        continue;
      if (!elemQual.isUnique()) {
        S.error(e->getLocation(), "array literal has elements of two forms: '" +
                                      S.qualifiedName(elemQual, elemTy) +
                                      "' and '" + S.qualifiedName(q, elemTy) +
                                      "'");
        return nullptr;
      }
      elemQual = q;
    }
  // Borrowed elements name their values where they are (no cell, no
  // qualifier: a borrow is of the value).
  const ast::ParamMode elemMode =
      elemQual.isUnique() && !ast::isa<ast::AtomicType>(elemTy)
          ? hinted
          : ast::ParamMode::Value;
  auto *fixed = S.Ctx.getFixedArrayType(elemTy, n, elemQual, elemMode);
  if (fixedElementBytes(fixed) < 0) {
    S.error(node->getLocation(),
            "array literal of type '" + typeName(fixed) +
                "' is too big: a fixed-size array holds at most " +
                std::to_string(kMaxFixedArrayElements) + " elements");
    return nullptr;
  }
  // Each element takes the common type (`[1, 2.5]` is a `[float; 2]`), and
  // the array holds it: a `view` that shares what it holds is not one.  A
  // place whose parts the join made optional does not convert (`[t, (nb,
  // "b")]` with `t: (int, Str)`); one of unique parts into `shared` ones is
  // checkQualifiedFlow's.
  for (size_t i = 0; i < elemTys.size(); ++i) {
    ast::Expr *e = node->getElements()[i];
    if (!S.checkAssignable(elemTy, elemTys[i], e) &&
        !S.isAssignable(elemTy, e->getResolvedType())) {
      S.error(e->getLocation(),
              "array literal element of type '" + typeName(elemTys[i]) +
                  "' does not match the element type '" + typeName(elemTy) +
                  "' of '" + typeName(fixed) + "'");
      return nullptr;
    }
    // One with borrowed elements of its own is passed on as it is, as a
    // local of it is; a borrowed element moves or copies nothing in, and an
    // `edit` one names a place.
    if (elemMode == ast::ParamMode::Inout) {
      S.checkEditElement(e, elemTy, i, fixed);
      continue;
    }
    if (elemMode != ast::ParamMode::Value)
      continue;
    if (ast::holdsBorrow(elemTys[i])) {
      S.checkPassedOn(e);
      continue;
    }
    S.checkViewNotStored(node->getElements()[i], elemTys[i]);
    // The array owns its elements: a move-only one moves in (#369), and
    // each converts into the elements' form (#368).  A `[v; n]` of a place
    // that is not Copyable is checkRepeatValue's.
    if (!S.repeatsAPlace(node, elemTy))
      S.checkQualifiedFlow(elemQual, node->getElements()[i],
                           "an element of the array",
                           node->getElements()[i]->getLocation(),
                           /*implicitMove=*/false, /*materialize=*/true,
                           /*stored=*/true);
  }
  if (!S.checkRepeatValue(node, elemTy, movedBefore, elemMode))
    return nullptr;
  node->setResolvedType(fixed);
  return fixed;
}

ast::Type *Sema::ExprChecker::checkFixedArrayLiteral(
    ast::ArrayLiteralExpr *node, ast::FixedArrayType *fixed, bool soft) {
  // A `_` length (a variable declaration's) is the literal's length; an
  // element's `_` lengths are the first element's.
  if (fixed->isInferred()) {
    if (node->isEmpty()) {
      S.error(node->getLocation(),
              "an empty array literal gives '" + typeName(fixed) +
                  "' no length: a fixed-size array has at least one element");
      return nullptr;
    }
    fixed = S.Ctx.getFixedArrayType(fixed->getElementType(), node->getLength(),
                                    fixed->getElemQual(), fixed->getElemMode());
  }
  ast::Type *elemTy = fixed->getElementType();
  const ast::Qualifier elemQual = fixed->getElemQual();
  // Borrowed elements (docs/language/09-arrays.md, "Borrowed elements") name
  // their values where they are: nothing moves in or is copied, and a
  // `view` may be viewed again.
  const ast::ParamMode elemMode = fixed->getElemMode();
  const bool borrowed = elemMode != ast::ParamMode::Value;
  if (node->getLength() != fixed->getLength()) {
    S.error(node->getLocation(),
            "array literal has " + std::to_string(node->getLength()) +
                " element(s), but '" + typeName(fixed) + "' has " +
                std::to_string(fixed->getLength()));
    return nullptr;
  }
  bool ok = true;
  const MovedMap movedBefore =
      node->isRepeat() ? S.MovedVars : MovedMap{}; // checkRepeatValue's
  // An element that does not convert into the elements' type.
  const auto errorElement = [&](ast::Expr *elem, ast::Type *ty) {
    // A None where the elements are no optionals says so (#394).
    if (ty != S.Ctx.getNoneTy() ||
        !S.diagnoseOptionalNarrowing(elem->getLocation(), elemTy, ty))
      S.error(elem->getLocation(),
              "array literal element of type '" + typeName(ty) +
                  "' does not match the element type '" + typeName(elemTy) +
                  "' of '" + typeName(fixed) + "'");
  };
  // The elements converted so far, with their own types.
  std::vector<std::pair<ast::Expr *, ast::Type *>> typed;
  size_t index = 0;
  for (ast::Expr *elem : node->getElements()) {
    const size_t i = index++;
    auto *ty = visitExpecting(elem, elemTy, soft);
    if (!ty) {
      ok = false;
      continue;
    }
    // A soft expectation gives way to the join of it and an element that
    // does not convert into it, which the elements before then convert
    // into (`[Base()]` beside a `[Sub; 1]` is a `[Base; 1]`).
    if (soft && !S.isAssignable(elemTy, ty))
      if (ast::Type *joined = S.joinPartForms(elemTy, ty, /*values=*/true)) {
        elemTy = joined;
        fixed = S.Ctx.getFixedArrayType(elemTy, fixed->getLength(), elemQual,
                                        elemMode);
        for (auto &[before, beforeTy] : typed)
          if (!S.checkAssignable(elemTy, beforeTy, before)) {
            errorElement(before, beforeTy);
            ok = false;
          }
      }
    // The array owns its elements: a move-only one moves in (#369), and
    // each converts into the elements' form (#368).  A `[v; n]` of a place
    // that is not Copyable is checkRepeatValue's.  One with borrowed
    // elements of its own is passed on as it is, as a local of it is.
    const bool passed = borrowed || ast::holdsBorrow(ty);
    if (passed && !borrowed && !S.checkPassedOn(elem))
      ok = false;
    if (!passed && !S.repeatsAPlace(node, elemTy) &&
        !S.checkQualifiedFlow(elemQual, elem, "an element of the array",
                              elem->getLocation(), /*implicitMove=*/false,
                              /*materialize=*/true, /*stored=*/true))
      ok = false;
    if (hasInferredLength(elemTy)) {
      ast::Type *filled = S.fillLengths(elemTy, ty);
      if (!filled) {
        S.errorNoLengths(elem->getLocation(), elemTy, ty);
        return nullptr;
      }
      elemTy = filled;
      fixed = S.Ctx.getFixedArrayType(elemTy, fixed->getLength(), elemQual,
                                      elemMode);
    }
    if (!S.checkAssignable(elemTy, ty, elem)) {
      errorElement(elem, ty);
      ok = false;
    } else if ((!passed && !S.checkViewNotStored(elem, ty)) ||
               (elemMode == ast::ParamMode::Inout &&
                !S.checkEditElement(elem, elemTy, i, fixed))) {
      ok = false;
    } else {
      typed.emplace_back(elem, ty);
    }
  }
  if (!ok)
    return nullptr;
  // `[v; n]`, after the value's own errors.
  if (!S.checkRepeatValue(node, elemTy, movedBefore, elemMode))
    return nullptr;
  node->setResolvedType(fixed);
  return fixed;
}

bool Sema::checkFixedIndex(ast::FixedArrayType *fixed, const ast::Expr *index) {
  // A constant index is checked here; any other at run time.
  int64_t i;
  if (const auto *lit = ast::dyn_cast<ast::IntegerLiteral>(index))
    i = lit->getValue();
  else if (const auto *neg = ast::dyn_cast<ast::UnaryExpr>(index);
           neg && neg->getOpcode() == ast::UnaryOpcode::Neg &&
           ast::isa<ast::IntegerLiteral>(neg->getOperand()))
    i = -ast::cast<ast::IntegerLiteral>(neg->getOperand())->getValue();
  else
    return true;
  if (i >= 0 && i < fixed->getLength())
    return true;
  error(index->getLocation(), "index " + std::to_string(i) +
                                  " is out of bounds for '" + typeName(fixed) +
                                  "' (its indexes are 0 to " +
                                  std::to_string(fixed->getLength() - 1) + ")");
  return false;
}

ast::Type *Sema::ExprChecker::visitSubscriptExpr(ast::SubscriptExpr *node) {
  // (WantAtomicHandle is the element's: the array, typed first, is no cell.)
  const bool cellHandle = std::exchange(S.WantAtomicHandle, false);
  auto *arrayTy = visit(node->getArray());
  if (!arrayTy)
    return nullptr;
  if (!S.ParallelStack.empty())
    S.noteParallelElementRead(node);
  if (!S.checkNotMutex(node->getArray(), node->getLocation()))
    return nullptr;
  // An optional array / string cannot be indexed (it may be None).
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(arrayTy)) {
    S.errorOptionalUnwrap(node->getLocation(), ot);
    return nullptr;
  }

  // String subscript: str[idx] -> char
  if (arrayTy == S.Ctx.getStrTy()) {
    auto *idxTy = visit(node->getIndex());
    if (idxTy && idxTy != S.Ctx.getIntTy())
      S.error(node->getIndex()->getLocation(),
              "string index must be 'int', got '" + typeName(idxTy) + "'");
    node->setResolvedType(S.Ctx.getCharTy());
    return S.Ctx.getCharTy();
  }

  auto *fixed = ast::dyn_cast<ast::FixedArrayType>(arrayTy);
  auto *slice = ast::dyn_cast<ast::SliceType>(arrayTy);
  if (!fixed && !slice) {
    S.error(node->getLocation(), "subscript '[]' applied to non-array type '" +
                                     typeName(arrayTy) + "'");
    return nullptr;
  }

  auto *idxTy = visit(node->getIndex());
  if (!idxTy)
    return nullptr;
  if (idxTy != S.Ctx.getIntTy()) {
    S.error(node->getIndex()->getLocation(),
            "array index must be 'int', got '" + typeName(idxTy) + "'");
    return nullptr;
  }
  if (fixed && !S.checkFixedIndex(fixed, node->getIndex()))
    return nullptr;

  ast::Type *elemTy = fixed ? fixed->getElementType() : slice->getElementType();
  // A cell element (`[atomic int; 4]`): the cell where one is wanted,
  // otherwise its value, read atomically, as a cell field's (cellField).
  if (auto *at = ast::dyn_cast<ast::AtomicType>(elemTy)) {
    S.WantAtomicHandle = cellHandle;
    return cellField(node, at);
  }
  node->setResolvedType(elemTy);
  return elemTy;
}

ast::Type *Sema::ExprChecker::visitTernaryExpr(ast::TernaryExpr *node) {
  // A generic enum's variant or a generic function's call in an arm takes
  // its type arguments from the slot the value flows into, else from the
  // other arm's type: the arm that needs it less is typed first (`if c then
  // Maybe::Just(1) else Maybe::Nothing`, `if c then Maybe::Nothing else
  // Maybe::Just(1)`, `if c then none() else Maybe::Just(1)`).
  ast::Type *expected = std::exchange(S.VariantExpectation, nullptr);
  // A soft expectation (an outer conditional's other arm) is each arm's.
  const bool softSlot = std::exchange(S.SoftExpectation, false);
  // Inside a `try`, the slot the conditional is passed to is each arm's:
  // into a result-typed parameter its calls go as they are (`try keep(if c
  // then parse(a) else parse(b))`), as a call alone does (coverResult).
  std::optional<ast::Type *> cover;
  if (auto x = S.CoverExpectations.find(node); x != S.CoverExpectations.end()) {
    cover = x->second;
    S.CoverExpectations.erase(x);
  }
  auto visitArm = [&](ast::Expr *arm, ast::Type *want, bool soft) {
    struct OnSomePaths {
      unsigned &Depth;
      explicit OnSomePaths(unsigned &d) : Depth(d) { ++Depth; }
      ~OnSomePaths() { --Depth; }
    } onSomePaths(S.ConditionalOperand);
    if (cover)
      S.CoverExpectations[arm] = *cover;
    // An arm takes the slot's (or the other arm's) type as a value flowing
    // into it does: a literal's elements their types and forms (#368), a
    // number literal its sized type (`if c then x else 5` with `x: i32`).
    // The other arm's is soft: an array literal's elements may widen it to
    // a join of the two (#538).
    return visitInto(arm, want, soft);
  };
  auto *condTy = visit(node->getCondition());
  ast::Type *trueTy = nullptr;
  ast::Type *falseTy = nullptr;
  // One arm runs, so each is checked from the moves after the condition,
  // whichever is typed first, and what follows joins the two, as after an
  // `if` statement (#436): a variable one arm moves may have been moved.
  const MovedMap before = S.MovedVars;
  std::vector<MovedMap> arms;
  if (!expected && needsOtherSide(node->getTrueExpr()) >
                       needsOtherSide(node->getFalseExpr())) {
    falseTy = visitArm(node->getFalseExpr(), nullptr, false);
    arms.push_back(std::exchange(S.MovedVars, before));
    trueTy = visitArm(node->getTrueExpr(), falseTy, true);
  } else {
    trueTy = visitArm(node->getTrueExpr(), expected, softSlot);
    arms.push_back(std::exchange(S.MovedVars, before));
    falseTy = visitArm(node->getFalseExpr(), expected ? expected : trueTy,
                       !expected || softSlot);
  }
  arms.push_back(std::move(S.MovedVars));
  S.joinMoves(arms, "if", node->getLocation());
  if (!condTy || !trueTy || !falseTy)
    return nullptr;

  if (condTy != S.Ctx.getBoolTy()) {
    S.error(node->getCondition()->getLocation(),
            "ternary condition must be 'bool', got '" + typeName(condTy) + "'");
    return nullptr;
  }

  if (trueTy == falseTy) {
    if (ast::isa<ast::SliceType>(trueTy)) {
      S.errorSliceHere(node->getLocation(), trueTy, "a conditional expression");
      return nullptr;
    }
    node->setResolvedType(trueTy);
    return trueTy;
  }

  // The arms join (joinPartForms): classes to their nearest common
  // ancestor, at the top or as parts (#538); a `None` beside a `T`, or a
  // `T?` beside a `U`, to the optional (issue #5, #551); values whose parts
  // differ only in their forms to the stronger (#368).  A class is its
  // ancestor as it is, and any other arm converts into the join as a value
  // into a slot (checkAssignable): a `None` takes it as its type, for the
  // lowering's absent value, a plain value is the optional's present one, a
  // literal takes its parts' types, and a place's unique parts stay its
  // own.  Two `None` arms have no type yet (the test above): the slot the
  // conditional flows into gives it.
  if (ast::Type *joined = S.joinPartForms(trueTy, falseTy, /*values=*/true)) {
    bool ok = true;
    for (auto [arm, armTy] : {std::pair(node->getTrueExpr(), trueTy),
                              std::pair(node->getFalseExpr(), falseTy)})
      ok = (armTy == joined ||
            (ast::isa<ast::ClassType>(armTy) &&
             ast::isa<ast::ClassType>(joined)) ||
            S.checkAssignable(joined, armTy, arm)) &&
           ok;
    if (ok) {
      node->setResolvedType(joined);
      return joined;
    }
  }

  // A result or a set value takes the other arm when it converts into it.
  if (ast::Type *joined = S.joinResultArms(trueTy, falseTy)) {
    // The other arm converts into it (the lowering builds the carrier).
    for (ast::Expr *arm : {node->getTrueExpr(), node->getFalseExpr()})
      if (arm->getResolvedType() != joined)
        arm->setResultCoercion(joined);
    node->setResolvedType(joined);
    return joined;
  }

  S.error(node->getLocation(), "ternary branches have incompatible types '" +
                                   typeName(trueTy) + "' and '" +
                                   typeName(falseTy) + "'");
  return nullptr;
}

// -- Tuples

// A tuple literal's type is the canonical tuple of its element types.  There
// is no contextual typing: `(1, "a")` is `(int, Str)` even when assigned to a
// `(int, Obj)` variable (assignability then applies element-wise, see
// isAssignable).
ast::Type *
Sema::ExprChecker::visitTupleLiteralExpr(ast::TupleLiteralExpr *node) {
  // The slot this literal flows into, if known (see visitExpecting): its
  // element types are the expectations of the elements.  The literal's own
  // type is still its elements' (checkAssignable adopts the slot's types).
  ast::Type *expected = std::exchange(S.LiteralExpectation, nullptr);
  const bool soft = std::exchange(S.SoftExpectation, false);
  auto *expectedTT =
      expected ? ast::dyn_cast<ast::TupleType>(ast::stripOptional(expected))
               : nullptr;
  // A struct slot (nominal) expects nothing of a tuple literal.
  if (expectedTT && (ast::isa<ast::StructType>(expectedTT) ||
                     expectedTT->getArity() != node->getNumElements()))
    expectedTT = nullptr;
  // With no slot, a generic parameter's borrowed elements, as written.
  const ast::Type *modes = std::exchange(S.LiteralModes, nullptr);
  if (expected)
    modes = nullptr;
  std::vector<ast::Type *> elemTys;
  std::vector<ast::Qualifier> elemQuals;
  // A slot's borrowed elements are the literal's (docs/language/09-arrays.md,
  // "Borrowed elements"): `(a, 1)` into a `(view Str, int)` views `a`.
  std::vector<ast::ParamMode> elemModes;
  elemTys.reserve(node->getNumElements());
  elemQuals.reserve(node->getNumElements());
  bool ok = true;
  for (size_t i = 0; i < node->getNumElements(); ++i) {
    ast::Expr *elem = node->getElements()[i];
    ast::Type *want = expectedTT ? expectedTT->getElementType(i) : nullptr;
    ast::ParamMode mode = expectedTT ? expectedTT->getElemMode(i)
                                     : Sema::literalElementMode(modes, i);
    // A place's cell is the element as it is a variable's initializer
    // (givesCell): `(move c, 1)` holds `c`'s cell, and `(c, 1)` would copy
    // it.
    S.WantAtomicHandle = Sema::givesCell(want, elem);
    S.LiteralModes = Sema::literalElementModes(modes, i);
    auto *ty = visitExpecting(elem, want, soft);
    S.LiteralModes = nullptr;
    S.WantAtomicHandle = false;
    // (A borrow is of the value: a cell's is a parameter's or a local's.)
    if (!expectedTT && ty && ast::isa<ast::AtomicType>(ty))
      mode = ast::ParamMode::Value;
    if (!ty) {
      ok = false;
      continue;
    }
    if (ty == S.Ctx.getVoidTy()) {
      S.error(elem->getLocation(), "tuple element " + std::to_string(i) +
                                       " has type 'void' (the expression "
                                       "produces no value)");
      ok = false;
      continue;
    }
    if (ast::isa<ast::TaskType>(ty)) {
      S.error(elem->getLocation(), "a tuple cannot hold a future: a future "
                                   "is held by a variable, a parameter or "
                                   "a result");
      S.noteFutureReported(elem);
      ok = false;
      continue;
    }
    // The tuple owns its elements: a move-only one moves in (#369), and
    // each converts into its element's form (#368), the slot's or, with
    // none, its own (`(1, s)` is an `(int, shared view Node)`, `(m, 1)` with
    // `m: mutex Node` a `(mutex Node, int)`), a result's value's too (#494).  A
    // soft slot's unique form (a conditional's other arm) is no slot's: the
    // element keeps its own, and the arms join (joinPartForms).
    ast::Qualifier q;
    const ast::Qualifier own = ast::isRefType(ty) || ast::resultReference(ty)
                                   ? S.qualifierOf(elem)
                                   : ast::Qualifier{};
    if (expectedTT && !(soft && expectedTT->getElemQual(i).isUnique()))
      q = expectedTT->getElemQual(i);
    else
      q = own;
    // A borrowed element names its value where it is: nothing moves in or
    // is copied, and a `view` may be viewed again.  One with borrowed
    // elements of its own is passed on as it is, as a local of it is.
    const bool borrowed = mode != ast::ParamMode::Value;
    const bool passed = borrowed || ast::holdsBorrow(ty);
    if (passed && !borrowed && !S.checkPassedOn(elem))
      ok = false;
    if (!passed &&
        !S.checkQualifiedFlow(q, elem, "an element of the tuple",
                              elem->getLocation(), /*implicitMove=*/false,
                              /*materialize=*/true, /*stored=*/true))
      ok = false;
    if (ast::isa<ast::SliceType>(ty)) {
      S.errorSliceHere(elem->getLocation(), ty,
                       "tuple element " + std::to_string(i));
      ok = false;
      continue;
    }
    // The tuple holds it: a `view` that shares what it holds is not one.
    if (!passed && !S.checkViewNotStored(elem, ty))
      ok = false;
    if (mode == ast::ParamMode::Inout &&
        !S.checkEditElement(elem, want ? want : ty, i, expectedTT))
      ok = false;
    // A borrowed element's type is the slot's, which its value converts
    // into (checkAssignable, on the whole tuple).
    elemTys.push_back(borrowed && S.isAssignable(want, ty) ? want : ty);
    elemQuals.push_back(q);
    elemModes.push_back(mode);
  }
  if (!ok)
    return nullptr;
  auto *tt = S.Ctx.getTupleType(std::move(elemTys), std::move(elemQuals),
                                std::move(elemModes));
  node->setResolvedType(tt);
  return tt;
}

ast::Type *Sema::ExprChecker::visitTupleIndexExpr(ast::TupleIndexExpr *node) {
  // (WantAtomicHandle is the element's: the tuple is no cell.)
  const bool cellHandle = std::exchange(S.WantAtomicHandle, false);
  auto *recvTy = visit(node->getTuple());
  S.WantAtomicHandle = cellHandle;
  if (!recvTy)
    return nullptr;
  if (auto *st = ast::dyn_cast<ast::StructType>(recvTy)) {
    std::string fields;
    for (const std::string &f : st->getFieldNames())
      fields += (fields.empty() ? "" : ", ") + f;
    S.error(node->getLocation(),
            "tuple index '." + std::to_string(node->getIndex()) +
                "' applied to struct type '" + st->getName() +
                "': a struct's fields are named (" + fields + ")");
    return nullptr;
  }
  // An element cannot be read through an optional tuple (it may be None).
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(recvTy);
      ot && ast::isa<ast::TupleType>(ot->getInnerType())) {
    S.errorOptionalUnwrap(node->getLocation(), ot);
    return nullptr;
  }
  auto *tt = ast::dyn_cast<ast::TupleType>(recvTy);
  if (!tt) {
    S.error(node->getLocation(),
            "tuple index '." + std::to_string(node->getIndex()) +
                "' applied to non-tuple type '" + typeName(recvTy) + "'");
    return nullptr;
  }
  if (node->getIndex() >= tt->getArity()) {
    S.error(node->getLocation(),
            "tuple index '." + std::to_string(node->getIndex()) +
                "' is out of range for type '" + typeName(tt) +
                "' (valid indices are .0 to ." +
                std::to_string(tt->getArity() - 1) + ")");
    return nullptr;
  }
  // Record the receiver's type too: the lowering reads it to pick the element
  // representation without re-deriving the receiver's type.
  node->getTuple()->setResolvedType(tt);
  ast::Type *elemTy = tt->getElementType(node->getIndex());
  // A cell element: the cell where one is wanted, otherwise its value, read
  // atomically (as a field's is).
  if (auto *at = ast::dyn_cast<ast::AtomicType>(elemTy))
    return cellField(node, at);
  node->setResolvedType(elemTy);
  return elemTy;
}

// `a, b = e;` — e must be a tuple whose arity equals the number of targets.
// Each named target follows the binding rule of the corresponding
// single-variable statement: an annotated target is a fresh declaration
// (VarDecl rules: no redeclaration in the current scope, initializer
// assignable to the annotation), a bare name is declared on first use or
// re-assigned if already visible (AssignStmt rules), and `_` discards the
// element.
bool Sema::visitDestructureStmt(ast::DestructureStmt *node) {
  // After a reported failure (the value is in error, is not a tuple, or has
  // the wrong arity) the targets are still bound, so their uses are not
  // reported as undeclared: an annotated target whose type resolves takes that
  // type, any other new target is poisoned, and a visible variable keeps its
  // type.
  // Whether @p target writes its type: `w: weak view` names none, and takes its
  // element's.
  auto writesType = [](const ast::DestructureStmt::Target &target) {
    const auto *qt = target.DeclType
                         ? ast::dyn_cast<ast::QualifiedType>(target.DeclType)
                         : nullptr;
    return target.DeclType && (!qt || qt->getInnerType());
  };
  // @p target's annotation, resolved (an error of its own when it is not).
  auto resolveTarget = [&](const ast::DestructureStmt::Target &target) {
    TypeContext what("destructuring target '" + target.getName() + "'");
    what.setFunction(enclosingFunction());
    ResolvingWeakDecl = target.Weak;
    BorrowsAllowed = true; // a local's
    const SlotType decl = resolveSlot(target.DeclType, target.Loc, what);
    ResolvingWeakDecl = false;
    return decl;
  };
  auto bindTargetsAfterError = [&]() {
    StringSet seen;
    for (const auto &target : node->getTargets()) {
      if (target.isSkip())
        continue;
      const std::string &name = target.getName();
      if (!seen.insert(name).second || isTypeNameForVariable(name))
        continue;
      // A function's name is reported all the same, and poisoned, as in
      // visitAssignStmt.
      if (isFunctionNameForVariable(name)) {
        if (!rebindsPoisonedFunctionName(name)) {
          checkBinderName(name, target.Loc);
          if (!CurrentScope->findOwner(name))
            declarePoisoned(CurrentScope, name);
        }
        continue;
      }
      if (target.DeclType || target.Weak) {
        if (CurrentScope->contains(name))
          continue; // a redeclaration: the existing binding stands
        // A weak target whose type is the element's has none here.
        if (target.Weak && !writesType(target)) {
          declarePoisoned(CurrentScope, name);
          continue;
        }
        if (const SlotType decl = resolveTarget(target); decl.Ty) {
          CurrentScope->declare(name, decl.Ty,
                                decl.Qual.isUnique() ? ast::Qualifier{}
                                                     : decl.Qual);
          if (target.Weak)
            CurrentScope->Kinds[name] = VarKind::Weak;
        } else {
          declarePoisoned(CurrentScope, name);
        }
        continue;
      }
      if (!CurrentScope->findOwner(name))
        declarePoisoned(CurrentScope, name);
    }
    return false;
  };

  auto *valTy = resolveExprType(node->getValue());
  if (!valTy)
    return bindTargetsAfterError();

  // Nor is an optional tuple destructured.
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(valTy);
      ot && ast::isa<ast::TupleType>(ot->getInnerType())) {
    errorOptionalUnwrap(node->getValue()->getLocation(), ot);
    return bindTargetsAfterError();
  }
  auto *tt = ast::dyn_cast<ast::TupleType>(valTy);
  if (!tt || ast::isa<ast::StructType>(valTy)) {
    error(node->getValue()->getLocation(),
          "cannot destructure a value of type '" + typeName(valTy) +
              "'; only tuples can be destructured");
    return bindTargetsAfterError();
  }
  if (tt->getArity() != node->getNumTargets()) {
    error(node->getLocation(),
          "cannot destructure a value of type '" + typeName(tt) + "' into " +
              std::to_string(node->getNumTargets()) + " targets (it has " +
              std::to_string(tt->getArity()) + " elements)");
    return bindTargetsAfterError();
  }
  // An element that is a None no slot typed (`(a, b) = (None, 1);`) would
  // give its target no type (#394).
  if (holdsUntypedNone(tt)) {
    error(node->getValue()->getLocation(),
          "cannot destructure a value of type '" + typeName(tt) +
              "': a None has no type until a slot of an optional type takes "
              "it, and a destructuring stores each element as it is; assign "
              "the None on its own");
    return bindTargetsAfterError();
  }
  // The lowering extracts the elements from this resolved type.
  node->getValue()->setResolvedType(tt);

  // Each element is stored in its target: a move-only one moves (#369).
  // A tuple with borrowed elements (docs/language/10-tuples.md, "Borrowed
  // elements") gives up nothing: each target is checked on its own
  // (borrowedTarget).
  const bool borrows = ast::holdsBorrow(tt);
  bool ok = true;
  for (size_t i = 0; i < tt->getArity() && ok && !borrows; ++i)
    ok = checkViewNotStored(node->getValue(), tt->getElementType(i));
  if (ok && !borrows &&
      !checkCopyRule(node->getValue(), node->getValue()->getLocation()))
    return bindTargetsAfterError();
  // Element @p i of a tuple with borrowed elements into target @p name, a
  // new bare name (@p fresh) or any other: a new name takes a borrowed
  // element as a borrow of its mode, and one with borrowed elements of its
  // own as it is; anything else is copied out, so it is Copyable.
  auto borrowedTarget = [&](size_t i, const std::string &name, bool fresh,
                            ast::SourceLocation loc) {
    const ast::ParamMode mode = tt->getElemMode(i);
    ast::Type *elemTy = tt->getElementType(i);
    if (fresh && mode != ast::ParamMode::Value)
      return true;
    if (fresh && ast::holdsBorrow(elemTy)) {
      const std::string own = movesWithBorrows(elemTy);
      if (own.empty())
        return true;
      error(loc, "cannot pass on element " + std::to_string(i) + " of '" +
                     typeName(tt) + "' to '" + name + "': '" +
                     typeName(elemTy) + "' holds " + own +
                     " of its own, which is not Copyable; an array or a "
                     "tuple with borrowed elements is copied when passed on, "
                     "and never moves");
      return false;
    }
    std::string part;
    if (isCopyable(elemTy, &part))
      return true;
    const std::string what =
        "element " + std::to_string(i) + " of '" + typeName(tt) + "'";
    if (mode != ast::ParamMode::Value)
      error(loc, "cannot copy " + what + " into '" + name + "': it is an '" +
                     ast::paramModeName(mode) + "' element, and '" +
                     typeName(elemTy) +
                     "' is not Copyable; a new name borrows it ('" + name +
                     ", ... = ...;' with '" + name + "' not declared)");
    else
      error(loc, "cannot copy " + what + " into '" + name + "': '" +
                     typeName(elemTy) +
                     "' is not Copyable, and a tuple with "
                     "borrowed elements gives up nothing (it never moves)");
    return false;
  };
  // Element @p i's form (#368) into a target held as @p want: as it is,
  // or a unique reference into a `shared` one (the tuple is a temporary or
  // moved, under the copy rule); else the error, and false.  A result whose
  // value is a reference is held in that reference's form, and named as it
  // (ast::resultReference, #494).
  auto elementFlows = [&](size_t i, ast::Qualifier want,
                          const std::string &name, ast::SourceLocation loc) {
    const ast::Qualifier have = tt->getElemQual(i);
    ast::Type *elemTy = tt->getElementType(i);
    if (ast::Type *held = ast::resultReference(elemTy))
      elemTy = held;
    if (have == want || !ast::isRefType(elemTy) ||
        (have.isUnique() && (want.Form == ast::QualForm::Unique ||
                             want.Form == ast::QualForm::Shared)))
      return true;
    error(loc,
          "cannot store element " + std::to_string(i) + " of the tuple (a '" +
              qualifiedName(have, elemTy) + "') in variable '" + name +
              "', a '" + qualifiedName(want, elemTy) + "': " +
              (have.isUnique() ? std::string("a destructuring makes no cell or "
                                             "frozen object")
                               : std::string("a '") + have.spelling() +
                                     "' reference is stored only as '" +
                                     have.spelling() + "'"));
    return false;
  };
  // Element @p i into a weak variable @p name of type @p varTy, which
  // names a `shared` (`shared`, @p want) object: an element held
  // so (#368), or a literal's None; else the error, and false.
  const auto *literal = ast::dyn_cast<ast::TupleLiteralExpr>(node->getValue());
  auto weakElementFlows = [&](size_t i, ast::Qualifier want,
                              const std::string &name, ast::Type *varTy,
                              ast::SourceLocation loc) {
    const ast::Expr *elem = literal && i < literal->getElements().size()
                                ? literal->getElements()[i]
                                : nullptr;
    if ((elem && ast::isa<ast::NoneLiteral>(elem)) ||
        tt->getElemQual(i) == want)
      return true;
    const char *form = want.Mutable ? "weak" : "weak view";
    error(loc, "cannot store element " + std::to_string(i) +
                   " of the tuple (a '" +
                   qualifiedName(tt->getElemQual(i), tt->getElementType(i)) +
                   "') in variable '" + name + "', a '" + form + " " +
                   typeName(varTy) + "': a '" + form + "' reference names a '" +
                   qualifiedName(want, nullptr) + "' object");
    return false;
  };
  // `w: weak view Node?` (or `w: weak view`, the element's class): a new weak
  // variable, as `w: weak view Node? = e;` declares one (visitVarDecl), naming
  // element @p i.  Declared in its form even when the element is refused.
  auto declareWeakTarget = [&](size_t i,
                               const ast::DestructureStmt::Target &target) {
    const std::string &name = target.getName();
    ast::Type *elemTy = tt->getElementType(i);
    // Its type is the `shared` (`shared view`) form, as a weak VarDecl's:
    // written, or, from another frontend, plain or absent (a bare `weak`'s).
    const auto *qt = target.DeclType
                         ? ast::dyn_cast<ast::QualifiedType>(target.DeclType)
                         : nullptr;
    ast::Qualifier want =
        qt ? qt->getQualifier() : ast::Qualifier{ast::QualForm::Shared, true};
    ast::Type *declTy = elemTy;
    if (writesType(target)) {
      const SlotType decl = resolveTarget(target);
      if (!decl.Ty) {
        declarePoisoned(CurrentScope, name);
        return false;
      }
      declTy = decl.Ty;
      if (qt)
        want = decl.Qual.form();
    } else if (ast::isa<ast::ClassType>(declTy)) {
      declTy = Ctx.getOptionalType(declTy); // `w: weak view` of a `Node`
    }
    if (!checkWeakType(declTy, target.Loc,
                       "destructuring target '" + name + "'")) {
      declarePoisoned(CurrentScope, name);
      return false;
    }
    CurrentScope->declare(name, declTy, want);
    CurrentScope->Kinds[name] = VarKind::Weak;
    // A weak variable is optional: a `Node` element fills a `Node?` one.
    if (!isAssignable(declTy, elemTy)) {
      error(target.Loc, "element " + std::to_string(i) + " of type '" +
                            typeName(elemTy) +
                            "' does not match declared type '" +
                            (want.Mutable ? "weak " : "weak view ") +
                            typeName(declTy) + "' for target '" + name + "'");
      return false;
    }
    return weakElementFlows(i, want, name, declTy, target.Loc);
  };
  StringSet seen;
  for (size_t i = 0; i < node->getNumTargets(); ++i) {
    const auto &target = node->getTargets()[i];
    if (target.isSkip())
      continue;
    const std::string &name = target.getName();
    ast::Type *elemTy = tt->getElementType(i);

    if (!seen.insert(name).second) {
      error(target.Loc, "duplicate target '" + name + "' in destructuring");
      ok = false;
      continue;
    }
    if (rebindsPoisonedFunctionName(name)) {
      ok = false;
      continue;
    }
    if (!checkBinderName(name, target.Loc) || !checkNotSelf(name, target.Loc)) {
      // A function's name is poisoned, as in visitAssignStmt.
      if (isFunctionNameForVariable(name) && !CurrentScope->findOwner(name))
        declarePoisoned(CurrentScope, name);
      ok = false;
      continue;
    }

    if (target.DeclType || target.Weak) {
      // Annotated target: a fresh declaration in the current scope.
      if (CurrentScope->contains(name)) {
        error(target.Loc, "redeclaration of variable '" + name + "'");
        ok = false;
        continue;
      }
      if (target.Weak) {
        if (borrows && !borrowedTarget(i, name, /*fresh=*/false, target.Loc))
          ok = false;
        if (!declareWeakTarget(i, target))
          ok = false;
        continue;
      }
      const auto [declTy, written] = resolveTarget(target);
      // (The form only: a type argument's mark is a declaration's.)
      const ast::Qualifier declQual =
          written.isUnique() ? ast::Qualifier{} : written;
      if (!declTy) {
        declarePoisoned(CurrentScope, name);
        ok = false;
        continue;
      }
      // A destructured element is stored as-is: an `int` element cannot
      // fill an `int?` target (it would need wrapping; unwrap or re-declare).
      if (!isAssignable(declTy, elemTy) ||
          ast::wrapsInOptional(declTy, elemTy)) {
        error(target.Loc, "element " + std::to_string(i) + " of type '" +
                              typeName(elemTy) +
                              "' does not match declared type '" +
                              qualifiedName(declQual, declTy) +
                              "' for target '" + name + "'");
        // The annotation still types the variable, in its form.
        CurrentScope->declare(name, declTy, declQual);
        ok = false;
        continue;
      }
      CurrentScope->declare(name, declTy, declQual);
      // One with borrowed elements is a new local of them; any other
      // target copies its element out.
      if (borrows &&
          !borrowedTarget(i, name, ast::holdsBorrow(declTy), target.Loc))
        ok = false;
      if (!elementFlows(i, declQual, name, target.Loc))
        ok = false;
      continue;
    }

    // Bare name: re-assignment if visible, implicit declaration otherwise.
    // A new one is held as its element is (#368).
    auto *owner = CurrentScope->findOwner(name);
    if (!owner) {
      ast::Qualifier q = tt->getElemQual(i);
      if (q.isUnique())
        q = {};
      else
        q.FromArgument = isArgumentForm(q, elemTy); // a type argument's
      if (borrows && !borrowedTarget(i, name, /*fresh=*/true, target.Loc))
        ok = false;
      CurrentScope->set(name, elemTy, q);
      // A borrowed element's new name is a local borrow of its mode, of
      // what the element names (visitStatements starts it).
      if (borrows && tt->getElemMode(i) == ast::ParamMode::View)
        CurrentScope->Kinds[name] = VarKind::ViewLocal;
      else if (borrows && tt->getElemMode(i) == ast::ParamMode::Inout)
        CurrentScope->Kinds[name] = VarKind::Inout;
      noteDestructured(name, node->getValue(), i);
      continue;
    }
    if (borrows && !borrowedTarget(i, name, /*fresh=*/false, target.Loc)) {
      ok = false;
      continue;
    }
    if (!checkReassignable(name, target.Loc)) {
      ok = false;
      continue;
    }
    if (isOuterScope(owner)) {
      error(target.Loc, "cannot assign to '" + name +
                            "' in a 'parallel for' body: a variable of the "
                            "enclosing function changes only by a reduction");
      ok = false;
      continue;
    }
    auto *varTy = owner->lookup(name);
    // A poisoned variable is re-declared with the element's type.
    if (ast::isa<ast::PoisonType>(varTy)) {
      owner->retype(name, elemTy);
      continue;
    }
    if (!isAssignable(varTy, elemTy) || ast::wrapsInOptional(varTy, elemTy)) {
      error(target.Loc, "cannot assign element " + std::to_string(i) +
                            " of type '" + typeName(elemTy) +
                            "' to variable '" + name + "' of type '" +
                            typeName(varTy) + "'");
      ok = false;
      continue;
    }
    // A weak variable names a `shared` (`shared`) object: an element
    // held so (#368), or a literal's None.
    const ast::Qualifier want = qualifierOfVar(name);
    if (const VarKind k = varKind(name);
        k == VarKind::Weak || k == VarKind::WeakView) {
      if (!weakElementFlows(i, want, name, varTy, target.Loc)) {
        ok = false;
        continue;
      }
    } else if (!elementFlows(i, want, name, target.Loc)) {
      ok = false;
      continue;
    }
    MovedVars.erase(varKey(owner, name)); // assigned again after a move
  }
  return ok;
}

// -- Entry point

SemaContext Sema::run(ast::TranslationUnit *tu) {
  // The answers about what types hold, kept for the run.
  ast::TypeQueryScope typeQueries;
  CurrentScope = nullptr;
  AccumulatedImportContexts.clear();
  OwnSourceName = Diags.getSourceName();
  OwnSourceLines = Diags.getSourceLines();

  // Printing and files are the standard library's (stdlib/io.pkn).

  // Register type-conversion builtins (take unique builtin types — no ownership
  // check needed).
  auto *StrTy = Ctx.getStrTy();
  // The conversions (`Str<int>(n)`, `int<float>(x)`, ...) are not functions:
  // checkConversion handles them (#64).
  declareFunction(names::kString, StrTy, {StrTy}, true);
  // `Str(s)` of a `Str` copies it (#369): it reads a `view`.
  FunctionTable[names::kString].Modes.Modes = {ast::ParamMode::View};
  FunctionTable[names::kString].Modes.Names = {"s"};

  registerBuiltinTraits();

  // Imports go through a resolver, so a prebuilt module (the standard
  // library's) is found too: without the caller's, one with no cache.
  if (!Resolver) {
    modules::ResolverOptions opts;
    opts.ProjectRoot = ProjectRoot;
    opts.FrontendName = FrontendName;
    opts.ReadCache = false;
    opts.WriteCache = false;
    opts.ReadFrontend = readImport;
    OwnedResolver = std::make_shared<modules::ModuleResolver>(
        std::move(opts), modules::ModuleResolver::hostIdentity());
    Resolver = OwnedResolver.get();
  }

  // Process imports before local declarations.
  StringSet localImportStack, localFailedModules;
  unsigned localImportDepth = 0;
  if (!ImportStack)
    ImportStack = &localImportStack;
  if (!FailedModules)
    FailedModules = &localFailedModules;
  if (!ImportDepth)
    ImportDepth = &localImportDepth;
  // A module's own types are named by its hidden qualifier (OwnTypeQualifier).
  if (OpenWorld && !ModuleName.empty()) {
    OwnTypeQualifier = hiddenQualifier(ModuleName);
    Ctx.setOwnTypeQualifier(OwnTypeQualifier);
  }

  claimImportQualifiers(tu->getImports());
  for (auto *imp : tu->getImports())
    processImport(imp);

  visit(tu);
  reportUntypedNones();
  // A binder is poisoned only after its declaration's error was reported, so
  // a program without errors has none, and the poison type never reaches the
  // lowering.  Guard that invariant: never hand such a program on.  An
  // import of a module whose failure another import reported counts no
  // error here (RepeatedImportFailures), and what this module takes from it
  // is poisoned: that report covers it, and the module fails all the same.
  if (PoisonedBindings && !hasErrors() && RepeatedImportFailures == 0) {
    assert(false && "a binder was poisoned without an error being reported");
    error(tu->getLocation(),
          "internal compiler error: a declaration failed without a diagnostic");
  }
  SemaContext result{nullptr,
                     &Ctx,
                     nullptr,
                     !hasErrors() && RepeatedImportFailures == 0,
                     getErrorCount(),
                     RepeatedImportFailures != 0,
                     Diags.getDiagnostics(),
                     std::move(AccumulatedImportContexts),
                     std::move(ForeignInstantiatedClassDecls),
                     std::move(ForeignInstantiatedFuncDecls),
                     std::move(ForeignInstantiatedStructDecls),
                     std::move(ForeignInstantiatedEnumDecls),
                     std::move(ForeignInstantiationSources),
                     OwnedResolver,
                     std::move(ImportedNatives),
                     std::move(ImportedInstanceClassDecls),
                     std::move(ImportedInstanceStructDecls),
                     {OwnSourceName, OwnSourceLines, nullptr, ""},
                     std::move(ForeignMethodClassDecls),
                     std::move(ForeignMethodStructDecls),
                     std::move(ForeignMethodEnumDecls),
                     {},
                     {},
                     {}};
  // The standard library's buffers and boxes, which the lowering takes on
  // Sema's word (SemaContext::BufferTypes).
  for (const auto &[name, ct] : Ctx.getClassTypes())
    if (name == ct->getName() && isMemoryBox(ct))
      result.BoxTypes.insert(name);
  // The structs with generic methods: one that is not generic by its own
  // table, an instance by its template's (whichever block they are in).
  for (const auto &[name, st] : Ctx.getStructTypes()) {
    if (name != st->getName())
      continue; // an alias
    if (bufferElementType(st))
      result.BufferTypes.insert(name);
    auto own = MethodTemplates.find(name);
    bool has = own != MethodTemplates.end() && !own->second.empty();
    if (!has)
      if (const StructInstantiationInfo *info = structInstantiationInfo(st))
        if (auto of = TemplateMethodTemplates.find(info->Template);
            of != TemplateMethodTemplates.end())
          has = !of->second.empty();
    if (has)
      result.GenericMemberTypes.insert(name);
  }
  // The sets live in this frame: a Sema is run once.
  if (ImportStack == &localImportStack)
    ImportStack = nullptr;
  if (FailedModules == &localFailedModules)
    FailedModules = nullptr;
  if (ImportDepth == &localImportDepth)
    ImportDepth = nullptr;
  return result;
}

// -- Conversion constructors (#64, #88)
//
// `Target<Source>(value)` converts a value to a primitive or to `Str`.  Each
// primitive target has a fixed, closed set of specializations (the valid
// sources), and no other type, builtin or user-defined, can be one.  `Str`
// takes every type that has a text (hasText): a scalar through the runtime,
// any other type as its `toString()` (the lowering's showCallOf), and a `Str`
// is itself.  The source is written (`Str<int>(n)`, checkConversion) or
// inferred from the argument's exact type (`Str(n)`, inferConversion).  The
// numeric targets take the sources of their family
// (docs/language/04-strings-and-conversions.md, "Between numbers"), and the
// error of a pair a family leaves out names the rewrite.  The semantics live
// in the lowering (Lowering/LoweringExpr.cpp, emitConversion and the runtime
// table), which both backends inherit.  A primitive does not parse a `Str`:
// that is a method of the string (`s.toInt()`), which the error names.

struct ConversionPair {
  std::string Target;
  std::string Source;
  std::string Spelled; // the rebound callee the lowering dispatches on
};

namespace {

/// The primitive sources, in the order a diagnostic lists them.
constexpr ast::BuiltinType::Kind kConversionSources[] = {
    ast::BuiltinType::Int, ast::BuiltinType::Float, ast::BuiltinType::I8,
    ast::BuiltinType::I16, ast::BuiltinType::I32,   ast::BuiltinType::U8,
    ast::BuiltinType::U16, ast::BuiltinType::U32,   ast::BuiltinType::U64,
    ast::BuiltinType::F16, ast::BuiltinType::F32,   ast::BuiltinType::Bool,
    ast::BuiltinType::Char};

/// Whether `t(x)` takes an `s` (docs/language/04-strings-and-conversions.md,
/// "Between numbers"): every primitive its own value; the float family every
/// number; the unsigned family every integer, `bool` and `char`; the signed
/// family the same and every float, but `int` no `unsigned` (whose low 64
/// bits change its sign rather than narrow it); `bool` and `char` every
/// integer.
bool convertsFrom(ast::BuiltinType::Kind t, ast::BuiltinType::Kind s) {
  using B = ast::BuiltinType;
  if (t == s)
    return true;
  if (B::isFloatKind(t))
    return B::isNumericKind(s);
  if (B::isUnsignedKind(t))
    return B::isIntegerKind(s) || s == B::Bool || s == B::Char;
  if (B::isIntegerKind(t))
    return (B::isIntegerKind(s) && !(t == B::Int && s == B::U64)) ||
           B::isFloatKind(s) || s == B::Bool || s == B::Char;
  if (t == B::Bool || t == B::Char)
    return B::isIntegerKind(s);
  return false;
}

/// The conversions, grouped by target, each group in the order its
/// diagnostics list it: `Str` from every scalar (the runtime's; any other
/// type with a text is Sema::textConversion's), and each primitive from the
/// sources convertsFrom gives it, in kConversionSources' order.
const std::vector<ConversionPair> &conversions() {
  static const std::vector<ConversionPair> kTable = [] {
    using ast::BuiltinType;
    std::vector<ConversionPair> t;
    auto add = [&](const std::string &target, const std::string &source) {
      t.push_back({target, source, target + "<" + source + ">"});
    };
    for (BuiltinType::Kind source : kConversionSources)
      add(names::kString, ast::builtinKindName(source));
    for (BuiltinType::Kind target : kConversionSources)
      for (BuiltinType::Kind source : kConversionSources)
        if (convertsFrom(target, source))
          add(ast::builtinKindName(target), ast::builtinKindName(source));
    return t;
  }();
  return kTable;
}

/// The rewrite of a pair the families leave out, after the target and the
/// source: an `unsigned` into `int`, a float into the unsigned family, a
/// `bool` or a `char` into the float family.  Empty for any other pair.
std::string conversionHint(const std::string &target,
                           const std::string &source) {
  using B = ast::BuiltinType;
  B::Kind t = B::Void;
  B::Kind s = B::Void;
  if (!ast::builtinKindOfName(target, t) || !ast::builtinKindOfName(source, s))
    return {};
  const std::string bits = std::to_string(B::integerBits(t));
  if (t == B::Int && s == B::U64)
    return ": an 'unsigned' can be larger than any 'int'; its method '" +
           std::string(names::kMethodToInt) +
           "()' returns 'int?', None above 9223372036854775807";
  if (B::isUnsignedKind(t) && B::isFloatKind(s))
    return ": convert the '" + source + "' to an 'int' first: '" + target +
           "(int(...))' truncates toward zero, then keeps the low " + bits +
           " bits";
  if (B::isFloatKind(t) && (s == B::Bool || s == B::Char))
    return ": convert the '" + source + "' to an 'int' first: '" + target +
           "(int(...))'";
  return {};
}

/// The specialization set of @p target, for a diagnostic: "int, float, ...".
std::string specializationList(const std::string &target) {
  std::string list;
  for (const auto &c : conversions())
    if (target == c.Target)
      list += (list.empty() ? "" : ", ") + c.Source;
  return list;
}

/// The pair `target<source>`, or nullptr when it is not a specialization.
const ConversionPair *findConversion(const std::string &target,
                                     const std::string &source) {
  for (const auto &c : conversions())
    if (target == c.Target && source == c.Source)
      return &c;
  return nullptr;
}

/// The error of a parse written as a conversion (`int(s)`, `u8<Str>(s)`):
/// no primitive parses a `Str`, the method of `Str` that parses into
/// @p target does (docs/language/04-strings-and-conversions.md, "Parsing a
/// string").  Empty when @p source is not `Str` or @p target has no parse.
std::string parseMovedMessage(const std::string &target,
                              const std::string &source) {
  ast::BuiltinType::Kind kind = ast::BuiltinType::Void;
  if (source != names::kString || !ast::builtinKindOfName(target, kind))
    return {};
  const char *method = ast::strParseMethod(kind);
  if (!method)
    return {};
  return "no specialization of '" + target +
         "' for 'Str': parse a 'Str' with its method '" + method +
         "()', which returns '" + target + "?'";
}

/// The no-match error, for the explicit and the inferred form alike: a
/// parse's names its method, a pair a family leaves out its rewrite
/// (conversionHint), any other lists the target's specializations.
/// Either way the call has no type, so nothing built on it is reported
/// again: a program written for the older parse gets one error at each.
std::string noSpecializationMessage(const std::string &target,
                                    const std::string &source) {
  if (std::string moved = parseMovedMessage(target, source); !moved.empty())
    return moved;
  const std::string miss =
      "no specialization of '" + target + "' for '" + source + "'";
  if (std::string hint = conversionHint(target, source); !hint.empty())
    return miss + hint;
  return miss + "; its specializations are " + specializationList(target);
}

/// The conversion target of a callee: the target itself (`int`), or the
/// target of the spelled form (`int<float>`) a checked call carries, under
/// its printed name (`u64` and `i64` are `unsigned` and `int`).
std::string conversionTargetOf(const std::string &callee) {
  std::string target = callee.substr(0, callee.find('<'));
  ast::BuiltinType::Kind kind;
  if (ast::builtinKindOfName(target, kind))
    return ast::builtinKindName(kind);
  return target;
}

} // namespace

bool Sema::isConversionTarget(std::string_view name) {
  // A call checked once already carries its spelled form (`int<float>`).
  const std::string_view target = name.substr(0, name.find('<'));
  if (target == names::kString)
    return true;
  ast::BuiltinType::Kind kind;
  return ast::builtinKindOfName(target, kind) && kind != ast::BuiltinType::Void;
}

bool Sema::isStrConstruction(ast::CallExpr *node,
                             const std::vector<ast::Type *> &argTypes) const {
  if (node->getCalleeName() != names::kString)
    return false;
  // A wrong argument count is the constructor's arity error; an argument
  // already in error is reported.
  if (argTypes.size() != 1 || !argTypes[0])
    return true;
  // A `Str` is itself; a `Str?` has a text, "None" or the string.
  return typesEqual(argTypes[0], Ctx.getStrTy());
}

bool Sema::textConversion(ast::Type *source, ast::SourceLocation loc,
                          ConversionPair &pair) {
  const std::string name = typeName(source);
  // `Str<Str>(s)` is `s`: the constructor.
  if (typesEqual(source, Ctx.getStrTy())) {
    pair = {names::kString, name, names::kString};
    return true;
  }
  // `Str(None)` (#394): None is no value until an optional's type says
  // which absent value it is.
  if (source == Ctx.getNoneTy()) {
    error(loc, std::string("'") + names::kString +
                   "' cannot convert None: it is the absent value of an "
                   "optional, and nothing here says which");
    return false;
  }
  if (!hasText(source)) {
    const std::string why = noTextReason(source);
    error(loc, std::string("'") + names::kString +
                   "' cannot convert a value of type '" + name +
                   "', which does not implement trait '" +
                   names::kTraitShowable + "'" +
                   (why.empty() ? "" : ": " + why));
    return false;
  }
  pair = {names::kString, name, std::string(names::kString) + "<" + name + ">"};
  return true;
}

ast::Type *Sema::inferConversion(ast::CallExpr *node,
                                 const std::vector<ast::Type *> &argTypes) {
  const std::string target = conversionTargetOf(node->getCalleeName());
  if (argTypes.size() != 1) {
    error(node->getLocation(), "conversion '" + target +
                                   "' takes exactly one argument, got " +
                                   std::to_string(argTypes.size()));
    return nullptr;
  }
  ast::Type *argTy = argTypes[0];
  if (!argTy)
    return nullptr; // already reported
  // A conversion of a cell converts what it holds, as a binary operator's
  // operand is: a place loaded where it was typed, and a cell that is no
  // place -- a `view atomic int` result -- loads here.
  if (auto *at = ast::dyn_cast<ast::AtomicType>(argTy)) {
    argTy = at->getInnerType();
    node->getArguments()[0]->setLoadsCell();
    node->getArguments()[0]->setResolvedType(argTy);
  }
  // The specialization whose source is exactly the argument's type: no
  // widening (an `int` is not a `float`), no unwrapping of an optional.
  const std::string sourceName = typeName(argTy);
  const ConversionPair *pair = findConversion(target, sourceName);
  ConversionPair text;
  if (!pair && target == names::kString) {
    if (!textConversion(argTy, node->getLocation(), text))
      return nullptr;
    pair = &text;
  }
  if (!pair) {
    error(node->getLocation(), noSpecializationMessage(target, sourceName));
    return nullptr;
  }
  return applyConversion(node, pair);
}

ast::Type *Sema::applyConversion(ast::CallExpr *node,
                                 const ConversionPair *pair) {
  ast::Type *result = Ctx.lookupType(pair->Target);
  node->setCalleeName(Ctx.intern(pair->Spelled));
  node->setResolvedType(result);
  return result;
}

ast::Type *Sema::checkConversion(ast::CallExpr *node,
                                 const std::vector<ast::Type *> &argTypes) {
  // The callee is the target (`int`), or its spelled form (`int<float>`) if
  // this call was checked before.
  const std::string target = conversionTargetOf(node->getCalleeName());
  if (node->getTypeArgs().size() != 1) {
    error(node->getLocation(),
          "conversion '" + target +
              "<...>' takes exactly one source type, got " +
              std::to_string(node->getTypeArgs().size()));
    return nullptr;
  }
  TypeContext what("source type of conversion '" + target + "'");
  what.setNoTypeParam(); // a conversion's source is a type of its own
  ast::Type *source =
      resolveType(node->getTypeArgs()[0], node->getLocation(), what);
  if (!source)
    return nullptr;
  const std::string sourceName = typeName(source);
  const std::string spelled = target + "<" + sourceName + ">";

  // A primitive's specializations are a closed set: any other type
  // argument, a user class included, is an error.  `Str` takes every type
  // with a text.
  const ConversionPair *pair = findConversion(target, sourceName);
  ConversionPair text;
  if (!pair && target == names::kString) {
    if (!textConversion(source, node->getLocation(), text))
      return nullptr;
    pair = &text;
  }
  if (!pair) {
    error(node->getLocation(), noSpecializationMessage(target, sourceName));
    return nullptr;
  }

  if (argTypes.size() != 1) {
    error(node->getLocation(), "conversion '" + spelled +
                                   "' takes exactly one argument, got " +
                                   std::to_string(argTypes.size()));
    return nullptr;
  }
  ast::Type *argTy = argTypes[0];
  if (!argTy)
    return nullptr; // already reported
  // `Str<Node?>(None)` (#394): the optional written is the one the None is
  // the absent value of.
  if (argTy == Ctx.getNoneTy() && ast::isa<ast::OptionalType>(source)) {
    giveNoneType(node->getArguments()[0], source);
    argTy = source;
  }
  // The source type is written out, so the argument must have exactly that
  // type: no int -> float promotion, no unwrapping of an optional.
  if (!typesEqual(argTy, source)) {
    if (auto *ot = ast::dyn_cast<ast::OptionalType>(argTy);
        ot && typesEqual(ot->getInnerType(), source)) {
      errorOptionalUnwrap(node->getArguments()[0]->getLocation(), ot);
      return nullptr;
    }
    error(node->getArguments()[0]->getLocation(),
          "argument of '" + spelled + "' has type '" + typeName(argTy) +
              "', expected '" + sourceName + "'");
    return nullptr;
  }
  // (`Str<Str>(s)` makes a new string, so it reads a `view` as any other
  // conversion does, #369.)

  return applyConversion(node, pair);
}

// -- Top-level

void Sema::qualifyOwnTypes(ast::TranslationUnit *tu) {
  if (OwnTypeQualifier.empty())
    return;
  StringSet &own = OwnTypeNames;
  auto rename = [&](auto *decl) {
    own.insert(decl->getName());
    decl->setName(Ctx.intern(canonicalTypeName(decl->getName())));
  };
  for (auto *cd : tu->getClassDecls())
    rename(cd);
  for (auto *sd : tu->getStructDecls())
    rename(sd);
  for (auto *ed : tu->getEnumDecls())
    rename(ed);
  for (auto *cd : tu->getClassDecls())
    if (own.count(cd->getSuperClassName()))
      cd->setSuperClassName(
          Ctx.intern(canonicalTypeName(cd->getSuperClassName())));
  for (auto *cd : tu->getGenericClassDecls())
    if (own.count(cd->getSuperClassName()))
      cd->setSuperClassName(
          Ctx.intern(canonicalTypeName(cd->getSuperClassName())));
  // A block that gives the type parameters names one of them too, unless a
  // generic type has the name (`impl A<T>` for a class `A` is reported as
  // one that is not generic, as in a program).
  StringSet generic;
  for (auto *cd : tu->getGenericClassDecls())
    generic.insert(cd->getName());
  for (auto *sd : tu->getGenericStructDecls())
    generic.insert(sd->getName());
  for (auto *ed : tu->getGenericEnumDecls())
    generic.insert(ed->getName());
  for (auto *im : tu->getImplDecls())
    if (own.count(im->getTypeName()) &&
        (im->getTypeParams().empty() || !generic.count(im->getTypeName())))
      im->setTypeName(Ctx.intern(canonicalTypeName(im->getTypeName())));
}

bool Sema::visitTranslationUnit(ast::TranslationUnit *node) {
  auto own = [&](const auto &decls) {
    for (const auto *d : decls)
      OwnDeclNames.insert(d->getName());
  };
  own(node->getFuncDecls());
  own(node->getGenericFuncDecls());
  own(node->getClassDecls());
  own(node->getGenericClassDecls());
  own(node->getStructDecls());
  own(node->getGenericStructDecls());
  own(node->getEnumDecls());
  own(node->getGenericEnumDecls());
  own(node->getTraitDecls());
  qualifyOwnTypes(node);
  // The module's functions by name, before any binder is checked.
  for (const auto *decls :
       {&node->getFuncDecls(), &node->getGenericFuncDecls()})
    for (const ast::FuncDecl *fd : *decls)
      ModuleFunctionNames.insert(fd->getName());
  bool ok = rejectFreeViewFns(node);
  if (!rejectInferredMethods(node))
    ok = false;
  if (!rejectTopLevelTypePrivate(node))
    ok = false;
  if (!rejectBodyInits(node))
    ok = false;

  // The blocks the `is` lists stand for join the unit's, where each
  // declaration is written (SemaTraitLists.cpp).
  if (!addListImpls(node))
    ok = false;
  // Traits by name first: no other declaration may take one's name.
  if (!declareTraits(node))
    ok = false;
  // `impl` blocks by their class or struct, whose methods they join in
  // populateClasses / populateStructs (a generic class's, in
  // registerGenericTemplates, when instantiated).
  for (auto *im : node->getImplDecls())
    if (im->getTypeParams().empty())
      ImplsByClass[im->getTypeName()].push_back(im);

  Unit = node;

  // Register enum types first so that class fields, parameters, and variable
  // declarations can reference them by name during the passes that follow.
  const std::vector<ast::EnumDecl *> enums = node->getEnumDecls();
  for (auto *ed : node->getEnumDecls())
    if (!visitEnumDecl(ed))
      ok = false;

  // Then the structs' names, as stubs: a class field or a signature may
  // name one.  Their fields come after the classes (populateStructs), as
  // they may name those.
  if (!declareStructs(node))
    ok = false;

  // Register generic class / function templates by name.  They are not
  // checked here; every use below instantiates them on demand (resolveType /
  // resolveGenericCall), so this must precede the first type resolution.
  if (!registerGenericTemplates(node))
    ok = false;

  // Register class types, fields, method signatures, and constructors first, so
  // that function signatures below can name class types (e.g. a function that
  // takes or returns a class).  Method bodies are deferred (checkClassBodies).
  // Every type is named before any is laid out, and what each implements is
  // recorded in between: a bound an instance in a field asks of a type is
  // answered by the type's blocks wherever they are written (#417).
  if (!declareClasses(node->getClassDecls()))
    ok = false;
  recordConformances(node);
  if (!populateClasses())
    ok = false;
  if (!populateStructs())
    ok = false;
  // Then the enums' methods, whose signatures may name any of those types.
  if (!populateEnums(node))
    ok = false;
  // Every type's name is known: the fields of a template that was not
  // instantiated yet are checked as an instantiation's would be, in the
  // order the templates are written.
  std::vector<const ast::Decl *> templates(node->getGenericClassDecls().begin(),
                                           node->getGenericClassDecls().end());
  templates.insert(templates.end(), node->getGenericStructDecls().begin(),
                   node->getGenericStructDecls().end());
  templates.insert(templates.end(), node->getGenericEnumDecls().begin(),
                   node->getGenericEnumDecls().end());
  // By position, never by address, so the order is deterministic; stable,
  // so templates without a position keep the AST's order.
  // NOLINTNEXTLINE(bugprone-nondeterministic-pointer-iteration-order)
  std::stable_sort(templates.begin(), templates.end(),
                   [](const ast::Decl *a, const ast::Decl *b) {
                     return std::pair(a->getLocation().getLineStart(),
                                      a->getLocation().getColumnStart()) <
                            std::pair(b->getLocation().getLineStart(),
                                      b->getLocation().getColumnStart());
                   });
  for (const ast::Decl *tmpl : templates)
    checkTemplateFieldNames(tmpl);
  // And what their public members are written with.
  if (!checkTemplateSurfaces(node))
    ok = false;
  // Then the traits' signatures, which may name the classes, and the
  // `impl` blocks, which record what implements a trait; only then can a
  // template's bounds be checked (SemaTraits.cpp).
  if (!checkTraitDecls(node))
    ok = false;
  if (!checkBlockTraits())
    ok = false;
  if (!checkImplDecls(node))
    ok = false;
  // The enums' `is` lists, which no block stands for.
  for (const ast::EnumDecl *ed : enums)
    if (auto *et = Ctx.lookupEnumType(ed->getName());
        et && !noteEnumTraits(ed, et, {}))
      ok = false;
  // What implements Raisable is known: the error sets' members are checked.
  if (!checkPendingRaisables())
    ok = false;
  if (!checkBoundDecls(node))
    ok = false;
  if (!checkPendingBounds())
    ok = false;
  // The blocks of the traits whose own checks waited for them.
  if (!checkWaitingBlocks())
    ok = false;
  // And what the async methods declared so far return (checkAsyncDecl).
  if (!checkPendingAsyncResults())
    ok = false;

  // Forward-declare every free function's signature next, so that any body —
  // a free function OR a class method — may call any module-level function
  // regardless of the order it is defined.  A function whose declaration was
  // rejected (bad signature, or a name taken by a builtin / class / enum) has
  // no entry of its own; its body is skipped so it is not checked against
  // whatever entry already owns the name.
  std::vector<ast::FuncDecl *> declaredFns;
  declaredFns.reserve(node->getFuncDecls().size());
  for (auto *fn : node->getFuncDecls()) {
    if (declareFunctionSignature(fn))
      declaredFns.push_back(fn);
    else
      ok = false;
  }

  // The functions written `=> expression` with no result type: their
  // bodies first, so every body below sees their result types.  Then what
  // a trait requires of a method whose result is inferred too.
  if (!inferResults(declaredFns))
    ok = false;
  if (!checkPendingInferredChecks(false))
    ok = false;

  if (!checkEntryPoint(node, declaredFns))
    ok = false;

  // Now check class, struct and enum method bodies (they can resolve free
  // functions) …
  if (!node->getClassDecls().empty())
    if (!checkClassBodies())
      ok = false;
  if (!checkStructBodies())
    ok = false;
  if (!checkEnumBodies(node))
    ok = false;

  // … and finally free-function bodies (signatures all registered above;
  // the ones with an inferred result were checked by inferResults).
  for (auto *fn : declaredFns)
    if (!fn->hasInferredResult() && !visitFuncDecl(fn))
      ok = false;

  // Bodies of the instantiations requested so far (and of any they request
  // in turn): checked last, like C++ instantiates at the end of the TU.
  if (!checkPendingInstantiations())
    ok = false;
  if (!checkPendingInferredChecks(true))
    ok = false;
  if (!checkBufferElements())
    ok = false;

  // Each of the module's templates once more, with a move-only class for
  // each parameter without bounds: its copies need `T is Copyable` (#368).
  if (ok && !hasErrors() && !checkCrossedClasses(node))
    ok = false;
  if (ok && !hasErrors() && !checkArchetypes())
    ok = false;

  // Hand the instantiations to the lowering as ordinary declarations.
  injectInstantiations(node);

  // Every body is checked now, and each instantiation is the module's: what
  // a `parallel for` body calls can be judged, and what importers will read.
  if (ok && !hasErrors() && !checkParSafety(node))
    ok = false;
  // And a function that can only call itself is known: the calls each body
  // always makes are over every instantiation too.
  if (ok && !hasErrors() && !checkEndlessRecursion(node))
    ok = false;
  // The suggestions need every body checked, and are noise next to errors.
  if (ok && !hasErrors())
    warnMissingViewFns();
  return ok;
}

// A program's entry point is `fn main() -> int` or `fn main(args: view
// [Str]) -> int` (the lowering's `@main`, which the PIR verifier checks
// again).  Checked
// here so the error has a source location on every frontend (#132).
bool Sema::checkEntryPoint(ast::TranslationUnit *tu,
                           const std::vector<ast::FuncDecl *> &declaredFns) {
  if (EntryPointCheck == EntryPoint::None)
    return true;
  const std::string expected =
      "'fn main() -> int' or 'fn main(args: view [Str]) -> int'";
  for (auto *fn : tu->getGenericFuncDecls())
    if (fn->getName() == names::kMain) {
      // `fn main(args)` is generic only for leaving the type out.
      std::string_view untyped;
      for (const std::string *p : fn->getTypeParams())
        if (untyped.empty())
          untyped = names::untypedParamOf(*p);
      error(fn->getLocation(),
            (untyped.empty() ? std::string("'main' cannot be generic")
                             : "parameter '" + std::string(untyped) +
                                   "' of 'main' needs a type") +
                "; the program's entry point is " + expected);
      return false;
    }
  for (auto *fn : tu->getFuncDecls()) {
    if (fn->getName() != names::kMain)
      continue;
    // A declaration that was rejected was reported already.
    if (std::find(declaredFns.begin(), declaredFns.end(), fn) ==
        declaredFns.end())
      return false;
    const FunctionSig *sig = lookupFunction(names::kMain);
    if (!sig)
      return false;
    bool params = sig->ParamTypes.empty();
    if (sig->ParamTypes.size() == 1 &&
        sig->Modes.mode(0) == ast::ParamMode::View)
      if (auto *st = ast::dyn_cast<ast::SliceType>(sig->ParamTypes[0]))
        params = st->getElementType() == Ctx.getStrTy();
    ast::Type *ret = sig->ReturnType;
    if (auto *tt = ast::dyn_cast<ast::TaskType>(ret))
      ret = tt->getInnerType(); // `async fn main` (the prototype)
    if (ret == Ctx.getIntTy() && params)
      return true;
    std::string actual = "fn main(";
    for (size_t i = 0; i < sig->ParamTypes.size(); ++i) {
      if (i)
        actual += ", ";
      if (sig->Modes.mode(i) != ast::ParamMode::Value)
        actual += std::string(ast::paramModeName(sig->Modes.mode(i))) + " ";
      actual += typeName(sig->ParamTypes[i]);
    }
    actual += ") -> ";
    actual += typeName(sig->ReturnType);
    std::string msg = "the program's entry point must be ";
    msg += expected;
    msg += ", not '";
    msg += actual;
    msg += "'";
    error(fn->getLocation(), msg);
    return false;
  }
  if (EntryPointCheck != EntryPoint::Required)
    return true;
  // Located at the start of the file (which may be empty), not at whatever
  // declaration happens to come first.
  error(ast::SourceLocation(1, 1, 1, 1),
        "program has no entry point 'fn main() -> int' (or "
        "'fn main(args: view [Str]) -> int')");
  return false;
}

// -- Declarations

bool Sema::visitImplDecl(ast::ImplDecl *) { return true; }
bool Sema::visitTraitDecl(ast::TraitDecl *) { return true; }
bool Sema::visitEnumDecl(ast::EnumDecl *node) {
  // Reject names that collide with a builtin, class, function, or existing
  // enum (the primitive type keywords cannot be spelled as identifiers).
  if (!checkDeclNameAvailable(node->getName(), node->getLocation(),
                              DeclKind::Enum))
    return false;

  auto *enumTy = Ctx.registerEnumType(node->getName(), node->getLocation());
  assert(enumTy && "enum name was checked to be free above");

  bool ok = true;
  StringSet seen;
  for (size_t i = 0; i < node->getNumVariants(); ++i) {
    const std::string &variant = *node->getVariants()[i];
    if (!seen.insert(variant).second) {
      error(node->getLocation(), "duplicate variant '" + variant +
                                     "' in enum '" + node->getName() + "'");
      ok = false;
      continue;
    }
    enumTy->addVariant(variant);
    const auto &fields = node->getPayload(i);
    if (fields.empty())
      continue;
    // The variant's fields are a struct of their own, `E::V` (a name no
    // declaration can take), populated with the module's structs
    // (populateStructs): its fields resolve, and are held in place, as a
    // struct's are.  It has no constructor: `E::V(1)` makes the enum.
    const std::string &name =
        Ctx.intern(names::variantStructName(node->getName(), variant));
    auto *sd =
        Ctx.make<ast::StructDecl>(fields.front()->getLocation(), name, fields);
    auto *st = Ctx.registerStructType(name, sd->getLocation());
    st->setVariantOf(enumTy, enumTy->getNumVariants() - 1);
    enumTy->setPayload(enumTy->getNumVariants() - 1, st);
    UnlaidStructs.insert(st);
    DeclaredStructs.push_back(sd);
    EnumPayloadStructs[node->getName()].push_back(name);
  }
  return ok;
}

// -- Statements

bool Sema::visitCompoundStmt(ast::CompoundStmt *node) {
  ScopeGuard guard(*this);
  const bool ok = visitStatements(node->getStatements());
  // The block's futures are spent where it ends (the prototype); a
  // `return`, `break` or `continue` that left it checked them itself.
  if (ok && !FlowEnded)
    checkTasksAwaited(CurrentScope, nullptr, node->getLocation());
  return ok;
}

bool Sema::visitDeclStmt(ast::DeclStmt *node) {
  // A local starts with its initializer's value, a `weak` one without one as
  // `None` (docs/grammar.md section 6).  The parser and the AST interchange
  // reader build no other; an AST that has one is rejected here, before the
  // lowering would leave a reference null.  The variable is still declared
  // with its type, so its uses are checked as usual.  (A for loop's variable
  // and a field are VarDecls with no initializer too, outside a DeclStmt.)
  auto *vd = ast::dyn_cast<ast::VarDecl>(node->getDecl());
  bool ok = true;
  if (vd && vd->getType() && !vd->getInitExpr() && !vd->isWeak()) {
    error(vd->getLocation(), "variable '" + vd->getName() +
                                 "' needs an initial value (only a 'weak' "
                                 "local starts without one, as None)");
    ok = false;
  }
  return visit(node->getDecl()) && ok;
}

bool Sema::visitExprStmt(ast::ExprStmt *node) {
  // Type-check the expression; we discard the type.  An `await t;` keeps the
  // value in `t`, which is no value dropped.
  AwaitStatement = node->getExpr();
  ast::Type *ty = resolveExprType(node->getExpr());
  AwaitStatement = nullptr;
  if (!ty)
    return false;
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(node->getExpr());
      u && u->getOpcode() == ast::UnaryOpcode::Await && u->awaitStores())
    return true;
  if (ast::isa<ast::TaskType>(ty)) {
    // At the expression, as Rule 2's error is: a discard (`_ = f();`)
    // starts the statement at its `_` or `let`.
    error(node->getExpr()->getLocation(),
          "this future is never awaited: 'await' it");
    return false;
  }
  // A result is never dropped (docs/language/20-errors.md, rule 2).
  return checkResultUsed(node->getExpr(), ty);
}

Sema::VarKind Sema::varKind(std::string_view name) const {
  for (const Scope *s = CurrentScope; s; s = s->Parent) {
    if (!s->contains(name))
      continue;
    auto it = s->Kinds.find(name);
    return it == s->Kinds.end() ? VarKind::Plain : it->second;
  }
  return VarKind::Plain;
}

std::string Sema::letSubject(std::string_view name) const {
  for (const Scope *s = CurrentScope; s; s = s->Parent) {
    if (!s->contains(name))
      continue;
    auto it = s->LetSubjects.find(name);
    return it == s->LetSubjects.end() ? std::string() : it->second;
  }
  return std::string();
}

bool Sema::checkReassignable(const std::string &name, ast::SourceLocation loc) {
  if (!checkNotBorrowed(name, loc))
    return false;
  if (std::string why = viewedBy(name, "", /*storing=*/true); !why.empty()) {
    error(loc, why + "; it cannot be assigned");
    return false;
  }
  if (const std::string binding = lookedAtBy(name); !binding.empty()) {
    error(loc, "'" + name + "' cannot be assigned here: 'match' binding '" +
                   binding +
                   "' reads a value of it that runs a '__deinit__' where it "
                   "is replaced, until its arm ends");
    return false;
  }
  if (ast::dyn_cast<ast::SliceType>(CurrentScope->lookup(name))) {
    error(loc, "'" + name + "' is a slice; assign its elements ('" + name +
                   "[i] = ...')");
    return false;
  }
  // Its borrowed elements name what its initializer gave, for as long as it
  // lives (docs/language/09-arrays.md, "Borrowed elements").
  if (ast::Type *t = CurrentScope->lookup(name); t && ast::holdsBorrow(t)) {
    error(loc, "cannot assign to '" + name + "': it has type '" + typeName(t) +
                   "', whose borrowed elements name what its initializer "
                   "gave, for as long as it lives");
    return false;
  }
  switch (varKind(name)) {
  case VarKind::Let:
    error(loc,
          "'" + name + "' is declared with 'let' and cannot be reassigned");
    return false;
  case VarKind::ForVar:
    error(loc, "'" + name +
                   "' is the variable of a 'for' loop and cannot be assigned");
    return false;
  case VarKind::Captured:
  case VarKind::CapturedWeak:
    error(loc, "cannot assign to '" + name +
                   "': the function captures it by copy, and the copy is "
                   "read-only (assign it before the function is made, or "
                   "keep it in an object)");
    return false;
  case VarKind::View:
    error(loc, "cannot assign to 'view' parameter '" + name + "'");
    return false;
  case VarKind::ViewLocal:
    error(loc, "cannot assign to 'view' local '" + name + "'");
    return false;
  case VarKind::ViewBinding:
    error(loc, "cannot assign to '" + name + "': it is bound to a 'view'");
    return false;
  case VarKind::Weak:
  case VarKind::WeakView:
  case VarKind::Plain:
  case VarKind::Inout:
    break;
  }
  return true;
}

bool Sema::visitAssignStmt(ast::AssignStmt *node) {
  // The concurrency prototype: an `atomic` variable changes by its
  // operations; a variable of the function around a `parallel for` only by
  // a reduction.
  if (auto *owner = CurrentScope->findOwner(node->getVarName())) {
    ast::Type *varTy = owner->lookup(node->getVarName());
    if (auto *at = ast::dyn_cast<ast::AtomicType>(varTy)) {
      if (!LambdaStack.empty() && !captureVariable(node->getVarName(), varTy,
                                                   owner, node->getLocation()))
        return false;
      return checkAtomicAssign(node, at);
    }
    if (isOuterScope(owner)) {
      // A reduction changes the variable all the same.
      if (!LambdaStack.empty() && !captureVariable(node->getVarName(), varTy,
                                                   owner, node->getLocation()))
        return false;
      if (!checkReassignable(node->getVarName(), node->getLocation()))
        return false;
      return checkParallelAssign(node, varTy);
    }
  }
  // An existing variable's type is the value's expected type.
  ast::Type *expected = nullptr;
  if (auto *existing = CurrentScope->findOwner(node->getVarName()))
    expected = existing->lookup(node->getVarName());
  if (expected && ast::isa<ast::PoisonType>(expected))
    expected = nullptr; // a poisoned variable takes the value's own type
  // Inside a lambda, assigning a variable of the enclosing function
  // captures it first (and the capture, a read-only copy, is then
  // rejected by checkReassignable below).
  if (expected && !LambdaStack.empty() &&
      !captureVariable(node->getVarName(), expected,
                       CurrentScope->findOwner(node->getVarName()),
                       node->getLocation()))
    return false;
  // A first assignment from an `atomic` place (`m = n`, `h = st.hits`) names
  // the cell, as `let m = n` does (visitVarDecl), so it is refused as the
  // copy of a cell -- with the advice to name the number's type instead --
  // and not read as a snapshot nobody asked for.
  WantAtomicHandle = !CurrentScope->findOwner(node->getVarName()) &&
                     isPlaceChain(node->getValue());
  auto *valTy = resolveExprType(node->getValue(), expected);
  WantAtomicHandle = false;
  const auto &varName = node->getVarName();
  if (!valTy) {
    // The value's error was reported.  A first assignment still declares the
    // variable -- poisoned -- so its uses are not reported as undeclared; an
    // existing variable keeps its type.  A function's name is reported all
    // the same, binding it being an error of its own, so the binding that
    // poisons it always has its error (rebindsPoisonedFunctionName).
    if (isFunctionNameForVariable(varName) &&
        !rebindsPoisonedFunctionName(varName))
      checkBinderName(varName, node->getLocation());
    if (!isTypeNameForVariable(varName) && !CurrentScope->findOwner(varName))
      declarePoisoned(CurrentScope, varName);
    return false;
  }

  // Guard: the target name must not shadow a type, a function or a reserved
  // name.  A function's name is then poisoned, so its uses and assignments
  // that follow are not reported again.
  if (rebindsPoisonedFunctionName(varName))
    return false;
  if (!checkBinderName(varName, node->getLocation())) {
    if (isFunctionNameForVariable(varName) && !CurrentScope->findOwner(varName))
      declarePoisoned(CurrentScope, varName);
    return false;
  }
  // `self` is the method's object, or a struct method's receiver: it names
  // what the method was called on, and cannot name something else.  An
  // enum's method is the exception: its value is a variant, which it has no
  // fields to assign, so `self = E::V` is how a method changes the receiver
  // (#578).
  if (varName == names::kSelf && CurrentClassCtx &&
      !CurrentClassCtx->MethodName.empty() && !CurrentClassCtx->Enum) {
    error(node->getLocation(),
          std::string("cannot assign to 'self'") +
              (CurrentClassCtx->value() ? ": assign its fields instead" : ""));
    return false;
  }
  if (varName == names::kSelf && CurrentClassCtx && CurrentClassCtx->Enum) {
    // A `view fn` reads the value it was called on, whatever its variant.
    if (CurrentClassCtx->ViewMethod) {
      error(node->getLocation(), "'self' is read-only in 'view fn " +
                                     CurrentClassCtx->MethodName + "'");
      return false;
    }
    if (CurrentMethodUse)
      CurrentMethodUse->ChangesSelf = true;
  }
  // The variable is still declared after this error.  A `weak` local may
  // take a `view`: it owns nothing (a `weak` local of a `view` reads as
  // `view`s; a cursor walking a borrowed chain is the usual one).
  // One with borrowed elements is passed on as it is (a reassignment is
  // refused below).
  const bool viewOk = varKind(varName) == VarKind::WeakView ||
                      varKind(varName) == VarKind::Weak ||
                      ast::holdsBorrow(valTy) ||
                      checkViewNotStored(node->getValue(), valTy);

  // Look up the variable in all enclosing scopes.
  auto *owner = CurrentScope->findOwner(varName);
  if (!owner) {
    // First assignment: declare in the current scope.
    if (ast::isa<ast::SliceType>(valTy)) {
      errorSliceHere(node->getLocation(), valTy, "variable '" + varName + "'");
      declarePoisoned(CurrentScope, varName);
      return false;
    }
    if (!checkNotVoidValue(valTy, varName, node->getLocation()) ||
        !checkNotUntypedNone(valTy, varName, node->getLocation())) {
      declarePoisoned(CurrentScope, varName);
      return false;
    }
    // A future is bound once, by a `let` (visitVarDecl).
    if (ast::isa<ast::TaskType>(valTy)) {
      error(node->getLocation(), "a future is bound by 'let': write 'let " +
                                     varName + " = ...'; its 'await' makes '" +
                                     varName +
                                     "' its value, and nothing assigns it");
      declarePoisoned(CurrentScope, varName);
      return false;
    }
    // The prototype: the new variable adopts the value's qualifier.
    const ast::Qualifier q =
        sharesStorage(valTy) ? qualifierOf(node->getValue()) : ast::Qualifier{};
    CurrentScope->set(varName, valTy, q);
    noteWritten(varName, nullptr, node->getValue());
    DeclLoopDepth[varKey(CurrentScope, varName)] = LoopDepth;
    // One with borrowed elements moves or copies nothing in: it borrows
    // what its value names (visitStatements), as a declared one does.
    if (ast::holdsBorrow(valTy))
      return checkPassedOn(node->getValue()) && viewOk;
    if (!checkQualifiedFlow(q, node->getValue(), "variable '" + varName + "'",
                            node->getLocation(), /*implicitMove=*/false,
                            /*materialize=*/true, /*stored=*/true))
      return false;
    return viewOk;
  }

  if (!checkReassignable(varName, node->getLocation()))
    return false;
  // A future (a parameter's: a local's is a `let`) is bound once, and its
  // `await` makes the variable its value.
  if (ast::Type *heldTy = owner->lookup(varName);
      heldTy && ast::isa<ast::TaskType>(heldTy)) {
    error(node->getLocation(), "'" + varName +
                                   "' is a future, which nothing assigns: its "
                                   "'await' makes it its value");
    return false;
  }
  MovedVars.erase(varKey(owner, varName)); // assigned again after a move
  auto *varTy = owner->lookup(varName);

  // A poisoned variable (its declaration failed) is re-declared by a valid
  // assignment, with the value's type, in the scope that owns it.
  if (ast::isa<ast::PoisonType>(varTy)) {
    owner->retype(varName, valTy);
    return viewOk;
  }

  if (!checkAssignable(varTy, valTy, node->getValue())) {
    if (!diagnoseOptionalNarrowing(node->getLocation(), varTy, valTy))
      error(node->getLocation(), "cannot assign value of type '" +
                                     typeName(valTy) + "' to variable '" +
                                     varName + "' of type '" + typeName(varTy) +
                                     "'");
    return false;
  }
  // A `weak` variable owns nothing: assigning it copies no owner.  It
  // names a `shared` object (`weak`, a `shared` one).
  const VarKind kind = varKind(varName);
  if ((kind == VarKind::Weak || kind == VarKind::WeakView) &&
      !checkWeakStore(node->getValue(), qualifierOfVar(varName),
                      CurrentScope->lookup(varName),
                      "variable '" + varName + "'", node->getLocation()))
    return false;
  // (A variable is storage a string is changed in place through, an
  // `edit` binding the storage of its lender's: #363.)
  if (kind != VarKind::Weak && kind != VarKind::WeakView &&
      !checkQualifiedFlow(qualifierOfVar(varName), node->getValue(),
                          "variable '" + varName + "'", node->getLocation(),
                          /*implicitMove=*/false, /*materialize=*/true,
                          /*stored=*/true))
    return false;

  return viewOk;
}

bool Sema::visitReturnStmt(ast::ReturnStmt *node) {
  if (ParallelStack.size() > ReturnParallelBase) {
    error(node->getLocation(), "'return' cannot leave a 'parallel for' body");
    return false;
  }
  if (LockDepth > ReturnLockBase) {
    error(node->getLocation(), "'return' cannot leave a 'lock' block");
    return false;
  }
  if (node->getReturnValue()) {
    // An `atomic` result (the prototype) takes an `atomic` place's handle;
    // any other value makes a new cell (checkAssignable).
    WantAtomicHandle =
        cellSlot(CurrentReturnType) && isPlaceChain(node->getReturnValue());
    // Into a result the value flows as its success (docs/language/
    // 20-errors.md, "Conversions").
    ast::Type *expectRet = CurrentReturnType;
    if (auto *rf =
            expectRet ? ast::dyn_cast<ast::FallibleType>(expectRet) : nullptr)
      expectRet = rf->getSuccessType();
    auto *valTy = resolveExprType(node->getReturnValue(), expectRet);
    WantAtomicHandle = false;
    // Rule 1's errors in an inferred result's expression, with that result.
    if (!CurrentReturnType)
      reportInferredExits(valTy);
    if (!valTy)
      return false;
    if (CurrentResult.Mode != ast::ParamMode::Value &&
        !checkNotMutex(node->getReturnValue(), node->getLocation()))
      return false;
    // A function that returns nothing returns no value, not one of `void`
    // (an inferred result reports it with its inference).
    if (valTy == Ctx.getVoidTy() && CurrentReturnType == Ctx.getVoidTy()) {
      error(node->getLocation(),
            "return value has type 'void' (the expression produces no "
            "value): make it a statement, then 'return;'");
      return false;
    }
    // A returned local or by-value parameter leaves as by `move`, so its
    // value is fresh: its unique parts convert (#368).
    const ast::Expr *savedImplicit = std::exchange(
        ImplicitMoveSource, CurrentResult.Mode == ast::ParamMode::Value
                                ? node->getReturnValue()
                                : nullptr);
    const bool assignable =
        !CurrentReturnType ||
        checkAssignable(CurrentReturnType, valTy, node->getReturnValue());
    ImplicitMoveSource = savedImplicit;
    // A result whose set is larger than the function's (rule 1), or one of
    // its errors, which leaves only by `raise`.
    if (!assignable &&
        (reportReturnedSet(node, valTy) || reportReturnedError(node, valTy)))
      return false;
    if (!assignable) {
      if (!diagnoseOptionalNarrowing(node->getLocation(), CurrentReturnType,
                                     valTy))
        error(node->getLocation(),
              "return value of type '" + typeName(valTy) +
                  "' does not match function return type '" +
                  typeName(CurrentReturnType) + "'");
      return false;
    }
    // An inferred result (`=> x`) is held as its value is, as an inferred
    // variable is (#368): `fn(n: shared view Node) => n` gives a `shared view
    // Node`.
    if (!CurrentReturnType && CurrentResult.Mode == ast::ParamMode::Value)
      if (const ast::Qualifier q = qualifierOf(node->getReturnValue());
          q.isSharedForm() || q.Form == ast::QualForm::Mutex)
        CurrentResultQual = q; // a type argument's mark too
    // The result is an owning slot of the caller's (the prototype).  A
    // returned local or by-value parameter leaves as by `move`: a `return`
    // is always its last use.
    if (CurrentResult.Mode == ast::ParamMode::Value &&
        !checkQualifiedFlow(CurrentResultQual, node->getReturnValue(),
                            "the result", node->getLocation(),
                            /*implicitMove=*/true))
      return false;
    // A borrowed result is a borrow of what the function was given.
    if (CurrentResult.Mode != ast::ParamMode::Value) {
      std::string why = borrowedResultError(node->getReturnValue());
      // The caller writes the storage as the result's type, so no
      // conversion can happen (not a subclass to its base).
      if (why.empty() && CurrentResult.Mode == ast::ParamMode::Inout &&
          !typesEqual(valTy, CurrentReturnType))
        why = "an 'edit' result has type '" + typeName(CurrentReturnType) +
              "', but what it returns has type '" + typeName(valTy) + "'";
      // Nor in form (#368), as an `edit` parameter takes it: a plain
      // `-> edit C` names a unique or a `shared` slot (an `edit`
      // takes either), and a type argument's form names exactly its own
      // (`-> edit T` with T = `shared Node`).
      if (const ast::Qualifier have = qualifierOf(node->getReturnValue());
          why.empty() && CurrentResult.Mode == ast::ParamMode::Inout &&
          ast::isRefType(valTy) &&
          !(CurrentResultQual.Form == ast::QualForm::Unique &&
            (have.Form == ast::QualForm::Unique ||
             have == ast::Qualifier{ast::QualForm::Shared, true})) &&
          !(have == CurrentResultQual))
        why = "an 'edit' result is held as '" +
              qualifiedName(CurrentResultQual, CurrentReturnType) +
              "', but what it returns is held as '" +
              qualifiedName(have, valTy) + "'";
      // A `view` of a type argument's shared form, a frozen object's or a
      // cell's lends exactly that form (#368): the template's code may keep
      // a copy of it, as the argument's.  A unique one copies for no T, and
      // a `view` of it reads any form.
      if (why.empty() && CurrentResult.Mode == ast::ParamMode::View &&
          CurrentResultQual.FromArgument &&
          (CurrentResultQual.isSharedForm() ||
           CurrentResultQual.Form == ast::QualForm::Mutex) &&
          ast::isRefType(valTy))
        for (const ast::Expr *b : conditionalBranches(node->getReturnValue())) {
          const ast::Qualifier have = qualifierOf(b);
          if (ast::isa<ast::NoneLiteral>(b) ||
              (have.Form == CurrentResultQual.Form &&
               have.Mutable == CurrentResultQual.Mutable))
            continue;
          why = "a 'view' result of a type argument's form is held as '" +
                qualifiedName(CurrentResultQual, CurrentReturnType) +
                "', but what it returns is held as '" +
                qualifiedName(have, valTy) + "'";
          break;
        }
      // The caller keeps alive the storage it named, not an object reached
      // through a field of another one.
      if (why.empty() && CurrentResult.Mode == ast::ParamMode::Inout)
        why = separateObjectError(node->getReturnValue());
      if (why.empty())
        return true;
      error(node->getReturnValue()->getLocation(), why);
      return false;
    }
    // Every future of the function is spent before it returns (the
    // prototype); the result's own flow spent one returned as it is.
    checkTasksAwaitedUpTo(FunctionScope ? FunctionScope->Parent : nullptr,
                          "return", node->getLocation());
    return checkViewNotReturned(node->getReturnValue(), valTy);
  }
  // void return
  if (CurrentReturnType && !returnsNoValue(CurrentReturnType)) {
    error(node->getLocation(), "non-void function must return a value");
    return false;
  }
  checkTasksAwaitedUpTo(FunctionScope ? FunctionScope->Parent : nullptr,
                        "return", node->getLocation());
  return true;
}

bool Sema::visitIfStmt(ast::IfStmt *node) {
  // Type-check the condition — must be bool.
  auto *condTy = resolveExprType(node->getCondition());
  if (!condTy)
    return false;
  if (condTy != Ctx.getBoolTy()) {
    error(node->getCondition()->getLocation(),
          "if condition must be 'bool', got '" + typeName(condTy) + "'");
    return false;
  }

  bool ok = true;
  // Each branch starts from the moves before the `if`; what follows the
  // `if` joins the branches that reach it (the prototype's move analysis).
  const MovedMap before = MovedVars;
  std::vector<MovedMap> paths;
  // Type-check the then branch.
  FlowEnded = false;
  if (!visit(node->getThenBranch()))
    ok = false;
  const bool thenEnded = FlowEnded;
  if (!thenEnded)
    paths.push_back(MovedVars);
  // Type-check the else branch (if present).
  MovedVars = before;
  FlowEnded = false;
  if (node->hasElse() && !visit(node->getElseBranch()))
    ok = false;
  const bool elseEnded = node->hasElse() && FlowEnded;
  if (!elseEnded)
    paths.push_back(std::move(MovedVars));
  joinMoves(paths, "if", node->getLocation());
  FlowEnded = thenEnded && elseEnded;
  return ok;
}

bool Sema::visitWhileStmt(ast::WhileStmt *node) {
  // The condition runs before every iteration, so what it moves or awaits
  // is moved in the loop: it is checked inside the loop's moves.
  beginLoopMoves(node->getLocation());
  // Type-check the condition — must be bool.
  auto *condTy = resolveExprType(node->getCondition());
  if (condTy && condTy != Ctx.getBoolTy()) {
    error(node->getCondition()->getLocation(),
          "while condition must be 'bool', got '" + typeName(condTy) + "'");
    condTy = nullptr;
  }
  if (!condTy) {
    FlowEnded = true; // nothing of the loop is checked
    finishLoopMoves();
    FlowEnded = false;
    return false;
  }

  // The loop ends after its condition has run, an iteration or none.
  LoopMoveStack.back().NoIteration = MovedVars;

  // Type-check the body inside a loop context.
  ++LoopDepth;
  bool ok = visit(node->getBody());
  --LoopDepth;
  finishLoopMoves();
  return ok;
}

bool Sema::visitForStmt(ast::ForStmt *node) {
  ast::VarDecl *var = node->getVar();
  // `for _ in ...` binds no name.
  const std::string &name = var->getName();
  const bool discard = name.empty();
  const std::string shown = discard ? "_" : name;
  bool ok = discard || (checkBinderName(name, var->getLocation()) &&
                        checkNotSelf(name, var->getLocation()));
  auto isInteger = [](ast::Type *t) {
    const auto *bt = ast::dyn_cast<ast::BuiltinType>(t);
    return bt && bt->isInteger();
  };

  // The variable's type: its annotation, or the range's.
  ast::Type *varTy = nullptr;
  if (var->getType()) {
    TypeContext what("variable '" + shown + "'");
    what.setNoTypeParam(); // an integer
    varTy = resolveType(var->getType(), var->getLocation(), what);
    if (varTy && !isInteger(varTy)) {
      error(var->getLocation(), "'" + shown + "' has type '" + typeName(varTy) +
                                    "': a 'for' loop's variable is an integer");
      varTy = nullptr;
    }
    if (varTy)
      var->setType(varTy);
    else
      ok = false;
  }

  // The range and the step are evaluated once, before the loop, so they
  // see the names outside it.  A literal end takes the other end's type, as
  // an operand of `<` does, or the annotation's.
  ast::Expr *start = node->getStart();
  ast::Expr *end = node->getEnd();
  ast::Type *startTy = nullptr;
  ast::Type *endTy = nullptr;
  if (varTy) {
    startTy = resolveExprType(start, varTy);
    endTy = resolveExprType(end, varTy);
  } else if (ExprChecker::isNumericLiteral(start) &&
             !ExprChecker::isNumericLiteral(end)) {
    endTy = resolveExprType(end);
    startTy = resolveExprType(start, endTy);
  } else {
    startTy = resolveExprType(start);
    endTy = resolveExprType(end, startTy);
  }
  ast::Type *loopTy = nullptr;
  if (!startTy || !endTy) {
    ok = false;
  } else if (!isInteger(startTy) || !isInteger(endTy)) {
    ast::Expr *bad = isInteger(startTy) ? end : start;
    error(bad->getLocation(),
          "a 'for' loop's range is of integers, not '" +
              typeName(isInteger(startTy) ? endTy : startTy) + "'");
    ok = false;
  } else if (varTy && !typesEqual(startTy, varTy)) {
    error(start->getLocation(), "the start of the range has type '" +
                                    typeName(startTy) + "', but '" + shown +
                                    "' is a '" + typeName(varTy) + "'");
    ok = false;
  } else if (varTy && !typesEqual(endTy, varTy)) {
    error(end->getLocation(), "the end of the range has type '" +
                                  typeName(endTy) + "', but '" + shown +
                                  "' is a '" + typeName(varTy) + "'");
    ok = false;
  } else if (!typesEqual(startTy, endTy)) {
    error(start->getLocation(),
          "the ends of the range have types '" + typeName(startTy) + "' and '" +
              typeName(endTy) + "'; a 'for' loop's range has one type");
    ok = false;
  } else {
    loopTy = startTy;
  }

  // The step is an `int`: positive counts up, negative down.
  if (ast::Expr *step = node->getStep()) {
    ast::Type *stepTy = resolveExprType(step, Ctx.getIntTy());
    if (!stepTy) {
      ok = false;
    } else if (!typesEqual(stepTy, Ctx.getIntTy())) {
      error(step->getLocation(),
            "a 'for' loop's step is an 'int', not '" + typeName(stepTy) + "'");
      ok = false;
    } else if (node->constantStep() == 0) {
      error(step->getLocation(), "a 'for' loop's step cannot be 0");
      ok = false;
    }
  }

  // The variable is bound in a scope of the loop's own, around the body, and
  // is read-only there.
  ScopeGuard guard(*this);
  if (loopTy)
    var->setType(loopTy);
  if (discard) {
    // Nothing to bind.
  } else if (loopTy) {
    CurrentScope->set(name, loopTy, {});
  } else {
    declarePoisoned(CurrentScope, name);
  }
  if (!discard)
    CurrentScope->Kinds[name] = VarKind::ForVar;
  // A `parallel for` (the concurrency prototype): its variable, and what
  // its body declares, are an iteration's own.
  if (node->isParallel() && LockDepth > 0) {
    error(node->getLocation(), "a 'parallel for' cannot run in a 'lock' block");
    return false;
  }
  if (node->isParallel())
    ParallelStack.push_back({node, CurrentScope, LoopDepth + 1, false, {}, {}});
  if (!discard)
    DeclLoopDepth[varKey(CurrentScope, name)] = LoopDepth + 1;
  beginLoopMoves(node->getLocation());
  ++LoopDepth;
  bool bodyOk = visit(node->getBody());
  --LoopDepth;
  finishLoopMoves();
  if (node->isParallel()) {
    if (!checkReductionsNotRead(ParallelStack.back()) ||
        !checkWrittenArraysNotRead(ParallelStack.back()))
      bodyOk = false;
    ParallelStack.pop_back();
  }
  return ok && bodyOk;
}

// `lock c as v: edit|view { }` (the concurrency prototype): the cell is a
// `mutex` place; the binding is a local borrow of its contents for the
// block, which holds the lock to its end.
bool Sema::visitLockStmt(ast::LockStmt *node) {
  if (LockDepth > 0) {
    error(node->getLocation(), "a 'lock' block cannot hold another 'lock'");
    return false;
  }
  // Only the operand itself is the cell the block takes: a cell on the way
  // to it, or read in an argument of it, is reached with no lock.
  LockOperand = node->getCell();
  ast::Type *cellTy = resolveExprType(node->getCell());
  LockOperand = nullptr;
  if (!cellTy)
    return false;
  const ast::Qualifier cellQ = qualifierOf(node->getCell());
  bool isCell = cellQ.Form == ast::QualForm::Mutex;
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(node->getCell()))
    for (ast::Expr *b : conditionalBranches(te))
      isCell = isCell && qualifierOf(b).Form == ast::QualForm::Mutex &&
               ast::stripOptional(b->getResolvedType()) ==
                   ast::stripOptional(cellTy);
  if (!isCell) {
    error(node->getCell()->getLocation(),
          "'" + placeText(node->getCell()) +
              "' is not a 'mutex': a 'lock' block takes a 'mutex' variable, "
              "field or parameter");
    return false;
  }
  if (ast::isa<ast::OptionalType>(cellTy)) {
    error(node->getCell()->getLocation(),
          "'" + placeText(node->getCell()) +
              "' may be None: 'match' it, and lock the cell its arm binds");
    return false;
  }
  // A result's form is its value's (#549): its cell is there once a
  // `match` has taken the value out.
  if (ast::isa<ast::FallibleType>(cellTy)) {
    error(node->getCell()->getLocation(),
          "'" + placeText(node->getCell()) +
              "' may hold an error: 'match' it, and lock the cell its "
              "success arm binds");
    return false;
  }
  ast::VarDecl *b = node->getBinding();
  if (!checkBinderName(b->getName(), b->getLocation()) ||
      !checkNotSelf(b->getName(), b->getLocation()))
    return false;
  b->setType(cellTy);
  ScopeGuard guard(*this);
  CurrentScope->declare(b->getName(), cellTy,
                        ast::Qualifier{ast::QualForm::Unique,
                                       b->getMode() == ast::ParamMode::Inout});
  CurrentScope->Kinds[b->getName()] = b->getMode() == ast::ParamMode::View
                                          ? VarKind::ViewLocal
                                          : VarKind::Inout;
  DeclLoopDepth[varKey(CurrentScope, b->getName())] = LoopDepth;
  ++LockDepth;
  const unsigned savedLockLoops = std::exchange(LockLoopBase, LoopDepth);
  const bool ok = visit(node->getBody());
  LockLoopBase = savedLockLoops;
  --LockDepth;
  return ok;
}

bool Sema::visitBreakStmt(ast::BreakStmt *node) {
  if (LoopDepth == 0) {
    error(node->getLocation(), "'break' outside of a loop");
    return false;
  }
  if (LockDepth > 0 && LoopDepth <= LockLoopBase) {
    error(node->getLocation(), "'break' cannot leave a 'lock' block");
    return false;
  }
  // The `parallel for`'s own iterations cannot be left early; a loop in its
  // body can.
  if (ParallelStack.size() > ReturnParallelBase &&
      LoopDepth <= ParallelStack.back().LoopBase) {
    error(node->getLocation(),
          "'break' cannot be used in a 'parallel for' body");
    return false;
  }
  // The moves so far leave the loop by this path; the futures of the
  // scopes inside the loop are spent before it (the prototype).
  if (!LoopMoveStack.empty()) {
    checkTasksAwaitedUpTo(LoopMoveStack.back().Outer, "break",
                          node->getLocation());
    LoopMoveStack.back().Breaks.push_back(MovedVars);
  }
  FlowEnded = true;
  return true;
}

bool Sema::visitContinueStmt(ast::ContinueStmt *node) {
  if (LoopDepth == 0) {
    error(node->getLocation(), "'continue' outside of a loop");
    return false;
  }
  if (LockDepth > 0 && LoopDepth <= LockLoopBase) {
    error(node->getLocation(), "'continue' cannot leave a 'lock' block");
    return false;
  }
  // It ends the iteration of a `parallel for` it is directly in.
  if (ParallelStack.size() > ReturnParallelBase &&
      LoopDepth <= ParallelStack.back().LoopBase)
    ParallelStack.back().SawContinue = true;
  // The next iteration starts here; the futures of the scopes inside
  // the loop are spent before it (the prototype).
  if (!LoopMoveStack.empty()) {
    checkTasksAwaitedUpTo(LoopMoveStack.back().Outer, "continue",
                          node->getLocation());
    checkLoopIteration(LoopMoveStack.back(), node->getLocation());
  }
  FlowEnded = true;
  return true;
}

// -- Declarations

/// Returns true if every control-flow path through `stmts` ends in a
/// ReturnStmt: a conservative syntactic check that catches the common
/// "missing return" cases without a CFG.
bool detail::blockAlwaysReturns(const std::vector<ast::Stmt *> &stmts) {
  if (stmts.empty())
    return false;
  for (int i = (int)stmts.size() - 1; i >= 0; --i)
    if (detail::stmtAlwaysReturns(stmts[i]))
      return true;
  return false;
}

namespace {

/// Whether a `break` in @p s leaves the loop @p s is the body of: one in a
/// nested loop leaves that loop instead.
bool breaksOut(const ast::Stmt *s) {
  if (!s)
    return false;
  if (ast::isa<ast::BreakStmt>(s))
    return true;
  if (const auto *cs = ast::dyn_cast<ast::CompoundStmt>(s)) {
    for (const ast::Stmt *x : cs->getStatements())
      if (breaksOut(x))
        return true;
    return false;
  }
  if (const auto *is = ast::dyn_cast<ast::IfStmt>(s))
    return breaksOut(is->getThenBranch()) || breaksOut(is->getElseBranch());
  if (const auto *ms = ast::dyn_cast<ast::MatchStmt>(s)) {
    for (const ast::MatchArm *arm : ms->getArms())
      if (breaksOut(arm->getBody()))
        return true;
    return false;
  }
  return false; // a nested loop, or a statement that holds none
}

} // namespace

bool detail::stmtAlwaysReturns(ast::Stmt *s) {
  // A `raise` leaves as a `return` does (docs/language/20-errors.md).
  if (ast::isa<ast::ReturnStmt>(s) || ast::isa<ast::RaiseStmt>(s))
    return true;
  // `while True` with no `break` out of it never falls through: it is left
  // only by a `return`.
  if (auto *ws = ast::dyn_cast<ast::WhileStmt>(s)) {
    const auto *cond = ast::dyn_cast<ast::BoolLiteral>(ws->getCondition());
    return cond && cond->getValue() && !breaksOut(ws->getBody());
  }
  if (auto *ifStmt = ast::dyn_cast<ast::IfStmt>(s)) {
    if (!ifStmt->getElseBranch())
      return false;
    return detail::stmtAlwaysReturns(ifStmt->getThenBranch()) &&
           detail::stmtAlwaysReturns(ifStmt->getElseBranch());
  }
  if (auto *cs = ast::dyn_cast<ast::CompoundStmt>(s))
    return detail::blockAlwaysReturns(cs->getStatements());
  if (auto *ms = ast::dyn_cast<ast::MatchStmt>(s)) {
    for (ast::MatchArm *arm : ms->getArms())
      if (!detail::blockAlwaysReturns(arm->getBody()->getStatements()))
        return false;
    return detail::matchIsExhaustive(ms);
  }
  return false;
}

bool detail::matchIsExhaustive(ast::MatchStmt *ms) {
  ast::Type *subjTy = ms->getSubject()->getResolvedType();
  auto *optTy = ast::dyn_cast<ast::OptionalType>(subjTy); // null-safe
  bool hasWildcard = false;
  unsigned variantArms = 0;               // enum-subject variant arms
  bool trueArm = false, falseArm = false; // bool-subject literal coverage
  bool noneArm = false, innerArm = false; // optional-subject coverage
  // A class subject: an arm naming its class (or a superclass) matches every
  // object it holds (#471).
  auto *subjCt = ast::dyn_cast<ast::ClassType>(subjTy); // null-safe
  bool classArm = false;
  for (ast::MatchArm *arm : ms->getArms()) {
    if (arm->isWildcard()) {
      hasWildcard = true;
    } else if (!arm->isLiteral()) {
      ++variantArms; // an enum/type-name (bare-variant) arm
      // For `T?` the arm naming T itself matches every non-None value.
      if (optTy && arm->getArmType() == optTy->getInnerType())
        innerArm = true;
      if (auto *armCt = ast::dyn_cast<ast::ClassType>(arm->getArmType());
          subjCt && armCt && subjCt->isSubtypeOf(armCt))
        classArm = true;
    } else if (ast::isa<ast::NoneLiteral>(arm->getLiteralPattern())) {
      noneArm = true;
    } else if (auto *bl =
                   ast::dyn_cast<ast::BoolLiteral>(arm->getLiteralPattern())) {
      if (bl->getValue())
        trueArm = true;
      else
        falseArm = true;
    }
  }
  if (hasWildcard)
    return true;
  // A `match` on a result handles every case (Sema reports one that does
  // not); one on a set value, every member, or the arms above a `_`.  An
  // arm naming a superclass of members takes them (#471).
  if (subjTy && ast::isa<ast::FallibleType>(subjTy))
    return true;
  if (auto *st = subjTy ? ast::dyn_cast<ast::ErrorSetType>(subjTy) : nullptr) {
    std::vector<ast::Type *> left = st->getMembers();
    for (ast::MatchArm *arm : ms->getArms())
      if (!arm->isWildcard() && !arm->isLiteral()) {
        if (auto *named = arm->getArmType() ? ast::dyn_cast<ast::ErrorSetType>(
                                                  arm->getArmType())
                                            : nullptr)
          for (ast::Type *m : named->getMembers())
            std::erase(left, m);
        else if (auto *armCt = ast::dyn_cast<ast::ClassType>(arm->getArmType()))
          std::erase_if(left, [&](ast::Type *m) {
            auto *mc = ast::dyn_cast<ast::ClassType>(m);
            return mc && mc->isSubtypeOf(armCt);
          });
        else
          std::erase(left, arm->getArmType());
      }
    return left.empty();
  }
  // A wildcard-less match is exhaustive iff its arms cover the whole value
  // domain of the subject: every variant of an enum subject, both True and
  // False literals for a bool subject, the subject's class for a class
  // subject, or — for an optional subject — the `None` case plus the
  // wrapped type itself (a strict subclass arm covers only the objects of
  // its class and its subclasses).  Sema has already validated the arms
  // (these analyses run only after the body type-checks cleanly), so each
  // variant arm names a distinct, valid variant — counting them suffices.
  if (!subjTy)
    return false;
  if (classArm)
    return true;
  if (optTy)
    return noneArm && innerArm;
  if (auto *et = ast::dyn_cast<ast::EnumType>(subjTy))
    return variantArms == et->getNumVariants();
  if (auto *bt = ast::dyn_cast<ast::BuiltinType>(subjTy))
    if (bt->getTypeKind() == ast::BuiltinType::Bool)
      return trueArm && falseArm;
  return false;
}

bool Sema::declareFunctionSignature(ast::FuncDecl *node) {
  // `Self` in a `static fn` is its type, wherever it is declared from.
  struct SelfGuard {
    Sema &S;
    ast::Type *SavedType;
    bool SavedFixed;
    ~SelfGuard() {
      S.SelfType = SavedType;
      S.SelfFixed = SavedFixed;
    }
  } selfGuard{*this, SelfType, SelfFixed};
  SelfType = staticFnOwner(node);
  SelfFixed = true;
  // The name must not be taken by a builtin, a class (constructor), an enum,
  // or an earlier function.  Checked first so that the collision — not some
  // unrelated type error in the signature — is what gets reported.
  if (!checkDeclNameAvailable(node->getName(), node->getLocation(),
                              DeclKind::Function))
    return false;

  // Resolve return type.  Resolved annotations are written back into the
  // declaration so the lowering sees canonical types (never a parser stub or a
  // generic type application).
  // `fn double(x: int) => x * 2;` has no result type until its body is
  // checked (inferResults): none is registered, and what is checked of the
  // result here is checked then.
  const bool inferred = node->hasInferredResult() && !node->getReturnType();
  ast::Type *retTy = inferred ? nullptr : Ctx.getVoidTy();
  // Whether the result is written with `!` (rule 2 in an instance's body),
  // before the canonical type is written back.
  noteWrittenResult(node);
  if (node->getReturnType()) {
    TypeContext what("function '" + node->getName() + "' return type");
    what.setFunction(node);
    allowFuture();
    const SlotType ret =
        resolveSlot(node->getReturnType(), node->getLocation(), what);
    retTy = ret.Ty;
    if (!retTy) {
      // Calls by its name are follow-ons of the reported error (#89).
      ErroneousNames.insert(node->getName());
      return false;
    }
    if (ast::Qualifier q = ret.Qual; !q.isUnique()) {
      if (!checkBorrowQualifier(q, node->getReturnType(), node->getResultMode(),
                                "the result of '" + node->getName() + "'",
                                node->getLocation())) {
        ErroneousNames.insert(node->getName());
        return false;
      }
      node->setResultQual(q);
    }
    if (!checkResultWellFormed(node, retTy, node->isNative())) {
      ErroneousNames.insert(node->getName());
      return false;
    }
    node->setReturnType(retTy);
  }

  // Resolve parameter types.  (An instantiation's are its template's,
  // already checked to be distinct.)
  if (node->getName().find('<') == std::string::npos &&
      !checkDistinctParams(node,
                           "function '" + displayName(node->getName()) + "'")) {
    ErroneousNames.insert(node->getName()); // as for the return type
    return false;
  }
  std::vector<ast::Type *> paramTypes;
  for (auto &p : node->getMutableParams()) {
    if (!checkBinderName(p.getName(), p.Loc, /*binds=*/!node->isNative(),
                         "a parameter name")) {
      ErroneousNames.insert(node->getName()); // as for the return type
      return false;
    }
    SliceAllowed = p.Mode != ast::ParamMode::Value; // or a slice
    BorrowsAllowed = true;
    allowFuture(p.Mode);
    TypeContext what("parameter '" + p.getName() + "'");
    what.setFunction(node);
    const auto [ty, q] = resolveValueSlot(p.ParamType, p.Loc, what);
    if (!ty) {
      ErroneousNames.insert(node->getName()); // as for the return type
      return false;
    }
    if (!q.isUnique()) {
      if (!checkBorrowQualifier(q, p.ParamType, p.Mode,
                                "parameter '" + p.getName() + "'", p.Loc)) {
        ErroneousNames.insert(node->getName());
        return false;
      }
      p.Qual = q;
    }
    p.ParamType = ty;
    paramTypes.push_back(ty);
  }

  // A public function cannot hand an importer a type it could not name.
  if (isPublicFunction(node->getName()) &&
      node->getName().find('<') == std::string::npos) {
    const std::string who =
        "'" + displayName(node->getName()) + "' is public but ";
    bool pub = inferred || checkPublicSurface(who + "its result", "function",
                                              retTy, node->getLocation());
    for (auto &p : node->getParams())
      pub = checkPublicSurface(who + "parameter '" + p.getName() + "'",
                               "function", p.ParamType, node->getLocation()) &&
            pub;
    if (!pub) {
      ErroneousNames.insert(node->getName());
      return false;
    }
  }

  if (node->isNative() && !checkNativeSignature(node, retTy, paramTypes)) {
    ErroneousNames.insert(node->getName());
    return false;
  }

  // An `async fn` (the concurrency prototype): a call of it is a task of
  // its result.
  ast::Type *callTy = retTy;
  if (node->isAsync()) {
    // `@main` is the entry point's name, whatever module declares it.
    if (node->getName() == names::kMain && OpenWorld) {
      error(node->getLocation(), "'async fn main' is a program's entry point: "
                                 "a module that others import cannot declare "
                                 "one");
      ErroneousNames.insert(node->getName());
      return false;
    }
    if (!checkAsyncDecl(node, retTy)) {
      ErroneousNames.insert(node->getName());
      return false;
    }
    callTy = taskOf(retTy);
  }
  // An instance's name was free above, but its signature may have made the
  // type of that very name since (`fn Buffer<T>(x: T) -> mem::Buffer<T>`):
  // it is taken, and a struct's or a class's constructor would be replaced.
  if (node->getName().find('<') != std::string::npos &&
      !checkDeclNameAvailable(node->getName(), node->getLocation(),
                              DeclKind::Function))
    return false;
  // Register the function in the function table.
  declareFunction(node->getName(), callTy, paramTypes);
  if (inferred)
    InferredFunctions[node->getName()] = {node, Inference::Pending, nullptr};
  FunctionSig &sig = FunctionTable[node->getName()];
  sig.Modes = ast::paramModes(node->getParams());
  sig.Modes.Result = node->getResultMode();
  sig.Native = node->isNative();
  sig.Async = node->isAsync();
  for (const ast::Param &p : node->getParams())
    sig.ParamQuals.push_back(p.Qual);
  sig.ResultQual = node->getResultQual();
  sig.ResultWrittenPlain = retTy && ast::isa<ast::FallibleType>(retTy) &&
                           PlainWrittenResults.count(node);
  return checkResultDecl(node, /*method=*/false);
}

// A `native fn` (#198) crosses into C with the runtime builtins' convention,
// which only covers scalars, `Str` and `Obj` (and, as a result, `Str?` and
// `Obj?`: a null box is None).  An instance of a generic one passes what its
// template typed by a bare type parameter by address instead, so any type
// crosses there.  Its parameters are checked by checkNativeParamModes (a
// template's when it is registered), and a `view` result is part of a
// `view` or `edit` one; `-> edit` would need C to return an address into
// Paykan storage.
bool Sema::checkNativeSignature(ast::FuncDecl *node, ast::Type *retTy,
                                const std::vector<ast::Type *> &paramTypes) {
  // An enum crosses as its variant's ordinal, an int64_t (one whose variants
  // have fields does not cross).
  auto scalarOrRef = [&](ast::Type *t) {
    if (t == Ctx.getStrTy() || t == Ctx.getObjTy() ||
        (ast::isa<ast::EnumType>(t) && !ast::isPayloadEnum(t)))
      return true;
    auto *bt = ast::dyn_cast<ast::BuiltinType>(t);
    return bt && t != Ctx.getVoidTy();
  };
  bool ok =
      !node->getTypeArgs().empty() || checkNativeParamModes(node, paramTypes);
  auto reject = [&](ast::Type *t, const std::string &what) {
    error(node->getLocation(),
          "native function '" + node->getName() + "': " + what + " '" +
              typeName(t) +
              "' cannot cross into C (int, float, bool, char, a sized "
              "numeric type, an enum without fields, Str and Obj can, Str? "
              "and Obj? as a result, and any type where a generic native "
              "function says 'T')");
    ok = false;
  };
  for (size_t i = 0; i < paramTypes.size(); ++i)
    if (!node->paramByAddress(i) && !scalarOrRef(paramTypes[i]))
      reject(paramTypes[i],
             "parameter '" + node->getParams()[i].getName() + "' of type");
  bool borrowed = false;
  for (const ast::Param &p : node->getParams())
    borrowed |= p.Mode != ast::ParamMode::Value;
  if (node->getResultMode() == ast::ParamMode::Inout) {
    error(node->getLocation(), "native function '" + node->getName() +
                                   "' cannot return 'edit'; a native "
                                   "function returns a copy or a view");
    ok = false;
  } else if (node->getResultMode() == ast::ParamMode::View && !borrowed) {
    error(node->getLocation(),
          "native function '" + node->getName() +
              "' returns a 'view' but has no 'view' or 'edit' parameter for "
              "it to be part of");
    ok = false;
  }
  ast::Type *ret = retTy;
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(retTy))
    ret = ot->getInnerType() == Ctx.getStrTy() ||
                  ot->getInnerType() == Ctx.getObjTy()
              ? ot->getInnerType()
              : retTy;
  if (ret != Ctx.getVoidTy() && !node->resultByAddress() && !scalarOrRef(ret))
    reject(retTy, "result type");
  if (node->getName() == names::kMain) {
    error(node->getLocation(), "'main' cannot be a native function");
    ok = false;
  }
  return ok && checkNativeSymbol(node);
}

// A C symbol names one C function, whose signature its every declaration in
// the program must give (or a backend would declare it twice): a native
// function binding a symbol another one of the module binds, or one the
// runtime defines, must bind it with the same C signature.  The same one
// twice is fine.
bool Sema::checkNativeSymbol(const ast::FuncDecl *node) {
  const std::string &symbol = node->getNativeSymbol();
  // The frontends reject such a symbol; an AST made another way may not.
  if (std::string_view why = names::cSymbolProblem(symbol); !why.empty()) {
    error(node->getLocation(), "the C symbol '" + DiagEngine::verbatim(symbol) +
                                   "' of native function '" +
                                   displayName(node->getName()) + "' " +
                                   std::string(why));
    return false;
  }
  const pir::Signature sig = nativeSignature(Ctx, *node);
  if (pir::isRuntimeSymbol(symbol)) {
    if (const pir::Signature *rt = pir::runtimeSignature(symbol);
        rt && *rt == sig)
      return true;
    error(node->getLocation(),
          "native function '" + displayName(node->getName()) +
              "' binds C symbol '" + symbol +
              "', a function of the runtime, with a different signature");
    return false;
  }
  const std::string file = Diags.getSourceName();
  const std::vector<std::string> *lines = Diags.getSourceLines();
  auto [it, fresh] =
      NativeSymbols.try_emplace(symbol, NativeBinding{node, sig, file, lines});
  if (fresh || it->second.Sig == sig)
    return true;
  const NativeBinding &first = it->second;
  error(node->getLocation(), "native function '" +
                                 displayName(node->getName()) +
                                 "' binds C symbol '" + symbol + "', which '" +
                                 displayName(first.Decl->getName()) +
                                 "' already binds with a different signature");
  // Where the first one is, which may be another file: the program's own
  // native function, when the later one is an instance of a generic native
  // function of the standard library.
  Diags.setSourceInfo(first.File, first.Lines);
  note(first.Decl->getLocation(),
       "'" + displayName(first.Decl->getName()) + "' binds it here");
  Diags.setSourceInfo(file, lines);
  return false;
}

// Only a scalar crosses into C by value.  C borrows anything else, as a
// `view`, or changes it in place, as an `edit`, so a call never shares a
// reference with C.  @p types are the parameters' types; a template's are its
// annotations, so `x: T` is rejected whatever T will be.
bool Sema::checkNativeParamModes(const ast::FuncDecl *node,
                                 const std::vector<ast::Type *> &types) {
  bool ok = true;
  for (size_t i = 0; i < types.size(); ++i) {
    const ast::Param &p = node->getParams()[i];
    // An enum whose variants have fields crosses in no mode
    // (checkNativeSignature says so).
    if (p.Mode != ast::ParamMode::Value ||
        (ast::isa<ast::BuiltinType>(types[i]) && types[i] != Ctx.getVoidTy()) ||
        ast::isa<ast::EnumType>(types[i]) || ast::isTaggedUnion(types[i]))
      continue;
    const std::string ty = typeName(types[i]);
    error(node->getLocation(),
          "native function '" + node->getName() + "': parameter '" +
              p.getName() + "' must be 'view' or 'edit' ('" + p.getName() +
              ": view " + ty +
              "'); only int, float, bool, char, a sized numeric type and "
              "an enum without fields cross into C by value");
    ok = false;
  }
  return ok;
}

bool Sema::visitFuncDecl(ast::FuncDecl *node) {
  // The signature was registered by the forward-declaration pass in
  // visitTranslationUnit, which only visits bodies of successfully declared
  // functions.  Defensive: if the entry is absent anyway, the error was
  // already reported — skip the body to avoid duplicate diagnostics.
  if (!lookupFunction(node->getName()))
    return false;
  if (node->isNative())
    return true; // the body is C (#198)

  // A `static fn` of a class or struct (`C::make`) reaches its type's
  // private members, like a method.
  struct OwnerGuard {
    ast::Type *&Slot, *Saved;
    ~OwnerGuard() { Slot = Saved; }
  } ownerGuard{CurrentStaticOwner, CurrentStaticOwner};
  CurrentStaticOwner = staticFnOwner(node);
  // And `Self` is that type.
  struct SelfGuard {
    Sema &S;
    ast::Type *SavedType;
    bool SavedFixed;
    ~SelfGuard() {
      S.SelfType = SavedType;
      S.SelfFixed = SavedFixed;
    }
  } selfGuard{*this, SelfType, SelfFixed};
  SelfType = CurrentStaticOwner;
  SelfFixed = true;

  // Re-resolve the annotations to set up the body scope (resolveType is
  // idempotent and, for a registered function, is guaranteed to succeed —
  // declareFunctionSignature already wrote the canonical types back).  A
  // result to infer is none yet: the body is checked against none.
  const bool inferring = node->hasInferredResult() && !node->getReturnType();
  ast::Type *retTy = inferring ? nullptr : Ctx.getVoidTy();
  if (node->getReturnType()) {
    allowFuture();
    retTy = resolveType(node->getReturnType(), node->getLocation(),
                        "function '" + node->getName() + "' return type");
  }

  std::vector<ast::Type *> paramTypes;
  for (auto &p : node->getParams()) {
    BorrowsAllowed = true; // as declareFunctionSignature resolved it
    paramTypes.push_back(resolveType(p.ParamType, node->getLocation(),
                                     "parameter '" + p.getName() + "'"));
  }

  // Type-check the body in a new scope with params.
  auto *savedRetTy = CurrentReturnType;
  const ResultContext savedResult = CurrentResult;
  CurrentReturnType = retTy;
  {
    ScopeGuard guard(*this);
    declareParams(node, paramTypes);
    // The concurrency prototype: the function's own moves, futures,
    // loop depths and result qualifier.
    Scope *savedFunctionScope = std::exchange(FunctionScope, CurrentScope);
    std::unordered_map<std::string, ast::SourceLocation> savedTasks =
        std::exchange(TaskLocals, {});
    for (size_t i = 0; i < node->getParams().size(); ++i)
      if (ast::isa<ast::TaskType>(paramTypes[i]))
        TaskLocals[varKey(CurrentScope, node->getParams()[i].getName())] =
            node->getParams()[i].Loc;
    const bool savedAsync = std::exchange(InAsyncFn, node->isAsync());
    const ast::Qualifier savedResultQual =
        std::exchange(CurrentResultQual, node->getResultQual());
    // (A generic instance is checked in the middle of another body: that
    // body's state comes back after.)
    MovedMap savedMoves = std::exchange(MovedVars, {});
    std::vector<LoopMoves> savedLoopMoves = std::exchange(LoopMoveStack, {});
    const bool savedFlowEnded = std::exchange(FlowEnded, false);
    DeclLoopDepth.clear();
    for (const ast::Param &p : node->getParams())
      DeclLoopDepth[varKey(CurrentScope, p.getName())] = 0;
    TryBarrier ownCalls(*this); // checked in the middle of another body
    bool ok = visitBody(node->getBody()->getStatements());
    // The function's futures are spent where its body ends.
    if (ok && !FlowEnded)
      checkTasksAwaited(CurrentScope, nullptr, node->getLocation());
    FunctionScope = savedFunctionScope;
    TaskLocals = std::move(savedTasks);
    MovedVars = std::move(savedMoves);
    LoopMoveStack = std::move(savedLoopMoves);
    FlowEnded = savedFlowEnded;
    InAsyncFn = savedAsync;
    const ast::Qualifier bodyResultQual =
        std::exchange(CurrentResultQual, savedResultQual);
    CurrentReturnType = savedRetTy;
    CurrentResult = savedResult;
    if (!ok)
      return false;
    if (inferring) {
      retTy = inferredResultOf(node);
      if (!retTy)
        return false;
      // The form its `return` gave it (visitReturnStmt).
      if (!bodyResultQual.isUnique()) {
        node->setResultQual(bodyResultQual);
        FunctionTable[node->getName()].ResultQual = bodyResultQual;
      }
    }
    // Non-void functions must always return a value on every path.
    if (!returnsNoValue(retTy) &&
        !detail::blockAlwaysReturns(node->getBody()->getStatements())) {
      error(node->getLocation(), "non-void function '" + node->getName() +
                                     "' does not always return a value");
      return false;
    }
  }
  return true;
}

// -- Inferred results

ast::Type *Sema::returnedType(ast::CompoundStmt *body,
                              const std::string &subject,
                              const std::string &braces) {
  const auto &stmts = body->getStatements();
  const auto *ret =
      stmts.size() == 1 ? ast::dyn_cast<ast::ReturnStmt>(stmts[0]) : nullptr;
  ast::Expr *value = ret ? ret->getReturnValue() : nullptr;
  ast::Type *ty = value ? value->getResolvedType() : nullptr;
  if (!ty)
    return nullptr; // the parser makes the body one `return` of a value
  if (ty == Ctx.getVoidTy()) {
    error(value->getLocation(),
          subject +
              " is the value of its expression, which has none (its "
              "type is 'void'): write its body in braces, '" +
              braces + "'");
    return nullptr;
  }
  // A None no slot typed (#394): the expression gives the result no type.
  if (holdsUntypedNone(ty)) {
    error(value->getLocation(),
          subject + " has no type: None is the absent value of an optional, "
                    "and an inferred result does not say which; write the "
                    "result type ('-> T?')");
    return nullptr;
  }
  return ty;
}

ast::Type *Sema::inferredResultOf(ast::FuncDecl *node) {
  const std::string shown = detail::writtenName(displayName(node->getName()));
  ast::Type *ty = returnedType(node->getBody(), "the result of '" + shown + "'",
                               "fn " + shown + "(...) { ...; }");
  if (!ty)
    return nullptr;
  // What declareFunctionSignature checks of a written result, and
  // checkTemplateSurfaces of a template's.
  const std::string what = "'" + shown + "' is public but its result";
  if (isPublicFunction(node->getName()) &&
      (node->getName().find('<') == std::string::npos
           ? !checkPublicSurface(what, "function", ty, node->getLocation())
           : !checkInferredSurface(node->getName(), what, "function", ty,
                                   node->getLocation())))
    return nullptr;
  node->setReturnType(ty);
  FunctionTable[node->getName()].ReturnType = ty;
  return ty;
}

bool Sema::inferResults(const std::vector<ast::FuncDecl *> &fns) {
  InferenceReady = true;
  bool ok = true;
  for (auto *fn : fns) {
    auto it = InferredFunctions.find(fn->getName());
    if (it == InferredFunctions.end() || it->second.Decl != fn)
      continue;
    if (it->second.State == Inference::Pending)
      inferResultOf(fn->getName(), fn->getLocation());
    if (it->second.State != Inference::Done)
      ok = false;
  }
  return ok;
}

bool Sema::inferResultOf(const std::string &name, ast::SourceLocation loc) {
  auto it = InferredFunctions.find(functionKey(name));
  return it == InferredFunctions.end() || inferNow(it->second, loc);
}

bool Sema::inferMethodResult(const ast::MethodDecl *md,
                             ast::SourceLocation loc) {
  auto it = InferredMethods.find(md);
  return it == InferredMethods.end() || inferNow(it->second, loc);
}

bool Sema::resultPending(const ast::MethodDecl *md) const {
  auto it = InferredMethods.find(md);
  return it != InferredMethods.end() && it->second.State == Inference::Pending;
}

bool Sema::bodyReady(InferredFunction &fn) {
  if (!fn.Method || fn.Instance ||
      (typeName(fn.Owner).find('<') == std::string::npos &&
       !MemberInstanceOf.count(fn.Decl)))
    return true;
  // Checked as its instance's bodies are, while they wait.
  auto p =
      std::find_if(PendingInstantiations.begin(), PendingInstantiations.end(),
                   [&](const PendingInstantiation &q) {
                     const std::vector<ast::FuncDecl *> *methods =
                         q.Class    ? &q.Class->getMethods()
                         : q.Struct ? &q.Struct->getMethods()
                         : q.Enum   ? &q.Enum->getMethods()
                                    : nullptr;
                     return methods && !FailedBoundInstances.count(q.Name) &&
                            !DroppedInstances.count(q.Name) &&
                            std::find(methods->begin(), methods->end(),
                                      fn.Decl) != methods->end();
                   });
  if (p == PendingInstantiations.end())
    return false;
  fn.Instance = std::make_shared<PendingInstantiation>(*p);
  return true;
}

bool Sema::checkPendingInferredChecks(bool all) {
  bool ok = true;
  // By index: inferring a method may ask for an instance, whose blocks'
  // checks join the list.
  for (size_t i = 0; i < PendingInferredChecks.size();) {
    const bool ready =
        all || std::all_of(PendingInferredChecks[i].Methods.begin(),
                           PendingInferredChecks[i].Methods.end(),
                           [&](const ast::MethodDecl *m) {
                             auto it = InferredMethods.find(m);
                             return it->second.State != Inference::Pending ||
                                    bodyReady(it->second);
                           });
    if (!ready) {
      ++i;
      continue;
    }
    PendingInferredCheck c = std::move(PendingInferredChecks[i]);
    PendingInferredChecks.erase(PendingInferredChecks.begin() +
                                static_cast<std::ptrdiff_t>(i));
    // One whose inference failed was reported: the comparison would only
    // repeat it.
    bool inferred = true;
    for (const ast::MethodDecl *m : c.Methods)
      inferred = inferMethodResult(m, m->getLocation()) && inferred;
    if (!inferred) {
      ok = false;
      continue;
    }
    std::vector<InstantiationFrame> saved =
        std::exchange(InstantiationStack, std::move(c.Frames));
    {
      OriginSource inOrigin(*this, c.Origin);
      if (!c.Check())
        ok = false;
    }
    InstantiationStack = std::move(saved);
  }
  return ok;
}

bool Sema::inferNow(InferredFunction &fn, ast::SourceLocation loc) {
  switch (fn.State) {
  case Inference::Done:
    return true;
  case Inference::Failed:
    ++SuppressedFollowOns; // its own error was reported
    return false;
  case Inference::InProgress: {
    const std::string shown =
        fn.Method ? fn.Decl->getName()
                  : detail::writtenName(displayName(fn.Decl->getName()));
    error(loc, "the result type of '" + shown +
                   "' is inferred from its expression, which uses '" + shown +
                   "' itself: write the result type, 'fn " + shown +
                   "(...) -> T => ...'");
    return false;
  }
  case Inference::Pending:
    if (!InferenceReady)
      return true; // the signatures are still being registered
    break;
  }
  // A method of an instance whose instance's bodies are not checked: its
  // bounds or a block failed (reported).
  if (!bodyReady(fn)) {
    ++SuppressedFollowOns;
    return false;
  }
  // Its body is checked now, as a body of its own: nothing of the body that
  // uses it (its scopes, lambdas, borrows, loops, class) is in scope there.
  // An instantiation's is checked as checkPendingInstantiations would.
  Scope *savedScope = std::exchange(CurrentScope, nullptr);
  auto savedLambdas = std::exchange(LambdaStack, {});
  auto savedBorrows = std::exchange(Borrows, {});
  const unsigned savedLoopDepth = std::exchange(LoopDepth, 0u);
  // … nor is a `parallel for` or a `lock` it is first used in.
  auto savedParallel = std::exchange(ParallelStack, {});
  const size_t savedParallelBase = std::exchange(ReturnParallelBase, size_t{0});
  const unsigned savedLockDepth = std::exchange(LockDepth, 0u);
  const unsigned savedLockBase = std::exchange(ReturnLockBase, 0u);
  const unsigned savedLockLoopBase = std::exchange(LockLoopBase, 0u);
  ClassContext *savedClassCtx = std::exchange(CurrentClassCtx, nullptr);
  MethodUse *savedMethodUse = std::exchange(CurrentMethodUse, nullptr);
  const StringSet *savedTypeParams = std::exchange(CurrentTypeParams, nullptr);
  const ast::FuncDecl *savedImplMethod =
      std::exchange(ImplScopeMethod, nullptr);
  const size_t savedDepth = CurrentInstantiationDepth;
  fn.State = Inference::InProgress;
  bool ok;
  if (const PendingInstantiation *p = fn.Instance.get()) {
    // The use's frames stay for the notes, as its request's do: the body is
    // as deep as its Depth, which counted its request's (each frame once).
    const size_t outer = enterPendingBody(*p);
    std::vector<bool> counted(outer);
    for (size_t i = 0; i < outer; ++i)
      counted[i] = !std::exchange(InstantiationStack[i].NotesOnly, true);
    InstanceFrames[fn.Decl] = InstantiationStack;
    CurrentTypeParams = &p->TypeParams;
    CurrentInstantiationDepth = p->Depth;
    std::vector<InstantiatingTemplate> savedTemplates =
        std::exchange(InstantiatingTemplates, p->Templates);
    {
      OriginSource inOrigin(*this, p->Origin);
      InstanceCode instance(*this, &p->Args);
      ok = detail::withStackForBody([&] {
        return fn.Method ? checkMethodBody(fn.Decl, fn.Owner)
                         : visitFuncDecl(fn.Decl);
      });
    }
    InstantiatingTemplates = std::move(savedTemplates);
    InstantiationStack.resize(outer);
    for (size_t i = 0; i < outer; ++i)
      InstantiationStack[i].NotesOnly = !counted[i];
  } else {
    // The program's own function: as deep as a written one, in no
    // instantiation, whatever body first used it.
    std::vector<InstantiationFrame> savedStack =
        std::exchange(InstantiationStack, {});
    std::vector<InstantiatingTemplate> savedTemplates =
        std::exchange(InstantiatingTemplates, {});
    CurrentInstantiationDepth = 0;
    {
      InstanceCode program(*this, nullptr);
      ok = detail::withStackForBody([&] {
        return fn.Method ? checkMethodBody(fn.Decl, fn.Owner)
                         : visitFuncDecl(fn.Decl);
      });
    }
    InstantiatingTemplates = std::move(savedTemplates);
    InstantiationStack = std::move(savedStack);
  }
  CurrentInstantiationDepth = savedDepth;
  fn.State = ok ? Inference::Done : Inference::Failed;
  CurrentScope = savedScope;
  LambdaStack = std::move(savedLambdas);
  Borrows = std::move(savedBorrows);
  LoopDepth = savedLoopDepth;
  ParallelStack = std::move(savedParallel);
  ReturnParallelBase = savedParallelBase;
  LockDepth = savedLockDepth;
  ReturnLockBase = savedLockBase;
  LockLoopBase = savedLockLoopBase;
  CurrentClassCtx = savedClassCtx;
  CurrentMethodUse = savedMethodUse;
  CurrentTypeParams = savedTypeParams;
  ImplScopeMethod = savedImplMethod;
  if (!ok)
    ++SuppressedFollowOns; // the use, of a function whose error is reported
  return ok;
}

void Sema::reportInferredMethod(const ast::FuncDecl *fn) {
  error(fn->getLocation(), "the result type of method '" + fn->getName() +
                               "' is not inferred: write it, 'fn " +
                               fn->getName() + "(...) -> T => ...'");
}

bool Sema::rejectInferredMethods(ast::TranslationUnit *tu) {
  // A method of a template is declared (declareMethod) for each of its
  // instantiations, if any: reported here, once, and quietly there.
  bool ok = true;
  for (auto *cd : tu->getGenericClassDecls())
    for (auto *m : cd->getMethods())
      if (m->hasInferredResult()) {
        reportInferredMethod(m);
        ok = false;
      }
  return ok;
}

namespace {} // namespace

bool Sema::visitVarDecl(ast::VarDecl *node) {
  // The annotation as written, before the canonical type is written back:
  // what it writes with a type parameter (noteWritten).
  const ast::Type *annotation = node->getType();
  const unsigned declErrors = Diags.getErrorCount() + SuppressedFollowOns;
  // The name must not shadow a type, a function or a reserved name (#126);
  // a function's is poisoned, as in visitAssignStmt.
  if (!checkBinderName(node->getName(), node->getLocation()) ||
      !checkNotSelf(node->getName(), node->getLocation())) {
    if (isFunctionNameForVariable(node->getName()) &&
        !CurrentScope->contains(node->getName()))
      declarePoisoned(CurrentScope, node->getName());
    return false;
  }

  // Check for duplicate declaration in the current scope.
  if (CurrentScope->contains(node->getName())) {
    error(node->getLocation(),
          "redeclaration of variable '" + node->getName() + "'");
    return false;
  }
  if (node->isLet())
    CurrentScope->Kinds[node->getName()] = VarKind::Let;
  // The concurrency prototype.
  DeclLoopDepth[varKey(CurrentScope, node->getName())] = LoopDepth;
  MovedVars.erase(varKey(CurrentScope, node->getName()));

  // Resolve the declared type.
  ast::Type *declTy = nullptr;
  // The qualifier (the concurrency prototype): the annotation's, or, in
  // `x: shared view = e;`, written alone with the type inferred.
  ast::Qualifier qual;
  bool qualified = false;
  // Whether the qualifier stands alone (`x: shared view = e;`): an annotation
  // with a type has its qualifier checked as the type resolves.
  bool bareQual = false;
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(node->getType());
      qt && !qt->getInnerType()) {
    qual = qt->getQualifier();
    qualified = true;
    bareQual = true;
    node->setType(nullptr);
    // As an annotation's qualifier is checked below: a borrow carries none.
    if (!checkBorrowQualifier(qual, qt, node->getMode(),
                              "local '" + node->getName() + "'",
                              node->getLocation())) {
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
  }

  // `let t: future = count();`: a future of the initializer's type.
  bool bareFuture = false;
  if (auto *tt = ast::dyn_cast<ast::TaskType>(node->getType());
      tt && !tt->getInnerType() && node->getInitExpr()) {
    bareFuture = true;
    node->setType(nullptr);
  }

  if (node->getType()) {
    // and a length may be `_` where an initializer gives it
    InferredLengthAllowed = node->getInitExpr() != nullptr;
    allowFuture(node->getMode());
    BorrowsAllowed = true; // a local's (visitVarDecl checks which)
    ResolvingWeakDecl = node->isWeak();
    TypeContext what("variable '" + node->getName() + "'");
    what.setFunction(enclosingFunction());
    const ast::Type *written = node->getType();
    const SlotType decl =
        resolveValueSlot(node->getType(), node->getLocation(), what);
    declTy = decl.Ty;
    ResolvingWeakDecl = false;
    if (!declTy) {
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    node->setType(declTy); // canonical write-back (see VarDecl::setType)
    qual = decl.Qual;
    qualified = true;
    if (!checkBorrowQualifier(qual, written, node->getMode(),
                              "local '" + node->getName() + "'",
                              node->getLocation())) {
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
  }

  // Check the initializer type.
  bool viewOk = true;
  bool weakOfView = false;
  if (node->getInitExpr()) {
    unsigned errorsBefore = Diags.getErrorCount() + SuppressedFollowOns;
    // An `atomic` variable (the prototype) starts as a new cell holding
    // the value, or as another handle to an `atomic` variable's cell.
    ast::Type *expectedInit = declTy;
    // An `atomic` variable, field or parameter named as the initializer
    // (`j = k`, `n: atomic int = st.hits`, `o: atomic int? = move k`): its
    // cell (givesCell), however the declaration is spelled, `let` or not.  A
    // value makes a new cell; a snapshot of one is taken by naming the
    // number's type (`let v: int = k`), which is a different declaration,
    // not a quieter spelling.
    WantAtomicHandle = givesCell(declTy, node->getInitExpr());
    if (auto *at = declTy ? ast::dyn_cast<ast::AtomicType>(declTy) : nullptr)
      expectedInit = at->getInnerType();
    // A lambda stored as a function type is that type (rule 1's reason).
    noteLambdaStored(node, expectedInit);
    auto *initTy = resolveExprType(node->getInitExpr(), expectedInit);
    WantAtomicHandle = false;
    // A `_` length is the initializer's: a literal fills it in as it is
    // checked (checkFixedArrayLiteral), anything else has it in its type.
    const bool inferred = declTy && hasInferredLength(declTy);
    if (!initTy) {
      // Only when the initializer failed silently: an error inside it (or
      // one suppressed as a follow-on) already explains the failure.
      if (Diags.getErrorCount() + SuppressedFollowOns == errorsBefore)
        error(node->getLocation(),
              "cannot determine type of initializer for variable '" +
                  node->getName() + "'");
      // A resolved annotation still types the variable, in its form;
      // otherwise poison it.
      if (declTy && !inferred)
        CurrentScope->set(node->getName(), declTy, qual);
      else
        declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    if (bareFuture && !ast::isa<ast::TaskType>(initTy)) {
      error(node->getLocation(),
            "'future' alone takes a future's type from the initializer, and "
            "it is a '" +
                typeName(initTy) +
                "': a future is what a call of an 'async fn' gives");
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    // A future is bound once, and its `await` makes the variable its value:
    // the variable is a `let`, never another future's.
    if (ast::isa<ast::TaskType>(initTy) &&
        node->getMode() == ast::ParamMode::Value && !node->isLet()) {
      error(node->getLocation(),
            "a future is bound by 'let': write 'let " + node->getName() +
                (annotation ? std::string(": ") + typeName(initTy) : "") +
                " = ...'; its 'await' makes '" + node->getName() +
                "' its value, and nothing assigns it");
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    // A future has one owner, which awaits it or hands it on, and a borrow
    // does neither: a borrow of a variable's future could do nothing, and
    // one of a call's own would be its only name, never awaited.
    if (node->getMode() != ast::ParamMode::Value &&
        ast::isa<ast::TaskType>(initTy)) {
      error(node->getLocation(),
            std::string("'") + ast::paramModeName(node->getMode()) +
                "' local '" + node->getName() +
                "' cannot name a future: a future has one owner, which "
                "awaits it or hands it on, and a borrow does neither");
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    if (inferred) {
      ast::Type *filled = fillLengths(declTy, initTy);
      if (!filled)
        errorNoLengths(node->getInitExpr()->getLocation(), declTy, initTy);
      else if (fixedElementBytes(filled) < 0)
        error(node->getLocation(),
              "variable '" + node->getName() + "' has type '" +
                  typeName(filled) +
                  "', which is too big: a fixed-size array holds at most " +
                  std::to_string(kMaxFixedArrayElements) + " elements");
      if (!filled || fixedElementBytes(filled) < 0) {
        declarePoisoned(CurrentScope, node->getName());
        return false;
      }
      declTy = filled;
      node->setType(declTy);
    }

    // The variable is still declared after this error.  A local borrow may
    // name a `view` (checkLocalBorrow), and so may a `weak` local: it takes
    // no reference of its own (a weak reference is not a copy of the
    // view).  What it reads is the view's object, so its reads are `view`s
    // too (VarKind::WeakView).
    // One with borrowed elements stores no view: it borrows what the view
    // names too (checkPassedOn, below).
    if (node->getMode() == ast::ParamMode::Value && !node->isWeak() &&
        !ast::holdsBorrow(declTy ? declTy : initTy))
      viewOk = checkViewNotStored(node->getInitExpr(), initTy);
    else if (node->isWeak())
      weakOfView =
          sharesStorage(initTy) && !viewOf(node->getInitExpr()).empty();
    if (declTy) {
      auto *atomic = ast::dyn_cast<ast::AtomicType>(declTy);
      if (atomic && initTy == atomic->getInnerType()) {
        // A new cell holding the value (the prototype).
      } else if (!checkAssignable(declTy, initTy, node->getInitExpr())) {
        if (!diagnoseOptionalNarrowing(node->getLocation(), declTy, initTy))
          error(node->getLocation(),
                "initializer of type '" + typeName(initTy) +
                    "' does not match declared type '" +
                    qualifiedName(qual, declTy) + "' for variable '" +
                    node->getName() + "'");
        CurrentScope->set(node->getName(), declTy, qual);
        // Reported: a future read as its value, never as one left unawaited.
        if (ast::isa<ast::TaskType>(declTy))
          MovedVars[varKey(CurrentScope, node->getName())] =
              MovedState{node->getLocation(), false, "await"};
        return false;
      }
    } else {
      if (ast::isa<ast::SliceType>(initTy)) {
        errorSliceHere(node->getLocation(), initTy,
                       "variable '" + node->getName() + "'");
        declarePoisoned(CurrentScope, node->getName());
        return false;
      }
      if (!checkNotVoidValue(initTy, node->getName(), node->getLocation())) {
        declarePoisoned(CurrentScope, node->getName());
        return false;
      }
      // A weak local's None is reported with its own text, below.
      if (!node->isWeak() &&
          !checkNotUntypedNone(initTy, node->getName(), node->getLocation())) {
        declarePoisoned(CurrentScope, node->getName());
        return false;
      }
      declTy = initTy;
    }
  }

  if (!declTy) {
    error(node->getLocation(),
          "variable '" + node->getName() +
              "' has no type annotation and no initializer");
    declarePoisoned(CurrentScope, node->getName());
    return false;
  }

  // An array or a tuple with borrowed elements (docs/language/09-arrays.md,
  // "Borrowed elements") borrows what its initializer names, as a local
  // borrow does: it is never `let`, and moves or copies nothing in
  // (checkQualifiedFlow is not asked).  (Its initializer is always there: a
  // local without one is a `weak` one, of a class.)
  const bool holdsBorrows = ast::holdsBorrow(declTy);
  if (holdsBorrows && node->isLet()) {
    error(node->getLocation(),
          "variable '" + node->getName() + "' has type '" + typeName(declTy) +
              "', whose borrowed elements name what its initializer gives: "
              "it cannot be 'let' (nothing assigns it anyway)");
    declarePoisoned(CurrentScope, node->getName());
    return false;
  }

  // A `weak` local holds a weak reference: its type is `T?` of a class `T`
  // (`y: weak view = x;` with `x: T` or `x: T?` infers `T?`).  `None` names no
  // class, so it infers none.
  if (node->isWeak()) {
    if (!node->getType() && node->getInitExpr() &&
        isNoneValue(node->getInitExpr())) {
      error(node->getLocation(),
            "cannot infer the class of weak local '" + node->getName() +
                "' from None; write '" + node->getName() +
                (qual.Mutable ? ": weak" : ": weak view") + " T? = None'");
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    if (!node->getType() && !ast::isa<ast::OptionalType>(declTy) &&
        ast::isa<ast::ClassType>(declTy))
      declTy = Ctx.getOptionalType(declTy);
    if (!checkWeakType(declTy, node->getLocation(),
                       "variable '" + node->getName() + "'")) {
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    CurrentScope->Kinds[node->getName()] =
        weakOfView ? VarKind::WeakView : VarKind::Weak;
  }

  // The qualifier (the prototype): a value has none; an inferred one adopts
  // the initializer's (a copy of a `shared` reference is `shared`); a
  // qualified slot takes what converts into it.
  if (!sharesStorage(declTy) || node->isWeak()) {
    // One written alone (`x: shared view = 1;`, `w: weak view = n;`) is checked
    // as an annotation's is (resolveValueType).  A weak variable is `weak` (the
    // `shared` form) or `weak view` (`shared view`): it names a `shared`
    // object, or a `shared view` one.
    if (node->isWeak() && qual.Form != ast::QualForm::Shared) {
      error(node->getLocation(), "weak variable '" + node->getName() +
                                     "' is 'weak' or 'weak view': a weak "
                                     "reference names a 'shared' "
                                     "object");
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    if (node->isWeak() && node->getInitExpr() &&
        !checkWeakStore(node->getInitExpr(), qual, declTy,
                        "variable '" + node->getName() + "'",
                        node->getLocation())) {
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    if (bareQual && !checkQualifierApplies(qual, declTy, node->getLocation())) {
      declarePoisoned(CurrentScope, node->getName());
      return false;
    }
    // A weak variable holds nothing: it reads as the `shared` (`shared
    // view`) reference it names, while its object lives.
    if (!node->isWeak())
      qual = ast::Qualifier{};
  } else if (!qualified && node->getInitExpr()) {
    qual = qualifierOf(node->getInitExpr());
  }
  if (bareQual && !checkQualifierApplies(qual, declTy, node->getLocation())) {
    declarePoisoned(CurrentScope, node->getName());
    return false;
  }
  if (holdsBorrows && !checkPassedOn(node->getInitExpr()))
    viewOk = false;
  if (node->getInitExpr() && node->getMode() == ast::ParamMode::Value &&
      !node->isWeak() && !holdsBorrows &&
      !checkQualifiedFlow(qual, node->getInitExpr(),
                          "variable '" + node->getName() + "'",
                          node->getLocation(), /*implicitMove=*/false,
                          /*materialize=*/true, /*stored=*/true))
    viewOk = false;
  // A local borrow of a type argument's form (`v: view T` with T = `shared
  // Node`, #368) takes that form, as a parameter of it does.
  // A borrow of a cell would reach its contents with no lock.
  if (node->getInitExpr() && node->getMode() != ast::ParamMode::Value &&
      !checkNotMutex(node->getInitExpr(), node->getLocation()))
    viewOk = false;
  if (node->getInitExpr() && node->getMode() != ast::ParamMode::Value &&
      qual.FromArgument && ast::isRefType(declTy) &&
      ((node->getMode() == ast::ParamMode::Inout && !qual.isUnique()) ||
       qual.isSharedForm() || qual.Form == ast::QualForm::Mutex) &&
      !checkBorrowForm(node->getInitExpr(), qual, node->getMode(),
                       "local '" + node->getName() + "'"))
    viewOk = false;
  if (node->getMode() == ast::ParamMode::Inout && node->getInitExpr() &&
      !checkParallelWrite(node->getInitExpr(), nullptr, "bound 'edit'",
                          node->getLocation()))
    viewOk = false;
  // A `view` of a part of a temporary would read it after the temporary,
  // which ends with the statement, ran the part's `__deinit__` (#378).
  if (node->getMode() == ast::ParamMode::View && node->getInitExpr() &&
      ast::holdsDeinit(declTy) && partLeavesTemporary(node->getInitExpr())) {
    error(node->getLocation(),
          "'" + node->getName() + "' cannot be a 'view' of '" +
              placeText(node->getInitExpr()) +
              "': it is a part of a temporary, which is destroyed with the "
              "statement, and a '" +
              typeName(declTy) +
              "' runs a '__deinit__' there; bind the value itself ('let " +
              node->getName() + " = ...')");
    viewOk = false;
  }
  if (std::string why = node->getMode() == ast::ParamMode::Inout
                            ? wholeSelfLent(node->getInitExpr())
                            : std::string();
      !why.empty()) {
    error(node->getLocation(), "'self' cannot be bound 'edit': " + why);
    viewOk = false;
  }
  node->setQualifier(qual);

  // (A `let` cell is no warning: `let` stops at the cell, as it stops at a
  // class's reference, so the cell's own operations go through the name and
  // a counter declared `let` still counts.)

  // Register the variable in the current scope.  An inferred type (`let x =
  // e;`) is written back like an annotation's, for the lowering.
  if (!node->getType())
    node->setType(declTy);
  CurrentScope->declare(node->getName(), declTy, qual);
  noteWritten(node->getName(), annotation, node->getInitExpr(),
              annotation ? writtenDecl(node) : nullptr);
  // A future whose declaration is reported (a copy, a borrow) is never
  // reported again as one left unawaited.
  if (ast::isa<ast::TaskType>(declTy)) {
    if (Diags.getErrorCount() + SuppressedFollowOns == declErrors)
      TaskLocals[varKey(CurrentScope, node->getName())] = node->getLocation();
    else
      MovedVars[varKey(CurrentScope, node->getName())] =
          MovedState{node->getLocation(), false, "await"};
  }
  return checkLocalBorrow(node) && viewOk;
}

bool Sema::checkWeakType(ast::Type *ty, ast::SourceLocation loc,
                         const std::string &what) {
  auto *ot = ast::dyn_cast<ast::OptionalType>(ty);
  if (ot && ast::isa<ast::ClassType>(ot->getInnerType()))
    return true;
  if (!ot && ast::isa<ast::ClassType>(ty))
    error(loc, "'weak' " + what +
                   " must be optional: a weak reference reads "
                   "as None once its object is destroyed; "
                   "write '" +
                   typeName(ty) + "?'");
  else
    error(loc, "'weak' " + what + " has type '" + typeName(ty) +
                   "'; a weak reference is an optional class type ('Node?'): "
                   "only an object is referred to weakly");
  return false;
}

namespace {

/// Whether @p copy is a copy of @p e made where @p e is: the same kind of
/// node at the same place in the source.
bool isCopyOf(const ast::Expr *copy, const ast::Expr *e) {
  const ast::SourceLocation a = copy->getLocation();
  const ast::SourceLocation b = e->getLocation();
  return copy->getKind() == e->getKind() && a.isValid() &&
         a.getLineStart() == b.getLineStart() &&
         a.getColumnStart() == b.getColumnStart() &&
         a.getLineEnd() == b.getLineEnd() &&
         a.getColumnEnd() == b.getColumnEnd();
}

/// A compound assignment `t op= v` is the assignment `t = t' op v`, where
/// `t'` is a copy of the target the parser made, at the target's place
/// (Parser::cloneTarget).  These are its `v`, or null for a plain
/// assignment: a subscript's `xs[i] op= v`, and a field's `r.f op= v`.
ast::Expr *compoundOperand(const ast::SubscriptAssignStmt *node) {
  const auto *be = ast::dyn_cast<ast::BinaryExpr>(node->getValue());
  const auto *se =
      be ? ast::dyn_cast<ast::SubscriptExpr>(be->getLHS()) : nullptr;
  return se && isCopyOf(se->getArray(), node->getArray()) &&
                 isCopyOf(se->getIndex(), node->getIndex())
             ? be->getRHS()
             : nullptr;
}

ast::Expr *compoundOperand(const ast::MemberAssignStmt *node) {
  const auto *be = ast::dyn_cast<ast::BinaryExpr>(node->getValue());
  const auto *ma =
      be ? ast::dyn_cast<ast::MemberAccessExpr>(be->getLHS()) : nullptr;
  return ma && ma->getFieldName() == node->getFieldName() &&
                 isCopyOf(ma->getReceiver(), node->getReceiver())
             ? be->getRHS()
             : nullptr;
}

} // namespace

bool Sema::visitMemberAssignStmt(ast::MemberAssignStmt *node) {
  const unsigned errorsBefore = Diags.getErrorCount() + SuppressedFollowOns;
  auto *recvTy = resolveExprType(node->getReceiver());
  if (!recvTy)
    return false;
  // An error inside the receiver (an argument of a call it makes) leaves
  // its type known.
  const bool recvFailed =
      Diags.getErrorCount() + SuppressedFollowOns != errorsBefore;
  // A cell's contents are written in a `lock` block (#368: `c.f = v` on a
  // `mutex` cell wrote into the cell).
  if (!checkNotMutex(node->getReceiver(), node->getLocation()))
    return false;

  // A field cannot be assigned through an optional receiver (it may be None).
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(recvTy)) {
    errorOptionalUnwrap(node->getLocation(), ot);
    return false;
  }

  ast::Type *fieldTy = nullptr;
  ast::Qualifier fieldQual; // the prototype
  bool weakField = false;   // a `weak` field of a class
  if (auto *st = ast::dyn_cast<ast::StructType>(recvTy)) {
    // A struct's fields can be assigned, in place, where the struct is
    // changeable: not through a `view`, and not in a `let` local, whose
    // fields are part of its value.
    fieldTy = st->findField(node->getFieldName());
    fieldQual = st->findFieldQualifier(node->getFieldName());
    if (!fieldTy) {
      if (ErroneousClasses.count(st->getName()))
        ++SuppressedFollowOns; // the struct declaration was already reported
      else
        error(node->getLocation(), "no field '" + node->getFieldName() +
                                       "' in " + describeStruct(st));
      return false;
    }
    if (!checkMemberAccess(st, node->getFieldName(), node->getLocation()))
      return false;
    // A cell field is no part of the struct's value: the field holds which
    // cell, and the cell's own operations write what that cell holds.  So
    // `let` stops at it, as it stops at a class's reference, and so does a
    // tuple's immutability.
    const bool cellField = ast::isa<ast::AtomicType>(fieldTy);
    if (std::string let = letValueRoot(node->getReceiver());
        !cellField && !let.empty()) {
      error(node->getLocation(), "'" + let +
                                     "' is declared with 'let'; its fields "
                                     "are part of its value and cannot be "
                                     "assigned");
      return false;
    }
    // A struct held in a tuple is part of the tuple's value, which is
    // immutable: so are its fields (through any structs in between).
    if (const auto *ti =
            cellField ? nullptr : tupleElementHolding(node->getReceiver())) {
      error(node->getLocation(),
            "cannot assign to field '" + node->getFieldName() +
                "' of a struct in element '." + std::to_string(ti->getIndex()) +
                "' of type '" + typeName(ti->getTuple()->getResolvedType()) +
                "': tuples are immutable; build a new tuple instead");
      return false;
    }
  } else if (auto *tt = ast::dyn_cast<ast::TupleType>(recvTy)) {
    // `t.0 = v`: the parser hands tuple-index assignment over as a member
    // assignment whose field name is the index (docs/grammar.md) so that the
    // rejection is a typed diagnostic.  Tuples are immutable -- except that a
    // cell element is no part of the tuple's value: the element holds which
    // cell, and the cell's operations write what that cell holds.
    const size_t index = std::stoul(node->getFieldName());
    ast::Type *elemTy =
        index < tt->getArity() ? tt->getElementType(index) : nullptr;
    // So is an `edit` element: it names a place, which the assignment
    // writes (docs/language/09-arrays.md, "Borrowed elements").
    if (!elemTy || (!ast::isa<ast::AtomicType>(elemTy) &&
                    tt->getElemMode(index) != ast::ParamMode::Inout)) {
      error(node->getLocation(),
            "cannot assign to element '." + node->getFieldName() +
                "' of type '" + typeName(recvTy) +
                "': tuples are immutable; build a new tuple instead");
      return false;
    }
    fieldTy = elemTy;
  } else {
    auto *ct = ast::dyn_cast<ast::ClassType>(recvTy);
    if (!ct) {
      error(node->getLocation(), "member assignment '." + node->getFieldName() +
                                     "' on non-class type '" +
                                     typeName(recvTy) + "'" +
                                     awaitFirst(recvTy, node->getReceiver()));
      return false;
    }

    // Look up the field in the class hierarchy.
    fieldTy = ct->findField(node->getFieldName());
    fieldQual = ct->findFieldQualifier(node->getFieldName());
    weakField = ct->isWeakField(node->getFieldName());
    if (!fieldTy) {
      if (isErroneousClass(ct)) // the class declaration was already reported
        ++SuppressedFollowOns;
      else
        error(node->getLocation(), "no field '" + node->getFieldName() +
                                       "' in class '" + ct->getName() + "'");
      return false;
    }
    if (!checkMemberAccess(fieldOwner(ct, node->getFieldName()),
                           node->getFieldName(), node->getLocation()))
      return false;
  }

  // An `atomic` field (the prototype) is a cell: the assignment is one
  // atomic operation on it, through any receiver that reaches the field
  // (an immutable or a frozen object's cells are usable).
  if (auto *at = ast::dyn_cast<ast::AtomicType>(fieldTy))
    return checkAtomicMemberAssign(node, at);
  // (A tuple's `edit` element writes its place, as a struct's field is
  // written: by the iterations of a `parallel for` at their own only.)
  const auto *recvTT = ast::dyn_cast<ast::TupleType>(recvTy);
  const bool editElement =
      recvTT && !ast::isa<ast::StructType>(recvTy) &&
      recvTT->getElemMode(std::stoul(node->getFieldName())) ==
          ast::ParamMode::Inout;
  if (ast::isa<ast::StructType>(recvTy) || editElement
          ? !checkParallelWrite(node->getReceiver(), nullptr, "written",
                                node->getLocation(), &node->getFieldName(),
                                fieldTy)
          : !checkNotLookedAt(node->getReceiver(), "written",
                              node->getLocation(), &node->getFieldName()))
    return false;

  const bool path = ast::isa<ast::MemberAccessExpr>(node->getReceiver()) ||
                    ast::isa<ast::SubscriptExpr>(node->getReceiver()) ||
                    ast::isa<ast::TupleIndexExpr>(node->getReceiver());
  if (!checkChangeable(
          node->getReceiver(),
          path ? "cannot assign to '" + placeText(node->getReceiver()) + "." +
                     node->getFieldName() + "'"
          : editElement
              ? "cannot assign to its element '." + node->getFieldName() + "'"
              : "cannot assign to its field '" + node->getFieldName() + "'",
          node->getLocation(),
          placeText(node->getReceiver()) + "." + node->getFieldName()))
    return false;

  // The copy of the target in a compound assignment's value would report
  // the receiver's errors again: only the other operand is checked then.
  if (ast::Expr *operand = compoundOperand(node); operand && recvFailed) {
    resolveExprType(operand, fieldTy);
    return false;
  }
  auto *valTy = resolveExprType(node->getValue(), fieldTy);
  if (!valTy)
    return false;

  if (!checkAssignable(fieldTy, valTy, node->getValue())) {
    if (!diagnoseOptionalNarrowing(node->getLocation(), fieldTy, valTy))
      error(node->getLocation(),
            "cannot assign value of type '" + typeName(valTy) + "' to field '" +
                node->getFieldName() + "' of type '" + typeName(fieldTy) + "'");
    return false;
  }
  // A `weak` field owns nothing: storing a reference there copies no owner.
  // It names a `shared` object (`weak`, a `shared` one).
  if (weakField)
    return checkWeakStore(node->getValue(), fieldQual, fieldTy,
                          "field '" + node->getFieldName() + "'",
                          node->getLocation());
  if (!checkQualifiedFlow(fieldQual, node->getValue(),
                          "field '" + node->getFieldName() + "'",
                          node->getLocation(), /*implicitMove=*/false,
                          /*materialize=*/true, /*stored=*/true))
    return false;

  return checkViewNotStored(node->getValue(), valTy);
}

bool Sema::visitSubscriptAssignStmt(ast::SubscriptAssignStmt *node) {
  const unsigned errorsBefore = Diags.getErrorCount() + SuppressedFollowOns;
  auto *arrTy = resolveExprType(node->getArray());
  if (!arrTy)
    return false;
  // An optional cannot be indexed (it may be None).
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(arrTy)) {
    errorOptionalUnwrap(node->getLocation(), ot);
    return false;
  }
  auto *fixed = ast::dyn_cast<ast::FixedArrayType>(arrTy);
  auto *slice = ast::dyn_cast<ast::SliceType>(arrTy);
  if (!fixed && !slice) {
    error(node->getLocation(),
          "subscript assignment on non-array type '" + typeName(arrTy) + "'");
    return false;
  }
  auto *idxTy = resolveExprType(node->getIndex());
  if (idxTy && idxTy != Ctx.getIntTy()) {
    error(node->getIndex()->getLocation(),
          "array index must be 'int', got '" + typeName(idxTy) + "'");
  } else if (idxTy && fixed && !checkFixedIndex(fixed, node->getIndex())) {
    return false;
  }
  // A cell element (`[atomic int; 4]`) is written by one atomic operation,
  // through any reference that reaches it and from any iteration, as a cell
  // field is.
  if (auto *at = ast::dyn_cast<ast::AtomicType>(
          fixed ? fixed->getElementType() : slice->getElementType()))
    return idxTy == Ctx.getIntTy() && checkAtomicElementAssign(node, at);
  // A `parallel for` body writes an array of the enclosing function at the
  // loop's variable only: no two iterations then write one element.
  if (const ast::Identifier *root = placeRoot(node->getArray());
      root && !ParallelStack.empty())
    noteParallelNoElementRead(root);
  if (!checkParallelWrite(node->getArray(), node->getIndex(), "written",
                          node->getLocation()))
    return false;
  // An error in the array or the index, as a read of them reports it.
  const bool targetFailed =
      Diags.getErrorCount() + SuppressedFollowOns != errorsBefore;
  // A fixed-size array's elements are its value: a `let` one keeps them.
  if (fixed)
    if (std::string let = letValueRoot(node->getArray()); !let.empty()) {
      error(node->getLocation(), "'" + let +
                                     "' is declared with 'let'; its elements "
                                     "are part of its value and cannot be "
                                     "assigned");
      return false;
    }
  if (!checkChangeable(node->getArray(), "cannot assign to its elements",
                       node->getLocation()))
    return false;
  // A `view` element only reads what it names (docs/language/09-arrays.md,
  // "Borrowed elements").
  if ((fixed ? fixed->getElemMode() : slice->getElemMode()) ==
      ast::ParamMode::View) {
    error(node->getLocation(), "'" + placeText(node->getArray()) +
                                   "' has 'view' elements; cannot assign to "
                                   "them");
    return false;
  }
  ast::Type *elemTy = fixed ? fixed->getElementType() : slice->getElementType();
  // As for a field: the copy of the target is not checked again.
  if (ast::Expr *operand = compoundOperand(node); operand && targetFailed) {
    resolveExprType(operand, elemTy);
    return false;
  }
  auto *valTy = resolveExprType(node->getValue(), elemTy);
  if (!valTy)
    return false;
  if (!checkAssignable(elemTy, valTy, node->getValue())) {
    if (!diagnoseOptionalNarrowing(node->getLocation(), elemTy, valTy))
      error(node->getLocation(), "cannot assign value of type '" +
                                     typeName(valTy) + "' to array of '" +
                                     typeName(elemTy) + "'");
    return false;
  }
  // The value converts into the elements' form (#368); the array's
  // writability is checked above.
  const ast::Qualifier elemQual =
      fixed ? fixed->getElemQual() : slice->getElemQual();
  if (!checkQualifiedFlow(elemQual, node->getValue(),
                          "an element of '" + placeText(node->getArray()) + "'",
                          node->getLocation(), /*implicitMove=*/false,
                          /*materialize=*/true, /*stored=*/true))
    return false;
  return checkViewNotStored(node->getValue(), valTy);
}

bool Sema::visitImportDecl(ast::ImportDecl *) {
  // Import processing happens in run() before visiting the TU.
  return true;
}

// Value-mode match: the subject is a primitive (int/float/bool/char) or Str.
// Every non-wildcard arm must be a literal whose type matches the subject.
bool Sema::checkValueMatch(ast::MatchStmt *node, ast::Type *subjectTy) {
  // A `mutex Str`'s contents are compared in a `lock` block (#368).
  bool ok = checkNotMutex(node->getSubject(), node->getLocation());
  bool seenWildcard = false;

  for (ast::MatchArm *arm : node->getArms()) {
    if (seenWildcard) {
      error(arm->getLocation(),
            "unreachable arm: wildcard '_' must be the last arm");
      ok = false;
      continue;
    }

    ScopeGuard armGuard(*this);
    ArmMovesGuard armMoves(*this);

    if (arm->isWildcard()) {
      seenWildcard = true;
    } else if (arm->isLiteral()) {
      // Bindings are meaningless in value-mode; the grammar never produces a
      // binding on a literal arm, but guard anyway.
      if (arm->hasBinding()) {
        error(arm->getLocation(), "value-match arm cannot bind a variable");
        declarePoisoned(CurrentScope, arm->getBinding());
        ok = false;
      }
      // The pattern is a literal, as the grammar's is (docs/grammar.md
      // section 6): a switch case, or the value an equality compares with.
      // The parser and the AST interchange reader build no other; an AST that
      // has one is rejected here, before the lowering.
      ast::Expr *pattern = arm->getLiteralPattern();
      const bool literal = ast::isa<ast::IntegerLiteral>(pattern) ||
                           ast::isa<ast::FloatLiteral>(pattern) ||
                           ast::isa<ast::BoolLiteral>(pattern) ||
                           ast::isa<ast::CharLiteral>(pattern) ||
                           ast::isa<ast::StringLiteral>(pattern) ||
                           ast::isa<ast::NoneLiteral>(pattern);
      if (!literal) {
        error(arm->getLocation(),
              "a value-match arm's pattern must be a literal (a number, a "
              "character, a string, True, False or None)");
        ok = false;
      } else {
        // A numeric literal takes the subject's sized type when it fits.
        auto *litTy = resolveExprType(pattern, subjectTy);
        if (litTy && !typesEqual(litTy, subjectTy)) {
          error(arm->getLocation(), "match arm literal of type '" +
                                        typeName(litTy) +
                                        "' does not match subject type '" +
                                        typeName(subjectTy) + "'");
          ok = false;
        }
      }
    } else {
      // A type-named arm in a value-mode match.
      error(arm->getLocation(),
            "match on a value of type '" + typeName(subjectTy) +
                "' requires literal patterns, not type names");
      ok = false;
    }

    if (!visitStatements(arm->getBody()->getStatements()))
      ok = false;
  }

  return ok;
}

// Enum-mode match: the subject is an enum, and each non-wildcard arm names a
// bare variant.  The variant name is carried by the arm's type-name (a
// ClassType stub produced by the parser's `typeAnnotation: IDENT` rule).
bool Sema::checkEnumMatch(ast::MatchStmt *node, ast::EnumType *subjectTy) {
  bool ok = true;
  bool seenWildcard = false;
  StringSet seenVariants;

  for (ast::MatchArm *arm : node->getArms()) {
    if (seenWildcard) {
      error(arm->getLocation(),
            "unreachable arm: wildcard '_' must be the last arm");
      ok = false;
      continue;
    }

    ScopeGuard armGuard(*this);
    ArmMovesGuard armMoves(*this);

    if (arm->isWildcard()) {
      seenWildcard = true;
    } else if (arm->isLiteral()) {
      error(arm->getLocation(),
            "match on enum '" + subjectTy->getName() +
                "' requires bare variant names, not literal patterns");
      ok = false;
    } else {
      // The arm's type-name stub carries the variant name.
      std::string variant;
      if (auto *stub = ast::dyn_cast<ast::ClassType>(arm->getArmType()))
        variant = stub->getName();
      else if (auto *et = ast::dyn_cast<ast::EnumType>(arm->getArmType()))
        variant = et->getName();
      if (variant.empty() || subjectTy->findVariant(variant) < 0) {
        // Arms use bare variant names; say so when a qualified name
        // (`base::Color::Green`) ends in a real variant.
        auto sep = variant.rfind("::");
        std::string bare =
            sep == std::string::npos ? "" : variant.substr(sep + 2);
        if (!bare.empty() && subjectTy->findVariant(bare) >= 0) {
          std::string msg = "'" + variant;
          msg += "' is not a valid match arm; use the bare variant name '";
          msg += bare + "'";
          error(arm->getLocation(), msg);
        } else if (variant.empty()) {
          // A type that is no name (`int`, `(int, Str)`, `E?`, `[int; 3]`)
          // cannot be one.
          std::string msg = "'" + typeName(arm->getArmType()) +
                            "' is not a variant of enum '" +
                            subjectTy->getName() + "'";
          if (subjectTy->getNumVariants() != 0) {
            msg += ": an arm names one of its variants, such as '";
            msg += *subjectTy->getVariants().front();
            msg += "'";
          }
          error(arm->getLocation(), msg);
        } else {
          error(arm->getLocation(), "'" + variant +
                                        "' is not a variant of enum '" +
                                        subjectTy->getName() + "'");
        }
        ok = false;
      } else if (!seenVariants.insert(variant).second) {
        error(arm->getLocation(),
              "duplicate variant '" + variant + "' in enum match");
        ok = false;
      }
      // `x: V { }` binds the variant's fields, a struct: a copy, or with
      // `view` / `edit` the subject's own (bindArmName).
      if (arm->hasBinding()) {
        int64_t idx = variant.empty() ? -1 : subjectTy->findVariant(variant);
        ast::StructType *payload =
            idx < 0 ? nullptr : subjectTy->getPayload(static_cast<size_t>(idx));
        if (idx >= 0 && !payload) {
          std::string msg = "variant '" + variant + "' of enum '";
          msg += subjectTy->getName() + "' has no fields to bind: write the ";
          msg += "arm '" + variant + " { ... }'";
          error(arm->getLocation(), msg);
          ok = false;
        }
        if (!payload || ErroneousClasses.count(payload->getName()))
          declarePoisoned(CurrentScope, arm->getBinding());
        else if (!bindArmName(arm, node->getSubject(), payload))
          ok = false;
      }
    }

    if (!visitArmBody(arm, node->getSubject()))
      ok = false;
  }

  return ok;
}

bool Sema::visitMatchStmt(ast::MatchStmt *node) {
  auto *subjectTy = resolveExprType(node->getSubject());
  if (!subjectTy)
    return false;
  if (subjectTy == Ctx.getVoidTy()) {
    error(node->getSubject()->getLocation(),
          "match subject has type 'void' (the expression produces no value)");
    return false;
  }
  // An arm's name for a `view` that shares what it holds is a `view` too,
  // for this match only (a nested one decides its own).
  struct RestoreView {
    bool &Flag;
    bool Outer;
    ~RestoreView() { Flag = Outer; }
  } restoreView{MatchSubjectIsView, MatchSubjectIsView};
  MatchSubjectIsView =
      sharesStorage(subjectTy) && !viewOf(node->getSubject()).empty();
  // Record the subject type so the lowering can pick the right form (in
  // particular, distinguish an enum subject from a class subject).
  node->getSubject()->setResolvedType(subjectTy);
  // A part of a temporary matched on leaves it for the match (#378), as
  // one read into a variable does (checkCopyRule).
  if (!noteLeavesTemporary(node->getSubject()))
    return false;

  // The arms' moves join after the match (the prototype's move analysis).
  MatchMovesGuard matchMoves(*this, node);

  // A `!` arm takes an error of a result, where an arm can take the value
  // or an error.  On any other subject, an error set's value included
  // (every arm on it names an error), no arm is marked.
  if (!ast::isa<ast::FallibleType>(subjectTy)) {
    bool unmarked = true;
    for (const ast::MatchArm *arm : node->getArms())
      if (arm->hasErrorMark()) {
        error(arm->getLocation(), "a '!' arm takes an error of a result; on " +
                                      detail::article(typeName(subjectTy)) +
                                      " drop the '!'");
        unmarked = false;
      }
    if (!unmarked)
      return false;
  }
  // Result mode (docs/language/20-errors.md): a result or a set value.
  if (ast::isa<ast::FallibleType>(subjectTy) ||
      ast::isa<ast::ErrorSetType>(subjectTy))
    return checkResultMatch(node, subjectTy);
  // `e: _` binds what the arms above leave of a result or a set; any other
  // mode names its cases.
  for (const ast::MatchArm *arm : node->getArms())
    if (arm->isWildcard() && arm->hasBinding()) {
      error(arm->getLocation(),
            "'" + arm->getBinding() +
                ": _' binds what the arms above leave of a result or an error "
                "set; on " +
                detail::article(typeName(subjectTy)) +
                " write '_', or name a type");
      return false;
    }

  // A match is value-mode when its subject resolves to a builtin primitive
  // (int/float/bool/char) or to Str.  In value-mode, arms compare the subject
  // against literal patterns instead of dispatching on runtime type.  Str is a
  // ClassType internally, so it is steered into value-mode explicitly.
  bool valueMode =
      ast::isa<ast::BuiltinType>(subjectTy) || subjectTy == Ctx.getStrTy();
  if (valueMode)
    return checkValueMatch(node, subjectTy);

  // Enum-mode: the subject is an enum.  Arms name bare variants (each parsed as
  // a type-name arm whose ClassType-stub name is the variant name).
  if (auto *enumTy = ast::dyn_cast<ast::EnumType>(subjectTy))
    return checkEnumMatch(node, enumTy);

  // Optional-mode: the subject is `T?` — `match` is how an optional is
  // unwrapped (issue #5).
  if (auto *optTy = ast::dyn_cast<ast::OptionalType>(subjectTy))
    return checkOptionalMatch(node, optTy);

  // The subject must be a class type — matching on other builtins is not
  // supported.
  auto *subjectCt = ast::dyn_cast<ast::ClassType>(subjectTy);
  if (!subjectCt) {
    error(node->getSubject()->getLocation(),
          ast::isa<ast::StructType>(subjectTy)
              ? "match on a struct ('" + typeName(subjectTy) +
                    "') is not supported yet: a struct is a value, not an "
                    "object"
              : "match subject must be a class type, got '" +
                    typeName(subjectTy) + "'");
    return false;
  }

  bool ok = true;
  bool seenWildcard = false;
  // The classes the arms above name: an arm matches an object of its class
  // or of a subclass of it, and the first arm that matches is taken (#471).
  std::vector<ast::ClassType *> taken;

  for (ast::MatchArm *arm : node->getArms()) {
    if (seenWildcard) {
      error(arm->getLocation(),
            "unreachable arm: wildcard '_' must be the last arm");
      ok = false;
      continue;
    }

    // Open a new scope for each arm (the binding, if any, lives here).
    ScopeGuard armGuard(*this);
    ArmMovesGuard armMoves(*this);

    if (arm->isWildcard()) {
      seenWildcard = true;
    } else if (arm->isLiteral()) {
      // A literal pattern in a class-mode match.
      error(arm->getLocation(),
            "match on a class subject of type '" + subjectCt->getName() +
                "' requires type-name arms, not literal patterns");
      ok = false;
      if (!visitStatements(arm->getBody()->getStatements()))
        ok = false;
      continue;
    } else {
      // 2. Resolve the arm's type annotation.
      TypeContext what("match arm");
      what.setFunction(enclosingFunction());
      // The arm's type as its template writes it, the binding's annotation.
      const ast::Type *annotation = arm->getArmType();
      // A qualifier written on the arm's type is the binding's, which must
      // be the subject's form (bindArmName).
      const auto [resolvedArmTy, written] =
          resolveSlot(arm->getArmType(), arm->getLocation(), what);
      arm->setArmType(resolvedArmTy); // write canonical pointer back
      auto *armCt = resolvedArmTy ? ast::dyn_cast<ast::ClassType>(resolvedArmTy)
                                  : nullptr;
      if (!armCt) {
        // Only emit a secondary diagnostic if resolution succeeded but the
        // type is not a class. If resolveType already emitted "unknown
        // type", resolvedArmTy is null and that's enough.
        if (auto *opt = resolvedArmTy
                            ? ast::dyn_cast<ast::OptionalType>(resolvedArmTy)
                            : nullptr)
          error(arm->getLocation(), "match arm type '" + typeName(opt) +
                                        "' cannot be optional: a '" +
                                        subjectCt->getName() +
                                        "' is never None; name '" +
                                        typeName(opt->getInnerType()) + "'");
        else if (resolvedArmTy)
          error(arm->getLocation(), "match arm type must be a class type");
        ok = false;
        // The binding is still in scope in the body, poisoned.
        if (arm->hasBinding())
          declarePoisoned(CurrentScope, arm->getBinding());
        // Still try to visit the body to surface further errors.
      } else {
        // 3. The arm type must be a subclass of the subject's static type.
        //    (Matching Obj against Obj arms is always allowed since every class
        //    descends from Obj; the subjectCt == Ctx.getObjTy() case passes
        //    trivially because every armCt IS a subclass of Obj.)
        auto above =
            std::find_if(taken.begin(), taken.end(), [&](ast::ClassType *t) {
              return armCt->isSubtypeOf(t);
            });
        if (!armCt->isSubtypeOf(subjectCt)) {
          error(arm->getLocation(), "type '" + typeName(armCt) +
                                        "' is not a subclass of '" +
                                        subjectCt->getName() + "'");
          ok = false;
        } else if (above != taken.end()) {
          // Every object of the class is one of a class an arm above
          // names, which takes it.
          error(arm->getLocation(), "unreachable arm: the '" +
                                        typeName(*above) +
                                        "' arm above already matches it");
          ok = false;
        } else if (!checkNotMutex(node->getSubject(), arm->getLocation())) {
          // The class test reads a cell's contents, which a `lock` block
          // reaches (#368: it tested the cell).  The binding's uses in the
          // body follow from it.
          ok = false;
          armCt = nullptr;
        }
        if (armCt && armCt->isSubtypeOf(subjectCt))
          taken.push_back(armCt);
        // A qualifier a type argument gave an arm without a binding tests
        // nothing; one written must be the subject's form (#368).
        if (armCt && !arm->hasBinding() && !written.FromArgument &&
            !checkArmForm(node->getSubject(), armCt, written, "the arm matches",
                          arm->getLocation()))
          ok = false;

        // 4. Declare the binding variable with the narrowed (arm) type.  An
        //    arm naming a type parameter that is an optional `X?` binds the
        //    `X` it matches too (ASTCloner): the subject is never None, so an
        //    `edit` binding of a `T` could not go back to it.
        arm->setBindType(nullptr);
        if (!armCt) {
          if (arm->hasBinding())
            declarePoisoned(CurrentScope, arm->getBinding());
        } else if (arm->hasBinding()) {
          if (bindArmName(arm, node->getSubject(), armCt, written))
            noteWritten(arm->getBinding(), annotation, nullptr,
                        writtenDecl(arm));
          else
            ok = false;
        }
      }
    }

    // 5. Recursively type-check the arm body.
    if (!visitArmBody(arm, node->getSubject()))
      ok = false;
  }

  return ok;
}

// Optional-mode match: the subject is `T?`.
//
//   match maybe {
//     s: Sub { … }   // present and of class Sub or a subclass of it
//     n: T   { … }   // present: n is the unwrapped T (any runtime subtype)
//     None   { … }   // absent
//     _      { … }   // anything not matched above
//   }
//
// The arm naming the wrapped type T is the "present" pattern: it matches
// every non-None value, as a class arm matches every object of its class
// (#471) — that is what makes it an unwrap.  A strict-subclass arm tests
// the present value as a class-mode arm does.  The match is exhaustive with
// `_`, or with both a `None` arm and a T arm.
bool Sema::checkOptionalMatch(ast::MatchStmt *node,
                              ast::OptionalType *subjectTy) {
  ast::Type *inner = subjectTy->getInnerType();
  auto *innerCt = ast::dyn_cast<ast::ClassType>(inner);
  const std::string subjName = typeName(subjectTy);

  bool ok = true;
  bool seenWildcard = false, seenNone = false, seenInner = false;
  // The strict subclasses the arms above name (#471).
  std::vector<ast::ClassType *> taken;

  for (ast::MatchArm *arm : node->getArms()) {
    if (seenWildcard) {
      error(arm->getLocation(),
            "unreachable arm: wildcard '_' must be the last arm");
      ok = false;
      continue;
    }

    // Open a new scope for each arm (the binding, if any, lives here).
    ScopeGuard armGuard(*this);
    ArmMovesGuard armMoves(*this);

    if (arm->isWildcard()) {
      seenWildcard = true;
    } else if (arm->isLiteral()) {
      if (!ast::isa<ast::NoneLiteral>(arm->getLiteralPattern())) {
        error(arm->getLocation(),
              "match on optional '" + subjName +
                  "' requires type-name arms or 'None', not literal patterns");
        ok = false;
      } else if (seenNone) {
        error(arm->getLocation(),
              "duplicate 'None' arm in match on '" + subjName + "'");
        ok = false;
      } else {
        seenNone = true;
      }
    } else {
      TypeContext what("match arm");
      what.setFunction(enclosingFunction());
      // The binding's type as its template writes it, its annotation.
      const ast::Type *annotation = arm->getBindType();
      // A qualifier written on the arm's type is the binding's, which must
      // be the subject's form (bindArmName).
      const auto [resolvedArmTy, written] =
          resolveSlot(arm->getArmType(), arm->getLocation(), what);
      arm->setArmType(resolvedArmTy); // write canonical pointer back
      ast::Type *bindTy = nullptr;
      if (!resolvedArmTy) {
        ok = false; // resolveType reported the unknown type
      } else if (ast::isa<ast::OptionalType>(resolvedArmTy)) {
        error(arm->getLocation(),
              "match arm type '" + typeName(resolvedArmTy) +
                  "' cannot be optional; name '" + typeName(inner) +
                  "' for the present case and 'None' for the absent case");
        ok = false;
      } else if (seenInner) {
        error(arm->getLocation(),
              "unreachable arm: the '" + typeName(inner) +
                  "' arm above already matches every non-None value");
        ok = false;
      } else if (innerCt) {
        auto *armCt = ast::dyn_cast<ast::ClassType>(resolvedArmTy);
        if (!armCt || !armCt->isSubtypeOf(innerCt)) {
          error(arm->getLocation(),
                "type '" + typeName(resolvedArmTy) +
                    "' is not a subclass of '" + typeName(inner) +
                    "' (the match subject has type '" + subjName + "')");
          ok = false;
        } else {
          // The arm naming T unwraps any present value; a strict subclass's
          // arm is a class test, which an arm above for a class it is one
          // of has taken.
          auto above =
              std::find_if(taken.begin(), taken.end(), [&](ast::ClassType *t) {
                return armCt->isSubtypeOf(t);
              });
          if (armCt != innerCt && above != taken.end()) {
            error(arm->getLocation(), "unreachable arm: the '" +
                                          typeName(*above) +
                                          "' arm above already matches it");
            ok = false;
            bindTy = armCt;
          } else if (armCt != innerCt &&
                     !checkNotMutex(node->getSubject(), arm->getLocation())) {
            // The test reads a cell's contents (#368); the binding is
            // poisoned below.
            ok = false;
          } else {
            bindTy = armCt;
          }
          if (armCt != innerCt)
            taken.push_back(armCt);
        }
      } else {
        // `int?`: the `int` arm unwraps the present value, a plain `int`;
        // likewise the function type of a `((int) -> int)?`, the enum of a
        // `Suit?`, the tuple or the struct of a `(int, Str)?` / `P?`, the
        // array of an `[int; 3]?`, the result of an `(int ! E)?`, and the cell
        // of a generic's `T?`.
        if (resolvedArmTy != inner) {
          error(arm->getLocation(),
                "match arm type '" + typeName(resolvedArmTy) +
                    "' does not match the optional subject type '" + subjName +
                    "'");
          ok = false;
        } else {
          bindTy = inner;
        }
      }
      if (bindTy == inner)
        seenInner = true;
      // An arm of a template naming a type parameter `T` that is an optional
      // `X?` matches an `X`, and binds it as a `T` (ASTCloner): the template
      // uses it as the `T` it names, whatever `T` is.
      if (bindTy && arm->getBindType() != arm->getArmType()) {
        bindTy =
            resolveType(arm->getBindType(), arm->getLocation(), "match arm");
        arm->setBindType(bindTy);
        if (!bindTy)
          ok = false;
      }
      // An arm in error still binds its name in the body, poisoned.
      if (arm->hasBinding() && !bindTy)
        declarePoisoned(CurrentScope, arm->getBinding());
      if (!arm->hasBinding() && bindTy && !written.FromArgument &&
          !checkArmForm(node->getSubject(), bindTy, written, "the arm matches",
                        arm->getLocation()))
        ok = false;
      if (arm->hasBinding() && bindTy) {
        if (bindArmName(arm, node->getSubject(), bindTy, written))
          noteWritten(arm->getBinding(), annotation, nullptr, writtenDecl(arm));
        else
          ok = false;
      }
    }

    if (!visitArmBody(arm, node->getSubject()))
      ok = false;
  }

  return ok;
}

} // namespace sema
} // namespace paykan
