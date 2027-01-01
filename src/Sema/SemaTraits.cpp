// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Sema: traits (#216).  A trait names the methods a type implementing it
// must have; `impl Trait for A` declares that class A implements it.  The
// block's methods join A like those of any `impl` block (populateImplMethods),
// and a requirement may also be met by a method A already has.  A class
// implements what its superclasses implement, and every class implements the
// builtin `Showable` through `Obj`.  The bounds of a template's type parameters
// (`<T is Showable>`) are checked when it is instantiated: once the module's
// `impl ... for` blocks are recorded, so an instantiation an annotation asks
// for before that is checked then.

#include "ASTClone.h"
#include "ModuleName.h"
#include "Names.h"
#include "Sema.h"
#include "SemaInternal.h"

#include <algorithm>

namespace paykan {
namespace sema {

namespace {

/// `view fn name(int, view Str) -> T`, as a requirement or a method reads;
/// `shared fn ...` for a `shared fn`.
/// Why a unique reference is not Copyable (isCopyable names no part of it).
constexpr const char *kUniqueMoveOnly =
    "a unique reference, a 'Str' or a future is move-only";

} // namespace

bool detail::namesParam(const ast::Type *ann, const StringSet &params) {
  auto any = [&](const std::vector<ast::Type *> &parts) {
    return std::any_of(parts.begin(), parts.end(), [&](const ast::Type *t) {
      return namesParam(t, params);
    });
  };
  if (!ann || ast::isa<ast::StructType>(ann))
    return false;
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(ann))
    return params.count(ct->getName()) != 0;
  if (const auto *gt = ast::dyn_cast<ast::GenericType>(ann))
    return any(gt->getArgs());
  if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(ann))
    return namesParam(qt->getInnerType(), params);
  if (const auto *at = ast::dyn_cast<ast::AtomicType>(ann))
    return namesParam(at->getInnerType(), params);
  if (const auto *tt = ast::dyn_cast<ast::TaskType>(ann))
    return namesParam(tt->getInnerType(), params);
  if (const auto *rt = ast::dyn_cast<ast::FallibleType>(ann))
    return namesParam(rt->getSuccessType(), params) || any(rt->getErrorTypes());
  if (const auto *ot = ast::dyn_cast<ast::OptionalType>(ann))
    return namesParam(ot->getInnerType(), params);
  if (const auto *at = ast::dyn_cast<ast::ArrayType>(ann))
    return namesParam(at->getElementType(), params);
  if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(ann))
    return namesParam(ft->getElementType(), params);
  if (const auto *tt = ast::dyn_cast<ast::TupleType>(ann))
    return any(tt->getElementTypes());
  if (const auto *ft = ast::dyn_cast<ast::FunctionType>(ann))
    return any(ft->getParamTypes()) || namesParam(ft->getReturnType(), params);
  return false; // a built-in type, an enum
}

using detail::namesParam;

void Sema::registerBuiltinTraits() {
  // `trait <name> { view fn <method>(<params>) -> <ret>; }`, or `trait
  // <name>;` without a method, implemented by @p impls.
  auto builtin = [&](const char *name, const char *method, ast::Type *ret,
                     const std::vector<ast::Type *> &impls,
                     std::vector<ast::Param> params = {}) {
    std::vector<ast::FuncDecl *> methods;
    if (method) {
      auto *fn =
          Ctx.make<ast::FuncDecl>(ast::SourceLocation(), Ctx.intern(method),
                                  std::move(params), ret, nullptr);
      fn->setView(true);
      methods.push_back(fn);
    }
    auto *decl = Ctx.make<ast::TraitDecl>(
        ast::SourceLocation(), Ctx.intern(name),
        std::vector<const std::string *>{}, std::move(methods));
    TraitInfo &info = Traits[name];
    info.Decl = decl;
    info.IsBuiltin = true;
    for (ast::Type *t : impls)
      TraitImpls[t].push_back({&info, {}});
  };
  // The numeric types, `int` and `float` first.
  std::vector<ast::Type *> numerics;
  std::vector<ast::Type *> integers;
  for (unsigned k = 0; k < ast::BuiltinType::kNumKinds; ++k) {
    auto kind = static_cast<ast::BuiltinType::Kind>(k);
    if (ast::BuiltinType::isNumericKind(kind))
      numerics.push_back(Ctx.getBuiltinType(kind));
    if (ast::BuiltinType::isIntegerKind(kind))
      integers.push_back(Ctx.getBuiltinType(kind));
  }
  // Showable is implemented by Obj, the scalars (whose `toString` is their
  // `Str` conversion) and the tuples (traitImplOwner).
  std::vector<ast::Type *> show{Ctx.getObjTy()};
  show.insert(show.end(), numerics.begin(), numerics.end());
  show.push_back(Ctx.getBoolTy());
  show.push_back(Ctx.getCharTy());
  builtin(names::kTraitShowable, names::kMethodToString, Ctx.getStrTy(), show);
  // Equatable, `view fn equals(other: view Self) -> bool`, by Obj (every
  // class, whose `equals` is Obj's virtual one, its parameter an `Obj`), the
  // numbers and bool and char; an aggregate by its parts, or a struct's or
  // an enum's own block (traitImplOwner).  `==` and `!=` are its.
  ast::Type *self = Ctx.make<ast::ClassType>(ast::SourceLocation(),
                                             Ctx.intern(names::kSelfType));
  std::vector<ast::Type *> equatable{Ctx.getObjTy()};
  equatable.insert(equatable.end(), numerics.begin(), numerics.end());
  equatable.push_back(Ctx.getBoolTy());
  equatable.push_back(Ctx.getCharTy());
  builtin(names::kTraitEquatable, names::kMethodEquals, Ctx.getBoolTy(),
          equatable,
          {ast::Param{&Ctx.intern("other"),
                      self,
                      ast::ParamMode::View,
                      {},
                      ast::SourceLocation()}});
  // Hashable by the integer types, bool, char and Str (whose `hash` is the
  // runtime's PaykanInt_hash / PaykanString_hash); a class implements it
  // with an `impl Hashable for` block, a type that is Equatable.  Not a
  // float, whose `==` is not an equivalence.
  std::vector<ast::Type *> hashable = integers;
  hashable.push_back(Ctx.getBoolTy());
  hashable.push_back(Ctx.getCharTy());
  hashable.push_back(Ctx.getStrTy());
  builtin(names::kTraitHashable, names::kMethodHash, Ctx.getIntTy(), hashable);
  // ValueType by the types held in place and copied whole: the numeric
  // types, bool and char here, and every enum, tuple, fixed-size array and
  // function type (traitImplOwner).  Not a class, Str or an optional.
  std::vector<ast::Type *> values = numerics;
  values.push_back(Ctx.getBoolTy());
  values.push_back(Ctx.getCharTy());
  builtin(names::kTraitValueType, nullptr, nullptr, values);
  // Copyable (the concurrency prototype) by what a type holds: the scalars
  // here, and every aggregate of Copyable parts (traitImplOwner).
  builtin(names::kTraitCopyable, nullptr, nullptr, values);
  // Cloneable, `view fn clone() -> Self` (#369): every Copyable type (the
  // scalars here), `Str`, and an aggregate of Cloneable parts
  // (traitImplOwner); a class opts in with `impl Cloneable for`.
  // Sendable (#378) by what a type holds: nothing the send check refuses
  // (traitImplOwner).
  builtin(names::kTraitSendable, nullptr, nullptr, {});
  // Deinitializable (#378): every class, by the `__deinit__` it declares
  // or by none (traitImplOwner).  The method is nothing a bound calls.
  builtin(names::kTraitDeinitializable, nullptr, nullptr, {});
  // Raisable (docs/language/20-errors.md): what `raise` takes and an error
  // set holds.  A class or a struct implements it with an `impl Raisable
  // for` block, an error-set value through its members (traitImplOwner);
  // nothing by default.
  builtin(names::kTraitRaisable, names::kMethodMessage, Ctx.getStrTy(), {});
  std::vector<ast::Type *> cloneable = values;
  cloneable.push_back(Ctx.getStrTy());
  builtin(names::kTraitCloneable, names::kMethodClone,
          Ctx.make<ast::ClassType>(ast::SourceLocation(),
                                   Ctx.intern(names::kSelfType)),
          cloneable);
}

bool Sema::declareTraits(ast::TranslationUnit *tu) {
  bool ok = true;
  for (auto *td : tu->getTraitDecls()) {
    const std::string &name = td->getName();
    if (auto it = Traits.find(name); it != Traits.end()) {
      error(td->getLocation(),
            it->second.IsBuiltin
                ? "'" + name + "' is a builtin trait and cannot be redeclared"
                : "redefinition of trait '" + name + "'");
      ok = false;
      continue;
    }
    if (!checkDeclNameAvailable(name, td->getLocation(), DeclKind::Trait)) {
      ok = false;
      continue;
    }
    StringSet seen;
    for (auto *p : td->getTypeParams())
      if (!seen.insert(*p).second || *p == names::kSelfType ||
          Ctx.lookupType(*p)) {
        error(td->getLocation(), "type parameter '" + *p + "' of trait '" +
                                     name +
                                     "' repeats a name or shadows a type");
        ok = false;
      }
    Traits[name].Decl = td;
  }
  return ok;
}

bool Sema::checkTraitDecls(ast::TranslationUnit *tu) {
  bool ok = true;
  for (auto *td : tu->getTraitDecls()) {
    auto it = Traits.find(td->getName());
    if (it == Traits.end() || it->second.Decl != td)
      continue; // rejected by declareTraits
    // `Self` and the type parameters are each implementation's: what a
    // signature is for them is checked at its block (checkTraitImpl).
    StringSet params{std::string(names::kSelfType)};
    for (auto *p : td->getTypeParams())
      params.insert(*p);
    StringSet seen;
    for (auto *fn : td->getMethods()) {
      if (!seen.insert(fn->getName()).second) {
        error(fn->getLocation(), "duplicate method '" + fn->getName() +
                                     "' in trait '" + td->getName() + "'");
        ok = false;
      } else if (const char *role = names::compilerMemberRole(fn->getName())) {
        error(fn->getLocation(), "a trait cannot require '" + fn->getName() +
                                     "': it is reserved for the "
                                     "compiler-generated " +
                                     role);
        it->second.Erroneous = true; // no type is asked for it
        ok = false;
      } else if (fn->getName() == names::kMethodInit ||
                 fn->getName() == names::kMethodSuper ||
                 fn->getName() == names::kMethodDeinit) {
        error(fn->getLocation(),
              "a trait cannot require '" + fn->getName() + "'");
        it->second.Erroneous = true; // no type is asked for it
        ok = false;
      }
      // A requirement's parameters follow every function's rules: distinct
      // names, none a type's.  It has no body, so a function of the module
      // can name one (as a native function's).
      const std::string what =
          "method '" + fn->getName() + "' of trait '" + td->getName() + "'";
      bool paramsOk = checkDistinctParams(fn, what);
      for (const auto &p : fn->getParams())
        paramsOk =
            paramsOk && checkBinderName(p.getName(), p.Loc,
                                        /*binds=*/false, "a parameter name");
      // A check that waits for the `impl` blocks is the trait's, and
      // fails for every implementation (checkPendingBounds,
      // checkPendingRaisables): the blocks are compared after it.
      const ast::Decl *const savedOf = std::exchange(CheckingBoundsOf, td);
      const bool sigOk =
          paramsOk && checkRequirement(fn, params, td->getName());
      CheckingBoundsOf = savedOf;
      if (!sigOk || (fn->isAsync() &&
                     (!checkAsyncModes(fn) ||
                      (fn->getReturnType() &&
                       !checkAsyncResultForm(fn, fn->getReturnType()))))) {
        it->second.Erroneous = true;
        ok = false;
      }
    }
  }
  return ok;
}

bool Sema::checkRequirement(const ast::FuncDecl *fn, const StringSet &params,
                            const std::string &traitName) {
  // As resolveRequirement resolves it, part by part, with nothing put for
  // `Self` or a type parameter: `view Other<Q>` of an `Other<W is
  // Copyable>` is a requirement for a `Conv<int>` and an error for a
  // `Conv<Str>`, and `atomic Q` one for a `Conv<int>` and an error for a
  // `Conv<Node>`.  `atomic (Q, int)` is an error for every argument.
  ast::ASTCloner cloner(Ctx, {});
  const TypeFlags none{false, false};
  const std::string what =
      "method '" + fn->getName() + "' of trait '" + traitName + "'";
  if (ast::Type *ret = fn->getReturnType()) {
    if (namesParam(ret, params)) {
      if (!checkBoundArgument(ret, params, fn->getLocation(), what,
                              PartKind::Whole, none))
        return false;
    } else {
      TypeContext ctx(what);
      ctx.setNoTypeParam(); // a requirement is never generic
      allowFuture();
      if (!resolveType(cloner.cloneType(ret), fn->getLocation(), ctx))
        return false;
    }
  }
  for (const auto &p : fn->getParams()) {
    if (p.getName() == names::kSelf) {
      error(p.Loc, "'self' cannot be used as a parameter name of " + what +
                       "; it is the implicit receiver");
      return false;
    }
    const std::string param = "parameter '" + p.getName() + "' of " + what;
    // A borrow may be a slice, as a method's parameter may.
    const bool slice = p.Mode != ast::ParamMode::Value;
    if (namesParam(p.ParamType, params)) {
      if (!checkBoundArgument(p.ParamType, params, p.Loc, param,
                              PartKind::Whole,
                              {false, slice, false, ast::ParamMode::Value,
                               /*Borrows=*/true}))
        return false;
    } else {
      SliceAllowed = slice;
      BorrowsAllowed = true;
      allowFuture(p.Mode);
      TypeContext ctx(param);
      ctx.setNoTypeParam(); // a requirement is never generic
      if (!resolveValueType(cloner.cloneType(p.ParamType), p.Loc, ctx))
        return false;
    }
  }
  return true;
}

bool Sema::resolveRequirement(const ast::FuncDecl *fn, const Subst &subst,
                              const std::string &traitName, RequiredSig &out,
                              ast::SourceLocation block,
                              const ast::Decl *trait) {
  ast::ASTCloner cloner(Ctx, subst);
  const std::string what =
      "method '" + fn->getName() + "' of trait '" + traitName + "'";
  // For a block: what is wrong is its own, reported at it, and noted where
  // the requirement writes the part it is in (Sema::error).
  BlockRequirement here{
      trait, InstantiationStack.size(), {},
      {},    Diags.getSourceName(),     Diags.getSourceLines()};
  struct Resolving {
    Sema &S;
    BlockRequirement *Saved;
    Resolving(Sema &s, BlockRequirement *r)
        : S(s), Saved(std::exchange(s.ResolvingRequirement, r)) {}
    ~Resolving() { S.ResolvingRequirement = Saved; }
    Resolving(const Resolving &) = delete;
    Resolving &operator=(const Resolving &) = delete;
  } resolving(*this, block.isValid() ? &here : ResolvingRequirement);
  out.Ret = Ctx.getVoidTy();
  if (ast::Type *ret = fn->getReturnType()) {
    here.Part = "the result of " + what;
    here.PartLoc =
        ret->getLocation().isValid() ? ret->getLocation() : fn->getLocation();
    allowFuture();
    const SlotType slot =
        resolveSlot(cloner.cloneType(ret),
                    block.isValid() ? block : fn->getLocation(), what);
    out.Ret = slot.Ty;
    if (!out.Ret)
      return false;
    out.RetQual = slot.Qual;
  }
  // What a method of its colour returns: a task of the result in its form,
  // as declareMethod makes an implementing method's.
  if (fn->isAsync())
    out.Ret = taskOf(out.Ret);
  for (const auto &p : fn->getParams()) {
    if (p.getName() == names::kSelf) {
      error(p.Loc, "'self' cannot be used as a parameter name of " + what +
                       "; it is the implicit receiver");
      return false;
    }
    here.Part = "parameter '" + p.getName() + "' of " + what;
    here.PartLoc = p.Loc;
    SliceAllowed = p.Mode != ast::ParamMode::Value; // as declareMethod's
    BorrowsAllowed = true;
    allowFuture(p.Mode);
    const SlotType slot =
        resolveValueSlot(cloner.cloneType(p.ParamType),
                         block.isValid() ? block : p.Loc, here.Part);
    if (!slot.Ty)
      return false;
    out.Params.push_back(slot.Ty);
    out.ParamQuals.push_back(slot.Qual);
  }
  out.Modes = ast::paramModes(fn->getParams());
  out.Modes.Result = fn->getResultMode();
  return true;
}

