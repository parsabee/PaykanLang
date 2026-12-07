// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Semantic analysis: `type` declarations (docs/language/21-types.md).
//
// `type Fd = int;` names a type.  An alias is transparent: a use of its
// name is its definition, wherever a type's name is written (an annotation,
// a type argument, a constructor or static call, an enum's path, an `impl`
// block, a superclass), so `Fd` and `int` are one type and every message
// spells the definition.  A generic alias, `type Pair<T> = (T, T);`, is its
// definition with each use's type arguments put in for its parameters, its
// bounds checked at the declaration (what the definition's own templates
// ask of a parameter) and at each use.
//
// A definition may carry a form at its top (`shared`, `atomic shared`,
// `mutex`, `atomic`), which a use puts in the place's qualifier slot as the
// written form would be (TypeAliasInfo::Top, giveAliasForm, marked
// FromAlias so that `mutable` joins it: joinAliasForm); it carries no
// writes there (`mutable`, `shared mutable`; a borrow is the parser's
// error), though a part may (`cl::List<shared mutable Node>`).  It names
// no `type` that names it back and uses each of its type parameters.  An
// `is` list is a claim, checked once what each type implements is known.

#include "Names.h"
#include "Sema.h"
#include "SemaInternal.h"

#include <algorithm>
#include <functional>
#include <unordered_map>

namespace paykan {
namespace sema {

namespace {

/// The names @p t is written with: a class type stub's name (a class, a
/// struct, an enum, an alias or a type parameter), a generic type's
/// template, in every part.
void writtenNames(const ast::Type *t, std::vector<std::string> &out) {
  if (!t || ast::isa<ast::StructType>(t))
    return;
  const auto all = [&](const std::vector<ast::Type *> &parts) {
    for (const ast::Type *p : parts)
      writtenNames(p, out);
  };
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(t)) {
    out.push_back(ct->getName());
  } else if (const auto *gt = ast::dyn_cast<ast::GenericType>(t)) {
    out.push_back(gt->getName());
    all(gt->getArgs());
  } else if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(t)) {
    writtenNames(qt->getInnerType(), out);
  } else if (const auto *at = ast::dyn_cast<ast::AtomicType>(t)) {
    writtenNames(at->getInnerType(), out);
  } else if (const auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
    writtenNames(ot->getInnerType(), out);
  } else if (const auto *ar = ast::dyn_cast<ast::ArrayType>(t)) {
    writtenNames(ar->getElementType(), out);
  } else if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(t)) {
    writtenNames(ft->getElementType(), out);
  } else if (const auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
    all(tt->getElementTypes());
  } else if (const auto *fn = ast::dyn_cast<ast::FunctionType>(t)) {
    all(fn->getParamTypes());
    writtenNames(fn->getReturnType(), out);
  } else if (const auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
    writtenNames(rt->getSuccessType(), out);
    all(rt->getErrorTypes());
  } else if (const auto *es = ast::dyn_cast<ast::ErrorSetType>(t)) {
    all(es->getMembers());
  }
}

/// How many types @p t is spelled with, each part counted at every place it
/// is written, up to @p cap: the size of the type a chain of `type`s that
/// each name the one before more than once makes, which grows as 2^n or
/// 3^n while its parts are shared.  @p memo holds the counts of the parts
/// already walked, so the walk visits each shared part once.
size_t partCount(const ast::Type *t,
                 std::unordered_map<const ast::Type *, size_t> &memo,
                 size_t cap) {
  if (!t || ast::isa<ast::StructType>(t))
    return 1;
  if (auto it = memo.find(t); it != memo.end())
    return it->second;
  size_t n = 1;
  const auto add = [&](const ast::Type *p) {
    n = std::min(cap, n + partCount(p, memo, cap));
  };
  if (const auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
    for (const ast::Type *p : tt->getElementTypes())
      add(p);
  } else if (const auto *ar = ast::dyn_cast<ast::ArrayType>(t)) {
    add(ar->getElementType());
  } else if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(t)) {
    add(ft->getElementType());
  } else if (const auto *sl = ast::dyn_cast<ast::SliceType>(t)) {
    add(sl->getElementType());
  } else if (const auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
    add(ot->getInnerType());
  } else if (const auto *at = ast::dyn_cast<ast::AtomicType>(t)) {
    add(at->getInnerType());
  } else if (const auto *tk = ast::dyn_cast<ast::TaskType>(t)) {
    add(tk->getInnerType());
  } else if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(t)) {
    add(qt->getInnerType());
  } else if (const auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
    add(rt->getSuccessType());
    for (const ast::Type *p : rt->getErrorTypes())
      add(p);
  } else if (const auto *es = ast::dyn_cast<ast::ErrorSetType>(t)) {
    for (const ast::Type *p : es->getMembers())
      add(p);
  } else if (const auto *fn = ast::dyn_cast<ast::FunctionType>(t)) {
    for (const ast::Type *p : fn->getParamTypes())
      add(p);
    add(fn->getReturnType());
  } else if (const auto *gt = ast::dyn_cast<ast::GenericType>(t)) {
    for (const ast::Type *p : gt->getArgs())
      add(p);
  }
  memo[t] = n;
  return n;
}

/// What @p t is, in a claim's message: "struct 'Point' is not ...".
const char *claimedKind(const ast::Type *t) {
  if (ast::isa<ast::StructType>(t))
    return "struct";
  if (ast::isa<ast::ClassType>(t))
    return "class";
  if (ast::isa<ast::EnumType>(t))
    return "enum";
  if (ast::isa<ast::ErrorSetType>(t))
    return "error set value";
  if (ast::isa<ast::FallibleType>(t))
    return "result";
  return "type";
}

/// Whether @p q adds the writes: `mutable` or `shared mutable` (a `mutex`
/// is written in its `lock` blocks, not through the type's name).
bool addsWrites(ast::Qualifier q) {
  return q.Mutable && q.Form != ast::QualForm::Mutex;
}

/// What @p t holds at its top through a result's value (`shared X ! E`
/// holds `shared X`), where a qualifier on the result goes; @p t itself
/// when it is no result.
const ast::Type *valueOf(const ast::Type *t) {
  while (const auto *rt = t ? ast::dyn_cast<ast::FallibleType>(t) : nullptr)
    t = rt->getSuccessType();
  return t;
}

/// @p t without the writes at its top (`mutable X` is `X`, `shared mutable
/// X` is `shared X`, through a result's value), as a declaration writes it.
ast::Type *withoutWrites(ast::ASTContext &ctx, ast::Type *t) {
  if (auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
    auto *bare = ctx.make<ast::FallibleType>(
        rt->getLocation(), withoutWrites(ctx, rt->getSuccessType()),
        rt->getErrorTypes());
    for (const std::string *m : rt->getParamMembers())
      bare->addParamMember(m);
    return bare;
  }
  auto *qt = ast::dyn_cast<ast::QualifiedType>(t);
  if (!qt || !qt->getInnerType())
    return t;
  ast::Qualifier q = qt->getQualifier();
  if (!q.Mutable || q.Form == ast::QualForm::Mutex)
    return t;
  if (q.Form == ast::QualForm::Unique)
    return qt->getInnerType();
  q.Mutable = false;
  return ctx.make<ast::QualifiedType>(qt->getLocation(), q, qt->getInnerType());
}

/// The qualifier @p t is written with at its top (`shared Node`, `mutable
/// (int, int)`, `atomic int`), or null: a qualifier inside a part (a type
/// argument's, an element's, a parameter's) belongs to that part's type.
/// `shared Node[2]` is an array of `shared Node`s (the elements'
/// qualifier), resolved to see.  @p q is the qualifier (the bare form for
/// `atomic`) and @p inner the type under it.
const ast::Type *topQualifier(const ast::Type *t, ast::Qualifier &q,
                              const ast::Type *&inner) {
  if (const auto *at = ast::dyn_cast<ast::AtomicType>(t)) {
    q = {};
    inner = at->getInnerType();
    return t;
  }
  const auto *qt = ast::dyn_cast<ast::QualifiedType>(t);
  if (!qt || qt->getQualifier().isUnique())
    return nullptr;
  const ast::Type *under = qt->getInnerType();
  while (const auto *ot =
             under ? ast::dyn_cast<ast::OptionalType>(under) : nullptr)
    under = ot->getInnerType();
  if (qt->getQualifier().Form == ast::QualForm::Shared && under &&
      (ast::isa<ast::ArrayType>(under) || ast::isa<ast::FixedArrayType>(under)))
    return nullptr;
  q = qt->getQualifier();
  inner = qt->getInnerType();
  return t;
}

/// The error for `type` @p name whose definition adds the writes at its
/// top (`type M = mutable Node;`): the definition without them (@p bare,
/// its form kept: `shared Node` for `shared mutable Node`), and `mutable`
/// where it is used.  @p params is a generic one's parameter list as it
/// declares it.
std::string topWritesError(const std::string &name, const std::string &bare,
                           const std::string &params = "") {
  return "type '" + name + "' carries no writes at its top: write 'type " +
         name + params + " = " + bare + ";', and 'mutable " + name +
         (params.empty() ? "" : "<...>") + "' where the writes are wanted";
}

/// topWritesError for a definition that is a result: the writes go on its
/// value, so the result is written out where they are wanted (@p written,
/// when it is known).
std::string resultTopWritesError(const std::string &name,
                                 const std::string &bare,
                                 const std::string &params,
                                 const std::string &written) {
  return "type '" + name + "' carries no writes at its top: write 'type " +
         name + params + " = " + bare +
         ";', and the result with 'mutable' on its value where the writes "
         "are wanted" +
         (written.empty() ? "" : " ('" + written + "')");
}

/// The type parameter lists of @p td as a declaration writes them, with
/// @p added appended to parameter @p at's bounds: `<K is Hashable, V>`.
std::string paramListWith(const ast::TypeDecl *td, size_t at,
                          const std::string &added) {
  std::string s = "<";
  const auto &params = td->getTypeParams();
  const auto &bounds = td->getTypeParamBounds();
  for (size_t i = 0; i < params.size(); ++i) {
    if (i)
      s += ", ";
    s += *params[i];
    std::vector<std::string> traits;
    if (i < bounds.size())
      for (const ast::Type *b : bounds[i])
        traits.push_back(ast::typeName(const_cast<ast::Type *>(b)));
    if (i == at)
      traits.push_back(added);
    for (size_t k = 0; k < traits.size(); ++k)
      s += (k ? " & " : " is ") + traits[k];
  }
  return s + ">";
}

} // namespace

// -- Declaration

