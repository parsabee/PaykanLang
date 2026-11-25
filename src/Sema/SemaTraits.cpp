// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Sema: traits (#216).  A trait names the methods a type implementing it
// must have; `impl Trait for A` declares that class A implements it.  The
// block's methods join A like those of any `impl` block (populateImplMethods),
// and a requirement may also be met by a method A already has.  A class
// implements what its superclasses implement, and every class implements the
// builtin `Showable` through `Obj`.  The bounds of a template's type parameters
// (`<T: Showable>`) are checked when it is instantiated: once the module's
// `impl ... for` blocks are recorded, so an instantiation an annotation asks
// for before that is checked then.

#include "ASTClone.h"
#include "ModuleName.h"
#include "Names.h"
#include "Sema.h"

#include <algorithm>

namespace paykan {
namespace sema {

namespace {

/// `view fn name(int, view Str) -> T`, as a requirement or a method reads;
/// `shared fn ...` for a `shared fn`.
std::string fnSignature(bool async, bool shared, bool view,
                        const std::string &name,
                        const std::vector<ast::Type *> &params,
                        const ast::ParamModes &modes, ast::Type *ret) {
  std::string s = async ? "async " : "";
  s += shared ? "shared " : "";
  s += view ? "view fn " : "fn ";
  // An `async fn` is written with its task's result.
  if (const auto *task = ast::dyn_cast<ast::TaskType>(ret); async && task)
    ret = task->getInnerType();
  s += name + "(";
  for (size_t i = 0; i < params.size(); ++i) {
    if (i)
      s += ", ";
    if (modes.mode(i) != ast::ParamMode::Value)
      s += std::string(ast::paramModeName(modes.mode(i))) + " ";
    s += typeName(params[i]);
  }
  s += ") -> ";
  if (modes.Result != ast::ParamMode::Value)
    s += std::string(ast::paramModeName(modes.Result)) + " ";
  return s + typeName(ret);
}

} // namespace

void Sema::registerBuiltinTraits() {
  // `trait <name> { view fn <method>() -> <ret>; }`, or `trait <name> {}`
  // without a method, implemented by @p impls.
  auto builtin = [&](const char *name, const char *method, ast::Type *ret,
                     const std::vector<ast::Type *> &impls) {
    std::vector<ast::FuncDecl *> methods;
    if (method) {
      auto *fn =
          Ctx.make<ast::FuncDecl>(ast::SourceLocation(), Ctx.intern(method),
                                  std::vector<ast::Param>{}, ret, nullptr);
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
  // Hashable by the integer types, bool, char and Str (whose `hash` is the
  // runtime's PaykanInt_hash / PaykanString_hash); a class implements it
  // with an `impl Hashable for` block.  Not a float, whose `==` is not an
  // equivalence.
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
    // The signatures resolve with `Self` and the type parameters standing
    // for any class.
    Subst placeholders{{std::string(names::kSelfType), Ctx.getObjTy()}};
    for (auto *p : td->getTypeParams())
      placeholders[*p] = Ctx.getObjTy();
    StringSet seen;
    for (auto *fn : td->getMethods()) {
      if (!seen.insert(fn->getName()).second) {
        error(fn->getLocation(), "duplicate method '" + fn->getName() +
                                     "' in trait '" + td->getName() + "'");
        ok = false;
      } else if (fn->getName() == names::kMethodInit ||
                 fn->getName() == names::kMethodDeinit ||
                 fn->getName() == names::kMethodDestroy) {
        error(fn->getLocation(),
              "a trait cannot require '" + fn->getName() + "'");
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
      RequiredSig sig;
      if (!paramsOk ||
          !resolveRequirement(fn, placeholders, td->getName(), sig) ||
          (fn->isAsync() && !checkAsyncModes(fn))) {
        it->second.Erroneous = true;
        ok = false;
      }
    }
  }
  return ok;
}

bool Sema::resolveRequirement(const ast::FuncDecl *fn, const Subst &subst,
                              const std::string &traitName, RequiredSig &out) {
  ast::ASTCloner cloner(Ctx, subst);
  const std::string what =
      "method '" + fn->getName() + "' of trait '" + traitName + "'";
  out.Ret = Ctx.getVoidTy();
  if (fn->getReturnType()) {
    out.Ret = resolveType(cloner.cloneType(fn->getReturnType()),
                          fn->getLocation(), what);
    if (!out.Ret)
      return false;
    out.RetQual = takeQualifier();
  }
  // What a method of its colour returns: a task of the result in its form,
  // as declareMethod makes an implementing method's.
  if (fn->isAsync())
    out.Ret = taskOf(out.RetQual, out.Ret);
  for (const auto &p : fn->getParams()) {
    if (p.getName() == names::kSelf) {
      error(p.Loc, "'self' cannot be used as a parameter name of " + what +
                       "; it is the implicit receiver");
      return false;
    }
    auto *t = resolveValueType(cloner.cloneType(p.ParamType), p.Loc,
                               "parameter '" + p.getName() + "' of " + what);
    if (!t)
      return false;
    out.Params.push_back(t);
  }
  out.Modes = ast::paramModes(fn->getParams());
  out.Modes.Result = fn->getResultMode();
  return true;
}

const Sema::TraitInfo *Sema::lookUpTrait(ast::Type *ref,
                                         ast::SourceLocation loc,
                                         const ast::ImplDecl *block) {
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
  auto it = Traits.find(name);
  if (it == Traits.end() ||
      (param && ref == block->getTrait() && ast::isa<ast::ClassType>(ref))) {
    if (it == Traits.end() &&
        (isFailedImportUse(name) || reportRenamedTrait(name, loc)))
      return nullptr;
    // (A class of the module by its name: a template's block is checked
    // before the classes are registered.)
    const bool type = Ctx.lookupType(name) || LocalClassNames.count(name) ||
                      ClassTemplates.count(name) ||
                      StructTemplates.count(name) || EnumTemplates.count(name);
    if (type)
      error(loc, "'" + name + "' is not a trait");
    else if (param)
      error(loc, "'" + name +
                     "' is a type parameter of the 'impl' block for '" +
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
  // `Src<shared Node>` is not `Src<Node>`.
  for (size_t i = 0; i < gt->getNumArgs(); ++i) {
    TypeContext what("type argument " + std::to_string(i + 1) + " of trait '" +
                     gt->getName() + "'");
    if (method)
      what.setFunction(method);
    else if (block)
      what.setBlockTrait();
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
  // Its type arguments by their names: what they are as types is each
  // instance's (checkTraitImpl), as `Conv<T[]>` or `Conv<Other<T>>` (of an
  // `Other<W: Copyable>`) is for `Box<int>`.  Nothing is resolved here, so
  // nothing is instantiated, and the module's classes, which are declared
  // after its templates, are known by their names.
  StringSet params;
  for (const std::string *p : im->getTypeParams())
    params.insert(*p);
  for (size_t i = 0; i < gt->getNumArgs(); ++i) {
    const std::string n = std::to_string(i + 1);
    TypeContext what({"type argument ", n, " of trait '", gt->getName(), "'"});
    what.setBlockTrait();
    if (!namesTypes(gt->getArgs()[i], params, im->getLocation(), what))
      return false;
  }
  return true;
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
  bool same = a.Trait == b.Trait && a.Args.size() == b.Args.size();
  for (size_t i = 0; same && i < a.Args.size(); ++i)
    same = typesEqual(a.Args[i], b.Args[i]);
  return same;
}

const ast::Type *Sema::traitImplOwner(ast::Type *ty, const TraitRef &tr) {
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
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty)) {
    for (const ast::ClassType *c = ct; c; c = c->getSuperClass())
      if (has(c))
        return c;
    return nullptr;
  }
  // A qualified type argument (#368): Copyable and Cloneable by its form
  // (a `shared Node` copies), never a ValueType, and any other trait as its
  // type has it.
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
  if (ast::isa<ast::TupleType>(ty) || ast::isa<ast::EnumType>(ty))
    return nullptr;
  return has(ty) ? ty : nullptr;
}

bool Sema::hasText(ast::Type *ty, std::string *why) {
  TextQuery query;
  return hasText(ty, why, query);
}

bool Sema::hasText(ast::Type *ty, std::string *why, TextQuery &query) {
  // An optional has its value's text, and "None".
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return hasText(ot->getInnerType(), why, query);
  // A type without parts has a text when it implements `Showable`: a number,
  // bool and char, and an object through `Obj`.
  if (!ast::isa<ast::TupleType>(ty) && !ast::isa<ast::EnumType>(ty)) {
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
  // Whether @p part, named @p what in @p ty, has a text; if not, the reason
  // says so, then why the part has none: "field 's' has type 'S', whose
  // field 'f' has type '(int) -> int'".
  std::string reason;
  auto partHasText = [&](ast::Type *part, const std::string &what) {
    std::string inner;
    if (hasText(part, &inner, query))
      return true;
    reason = what + " has type '" + typeName(part) + "'" +
             (inner.empty() ? "" : ", whose " + inner);
    return false;
  };
  bool ok = true;
  if (auto *st = ast::dyn_cast<ast::StructType>(ty)) {
    for (size_t i = 0; ok && i < st->getNumFields(); ++i)
      ok = partHasText(st->getElementType(i),
                       "field '" + st->getFieldName(i) + "'");
  } else if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    for (size_t i = 0; ok && i < tt->getArity(); ++i)
      ok = partHasText(tt->getElementType(i), "element " + std::to_string(i));
  } else {
    auto *et = ast::cast<ast::EnumType>(ty);
    for (size_t v = 0; ok && v < et->getNumVariants(); ++v)
      if (const ast::StructType *p = et->getPayload(v))
        for (size_t i = 0; ok && i < p->getNumFields(); ++i)
          ok = partHasText(p->getElementType(i),
                           "field '" + p->getFieldName(i) + "' of variant '" +
                               *et->getVariants()[v] + "'");
  }
  query.Open.erase(ty);
  // A missing text is the parts', whatever the guard answered; a text is
  // kept only if the guard did not answer for any part.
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
  if (hasText(ty, &why) || why.empty())
    return "";
  return "its " + why + ", which does not implement it";
}

bool Sema::checkTraitImpl(ast::ImplDecl *im, ast::Type *ty) {
  // A block of another module's template (CurrentOrigin: its instantiation
  // is being checked) whose trait is not built in implements that module's
  // own trait, which no importer can name or resolve (#147).  Its methods
  // joined the instantiation (populateImplMethods); its conformance is not
  // recorded here.  Resolving the name here would find this module's trait
  // of the same name: another trait.
  if (CurrentOrigin && !namesBuiltinTrait(im->getTrait()))
    return true;
  auto tr = resolveTraitRef(im->getTrait(), {}, im->getLocation(), im);
  if (!tr)
    return false;
  const std::string trait = traitRefName(*tr);
  const std::string kind = typeKindWord(ty);
  const std::string name = typeName(ty);
  if (!checkImplForm(im, trait, tr->Trait->IsBuiltin, kind + " '" + name + "'"))
    return false;
  // `impl !Sendable for T {}` (#378): a type its structure would make
  // Sendable is tied to the thread that made it.
  if (im->isNegative()) {
    NotSendable.insert(ty);
    return true;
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
  // A struct writes its `clone` when a part has none; one whose every field
  // is Cloneable has the built-in one already.
  bool structClone = false;
  if (auto *st = ast::dyn_cast<ast::StructType>(ty); st && cloneable) {
    // (One with a `__deinit__` has no built-in clone: #378.)
    bool partMissing = st->getDeinitMethod() != nullptr;
    for (size_t i = 0; i < st->getNumFields(); ++i)
      if (!isCloneablePart(st->getElementType(i),
                           st->findFieldQualifier(st->getFieldName(i))))
        partMissing = true;
    structClone = partMissing;
    if (!partMissing) {
      error(im->getLocation(),
            "struct '" + name +
                "' already implements 'Cloneable': each of "
                "its fields is Cloneable, so its 'clone' is built in");
      return false;
    }
  }
  if (const ast::Type *owner = traitImplOwner(ty, *tr);
      owner && !structClone && !(ownClone && owner != ty)) {
    error(im->getLocation(),
          kind + " '" + name + "' already implements '" + trait + "'" +
              (owner == ty
                   ? ""
                   : " (through '" + typeName(const_cast<ast::Type *>(owner)) +
                         "')"));
    return false;
  }
  // A struct's `toString` is built in: one that does not show itself has a
  // part with no text, and cannot have one.
  if (ast::isa<ast::StructType>(ty) && tr->Trait->IsBuiltin &&
      tr->Trait->Decl->getName() == names::kTraitShowable) {
    error(im->getLocation(),
          "struct '" + name + "' cannot implement '" + trait +
              "' (its 'toString' is built in): " + noTextReason(ty));
    return false;
  }
  // Recorded even if a requirement is not met, which is reported here, so
  // the bounds it satisfies are not reported again.
  TraitImpls[ty].push_back(*tr);
  if (tr->Trait->Erroneous) {
    ++SuppressedFollowOns; // its requirements were reported with it
    return false;
  }

  Subst subst{{std::string(names::kSelfType), ty}};
  const auto &params = tr->Trait->Decl->getTypeParams();
  for (size_t i = 0; i < params.size(); ++i)
    subst[*params[i]] = tr->Args[i];
  bool ok = true;
  StringSet required;
  for (auto *req : tr->Trait->Decl->getMethods()) {
    required.insert(req->getName());
    RequiredSig sig;
    if (!resolveRequirement(req, subst, trait, sig)) {
      ok = false;
      continue;
    }
    const std::string want =
        fnSignature(req->isAsync(), req->isShared(), req->isView(),
                    req->getName(), sig.Params, sig.Modes, sig.Ret);
    ast::MethodDecl *m = methodOf(ty, req->getName());
    // No requirement is generic, so a generic method (#353) meets none.
    if (FoundMethodTemplate generic;
        !m && findMethodTemplate(ast::dyn_cast<ast::ClassType>(ty),
                                 ast::dyn_cast<ast::StructType>(ty),
                                 req->getName(), generic)) {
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
    if (!sameSignature(m, req, sig)) {
      std::string msg = "'";
      msg += fnSignature(m->isAsync(), m->isShared(), m->isView(), m->getName(),
                         m->getParamTypes(), m->getParamModes(),
                         m->getReturnType());
      msg += "' of " + kind + " '";
      msg += name;
      msg += "' does not match '";
      msg += want;
      msg += "' of trait '";
      msg += trait;
      msg += "'";
      error(m->getLocation().isValid() ? m->getLocation() : im->getLocation(),
            msg);
      ok = false;
    }
  }
  for (auto *fn : im->getMethods())
    if (!required.count(fn->getName())) {
      error(fn->getLocation(),
            "'" + fn->getName() + "' is not a method of trait '" + trait + "'");
      ok = false;
    }
  return ok;
}

bool Sema::sameSignature(const ast::MethodDecl *m, const ast::FuncDecl *req,
                         const RequiredSig &sig) {
  bool same = m->isView() == req->isView() &&
              m->isShared() == req->isShared() &&
              typesEqual(m->getReturnType(), sig.Ret) &&
              m->getParamTypes().size() == sig.Params.size() &&
              m->getParamModes().Result == sig.Modes.Result;
  for (size_t i = 0; same && i < sig.Params.size(); ++i)
    same = typesEqual(m->getParamTypes()[i], sig.Params[i]) &&
           m->getParamModes().mode(i) == sig.Modes.mode(i);
  return same;
}

std::string Sema::unmetRequirement(ast::Type *ty, const TraitRef &tr) {
  Subst subst{{std::string(names::kSelfType), ty}};
  const auto &params = tr.Trait->Decl->getTypeParams();
  for (size_t i = 0; i < params.size() && i < tr.Args.size(); ++i)
    subst[*params[i]] = tr.Args[i];
  const std::string trait = traitRefName(tr);
  for (auto *req : tr.Trait->Decl->getMethods()) {
    RequiredSig sig;
    if (!resolveRequirement(req, subst, trait, sig))
      return "a requirement of '" + trait + "' does not resolve";
    const std::string want =
        fnSignature(req->isAsync(), req->isShared(), req->isView(),
                    req->getName(), sig.Params, sig.Modes, sig.Ret);
    const ast::MethodDecl *m = methodOf(ty, req->getName());
    if (FoundMethodTemplate generic;
        !m && findMethodTemplate(ast::dyn_cast<ast::ClassType>(ty),
                                 ast::dyn_cast<ast::StructType>(ty),
                                 req->getName(), generic))
      return "its method '" + req->getName() +
             "' is generic, and a generic method meets no requirement";
    if (!m)
      return "it has no method '" + want + "'";
    if (!sameSignature(m, req, sig))
      return "its '" +
             fnSignature(m->isAsync(), m->isShared(), m->isView(), m->getName(),
                         m->getParamTypes(), m->getParamModes(),
                         m->getReturnType()) +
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
    Subst placeholders;
    for (auto *p : params)
      placeholders[*p] = Ctx.getObjTy();
    // The bounds reported at the template for want of a place of their own.
    std::vector<std::string> unplaced;
    for (const auto &traits : bounds)
      for (ast::Type *b : traits) {
        // Each where it is written.  A built-in type's name (`A: int`) has
        // no place in the source: it is reported at its template, once,
        // where two bounds read the same.
        const bool placed = b->getLocation().isValid();
        const std::string name = placed ? "" : typeName(b);
        if (!placed &&
            std::find(unplaced.begin(), unplaced.end(), name) != unplaced.end())
          continue;
        if (!resolveTraitRef(
                b, placeholders,
                placed ? b->getLocation() : tmpl->getLocation(), block,
                block ? ast::cast<ast::FuncDecl>(tmpl) : nullptr)) {
          BadBounds.insert(tmpl);
          ok = false;
          if (!placed)
            unplaced.push_back(name);
        }
      }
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
  // their block's parameters too (`U: Keyed<T>`).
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

bool Sema::checkImplForm(const ast::ImplDecl *im, const std::string &trait,
                         bool builtin, const std::string &what) {
  const bool sendable = builtin && trait == names::kTraitSendable;
  // `impl !Sendable for T {}` (#378): the standard library's to say, of
  // its native types.
  if (im->isNegative()) {
    if (!sendable) {
      error(im->getLocation(), "'impl !" + trait +
                                   " for': only 'Sendable' is opted out of "
                                   "('impl !Sendable for T {}')");
      return false;
    }
    const bool system =
        CurrentOrigin ? CurrentOrigin->Module.starts_with(module_name::kSep)
                      : SystemModule;
    if (!system) {
      error(im->getLocation(),
            "only the standard library opts a type out of 'Sendable': " + what +
                " is Sendable by what it holds");
      return false;
    }
    if (!im->getMethods().empty()) {
      error(im->getMethods().front()->getLocation(),
            "'impl !Sendable for' takes no methods");
      return false;
    }
    return true;
  }
  // Copyable follows from what a type holds (the concurrency prototype).
  if (builtin && trait == names::kTraitCopyable) {
    error(im->getLocation(),
          "'Copyable' is built in: a type is Copyable by what it holds, and "
          "cannot be implemented");
    return false;
  }
  // Deinitializable follows from what a type is (#378): `__deinit__` is
  // declared in the class, and no block gives the trait.
  if (builtin && trait == names::kTraitDeinitializable) {
    error(im->getLocation(),
          "'Deinitializable' is built in: every class is Deinitializable, "
          "by the '__deinit__' it declares or by none, and a struct that "
          "declares one; it cannot be implemented");
    return false;
  }
  // So does Sendable (#378).  A class whose `shared` and `weak` links stay
  // inside it could say that it crosses, once the compiler can check that
  // they do (#377).
  if (sendable) {
    error(im->getLocation(),
          "'Sendable' is built in: a type is Sendable by what it holds, and "
          "cannot be implemented (a class whose 'shared' links stay inside "
          "it cannot say so yet)");
    return false;
  }
  return true;
}

bool Sema::checkImplBounds(const ast::ImplDecl *im) {
  // What a bound names is the same for every instance: the block's
  // parameters stand for any type while it is looked up.
  Subst placeholders;
  for (auto *p : im->getTypeParams())
    placeholders[*p] = Ctx.getObjTy();
  bool ok = true;
  // The bounds reported at the block for want of a place of their own.
  std::vector<std::string> unplaced;
  for (const auto &bs : im->getTypeParamBounds())
    for (ast::Type *b : bs) {
      const bool placed = b->getLocation().isValid();
      const ast::SourceLocation loc =
          placed ? b->getLocation() : im->getLocation();
      // Built-in traits: an instance is made before the module's own
      // traits' blocks are known.
      if (!namesBuiltinTrait(b)) {
        ok = false;
        // By the name a trait would have, or the type as it is written
        // where the bound is no name (`T: int`, `T: Copyable?`).
        std::string name = traitAnnotationName(b);
        if (name.empty())
          name = typeName(b);
        // A built-in type's name has no place in the source, so it is
        // reported at its block: once, where two bounds read the same.
        if (!placed) {
          if (std::find(unplaced.begin(), unplaced.end(), name) !=
              unplaced.end())
            continue;
          unplaced.push_back(name);
        }
        // A built-in trait by its name of 0.3 is told the one it has now,
        // as in a template's bounds (lookUpTrait).
        if (reportRenamedTrait(name, loc))
          continue;
        error(loc, "the bounds of an 'impl' block name built-in traits ('" +
                       std::string(names::kTraitCloneable) + "', '" +
                       names::kTraitCopyable + "', ...), not '" + name + "'");
        continue;
      }
      // And as the trait is written: `Copyable<int>` names none.
      if (!resolveTraitRef(b, placeholders, loc))
        ok = false;
    }
  return ok;
}

std::optional<Sema::TraitRef> Sema::implBound(const ast::Type *b) const {
  // No built-in trait takes type arguments, so the bounds checkImplBounds
  // lets through are a trait's name alone: nothing of the instance is in
  // one, and nothing is left to resolve (or to report).
  const auto *generic = ast::dyn_cast<ast::GenericType>(b);
  auto it = Traits.find(traitAnnotationName(b));
  if (it == Traits.end() || !it->second.IsBuiltin ||
      !it->second.Decl->getTypeParams().empty() ||
      (generic && !generic->getArgs().empty()))
    return std::nullopt;
  return TraitRef{&it->second, {}};
}

bool Sema::implBoundsHold(const ast::ImplDecl *im,
                          const std::vector<ast::Type *> &args) {
  const auto &bounds = im->getTypeParamBounds();
  for (size_t i = 0; i < bounds.size() && i < args.size(); ++i)
    for (ast::Type *b : bounds[i]) {
      // A bound that names no trait was reported with its block
      // (checkImplBounds), which joins no instance.
      auto tr = implBound(b);
      if (!tr ||
          (!traitImplOwner(args[i], *tr) && !archetypeMeets(args[i], *tr)))
        return false;
    }
  return true;
}

std::string Sema::unmetBlockOf(const std::string &instName,
                               const std::string &member, bool statics) {
  auto site = InstantiationSites.find(instName);
  if (site == InstantiationSites.end() || !site->second.Template)
    return "";
  auto blocks = TemplateImpls.find(site->second.Template);
  std::string base;
  std::vector<ast::Type *> args;
  if (blocks == TemplateImpls.end() ||
      !parseInstantiationName(instName, base, args))
    return "";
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
  for (const ast::ImplDecl *im : blocks->second) {
    if (!known)
      break;
    const auto &params = im->getTypeParams();
    const auto &bounds = im->getTypeParamBounds();
    Subst subst;
    for (size_t i = 0; i < params.size() && i < args.size(); ++i)
      subst[*params[i]] = args[i];
    // The methods the block writes, and the `clone` an `impl Cloneable for`
    // block derives when it writes none.  (A trait's other requirements are
    // the block's to write: one it does not write is not in it.  The
    // block's trait is not resolved: its type arguments, under the
    // instance's, may name instances nobody asked for, and a trait of
    // another module's template is not this module's of that name.)
    const auto &methods = im->getMethods();
    const bool cloneable =
        im->getTrait() && namesBuiltinTrait(im->getTrait()) &&
        traitAnnotationName(im->getTrait()) == names::kTraitCloneable;
    const bool has =
        std::any_of(methods.begin(), methods.end(),
                    [&](const ast::FuncDecl *f) {
                      return f->getName() == member && f->isStatic() == statics;
                    }) ||
        (cloneable && !statics && member == names::kMethodClone);
    if (!has)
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
        header.append(j ? " + " : ": ").append(typeName(b));
        // (A built-in trait a bound may name takes no type arguments.)
        auto tr = namesBuiltinTrait(b) && !ast::isa<ast::GenericType>(b)
                      ? resolveTraitRef(b, subst, im->getLocation())
                      : std::nullopt;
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
    reasons.append(displayName(base))
        .append("<")
        .append(header)
        .append(">', and ")
        .append(unmet);
  }
  if (!muted)
    Diags.unmute(mark);
  return known ? reasons : "";
}

bool Sema::archetypeMeets(const ast::Type *arg, const TraitRef &tr) const {
  if (const auto *qt = arg ? ast::dyn_cast<ast::QualifiedType>(arg) : nullptr)
    arg = qt->getInnerType(); // `shared T`: the bound is T's
  // (`Copyable` and `Sendable` are what its own bounds say: traitImplOwner.)
  return Archetypes && Archetypes->Classes.count(arg) &&
         !(tr.Trait->IsBuiltin &&
           (tr.Trait->Decl->getName() == names::kTraitCopyable ||
            tr.Trait->Decl->getName() == names::kTraitSendable));
}

bool Sema::checkBounds(const ast::Decl *tmpl, const std::string &name,
                       const std::vector<const std::string *> &params,
                       const ast::TypeParamBounds &bounds,
                       const std::vector<ast::Type *> &args,
                       ast::SourceLocation loc) {
  if (bounds.empty())
    return true;
  // A bound of another module's template that is not a built-in trait is
  // that module's own trait (a module names no other module's traits):
  // never resolved here, where a trait of that name is this module's own
  // and another trait (#147).  Reported now: it waits for nothing.
  if (const ModuleTemplates *from = foreignOrigin(tmpl)) {
    bool ok = true;
    for (size_t i = 0; i < bounds.size() && i < params.size(); ++i)
      for (ast::Type *b : bounds[i])
        if (!namesBuiltinTrait(b)) {
          reportForeignTraitBound(name, *params[i], traitAnnotationName(b),
                                  from->Module, loc);
          ok = false;
        }
    if (!ok)
      return false;
  }
  // What an argument implements is known once the module's `impl` blocks
  // are recorded, and once the argument is whole: a conformance it gets
  // from a bounded block may be waiting (joinLateImpls).
  if (!TraitImplsKnown ||
      (!CheckingPendingBounds && !Archetypes &&
       !std::all_of(args.begin(), args.end(),
                    [&](const ast::Type *a) { return isWhole(a); }))) {
    PendingBoundChecks.push_back({tmpl, &params, &bounds, name, args, loc,
                                  CurrentOrigin, InstantiationStack});
    return true;
  }
  if (BadBounds.count(tmpl)) {
    ++SuppressedFollowOns; // its bounds were reported with the template
    return false;
  }
  Subst subst;
  for (size_t i = 0; i < params.size() && i < args.size(); ++i)
    subst[*params[i]] = args[i];
  bool ok = true;
  for (size_t i = 0; i < bounds.size() && i < args.size(); ++i) {
    // A trait written twice (`G: Hashable + Hashable`) is one bound: an
    // argument meets it or not once.  So is a bound written twice that does
    // not resolve for the argument (`B: Conv<shared A> + Conv<shared A>`
    // with A = int): resolved once, it is reported once.
    std::vector<TraitRef> asked;
    std::vector<std::string> written;
    for (ast::Type *b : bounds[i]) {
      std::string spelled = typeName(b);
      if (std::find(written.begin(), written.end(), spelled) != written.end())
        continue;
      written.push_back(std::move(spelled));
      auto tr = resolveTraitRef(b, subst, loc);
      if (!tr) {
        ok = false;
        continue;
      }
      if (std::any_of(asked.begin(), asked.end(),
                      [&](const TraitRef &a) { return sameTraitRef(a, *tr); }))
        continue;
      asked.push_back(*tr);
      if (!traitImplOwner(args[i], *tr) && !archetypeMeets(args[i], *tr)) {
        // A tuple, struct, enum or optional that does not show itself names
        // the part that does not.
        std::string why;
        if (tr->Trait->IsBuiltin &&
            tr->Trait->Decl->getName() == names::kTraitShowable)
          why = noTextReason(args[i]);
        else if (tr->Trait->IsBuiltin &&
                 tr->Trait->Decl->getName() == names::kTraitCopyable) {
          noteArchetypeCopy(loc, args[i],
                            "for '" + displayName(name) + "', which needs it");
          std::string part;
          isCopyable(args[i], &part);
          if (const auto *own = ast::dyn_cast<ast::StructType>(args[i]);
              own && own->getDeinitMethod())
            why = "a struct with a '__deinit__' is move-only";
          else if (part.empty() && ast::holdsDeinit(args[i]))
            why = "it holds a struct with a '__deinit__', which is move-only";
          else
            why = part.empty() ? "a unique reference, a 'Str' or a task is "
                                 "move-only"
                               : "it holds move-only " + part;
        } else if (tr->Trait->IsBuiltin &&
                   tr->Trait->Decl->getName() == names::kTraitSendable) {
          noteArchetypeSend(loc, args[i],
                            "for '" + displayName(name) + "', which needs it");
          why = notSendableReason(args[i]);
        }
        error(loc, "'" + typeName(args[i]) + "' does not implement trait '" +
                       traitRefName(*tr) + "', which '" + displayName(name) +
                       "' requires of '" + *params[i] + "'" +
                       (why.empty() ? "" : ": " + why));
        ok = false;
      }
    }
  }
  return ok;
}

bool Sema::checkPendingBounds() {
  TraitImplsKnown = true;
  bool ok = true;
  // The checks here are made now, whatever they ask of: one made while
  // another runs waits its turn in a list of its own.
  std::vector<PendingBoundCheck> pending =
      std::exchange(PendingBoundChecks, {});
  const bool saved = std::exchange(CheckingPendingBounds, true);
  for (auto &pc : pending) {
    const std::string instName = instanceNameOf(pc.Template, pc.Name, pc.Args);
    // Asked for in an instantiation whose bounds failed: one a check made
    // at the request would not have made (KF-6).
    if (std::any_of(pc.Frames.begin(), pc.Frames.end(),
                    [&](const InstantiationFrame &f) {
                      return FailedBoundInstances.count(f.Name) != 0;
                    })) {
      FailedBoundInstances.insert(instName);
      ++SuppressedFollowOns;
      ok = false;
      continue;
    }
    // Checked as where it was asked for: in that module's file, under the
    // instantiations in progress there.
    std::vector<InstantiationFrame> savedStack =
        std::exchange(InstantiationStack, std::move(pc.Frames));
    {
      OriginSource inOrigin(*this, pc.Origin);
      if (!checkBounds(pc.Template, pc.Name, *pc.Params, *pc.Bounds, pc.Args,
                       pc.Loc)) {
        FailedBoundInstances.insert(instName);
        ok = false;
      }
    }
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
    // This module's own use, or one in a chain of the other module's
    // templates too deep for its request to be on the stack.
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