const Sema::TraitInfo *Sema::lookUpTrait(ast::Type *ref,
                                         ast::SourceLocation loc,
                                         const ast::ImplDecl *block,
                                         const ast::Decl *declaring) {
  std::string name;
  size_t args = 0;
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ref)) {
    name = ct->getName();
  } else if (auto *gt = ast::dyn_cast<ast::GenericType>(ref)) {
    name = gt->getName();
    args = gt->getNumArgs();
  } else {
    error(loc, "'" + typeName(ref) + "' is not a trait");
    return nullptr;
  }
  // The block's own parameter, named where a trait goes.  As the block's
  // trait written bare (`impl T for Box<T>`), a trait of its name is not the
  // one named either: an instance has its type argument there.  With type
  // arguments (`impl T<int> for Box<T>`) the name is a trait's, as an
  // instance keeps it (a type parameter takes none), and so is a bound's of
  // a generic member of the block, as it always has been.
  const bool param =
      block &&
      std::any_of(block->getTypeParams().begin(), block->getTypeParams().end(),
                  [&](const std::string *p) { return *p == name; });
  // The template's or the member's own, named as a bound (`U is T`).
  const std::vector<const std::string *> *own =
      declaring && ast::isa<ast::ClassType>(ref)
          ? detail::typeParamsOf(declaring)
          : nullptr;
  const bool ownParam =
      own && std::any_of(own->begin(), own->end(),
                         [&](const std::string *p) { return *p == name; });
  auto it = Traits.find(name);
  if (it == Traits.end() ||
      (param && ref == block->getTrait() && ast::isa<ast::ClassType>(ref))) {
    // (A parameter named `Show` is that parameter.)
    if (it == Traits.end() && !param && !ownParam &&
        (isFailedImportUse(name) || reportRenamedTrait(name, loc)))
      return nullptr;
    // (A class of the module by its name: a template's block is checked
    // before the classes are registered.)
    const bool type = Ctx.lookupType(name) || LocalClassNames.count(name) ||
                      ClassTemplates.count(name) ||
                      StructTemplates.count(name) || EnumTemplates.count(name);
    if (type)
      error(loc, "'" + name + "' is not a trait");
    else if (ownParam)
      error(loc, "'" + name + "' is a type parameter of '" +
                     (ast::isa<ast::FuncDecl>(declaring)
                          ? ast::cast<ast::FuncDecl>(declaring)->getName()
                          : detail::templateDeclName(declaring)) +
                     "', not a trait");
    else if (param)
      // (An `is` entry's block is not one the program wrote.)
      error(loc, "'" + name + "' is a type parameter of " +
                     (block->isListEntry() ? "'" : "the 'impl' block for '") +
                     block->getTypeName() + "', not a trait");
    else if (!reportPrivateImport(name, loc))
      error(loc, "unknown trait '" + name + "'");
    return nullptr;
  }
  const auto &params = it->second.Decl->getTypeParams();
  if (args != params.size()) {
    error(loc, "trait '" + name + "' expects " + std::to_string(params.size()) +
                   " type argument(s), got " + std::to_string(args));
    return nullptr;
  }
  return &it->second;
}

bool Sema::reportRenamedTrait(const std::string &name,
                              ast::SourceLocation loc) {
  // The built-in traits are named as adjectives (#378).  A trait or a type
  // of the program's own named `Show` is that, and not the trait renamed.
  // (A class of the module by its name: a template's block is checked
  // before the classes are registered.)
  if (name != names::kTraitShowableWas || Traits.count(name) ||
      Ctx.lookupType(name) || LocalClassNames.count(name) ||
      ClassTemplates.count(name) || StructTemplates.count(name) ||
      EnumTemplates.count(name))
    return false;
  error(loc, std::string("'") + names::kTraitShowableWas + "' is now '" +
                 names::kTraitShowable + "'");
  return true;
}

std::optional<Sema::TraitRef>
Sema::resolveTraitRef(ast::Type *ref, const Subst &subst,
                      ast::SourceLocation loc, const ast::ImplDecl *block,
                      const ast::FuncDecl *method) {
  const TraitInfo *trait = lookUpTrait(ref, loc, block);
  if (!trait)
    return std::nullopt;
  TraitRef tr{trait, {}};
  const auto *gt = ast::dyn_cast<ast::GenericType>(ref);
  if (!gt)
    return tr;
  ast::ASTCloner cloner(Ctx, subst);
  // A trait's type argument keeps its form (#368), as a template's does:
  // `Src<shared view Node>` is not `Src<Node>`.
  for (size_t i = 0; i < gt->getNumArgs(); ++i) {
    TypeContext what("type argument " + std::to_string(i + 1) + " of trait '" +
                     gt->getName() + "'");
    if (method)
      what.setFunction(method);
    else if (block)
      what.setNoTypeParam();
    auto *t =
        resolveTypeArgument(cloner.cloneType(gt->getArgs()[i]), loc, what);
    if (!t)
      return std::nullopt;
    tr.Args.push_back(t);
  }
  return tr;
}

bool Sema::checkImplTrait(const ast::ImplDecl *im) {
  // What the trait names is the same for every instance: a trait, with as
  // many type arguments as it takes, each made of types the module has.
  const TraitInfo *trait = lookUpTrait(im->getTrait(), im->getLocation(), im);
  if (!trait)
    return false;
  const auto *gt = ast::dyn_cast<ast::GenericType>(im->getTrait());
  if (!gt)
    return true;
  // Its type arguments by their names: the module's classes are declared
  // after its templates, so nothing is resolved here (checkBlockTraits,
  // once they are; and each instance, checkTraitImpl, for what its
  // arguments make `Conv<Other<T>>` of an `Other<W is Copyable>`).
  StringSet params;
  for (const std::string *p : im->getTypeParams())
    params.insert(*p);
  for (size_t i = 0; i < gt->getNumArgs(); ++i) {
    const std::string n = std::to_string(i + 1);
    TypeContext what({"type argument ", n, " of trait '", gt->getName(), "'"});
    what.setNoTypeParam();
    if (!namesTypes(gt->getArgs()[i], params, im->getLocation(), what))
      return false;
  }
  return true;
}

bool Sema::checkBlockTraits() {
  // The module's own templates' blocks that passed checkImplTrait, an `is`
  // entry's too, in the order they are written.
  std::vector<const ast::ImplDecl *> blocks;
  for (const auto &[tmpl, impls] : TemplateImpls)
    if (!foreignOrigin(tmpl))
      for (const ast::ImplDecl *im : impls)
        if (im->getTrait() && ast::isa<ast::GenericType>(im->getTrait()))
          blocks.push_back(im);
  // By position, never by address.
  // NOLINTNEXTLINE(bugprone-nondeterministic-pointer-iteration-order)
  std::sort(blocks.begin(), blocks.end(),
            [](const ast::ImplDecl *a, const ast::ImplDecl *b) {
              return std::pair(a->getLocation().getLineStart(),
                               a->getLocation().getColumnStart()) <
                     std::pair(b->getLocation().getLineStart(),
                               b->getLocation().getColumnStart());
            });
  bool ok = true;
  for (const ast::ImplDecl *im : blocks) {
    StringSet params;
    for (const std::string *p : im->getTypeParams())
      params.insert(*p);
    // Its trait's arguments as a bound's are: what names no parameter
    // resolved, and what does looked at for what no argument changes
    // (`Conv<[T]>`).  A block that fails is no instance's conformance, and
    // one whose check waits for the conformances fails there
    // (checkPendingBounds).
    const ast::Decl *const savedOf = std::exchange(CheckingBoundsOf, im);
    if (!checkBoundTrait(im->getTrait(), params, im->getLocation(), im)) {
      RefusedImpls.insert(im);
      ok = false;
    }
    CheckingBoundsOf = savedOf;
  }
  return ok;
}

bool Sema::checkBoundTrait(ast::Type *b, const StringSet &params,
                           ast::SourceLocation loc, const ast::ImplDecl *block,
                           const ast::FuncDecl *method,
                           const ast::Decl *declaring) {
  // A trait, with as many type arguments as it takes, for every use.
  if (!lookUpTrait(b, loc, block, declaring))
    return false;
  const auto *gt = ast::dyn_cast<ast::GenericType>(b);
  if (!gt)
    return true;
  ast::ASTCloner cloner(Ctx, {});
  for (size_t i = 0; i < gt->getNumArgs(); ++i) {
    ast::Type *arg = gt->getArgs()[i];
    const std::string n = std::to_string(i + 1);
    // Written where resolveTraitRef says it is: in the method, or in a
    // block's trait.
    TypeContext what({"type argument ", n, " of trait '", gt->getName(), "'"});
    if (method)
      what.setFunction(method);
    else if (block)
      what.setNoTypeParam();
    // A type argument that names no parameter is the same for every use:
    // resolved here, once, as a use resolves it (resolveTraitRef).
    if (!namesParam(arg, params)) {
      if (!resolveTypeArgument(cloner.cloneType(arg), loc, what))
        return false;
      continue;
    }
    // One that names a parameter is what each use's arguments make it
    // (checkBounds): `Conv<Other<A>>` of an `Other<W is Copyable>` is a bound
    // for an `int` and an error for a `Str`, and `Conv<atomic A>` one for
    // an `int` and an error for a class.  Here, only what no argument
    // changes: no stand-in is put for a parameter, and nothing is
    // instantiated for one.
    if (!checkBoundArgument(arg, params, loc, what, PartKind::TypeArgument,
                            {false, false}))
      return false;
  }
  return true;
}