bool Sema::declareTypeAliases(ast::TranslationUnit *tu) {
  bool ok = true;
  for (ast::TypeDecl *td : tu->getTypeDecls()) {
    const std::string &name = td->getName();
    // A builtin type's name is the type wherever it is written.
    if (ast::Type *named = Ctx.lookupType(name);
        named && ast::isa<ast::BuiltinType>(named)) {
      error(td->getLocation(),
            "'" + name + "' is a builtin type and cannot be redeclared");
      ok = false;
      continue;
    }
    // Members joined with `|`: a named error set (docs/language/
    // 20-errors.md), resolved as the error sets are.
    if (td->isErrorSet()) {
      if (td->isGeneric()) {
        error(td->getLocation(),
              "error set '" + name +
                  "' has type parameters: a 'type' joined with '|' cannot be "
                  "generic yet; name each member's type");
        ok = false;
        continue;
      }
      // A member is a type, as a result's error is (a type argument in it
      // may have a form of its own).
      bool plain = true;
      for (ast::Type *m : td->getMembers()) {
        const auto *q = ast::dyn_cast<ast::QualifiedType>(m);
        const auto *a = ast::dyn_cast<ast::AtomicType>(m);
        if (!q && !a)
          continue;
        error(m->getLocation().isValid() ? m->getLocation() : td->getLocation(),
              "'" + typeName(m) + "' in error set '" + name +
                  "' carries a qualifier: a member is an error type, "
                  "without one (write '" +
                  typeName(q ? q->getInnerType() : a->getInnerType()) + "')");
        plain = false;
      }
      if (!plain) {
        ok = false;
        continue;
      }
      if (!checkDeclNameAvailable(name, td->getLocation(),
                                  DeclKind::ErrorSet)) {
        ok = false;
        continue;
      }
      ErrorSets[name].Decl = td;
      continue;
    }
    if (!checkDeclNameAvailable(name, td->getLocation(), DeclKind::Type)) {
      ok = false;
      continue;
    }
    TypeAliases[name].Decl = td;
  }
  // A `type` that names itself, directly or through other `type`s (a
  // struct or a class in between breaks the chain: what they hold is their
  // own).  Each declaration is looked into once.
  StringMap<uint8_t> color; // 0 = white, 1 = on the path, 2 = done
  std::vector<std::string> path;
  // A named set's members are in the walk too: a set may name a `type`
  // that names it back.
  const auto declOf = [&](const std::string &n) -> const ast::TypeDecl * {
    if (auto it = TypeAliases.find(n);
        it != TypeAliases.end() && !it->second.Origin)
      return it->second.Decl;
    if (auto it = ErrorSets.find(n); it != ErrorSets.end())
      return it->second.Decl;
    return nullptr;
  };
  const auto failed = [&](const std::string &n) {
    if (auto it = TypeAliases.find(n); it != TypeAliases.end())
      return it->second.St == TypeAliasInfo::State::Failed;
    return ErrorSets[n].St == ErrorSetInfo::State::Failed;
  };
  const auto fail = [&](const std::string &n) {
    if (auto it = TypeAliases.find(n); it != TypeAliases.end())
      it->second.St = TypeAliasInfo::State::Failed;
    else
      ErrorSets[n].St = ErrorSetInfo::State::Failed;
  };
  std::function<void(const std::string &)> visit = [&](const std::string &n) {
    const ast::TypeDecl *decl = declOf(n);
    if (!decl)
      return;
    uint8_t &c = color[n];
    if (c == 2)
      return;
    if (c == 1) {
      // The cycle: from the first visit of `n` to here.
      size_t start = path.size();
      while (start > 0 && path[start - 1] != n)
        --start;
      --start;
      std::string through;
      for (size_t i = start + 1; i < path.size(); ++i)
        through += (through.empty() ? " through '" : ", '") + path[i] + "'";
      if (!failed(path[start])) {
        error(declOf(path[start])->getLocation(),
              "'" + path[start] + "' names itself" + through +
                  ": a 'type' is its definition; recursion goes through a "
                  "struct or a class");
        ok = false;
      }
      for (size_t i = start; i < path.size(); ++i)
        fail(path[i]);
      return;
    }
    c = 1;
    path.push_back(n);
    std::vector<std::string> named;
    for (const ast::Type *m : decl->getMembers())
      writtenNames(m, named);
    const auto &params = decl->getTypeParams();
    for (const std::string &next : named)
      if (std::none_of(params.begin(), params.end(),
                       [&](const std::string *p) { return *p == next; }))
        visit(next);
    path.pop_back();
    color[n] = 2;
    if (TypeAliases.count(n))
      TypeAliasOrder.push_back(n);
  };
  for (ast::TypeDecl *td : tu->getTypeDecls())
    if (declOf(td->getName()) == td)
      visit(td->getName());
  return ok;
}

bool Sema::rewriteAliasedTypeNames(ast::TranslationUnit *tu) {
  bool ok = true;
  // `impl Fd { ... }`, `impl T for Fd;`: the block of the type `Fd` is.
  std::vector<ast::ImplDecl *> kept;
  for (ast::ImplDecl *im : tu->getImplDecls()) {
    const std::string &name = im->getTypeName();
    if (!isTypeAliasName(name)) {
      kept.push_back(im);
      continue;
    }
    const std::string target = aliasedName(name);
    if (!target.empty()) {
      im->setTypeName(Ctx.intern(target));
      kept.push_back(im);
      continue;
    }
    const TypeAliasInfo &info = TypeAliases[name];
    if (std::string spelled, plain; info.St != TypeAliasInfo::State::Failed &&
                                    aliasForm(info, spelled, plain)) {
      // (`impl SN` for `type SN = shared Node;`: a block is the class's,
      // whatever form a place holds it in.)
      std::string msg = "'impl' for type '" + name;
      msg += "', which is '" + spelled;
      msg += "': an 'impl' block names the class or the struct ('impl " +
             plain + "')";
      error(im->getLocation(), msg);
    } else if (info.St != TypeAliasInfo::State::Failed) {
      const ast::TypeDecl *td = info.Decl;
      if (td && td->isGeneric()) {
        std::string msg = "'impl' for generic type '" + name +
                          "': an 'impl' block names a class or a struct ('";
        msg += typeName(td->getDefinition());
        msg += "' is what '" + name + "' stands for)";
        error(im->getLocation(), msg);
      } else {
        const ast::Type *def = info.Canonical
                                   ? info.Canonical
                                   : (td ? td->getDefinition() : nullptr);
        const std::string stands =
            def ? typeName(const_cast<ast::Type *>(def)) : name;
        // An instance of a generic type is its template's blocks'.
        const bool instance =
            (td && ast::isa<ast::GenericType>(td->getDefinition())) ||
            (def &&
             (ast::isa<ast::StructType>(def) ||
              ast::isa<ast::ClassType>(def)) &&
             stands.find('<') != std::string::npos);
        std::string msg = "'impl' for type '" + name + "', which is '";
        msg += stands;
        msg += instance ? "': an 'impl' block names a class or a struct, not "
                          "an instance of a generic one"
                        : "': an 'impl' block is a class's or a struct's";
        error(im->getLocation(), msg);
      }
    }
    ok = false;
  }
  if (kept.size() != tu->getImplDecls().size())
    tu->setImplDecls(std::move(kept));
  // `class D extn Alias`: the class `Alias` is.
  auto superOf = [&](ast::ClassDecl *cd) {
    if (!cd->hasSuperClass() || !isTypeAliasName(cd->getSuperClassName()))
      return;
    const std::string target = aliasedName(cd->getSuperClassName());
    if (!target.empty())
      cd->setSuperClassName(Ctx.intern(target));
  };
  for (ast::ClassDecl *cd : tu->getClassDecls())
    superOf(cd);
  for (ast::ClassDecl *cd : tu->getGenericClassDecls())
    superOf(cd);
  return ok;
}

