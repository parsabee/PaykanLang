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
// A definition carries no qualifier at its top (`shared`, `mutable`,
// `atomic`, `mutex`; a borrow is the parser's error), though a part may
// (`cl::List<shared Node>`), names no `type` that names it back, and uses
// each of its type parameters.  An `is` list is a claim,
// checked once what each type implements is known.

#include "Names.h"
#include "Sema.h"
#include "SemaInternal.h"

#include <algorithm>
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

/// The qualifier @p t is written with at its top (`shared Node`, `mutable
/// (int, int)`, `atomic int`), or null: a qualifier inside a part (a type
/// argument's, an element's, a parameter's) belongs to that part's type.
/// `shared Node[2]` is an array of `shared Node`s (the elements'
/// qualifier), resolved to see.  @p spelled is the qualifier's spelling and
/// @p inner the type under it.
const ast::Type *topQualifier(const ast::Type *t, std::string &spelled,
                              const ast::Type *&inner) {
  if (const auto *at = ast::dyn_cast<ast::AtomicType>(t)) {
    spelled = "atomic";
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
  spelled = qt->getQualifier().spelling();
  inner = qt->getInnerType();
  return t;
}

/// The error for `type` @p name written with qualifier @p qual over
/// @p inner: the definition without it, the qualifier where it is used.
/// @p params is a generic one's parameter list as it declares it.
std::string topQualifierError(const std::string &name, const std::string &qual,
                              const std::string &inner,
                              const std::string &params = "") {
  return "type '" + name + "' carries no qualifier: write 'type " + name +
         params + " = " + inner + ";', and '" + qual + " " + name +
         (params.empty() ? "" : "<...>") + "' where the qualifier is wanted";
}

/// topQualifierError for a definition that is a result: a result takes a
/// qualifier only on its value, written there (`shared Node ! E`), so the
/// qualifier goes where the type is used, written out (@p written, the
/// result so spelled, when it is known).
std::string resultTopQualifierError(const std::string &name,
                                    const std::string &qual,
                                    const std::string &inner,
                                    const std::string &params,
                                    const std::string &written) {
  return "type '" + name + "' carries no qualifier: write 'type " + name +
         params + " = " + inner + ";', and the result with '" + qual +
         "' on its value where the qualifier is wanted" +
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
    if (info.St != TypeAliasInfo::State::Failed) {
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
  // No qualifier at its top: a qualifier written where the alias is used
  // joins the aliased type, which has none of its own.  One inside a part
  // (`cl::List<shared Node>`, `(Str, shared Node)`) is the part's type's.
  // (One that is not generic is resolved first: a qualifier that does not
  // apply to its type, `mutable (int, int)`, is that error.)
  std::string qual;
  const ast::Type *under = nullptr;
  if (td->isGeneric() && topQualifier(def, qual, under)) {
    if (!under) // `type G<T> = shared;`
      error(loc, "'" + qual + "' needs a type here ('" + qual +
                     " T'); only a variable declaration infers it");
    else
      error(loc, topQualifierError(
                     name, qual, ast::typeName(const_cast<ast::Type *>(under)),
                     td->isGeneric()
                         ? paramListWith(td, td->getTypeParams().size(), "")
                         : ""));
    return fail();
  }
  // Nor through another generic `type` that puts its argument at its top
  // (`type W<X> = Id<shared X>;`): said once here, not at each use.
  if (bool viaResult = false; !info.Origin)
    if (ast::Type *bare = withoutLiftedQualifier(def, qual, viaResult)) {
      const std::string params =
          td->isGeneric() ? paramListWith(td, td->getTypeParams().size(), "")
                          : "";
      error(loc, viaResult ? resultTopQualifierError(
                                 name, qual, ast::typeName(bare), params, "")
                           : topQualifierError(name, qual, ast::typeName(bare),
                                               params));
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
                            PartKind::TypeArgument,
                            {true, false, true, nullptr, 0}))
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
  if (!top.isUnique()) {
    error(loc,
          ast::isa<ast::FallibleType>(canonical)
              ? resultTopQualifierError(
                    name, top.spelling(), typeName(canonical), "",
                    std::string(top.spelling()) + " " + typeName(canonical))
              : topQualifierError(name, top.spelling(), typeName(canonical)));
    return fail();
  }
  if (auto *at = ast::dyn_cast<ast::AtomicType>(canonical)) {
    error(loc, topQualifierError(name, "atomic", typeName(at->getInnerType())));
    return fail();
  }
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
    std::string priv;
    if (info->Canonical) {
      priv = privateTypeIn(info->Canonical);
    } else {
      std::vector<std::string> named;
      writtenNames(td->getDefinition(), named);
      for (const std::string &n : named)
        if (names::isModulePrivateName(n)) {
          priv = n;
          break;
        }
    }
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

/// Whether generic `type` @p td's definition may be one of its arguments at
/// its top: its parameter (`type Id<X> = X;`), or another generic `type`'s
/// use, which may be its own.
bool definitionTopIsArgument(const ast::TypeDecl *td) {
  const ast::Type *def = td->getDefinition();
  if (ast::isa<ast::GenericType>(def))
    return true;
  const auto *ct = ast::dyn_cast<ast::ClassType>(def);
  if (!ct)
    return false;
  const auto &params = td->getTypeParams();
  return std::any_of(params.begin(), params.end(),
                     [&](const std::string *p) { return *p == ct->getName(); });
}

/// Whether generic `type` @p td's definition writes a qualifier at its top
/// (`shared T[2]`, an array of references for a reference `T`): the only
/// one its declaration lets stand.  Any other qualifier its instance has at
/// its top is an argument's, lifted through the definition (`X?` or
/// `X ! E` with X = `shared Node`, as `T?` lifts T's).
bool definitionWritesTopQualifier(const ast::TypeDecl *td) {
  const ast::Type *def = td->getDefinition();
  if (ast::isa<ast::AtomicType>(def))
    return true;
  const auto *qt = ast::dyn_cast<ast::QualifiedType>(def);
  return qt && !qt->getQualifier().isUnique();
}

/// The written type argument in @p written that carries a qualifier at its
/// top, as a use writes it (`shared Node` in `Id<shared Node>`), or -1: a
/// template's type argument put in is canonical, and no use's.
int writtenTopArgument(const std::vector<ast::Type *> &written) {
  for (size_t i = 0; i < written.size(); ++i) {
    const ast::Type *w = written[i];
    if (const auto *q = ast::dyn_cast<ast::QualifiedType>(w)) {
      if (!q->isCanonical() && !q->getQualifier().isUnique())
        return static_cast<int>(i);
    } else if (ast::isa<ast::AtomicType>(w) && w->getLocation().isValid()) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

} // namespace

ast::Type *Sema::expandTypeAlias(
    const std::string &name, const std::vector<ast::Type *> *args,
    ast::SourceLocation loc, const TypeContext &context, const TypeFlags &flags,
    const std::vector<ast::Type *> *written, ast::Qualifier *top) {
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
      canonical = resolveType(copy, loc, what);
      const ast::Qualifier made = LastQualifier;
      --TypeAliasDepth;
      PartBase = savedBase;
      LastQualifier = savedQual;
      if (canonical && !made.isUnique()) {
        // A qualifier at the instance's top is an argument's (`Id<T>`,
        // `Opt<T>` for `X?`, with T = `shared Node`), passed on as `T`
        // itself would be; one the definition writes (`shared T[2]` with
        // T no reference) is a qualifier on the whole definition.
        if (!definitionWritesTopQualifier(td)) {
          argTop = made.form();
        } else {
          error(loc, "type '" + shown + "' stands for '" +
                         std::string(made.spelling()) + " " +
                         typeName(canonical) +
                         "': a 'type' carries no qualifier at its top");
          canonical = nullptr;
        }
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
    // A qualifier the use writes on the argument that is the definition
    // (`Id<shared Node>`) would be the `type`'s own: it is written on the
    // use (`shared Id<Node>`).
    const bool atomicTop =
        ast::isa<ast::AtomicType>(canonical) && definitionTopIsArgument(td);
    if (written && (!argTop.isUnique() || atomicTop)) {
      if (int at = writtenTopArgument(*written); at >= 0) {
        std::string bare = name + "<";
        std::string qual = atomicTop ? "atomic" : argTop.spelling();
        for (size_t i = 0; i < args->size(); ++i) {
          ast::Type *a = (*args)[i];
          if (static_cast<int>(i) == at) {
            if (auto *q = ast::dyn_cast<ast::QualifiedType>(a))
              a = q->getInnerType();
            else if (auto *atm = ast::dyn_cast<ast::AtomicType>(a))
              a = atm->getInnerType();
          }
          bare += (i ? ", " : "") + typeName(a);
        }
        bare += ">";
        // (A result takes its qualifier on its value, written as such.)
        if (ast::isa<ast::FallibleType>(canonical))
          bare = typeName(canonical);
        error(loc, "type '" + spelled() + "' carries no qualifier: write '" +
                       qual + " " + bare + "' where the qualifier is wanted");
        return nullptr;
      }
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
  return resolveType(canonical, loc, context);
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

ast::Type *Sema::withoutLiftedQualifier(ast::Type *t, std::string &qual,
                                        bool &viaResult) {
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
    ast::Type *inner =
        withoutLiftedQualifier(ot->getInnerType(), qual, viaResult);
    return inner ? Ctx.make<ast::OptionalType>(ot->getLocation(), inner)
                 : nullptr;
  }
  if (auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
    ast::Type *success =
        withoutLiftedQualifier(rt->getSuccessType(), qual, viaResult);
    if (!success)
      return nullptr;
    viaResult = true;
    return Ctx.make<ast::FallibleType>(rt->getLocation(), success,
                                       rt->getErrorTypes());
  }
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
    // The argument's qualifier first (most write none, and the definition
    // is then not looked into).
    ast::Type *arg = gt->getArgs()[k];
    ast::Type *bare = nullptr;
    std::string q;
    bool result = false;
    if (auto *qt = ast::dyn_cast<ast::QualifiedType>(arg);
        qt && !qt->getQualifier().isUnique()) {
      q = qt->getQualifier().spelling();
      bare = qt->getInnerType();
    } else if (auto *at = ast::dyn_cast<ast::AtomicType>(arg)) {
      q = "atomic";
      bare = at->getInnerType();
    } else {
      bare = withoutLiftedQualifier(arg, q, result);
    }
    if (!bare)
      continue;
    const int lifts =
        liftsToTop(td->getDefinition(), *td->getTypeParams()[k], LiftMemo, 0);
    if (!lifts)
      continue;
    qual = q;
    viaResult = viaResult || result || lifts == 2;
    std::vector<ast::Type *> args = gt->getArgs();
    args[k] = bare;
    return Ctx.make<ast::GenericType>(gt->getLocation(), gt->getName(),
                                      std::move(args));
  }
  return nullptr;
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

bool Sema::rewriteAliasCallee(ast::CallExpr *node) {
  const std::string &callee = node->getCalleeName();
  if (isTypeAliasName(callee)) {
    const TypeAliasInfo *info = resolveTypeAlias(callee);
    if (!info || info->St != TypeAliasInfo::State::Done)
      return false;
    ast::Type *made = info->Canonical;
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
        ast::Type *arg = resolveTypeArgument(node->getTypeArgs()[i],
                                             node->getLocation(), argument);
        if (!arg)
          return false;
        args.push_back(arg);
      }
      made = expandTypeAlias(
          callee, &args, node->getLocation(), TypeContext("a call"),
          {false, false, false, nullptr, 0}, &node->getTypeArgs());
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
    std::string target;
    if (auto *ct = ast::dyn_cast<ast::ClassType>(made))
      target = callableName(ct->getName());
    else if (auto *st = ast::dyn_cast<ast::StructType>(made))
      target = callableName(st->getName());
    else if (ast::isa<ast::BuiltinType>(made) && made != Ctx.getVoidTy())
      target = typeName(made);
    if (target.empty()) {
      error(node->getLocation(),
            "type '" + callee + "' is '" + typeName(made) +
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
    return true;
  }
  // `C::Red(...)`, `A::make()`: the owner a type stands for.
  const size_t sep = callee.rfind(names::kQualSep);
  if (sep == std::string::npos)
    return true;
  const std::string owner = callee.substr(0, sep);
  if (!isTypeAliasName(owner) || namesImportQualifier(owner))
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
  if (!isTypeAliasName(owner) || namesImportQualifier(owner))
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
    // does: a built-in one is checked here, and one of the module's own
    // waits for other modules' traits (#147), as a template's bounds do.
    if (ForeignTemplates.count(c.Decl) && !namesBuiltinTrait(entry))
      continue;
    auto tr = resolveTraitRef(entry, c.Args, at);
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