bool Sema::checkBoundArgument(ast::Type *ann, const StringSet &params,
                              ast::SourceLocation loc,
                              const TypeContext &context, PartKind kind,
                              const TypeFlags &flags) {
  // Looked at as resolveType looks at it, part by part (Sema.cpp), for
  // what it finds whatever the parameters are.  A part that names no
  // parameter is resolved as a use resolves it.
  const TypeFlags none{false, false};
  // The parts of an array or a tuple: borrowed elements where the whole
  // may hold them (resolveFixedArrayAnnotation and the like).
  const TypeFlags nested{false, false, false, ast::ParamMode::Value,
                         flags.Borrows};
  auto elementMode = [&](ast::ParamMode mode, ast::Type *elem,
                         const std::string &what) {
    return checkElementMode(mode, elem, elem, {}, flags, what, ann, context,
                            loc);
  };
  // A parameter: what each use gives.
  if (ast::isa<ast::ClassType>(ann))
    return true;
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ann)) {
    // resolveQualifiedAnnotation: the inner type, then what the qualifier
    // qualifies, as checkQualifierApplies and checkPartQualifier say.
    ast::Type *inner = qt->getInnerType();
    if (!checkBoundArgument(inner, params, loc, context, kind, flags))
      return false;
    const ast::Qualifier q = qt->getQualifier();
    switch (boundShape(inner)) {
    case BoundShape::Function:
      error(loc, functionValueQualifierError(q, typeName(inner)));
      return false;
    case BoundShape::Object:
      // An object takes each qualifier, and one that qualifies a part is the
      // part's to take.
      return checkPartQualifier(q, kind, loc);
    case BoundShape::Param:
      // A parameter's own form joins it: into the one written, or into no
      // form at all (joinQualifiers), but for the writes, which a `shared`
      // argument's takes.  One no part of this kind takes is wrong
      // whatever the argument is (`Conv<mutex A>`).  `atomic A` is not one
      // of those: over a number it is the cell, which every part holds, and
      // over a reference the frozen object, which each use is judged on.
      if (q.Form != ast::QualForm::Unique && q.Form != ast::QualForm::Atomic)
        return checkPartQualifier(q, kind, loc);
      return true;
    case BoundShape::Value:
      // A tuple, or an instance of a generic struct or enum, is a value
      // whatever its arguments are, and so is its optional: it takes no
      // qualifier.  (ast::isRefType takes the optional of an instance not
      // resolved yet for an object's.)
      return checkQualifierApplies(q, inner, loc, /*isValue=*/true);
    default:
      // What a value is told to do is each use's to say (box it, or not),
      // and an array's elements take it as they are.
      return true;
    }
  }
  if (auto *at = ast::dyn_cast<ast::AtomicType>(ann)) {
    // resolveAtomicAnnotation: what it holds, then a number, a `bool` or a
    // `char`.
    ast::Type *inner = at->getInnerType();
    if (!checkBoundArgument(inner, params, loc, context, kind, none))
      return false;
    // `atomic A`: a parameter's, or what is said of it.  An optional is no
    // number, whatever it holds (`atomic A?`), nor is an `atomic` (`atomic
    // atomic A`), and `Self`, a class or a struct, is never one.
    const auto *ct = ast::dyn_cast<ast::ClassType>(inner);
    if ((ct && !(ct->getName() == names::kSelfType &&
                 params.count(std::string(names::kSelfType)))) ||
        ast::isa<ast::QualifiedType>(inner))
      return true;
    error(loc, notAtomicContentsError(typeName(inner),
                                      boundShape(inner) == BoundShape::Object));
    return false;
  }
  if (auto *st = ast::dyn_cast<ast::ArrayType>(ann)) {
    // resolveSliceAnnotation: a slice only where one may be, which is
    // reported before its element is looked at; then its element, which
    // may be a fixed array.
    if (!flags.Slice) {
      static_cast<void>(resolveSliceAnnotation(st, loc, context, flags));
      return false;
    }
    const TypeContext element(context, {" element"});
    if (!elementMode(st->getElemMode(), st->getElementType(), element.str()))
      return false;
    return checkBoundArgument(st->getElementType(), params, loc, element,
                              PartKind::ArrayElement, nested);
  }
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ann)) {
    // resolveFixedArrayAnnotation: an array of arrays is one, its innermost
    // element looked at first; then whether one may be here, a length `_`,
    // and how many elements its lengths give (what it holds is each use's).
    ast::Type *elem = ft;
    ast::Qualifier held;
    int64_t count = 1;
    bool tooBig = false;
    const TypeContext element(context, {" element"});
    while (auto *f = ast::dyn_cast<ast::FixedArrayType>(elem)) {
      held = f->getElemQual();
      elem = f->getElementType();
      if (!elementMode(f->getElemMode(), elem, element.str()))
        return false;
      // (As fixedElementBytes counts them; `_` is no length yet.)
      if (f->isInferred() || tooBig)
        continue;
      if (f->getLength() > kMaxFixedArrayElements / count)
        tooBig = true;
      else
        count *= f->getLength();
    }
    if (!checkBoundArgument(Ctx.getQualifiedType(held, elem), params, loc,
                            element, PartKind::ArrayElement, nested))
      return false;
    if (hasInferredLength(ft)) {
      if (flags.Inferred)
        return true; // its size is checked once its lengths are inferred
      error(loc, context.str() + " has type '" + typeName(ft) +
                     "': a length can be '_' only in a variable declaration "
                     "with an initializer, which gives it");
      return false;
    }
    if (tooBig) {
      error(loc, context.str() + " has type '" + typeName(ft) +
                     "', which is too big: a fixed-size array holds at most " +
                     std::to_string(kMaxFixedArrayElements) + " elements");
      return false;
    }
    return true;
  }
  if (auto *gt = ast::dyn_cast<ast::GenericType>(ann)) {
    // resolveGenericAnnotation: each argument, as a type argument, then the
    // instance (checkBoundInstance).
    std::vector<ast::Type *> args(gt->getNumArgs(), nullptr);
    for (size_t i = 0; i < gt->getNumArgs(); ++i) {
      const std::string n = std::to_string(i + 1);
      const TypeContext argument(
          context, {" type argument ", n, " of '", gt->getName(), "'"});
      ast::Type *a = gt->getArgs()[i];
      if (namesParam(a, params)) {
        if (!checkBoundArgument(a, params, loc, argument,
                                PartKind::TypeArgument, none))
          return false;
        continue;
      }
      ast::Qualifier q;
      ast::Type *t =
          resolveBoundPart(a, loc, argument, PartKind::TypeArgument, none, q);
      if (!t)
        return false;
      args[i] = Ctx.getQualifiedType(q, t); // as resolveTypeArgument
    }
    return checkBoundInstance(gt, args, loc);
  }
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ann))
    // resolveOptionalAnnotation: what it holds (whether that may be
    // optional, and its size, are each use's).
    return checkBoundArgument(ot->getInnerType(), params, loc, context, kind,
                              none);
  if (auto *fnt = ast::dyn_cast<ast::FunctionType>(ann)) {
    // resolveFunctionAnnotation: each parameter, as a function's (a slice
    // for a borrow, which takes no qualifier), then the result.
    for (size_t i = 0; i < fnt->getNumParams(); ++i) {
      const std::string n = std::to_string(i + 1);
      const TypeContext what(context, {" parameter ", n});
      const ast::ParamMode mode = fnt->getMode(i);
      const TypeFlags part{false, mode != ast::ParamMode::Value, false,
                           ast::ParamMode::Value, /*Borrows=*/true};
      ast::Type *p =
          Ctx.getQualifiedType(fnt->getParamQual(i), fnt->getParamType(i));
      if (namesParam(p, params)) {
        if (!checkBoundArgument(p, params, loc, what, PartKind::FunctionPart,
                                part))
          return false;
        // A qualifier written on a borrow of an object or a parameter is
        // wrong whatever the argument is: a borrow is written with none,
        // and one only the argument gives stands (#433).
        const auto *qt = ast::dyn_cast<ast::QualifiedType>(p);
        const BoundShape shape =
            qt ? boundShape(qt->getInnerType()) : BoundShape::Other;
        if ((shape == BoundShape::Object || shape == BoundShape::Param) &&
            !checkBorrowQualifier(qt->getQualifier(), p, mode, what.str(), loc))
          return false;
        continue;
      }
      ast::Qualifier q;
      ast::Type *t =
          resolveBoundPart(p, loc, what, PartKind::FunctionPart, part, q);
      if (!t)
        return false;
      if (t == Ctx.getVoidTy()) {
        error(loc, what.str() + " cannot have type 'void'");
        return false;
      }
      if (!checkBorrowQualifier(q, p, mode, what.str(), loc))
        return false;
    }
    const TypeContext result(context, {" result"});
    ast::Type *r =
        Ctx.getQualifiedType(fnt->getResultQual(), fnt->getReturnType());
    if (namesParam(r, params))
      return checkBoundArgument(r, params, loc, result, PartKind::FunctionPart,
                                none);
    ast::Qualifier q;
    return resolveBoundPart(r, loc, result, PartKind::FunctionPart, none, q) !=
           nullptr;
  }
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ann);
      tt && !ast::isa<ast::StructType>(ann)) {
    // resolveTupleAnnotation: each element, none `void`.
    for (size_t i = 0; i < tt->getArity(); ++i) {
      const std::string n = std::to_string(i);
      const TypeContext element(context, {" element ", n});
      if (!elementMode(tt->getElemMode(i), tt->getElementType(i),
                       element.str()))
        return false;
      ast::Type *e =
          Ctx.getQualifiedType(tt->getElemQual(i), tt->getElementType(i));
      if (namesParam(e, params)) {
        if (!checkBoundArgument(e, params, loc, element, PartKind::TupleElement,
                                nested))
          return false;
        continue;
      }
      ast::Qualifier q;
      ast::Type *t =
          resolveBoundPart(e, loc, element, PartKind::TupleElement, nested, q);
      if (!t)
        return false;
      if (t == Ctx.getVoidTy()) {
        error(loc, element.str() + " cannot have type 'void'");
        return false;
      }
    }
    return true;
  }
  if (auto *rt = ast::dyn_cast<ast::FallibleType>(ann)) {
    // resolveFallibleAnnotation: the set, whose members that name no
    // parameter are resolved as each use resolves them, none named twice and
    // no two related; then the success.
    const ast::SourceLocation at =
        rt->getLocation().isValid() ? rt->getLocation() : loc;
    // A member that names a parameter (an instance of a generic error) is
    // each use's, and so are the duplicates and relations it may make.
    std::vector<ast::Type *> plain;
    std::vector<ast::Type *> named;
    ast::ASTCloner cloner(Ctx, {});
    for (ast::Type *member : rt->getErrorTypes())
      (namesParam(member, params) ? named : plain)
          .push_back(cloner.cloneType(member));
    const std::string setText = "'" + typeName(rt) + "'";
    TypeContext what("the error set of " + setText);
    what.setNoTypeParam(); // no type parameter can stand there
    what.setFunction(context.function());
    std::vector<ast::Type *> members;
    if (!resolveErrorMembers(plain, setText, at, what, members))
      return false;
    ast::Type *success = rt->getSuccessType();
    if (!namesParam(success, params)) {
      ast::Qualifier q;
      ast::Type *resolved =
          resolveBoundPart(success, loc, context, kind, none, q);
      return resolved &&
             checkUnrelatedMembers(members, setText, resolved, at, named);
    }
    if (!checkBoundArgument(success, params, loc, context, kind, none))
      return false;
    // (Whether a parameter may be held in a result is each use's.)  Two
    // related members are wrong whatever the arguments are.
    return checkUnrelatedMembers(members, setText, success, at, named);
  }
  return true; // a task: what it holds is each use's
}

Sema::BoundShape Sema::boundShape(const ast::Type *ann) const {
  if (ast::isa<ast::ClassType>(ann))
    return BoundShape::Param; // (the part names a parameter)
  if (const auto *gt = ast::dyn_cast<ast::GenericType>(ann))
    // As resolveGenericAnnotation finds its template (one there is not was
    // reported).
    return StructTemplates.count(gt->getName()) ||
                   EnumTemplates.count(gt->getName())
               ? BoundShape::Value
               : BoundShape::Object;
  if (const auto *ot = ast::dyn_cast<ast::OptionalType>(ann))
    return boundShape(ot->getInnerType()); // (ast::isRefType and the like)
  if (ast::isa<ast::FunctionType>(ann))
    return BoundShape::Function;
  if (ast::isa<ast::TupleType>(ann))
    return BoundShape::Value;
  return BoundShape::Other; // an array, `atomic`, a qualified type
}

ast::Type *Sema::resolveBoundPart(ast::Type *part, ast::SourceLocation loc,
                                  const TypeContext &context, PartKind kind,
                                  const TypeFlags &flags,
                                  ast::Qualifier &qual) {
  // A copy, as resolveTraitRef resolves a copy; given what resolveType's
  // caller gives the part (the one-shot flags it takes).
  ast::ASTCloner cloner(Ctx, {});
  ast::Type *copy = cloner.cloneType(part);
  InferredLengthAllowed = flags.Inferred;
  SliceAllowed = flags.Slice;
  BorrowsAllowed = flags.Borrows;
  return resolvePart(copy, loc, context, kind, qual);
}

bool Sema::checkBoundInstance(const ast::GenericType *gt,
                              const std::vector<ast::Type *> &args,
                              ast::SourceLocation loc) {
  const std::string &name = gt->getName();
  // The template, as resolveGenericAnnotation finds it: a struct's, an
  // enum's, or else a class's.
  const ast::Decl *tmpl = nullptr;
  const std::vector<const std::string *> *tparams = nullptr;
  const ast::TypeParamBounds *tbounds = nullptr;
  const char *kind = "class";
  if (auto s = StructTemplates.find(name); s != StructTemplates.end()) {
    tmpl = s->second;
    tparams = &s->second->getTypeParams();
    tbounds = &s->second->getTypeParamBounds();
    kind = "struct";
  } else if (auto e = EnumTemplates.find(name); e != EnumTemplates.end()) {
    tmpl = e->second;
    tparams = &e->second->getTypeParams();
    tbounds = &e->second->getTypeParamBounds();
    kind = "enum";
  } else if (auto c = ClassTemplates.find(name); c != ClassTemplates.end()) {
    tmpl = c->second;
    tparams = &c->second->getTypeParams();
    tbounds = &c->second->getTypeParamBounds();
  } else {
    reportNoClassTemplate(name, Ctx.lookupClassType(name) != nullptr, loc);
    return false;
  }
  // The arguments made, each one an instance takes (an argument that names
  // a parameter is none of what checkTypeArgs refuses), and their number.
  for (size_t i = 0; i < args.size(); ++i)
    if (args[i] && !checkTypeArg(name, i, args[i], loc))
      return false;
  if (args.size() != tparams->size()) {
    error(loc, std::string("generic ") + kind + " '" + name + "' expects " +
                   std::to_string(tparams->size()) + " type argument(s), got " +
                   std::to_string(args.size()));
    return false;
  }
  // Its bounds, as checkBounds checks them: another module's own trait,
  // whatever the arguments are; `Copyable` of an instance of a generic
  // class, a unique reference, which no argument makes Copyable
  // (isCopyable); and each bound of a parameter given an argument made,
  // unless it names one given an argument that names a parameter
  // (`cl::HashMap<float, A>` is no instance: `float` is not Hashable).
  if (!checkForeignBounds(tmpl, name, *tparams, *tbounds, loc))
    return false;
  for (size_t i = 0; i < args.size() && i < tbounds->size(); ++i) {
    ast::Type *written = gt->getArgs()[i];
    const BoundShape shape = args[i] ? BoundShape::Other : boundShape(written);
    if (shape == BoundShape::Object) {
      for (ast::Type *b : (*tbounds)[i])
        if (namesBuiltinTrait(b) &&
            traitAnnotationName(b) == names::kTraitCopyable) {
          error(loc, unmetBoundError(typeName(written), names::kTraitCopyable,
                                     name, *(*tparams)[i], kUniqueMoveOnly));
          return false;
        }
    } else if (shape == BoundShape::Function) {
      // A function value (or its optional), whatever its parts are, is
      // never Showable, Hashable, Raisable or Deinitializable
      // (traitImplOwner).  (Whether it is Sendable is its captures', each
      // use's.)
      for (ast::Type *b : (*tbounds)[i]) {
        if (!namesBuiltinTrait(b))
          continue;
        const std::string trait = traitAnnotationName(b);
        if (trait == names::kTraitShowable || trait == names::kTraitHashable ||
            trait == names::kTraitRaisable ||
            trait == names::kTraitDeinitializable) {
          error(loc, unmetBoundError(typeName(written), trait, name,
                                     *(*tparams)[i], ""));
          return false;
        }
      }
    }
  }
  StringSet open;
  for (size_t i = 0; i < args.size(); ++i)
    if (!args[i])
      open.insert(*(*tparams)[i]);
  // Each parameter given an argument made is replaced by it in the bounds
  // asked, whether it has bounds of its own or not: `W is Conv<K>` of an
  // `Other<int, A, N>` asks `N` for `Conv<int>`.
  std::vector<const std::string *> given;
  ast::TypeParamBounds theirs;
  std::vector<ast::Type *> made;
  bool asks = false;
  for (size_t i = 0; i < args.size(); ++i) {
    if (!args[i])
      continue;
    std::vector<ast::Type *> asked;
    if (i < tbounds->size())
      for (ast::Type *b : (*tbounds)[i])
        if (!namesParam(b, open))
          asked.push_back(b);
    asks = asks || !asked.empty();
    given.push_back((*tparams)[i]);
    theirs.push_back(std::move(asked));
    made.push_back(args[i]);
  }
  if (!asks)
    return true;
  // (Kept: a check that waits for the `impl` blocks points to them.)
  const auto &kept =
      PartialBounds.emplace_back(std::move(given), std::move(theirs));
  return checkBounds(tmpl, name, kept.first, kept.second, made, loc);
}

bool Sema::namesTypes(ast::Type *ann, const StringSet &params,
                      ast::SourceLocation loc, const TypeContext &context) {
  if (!ann)
    return true;
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ann)) {
    if (params.count(ct->getName()) || LocalClassNames.count(ct->getName()))
      return true;
    // A name looked up, which instantiates nothing: an enum, a struct, an
    // imported type, or what it is reported as instead.
    return resolveType(ct, loc, context) != nullptr;
  }
  // A part is named in a report as resolveType names it.
  if (auto *gt = ast::dyn_cast<ast::GenericType>(ann)) {
    // Its arguments first, as an instance resolves them.
    for (size_t i = 0; i < gt->getNumArgs(); ++i) {
      const std::string n = std::to_string(i + 1);
      const TypeContext argument(
          context, {" type argument ", n, " of '", gt->getName(), "'"});
      if (!namesTypes(gt->getArgs()[i], params, loc, argument))
        return false;
    }
    return namesTemplate(gt->getName(), gt->getNumArgs(), loc);
  }
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ann))
    return namesTypes(qt->getInnerType(), params, loc, context);
  if (auto *at = ast::dyn_cast<ast::AtomicType>(ann))
    return namesTypes(at->getInnerType(), params, loc, context);
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ann))
    return namesTypes(ot->getInnerType(), params, loc, context);
  if (auto *at = ast::dyn_cast<ast::ArrayType>(ann)) {
    const TypeContext element(context, {" element"});
    return namesTypes(at->getElementType(), params, loc, element);
  }
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ann)) {
    const TypeContext element(context, {" element"});
    return namesTypes(ft->getElementType(), params, loc, element);
  }
  // (A struct is a tuple type too, and canonical: nothing to look up.)
  if (ast::isa<ast::StructType>(ann))
    return true;
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ann)) {
    for (size_t i = 0; i < tt->getArity(); ++i) {
      const std::string n = std::to_string(i);
      const TypeContext element(context, {" element ", n});
      if (!namesTypes(tt->getElementType(i), params, loc, element))
        return false;
    }
    return true;
  }
  if (auto *ft = ast::dyn_cast<ast::FunctionType>(ann)) {
    for (size_t i = 0; i < ft->getNumParams(); ++i) {
      const std::string n = std::to_string(i + 1);
      const TypeContext what(context, {" parameter ", n});
      if (!namesTypes(ft->getParamType(i), params, loc, what))
        return false;
    }
    const TypeContext result(context, {" result"});
    return namesTypes(ft->getReturnType(), params, loc, result);
  }
  return true; // a built-in type, an enum: canonical already
}

bool Sema::namesTemplate(const std::string &name, size_t args,
                         ast::SourceLocation loc) {
  // Looked for as resolveGenericAnnotation does: a struct's, an enum's, or
  // else a class's.
  const std::vector<const std::string *> *params = nullptr;
  const char *kind = "class";
  if (auto s = StructTemplates.find(name); s != StructTemplates.end()) {
    params = &s->second->getTypeParams();
    kind = "struct";
  } else if (auto e = EnumTemplates.find(name); e != EnumTemplates.end()) {
    params = &e->second->getTypeParams();
    kind = "enum";
  } else if (auto c = ClassTemplates.find(name); c != ClassTemplates.end()) {
    params = &c->second->getTypeParams();
  }
  if (!params) {
    reportNoClassTemplate(
        name, Ctx.lookupClassType(name) || LocalClassNames.count(name), loc);
    return false;
  }
  if (args != params->size()) {
    error(loc, std::string("generic ") + kind + " '" + name + "' expects " +
                   std::to_string(params->size()) + " type argument(s), got " +
                   std::to_string(args));
    return false;
  }
  return true;
}