const Sema::TypeAliasInfo *Sema::resolveTypeAlias(const std::string &name) {
  auto it = TypeAliases.find(name);
  if (it == TypeAliases.end())
    return nullptr;
  TypeAliasInfo &info = it->second;
  switch (info.St) {
  case TypeAliasInfo::State::Done:
    return &info;
  case TypeAliasInfo::State::Failed:
    ++SuppressedFollowOns;
    return &info;
  case TypeAliasInfo::State::InProgress:
    // (declareTypeAliases reports a chain back to itself first.)
    error(info.Decl->getLocation(),
          "'" + name +
              "' names itself: a 'type' is its definition; recursion goes "
              "through a struct or a class");
    info.St = TypeAliasInfo::State::Failed;
    return &info;
  case TypeAliasInfo::State::Pending:
    break;
  }
  info.St = TypeAliasInfo::State::InProgress;
  const ast::TypeDecl *td = info.Decl;
  const ast::SourceLocation loc = td->getLocation();
  const auto fail = [&] {
    info.St = TypeAliasInfo::State::Failed;
    return &info;
  };
  ast::Type *def = td->getDefinition();
  // A form at its top (`shared`, `atomic shared`, `mutex`, `atomic`) is
  // how the object is held, and each place that names the alias takes it;
  // the writes are not: `mutable` is written where the alias is used, so a
  // signature never hides a write.  One inside a part (`cl::List<shared
  // mutable Node>`) is the part's type's.  (One that is not generic is
  // resolved first: a qualifier that does not apply to its type, `shared
  // Point` of a struct, is that error.)
  const std::string params =
      td->isGeneric() ? paramListWith(td, td->getTypeParams().size(), "") : "";
  ast::Qualifier tq;
  const ast::Type *under = nullptr;
  if (td->isGeneric() && topQualifier(valueOf(def), tq, under)) {
    if (!under) { // `type G<T> = shared;`
      error(loc, "'" + std::string(tq.spelling()) + "' needs a type here ('" +
                     tq.spelling() +
                     " T'); only a variable declaration "
                     "infers it");
      return fail();
    }
    if (addsWrites(tq)) {
      ast::Type *bare = withoutWrites(Ctx, def);
      error(loc,
            ast::isa<ast::FallibleType>(def)
                ? resultTopWritesError(name, ast::typeName(bare), params, "")
                : topWritesError(name, ast::typeName(bare), params));
      return fail();
    }
  }
  // Nor through another generic `type` that puts its argument at its top
  // (`type W<X> = Id<mutable X>;`): said once here, not at each use.
  if (bool viaResult = false; !info.Origin)
    if (ast::Type *bare = withoutLiftedWrites(def, viaResult)) {
      error(loc, viaResult ? resultTopWritesError(name, ast::typeName(bare),
                                                  params, "")
                           : topWritesError(name, ast::typeName(bare), params));
      return fail();
    }
  const std::string what = "type '" + name + "'";
  if (td->isGeneric()) {
    if (info.Origin) {
      // Checked in its own module.
      info.St = TypeAliasInfo::State::Done;
      return &info;
    }
    // A parameter the definition does not use would mean nothing.
    StringSet params;
    std::vector<std::string> named;
    for (const ast::Type *m : td->getMembers())
      writtenNames(m, named);
    StringSet seen;
    for (const std::string *p : td->getTypeParams()) {
      if (!seen.insert(*p).second) {
        error(loc,
              "duplicate type parameter '" + *p + "' in type '" + name + "'");
        return fail();
      }
      if (Ctx.lookupType(*p) || isTypeAliasName(*p) ||
          LocalClassNames.count(*p) || ClassTemplates.count(*p) ||
          StructTemplates.count(*p) || EnumTemplates.count(*p) ||
          Ctx.lookupStructType(*p) || Ctx.lookupEnumType(*p)) {
        error(loc, "type parameter '" + *p + "' of type '" + name +
                       "' shadows a type of the same name");
        return fail();
      }
      if (std::find(named.begin(), named.end(), *p) == named.end()) {
        error(loc, "type parameter '" + *p + "' of type '" + name +
                       "' is not used in its definition '" +
                       ast::typeName(def) +
                       "': a 'type' is its definition, so the parameter "
                       "would mean nothing");
        return fail();
      }
      params.insert(*p);
    }
    // What the definition's templates ask of a parameter given as one of
    // their arguments, the parameter's own bounds must say.
    bool ok = true;
    std::function<void(const ast::Type *)> asks = [&](const ast::Type *t) {
      if (!ok || !t)
        return;
      if (const auto *gt = ast::dyn_cast<ast::GenericType>(t)) {
        const std::vector<const std::string *> *tparams = nullptr;
        const ast::TypeParamBounds *tbounds = nullptr;
        if (auto s = StructTemplates.find(gt->getName());
            s != StructTemplates.end()) {
          tparams = &s->second->getTypeParams();
          tbounds = &s->second->getTypeParamBounds();
        } else if (auto e = EnumTemplates.find(gt->getName());
                   e != EnumTemplates.end()) {
          tparams = &e->second->getTypeParams();
          tbounds = &e->second->getTypeParamBounds();
        } else if (auto c = ClassTemplates.find(gt->getName());
                   c != ClassTemplates.end()) {
          tparams = &c->second->getTypeParams();
          tbounds = &c->second->getTypeParamBounds();
        } else if (auto a = TypeAliases.find(gt->getName());
                   a != TypeAliases.end() && a->second.Decl) {
          tparams = &a->second.Decl->getTypeParams();
          tbounds = &a->second.Decl->getTypeParamBounds();
        }
        if (tparams && tbounds) {
          StringSet theirs;
          for (const std::string *p : *tparams)
            theirs.insert(*p);
          for (size_t i = 0; i < gt->getNumArgs() && i < tbounds->size(); ++i) {
            const auto *arg = ast::dyn_cast<ast::ClassType>(gt->getArgs()[i]);
            if (!arg || !params.count(arg->getName()))
              continue;
            const auto &mine = td->getTypeParams();
            const size_t at =
                static_cast<size_t>(std::find_if(mine.begin(), mine.end(),
                                                 [&](const std::string *p) {
                                                   return *p == arg->getName();
                                                 }) -
                                    mine.begin());
            for (const ast::Type *b : (*tbounds)[i]) {
              // A bound that names the template's own parameters is what
              // each use's arguments make it.
              std::vector<std::string> inBound;
              writtenNames(b, inBound);
              if (std::any_of(inBound.begin(), inBound.end(),
                              [&](const std::string &n) {
                                return theirs.count(n) != 0;
                              }))
                continue;
              const std::string wanted =
                  ast::typeName(const_cast<ast::Type *>(b));
              const auto &have = td->getTypeParamBounds();
              const bool met =
                  at < have.size() &&
                  std::any_of(
                      have[at].begin(), have[at].end(),
                      [&](const ast::Type *h) {
                        return ast::typeName(const_cast<ast::Type *>(h)) ==
                               wanted;
                      });
              if (met)
                continue;
              error(loc,
                    unmetBoundError(arg->getName(), wanted, gt->getName(),
                                    *(*tparams)[i],
                                    "declare it 'type " + name +
                                        paramListWith(td, at, wanted) + " = " +
                                        ast::typeName(def) + ";'"));
              ok = false;
              return;
            }
          }
        }
        for (const ast::Type *a : gt->getArgs())
          asks(a);
        return;
      }
      std::vector<ast::Type *> parts;
      if (const auto *ot = ast::dyn_cast<ast::OptionalType>(t))
        parts.push_back(ot->getInnerType());
      else if (const auto *ar = ast::dyn_cast<ast::ArrayType>(t))
        parts.push_back(ar->getElementType());
      else if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(t))
        parts.push_back(ft->getElementType());
      else if (const auto *tt = ast::dyn_cast<ast::TupleType>(t);
               tt && !ast::isa<ast::StructType>(t))
        parts = tt->getElementTypes();
      else if (const auto *fn = ast::dyn_cast<ast::FunctionType>(t)) {
        parts = fn->getParamTypes();
        parts.push_back(fn->getReturnType());
      } else if (const auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
        parts = rt->getErrorTypes();
        parts.push_back(rt->getSuccessType());
      }
      for (const ast::Type *p : parts)
        asks(p);
    };
    asks(def);
    if (!ok)
      return fail();
    // The parts that name no parameter, resolved as each use resolves them.
    if (!checkBoundArgument(def, params, loc, TypeContext(what),
                            PartKind::AliasArgument,
                            {true, false, true, nullptr, 0}))
      return fail();
    // `mutable` on an element that names a parameter is an error for every
    // argument written out: `(mutable int, int)` is a value's, `(mutable
    // Node, int)` an element's (it is written as its variable is).  Said
    // once, here, with the definition without it.
    {
      std::vector<const ast::Type *> writes;
      // (Set: drop each such element's `mutable` instead, in a copy.)
      bool drop = false;
      std::function<void(const ast::Type *)> elements =
          [&](const ast::Type *t) {
            if (!t)
              return;
            const auto all = [&](const std::vector<ast::Type *> &parts) {
              for (const ast::Type *p : parts)
                elements(p);
            };
            if (const auto *tt = ast::dyn_cast<ast::TupleType>(t);
                tt && !ast::isa<ast::StructType>(t)) {
              for (size_t i = 0; i < tt->getArity(); ++i) {
                const ast::Type *e = tt->getElementType(i);
                // (`mutable X` or `mutable X?`; any other part under it,
                // `mutable X[]` or `mutable cl::List<X>`, is checked at each
                // use, as written out.)
                const auto *qt = ast::dyn_cast<ast::QualifiedType>(e);
                const ast::Type *in = qt ? qt->getInnerType() : nullptr;
                if (const auto *ot =
                        in ? ast::dyn_cast<ast::OptionalType>(in) : nullptr)
                  in = ot->getInnerType();
                const auto *ct =
                    in ? ast::dyn_cast<ast::ClassType>(in) : nullptr;
                if (!ct || !params.count(ct->getName()) ||
                    qt->getQualifier().form() !=
                        ast::Qualifier{ast::QualForm::Unique, true})
                  elements(e);
                else if (drop)
                  const_cast<ast::TupleType *>(tt)->setElementType(
                      i, qt->getInnerType());
                else
                  writes.push_back(e);
              }
            } else if (const auto *gt = ast::dyn_cast<ast::GenericType>(t)) {
              all(gt->getArgs());
            } else if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(t)) {
              elements(qt->getInnerType());
            } else if (const auto *at = ast::dyn_cast<ast::AtomicType>(t)) {
              elements(at->getInnerType());
            } else if (const auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
              elements(ot->getInnerType());
            } else if (const auto *ar = ast::dyn_cast<ast::ArrayType>(t)) {
              elements(ar->getElementType());
            } else if (const auto *fa = ast::dyn_cast<ast::FixedArrayType>(t)) {
              elements(fa->getElementType());
            } else if (const auto *fn = ast::dyn_cast<ast::FunctionType>(t)) {
              all(fn->getParamTypes());
              elements(fn->getReturnType());
            } else if (const auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
              elements(rt->getSuccessType());
              all(rt->getErrorTypes());
            }
          };
      elements(def);
      if (!writes.empty()) {
        // The advice: a copy of the definition, each such element without
        // its `mutable` (and nothing else: `((mutable X) -> int, mutable
        // X)` keeps its function type's).
        ast::Type *copy = ast::ASTCloner(Ctx, {}).cloneType(def);
        drop = true;
        elements(copy);
        const std::string advice = ast::typeName(copy);
        error(loc, "type '" + name + "' writes '" +
                       ast::typeName(const_cast<ast::Type *>(writes.front())) +
                       "' as an element, an error for every argument a use "
                       "writes: an "
                       "element takes no 'mutable' (it is written as its "
                       "variable is), and a value takes none at all; write "
                       "'type " +
                       name +
                       paramListWith(td, td->getTypeParams().size(), "") +
                       " = " + advice + ";'");
        return fail();
      }
    }
    // What an `is` list names is the same for every instance: a trait of
    // this module or a built-in one, each once, with as many arguments as
    // it takes.  Said here, even with no use; each instance's claim is
    // checked where it is made (an importer's by this module's trait).
    const auto &list = td->getTraits();
    const std::vector<bool> repeated =
        ast::repeatedEntries(Ctx, list, td->getTypeParams());
    for (size_t i = 0; i < list.size(); ++i) {
      ast::Type *entry = list[i];
      const ast::SourceLocation at =
          entry->getLocation().isValid() ? entry->getLocation() : loc;
      if (repeated[i]) {
        error(at, "type '" + name + "' lists '" + typeName(entry) +
                      "' twice: a trait is named once in an 'is' list");
        ok = false;
      } else if (!lookUpTrait(entry, at)) {
        ok = false;
      }
    }
    if (!ok)
      return fail();
    info.St = TypeAliasInfo::State::Done;
    return &info;
  }
  // Resolved as an annotation that takes every type: where each use is, the
  // canonical type is resolved again (expandTypeAlias).
  const TypeContext context(what);
  if (!enterTypeAlias(name, loc))
    return fail();
  FixedArrayAllowed = true;
  SliceAllowed = true;
  const size_t savedBase = std::exchange(PartBase, PartFrames.size());
  const ast::Qualifier savedQual = LastQualifier;
  ast::Type *canonical = resolveType(def, loc, context);
  // (`shared int[2]` is no array of references: the qualifier is the
  // whole definition's.)
  const ast::Qualifier top = LastQualifier;
  PartBase = savedBase;
  LastQualifier = savedQual;
  --TypeAliasDepth;
  if (info.St == TypeAliasInfo::State::Failed)
    return &info;
  if (!canonical)
    return fail();
  // The writes are written where it is used (`mutable SN`); a form is
  // given to each place that names it.
  if (addsWrites(top)) {
    ast::Qualifier kept = top.form();
    kept.Mutable = false;
    const std::string bare =
        (kept.isUnique() ? "" : std::string(kept.spelling()) + " ") +
        typeName(canonical);
    error(loc, ast::isa<ast::FallibleType>(canonical)
                   ? resultTopWritesError(name, bare, "",
                                          std::string(top.spelling()) + " " +
                                              typeName(canonical))
                   : topWritesError(name, bare));
    return fail();
  }
  info.Top = top.form();
  // A `type` names a type a value has (a function's result `void` is
  // written as it is).
  if (canonical == Ctx.getVoidTy()) {
    error(loc, "type '" + name +
                   "' names 'void', which no value has: a 'type' names a "
                   "type a variable can have");
    return fail();
  }
  if (!checkTypeAliasSize(name, canonical, loc))
    return fail();
  info.Canonical = canonical;
  info.St = TypeAliasInfo::State::Done;
  if (!td->getTraits().empty())
    noteTypeClaim({td, canonical, loc, {}});
  return &info;
}

bool Sema::resolveTypeAliases(ast::TranslationUnit *tu) {
  bool ok = true;
  // Each after the `type`s it names (declareTypeAliases), so resolving one
  // finds those done and goes no deeper.
  for (const std::string &name : TypeAliasOrder)
    if (TypeAliases[name].St == TypeAliasInfo::State::Pending)
      resolveTypeAlias(name);
  // What each generic one stands for, each after those it names, so each
  // walk goes one `type` deep.
  StringMap<std::string> privacy;
  for (const std::string &name : TypeAliasOrder)
    if (const TypeAliasInfo &info = TypeAliases[name];
        info.St == TypeAliasInfo::State::Done && !info.Origin && info.Decl &&
        info.Decl->isGeneric())
      privateTypeStoodFor(info.Decl, privacy);
  for (ast::TypeDecl *td : tu->getTypeDecls()) {
    auto it = TypeAliases.find(td->getName());
    if (it == TypeAliases.end() || it->second.Decl != td)
      continue; // its name was refused
    const TypeAliasInfo *info = resolveTypeAlias(td->getName());
    if (!info || info->St != TypeAliasInfo::State::Done) {
      ok = false;
      continue;
    }
    // A public `type` is a public surface: an importer names what it
    // names.
    if (isModuleOwnName(td->getName()))
      continue;
    const std::string priv = info->Canonical ? privateTypeIn(info->Canonical)
                                             : privateTypeStoodFor(td, privacy);
    if (!priv.empty()) {
      error(td->getLocation(), "type '" + td->getName() +
                                   "' is public but names the private type '" +
                                   priv +
                                   "'; make the type private or the named "
                                   "type public");
      ReportedPrivateMembers.insert(priv);
      ok = false;
    }
  }
  return ok;
}

std::string Sema::privateTypeStoodFor(const ast::TypeDecl *td,
                                      StringMap<std::string> &memo) {
  if (auto it = memo.find(td->getName()); it != memo.end())
    return it->second;
  memo[td->getName()]; // on the walk: a cycle was reported at declaration
  const auto &params = td->getTypeParams();
  const auto isParam = [&](const std::string &n) {
    return std::any_of(params.begin(), params.end(),
                       [&](const std::string *p) { return *p == n; });
  };
  // A name: a parameter stands for what a use gives, a `type` for what it
  // stands for, and any other type for itself.
  const auto byName = [&](const std::string &n) -> std::string {
    if (isParam(n) || n.find(names::kQualSep) != std::string::npos)
      return "";
    if (auto it = TypeAliases.find(n);
        it != TypeAliases.end() && !it->second.Origin && it->second.Decl) {
      if (it->second.Decl->isGeneric())
        return privateTypeStoodFor(it->second.Decl, memo);
      const TypeAliasInfo *info = resolveTypeAlias(n);
      return info && info->Canonical ? privateTypeIn(info->Canonical) : "";
    }
    return names::isModulePrivateName(n) ? n : "";
  };
  std::string found;
  const std::function<void(ast::Type *)> walk = [&](ast::Type *t) {
    if (!t || !found.empty())
      return;
    const auto all = [&](const std::vector<ast::Type *> &parts) {
      for (ast::Type *p : parts)
        walk(p);
    };
    if (const auto *ct = ast::dyn_cast<ast::ClassType>(t)) {
      found = byName(ct->getName());
    } else if (const auto *gt = ast::dyn_cast<ast::GenericType>(t)) {
      found = byName(gt->getName());
      all(gt->getArgs());
    } else if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(t)) {
      walk(qt->getInnerType());
    } else if (const auto *at = ast::dyn_cast<ast::AtomicType>(t)) {
      walk(at->getInnerType());
    } else if (const auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
      walk(ot->getInnerType());
    } else if (const auto *ar = ast::dyn_cast<ast::ArrayType>(t)) {
      walk(ar->getElementType());
    } else if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(t)) {
      walk(ft->getElementType());
    } else if (const auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
      all(tt->getElementTypes());
    } else if (const auto *fn = ast::dyn_cast<ast::FunctionType>(t)) {
      all(fn->getParamTypes());
      walk(fn->getReturnType());
    } else if (const auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
      walk(rt->getSuccessType());
      all(rt->getErrorTypes());
    } else if (const auto *es = ast::dyn_cast<ast::ErrorSetType>(t)) {
      all(es->getMembers());
    } else {
      found = privateTypeIn(t);
    }
  };
  walk(td->getDefinition());
  memo[td->getName()] = found;
  return found;
}

bool Sema::enterTypeAlias(const std::string &shown, ast::SourceLocation loc) {
  if (TypeAliasDepth < kMaxTypeAliasDepth) {
    ++TypeAliasDepth;
    return true;
  }
  if (TypeAliasDepthReported) {
    ++SuppressedFollowOns;
    return false;
  }
  TypeAliasDepthReported = true;
  error(loc, "type '" + shown + "' is reached through more than " +
                 std::to_string(kMaxTypeAliasDepth) +
                 " 'type's, each in the definition of the one before; "
                 "shorten the chain");
  return false;
}

bool Sema::checkTypeAliasSize(const std::string &shown, ast::Type *canonical,
                              ast::SourceLocation loc) {
  std::unordered_map<const ast::Type *, size_t> memo;
  const size_t cap = kMaxTypeAliasParts + 1;
  if (partCount(canonical, memo, cap) < cap)
    return true;
  error(loc, "type '" + shown + "' stands for a type of more than " +
                 std::to_string(kMaxTypeAliasParts) +
                 " parts: a 'type' that names another more than once grows "
                 "with each one; name the parts with a struct");
  return false;
}

// -- Uses

namespace {

/// Whether generic `type` @p td's definition writes a qualifier at its top,
/// through a result's value (`type S<X> = shared X;`, `shared X ! E`, or
/// `shared T[2]`, an array of references for a reference `T`): the
/// definition's own form.  Any other qualifier its instance has at its top
/// is an argument's, lifted through the definition (`X?` or `X ! E` with X
/// = `shared Node`, as `T?` lifts T's).
bool definitionWritesTopQualifier(const ast::TypeDecl *td) {
  const ast::Type *def = valueOf(td->getDefinition());
  if (ast::isa<ast::AtomicType>(def))
    return true;
  const auto *qt = ast::dyn_cast<ast::QualifiedType>(def);
  return qt && !qt->getQualifier().isUnique();
}

/// Whether type argument @p arg (resolved) carries a qualifier at its top,
/// a form or the writes (`shared Node`, `atomic int`).
bool qualifiedArgument(const ast::Type *arg) {
  if (ast::isa<ast::AtomicType>(arg))
    return true;
  const auto *q = ast::dyn_cast<ast::QualifiedType>(arg);
  return q && !q->getQualifier().isUnique();
}

/// The type argument a use writes with a qualifier at its top, among
/// @p args (resolved), each marked in @p written when the use writes its
/// qualifier (Sema::writesQualifier): `shared Node` in `Id<shared Node>`,
/// or `SN` for `type SN = shared Node;`.  With @p writes, one that adds
/// the writes (`Id<mutable Node>`).  -1 for none: a template's type
/// argument put in gives its qualifier, as `T` does.
int writtenTopArgument(const std::vector<bool> &written,
                       const std::vector<ast::Type *> &args,
                       bool writes = false) {
  for (size_t i = 0; i < written.size() && i < args.size(); ++i) {
    const ast::Type *a = args[i];
    if (!qualifiedArgument(a) || !written[i])
      continue;
    const auto *aq = ast::dyn_cast<ast::QualifiedType>(a);
    if (!writes || (aq && addsWrites(aq->getQualifier())))
      return static_cast<int>(i);
  }
  return -1;
}

} // namespace