std::string Sema::traitAnnotationName(const ast::Type *ref) {
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(ref))
    return ct->getName();
  if (const auto *gt = ast::dyn_cast<ast::GenericType>(ref))
    return gt->getName();
  return "";
}

bool Sema::namesBuiltinTrait(const ast::Type *ref) const {
  auto it = Traits.find(traitAnnotationName(ref));
  return it != Traits.end() && it->second.IsBuiltin;
}

std::string Sema::traitRefName(const TraitRef &tr) {
  std::string s = tr.Trait->Decl->getName();
  if (tr.Args.empty())
    return s;
  s += "<";
  for (size_t i = 0; i < tr.Args.size(); ++i)
    s += (i ? ", " : "") + typeName(tr.Args[i]);
  return s + ">";
}

bool Sema::sameTraitRef(const TraitRef &a, const TraitRef &b) {
  // One trait is one declaration.  Another module's is registered under
  // every qualifier that reaches it, its hidden one included (injectModule),
  // so one trait has a TraitInfo per name: a conformance recorded through
  // one name satisfies a bound resolved through another.
  const bool sameTrait =
      a.Trait == b.Trait ||
      (a.Trait && b.Trait && a.Trait->Decl && a.Trait->Decl == b.Trait->Decl);
  bool same = sameTrait && a.Args.size() == b.Args.size();
  for (size_t i = 0; same && i < a.Args.size(); ++i)
    same = typesEqual(a.Args[i], b.Args[i]);
  return same;
}

const ast::Type *Sema::traitImplOwner(ast::Type *ty, const TraitRef &tr) {
  // A type that opts out of a trait its structure would give it.
  if (tr.Trait->IsBuiltin && optOutOf(ty, tr.Trait->Decl->getName()))
    return nullptr;
  auto has = [&](const ast::Type *t) {
    auto it = TraitImpls.find(t);
    if (it == TraitImpls.end())
      return false;
    return std::any_of(
        it->second.begin(), it->second.end(),
        [&](const TraitRef &impl) { return sameTraitRef(impl, tr); });
  };
  auto isBuiltinTrait = [&](const char *name) {
    return tr.Trait->IsBuiltin && tr.Trait->Decl->getName() == name;
  };
  // Sendable by structure and by form (#378): what the send check finds
  // nothing against, a class or a qualified type argument too.
  if (isBuiltinTrait(names::kTraitSendable))
    return isSendable(ty) ? ty : nullptr;
  // Deinitializable (#378): what runs a `__deinit__` when it is destroyed,
  // which every class does (one that declares none runs nothing).
  if (isBuiltinTrait(names::kTraitDeinitializable)) {
    if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ty))
      return traitImplOwner(qt->getInnerType(), tr);
    // And a struct that declares one.
    if (auto *st = ast::dyn_cast<ast::StructType>(ty))
      return st->getDeinitMethod() ? ty : nullptr;
    return ast::isa<ast::ClassType>(ty) ? ty : nullptr;
  }
  // Equatable (`==`): a class through Obj and a number by its own, below;
  // any other type by its parts or by its own block (isEquatable).
  if (isBuiltinTrait(names::kTraitEquatable) && !ast::isa<ast::ClassType>(ty) &&
      !ast::isa<ast::BuiltinType>(ty))
    return isEquatable(ty) ? ty : nullptr;
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty)) {
    for (const ast::ClassType *c = ct; c; c = c->getSuperClass())
      if (has(c))
        return c;
    return nullptr;
  }
  // A result or a set value (docs/language/20-errors.md) answers as a
  // tagged union: a ValueType, Copyable and Cloneable by its parts; a set
  // value is Raisable through its members; neither is Showable or Hashable.
  if (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::ErrorSetType>(ty)) {
    if (isBuiltinTrait(names::kTraitValueType))
      return ty;
    if (isBuiltinTrait(names::kTraitCopyable))
      return isCopyable(ty) ? ty : nullptr;
    if (isBuiltinTrait(names::kTraitCloneable))
      return isCloneable(ty) ? ty : nullptr;
    if (isBuiltinTrait(names::kTraitRaisable))
      return ast::isa<ast::ErrorSetType>(ty) ? ty : nullptr;
    return nullptr;
  }
  // A qualified type argument (#368): Copyable and Cloneable by its form
  // (a `shared view Node` copies), never a ValueType, and any other trait as
  // its type has it.
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ty)) {
    if (isBuiltinTrait(names::kTraitCopyable))
      return isCopyable(ty) ? ty : nullptr;
    if (isBuiltinTrait(names::kTraitCloneable))
      return isCloneable(ty) ? ty : nullptr;
    if (isBuiltinTrait(names::kTraitValueType))
      return nullptr;
    return traitImplOwner(qt->getInnerType(), tr);
  }
  // Copyable by structure (the concurrency prototype).
  if (isBuiltinTrait(names::kTraitCopyable))
    return isCopyable(ty) ? ty : nullptr;
  // Cloneable by structure, or a struct's own block (#369).
  if (isBuiltinTrait(names::kTraitCloneable))
    return isCloneable(ty) ? ty : nullptr;
  // An optional shows "None" or its value's text, a tuple its elements, a
  // struct its fields and an enum its variant and its fields (the builtin
  // `Showable`), when each of them has a text.  Before the struct case.
  const bool aggregate = ast::isa<ast::OptionalType>(ty) ||
                         ast::isa<ast::TupleType>(ty) ||
                         ast::isa<ast::EnumType>(ty);
  if (aggregate && isBuiltinTrait(names::kTraitShowable))
    return hasText(ty) ? ty : nullptr;
  if (ast::isa<ast::OptionalType>(ty))
    return nullptr;
  // A struct is a ValueType; anything else, an `impl ... for` block gives
  // it.  Before the tuple cases, which a struct is too.
  if (ast::isa<ast::StructType>(ty)) {
    if (isBuiltinTrait(names::kTraitValueType))
      return ty;
    return has(ty) ? ty : nullptr;
  }
  // Every enum, tuple, fixed-size array and function type is a ValueType.
  if ((ast::isa<ast::EnumType>(ty) || ast::isa<ast::TupleType>(ty) ||
       ast::isa<ast::FixedArrayType>(ty) || ast::isa<ast::FunctionType>(ty)) &&
      isBuiltinTrait(names::kTraitValueType))
    return ty;
  // An enum's `is` list may name a trait without methods (checkEnumTraits).
  if (ast::isa<ast::TupleType>(ty))
    return nullptr;
  return has(ty) ? ty : nullptr;
}

bool Sema::hasText(ast::Type *ty, std::string *why) {
  TextQuery query;
  return hasText(ty, why, query);
}

bool Sema::hasText(ast::Type *ty, std::string *why, TextQuery &query) {
  return partsMeet(ty, why, query, names::kTraitShowable);
}

bool Sema::isEquatable(ast::Type *ty, std::string *why) {
  TextQuery query;
  return partsMeet(ty, why, query, names::kTraitEquatable);
}

bool Sema::ownTraitImpl(const ast::Type *ty, std::string_view trait) const {
  auto it = TraitImpls.find(ty);
  return it != TraitImpls.end() &&
         std::any_of(
             it->second.begin(), it->second.end(), [&](const TraitRef &tr) {
               return tr.Trait->IsBuiltin && tr.Trait->Decl->getName() == trait;
             });
}

std::string Sema::notEquatableReason(ast::Type *ty) {
  std::string why;
  if (isEquatable(ty, &why))
    return "";
  if (std::string no = optOutReason(ty, names::kTraitEquatable); !no.empty())
    return no;
  if (ast::holdsBorrow(ty))
    return "an array or a tuple with borrowed elements is not Equatable: "
           "compare its elements";
  if (!why.empty())
    return "its " + why + ", which is not Equatable";
  return ast::isFunctionValue(ty) ? "a function value is not Equatable"
                                  : "it is not Equatable";
}

bool Sema::checkEquatable(const ast::BinaryExpr *node, ast::Type *ty) {
  noteArchetypeEquality(node->getLocation(), ty);
  const std::string why = notEquatableReason(ty);
  if (why.empty())
    return true;
  std::string msg = "operator '";
  msg += node->getOpcodeStr();
  msg += "' is not defined for type '" + typeName(ty) + "': " + why;
  // A struct or an enum writes its own `equals`, unless it opts out.
  if ((ast::isa<ast::EnumType>(ty) ||
       (ast::isa<ast::StructType>(ty) &&
        !ast::cast<ast::StructType>(ty)->getVariantEnum())) &&
      !optOutOf(ty, names::kTraitEquatable))
    msg += "; write its 'equals' in an 'impl Equatable for " + typeName(ty) +
           "' block";
  error(node->getLocation(), msg);
  return false;
}

bool Sema::partsMeet(ast::Type *ty, std::string *why, TextQuery &query,
                     std::string_view trait) {
  const bool text = trait == names::kTraitShowable;
  // An array or a tuple with borrowed elements is read element by element:
  // it has neither a text nor an `equals` (notEquatableReason says so).
  if (ast::holdsBorrow(ty))
    return false;
  // One that opts out has not the trait, whatever its parts are (its
  // reason is the type's: optOutReason).
  if ((ast::isa<ast::StructType>(ty) || ast::isa<ast::EnumType>(ty)) &&
      optOutOf(ty, trait))
    return false;
  // A struct's or an enum's own block gives it the trait whatever its parts
  // are: its own `toString` or `equals`.
  if ((ast::isa<ast::StructType>(ty) || ast::isa<ast::EnumType>(ty)) &&
      ownTraitImpl(ty, trait))
    return true;
  // A result or a set value has no text: `try` or `match` it first.  It
  // compares as a tagged union, by its success and its errors.
  if (text &&
      (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::ErrorSetType>(ty)))
    return false;
  // An optional has its value's text, and "None"; it compares as its value
  // does, None equal to None.
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return partsMeet(ot->getInnerType(), why, query, trait);
  // A reference compares and shows as its object; what a mutex holds is
  // reached only in a `lock` block.
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ty))
    return qt->getQualifier().Form != ast::QualForm::Mutex &&
           partsMeet(qt->getInnerType(), why, query, trait);
  if (!text) {
    if (ty == Ctx.getVoidTy())
      return true; // the success of `! E`, of which there is one
    if (ast::isa<ast::ClassType>(ty) || ast::isa<ast::BuiltinType>(ty)) {
      const TraitRef eq{&Traits.find(names::kTraitEquatable)->second, {}};
      return traitImplOwner(ty, eq) != nullptr;
    }
    if (!ast::isa<ast::TupleType>(ty) && !ast::isa<ast::EnumType>(ty) &&
        !ast::isa<ast::FallibleType>(ty) && !ast::isa<ast::ErrorSetType>(ty) &&
        !ast::isa<ast::FixedArrayType>(ty))
      return false; // a function value, a cell, a task, a slice
  } else if (!ast::isa<ast::TupleType>(ty) && !ast::isa<ast::EnumType>(ty)) {
    // A type without parts has a text when it implements `Showable`: a
    // number, bool and char, and an object through `Obj`.
    const TraitRef show{&Traits.find(names::kTraitShowable)->second, {}};
    return traitImplOwner(ty, show) != nullptr;
  }
  // Decided already, by another path to it.
  if (auto done = query.Decided.find(ty); done != query.Decided.end()) {
    if (done->second && why)
      *why = *done->second;
    return !done->second;
  }
  // An aggregate already being looked into (one that holds itself, an
  // error reported where it is declared) decides nothing here.
  if (!query.Open.insert(ty).second) {
    ++query.Assumed;
    return true;
  }
  const unsigned assumedBefore = query.Assumed;
  // Whether @p part, named @p what in @p ty and held in form @p q, meets the
  // trait; if not, the reason says so, then why the part does not: "field
  // 's' has type 'S', whose field 'f' has type '(int) -> int'".  A `mutex`
  // part meets neither: its contents are reached only in a `lock` block.
  std::string reason;
  auto partHasText = [&](ast::Type *part, const std::string &what,
                         ast::Qualifier q = {}) {
    if (q.Form == ast::QualForm::Mutex) {
      reason = what + " is a '" + qualifiedName(q.form(), part) + "'";
      return false;
    }
    std::string inner;
    if (partsMeet(part, &inner, query, trait))
      return true;
    reason = what + " has type '" + typeName(part) + "'" +
             (inner.empty() ? "" : ", whose " + inner);
    return false;
  };
  bool ok = true;
  if (auto *st = ast::dyn_cast<ast::StructType>(ty)) {
    for (size_t i = 0; ok && i < st->getNumFields(); ++i)
      ok = partHasText(st->getElementType(i),
                       "field '" + st->getFieldName(i) + "'",
                       st->findFieldQualifier(st->getFieldName(i)));
  } else if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    for (size_t i = 0; ok && i < tt->getArity(); ++i)
      ok = partHasText(tt->getElementType(i), "element " + std::to_string(i),
                       tt->getElemQual(i));
  } else if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty)) {
    ok = partHasText(ft->getElementType(), "element", ft->getElemQual());
  } else if (auto *rt = ast::dyn_cast<ast::FallibleType>(ty)) {
    ok = partHasText(rt->getSuccessType(), "success");
    for (ast::Type *e : rt->getErrorTypes())
      ok = ok && partHasText(e, "error");
  } else if (auto *set = ast::dyn_cast<ast::ErrorSetType>(ty)) {
    for (ast::Type *m : set->getMembers())
      ok = ok && partHasText(m, "member");
  } else {
    auto *et = ast::cast<ast::EnumType>(ty);
    for (size_t v = 0; ok && v < et->getNumVariants(); ++v)
      if (const ast::StructType *p = et->getPayload(v))
        for (size_t i = 0; ok && i < p->getNumFields(); ++i)
          ok = partHasText(p->getElementType(i),
                           "field '" + p->getFieldName(i) + "' of variant '" +
                               *et->getVariants()[v] + "'",
                           p->findFieldQualifier(p->getFieldName(i)));
  }
  query.Open.erase(ty);
  // A missing trait is the parts', whatever the guard answered; the trait
  // is kept only if the guard did not answer for any part.
  if (!ok) {
    if (why)
      *why = reason;
    query.Decided.emplace(ty, std::move(reason));
  } else if (query.Assumed == assumedBefore) {
    query.Decided.emplace(ty, std::nullopt);
  }
  return ok;
}

std::string Sema::noTextReason(ast::Type *ty) {
  std::string why;
  if (hasText(ty, &why))
    return "";
  // A future's value has a text once its `await` gives it.
  if (ast::isa<ast::TaskType>(ty))
    return "a future is awaited first ('await t;' makes 't' its value)";
  if (std::string no = optOutReason(ty, names::kTraitShowable); !no.empty())
    return no;
  if (why.empty())
    return "";
  return "its " + why + ", which does not implement it";
}

bool Sema::checkHashableEquatable(const ast::ImplDecl *im, ast::Type *ty) {
  const std::string why = notEquatableReason(ty);
  if (why.empty())
    return true;
  error(im->getLocation(), std::string(typeKindWord(ty)) + " '" + typeName(ty) +
                               "' cannot implement 'Hashable': " + why +
                               ", and a Hashable type is Equatable");
  return false;
}

bool Sema::checkPendingHashables() {
  bool ok = true;
  for (PendingClaim &p : std::exchange(PendingHashables, {})) {
    std::vector<InstantiationFrame> saved =
        std::exchange(InstantiationStack, std::move(p.Frames));
    {
      OriginSource inOrigin(*this, p.Origin);
      if (!checkHashableEquatable(p.Impl, p.Type))
        ok = false;
    }
    InstantiationStack = std::move(saved);
  }
  return ok;
}