ast::Type *Sema::expandTypeAlias(const std::string &name,
                                 const std::vector<ast::Type *> *args,
                                 ast::SourceLocation loc,
                                 const TypeContext &context,
                                 const TypeFlags &flags,
                                 const std::vector<ast::Type *> *written,
                                 ast::Qualifier *top, const ast::ASTNode *use) {
  const TypeAliasInfo *info = resolveTypeAlias(name);
  if (!info || info->St != TypeAliasInfo::State::Done)
    return nullptr;
  const ast::TypeDecl *td = info->Decl;
  ast::Type *canonical = info->Canonical;
  if (!td || !td->isGeneric()) {
    if (args) {
      error(loc, context.str() + " names type '" + name +
                     "', which is not generic and takes no type arguments "
                     "(write '" +
                     name + "')");
      return nullptr;
    }
  } else {
    const auto &params = td->getTypeParams();
    if (!args) {
      error(loc, context.str() + " names generic type '" + name +
                     "' without type arguments (write '" + name + "<...>')");
      return nullptr;
    }
    if (args->size() != params.size()) {
      error(loc, "type '" + name + "' takes " + std::to_string(params.size()) +
                     " type argument" + (params.size() == 1 ? "" : "s") +
                     ", got " + std::to_string(args->size()));
      return nullptr;
    }
    // Its arguments and bounds, as a generic struct's are checked at its
    // uses.  A `void` argument may land where `void` is allowed (a
    // function type's result, `Handler<void>`): the instance is checked.
    for (size_t i = 0; i < args->size(); ++i)
      if ((*args)[i] != Ctx.getVoidTy() &&
          !checkTypeArg(name, i, (*args)[i], loc))
        return nullptr;
    if (!checkBounds(td, name, params, td->getTypeParamBounds(), *args, loc))
      return nullptr;
    // The instance as messages spell it: `Pair<int>`, or `Pair<...>` for
    // arguments too long to read (a chain of `type`s each naming the one
    // before in its argument grows them).
    const auto spelled = [&] {
      std::string shown = name + "<";
      for (size_t i = 0; i < args->size(); ++i)
        shown += (i ? ", " : "") + typeName((*args)[i]);
      shown += ">";
      return shown.size() <= kMaxSpelledTypeAlias ? shown : name + "<...>";
    };
    // An optional written as the argument of a parameter the definition
    // writes `X?` of would be a nested optional, an error as `int??` is (a
    // template's `T?` of an optional T is that optional, and so is an
    // argument a template's type argument gives: it has no place).
    if (written)
      for (size_t i = 0; i < written->size() && i < params.size(); ++i) {
        ast::Type *a = (*args)[i];
        if (auto *q = ast::dyn_cast<ast::QualifiedType>(a))
          a = q->getInnerType();
        if (!a || !ast::isa<ast::OptionalType>(a) ||
            !(*written)[i]->getLocation().isValid() ||
            !underOptional(td->getDefinition(), *params[i], LiftMemo, 0))
          continue;
        error(loc, context.str() + " has nested optional type '" + typeName(a) +
                       "?', which is not supported");
        return nullptr;
      }
    // An argument a template's type argument gives (`MF<T>`, with T =
    // `int`): the template rule is its (`mutable T` of a value is T).
    const auto givenByTemplate = [&](size_t i) {
      auto it = use ? WrittenTypeArgs.find(use) : WrittenTypeArgs.end();
      return it != WrittenTypeArgs.end() && i < it->second.Params.size() &&
             it->second.Params[i] != 0;
    };
    std::vector<unsigned> lands(params.size(), 0);
    for (size_t i = 0; i < params.size(); ++i) {
      ast::Qualifier on;
      bool cell = false;
      lands[i] = paramLandings(td->getDefinition(), *params[i], 0, on, cell,
                               LiftMemo, 0);
    }
    // A frozen object a template's type argument gives, lent by a function
    // type's `view`, is the template's `(view T) -> int`: the function type
    // takes no 'atomic shared' yet (a written `F<AS>` is `view AS`).
    for (size_t i = 0; i < params.size() && i < args->size(); ++i)
      if (const auto *q = ast::dyn_cast<ast::QualifiedType>((*args)[i]);
          q && q->getQualifier().Form == ast::QualForm::AtomicShared &&
          givenByTemplate(i) && (lands[i] & LandsInView) &&
          !checkPartQualifier(q->getQualifier().form(), PartKind::FunctionPart,
                              loc))
        return nullptr;
    // Whether a template writes argument @p i as its type parameter `T`
    // or `T?` (directly, or through a generic `type` that puts its argument
    // at its top: `Id<T>`), by the original @p w and its copy @p c (where
    // `T` became what the template's type argument gives).  Only there is
    // `mutable T` of a value `T` the template's `T`; `MF<(T, int)>` writes
    // `mutable (T, int)`, a value's error for every `T`.
    std::function<bool(const ast::Type *, const ast::Type *, size_t)>
        writesParam = [&](const ast::Type *w, const ast::Type *c,
                          size_t depth) {
          if (!w || !c || depth > kMaxTypeAliasDepth)
            return false;
          if (const auto *wc = ast::dyn_cast<ast::ClassType>(w)) {
            const auto *cc = ast::dyn_cast<ast::ClassType>(c);
            return !cc || cc->getName() != wc->getName();
          }
          const auto *wo = ast::dyn_cast<ast::OptionalType>(w);
          const auto *co = ast::dyn_cast<ast::OptionalType>(c);
          if (wo || co)
            return wo && co &&
                   writesParam(wo->getInnerType(), co->getInnerType(),
                               depth + 1);
          const auto *wg = ast::dyn_cast<ast::GenericType>(w);
          const auto *cg = ast::dyn_cast<ast::GenericType>(c);
          auto it = wg && cg && wg->getName() == cg->getName()
                        ? TypeAliases.find(wg->getName())
                        : TypeAliases.end();
          if (it == TypeAliases.end() || !it->second.Decl ||
              !it->second.Decl->isGeneric())
            return false;
          const auto &ps = it->second.Decl->getTypeParams();
          for (size_t k = 0;
               k < ps.size() && k < wg->getNumArgs() && k < cg->getNumArgs();
               ++k)
            if (liftsToTop(it->second.Decl->getDefinition(), *ps[k], LiftMemo,
                           depth + 1) == 1 &&
                writesParam(wg->getArgs()[k], cg->getArgs()[k], depth + 1))
              return true;
          return false;
        };
    const auto templatesOwn = [&](size_t i) {
      auto it = use ? WrittenTypeArgs.find(use) : WrittenTypeArgs.end();
      return it != WrittenTypeArgs.end() && it->second.Original &&
             i < it->second.Original->size() && i < written->size() &&
             writesParam((*it->second.Original)[i], (*written)[i], 0);
    };
    // A value a use writes where the definition writes `mutable X` is the
    // error written out (`MF<int>` for `type MF<X> = (mutable X) -> int;`
    // is `(mutable int) -> int`).  (One inside another generic `type`'s
    // instance was checked where that one is used.)
    if (written && AliasInstanceDepth == 0)
      for (size_t i = 0; i < written->size() && i < args->size(); ++i) {
        ast::Type *a = (*args)[i];
        if ((givenByTemplate(i) && templatesOwn(i)) ||
            !(lands[i] & LandsUnderWrites) || ast::isRefType(a) ||
            ast::isa<ast::AtomicType>(a) || ast::isa<ast::QualifiedType>(a) ||
            a == Ctx.getVoidTy())
          continue;
        // (`mutable X?` writes on `int?`.)
        if (!ast::isa<ast::OptionalType>(a) &&
            writesOnOptional(td->getDefinition(), *params[i]))
          a = Ctx.make<ast::OptionalType>(loc, a);
        if (!checkQualifierApplies({ast::QualForm::Unique, true}, a, loc))
          return nullptr;
      }
    ast::Qualifier argTop;
    TypeAliasInfo &mut = TypeAliases[name];
    if (auto it = mut.Instances.find(*args); it != mut.Instances.end()) {
      canonical = it->second;
      if (auto t = mut.InstanceTops.find(*args); t != mut.InstanceTops.end())
        argTop = t->second;
    } else {
      Subst subst;
      for (size_t i = 0; i < params.size(); ++i)
        subst[*params[i]] = (*args)[i];
      ast::Type *copy =
          ast::ASTCloner(Ctx, subst, nullptr, info->Origin != nullptr)
              .cloneType(td->getDefinition());
      // An argument too large to spell is the growth a chain of them makes.
      for (ast::Type *a : *args)
        if (!checkTypeAliasSize(name + "<...>", a, loc))
          return nullptr;
      const std::string shown = spelled();
      const TypeContext what("type '" + shown + "'");
      // (Marked while it is made: a use inside it is the recursion
      // declareTypeAliases reports.)
      mut.Instances[*args] = nullptr;
      if (!enterTypeAlias(shown, loc))
        return nullptr;
      const size_t savedBase = std::exchange(PartBase, PartFrames.size());
      const ast::Qualifier savedQual = LastQualifier;
      FixedArrayAllowed = true;
      SliceAllowed = true;
      ++AliasInstanceDepth;
      canonical = resolveType(copy, loc, what);
      --AliasInstanceDepth;
      const ast::Qualifier made = LastQualifier;
      --TypeAliasDepth;
      PartBase = savedBase;
      LastQualifier = savedQual;
      if (canonical && !made.isUnique()) {
        // A qualifier at the instance's top is the definition's form
        // (`type S<X> = shared X;`, or one a written argument lifts through
        // another generic `type`: `type W<X> = Id<shared X>;`), the
        // `type`'s own, or an argument's (`Id<T>`, `Opt<T>` for `X?`, with
        // T = `shared Node`), passed on as `T` itself would be.
        argTop = made.form();
        argTop.FromAlias = made.FromAlias || definitionWritesTopQualifier(td);
      }
      // A `type` names a type a value has (`type V = void;` is refused
      // the same way).
      if (canonical == Ctx.getVoidTy()) {
        error(loc, "type '" + shown +
                       "' names 'void', which no value has: a 'type' names "
                       "a type a variable can have");
        canonical = nullptr;
      }
      if (canonical && !checkTypeAliasSize(shown, canonical, loc))
        canonical = nullptr;
      TypeAliasInfo &done = TypeAliases[name];
      done.Instances[*args] = canonical;
      if (canonical && !argTop.isUnique())
        done.InstanceTops[*args] = argTop;
      if (!canonical)
        return nullptr;
      // (Another module's instance is claimed where it is made, as its
      // bounds are checked.)
      if (!td->getTraits().empty())
        noteTypeClaim({td, canonical, loc, subst});
    }
    if (!canonical) {
      ++SuppressedFollowOns;
      return nullptr;
    }
    // A qualifier a use writes on an argument is checked where the
    // definition puts it, as written out (`S<SN>` would be `shared shared
    // Node`); one a template's type argument gives passes on, as `T`'s.
    std::vector<bool> writes;
    if (written)
      for (const ast::Type *w : *written)
        writes.push_back(writesQualifier(w, LiftMemo, 0));
    if (written)
      for (size_t i = 0; i < written->size() && i < args->size(); ++i) {
        if (!qualifiedArgument((*args)[i]) || !writes[i])
          continue;
        const auto spell = [&](bool plain) {
          std::string shown = name + "<";
          for (size_t j = 0; j < written->size(); ++j) {
            ast::Type *a = (*written)[j];
            std::string one = ast::typeName(a);
            // (Spelled as this file names it: `m::Node`.)
            if (auto *q = ast::dyn_cast<ast::QualifiedType>(a);
                plain && j == i && q && q->getInnerType()) {
              one = ast::typeName(q->getInnerType());
            } else if (plain && j == i) {
              a = (*args)[j];
              if (auto *rq = ast::dyn_cast<ast::QualifiedType>(a))
                a = rq->getInnerType();
              if (auto *ct = ast::dyn_cast<ast::ClassType>(a))
                one = callableName(ct->getName());
              else if (auto *st = ast::dyn_cast<ast::StructType>(a))
                one = callableName(st->getName());
              else
                one = typeName(a);
            }
            shown += (j ? ", " : "") + one;
          }
          shown += ">";
          return shown.size() <= kMaxSpelledTypeAlias ? shown : name + "<...>";
        };
        if (!checkWrittenAliasArgument(td, i, (*args)[i], spell(false),
                                       spell(true), loc))
          return nullptr;
      }
    // A form a use writes on an argument that lands at the top
    // (`Id<shared Node>`) is the form written there; the writes are not
    // (`Id<mutable Node>`): they are written on the use (`mutable
    // Id<Node>`).
    if (written && !argTop.isUnique()) {
      if (int at = writtenTopArgument(writes, *args, /*writes=*/true);
          at >= 0) {
        // (The arguments as the use writes them: `m::Node`.)
        std::string bare = name + "<";
        for (size_t i = 0; i < args->size(); ++i) {
          std::string one = ast::typeName((*written)[i]);
          if (static_cast<int>(i) == at) {
            auto *q = ast::cast<ast::QualifiedType>((*args)[i]);
            ast::Qualifier kept = q->getQualifier().form();
            kept.Mutable = false;
            const std::string form =
                kept.isUnique() ? "" : std::string(kept.spelling()) + " ";
            if (auto *wq = ast::dyn_cast<ast::QualifiedType>((*written)[i]);
                wq && wq->getInnerType())
              one = form + ast::typeName(wq->getInnerType());
            else
              one = typeName(Ctx.getQualifiedType(kept, q->getInnerType()));
          }
          bare += (i ? ", " : "") + one;
        }
        bare += ">";
        // (A result takes the writes on its value, written as such.)
        if (ast::isa<ast::FallibleType>(canonical))
          bare = std::string(argTop.spelling()) + " " + typeName(canonical);
        else
          bare = "mutable " + bare;
        error(loc, "type '" + spelled() +
                       "' carries no writes at its top: write '" + bare +
                       "' where the writes are wanted");
        return nullptr;
      }
      if (writtenTopArgument(writes, *args) >= 0)
        argTop.FromAlias = true;
    }
    if (top)
      *top = argTop;
  }
  // Resolved again where the use is: a fixed-size array where one may be,
  // a slice where a borrow is (a resolved slice is taken as it is, so it
  // is checked here).
  if (auto *sl = ast::dyn_cast<ast::SliceType>(canonical); sl && !flags.Slice) {
    errorSliceHere(loc, typeName(canonical), sl->getElementType(), context,
                   flags);
    return nullptr;
  }
  FixedArrayAllowed = flags.Fixed;
  InferredLengthAllowed = flags.Inferred;
  SliceAllowed = flags.Slice;
  NoArrayHolder = flags.NoArray;
  ast::Type *resolved = resolveType(canonical, loc, context);
  // The form a definition holds its object in, the place's (`x: SN` is `x:
  // shared Node`).  (A generic one's goes into @p top.)
  if (resolved && !(td && td->isGeneric()) && !info->Top.isUnique() &&
      !giveAliasForm(info->Top, loc))
    return nullptr;
  return resolved;
}

bool Sema::namesTypeAlias(const ast::Type *t) const {
  if (const auto *ct = t ? ast::dyn_cast<ast::ClassType>(t) : nullptr)
    return isTypeAliasName(ct->getName());
  if (const auto *gt = t ? ast::dyn_cast<ast::GenericType>(t) : nullptr)
    return isTypeAliasName(gt->getName());
  return false;
}

bool Sema::giveAliasForm(ast::Qualifier q, ast::SourceLocation loc) {
  q.FromAlias = true;
  q.FromArgument = false;
  // A part takes the forms it takes written (`cl::List<M>` for `type M =
  // mutex Node;` is `cl::List<mutex Node>`, an error).  An array's element
  // takes `shared` (`SN[2]` is `shared Node[2]`); another form is on the
  // array written out, which resolveFixedArrayAnnotation reports.
  if (inTypePart() && PartFrames.size() != AliasArrayFrame &&
      !checkPartQualifier(q, PartFrames.back().Kind, loc,
                          PartFrames.back().View))
    return false;
  typeSlot() = q;
  return true;
}

ast::Type *Sema::aliasPattern(ast::Type *pattern) {
  auto *gt = ast::dyn_cast<ast::GenericType>(pattern);
  if (!gt)
    return nullptr;
  auto it = TypeAliases.find(gt->getName());
  if (it == TypeAliases.end())
    return nullptr;
  const TypeAliasInfo &info = it->second;
  const ast::TypeDecl *td = info.Decl;
  if (info.St != TypeAliasInfo::State::Done || !td || !td->isGeneric() ||
      td->getTypeParams().size() != gt->getArgs().size())
    return nullptr; // reported where the pattern is resolved
  Subst subst;
  for (size_t i = 0; i < gt->getArgs().size(); ++i)
    subst[*td->getTypeParams()[i]] = gt->getArgs()[i];
  return ast::ASTCloner(Ctx, subst, nullptr, info.Origin != nullptr)
      .cloneType(td->getDefinition());
}

int Sema::liftsToTop(const ast::Type *t, const std::string &param,
                     std::unordered_map<std::string, int> &memo, size_t depth) {
  // (A deeper chain is the depth limit's error where it is used.)
  if (depth > kMaxTypeAliasDepth)
    return 0;
  int through = 1;
  for (;;) {
    if (const auto *ot = t ? ast::dyn_cast<ast::OptionalType>(t) : nullptr) {
      t = ot->getInnerType();
    } else if (const auto *rt =
                   t ? ast::dyn_cast<ast::FallibleType>(t) : nullptr) {
      t = rt->getSuccessType();
      through = 2;
    } else {
      break;
    }
  }
  if (!t)
    return 0;
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(t))
    return ct->getName() == param ? through : 0;
  const auto *gt = ast::dyn_cast<ast::GenericType>(t);
  if (!gt)
    return 0;
  auto it = TypeAliases.find(gt->getName());
  if (it == TypeAliases.end() || !it->second.Decl ||
      !it->second.Decl->isGeneric() ||
      it->second.Decl->getTypeParams().size() != gt->getNumArgs())
    return 0;
  const ast::TypeDecl *td = it->second.Decl;
  for (size_t k = 0; k < gt->getNumArgs(); ++k) {
    const int arg = liftsToTop(gt->getArgs()[k], param, memo, depth + 1);
    if (!arg)
      continue;
    const std::string key = gt->getName() + "#" + std::to_string(k);
    auto m = memo.find(key);
    if (m == memo.end()) {
      memo[key] = 0; // a cycle, reported at its declaration
      const int lifts = liftsToTop(td->getDefinition(), *td->getTypeParams()[k],
                                   memo, depth + 1);
      m = memo.insert_or_assign(key, lifts).first;
    }
    if (m->second)
      return std::max({through, arg, m->second});
  }
  return 0;
}