void Sema::recordConformances(const ast::TranslationUnit *tu) {
  // The module's own types, each declared once (a dropped one's name is in
  // ErroneousNames).  A generic one's blocks join each instance.
  StringSet local;
  for (const auto *cd : tu->getClassDecls())
    local.insert(cd->getName());
  for (const auto *sd : tu->getStructDecls())
    local.insert(sd->getName());
  for (const auto *ed : tu->getEnumDecls())
    local.insert(ed->getName());
  for (const ast::ImplDecl *im : tu->getImplDecls()) {
    const std::string &name = im->getTypeName();
    if (!im->getTypeParams().empty() || !local.count(name) ||
        ErroneousNames.count(name))
      continue;
    const ast::Type *ty = Ctx.lookupClassType(name);
    if (!ty)
      ty = Ctx.lookupStructType(name);
    if (!ty)
      ty = Ctx.lookupEnumType(name);
    if (ty)
      recordAhead(im, ty);
  }
  ConformancesRecorded = true;
}

std::optional<Sema::TraitRef> Sema::saidTrait(const ast::ImplDecl *im,
                                              const ast::Type *ty) const {
  // A trait that takes no type arguments, written bare: one with them is
  // resolved where the block is checked, which may make an instance.
  const auto *ref =
      im->getTrait() ? ast::dyn_cast<ast::ClassType>(im->getTrait()) : nullptr;
  if (auto of = ImplCopyOf.find(im);
      !ref || im->isNegative() || RefusedImpls.count(im) ||
      (of != ImplCopyOf.end() && RefusedImpls.count(of->second)))
    return std::nullopt;
  auto trait = Traits.find(ref->getName());
  if (trait == Traits.end() || !trait->second.Decl->getTypeParams().empty())
    return std::nullopt;
  const bool builtin = trait->second.IsBuiltin;
  // The built-in traits a type has by what it is: what it holds, and its
  // kind; a value's `Cloneable` is its fields' (hasBuiltinTraitImpl looks
  // ahead for its block).
  const std::string &which = trait->second.Decl->getName();
  if (builtin &&
      (which == names::kTraitCopyable || which == names::kTraitSendable ||
       which == names::kTraitDeinitializable ||
       which == names::kTraitValueType ||
       (which == names::kTraitCloneable && !ast::isa<ast::ClassType>(ty))))
    return std::nullopt;
  return TraitRef{&trait->second, {}};
}

void Sema::recordAhead(const ast::ImplDecl *im, const ast::Type *ty) {
  // What a type opts out of, too (checkOptOut records it again).
  if (im->isNegative()) {
    if (im->getTrait() && namesBuiltinTrait(im->getTrait()) &&
        names::isOptOutTrait(traitAnnotationName(im->getTrait())))
      recordOptOut(ty, traitAnnotationName(im->getTrait()));
    return;
  }
  std::optional<TraitRef> tr = saidTrait(im, ty);
  if (!tr)
    return;
  // The first block of each trait, which is checked first.
  std::vector<TraitRef> &impls = TraitImpls[ty];
  if (std::none_of(impls.begin(), impls.end(),
                   [&](const TraitRef &t) { return sameTraitRef(t, *tr); })) {
    impls.push_back(*tr);
    EarlyConformances.try_emplace(im, ty, *tr);
  }
}

bool Sema::checkTraitImpl(ast::ImplDecl *im, ast::Type *ty) {
  // A block recorded ahead (recordConformances) is checked as any other:
  // what it implements is recorded again below, once it is.
  if (auto early = EarlyConformances.find(im);
      early != EarlyConformances.end()) {
    std::vector<TraitRef> &impls = TraitImpls[early->second.first];
    if (auto it = std::find_if(impls.begin(), impls.end(),
                               [&](const TraitRef &t) {
                                 return sameTraitRef(t, early->second.second);
                               });
        it != impls.end())
      impls.erase(it);
    EarlyConformances.erase(early);
  }
  // One reported already.
  if (auto of = ImplCopyOf.find(im);
      RefusedImpls.count(im) ||
      (of != ImplCopyOf.end() && RefusedImpls.count(of->second))) {
    ++SuppressedFollowOns;
    return false;
  }
  // A copy of a block of the module's own template asks for what its
  // trait names as the block (checkBlockTraits): a check that waits is
  // the block's, reported once.
  const auto of = ImplCopyOf.find(im);
  const ast::Decl *const savedOf = std::exchange(
      CheckingBoundsOf,
      of != ImplCopyOf.end() && !CurrentOrigin ? of->second : CheckingBoundsOf);
  auto tr = resolveTraitRef(im->getTrait(), {}, im->getLocation(), im);
  CheckingBoundsOf = savedOf;
  if (!tr)
    return false;
  const std::string trait = traitRefName(*tr);
  const std::string kind = typeKindWord(ty);
  const std::string name = typeName(ty);
  // An `is` entry's block may claim a trait no block implements, which is
  // checked and adds nothing (SemaTraitLists.cpp).
  const bool listed = im->isListEntry();
  if (listed && !im->isNegative()) {
    if (std::optional<bool> claim = checkListClaim(im, ty, *tr))
      return *claim;
  } else if (!checkImplForm(im, trait, tr->Trait->IsBuiltin,
                            kind + " '" + name + "'")) {
    return false;
  }
  // `impl !Copyable for T;`: a type opts out of a trait its structure
  // would give it (a native handle that must not be copied, or that is
  // tied to the thread that made it).
  if (im->isNegative())
    return checkOptOut(im, ty, tr->Trait->Decl->getName());
  // A subclass is what its superclass is: one that opted out of
  // `Cloneable` has no clone for its subclasses to derive from.
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty);
      ct && tr->Trait->IsBuiltin &&
      tr->Trait->Decl->getName() == names::kTraitCloneable)
    if (const ast::Type *by = optOutOf(ct, names::kTraitCloneable)) {
      error(im->getLocation(),
            "class '" + name + "' cannot implement 'Cloneable': its " +
                "superclass '" + typeName(const_cast<ast::Type *>(by)) +
                "' opts out of it");
      return false;
    }
  // A class is an object, shared by reference: never a ValueType.  (A
  // struct is one already: reported below as implemented.)
  if (ast::isa<ast::ClassType>(ty) && tr->Trait->IsBuiltin &&
      tr->Trait->Decl->getName() == names::kTraitValueType) {
    error(im->getLocation(),
          "class '" + name + "' cannot implement 'ValueType': a " +
              "class is shared by reference, not held in place");
    return false;
  }
  // A subclass's `impl Cloneable for` block gives it a `clone` of its own,
  // the one that makes an object of its class (#369).
  const bool cloneable = tr->Trait->IsBuiltin &&
                         tr->Trait->Decl->getName() == names::kTraitCloneable;
  const bool ownClone = ast::isa<ast::ClassType>(ty) && cloneable;
  // A struct or an enum writes its `clone` when a part has none; one whose
  // every field (each variant's) is Cloneable has the built-in one already.
  auto partMissing = [&](const ast::StructType *st) {
    for (size_t i = 0; i < st->getNumFields(); ++i)
      if (!isCloneablePart(st->getElementType(i),
                           st->findFieldQualifier(st->getFieldName(i))))
        return true;
    return false;
  };
  bool valueClone = false;
  const auto *st = ast::dyn_cast<ast::StructType>(ty);
  const auto *et = ast::dyn_cast<ast::EnumType>(ty);
  if (cloneable && (st || et)) {
    // (A struct with a `__deinit__` has no built-in clone: #378.)
    valueClone = st && (st->getDeinitMethod() || partMissing(st));
    for (size_t v = 0; et && v < et->getNumVariants(); ++v)
      if (const ast::StructType *payload = et->getPayload(v))
        valueClone = valueClone || partMissing(payload);
    if (!valueClone) {
      error(im->getLocation(),
            kind + " '" + name + "' already implements 'Cloneable': each of " +
                (st ? "its fields" : "its variants' fields") +
                " is Cloneable, so its 'clone' is built in");
      return false;
    }
  }
  // `equals` and `toString` are a type's own when it writes them: a class's
  // through its vtable (a block's overrides its superclass's, as the class
  // body's does: populateImplMethods), a struct's or an enum's in place of
  // the one its parts give it.
  const char *slot = !tr->Trait->IsBuiltin ? nullptr
                     : tr->Trait->Decl->getName() == names::kTraitEquatable
                         ? names::kMethodEquals
                     : tr->Trait->Decl->getName() == names::kTraitShowable
                         ? names::kMethodToString
                         : nullptr;
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty);
      ct && slot && declaringClass(ct, slot) == ct)
    return true; // a class has the trait through Obj
  const ast::Type *owner = traitImplOwner(ty, *tr);
  // (A value that writes its own has the trait by its block, once.)
  if (slot && !ast::isa<ast::ClassType>(ty) && methodOf(ty, slot))
    owner = ownTraitImpl(ty, tr->Trait->Decl->getName()) ? ty : nullptr;
  const bool already = owner && !valueClone && !(ownClone && owner != ty);
  // A trait an `is` entry declares, which a block declares too: once.
  const bool declaredTwice = already && owner == ty && listedAlready(ty, *tr);
  if (already && !declaredTwice) {
    error(im->getLocation(),
          kind + " '" + name + "' already implements '" + trait + "'" +
              (owner == ty
                   ? ""
                   : " (through '" + typeName(const_cast<ast::Type *>(owner)) +
                         "')"));
    return false;
  }
  // Recorded even if a requirement is not met, which is reported here, so
  // the bounds it satisfies are not reported again.
  if (!declaredTwice)
    TraitImpls[ty].push_back(*tr);
  BlockTraits.insert_or_assign(im, std::pair(ty, *tr));
  if (listed)
    ListedConformances.push_back({ty, *tr, writtenTrait(im)});
  if (tr->Trait->Erroneous || BadBounds.count(tr->Trait->Decl)) {
    ++SuppressedFollowOns; // its requirements were reported with it
    return false;
  }
  // A Hashable type is Equatable: two equal values hash alike.  Its own
  // `equals` may be in a block after this one.
  if (tr->Trait->IsBuiltin &&
      tr->Trait->Decl->getName() == names::kTraitHashable) {
    if (!ConformancesKnown)
      PendingHashables.push_back({im, ty, InstantiationStack, CurrentOrigin});
    else if (!checkHashableEquatable(im, ty))
      return false;
  }
  // What a requirement is waits for the blocks: compared with it once the
  // checks that wait are made (checkWaitingBlocks).
  if (!RequirementsDecided) {
    WaitingBlocks.push_back(
        {im, ty, InstantiationStack, CurrentOrigin, CurrentInstantiationDepth});
    return true;
  }
  return checkBlockMeets(im, ty, *tr);
}

bool Sema::checkWaitingBlocks() {
  RequirementsDecided = true;
  bool ok = true;
  // An instance dropped by a block that failed: its others are follow-ons.
  const auto dropped = [&](const ast::Type *t) {
    const auto *ct = ast::dyn_cast<ast::ClassType>(t);
    const auto *st = ast::dyn_cast<ast::StructType>(t);
    const auto *et = ast::dyn_cast<ast::EnumType>(t);
    return DroppedInstances.count(ct   ? ct->getName()
                                  : st ? st->getName()
                                  : et ? et->getName()
                                       : std::string()) != 0;
  };
  for (PendingTraitImpl &p : std::exchange(WaitingBlocks, {})) {
    const TraitRef &tr = BlockTraits.at(p.Impl).second;
    // A trait whose own checks failed: its requirements were reported
    // with it, once.
    if (BadBounds.count(tr.Trait->Decl) || dropped(p.Type)) {
      ++SuppressedFollowOns;
      ok = false;
      continue;
    }
    std::vector<InstantiationFrame> saved =
        std::exchange(InstantiationStack, std::move(p.Frames));
    const size_t savedDepth = std::exchange(CurrentInstantiationDepth, p.Depth);
    {
      OriginSource inOrigin(*this, p.Origin);
      if (!checkBlockMeets(p.Impl, p.Type, tr)) {
        ok = false;
        dropInstance(p.Type);
      }
    }
    CurrentInstantiationDepth = savedDepth;
    InstantiationStack = std::move(saved);
  }
  return ok;
}

const std::optional<Sema::RequiredSig> *
Sema::requiredSigOf(const ast::Type *ty, const ast::FuncDecl *req,
                    const std::vector<ast::Type *> &args) const {
  while (ty) {
    if (auto it = RequiredSigs.find({ty, req, args}); it != RequiredSigs.end())
      return &it->second;
    const auto *c = ast::dyn_cast<ast::ClassType>(ty);
    ty = c ? c->getSuperClass() : nullptr;
  }
  return nullptr;
}

bool Sema::checkBlockMeets(ast::ImplDecl *im, ast::Type *ty,
                           const TraitRef &tr) {
  const std::string trait = traitRefName(tr);
  const std::string kind = typeKindWord(ty);
  const std::string name = typeName(ty);
  const bool listed = im->isListEntry();
  Subst subst{{std::string(names::kSelfType), ty}};
  const auto &params = tr.Trait->Decl->getTypeParams();
  for (size_t i = 0; i < params.size(); ++i)
    subst[*params[i]] = tr.Args[i];
  bool ok = true;
  StringSet required;
  for (auto *req : tr.Trait->Decl->getMethods()) {
    required.insert(req->getName());
    // What the requirement is for this `Self` and these arguments, which
    // checkTraitDecls left to each block: an error here is the block's.
    RequiredSig sig;
    const bool resolved = resolveRequirement(req, subst, trait, sig,
                                             im->getLocation(), tr.Trait->Decl);
    RequiredSigs[{ty, req, tr.Args}] =
        resolved ? std::optional(sig) : std::nullopt;
    if (!resolved) {
      ok = false;
      continue;
    }
    const std::string want = spellSignature(
        req->isAsync(), req->isShared(), req->isView(), req->getName(),
        sig.Params, sig.ParamQuals, sig.Modes, sig.Ret, sig.RetQual);
    ast::MethodDecl *m = methodOf(ty, req->getName());
    // The nearest declaration, the type's or a superclass's, whose
    // signature was refused: the error is that one (#556), and an inherited
    // method it overrides does not stand in for it.
    bool refused = false;
    for (const ast::Type *t = ty; !refused && t;) {
      refused = RefusedMethods.count({t, req->getName()}) != 0;
      // Up while this class has no method of its own by the name.
      const auto *c = ast::dyn_cast<ast::ClassType>(t);
      const ast::ClassType *up = c ? c->getSuperClass() : nullptr;
      t = up && c->findMethod(req->getName()) == up->findMethod(req->getName())
              ? up
              : nullptr;
    }
    if (refused) {
      ++SuppressedFollowOns;
      ok = false;
      continue;
    }
    // No requirement is generic, so a generic method (#353) meets none.
    if (FoundMethodTemplate generic;
        !m && findMethodTemplate(ast::dyn_cast<ast::ClassType>(ty),
                                 asValueType(ty), req->getName(), generic)) {
      std::string msg = "method '";
      msg += req->getName();
      msg += "' of '";
      msg += name;
      msg += "' is generic and cannot meet the requirement '";
      msg += req->getName();
      msg += "' of trait '";
      msg += trait;
      msg += "'";
      error(im->getLocation(), msg);
      ok = false;
      continue;
    }
    if (!m && listed) {
      error(im->getLocation(), missingListMethod(im, ty, tr, req));
      ok = false;
      continue;
    }
    if (!m) {
      std::string msg = kind;
      msg += " '";
      msg += name;
      msg += "' does not implement '";
      msg += want;
      msg += "' of trait '";
      msg += trait;
      msg += "'";
      error(im->getLocation(), msg);
      ok = false;
      continue;
    }
    auto meets = [this, m, req, sig, want, kind, name, trait,
                  at = m->getLocation().isValid() ? m->getLocation()
                                                  : im->getLocation()] {
      if (sameSignature(m, req, sig))
        return true;
      std::string msg = "'";
      msg += spellSignature(m->isAsync(), m->isShared(), m->isView(),
                            m->getName(), m->getParamTypes(),
                            m->getParamQuals(), m->getParamModes(),
                            m->getReturnType(), m->getResultQual());
      msg += "' of " + kind + " '";
      msg += name;
      msg += "' does not match '";
      msg += want;
      msg += "' of trait '";
      msg += trait;
      msg += "'";
      // Only the sets differ: a larger one (docs/language/20-errors.md,
      // rule 4).
      if (auto *rf = ast::dyn_cast<ast::FallibleType>(sig.Ret))
        if (auto *mf = ast::dyn_cast<ast::FallibleType>(m->getReturnType());
            mf && mf->getSuccessType() == rf->getSuccessType())
          if (std::vector<ast::Type *> added =
                  unfitMembers(mf->getErrorTypes(), rf->getErrorTypes());
              !added.empty())
            msg += ": an implementation may leave errors out of the trait's "
                   "set, not add any (" +
                   quotedList(added) + ")";
      error(at, msg);
      return false;
    };
    // A result still to be inferred is compared once it is (#480).
    if (resultPending(m))
      PendingInferredChecks.push_back(
          {{m}, std::move(meets), CurrentOrigin, InstantiationStack});
    else if (!meets())
      ok = false;
  }
  for (auto *fn : im->getMethods())
    if (!required.count(fn->getName())) {
      error(fn->getLocation(),
            "'" + fn->getName() + "' is not a method of trait '" + trait + "'");
      ok = false;
    }
  return ok;
}

std::string Sema::spellSignature(bool async, bool shared, bool view,
                                 const std::string &name,
                                 const std::vector<ast::Type *> &params,
                                 const std::vector<ast::Qualifier> &quals,
                                 const ast::ParamModes &modes, ast::Type *ret,
                                 ast::Qualifier retQual) {
  std::string s = async ? "async " : "";
  s += shared ? "shared " : "";
  s += view ? "view fn " : "fn ";
  // An `async fn` is written with its task's result, which holds its form.
  if (const auto *task = ast::dyn_cast<ast::TaskType>(ret); async && task) {
    ret = task->getInnerType();
    retQual = {};
  }
  s += name + "(";
  for (size_t i = 0; i < params.size(); ++i) {
    if (i)
      s += ", ";
    if (modes.mode(i) != ast::ParamMode::Value)
      s += std::string(ast::paramModeName(modes.mode(i))) + " ";
    s += qualifiedName(i < quals.size() ? quals[i] : ast::Qualifier{},
                       params[i]);
  }
  s += ") -> ";
  if (modes.Result != ast::ParamMode::Value)
    s += std::string(ast::paramModeName(modes.Result)) + " ";
  return s + qualifiedName(retQual, ret);
}

bool Sema::formMeets(ast::Qualifier want, ast::Qualifier have,
                     ast::ParamMode mode, bool param) {
  // A value's form is the one it is held in; a borrow's is a type
  // argument's (a written one is refused), what is lent.
  if (want.form() == have.form())
    return true;
  return param && mode == ast::ParamMode::View &&
         have.form() == ast::Qualifier{} && want.Form != ast::QualForm::Mutex;
}

bool Sema::sameSignature(const ast::MethodDecl *m, const ast::FuncDecl *req,
                         const RequiredSig &sig) {
  // An implementation's result may leave errors out of the requirement's
  // set (docs/language/20-errors.md, rule 4): its success is the same, its
  // set fits (none at all, too).
  auto resultMeets = [&](ast::Type *have, ast::Type *want) {
    if (typesEqual(have, want))
      return true;
    auto *wf = ast::dyn_cast<ast::FallibleType>(want);
    if (!wf)
      return false;
    if (have == wf->getSuccessType())
      return true;
    auto *hf = ast::dyn_cast<ast::FallibleType>(have);
    return hf && hf->getSuccessType() == wf->getSuccessType() &&
           unfitMembers(hf->getErrorTypes(), wf->getErrorTypes()).empty();
  };
  // (An `async fn`'s result form is its task's, which the types compare.)
  bool same =
      m->isView() == req->isView() && m->isShared() == req->isShared() &&
      resultMeets(m->getReturnType(), sig.Ret) &&
      (req->isAsync() ||
       formMeets(sig.RetQual, m->getResultQual(), sig.Modes.Result, false)) &&
      m->getParamTypes().size() == sig.Params.size() &&
      m->getParamModes().Result == sig.Modes.Result;
  for (size_t i = 0; same && i < sig.Params.size(); ++i)
    same = typesEqual(m->getParamTypes()[i], sig.Params[i]) &&
           m->getParamModes().mode(i) == sig.Modes.mode(i) &&
           formMeets(i < sig.ParamQuals.size() ? sig.ParamQuals[i]
                                               : ast::Qualifier{},
                     m->getParamQual(i), sig.Modes.mode(i), true);
  return same;
}

std::string
Sema::unmetRequirement(ast::Type *ty, const TraitRef &tr,
                       std::vector<const ast::MethodDecl *> *waits) {
  Subst subst{{std::string(names::kSelfType), ty}};
  const auto &params = tr.Trait->Decl->getTypeParams();
  for (size_t i = 0; i < params.size() && i < tr.Args.size(); ++i)
    subst[*params[i]] = tr.Args[i];
  const std::string trait = traitRefName(tr);
  for (auto *req : tr.Trait->Decl->getMethods()) {
    RequiredSig sig;
    if (!resolveRequirement(req, subst, trait, sig))
      return "a requirement of '" + trait + "' does not resolve";
    const std::string want = spellSignature(
        req->isAsync(), req->isShared(), req->isView(), req->getName(),
        sig.Params, sig.ParamQuals, sig.Modes, sig.Ret, sig.RetQual);
    const ast::MethodDecl *m = methodOf(ty, req->getName());
    if (FoundMethodTemplate generic;
        !m && findMethodTemplate(ast::dyn_cast<ast::ClassType>(ty),
                                 asValueType(ty), req->getName(), generic))
      return "its method '" + req->getName() +
             "' is generic, and a generic method meets no requirement";
    if (!m)
      return "it has no method '" + want + "'";
    // (One whose result is still to be inferred is compared once it is.)
    if (waits && resultPending(m)) {
      waits->push_back(m);
      continue;
    }
    if (!sameSignature(m, req, sig))
      return "its '" +
             spellSignature(m->isAsync(), m->isShared(), m->isView(),
                            m->getName(), m->getParamTypes(),
                            m->getParamQuals(), m->getParamModes(),
                            m->getReturnType(), m->getResultQual()) +
             "' does not match '" + want + "'";
  }
  return "";
}

bool Sema::checkBoundDecls(ast::TranslationUnit *tu) {
  bool ok = true;
  // (A generic member's are its block's too, whose parameters it names.)
  auto check = [&](const ast::Decl *tmpl,
                   const std::vector<const std::string *> &params,
                   const ast::TypeParamBounds &bounds,
                   const ast::ImplDecl *block = nullptr) {
    // What a bound names is the template's to get right; what it is for
    // the arguments a use gives is that use's (checkBounds).
    StringSet names;
    for (const std::string *p : params)
      names.insert(*p);
    // An instance a bound makes waits for the `impl` blocks, and is the
    // template's when its bounds are not met (checkPendingBounds).
    const ast::Decl *const savedOf = std::exchange(CheckingBoundsOf, tmpl);
    // The bounds reported at the template for want of a place of their own.
    std::vector<std::string> unplaced;
    for (const auto &traits : bounds)
      for (ast::Type *b : traits) {
        // Each where it is written.  A built-in type's name (`A is int`) has
        // no place in the source: it is reported at its template, once,
        // where two bounds read the same.
        const bool placed = b->getLocation().isValid();
        const std::string name = placed ? "" : typeName(b);
        if (!placed &&
            std::find(unplaced.begin(), unplaced.end(), name) != unplaced.end())
          continue;
        if (!checkBoundTrait(
                b, names, placed ? b->getLocation() : tmpl->getLocation(),
                block, block ? ast::cast<ast::FuncDecl>(tmpl) : nullptr,
                tmpl)) {
          BadBounds.insert(tmpl);
          ok = false;
          if (!placed)
            unplaced.push_back(name);
        }
      }
    CheckingBoundsOf = savedOf;
  };
  for (auto *cd : tu->getGenericClassDecls())
    check(cd, cd->getTypeParams(), cd->getTypeParamBounds());
  for (auto *sd : tu->getGenericStructDecls())
    check(sd, sd->getTypeParams(), sd->getTypeParamBounds());
  for (auto *ed : tu->getGenericEnumDecls())
    check(ed, ed->getTypeParams(), ed->getTypeParamBounds());
  for (auto *fn : tu->getGenericFuncDecls())
    check(fn, fn->getTypeParams(), fn->getTypeParamBounds());
  // A generic method's and a generic `static fn`'s (#353), which may name
  // their block's parameters too (`U is Keyed<T>`).
  for (auto *im : tu->getImplDecls())
    for (auto *fn : im->getMethods()) {
      if (fn->getTypeParams().empty())
        continue;
      std::vector<const std::string *> params = im->getTypeParams();
      params.insert(params.end(), fn->getTypeParams().begin(),
                    fn->getTypeParams().end());
      check(fn, params, fn->getTypeParamBounds(), im);
    }
  return ok;
}

bool Sema::checkOptOut(const ast::ImplDecl *im, ast::Type *ty,
                       const std::string &trait) {
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty)) {
    // `equals` and `toString` are every object's, through `Obj`.
    if (trait == names::kTraitEquatable || trait == names::kTraitShowable) {
      error(im->getLocation(), "class '" + ct->getName() +
                                   "' cannot opt out of '" + trait +
                                   "': every class implements it through "
                                   "'Obj'");
      return false;
    }
    // An object of the class may be held as one of its superclass, which
    // clones it.
    if (trait == names::kTraitCloneable && ct->getSuperClass() &&
        hasBuiltinTraitImpl(ct->getSuperClass(), names::kTraitCloneable)) {
      const ast::ClassType *by = ct->getSuperClass();
      while (by->getSuperClass() &&
             hasBuiltinTraitImpl(by->getSuperClass(), names::kTraitCloneable))
        by = by->getSuperClass();
      error(im->getLocation(),
            "class '" + ct->getName() +
                "' cannot opt out of 'Cloneable': its superclass '" +
                by->getName() + "' is Cloneable, and a '" + by->getName() +
                "' may be a '" + ct->getName() + "'");
      return false;
    }
  }
  recordOptOut(ty, trait);
  return true;
}

void Sema::recordOptOut(const ast::Type *ty, const std::string &trait) {
  OptOuts[ty].insert(trait);
  if (trait != names::kTraitCopyable && trait != names::kTraitCloneable)
    return;
  if (auto *st = ast::dyn_cast<ast::StructType>(const_cast<ast::Type *>(ty)))
    st->setNotCopyable();
  else if (auto *et = ast::dyn_cast<ast::EnumType>(const_cast<ast::Type *>(ty)))
    et->setNotCopyable();
}

const ast::Type *Sema::optOutOf(const ast::Type *ty,
                                std::string_view trait) const {
  auto says = [&](const ast::Type *t) {
    auto it = OptOuts.find(t);
    if (it == OptOuts.end())
      return false;
    // Every Copyable type is Cloneable, its clone the copy.
    return it->second.count(std::string(trait)) ||
           (trait == names::kTraitCopyable &&
            it->second.count(names::kTraitCloneable));
  };
  if (!ty)
    return nullptr;
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(ty)) {
    for (const ast::ClassType *c = ct; c; c = c->getSuperClass())
      if (says(c))
        return c;
    return nullptr;
  }
  return says(ty) ? ty : nullptr;
}

std::string Sema::optOutReason(const ast::Type *ty,
                               std::string_view trait) const {
  const ast::Type *by = optOutOf(ty, trait);
  if (!by)
    return "";
  const std::string name = typeName(const_cast<ast::Type *>(by));
  if (OptOuts.at(by).count(std::string(trait)))
    return "'" + name + "' opts out of '" + std::string(trait) + "'";
  return "'" + name +
         "' opts out of 'Cloneable', and every Copyable type is Cloneable";
}

std::string Sema::implFormError(const ast::ImplDecl *im,
                                const std::string &trait, bool builtin,
                                const std::string &what,
                                ast::SourceLocation &at) {
  at = im->getLocation();
  // `impl !Copyable for T;`, or a `!Copyable` entry of its `is` list: the
  // type opts out of a trait its structure would give it.
  if (im->isNegative()) {
    if (!builtin || !names::isOptOutTrait(trait)) {
      const char *why =
          builtin && trait == names::kTraitValueType
              ? "it says where a value is held, which follows from its kind"
          : builtin && trait == names::kTraitDeinitializable
              ? "a type is Deinitializable by the '__deinit__' it declares, "
                "and every class is"
              : "a type implements it only by saying so, so there is nothing "
                "to opt out of";
      return what + " cannot opt out of '" + trait + "': " + why;
    }
    if (!im->getMethods().empty()) {
      at = im->getMethods().front()->getLocation();
      return "'impl !" + trait + " for' takes no methods";
    }
    return "";
  }
  // Copyable follows from what a type holds (the concurrency prototype).
  if (builtin && trait == names::kTraitCopyable)
    return "'Copyable' is built in: a type is Copyable by what it holds, and "
           "cannot be implemented";
  // Deinitializable follows from what a type is (#378): `__deinit__` is
  // declared in the class, and no block gives the trait.
  if (builtin && trait == names::kTraitDeinitializable)
    return "'Deinitializable' is built in: every class is Deinitializable, "
           "by the '__deinit__' it declares or by none, and a struct that "
           "declares one; it cannot be implemented";
  // So does Sendable (#378).  A class whose `shared` and `weak` links stay
  // inside it could say that it crosses, once the compiler can check that
  // they do (#377).
  if (builtin && trait == names::kTraitSendable)
    return "'Sendable' is built in: a type is Sendable by what it holds, and "
           "cannot be implemented (a class whose 'shared' links stay inside "
           "it cannot say so yet)";
  return "";
}

bool Sema::checkImplForm(const ast::ImplDecl *im, const std::string &trait,
                         bool builtin, const std::string &what) {
  ast::SourceLocation at;
  const std::string why = implFormError(im, trait, builtin, what, at);
  if (why.empty())
    return true;
  error(at, why);
  return false;
}

std::string Sema::conditionalDeinitError(const ast::ImplDecl *im,
                                         const ast::FuncDecl *&at) {
  const auto &bounds = im->getTypeParamBounds();
  if (std::all_of(bounds.begin(), bounds.end(),
                  [](const auto &bs) { return bs.empty(); }))
    return "";
  for (const ast::FuncDecl *fn : im->getMethods())
    if (fn->getName() == names::kMethodDeinit && !fn->isStatic()) {
      std::string plain = im->getTypeName();
      for (size_t i = 0; i < im->getTypeParams().size(); ++i)
        (plain += i ? ", " : "<") += *im->getTypeParams()[i];
      plain += ">";
      at = fn;
      std::string msg = "'";
      msg += names::kMethodDeinit;
      msg += "' cannot be in a conditional 'impl' block: every '";
      msg += plain;
      msg += "' is destroyed the same way; declare it in 'impl ";
      msg += plain;
      msg += "'";
      return msg;
    }
  return "";
}