bool Sema::underOptional(const ast::Type *t, const std::string &param,
                         std::unordered_map<std::string, int> &memo,
                         size_t depth) {
  if (!t || depth > kMaxTypeAliasDepth)
    return false;
  const auto isParam = [&](const ast::Type *p) {
    const auto *ct = p ? ast::dyn_cast<ast::ClassType>(p) : nullptr;
    return ct && ct->getName() == param;
  };
  std::vector<const ast::Type *> parts;
  if (const auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
    if (isParam(ot->getInnerType()))
      return true;
    parts.push_back(ot->getInnerType());
  } else if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(t)) {
    parts.push_back(qt->getInnerType());
  } else if (const auto *at = ast::dyn_cast<ast::AtomicType>(t)) {
    parts.push_back(at->getInnerType());
  } else if (const auto *ar = ast::dyn_cast<ast::ArrayType>(t)) {
    parts.push_back(ar->getElementType());
  } else if (const auto *fa = ast::dyn_cast<ast::FixedArrayType>(t)) {
    parts.push_back(fa->getElementType());
  } else if (const auto *tt = ast::dyn_cast<ast::TupleType>(t);
             tt && !ast::isa<ast::StructType>(t)) {
    parts.assign(tt->getElementTypes().begin(), tt->getElementTypes().end());
  } else if (const auto *fn = ast::dyn_cast<ast::FunctionType>(t)) {
    parts.assign(fn->getParamTypes().begin(), fn->getParamTypes().end());
    parts.push_back(fn->getReturnType());
  } else if (const auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
    parts.assign(rt->getErrorTypes().begin(), rt->getErrorTypes().end());
    parts.push_back(rt->getSuccessType());
  } else if (const auto *gt = ast::dyn_cast<ast::GenericType>(t)) {
    // Another generic `type` given the parameter whole: whether it writes
    // that argument's `X?` (asked once per parameter, by "name#index").
    auto it = TypeAliases.find(gt->getName());
    const ast::TypeDecl *td =
        it != TypeAliases.end() && it->second.Decl &&
                it->second.Decl->isGeneric() &&
                it->second.Decl->getTypeParams().size() == gt->getNumArgs()
            ? it->second.Decl
            : nullptr;
    for (size_t k = 0; k < gt->getNumArgs(); ++k) {
      if (td && isParam(gt->getArgs()[k])) {
        const std::string key = "?" + gt->getName() + "#" + std::to_string(k);
        auto m = memo.find(key);
        if (m == memo.end()) {
          memo[key] = 0; // a cycle, reported at its declaration
          const bool under = underOptional(
              td->getDefinition(), *td->getTypeParams()[k], memo, depth + 1);
          m = memo.insert_or_assign(key, under ? 1 : 0).first;
        }
        if (m->second)
          return true;
      }
      parts.push_back(gt->getArgs()[k]);
    }
  }
  for (const ast::Type *p : parts)
    if (underOptional(p, param, memo, depth + 1))
      return true;
  return false;
}

unsigned Sema::paramLandings(const ast::Type *t, const std::string &param,
                             unsigned here, ast::Qualifier &on, bool &cell,
                             std::unordered_map<std::string, int> &memo,
                             size_t depth) {
  if (!t || depth > kMaxTypeAliasDepth)
    return 0;
  const auto into = [&](const ast::Type *p, unsigned where) {
    return paramLandings(p, param, where, on, cell, memo, depth + 1);
  };
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(t))
    return ct->getName() == param ? here : 0;
  // An optional's or a result's value is held as the whole is.
  if (const auto *ot = ast::dyn_cast<ast::OptionalType>(t))
    return into(ot->getInnerType(), here);
  if (const auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
    unsigned bits = into(rt->getSuccessType(), here);
    for (const ast::Type *e : rt->getErrorTypes())
      bits |= into(e, 0);
    return bits;
  }
  // A qualifier written on the parameter joins its argument's: the place
  // is the qualified one, not the parameter's.
  if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(t)) {
    unsigned bits = 0;
    const ast::Qualifier q = qt->getQualifier();
    if (!q.isUnique() && qt->getInnerType() &&
        liftsToTop(qt->getInnerType(), param, memo, depth + 1)) {
      on = q.form();
      bits =
          q.Form == ast::QualForm::Unique ? LandsUnderWrites : LandsUnderForm;
    }
    return bits | into(qt->getInnerType(), 0);
  }
  if (const auto *at = ast::dyn_cast<ast::AtomicType>(t)) {
    unsigned bits = 0;
    if (liftsToTop(at->getInnerType(), param, memo, depth + 1)) {
      cell = true;
      bits = LandsUnderForm;
    }
    return bits | into(at->getInnerType(), 0);
  }
  if (const auto *ar = ast::dyn_cast<ast::ArrayType>(t))
    return into(ar->getElementType(), LandsAsElement);
  if (const auto *fa = ast::dyn_cast<ast::FixedArrayType>(t))
    return into(fa->getElementType(), LandsAsElement);
  if (const auto *tt = ast::dyn_cast<ast::TupleType>(t);
      tt && !ast::isa<ast::StructType>(t)) {
    unsigned bits = 0;
    for (const ast::Type *e : tt->getElementTypes())
      bits |= into(e, LandsAsElement);
    return bits;
  }
  if (const auto *fn = ast::dyn_cast<ast::FunctionType>(t)) {
    unsigned bits = into(fn->getReturnType(), 0);
    for (size_t i = 0; i < fn->getNumParams(); ++i) {
      const ast::ParamMode mode = fn->getMode(i);
      unsigned lent = 0;
      if (mode == ast::ParamMode::View)
        lent = LandsInView;
      else if (mode == ast::ParamMode::Inout)
        lent = LandsInInout;
      bits |= into(fn->getParamType(i), lent);
    }
    return bits;
  }
  const auto *gt = ast::dyn_cast<ast::GenericType>(t);
  if (!gt)
    return 0;
  auto it = TypeAliases.find(gt->getName());
  const ast::TypeDecl *td =
      it != TypeAliases.end() && it->second.Decl &&
              it->second.Decl->isGeneric() &&
              it->second.Decl->getTypeParams().size() == gt->getNumArgs()
          ? it->second.Decl
          : nullptr;
  unsigned bits = 0;
  for (size_t k = 0; k < gt->getNumArgs(); ++k) {
    const ast::Type *arg = gt->getArgs()[k];
    bits |= into(arg, 0);
    // Another generic `type` given the parameter at its argument's top:
    // where that `type` puts its argument (asked once per parameter).
    if (!td || !liftsToTop(arg, param, memo, depth + 1))
      continue;
    const std::string &theirs = *td->getTypeParams()[k];
    const std::string key = "@" + gt->getName() + "#" + std::to_string(k);
    auto m = memo.find(key);
    if (m == memo.end()) {
      memo[key] = 0; // a cycle, reported at its declaration
      ast::Qualifier q;
      bool c = false;
      int got = static_cast<int>(
          paramLandings(td->getDefinition(), theirs, 0, q, c, memo, depth + 1));
      if (got & (LandsUnderForm | LandsUnderWrites))
        got |= (1 + static_cast<int>(q.Form) * 2 + (q.Mutable ? 1 : 0)) << 8 |
               (c ? 1 << 16 : 0);
      m = memo.insert_or_assign(key, got).first;
    }
    const int got = m->second;
    bits |= static_cast<unsigned>(got) & 0xff;
    if (const int code = (got >> 8) & 0xff) {
      on = {static_cast<ast::QualForm>((code - 1) / 2), ((code - 1) % 2) != 0};
      cell = cell || ((got >> 16) & 1) != 0;
    }
    if (liftsToTop(td->getDefinition(), theirs, memo, depth + 1))
      bits |= here;
  }
  return bits;
}

bool Sema::writesOnOptional(const ast::Type *def, const std::string &param) {
  const auto key = std::make_pair(def, param);
  if (auto it = OptionalWritesMemo.find(key); it != OptionalWritesMemo.end())
    return it->second;
  // The first `mutable` on the parameter, through the generic `type`s it
  // is given to whole (`W<X> = MO<X>`), each asked once.
  std::vector<std::pair<std::string, std::string>> seen;
  std::function<int(const ast::Type *, const std::string &, size_t)> first =
      [&](const ast::Type *t, const std::string &p, size_t depth) -> int {
    if (!t || depth > kMaxTypeAliasDepth)
      return 0;
    const auto names = [&](const ast::Type *x) {
      const auto *ct = x ? ast::dyn_cast<ast::ClassType>(x) : nullptr;
      return ct && ct->getName() == p;
    };
    const auto any = [&](const std::vector<ast::Type *> &parts) {
      for (const ast::Type *part : parts)
        if (int got = first(part, p, depth + 1))
          return got;
      return 0;
    };
    if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(t)) {
      const ast::Type *in = qt->getInnerType();
      if (qt->getQualifier() == ast::Qualifier{ast::QualForm::Unique, true}) {
        if (names(in))
          return 1;
        if (const auto *ot =
                in ? ast::dyn_cast<ast::OptionalType>(in) : nullptr;
            ot && names(ot->getInnerType()))
          return 2;
      }
      return first(in, p, depth + 1);
    }
    if (const auto *ot = ast::dyn_cast<ast::OptionalType>(t))
      return first(ot->getInnerType(), p, depth + 1);
    if (const auto *at = ast::dyn_cast<ast::AtomicType>(t))
      return first(at->getInnerType(), p, depth + 1);
    if (const auto *ar = ast::dyn_cast<ast::ArrayType>(t))
      return first(ar->getElementType(), p, depth + 1);
    if (const auto *fa = ast::dyn_cast<ast::FixedArrayType>(t))
      return first(fa->getElementType(), p, depth + 1);
    if (const auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
      if (int got = first(rt->getSuccessType(), p, depth + 1))
        return got;
      return any(rt->getErrorTypes());
    }
    if (const auto *tt = ast::dyn_cast<ast::TupleType>(t);
        tt && !ast::isa<ast::StructType>(t))
      return any(tt->getElementTypes());
    if (const auto *fn = ast::dyn_cast<ast::FunctionType>(t)) {
      if (int got = any(fn->getParamTypes()))
        return got;
      return first(fn->getReturnType(), p, depth + 1);
    }
    const auto *gt = ast::dyn_cast<ast::GenericType>(t);
    if (!gt)
      return 0;
    auto it = TypeAliases.find(gt->getName());
    const ast::TypeDecl *td =
        it != TypeAliases.end() && it->second.Decl &&
                it->second.Decl->isGeneric() &&
                it->second.Decl->getTypeParams().size() == gt->getNumArgs()
            ? it->second.Decl
            : nullptr;
    for (size_t k = 0; k < gt->getNumArgs(); ++k) {
      const ast::Type *arg = gt->getArgs()[k];
      const auto *opt = ast::dyn_cast<ast::OptionalType>(arg);
      if (td && (names(arg) || (opt && names(opt->getInnerType())))) {
        std::pair<std::string, std::string> key{gt->getName(),
                                                *td->getTypeParams()[k]};
        if (std::find(seen.begin(), seen.end(), key) != seen.end())
          continue;
        seen.push_back(key);
        // (`MO<X?>` writes on `X?` wherever MO writes on its own.)
        if (int got = first(td->getDefinition(), key.second, depth + 1))
          return opt ? 2 : got;
        continue;
      }
      if (int got = first(arg, p, depth + 1))
        return got;
    }
    return 0;
  };
  const bool onOptional = first(def, param, 0) == 2;
  OptionalWritesMemo[key] = onOptional;
  return onOptional;
}