bool Sema::checkImplBounds(const ast::ImplDecl *im) {
  // What a bound names is the same for every instance: a trait, with as many
  // type arguments as it takes, each made of the block's parameters and the
  // module's types (resolved for each instance, implBoundsHold).
  bool ok = true;
  StringSet params;
  for (const std::string *p : im->getTypeParams())
    params.insert(*p);
  // The bounds reported at the block for want of a place of their own.
  std::vector<std::string> unplaced;
  for (const auto &bs : im->getTypeParamBounds())
    for (ast::Type *b : bs) {
      const bool placed = b->getLocation().isValid();
      const ast::SourceLocation loc =
          placed ? b->getLocation() : im->getLocation();
      // A built-in type's name has no place in the source, so it is
      // reported at its block: once, where two bounds read the same.
      if (!placed) {
        std::string name = traitAnnotationName(b);
        if (name.empty())
          name = typeName(b);
        if (std::find(unplaced.begin(), unplaced.end(), name) !=
            unplaced.end()) {
          ok = false;
          continue;
        }
        unplaced.push_back(name);
      }
      const TraitInfo *trait = lookUpTrait(b, loc, im);
      if (!trait) {
        ok = false;
        continue;
      }
      const auto *gt = ast::dyn_cast<ast::GenericType>(b);
      for (size_t i = 0; gt && i < gt->getNumArgs(); ++i) {
        // The context holds views of its pieces, so the number is a
        // string that lives as long as it does.
        const std::string n = std::to_string(i + 1);
        TypeContext what(
            {"type argument ", n, " of trait '", gt->getName(), "'"});
        if (!namesTypes(gt->getArgs()[i], params, loc, what))
          ok = false;
      }
    }
  return ok;
}

bool Sema::implBoundsHold(const ast::ImplDecl *im,
                          const std::vector<ast::Type *> &args) {
  const auto &params = im->getTypeParams();
  const auto &bounds = im->getTypeParamBounds();
  Subst subst;
  for (size_t i = 0; i < params.size() && i < args.size(); ++i)
    subst[*params[i]] = args[i];
  // A bound that names no trait was reported with its block
  // (checkImplBounds), which joins no instance: muted here.
  const bool muted = Diags.isMuted();
  const DiagEngine::Mark mark = muted ? DiagEngine::Mark{} : Diags.mute();
  bool holds = true;
  for (size_t i = 0; holds && i < bounds.size() && i < args.size(); ++i)
    for (ast::Type *b : bounds[i]) {
      auto tr = resolveTraitRef(b, subst, im->getLocation(), im);
      if (!tr ||
          (!traitImplOwner(args[i], *tr) && !archetypeMeets(args[i], *tr))) {
        holds = false;
        break;
      }
    }
  if (!muted)
    Diags.unmute(mark);
  return holds;
}

std::string Sema::unmetBlockOf(const std::string &instName,
                               const std::string &member, bool statics) {
  auto site = InstantiationSites.find(instName);
  if (site == InstantiationSites.end() || !site->second.Template)
    return "";
  static const std::vector<ast::ImplDecl *> none;
  auto blocks = TemplateImpls.find(site->second.Template);
  auto refused = RejectedBlocks.find(site->second.Template);
  std::string base;
  std::vector<ast::Type *> args;
  if ((blocks == TemplateImpls.end() && refused == RejectedBlocks.end()) ||
      !parseInstantiationName(instName, base, args))
    return "";
  // The methods a block writes, and the `clone` an `impl Cloneable for`
  // block derives when it writes none.  (A trait's other requirements are
  // the block's to write: one it does not write is not in it.)
  const auto has = [&](const ast::ImplDecl *im) {
    const auto &methods = im->getMethods();
    const bool cloneable =
        im->getTrait() && !im->isNegative() &&
        namesBuiltinTrait(im->getTrait()) &&
        traitAnnotationName(im->getTrait()) == names::kTraitCloneable;
    return std::any_of(methods.begin(), methods.end(),
                       [&](const ast::FuncDecl *f) {
                         return f->getName() == member &&
                                f->isStatic() == statics;
                       }) ||
           (cloneable && !statics && member == names::kMethodClone);
  };
  // A bound that does not resolve was reported with its block: looking it
  // up again here reports nothing (and nothing twice).
  const bool muted = Diags.isMuted();
  const DiagEngine::Mark mark = muted ? DiagEngine::Mark{} : Diags.mute();
  // One reason per block that has the member; none, where a block that has
  // it is the instance's (the member is missing for another reason) or
  // cannot be judged.
  std::string reasons;
  const std::string first = ": '" + member + "' is in 'impl ";
  bool known = true;
  for (const ast::ImplDecl *im :
       blocks == TemplateImpls.end() ? none : blocks->second) {
    if (!known)
      break;
    const auto &params = im->getTypeParams();
    const auto &bounds = im->getTypeParamBounds();
    Subst subst;
    for (size_t i = 0; i < params.size() && i < args.size(); ++i)
      subst[*params[i]] = args[i];
    // (The block's trait is not resolved: its type arguments, under the
    // instance's, may name instances nobody asked for.)
    if (!has(im))
      continue;
    // A block of a trait this module does not know is an error of its own.
    if (im->getTrait() && !foreignOrigin(site->second.Template) &&
        !Traits.count(traitAnnotationName(im->getTrait()))) {
      known = false;
      break;
    }
    // The first bound an argument does not meet, as implBoundsHold tests
    // them, and the block as it is written.
    std::string unmet, header;
    for (size_t i = 0; i < params.size(); ++i) {
      header.append(i ? ", " : "").append(*params[i]);
      if (i >= bounds.size() || i >= args.size())
        continue;
      for (size_t j = 0; j < bounds[i].size(); ++j) {
        ast::Type *b = bounds[i][j];
        header.append(j ? " & " : " is ").append(typeName(b));
        auto tr = resolveTraitRef(b, subst, im->getLocation(), im);
        if (!tr)
          known = false; // an error of the block
        else if (unmet.empty() && !traitImplOwner(args[i], *tr) &&
                 !archetypeMeets(args[i], *tr))
          unmet =
              "'" + typeName(args[i]) + "' is not '" + traitRefName(*tr) + "'";
      }
    }
    if (unmet.empty())
      known = false;
    reasons.append(reasons.empty() ? first : "; and in 'impl ");
    if (im->getTrait())
      reasons.append(typeName(im->getTrait())).append(" for ");
    reasons.append(detail::templateDeclName(site->second.Template))
        .append("<")
        .append(header)
        .append(">', and ")
        .append(unmet);
  }
  // A block refused where it is written has an error of its own.
  if (known && refused != RejectedBlocks.end())
    for (const ast::ImplDecl *im : refused->second)
      if (has(im))
        reasons
            .append(reasons.empty() ? ": '" + member + "' is in '"
                                    : "; and in '")
            .append(writtenBlock(im))
            .append("', which has an error");
  if (!muted)
    Diags.unmute(mark);
  return known ? reasons : "";
}

std::string Sema::writtenBlock(const ast::ImplDecl *im) const {
  auto *trait = const_cast<ast::Type *>(im->getTrait());
  const std::string negated = im->isNegative() ? "!" : "";
  if (im->isListEntry())
    return "is " + negated + typeName(trait);
  std::string text = "impl ";
  if (trait)
    text += negated + typeName(trait) + " for ";
  text += im->getTypeName();
  const auto &params = im->getTypeParams();
  const auto &bounds = im->getTypeParamBounds();
  for (size_t i = 0; i < params.size(); ++i) {
    (text += i ? ", " : "<") += *params[i];
    if (i < bounds.size())
      for (size_t j = 0; j < bounds[i].size(); ++j)
        (text += j ? " & " : " is ") += typeName(bounds[i][j]);
  }
  return params.empty() ? text : text + ">";
}

std::string Sema::refusedBlockReason(const ast::Type *ty,
                                     const std::string &trait) {
  if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(ty))
    ty = qt->getInnerType();
  const auto *ct = ast::dyn_cast<ast::ClassType>(ty);
  const auto *st = ast::dyn_cast<ast::StructType>(ty);
  const auto *et = ast::dyn_cast<ast::EnumType>(ty);
  if (!ct && !st && !et)
    return "";
  auto site = InstantiationSites.find(ct   ? ct->getName()
                                      : st ? st->getName()
                                           : et->getName());
  if (site == InstantiationSites.end() || !site->second.Template)
    return "";
  const auto gives = [&](const ast::ImplDecl *im) {
    return im->getTrait() && !im->isNegative() &&
           traitAnnotationName(im->getTrait()) == trait;
  };
  if (auto r = RejectedBlocks.find(site->second.Template);
      r != RejectedBlocks.end())
    for (const ast::ImplDecl *im : r->second)
      if (gives(im))
        return "'" + writtenBlock(im) + "' has an error";
  if (auto t = TemplateImpls.find(site->second.Template);
      t != TemplateImpls.end())
    for (const ast::ImplDecl *im : t->second)
      if (RefusedImpls.count(im) && gives(im))
        return "'" + writtenBlock(im) + "' has an error";
  return "";
}

bool Sema::archetypeMeets(const ast::Type *arg, const TraitRef &tr) const {
  if (const auto *qt = arg ? ast::dyn_cast<ast::QualifiedType>(arg) : nullptr)
    arg = qt->getInnerType(); // `shared view T`: the bound is T's
  // A value archetype meets every bound.
  if (Archetypes && Archetypes->Values.count(arg))
    return true;
  // (`Copyable` and `Sendable` are what its own bounds say: traitImplOwner.)
  return Archetypes && Archetypes->Classes.count(arg) &&
         !(tr.Trait->IsBuiltin &&
           (tr.Trait->Decl->getName() == names::kTraitCopyable ||
            tr.Trait->Decl->getName() == names::kTraitSendable));
}

bool Sema::checkForeignBounds(const ast::Decl *tmpl, const std::string &name,
                              const std::vector<const std::string *> &params,
                              const ast::TypeParamBounds &bounds,
                              ast::SourceLocation loc) {
  // A bound of another module's template that is not a built-in trait is
  // that module's own trait (a module names no other module's traits).  It
  // travels with the templates and is registered under the module's hidden
  // qualifier (injectTemplates), which is how the bound spells it, so it
  // resolves here to the trait the module declared and the instantiation is
  // checked against it like any other.  What does not resolve is reported
  // now: it waits for nothing.
  const ModuleTemplates *from = foreignOrigin(tmpl);
  if (!from)
    return true;
  bool ok = true;
  for (size_t i = 0; i < bounds.size() && i < params.size(); ++i)
    for (ast::Type *b : bounds[i]) {
      if (namesBuiltinTrait(b) || Traits.count(traitAnnotationName(b)))
        continue;
      reportForeignTraitBound(name, *params[i], traitAnnotationName(b),
                              from->Module, loc);
      ok = false;
    }
  return ok;
}

bool Sema::checkGrowingBounds(const ast::Decl *tmpl, const std::string &name,
                              const std::vector<ast::Type *> &args,
                              ast::SourceLocation loc) {
  // A bound that names an instance of its own template, directly or through
  // another template's, with an ever-growing type argument (`class G<W is
  // Conv<G<(W, int)>>>`) checks that instance's bounds first, which name a
  // larger one, and so on, before any instance is made, which is what the
  // instantiation limits count: held to the same limits, the depth and, for
  // one that grows faster (`G<(W, W, W)>`), the length of a name grown from
  // the first's.
  const auto outer =
      std::find_if(BoundChecksUnderWay.begin(), BoundChecksUnderWay.end(),
                   [&](const auto &c) { return c.first == tmpl; });
  if (outer == BoundChecksUnderWay.end())
    return true;
  // Once one is stopped, so is every other check of the template inside
  // the same first one: each other bound that grows it (`G<W is Conv<G<(W,
  // int)>> + Into<G<(W, bool)>>>`) would make a chain of its own at each
  // step of the one stopped, twice as many checks for each bound more.
  const auto first = static_cast<size_t>(outer - BoundChecksUnderWay.begin());
  if (std::find(StoppedBoundGrowth.begin(), StoppedBoundGrowth.end(), first) !=
      StoppedBoundGrowth.end()) {
    ++SuppressedFollowOns; // reported where it was stopped
    return false;
  }
  // Grown from the first: an argument nested more deeply than each of the
  // first's (argumentNestings, as argumentsGrow takes one it cannot follow),
  // not the first's own arguments repeated or swapped (`G<B, B>` in `G<A,
  // B>`), which come back to a check under way however long they are.
  const auto deepest = [](const std::string &instName) {
    const std::vector<size_t> nestings = argumentNestings(instName);
    return nestings.empty()
               ? size_t{0}
               : *std::max_element(nestings.begin(), nestings.end());
  };
  const std::string instName = instanceNameOf(tmpl, name, args);
  std::string shown = displayName(instName);
  const size_t length = shown.size();
  const bool tooLong =
      length > kMaxGrowingInstantiationName &&
      deepest(instName) > deepest(instanceNameOf(tmpl, name, outer->second));
  const auto checks = static_cast<size_t>(
      std::count_if(outer, BoundChecksUnderWay.end(),
                    [&](const auto &c) { return c.first == tmpl; }));
  if (!tooLong && checks < kMaxInstantiationDepth)
    return true;
  // Shown cut short, at a character's first byte, when it is long.
  if (length > kMaxGrowingInstantiationName) {
    size_t cut = 60;
    while ((static_cast<unsigned char>(shown[cut]) & 0xC0) == 0x80)
      --cut;
    shown.resize(cut);
    shown += "...";
  }
  const char *kind = ast::isa<ast::ClassDecl>(tmpl)    ? "class"
                     : ast::isa<ast::StructDecl>(tmpl) ? "struct"
                     : ast::isa<ast::EnumDecl>(tmpl)   ? "enum"
                                                       : "function";
  const std::string advice = std::string("; a generic ") + kind +
                             " may not name itself in its bounds with an "
                             "ever-growing type argument";
  if (tooLong)
    error(loc, "checking the bounds of '" + shown +
                   "' inside a check of the bounds of '" + displayName(name) +
                   "' exceeds the maximum instantiation name length (" +
                   std::to_string(kMaxGrowingInstantiationName) +
                   " characters; this one has " + std::to_string(length) + ")" +
                   advice);
  else
    error(loc, "checking the bounds of '" + shown +
                   "' exceeds the maximum instantiation depth (" +
                   std::to_string(kMaxInstantiationDepth) + ")" + advice);
  StoppedBoundGrowth.push_back(first);
  return false;
}

bool Sema::checkBounds(const ast::Decl *tmpl, const std::string &name,
                       const std::vector<const std::string *> &params,
                       const ast::TypeParamBounds &bounds,
                       const std::vector<ast::Type *> &args,
                       ast::SourceLocation loc) {
  if (bounds.empty())
    return true;
  if (!checkForeignBounds(tmpl, name, params, bounds, loc))
    return false;
  // What an argument implements is known once the module's `impl` blocks
  // are recorded, and once the argument is whole: a conformance it gets
  // from a bounded block may be waiting (joinLateImpls).
  if (!TraitImplsKnown ||
      (!CheckingPendingBounds && !Archetypes &&
       !std::all_of(args.begin(), args.end(),
                    [&](const ast::Type *a) { return isWhole(a); }))) {
    PendingBoundChecks.push_back(
        {tmpl, &params, &bounds, name, args, loc, CurrentOrigin,
         InstantiationStack, CheckingBoundsOf,
         ResolvingRequirement ? *ResolvingRequirement : BlockRequirement{}});
    return true;
  }
  if (BadBounds.count(tmpl)) {
    ++SuppressedFollowOns; // its bounds were reported with the template
    return false;
  }
  // A bound that names this very instance (`class Other<W is Conv<Other<W>>>`
  // for an `Other<N>`) makes it while its bounds are checked, and would
  // check them again: the check under way decides them.
  if (std::any_of(
          BoundChecksUnderWay.begin(), BoundChecksUnderWay.end(),
          [&](const auto &c) { return c.first == tmpl && c.second == args; }))
    return true;
  if (!checkGrowingBounds(tmpl, name, args, loc))
    return false;
  BoundChecksUnderWay.emplace_back(tmpl, args);
  struct UnderWay {
    Sema &S;
    explicit UnderWay(Sema &s) : S(s) {}
    ~UnderWay() {
      S.BoundChecksUnderWay.pop_back();
      auto &stopped = S.StoppedBoundGrowth;
      stopped.erase(std::remove(stopped.begin(), stopped.end(),
                                S.BoundChecksUnderWay.size()),
                    stopped.end());
    }
    UnderWay(const UnderWay &) = delete;
    UnderWay &operator=(const UnderWay &) = delete;
  } underWay(*this);
  Subst subst;
  for (size_t i = 0; i < params.size() && i < args.size(); ++i)
    subst[*params[i]] = args[i];
  // An archetype (the archetype check's) meets every bound but `Copyable`
  // and `Sendable` whatever the bound's type arguments are
  // (archetypeMeets), so they are not made: another archetype in them may
  // make no type (`Conv<Other<%A>>` of an `Other<W is Copyable>`) where each
  // use's arguments do.
  const auto archetype = [&](const ast::Type *a) {
    if (const auto *qt = a ? ast::dyn_cast<ast::QualifiedType>(a) : nullptr)
      a = qt->getInnerType();
    return Archetypes && Archetypes->Classes.count(a) != 0;
  };
  const auto copiesOrSends = [&](const ast::Type *b) {
    const std::string trait = traitAnnotationName(b);
    return namesBuiltinTrait(b) &&
           (trait == names::kTraitCopyable || trait == names::kTraitSendable);
  };
  // The bounds' type arguments are made for these arguments, all at `loc`:
  // a type that two bounds, of one parameter or two, make and that does not
  // resolve is one error there (`B is Conv<atomic A>, C is Into<(atomic A,
  // int)>` of a class `A`), as a conditional's branches are (Sema::error).
  BranchWalk once(*this);
  bool ok = true;
  for (size_t i = 0; i < bounds.size() && i < args.size(); ++i) {
    // A trait written twice (`G is Hashable & Hashable`) is one bound: an
    // argument meets it or not once.  So is a bound written twice that does
    // not resolve for the argument (`B is Conv<shared view A> & Conv<shared
    // view A>` with A = int): resolved once, it is reported once.
    std::vector<TraitRef> asked;
    std::vector<std::string> written;
    for (ast::Type *b : bounds[i]) {
      if (archetype(args[i]) && !copiesOrSends(b))
        continue;
      std::string spelled = typeName(b);
      if (std::find(written.begin(), written.end(), spelled) != written.end())
        continue;
      written.push_back(std::move(spelled));
      // What these arguments make wrong in it is this use's, at `loc`, an
      // error set's member included (resolvingForUse).
      const std::optional<size_t> outer =
          std::exchange(ResolvingBoundUse, InstantiationStack.size());
      auto tr = resolveTraitRef(b, subst, loc);
      ResolvingBoundUse = outer;
      if (!tr) {
        ok = false;
        continue;
      }
      if (std::any_of(asked.begin(), asked.end(),
                      [&](const TraitRef &a) { return sameTraitRef(a, *tr); }))
        continue;
      asked.push_back(*tr);
      if (!traitImplOwner(args[i], *tr) && !archetypeMeets(args[i], *tr)) {
        // A tuple, struct, enum or optional that does not show itself, or
        // compare, names the part that does not.
        std::string why;
        std::string part;
        if (tr->Trait->IsBuiltin &&
            tr->Trait->Decl->getName() == names::kTraitShowable)
          why = noTextReason(args[i]);
        else if (tr->Trait->IsBuiltin &&
                 tr->Trait->Decl->getName() == names::kTraitEquatable) {
          why = optOutReason(args[i], names::kTraitEquatable);
          if (why.empty() && !isEquatable(args[i], &part) && !part.empty())
            why = "its " + part + ", which is not Equatable";
        } else if (tr->Trait->IsBuiltin &&
                   tr->Trait->Decl->getName() == names::kTraitCopyable) {
          noteArchetypeCopy(loc, args[i],
                            "for '" + displayName(name) + "', which needs it");
          isCopyable(args[i], &part);
          if (ast::isa<ast::AtomicType>(args[i]))
            why = "an 'atomic' cell is move-only: it is the storage it names, "
                  "so a copy would be a second cell";
          else if (const auto *own = ast::dyn_cast<ast::StructType>(args[i]);
                   own && own->getDeinitMethod())
            why = "a struct with a '__deinit__' is move-only";
          else if (std::string no =
                       optOutReason(args[i], names::kTraitCopyable);
                   !no.empty())
            why = no;
          else if (part.empty() && ast::holdsDeinit(args[i]))
            why = "it holds a struct with a '__deinit__', which is move-only";
          else
            why = part.empty() ? kUniqueMoveOnly : "it holds move-only " + part;
        } else if (tr->Trait->IsBuiltin &&
                   tr->Trait->Decl->getName() == names::kTraitSendable) {
          noteArchetypeSend(loc, args[i],
                            "for '" + displayName(name) + "', which needs it");
          why = notSendableReason(args[i]);
        } else if (tr->Trait->IsBuiltin &&
                   tr->Trait->Decl->getName() == names::kTraitCloneable) {
          isCloneable(args[i], &why);
        }
        // A block that would give it has an error of its own.
        if (std::string refused =
                refusedBlockReason(args[i], tr->Trait->Decl->getName());
            !refused.empty())
          why = refused;
        error(loc, unmetBoundError(typeName(args[i]), traitRefName(*tr), name,
                                   *params[i], why));
        noteSameNamedTrait(*tr, args[i]);
        ok = false;
      }
    }
  }
  return ok;
}

void Sema::noteSameNamedTrait(const TraitRef &tr, ast::Type *arg) {
  if (!tr.Trait || !tr.Trait->Decl || tr.Trait->IsBuiltin)
    return;
  // A trait this module declares under the same name is another trait, and
  // implementing it satisfies no bound of the one the template names.  Said
  // only when the argument does implement it: otherwise the bound is unmet
  // for the plain reason the error gives.
  auto own = Traits.find(tr.Trait->Decl->getName());
  if (own == Traits.end() || own->second.Decl == tr.Trait->Decl ||
      own->second.IsBuiltin || !own->second.Decl)
    return;
  if (!traitImplOwner(arg, TraitRef{&own->second, tr.Args}))
    return;
  const std::string file = Diags.getSourceName();
  const std::vector<std::string> *lines = Diags.getSourceLines();
  Diags.setSourceInfo(OwnSourceName, OwnSourceLines);
  Diags.note(own->second.Decl->getLocation(),
             "'" + typeName(arg) + "' implements this module's trait '" +
                 own->second.Decl->getName() + "', which is a different trait");
  Diags.setSourceInfo(file, lines);
}

std::string Sema::unmetBoundError(const std::string &arg,
                                  const std::string &trait,
                                  const std::string &tmpl,
                                  const std::string &param,
                                  const std::string &why) {
  return "'" + arg + "' does not implement trait '" + trait + "', which '" +
         plainDisplayName(tmpl) + "' requires of '" + param + "'" +
         (why.empty() ? "" : ": " + why);
}

bool Sema::checkPendingBounds() {
  TraitImplsKnown = true;
  bool ok = true;
  // The checks here are made now, whatever they ask of: one made while
  // another runs waits its turn in a list of its own.
  std::vector<PendingBoundCheck> pending =
      std::exchange(PendingBoundChecks, {});
  const bool saved = std::exchange(CheckingPendingBounds, true);
  // First those a template's bounds asked for (checkBoundDecls): one that
  // fails is a bound wrong for every use, reported where it is written and
  // by no use (BadBounds), the uses asked for before included.
  std::stable_partition(
      pending.begin(), pending.end(),
      [](const PendingBoundCheck &pc) { return pc.BoundOf != nullptr; });
  // One annotation that names an instance twice (`p: (Pair<Node, N>,
  // Pair<Node, N>)?`) asks for the same check twice, at its one location,
  // under the same instantiations: made where it is asked for, the first
  // that fails ends the annotation; here, it is made once.  And two
  // instances of one annotation that fail alike (`cl::HashMap<Pt, int>`
  // and `cl::HashMap<Pt, float>` in an `impl` block's trait) are one error
  // there, as a conditional's branches are (Sema::error).
  BranchWalk once(*this);
  std::unordered_set<std::string> made;
  const auto at = [](ast::SourceLocation l) {
    return std::to_string(l.getLineStart()) + ':' +
           std::to_string(l.getColumnStart()) + '-' +
           std::to_string(l.getLineEnd()) + ':' +
           std::to_string(l.getColumnEnd());
  };
  for (auto &pc : pending) {
    const std::string instName = instanceNameOf(pc.Template, pc.Name, pc.Args);
    std::string asked = instName + '\0' + pc.Name + '\0' + at(pc.Loc) + '\0' +
                        (pc.Origin ? pc.Origin->Module : std::string());
    // With the parameters given the arguments: a check of an instance's
    // part (checkBoundInstance) gives some only, and `X<int, A>` and `X<A,
    // int>` give `int` to two.
    for (const std::string *p : *pc.Params)
      asked.append(1, '\0').append(*p);
    // And a part of a requirement, which a block asked for it in, is a
    // place of its own.
    if (pc.Requirement.Trait)
      asked.append(1, '\0').append(at(pc.Requirement.PartLoc));
    for (const InstantiationFrame &f : pc.Frames)
      asked.append(1, '\0')
          .append(f.Name)
          .append(1, '\0')
          .append(at(f.RequestLoc))
          .append(1, '\0')
          .append(f.File);
    if (!made.insert(std::move(asked)).second)
      continue;
    // A block's trait asks for its checks itself (checkBlockTraits), and
    // one that fails there is wrong for every instance: refused, and an
    // instance's copy that asks again is a follow-on.  (What a copy's
    // arguments make wrong is that instance's.)
    const auto *block =
        pc.BoundOf ? ast::dyn_cast<ast::ImplDecl>(pc.BoundOf) : nullptr;
    const auto failed = [&] {
      FailedBoundInstances.insert(instName);
      ok = false;
      if (block && pc.Frames.empty())
        RefusedImpls.insert(block);
      else if (!block && pc.BoundOf)
        BadBounds.insert(pc.BoundOf);
    };
    if (block && !pc.Frames.empty() && RefusedImpls.count(block)) {
      ++SuppressedFollowOns;
      ok = false;
      continue;
    }
    // Asked for in an instantiation whose bounds failed: one a check made
    // at the request would not have made (KF-6).
    if (std::any_of(pc.Frames.begin(), pc.Frames.end(),
                    [&](const InstantiationFrame &f) {
                      return FailedBoundInstances.count(f.Name) != 0;
                    })) {
      ++SuppressedFollowOns;
      failed();
      continue;
    }
    // Checked as where it was asked for: in that module's file, under the
    // instantiations in progress there.
    std::vector<InstantiationFrame> savedStack =
        std::exchange(InstantiationStack, std::move(pc.Frames));
    BlockRequirement *const savedRequirement = std::exchange(
        ResolvingRequirement, pc.Requirement.Trait ? &pc.Requirement : nullptr);
    {
      OriginSource inOrigin(*this, pc.Origin);
      if (!checkBounds(pc.Template, pc.Name, *pc.Params, *pc.Bounds, pc.Args,
                       pc.Loc))
        failed();
    }
    ResolvingRequirement = savedRequirement;
    InstantiationStack = std::move(savedStack);
  }
  CheckingPendingBounds = saved;
  return ok;
}

void Sema::noteInstantiationRequest(const std::string &instName) {
  static const std::string kNone;
  const std::string &by =
      InstantiationStack.empty() ? kNone : InstantiationStack.back().Name;
  if (!TraitImplsKnown) {
    EarlyRequesters[instName].insert(by);
    return;
  }
  if (FailedBoundInstances.empty() || !EarlyRequesters.count(instName) ||
      LateRequested.count(instName))
    return;
  if (by.empty() ||
      (!FailedBoundInstances.count(by) && !madeOnlyForFailedBounds(by)))
    LateRequested.insert(instName);
}

bool Sema::madeOnlyForFailedBounds(const std::string &instName) {
  if (FailedBoundInstances.empty())
    return false;
  StringSet visiting;
  return !requestedFreely(instName, visiting);
}

bool Sema::requestedFreely(const std::string &instName, StringSet &visiting) {
  auto it = EarlyRequesters.find(instName);
  if (it == EarlyRequesters.end() || LateRequested.count(instName))
    return true;
  if (!visiting.insert(instName).second)
    return false; // asked for by itself, on the way
  return std::any_of(it->second.begin(), it->second.end(),
                     [&](const std::string &by) {
                       return by.empty() || (!FailedBoundInstances.count(by) &&
                                             requestedFreely(by, visiting));
                     });
}

void Sema::reportForeignTraitBound(const std::string &tmpl,
                                   const std::string &param,
                                   const std::string &trait,
                                   const std::string &module,
                                   ast::SourceLocation loc) {
  const std::string shown = displayName(tmpl);
  const std::string requirement =
      "requires '" + param + "' to implement trait '" + trait +
      "' of module '" + module +
      "', and another module's traits are not supported yet (#147)";
  // In another module's template: the innermost request this module's own
  // code made, of the instantiation that led here.  The pointer comparison
  // tells this file from a module's whose name is spelled the same.
  const InstantiationFrame *own = nullptr;
  if (CurrentOrigin)
    for (auto it = InstantiationStack.rbegin();
         it != InstantiationStack.rend() && !own; ++it)
      if (it->Lines == OwnSourceLines && it->File == OwnSourceName)
        own = &*it;
  // Once per place and type parameter: a body that uses the template twice
  // is one request.
  const ast::SourceLocation at = own ? own->RequestLoc : loc;
  const std::string key = (own ? own->File : Diags.getSourceName()) + '\0' +
                          std::to_string(at.getLineStart()) + ':' +
                          std::to_string(at.getColumnStart()) + '\0' + shown +
                          '\0' + param + '\0' + trait;
  if (!ReportedForeignBounds.insert(key).second) {
    ++SuppressedFollowOns;
    return;
  }
  const std::string file = Diags.getSourceName();
  const std::vector<std::string> *lines = Diags.getSourceLines();
  if (!own) {
    // This module's own use, or one no request of this module's code led
    // to.
    error(loc, "'" + shown + "' " + requirement);
  } else {
    Diags.setSourceInfo(own->File, own->Lines);
    Diags.error(own->RequestLoc,
                "'" + displayName(own->Name) +
                    "' cannot be instantiated here: it uses '" + shown +
                    "', which " + requirement);
    Diags.setSourceInfo(file, lines);
    Diags.note(loc, "'" + shown + "' is used here");
    for (auto it = InstantiationStack.rbegin(); it != InstantiationStack.rend();
         ++it) {
      if (&*it == own)
        continue;
      Diags.setSourceInfo(it->File, it->Lines);
      Diags.note(it->RequestLoc, "in instantiation of '" +
                                     displayName(it->Name) +
                                     "' requested here");
    }
  }
  // A trait of this module named the same never satisfies the bound.
  if (auto t = Traits.find(trait); t != Traits.end() && !t->second.IsBuiltin) {
    Diags.setSourceInfo(OwnSourceName, OwnSourceLines);
    Diags.note(t->second.Decl->getLocation(),
               "this module's trait '" + trait + "' is a different trait");
  }
  Diags.setSourceInfo(file, lines);
}

} // namespace sema
} // namespace paykan