bool Sema::writesQualifier(const ast::Type *w,
                           std::unordered_map<std::string, int> &memo,
                           size_t depth) {
  if (!w || depth > kMaxTypeAliasDepth)
    return false;
  // (A template's type argument put in is canonical: no place wrote it.)
  if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(w))
    return !qt->isCanonical() && !qt->getQualifier().isUnique();
  if (ast::isa<ast::AtomicType>(w))
    return w->getLocation().isValid();
  if (const auto *ot = ast::dyn_cast<ast::OptionalType>(w))
    return writesQualifier(ot->getInnerType(), memo, depth + 1);
  if (const auto *rt = ast::dyn_cast<ast::FallibleType>(w))
    return writesQualifier(rt->getSuccessType(), memo, depth + 1);
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(w)) {
    auto it = TypeAliases.find(ct->getName());
    std::string spelled, plain;
    return it != TypeAliases.end() &&
           it->second.St == TypeAliasInfo::State::Done &&
           aliasForm(it->second, spelled, plain);
  }
  const auto *gt = ast::dyn_cast<ast::GenericType>(w);
  if (!gt)
    return false;
  auto it = TypeAliases.find(gt->getName());
  if (it == TypeAliases.end() || !it->second.Decl ||
      !it->second.Decl->isGeneric() ||
      it->second.Decl->getTypeParams().size() != gt->getNumArgs())
    return false;
  const ast::TypeDecl *td = it->second.Decl;
  // Its definition's own form (`S<Node>` for `type S<X> = shared X;`),
  // asked once per `type`.
  const std::string key = "!" + gt->getName();
  auto m = memo.find(key);
  if (m == memo.end()) {
    memo[key] = 0; // a cycle, reported at its declaration
    const bool own = writesQualifier(td->getDefinition(), memo, depth + 1);
    m = memo.insert_or_assign(key, own ? 1 : 0).first;
  }
  if (m->second)
    return true;
  // Or an argument's that it puts at its top (`Id<SN>`).
  for (size_t k = 0; k < gt->getNumArgs(); ++k)
    if (writesQualifier(gt->getArgs()[k], memo, depth + 1) &&
        liftsToTop(td->getDefinition(), *td->getTypeParams()[k], memo,
                   depth + 1))
      return true;
  return false;
}

bool Sema::checkWrittenAliasArgument(const ast::TypeDecl *td, size_t index,
                                     ast::Type *arg, const std::string &use,
                                     const std::string &plain,
                                     ast::SourceLocation loc) {
  const std::string &param = *td->getTypeParams()[index];
  const ast::Type *def = td->getDefinition();
  ast::Qualifier on;
  bool onCell = false;
  const unsigned lands = paramLandings(def, param, 0, on, onCell, LiftMemo, 0);
  const bool argCell = ast::isa<ast::AtomicType>(arg);
  ast::Qualifier q;
  if (const auto *aq = ast::dyn_cast<ast::QualifiedType>(arg))
    q = aq->getQualifier().form();
  const std::string shown = typeName(arg);
  // A form written on the parameter, and one on the argument (`S<SN>`), or
  // the writes on both or on a cell: two qualifiers, as written out.
  if (((lands & LandsUnderForm) &&
       (argCell || q.Form != ast::QualForm::Unique)) ||
      ((lands & LandsUnderWrites) && (argCell || addsWrites(q)))) {
    std::string msg = "a type takes one qualifier: '" + use + "' puts '" +
                      (onCell ? std::string("atomic") : on.spelling()) +
                      "' on '" + shown + "'";
    // (The same form once is the use with the argument plain, and writes it
    // takes at its top are written on the use.)
    if (!argCell && !onCell && q.Form == on.Form && !on.Mutable) {
      if (!addsWrites(q))
        msg += "; write '" + plain + "'";
      else if (liftsToTop(def, param, LiftMemo, 0))
        msg += "; write 'mutable " + plain + "'";
    }
    error(loc, msg);
    return false;
  }
  // A borrow carries no qualifier: a `view` takes every form but a mutex's
  // (`view SN` and `view AS` are `view Node`), an `inout` none (an `atomic`
  // cell's is as written out).
  const char *lent = nullptr;
  if ((lands & LandsInInout) && !argCell && !q.isUnique())
    lent = "inout";
  else if ((lands & LandsInView) && !argCell &&
           (addsWrites(q) || q.Form == ast::QualForm::Mutex))
    lent = "view";
  if (lent) {
    error(loc, "type '" + use + "' lends its argument '" + shown + "' by '" +
                   lent +
                   "': a borrow carries no qualifier; a 'view' takes every "
                   "form of the object (read-only through it) and an 'inout' "
                   "a 'mutable' or 'shared mutable' one; write '" +
                   plain + "'");
    return false;
  }
  if ((lands & LandsAsElement) &&
      q == ast::Qualifier{ast::QualForm::Unique, true}) {
    error(loc, "type '" + use + "' makes its argument '" + shown +
                   "' an element: an element takes no 'mutable': it is "
                   "written as its variable is (a 'let' variable's never), as "
                   "a unique field is as its object is; write '" +
                   plain + "'");
    return false;
  }
  if (argCell && underOptional(def, param, LiftMemo, 0)) {
    error(
        loc,
        "type '" + use + "' makes its argument '" + shown + "' optional: " +
            notAtomicContentsError(
                typeName(ast::cast<ast::AtomicType>(arg)->getInnerType()) + "?",
                false));
    return false;
  }
  return true;
}

ast::Type *Sema::withoutLiftedWrites(ast::Type *t, bool &viaResult) {
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
    ast::Type *inner = withoutLiftedWrites(ot->getInnerType(), viaResult);
    return inner ? Ctx.make<ast::OptionalType>(ot->getLocation(), inner)
                 : nullptr;
  }
  if (auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
    ast::Type *success = withoutLiftedWrites(rt->getSuccessType(), viaResult);
    if (!success)
      return nullptr;
    viaResult = true;
    return Ctx.make<ast::FallibleType>(rt->getLocation(), success,
                                       rt->getErrorTypes());
  }
  // (A form written there stands: `type W<X> = Id<shared X>;` is `shared
  // X`.)
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(t);
      qt && qt->getInnerType() && !addsWrites(qt->getQualifier()))
    if (ast::Type *inner = withoutLiftedWrites(qt->getInnerType(), viaResult))
      return Ctx.make<ast::QualifiedType>(qt->getLocation(), qt->getQualifier(),
                                          inner);
  auto *gt = ast::dyn_cast<ast::GenericType>(t);
  if (!gt)
    return nullptr;
  auto it = TypeAliases.find(gt->getName());
  if (it == TypeAliases.end() || !it->second.Decl ||
      !it->second.Decl->isGeneric() ||
      it->second.Decl->getTypeParams().size() != gt->getNumArgs())
    return nullptr;
  const ast::TypeDecl *td = it->second.Decl;
  for (size_t k = 0; k < gt->getNumArgs(); ++k) {
    // The argument's writes first (most write none, and the definition is
    // then not looked into).
    ast::Type *arg = gt->getArgs()[k];
    ast::Type *bare = nullptr;
    bool result = false;
    if (auto *qt = ast::dyn_cast<ast::QualifiedType>(arg);
        qt && qt->getInnerType() && addsWrites(qt->getQualifier()))
      bare = withoutWrites(Ctx, arg);
    else
      bare = withoutLiftedWrites(arg, result);
    if (!bare)
      continue;
    const int lifts =
        liftsToTop(td->getDefinition(), *td->getTypeParams()[k], LiftMemo, 0);
    if (!lifts)
      continue;
    viaResult = viaResult || result || lifts == 2;
    std::vector<ast::Type *> args = gt->getArgs();
    args[k] = bare;
    return Ctx.make<ast::GenericType>(gt->getLocation(), gt->getName(),
                                      std::move(args));
  }
  return nullptr;
}

bool Sema::aliasForm(const TypeAliasInfo &info, std::string &spelled,
                     std::string &plain) const {
  if (info.Decl && info.Decl->isGeneric())
    return false;
  if (info.Canonical) {
    if (info.Top.isUnique() && !ast::isa<ast::AtomicType>(info.Canonical))
      return false;
    spelled = qualifiedName(info.Top, info.Canonical);
    plain = typeName(
        info.Top.isUnique()
            ? ast::cast<ast::AtomicType>(info.Canonical)->getInnerType()
            : info.Canonical);
    return true;
  }
  // Its definition as written, while the types are being declared.
  ast::Qualifier q;
  const ast::Type *inner = nullptr;
  const ast::Type *def = info.Decl ? info.Decl->getDefinition() : nullptr;
  if (!def || !topQualifier(def, q, inner) || !inner)
    return false;
  spelled = ast::typeName(const_cast<ast::Type *>(def));
  plain = ast::typeName(const_cast<ast::Type *>(inner));
  return true;
}

std::string Sema::aliasedName(const std::string &name) {
  std::string at = name;
  std::vector<std::string> seen;
  for (;;) {
    auto it = TypeAliases.find(at);
    if (it == TypeAliases.end())
      return at;
    if (std::find(seen.begin(), seen.end(), at) != seen.end())
      return ""; // reported at the declaration
    seen.push_back(at);
    const TypeAliasInfo &info = it->second;
    if (info.Decl && info.Decl->isGeneric())
      return "";
    // One with a form (`type SN = shared Node;`) is no class's name: its
    // places hold the object `shared`.
    if (std::string spelled, plain; aliasForm(info, spelled, plain))
      return "";
    ast::Type *t = info.Canonical;
    // Its definition as written while the types are being declared.
    if (!t && info.Decl)
      t = info.Decl->getDefinition();
    if (auto *ct = t ? ast::dyn_cast<ast::ClassType>(t) : nullptr) {
      if (!info.Canonical && TypeAliases.count(ct->getName())) {
        at = ct->getName();
        continue;
      }
      return ct->getName();
    }
    if (auto *st = t ? ast::dyn_cast<ast::StructType>(t) : nullptr)
      return st->getName();
    if (auto *et = t ? ast::dyn_cast<ast::EnumType>(t) : nullptr)
      return et->getName();
    if (t && ast::isa<ast::BuiltinType>(t))
      return typeName(t);
    return "";
  }
}

std::string Sema::callableName(const std::string &name) const {
  // Another module's type is called, and its members named, under one of
  // this file's qualifiers for that module.
  auto origin = ImportedTypeOrigins.find(name);
  if (name.empty() || name.find(names::kQualSep) != std::string::npos ||
      name.find('<') != std::string::npos ||
      origin == ImportedTypeOrigins.end())
    return name;
  return qualifierFor(origin->second) + names::kQualSep + name;
}

std::string Sema::qualifierFor(const std::string &module) const {
  std::string best;
  for (const auto &[q, iq] : ImportQualifiers)
    if (iq.Module == module && (best.empty() || std::string(q) < best))
      best = std::string(q);
  return best.empty() ? hiddenQualifier(module) : best;
}

ast::Type *Sema::checkAliasConstruction(ast::CallExpr *node, ast::Type *made) {
  auto it = AliasConstructions.find(node);
  if (it == AliasConstructions.end() || !made)
    return made;
  const ast::Qualifier form = it->second.Form;
  // The new object flows into the alias's form here, as into a place of
  // its type: a frozen object's or a mutex's contents are checked by the
  // send check, and made one at this call.
  node->setResolvedType(made);
  if (!checkQualifiedFlow(form, node,
                          "a place of type '" + it->second.Shown + "'",
                          node->getLocation()))
    return nullptr;
  ValueCallResultQuals[node] = form;
  return made;
}

bool Sema::rewriteAliasCallee(ast::CallExpr *node) {
  const std::string &callee = node->getCalleeName();
  if (isTypeAliasName(callee)) {
    const TypeAliasInfo *info = resolveTypeAlias(callee);
    if (!info || info->St != TypeAliasInfo::State::Done)
      return false;
    ast::Type *made = info->Canonical;
    ast::Qualifier madeTop;     // a generic one's form
    std::string shown = callee; // as written, with its arguments
    if (info->Decl && info->Decl->isGeneric()) {
      if (!node->hasTypeArgs()) {
        error(node->getLocation(), "a call names generic type '" + callee +
                                       "' without type arguments (write '" +
                                       callee + "<...>')");
        return false;
      }
      std::vector<ast::Type *> args;
      for (size_t i = 0; i < node->getTypeArgs().size(); ++i) {
        const std::string n = std::to_string(i + 1);
        const TypeContext argument({"type argument ", n, " of '", callee, "'"});
        ast::Type *arg =
            resolveTypeArgument(node->getTypeArgs()[i], node->getLocation(),
                                argument, PartKind::AliasArgument);
        if (!arg)
          return false;
        args.push_back(arg);
        shown += (i ? ", " : "<") + ast::typeName(node->getTypeArgs()[i]);
      }
      shown =
          shown.size() < kMaxSpelledTypeAlias ? shown + ">" : callee + "<...>";
      made = expandTypeAlias(callee, &args, node->getLocation(),
                             TypeContext("a call"),
                             {false, false, false, nullptr, 0},
                             &node->getTypeArgs(), &madeTop, node);
      if (!made)
        return false;
      node->clearTypeArgs();
    } else if (node->hasTypeArgs()) {
      error(node->getLocation(),
            "type '" + callee +
                "' is not generic and takes no type arguments (write '" +
                callee + "(...)')");
      return false;
    }
    // One with a form constructs the object and holds it as a place of
    // its type does: `SN(1)` for `type SN = shared Node;` is the `Node(1)`
    // that `let t: SN = Node(1);` holds, a `shared Node` (made a frozen
    // object or a mutex's here: checkAliasConstruction).  A cell is no
    // object a call makes (`C(5)` for `type C = atomic int;`).
    ast::Qualifier form;
    if (madeTop.FromAlias)
      form = madeTop.form();
    else if (!info->Decl || !info->Decl->isGeneric())
      form = info->Top.form();
    if (ast::isa<ast::AtomicType>(made)) {
      std::string advice = "give its value to a place of type '" + shown + "'";
      // An example only with a literal of the cell's value (`C(5)` for an
      // `atomic int`), which compiles as it is.
      if (node->getNumArguments() == 1) {
        const ast::Expr *arg = node->getArguments()[0];
        const ast::Type *value =
            ast::cast<ast::AtomicType>(made)->getInnerType();
        std::string text;
        if (const auto *lit = ast::dyn_cast<ast::IntegerLiteral>(arg);
            lit && value == Ctx.getIntTy())
          text = std::to_string(lit->getValue());
        else if (const auto *b = ast::dyn_cast<ast::BoolLiteral>(arg);
                 b && value == Ctx.getBoolTy())
          text = b->getValue() ? "True" : "False";
        if (!text.empty())
          advice += " ('c: " + shown + " = " + text + ";')";
      }
      error(node->getLocation(),
            "'" + shown + "' is '" + typeName(made) +
                "', a cell, which no call makes: " + advice);
      return false;
    }
    std::string target;
    if (auto *ct = ast::dyn_cast<ast::ClassType>(made))
      target = callableName(ct->getName());
    else if (auto *st = ast::dyn_cast<ast::StructType>(made))
      target = callableName(st->getName());
    else if (ast::isa<ast::BuiltinType>(made) && made != Ctx.getVoidTy())
      target = typeName(made);
    if (target.empty()) {
      error(node->getLocation(),
            "type '" + callee + "' is '" + qualifiedName(form, made) +
                "', which is not made by a call: a class or a struct is "
                "constructed by its name");
      return false;
    }
    // Another module's instance of a template (`m::Names` for `type Names
    // = cl::List<Str>;`) is constructed once it is this module's too, as
    // `cl::List<Str>()` makes it.
    if (!lookupFunction(target))
      makeImportedInstance(target, node->getLocation());
    node->setCalleeName(Ctx.intern(target));
    if (!form.isUnique()) {
      AliasConstructions[node] = {form, shown};
      node->setWrittenCallee(Ctx.intern(shown));
    }
    return true;
  }
  // `C::Red(...)`, `A::make()`: the owner a type stands for.
  const size_t sep = callee.rfind(names::kQualSep);
  if (sep == std::string::npos)
    return true;
  const std::string owner = callee.substr(0, sep);
  if (!isTypeAliasName(owner))
    return true;
  const TypeAliasInfo *info = resolveTypeAlias(owner);
  if (!info || info->St != TypeAliasInfo::State::Done)
    return false;
  const std::string target = callableName(aliasedName(owner));
  if (target.empty()) {
    error(node->getLocation(), aliasPathError(callee, owner, *info));
    return false;
  }
  // `m::PI::make(3)`: another module's instance's static functions are
  // this module's once the instance is: declared with it here, or
  // imported with the one the template's module made, under this file's
  // qualifier for it, as `m::P<int>::make(3)` finds them.
  std::string path = target + callee.substr(sep);
  if (target.find('<') != std::string::npos &&
      target.find(names::kQualSep) == std::string::npos) {
    makeImportedInstance(target, node->getLocation());
    if (auto origin = ImportedTypeOrigins.find(target);
        origin != ImportedTypeOrigins.end() && !lookupFunction(path)) {
      const std::string imported =
          qualifierFor(origin->second) + names::kQualSep + path;
      if (lookupFunction(imported))
        path = imported;
    }
  }
  node->setCalleeName(Ctx.intern(path));
  return true;
}

void Sema::makeImportedInstance(const std::string &target,
                                ast::SourceLocation loc) {
  if (target.find('<') == std::string::npos)
    return;
  auto origin = ImportedTypeOrigins.find(target);
  if (origin == ImportedTypeOrigins.end())
    return;
  std::string base;
  std::vector<ast::Type *> targs;
  seeTemplatesOf(origin->second, loc);
  if (!parseInstantiationName(target, base, targs))
    return;
  const std::string tmpl =
      hiddenQualifier(origin->second) + names::kQualSep + base;
  if (StructTemplates.count(tmpl))
    (void)instantiateStruct(tmpl, targs, loc, nullptr);
  else if (ClassTemplates.count(tmpl))
    (void)instantiateClass(tmpl, targs, loc, nullptr);
}

std::string Sema::aliasPathError(const std::string &path,
                                 const std::string &owner,
                                 const TypeAliasInfo &info) {
  const ast::Type *def =
      info.Canonical ? info.Canonical
                     : (info.Decl ? info.Decl->getDefinition() : nullptr);
  // One with a form names the class or the struct by its own name.
  if (std::string spelled, plain; aliasForm(info, spelled, plain))
    return "'" + path + "' names type '" + owner + "', which is '" + spelled +
           "': a path names the enum, the class or the struct ('" + plain +
           path.substr(owner.size()) + "')";
  const std::string stands = typeName(const_cast<ast::Type *>(def));
  // A generic one stands for a family: its instance would name the owner.
  if (info.Decl && info.Decl->isGeneric())
    return "'" + path + "' names generic type '" + owner +
           "': a path through a generic 'type' is not supported yet; name "
           "what it stands for ('" +
           stands + "')";
  return "'" + path + "' names type '" + owner + "', which is '" + stands +
         "': a path names an enum, a class or a struct";
}

bool Sema::rewriteAliasPath(ast::EnumValueExpr *node) {
  const std::string &owner = node->getEnumName();
  if (!isTypeAliasName(owner))
    return true;
  const TypeAliasInfo *info = resolveTypeAlias(owner);
  if (!info || info->St != TypeAliasInfo::State::Done)
    return false;
  const std::string target = callableName(aliasedName(owner));
  if (target.empty()) {
    error(node->getLocation(),
          aliasPathError(owner + names::kQualSep + node->getVariantName(),
                         owner, *info));
    return false;
  }
  node->setEnumName(Ctx.intern(target));
  return true;
}

bool Sema::writtenAsResult(const ast::Type *ty) {
  if (!ty)
    return false;
  if (ast::isa<ast::FallibleType>(ty))
    return !Ctx.isInternedResultType(ty);
  const std::string *name = nullptr;
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(ty))
    name = &ct->getName();
  else if (const auto *gt = ast::dyn_cast<ast::GenericType>(ty))
    name = &gt->getName();
  if (!name || !isTypeAliasName(*name))
    return false;
  const TypeAliasInfo &info = TypeAliases[*name];
  if (info.Canonical)
    return ast::isa<ast::FallibleType>(info.Canonical);
  return info.Decl && writtenAsResult(info.Decl->getDefinition());
}

// -- Claims

bool Sema::checkTypeClaim(const PendingTypeClaim &c) {
  bool ok = true;
  const auto &list = c.Decl->getTraits();
  const std::vector<bool> repeated =
      ast::repeatedEntries(Ctx, list, c.Decl->getTypeParams());
  for (size_t i = 0; i < list.size(); ++i) {
    ast::Type *entry = list[i];
    const ast::SourceLocation at =
        entry->getLocation().isValid() ? entry->getLocation() : c.Loc;
    if (repeated[i]) {
      if (c.Args.empty()) {
        error(at, "type '" + c.Decl->getName() + "' lists '" + typeName(entry) +
                      "' twice: a trait is named once in an 'is' list");
        ok = false;
      }
      continue;
    }
    // Another module's generic `type` names its traits as that module
    // does: a built-in one is this module's too, and one of the module's
    // own is found by that module, with the conformances its interface
    // gave (the only ones there are: no other module names its trait).
    const TraitInfo *known = nullptr;
    if (auto origin = ForeignTemplates.find(c.Decl);
        origin != ForeignTemplates.end() && !namesBuiltinTrait(entry))
      known = moduleTrait(origin->second->Module, traitAnnotationName(entry));
    auto tr = resolveTraitRef(entry, c.Args, at, nullptr, nullptr, known);
    if (!tr) {
      ok = false;
      continue;
    }
    if (traitImplOwner(c.Type, *tr))
      continue;
    const std::string why = claimReason(c.Type, *tr);
    error(c.Args.empty() ? at : c.Loc,
          std::string(claimedKind(c.Type)) + " '" + typeName(c.Type) +
              "' is not '" + traitRefName(*tr) + "'" +
              (why.empty() ? "" : ": " + why) + " (claimed by type '" +
              c.Decl->getName() + "')");
    ok = false;
  }
  return ok;
}

void Sema::noteTypeClaim(PendingTypeClaim c) {
  if (TypeClaimsKnown)
    (void)checkTypeClaim(c);
  else
    PendingTypeClaims.push_back(std::move(c));
}

bool Sema::checkTypeClaims() {
  TypeClaimsKnown = true;
  bool ok = true;
  // A copy: checking one may make an instance, whose claims join the list.
  for (size_t i = 0; i < PendingTypeClaims.size(); ++i) {
    const PendingTypeClaim c = PendingTypeClaims[i];
    if (!checkTypeClaim(c))
      ok = false;
  }
  PendingTypeClaims.clear();
  return ok;
}

} // namespace sema
} // namespace paykan
