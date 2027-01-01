// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Semantic analysis: error results (docs/language/20-errors.md).
//
// A result `T ! E` is a value of the success type `T` or of one of the
// error types of its set `E`; `! E` has no value on success.  An error set
// is canonical (ASTContext::canonicalMembers): its members sorted by their
// spelling and without duplicates, so `A | B` and `B | A` are one type.  An
// error is a class or a struct that implements the builtin trait `Raisable`
// (`view fn message() -> Str`), and no two members of a set are related by
// inheritance (a subclass goes into the set as its base class).
//
// The four rules, checked here:
//   1. every error that can leave a function is in its declared set:
//      `raise`, a `try`'s covered expressions, a `raise` of a set value and
//      a `return` of a result whose set is larger (checkErrorsLeave);
//   2. a result is never dropped by an expression statement
//      (checkResultUsed);
//   3. `raise` takes only errors (visitRaiseStmt);
//   4. error sets are part of every signature (resolveFallibleAnnotation,
//      the trait and override checks).
// A `try` unwraps what it covers (coverResult): its operand when that is a
// result, and every call or `await` inside it whose result is used where a
// result is not expected.  A `match` on a result or a set value is in
// result mode (checkResultMatch).

#include "Names.h"
#include "Sema.h"
#include "SemaInternal.h"

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace paykan {
namespace sema {

namespace {

/// Whether @p ty, an annotation, is a result written with `!` (a parsed
/// FallibleType, or an instance's copy of one), not a canonical result a
/// type argument put there.
bool writtenFallible(const ast::ASTContext &ctx, const ast::Type *ty) {
  return ty && ast::isa<ast::FallibleType>(ty) && !ctx.isInternedResultType(ty);
}

/// @p arm as it would be written marked, naming the type spelled @p ty:
/// `! e: inout Status`.
std::string markedArmText(const ast::MatchArm *arm, const std::string &ty) {
  std::string text = "! ";
  if (arm->hasBinding())
    text += arm->getBinding() + ": ";
  if (arm->getMode() != ast::ParamMode::Value)
    text += std::string(ast::paramModeName(arm->getMode())) + " ";
  return text + ty;
}

} // namespace

std::string detail::writtenName(const std::string &name) {
  std::string out;
  size_t depth = 0;
  for (const char c : name) {
    depth += c == '<';
    if (!depth)
      out += c;
    depth -= depth && c == '>';
  }
  return out;
}

std::string detail::article(const std::string &spelling) {
  // An array's name, `[int; 3]`, is read as the array it is.
  const char c = spelling.empty() ? 'x' : spelling.front();
  return std::string(std::string_view("aeiouAEIOU[").find(c) !=
                             std::string_view::npos
                         ? "an '"
                         : "a '") +
         spelling + "'";
}

bool detail::isCallish(const ast::Expr *e) {
  if (ast::isa<ast::CallExpr>(e) || ast::isa<ast::MethodCallExpr>(e) ||
      ast::isa<ast::CallValueExpr>(e))
    return true;
  const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
  return u && u->getOpcode() == ast::UnaryOpcode::Await;
}

namespace {
using detail::article;
using detail::isCallish;
using detail::writtenName;
} // namespace

// -- Sets

std::vector<ast::Type *> Sema::errorsOf(ast::Type *ty) {
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty))
    return ft->getErrorTypes();
  if (auto *st = ast::dyn_cast<ast::ErrorSetType>(ty))
    return st->getMembers();
  return {ty};
}

ast::Type *Sema::memberInto(ast::Type *x, const std::vector<ast::Type *> &set) {
  for (ast::Type *m : set)
    if (m == x)
      return m;
  if (auto *ct = ast::dyn_cast<ast::ClassType>(x))
    for (ast::Type *m : set)
      if (auto *mc = ast::dyn_cast<ast::ClassType>(m);
          mc && ct->isSubtypeOf(mc))
        return m;
  return nullptr;
}

std::vector<ast::Type *>
Sema::withMembers(std::vector<ast::Type *> set,
                  const std::vector<ast::Type *> &added) {
  for (ast::Type *u : added) {
    if (memberInto(u, set))
      continue;
    std::erase_if(set, [&](ast::Type *m) { return memberInto(m, {u}); });
    set.push_back(u);
  }
  return set;
}

bool Sema::canNameError(ast::Type *ty, bool publicExit) {
  if (CurrentOrigin && moduleOf(ty).empty())
    return false;
  // (privateTypeIn notes a private member of a set for its own message.)
  const bool savedInSet = std::exchange(PrivateInErrorSet, false);
  const std::string priv = privateTypeIn(ty);
  PrivateInErrorSet = savedInSet;
  if (priv.empty())
    return true;
  if (publicExit)
    return false;
  // The code is its module's: another module's template, checked here,
  // names that module's private types and no others.
  if (CurrentOrigin) {
    auto origin = ImportedTypeOrigins.find(priv);
    return origin != ImportedTypeOrigins.end() &&
           origin->second == CurrentOrigin->Module;
  }
  return !isOthersPrivateType(priv);
}

std::vector<ast::Type *>
Sema::unfitMembers(const std::vector<ast::Type *> &src,
                   const std::vector<ast::Type *> &dst) {
  std::vector<ast::Type *> out;
  for (ast::Type *m : src)
    if (!memberInto(m, dst))
      out.push_back(m);
  return out;
}

std::string Sema::quotedList(const std::vector<ast::Type *> &types) {
  std::string s;
  for (size_t i = 0; i < types.size(); ++i) {
    if (i)
      s += i + 1 == types.size() ? " and " : ", ";
    s += "'" + typeName(types[i]) + "'";
  }
  return s;
}

bool Sema::resultAssignable(ast::Type *dst, ast::Type *src) const {
  if (auto *df = ast::dyn_cast<ast::FallibleType>(dst)) {
    // Widening: the same success, a set that fits.
    if (auto *sf = ast::dyn_cast<ast::FallibleType>(src);
        sf && sf->getSuccessType() == df->getSuccessType())
      return unfitMembers(sf->getErrorTypes(), df->getErrorTypes()).empty();
    // A value of the success type is a success (a result as the success
    // of a nested one, too).  `! E` takes no value, and an error is never
    // a result: it leaves by `raise`.
    if (df->getSuccessType() == Ctx.getVoidTy() ||
        ast::isa<ast::ErrorSetType>(src))
      return false;
    return isAssignable(df->getSuccessType(), src);
  }
  if (auto *ds = ast::dyn_cast<ast::ErrorSetType>(dst)) {
    // An error into a set value holding it, a set value into a larger one.
    if (ast::isa<ast::FallibleType>(src) ||
        (!ast::isa<ast::ErrorSetType>(src) && !ast::isa<ast::ClassType>(src) &&
         !ast::isa<ast::StructType>(src)))
      return false;
    return unfitMembers(errorsOf(src), ds->getMembers()).empty();
  }
  return false;
}

bool Sema::resolveErrorMembers(const std::vector<ast::Type *> &written,
                               const std::string &setText,
                               ast::SourceLocation loc,
                               const TypeContext &context,
                               std::vector<ast::Type *> &out) {
  bool ok = true;
  // The members as written, each once.
  std::vector<ast::Type *> all;
  // (A requirement's for a block is the block's, and a bound's for a use
  // the use's: what their arguments make wrong in a member, the member's
  // own bounds, its Raisable or two members made one, is at it.)
  const bool forUse = resolvingForUse();
  for (ast::Type *w : written) {
    const ast::SourceLocation at =
        w->getLocation().isValid() && !forUse ? w->getLocation() : loc;
    // A member takes no qualifier (the parser's rule): its slot's form is
    // dropped, and the success's is the result's.
    ast::Type *m = resolveSlot(w, at, context).Ty;
    if (!m) {
      ok = false;
      continue;
    }
    if (std::find(all.begin(), all.end(), m) != all.end()) {
      error(at, "'" + typeName(m) + "' is named twice in " + setText);
      ok = false;
      continue;
    }
    all.push_back(m);
    PendingRaisable p{m, setText, at};
    if (RaisablesKnown) {
      if (!checkMemberRaisable(p))
        ok = false;
    } else {
      if (CheckingBoundsOf && ast::isa<ast::TraitDecl>(CheckingBoundsOf))
        p.Of = CheckingBoundsOf;
      PendingRaisables.push_back(std::move(p));
    }
  }
  if (!ok)
    return false;
  out = ast::ASTContext::canonicalMembers(all);
  return true;
}

bool Sema::checkUnrelatedMembers(const std::vector<ast::Type *> &members,
                                 const std::string &setText, ast::Type *success,
                                 ast::SourceLocation loc,
                                 const std::vector<ast::Type *> &unresolved) {
  // A subclass goes into the set as its base, so every error has one tag.
  // An unresolved instance of a generic class derives from the first class
  // its template's chain reaches that is not generic, whatever its
  // arguments are, and no member derives from it.
  std::vector<std::pair<ast::Type *, ast::ClassType *>> subs;
  for (ast::Type *m : members)
    if (auto *sc = ast::dyn_cast<ast::ClassType>(m))
      subs.emplace_back(m, sc);
  for (ast::Type *u : unresolved)
    if (const auto *gt = ast::dyn_cast<ast::GenericType>(u))
      if (auto t = ClassTemplates.find(gt->getName());
          t != ClassTemplates.end())
        if (const TemplateAncestry up = templateAncestry(t->second);
            !up.ClassName.empty())
          if (ast::ClassType *super = Ctx.lookupClassType(up.ClassName))
            subs.emplace_back(u, super);
  // Each member's superclass chain is walked once, against the members by
  // class: a set of n members costs n walks, not n^2 (#531).  A member
  // under others is under the topmost of them, which no member is above,
  // so the set without every such member carries them all (#557).
  std::unordered_map<const ast::ClassType *, size_t> memberAt;
  for (size_t i = 0; i < members.size(); ++i)
    if (const auto *bc = ast::dyn_cast<ast::ClassType>(members[i]))
      memberAt.try_emplace(bc, i);
  std::vector<std::pair<ast::Type *, ast::Type *>> under; // (member, top)
  std::vector<ast::Type *> tops;
  for (const auto &[sub, sc] : subs) {
    const bool instance = sub != sc; // (sc is its template's superclass)
    ast::Type *top = nullptr;
    for (const ast::ClassType *c = instance ? sc : sc->getSuperClass(); c;
         c = c->getSuperClass())
      if (auto it = memberAt.find(c); it != memberAt.end())
        top = members[it->second];
    if (!top)
      continue;
    under.emplace_back(sub, top);
    if (std::find(tops.begin(), tops.end(), top) == tops.end())
      tops.push_back(top);
  }
  if (under.empty())
    return true;
  // `'S1' and 'Base' are both in X, and 'S1' is a subclass of 'Base'`, or
  // `'S1', 'S2' and 'Base' are all in X, and 'S1' and 'S2' are subclasses
  // of 'Base'`.
  std::vector<ast::Type *> named;
  std::vector<ast::Type *> rest = members;
  rest.insert(rest.end(), unresolved.begin(), unresolved.end());
  for (const auto &[sub, top] : under) {
    named.push_back(sub);
    std::erase(rest, sub);
  }
  std::string relation;
  for (size_t i = 0; i < tops.size(); ++i) {
    std::vector<ast::Type *> below;
    for (const auto &[sub, top] : under)
      if (top == tops[i])
        below.push_back(sub);
    if (i)
      relation += i + 1 == tops.size() ? " and " : ", ";
    relation +=
        quotedList(below) +
        (below.size() == 1 ? " is a subclass of '" : " are subclasses of '") +
        typeName(tops[i]) + "'";
  }
  named.insert(named.end(), tops.begin(), tops.end());
  std::string msg = quotedList(named);
  msg += named.size() > 2 ? " are all in " : " are both in ";
  msg += setText + ", and " + relation + ": ";
  // Code, as the result and the arms are written: another module's types
  // by its qualifier, and a module no import names imported first
  // (adviceName). (Spelled, not interned: @p success or an unresolved
  // member may be an annotation.)
  std::vector<std::string> imports;
  const std::string carrier =
      adviceName(typeName(Ctx.make<ast::FallibleType>(
                     ast::SourceLocation(), success,
                     ast::ASTContext::canonicalMembers(rest))),
                 imports);
  // The arms that test them are marked: `! Sub`.
  std::string arms;
  for (size_t i = 0; i < under.size(); ++i) {
    if (i)
      arms += i + 1 == under.size() ? " and " : ", ";
    arms += "'! " + adviceName(typeName(under[i].first), imports) + "'";
  }
  if (!imports.empty())
    msg += "with " + importList(imports) + " imported, ";
  msg += "'" + carrier + "' carries ";
  msg += under.size() > 1 ? "them, and " + arms + " arms match them"
                          : "it, and a " + arms + " arm matches it";
  error(loc, msg);
  return false;
}

ast::Type *Sema::resolveFallibleAnnotation(ast::FallibleType *ft,
                                           ast::SourceLocation loc,
                                           const TypeContext &context) {
  // (A requirement's for a block is the block's, and a bound's for a use
  // the use's: at it.)
  const ast::SourceLocation at =
      ft->getLocation().isValid() && !resolvingForUse() ? ft->getLocation()
                                                        : loc;
  // (A member its template wrote as a type parameter arrives with the
  // argument put in, as every part of an instance's annotation does: it is
  // resolved and checked Raisable here, as a written one is, and the bound
  // the template needs for it is asked by the archetype check.)
  const std::string setText = "'" + typeName(ft) + "'";
  // The members first: the success's qualifier is what the slot keeps.
  TypeContext what("the error set of " + setText);
  what.setNoTypeParam(); // no type parameter can stand there
  what.setFunction(context.function());
  std::vector<ast::Type *> members;
  if (!resolveErrorMembers(ft->getErrorTypes(), setText, at, what, members))
    return nullptr;
  ast::Type *success = ft->getSuccessType();
  if (auto *bt = ast::dyn_cast<ast::BuiltinType>(success);
      bt && bt->getTypeKind() == ast::BuiltinType::Void) {
    typeSlot() = {};
    success = Ctx.getVoidTy();
  } else {
    // Held as a variant's field is (docs/language/07-enums.md).
    success = resolveType(success, loc, context);
    if (!success)
      return nullptr;
    if (success == Ctx.getVoidTy()) {
      std::vector<std::string> imports;
      const std::string code = adviceName(
          typeName(Ctx.getFallibleType(Ctx.getVoidTy(), members)), imports);
      error(at, context.str() + " cannot have type 'void ! ...': " +
                    importsFirst(imports) + "write '" + code + "'");
      return nullptr;
    }
    // (A cell is allowed: it is move-only, so the result holding it is too,
    // and no copy of the result shares it.)
  }
  if (!checkUnrelatedMembers(members, setText, success, at))
    return nullptr;
  ast::Type *canonical = Ctx.getFallibleType(success, std::move(members));
  ResolvedTypes.insert(canonical);
  return canonical;
}

// -- Raisable

bool Sema::isRaisable(ast::Type *ty) {
  if (!ty)
    return false;
  if (ast::isa<ast::ErrorSetType>(ty))
    return true;
  if (!ast::isa<ast::ClassType>(ty) && !ast::isa<ast::StructType>(ty) &&
      !ast::isa<ast::EnumType>(ty))
    return false;
  if (hasBuiltinTraitImpl(ty, names::kTraitRaisable))
    return true;
  auto t = Traits.find(names::kTraitRaisable);
  return t != Traits.end() && traitImplOwner(ty, TraitRef{&t->second, {}});
}

bool Sema::checkMemberRaisable(const PendingRaisable &p) {
  if (isRaisable(p.Member))
    return true;
  // A member a template wrote as a type parameter: the bound it needs,
  // reported at the template by the archetype check (`E is Raisable`).
  noteArchetypeRaisable(p.Loc, p.Member, "to name it in an error set");
  const std::string name = typeName(p.Member);
  std::string msg = "'" + name + "' in " + p.SetText +
                    " does not implement trait '" + names::kTraitRaisable + "'";
  // The program's own class or struct can list the trait, and be given
  // the methods it has not.
  if ((ast::isa<ast::ClassType>(p.Member) ||
       ast::isa<ast::StructType>(p.Member)) &&
      p.Member != Ctx.getStrTy() && p.Member != Ctx.getObjTy() &&
      name.find('<') == std::string::npos) {
    const std::string fix = isListFix(name, names::kTraitRaisable);
    auto t = Traits.find(names::kTraitRaisable);
    if (!fix.empty() && t != Traits.end()) {
      msg += ": " + fix;
      auto *ct = ast::dyn_cast<ast::ClassType>(p.Member);
      auto *st = ast::dyn_cast<ast::StructType>(p.Member);
      std::string missing;
      for (const ast::FuncDecl *req : t->second.Decl->getMethods())
        if (!(ct ? ct->findMethod(req->getName())
                 : st->findMethod(req->getName())))
          missing +=
              std::string(missing.empty() ? "" : "' and '") +
              signatureAdvice(req, {{std::string(names::kSelfType), p.Member}});
      if (!missing.empty())
        msg += ", and add '" + missing + "' in an 'impl " + name + "' block";
    }
  }
  error(p.Loc, msg);
  return false;
}

bool Sema::checkPendingRaisables() {
  RaisablesKnown = true;
  bool ok = true;
  std::vector<PendingRaisable> pending = std::exchange(PendingRaisables, {});
  // One a trait's own requirement names: the trait is wrong for every
  // block (checkWaitingBlocks).
  for (const PendingRaisable &p : pending)
    if (!checkMemberRaisable(p)) {
      ok = false;
      if (p.Of)
        BadBounds.insert(p.Of);
    }
  return ok;
}

// -- Where an error leaves

const char *Sema::closedExit() const {
  if (ParallelStack.size() > ReturnParallelBase)
    return "a 'parallel for' body";
  if (LockDepth > ReturnLockBase)
    return "a 'lock' block";
  return nullptr;
}

Sema::ErrorExit Sema::errorExit() {
  ErrorExit x;
  ast::Type *ret = CurrentReturnType;
  const bool lambda = !CurrentResult.Fn && !LambdaStack.empty();
  const ast::FuncDecl *fn = CurrentResult.Fn;
  if (!lambda && !fn)
    return x; // outside any function
  x.K = ErrorExit::Kind::Function;
  const bool borrowed = CurrentResult.Mode != ast::ParamMode::Value;
  if (ret && ast::isa<ast::FallibleType>(ret) && !borrowed) {
    auto *ft = ast::cast<ast::FallibleType>(ret);
    x.Declared = ft->getErrorTypes();
    x.Success = ft->getSuccessType();
  } else {
    x.Success = ret ? ret : Ctx.getVoidTy();
  }
  x.Inferred = !ret && (lambda ? LambdaStack.back().Node->hasInferredResult()
                               : fn->hasInferredResult());
  if (ret && ret != Ctx.getVoidTy())
    x.Arrow =
        std::string("-> ") +
        (borrowed ? std::string(ast::paramModeName(CurrentResult.Mode)) + " "
                  : "") +
        typeName(ret);
  if (lambda) {
    x.Who = "the lambda";
    auto e = LambdaExpectations.find(LambdaStack.back().Node);
    if (e != LambdaExpectations.end()) {
      // Compared exactly: the expected result's set is the most it
      // may declare.
      x.K = ErrorExit::Kind::Fixed;
      x.Reason = e->second.How;
      x.Expected = e->second.Type->getReturnType();
      if (auto *rf =
              ast::dyn_cast<ast::FallibleType>(e->second.Type->getReturnType()))
        x.Ceiling = rf->getErrorTypes();
    }
    return x;
  }
  const bool method = CurrentClassCtx && !CurrentClassCtx->MethodName.empty();
  const std::string name = method ? CurrentClassCtx->MethodName
                                  : writtenName(displayName(fn->getName()));
  x.Who = "'" + name + "'";
  // As the public surface check reads it (declareFunctionSignature, a
  // class's and a block's methods), in the module that declares it: an
  // instance of another module's template, checked here, is named under
  // that module's hidden qualifier (`$lib::_gen<int>`, `$lib::_Box<int>`).
  auto declared = [&](const std::string &n) {
    if (!CurrentOrigin)
      return n;
    const std::string home =
        hiddenQualifier(CurrentOrigin->Module) + names::kQualSep;
    return n.starts_with(home) ? n.substr(home.size()) : n;
  };
  if (method) {
    const std::string owner =
        CurrentClassCtx->ClassType ? CurrentClassCtx->ClassType->getName()
        : CurrentClassCtx->value() ? typeName(CurrentClassCtx->value())
                                   : std::string();
    x.Public = !names::isPrivateName(name) && !isModuleOwnName(declared(owner));
  } else {
    x.Public = isPublicFunction(declared(fn->getName()));
  }
  if (!method && fn->getName() == names::kMain) {
    x.K = ErrorExit::Kind::Main;
    return x;
  }
  if (method && name == names::kMethodInit) {
    x.K = ErrorExit::Kind::Init;
    return x;
  }
  if (method && name == names::kMethodDeinit) {
    x.K = ErrorExit::Kind::Deinit;
    return x;
  }
  if (borrowed) {
    x.K = ErrorExit::Kind::Fixed;
    x.Reason = "a borrowed result ('" + x.Arrow + "') cannot fail";
    return x;
  }
  return x;
}

void Sema::limitErrorExit(ErrorExit &x) {
  // A method's set, which another rule may fix: computed only for an error
  // that does not fit it, as it walks the module's classes.
  const ast::FuncDecl *fn = CurrentResult.Fn;
  if (x.K != ErrorExit::Kind::Function || !fn || !CurrentClassCtx ||
      CurrentClassCtx->MethodName.empty())
    return;
  const std::string &name = CurrentClassCtx->MethodName;
  ast::Type *ret = CurrentReturnType;
  // The module's subclasses of the class whose method it is (a generic
  // one by its chain of superclasses), each after its superclasses.
  ast::ClassType *ct = CurrentClassCtx->ClassType;
  std::vector<std::pair<size_t, const ast::ClassDecl *>> byDepth;
  if (ct && Unit) {
    auto depth = [](const ast::ClassType *c) {
      size_t d = 0;
      for (; c; c = c->getSuperClass())
        ++d;
      return d;
    };
    for (const ast::ClassDecl *cd : Unit->getClassDecls())
      if (ast::ClassType *sub = Ctx.lookupClassType(cd->getName());
          sub && sub != ct && sub->isSubtypeOf(ct))
        byDepth.push_back({depth(sub), cd});
    for (const ast::ClassDecl *cd : Unit->getGenericClassDecls())
      if (derivesFrom(cd, ct)) {
        const TemplateAncestry up = templateAncestry(cd);
        const ast::ClassType *first =
            up.ClassName.empty() ? nullptr : Ctx.lookupClassType(up.ClassName);
        byDepth.push_back({depth(first) + up.Templates.size() + 1, cd});
      }
  }
  std::stable_sort(
      byDepth.begin(), byDepth.end(),
      [](const auto &a, const auto &b) { return a.first < b.first; });
  std::vector<const ast::ClassDecl *> subclasses;
  subclasses.reserve(byDepth.size());
  for (const auto &[d, cd] : byDepth)
    subclasses.push_back(cd);
  // An override, or a method another overrides: the same set exactly, as
  // one vtable slot has one result.
  auto overrides = [&] {
    if (!ct)
      return false;
    for (ast::ClassType *s = ct->getSuperClass(); s; s = s->getSuperClass())
      if (ast::MethodDecl *m = s->findMethod(name); m && m->isVirtual()) {
        x.K = ErrorExit::Kind::Fixed;
        x.Reason = "it overrides '" + displayName(s->getName()) + "." + name +
                   "' ('-> " + typeName(m->getReturnType()) + "')";
        return true;
      }
    for (const ast::ClassDecl *cd : subclasses)
      for (const ast::FuncDecl *m : cd->getMethods())
        if (m->getName() == name) {
          x.K = ErrorExit::Kind::Fixed;
          x.Reason = "it is overridden by '" + cd->getName() + "." + name +
                     "' ('-> " + typeName(ret) + "')";
          return true;
        }
    return false;
  };
  const ast::FuncDecl *decl = nullptr;
  const ast::ImplDecl *block = blockOfFunction(fn, decl);
  // A method of the class's body is in its vtable: that rule holds
  // whatever requirement it meets too.
  if (!block && overrides())
    return;
  // A trait implementation's method: its set fits the set of each
  // requirement it meets.  The type's trait blocks say which: the ones it
  // writes (`impl Source for F`), and the ones its `is` list stands for.
  // The method is in one of them, in another block of the type (`impl F {
  // ... }` beside `impl Source for F;`), or in the class's body (an
  // instance's, whose blocks are copies under its own name).
  std::string owner;
  if (block)
    owner = block->getTypeName();
  else if (ct)
    owner = ct->getName();
  // The types whose trait blocks count, in order: the owner, then each
  // subclass that inherits the method (one that declared it would
  // override it, or be refused) and meets its traits' requirements with
  // it.  An instance's blocks are found in one pass over the templates'.
  std::vector<std::string> types;
  if (!owner.empty())
    types.push_back(owner);
  for (const ast::ClassDecl *cd : subclasses)
    types.push_back(cd->getName());
  StringMap<std::vector<ast::ImplDecl *>> instanceBlocks;
  for (const std::string &t : types)
    instanceBlocks[t];
  for (const auto &[tmpl, blocks] : TemplateImpls)
    for (ast::ImplDecl *im : blocks)
      if (auto it = instanceBlocks.find(im->getTypeName());
          it != instanceBlocks.end())
        it->second.push_back(im);
  // Each block, with the subclass it is of (empty: the type's own).
  std::vector<std::pair<const ast::ImplDecl *, std::string>> traitBlocks;
  std::unordered_set<const ast::ImplDecl *> seenBlocks;
  auto add = [&](const ast::ImplDecl *im, const std::string &sub) {
    if (im->getTrait() && !im->isNegative() && seenBlocks.insert(im).second)
      traitBlocks.push_back({im, sub});
  };
  if (block)
    add(block, "");
  for (size_t i = 0; i < types.size(); ++i) {
    const std::string sub = i == 0 && !owner.empty() ? "" : types[i];
    if (auto it = ImplsByClass.find(types[i]); it != ImplsByClass.end())
      for (const ast::ImplDecl *im : it->second)
        if (im->getTypeName() == types[i])
          add(im, sub);
    for (const ast::ImplDecl *im : instanceBlocks[types[i]])
      add(im, sub);
  }
  // The requirements it meets, each once (named for the type that meets it
  // first: its own, or a subclass's after any superclass's), and the
  // errors each of their sets takes: an error fits two sets when it goes
  // into a member of each, so into the more derived of two related members
  // (single inheritance: no error goes into two unrelated classes).
  std::unordered_set<const ast::FuncDecl *> met;
  std::vector<std::string> reasons;
  for (const auto &[tb, sub] : traitBlocks) {
    const std::string trait = traitAnnotationName(tb->getTrait());
    auto t = Traits.find(trait);
    if (t == Traits.end())
      continue;
    // As the block meets it: its `Self` and the trait's arguments put in
    // (checkTraitImpl resolved it so), a template's by the copy of the
    // instance whose code this is.  Else as the trait writes it.
    auto said = BlockTraits.find(tb);
    if (ast::Type *self = ct ? ct : CurrentClassCtx->value();
        said == BlockTraits.end() && self)
      if (auto copies = ImplsByClass.find(typeName(self));
          copies != ImplsByClass.end())
        for (const ast::ImplDecl *copy : copies->second)
          if (auto of = ImplCopyOf.find(copy);
              of != ImplCopyOf.end() && of->second == tb)
            said = BlockTraits.find(copy);
    for (const ast::FuncDecl *req : t->second.Decl->getMethods()) {
      if (req->getName() != name)
        continue;
      if (!met.insert(req).second)
        break;
      ast::Type *ret = const_cast<ast::Type *>(req->getReturnType());
      std::string shown = trait;
      std::string spelled = ret ? typeName(ret) : "";
      bool resolved = false;
      if (said != BlockTraits.end()) {
        const TraitRef &tr = said->second.second;
        Subst subst{{std::string(names::kSelfType), said->second.first}};
        const auto &params = tr.Trait->Decl->getTypeParams();
        for (size_t i = 0; i < params.size() && i < tr.Args.size(); ++i)
          subst[*params[i]] = tr.Args[i];
        const std::optional<RequiredSig> *met =
            requiredSigOf(said->second.first, req, tr.Args);
        resolved = met && met->has_value();
        if (resolved) {
          const RequiredSig &sig = **met;
          // Spelled as written, with the arguments put in.
          if (ret)
            spelled = typeName(ast::ASTCloner(Ctx, subst).cloneType(ret));
          ret = sig.Ret;
          shown = traitRefName(tr);
        }
      }
      std::string reason = "'" + shown;
      reason += "." + name + "' ('";
      if (ret)
        reason += "-> " + spelled;
      reason += "')";
      if (!sub.empty())
        reason += " for '" + sub + "'";
      reasons.push_back(std::move(reason));
      auto *rf = ret ? ast::dyn_cast<ast::FallibleType>(ret) : nullptr;
      // Its members, or the trait's by name.
      std::vector<ast::Type *> set;
      if (rf)
        for (ast::Type *m : rf->getErrorTypes())
          if (ast::Type *r = resolved ? m : Ctx.lookupType(typeName(m)))
            set.push_back(r);
      if (reasons.size() == 1) {
        x.Ceiling = std::move(set);
      } else {
        std::vector<ast::Type *> both;
        for (ast::Type *a : x.Ceiling)
          for (ast::Type *b : set) {
            ast::Type *lower = memberInto(a, {b})   ? a
                               : memberInto(b, {a}) ? b
                                                    : nullptr;
            if (lower &&
                std::find(both.begin(), both.end(), lower) == both.end())
              both.push_back(lower);
          }
        x.Ceiling = std::move(both);
      }
      break;
    }
  }
  if (!reasons.empty()) {
    // `'A.read' ('-> Str ! E'), 'B.read' ('-> Str ! E') and ...`.
    x.Reason = "it implements ";
    for (size_t i = 0; i < reasons.size(); ++i)
      x.Reason += (i == 0                    ? ""
                   : i + 1 == reasons.size() ? " and "
                                             : ", ") +
                  reasons[i];
    x.K = ErrorExit::Kind::Fixed;
    return;
  }
  if (block)
    overrides();
}

bool Sema::declarableErrors(const ErrorExit &x,
                            const std::vector<ast::Type *> &added,
                            std::vector<ast::Type *> &out,
                            std::vector<ast::Type *> &replaced) {
  out.clear();
  replaced.clear();
  const bool ceiling = x.K == ErrorExit::Kind::Fixed;
  for (ast::Type *u : added) {
    // An instance's type argument is the template's parameter, which a set
    // cannot name yet: no declaration would hold in every instance (#558).
    if (CurrentInstanceArgs &&
        std::any_of(CurrentInstanceArgs->begin(), CurrentInstanceArgs->end(),
                    [&](ast::Type *arg) {
                      const auto *qt = ast::dyn_cast<ast::QualifiedType>(arg);
                      return (qt ? qt->getInnerType() : arg) == u;
                    }))
      return false;
    ast::Type *named = nullptr;
    if (canNameError(u, x.Public)) {
      named = u;
    } else if (auto *ct = ast::dyn_cast<ast::ClassType>(u)) {
      for (ast::ClassType *c = ct->getSuperClass(); c; c = c->getSuperClass())
        if (isRaisable(c) && canNameError(c, x.Public)) {
          named = c;
          break;
        }
    }
    // A base above the ceiling's member does not go into it, nor does any
    // class above that base.
    if (!named || (ceiling && !memberInto(named, x.Ceiling)))
      return false;
    if (named != u)
      replaced.push_back(u);
    out.push_back(named);
  }
  return true;
}

namespace {
/// How the advice names what it declares: `it`, `them`, or, where
/// declarableErrors passed some for a base, `a base class of it` and
/// `them, with a base class for '_H'`.
std::string declaredWhat(bool several, const std::vector<ast::Type *> &replaced,
                         const std::string &replacedList) {
  if (replaced.empty())
    return several ? "them" : "it";
  if (!several)
    return "a base class of it";
  return "them, with a base class for " + replacedList;
}
} // namespace

bool Sema::checkErrorsLeave(const std::vector<ast::Type *> &errs,
                            const std::string &source,
                            ast::SourceLocation loc) {
  ErrorExit x = errorExit();
  std::vector<ast::Type *> unfit = unfitMembers(errs, x.Declared);
  if (unfit.empty())
    return true;
  limitErrorExit(x);
  // `'A' and 'B' from 'fab' are not handled, and `.
  auto head = [&](const std::vector<ast::Type *> &some) {
    return quotedList(some) + " from " + source +
           (some.size() > 1 ? " are" : " is") + " not handled, and ";
  };
  std::string msg = head(unfit);
  const char *them = unfit.size() > 1 ? "them" : "it";
  switch (x.K) {
  case ErrorExit::Kind::Outside:
    return true; // the `try` or `raise` itself was reported
  case ErrorExit::Kind::Main:
    msg += "'main' cannot fail: handle " + std::string(them) + " with 'match'";
    break;
  case ErrorExit::Kind::Init:
    msg += "an initializer cannot fail: handle " + std::string(them) +
           " with 'match', or check in a 'static fn' that makes the object";
    break;
  case ErrorExit::Kind::Deinit:
    msg += "a '__deinit__' cannot fail: handle " + std::string(them) +
           " with 'match'";
    break;
  case ErrorExit::Kind::Fixed: {
    // An error the set it is fixed to takes may be declared (a trait's
    // requirement lets the implementation declare it); one it does not
    // take is handled, and said so apart from the others (#539).
    const std::vector<ast::Type *> outside =
        x.Ceiling.empty() ? unfit : unfitMembers(unfit, x.Ceiling);
    if (!outside.empty()) {
      const char *those = outside.size() > 1 ? "them" : "it";
      error(loc, head(outside) + x.Who + " cannot return " + those + ": " +
                     x.Reason + ": handle " + those + " with 'match'");
      if (outside.size() == unfit.size())
        return false;
      std::erase_if(unfit, [&](ast::Type *t) {
        return std::find(outside.begin(), outside.end(), t) != outside.end();
      });
      msg = head(unfit);
      them = unfit.size() > 1 ? "them" : "it";
    }
    [[fallthrough]];
  }
  case ErrorExit::Kind::Function: {
    const bool several = unfit.size() > 1;
    // The advice names only errors the function can name: an error it
    // cannot is passed for the nearest base it can, and with none there is
    // no declaration to advise.
    std::vector<ast::Type *> declarable;
    std::vector<ast::Type *> replaced;
    const bool canDeclare = declarableErrors(x, unfit, declarable, replaced);
    // Its result is the expression's type, known at its `return`.
    if (x.Inferred) {
      InferredExitErrors.push_back({exitOwner(), loc, msg + x.Who, unfit,
                                    std::move(declarable), canDeclare,
                                    std::move(replaced)});
      return false;
    }
    msg += x.Who + " does not return " + them + " (" +
           (x.Arrow.empty() ? std::string("it returns nothing")
                            : "'" + x.Arrow + "'") +
           "): handle " + them + " with 'match'";
    if (canDeclare) {
      // Code: another module's errors by its qualifier, and a module no
      // import names imported first (adviceName).  A lambda's result is
      // the one it is expected to have (#548).
      std::vector<std::string> imports;
      const std::string advice =
          "-> " +
          adviceName(typeName(x.Expected
                                  ? x.Expected
                                  : Ctx.getFallibleType(
                                        x.Success,
                                        withMembers(x.Declared, declarable))),
                     imports);
      msg +=
          ", or " + importsFirst(imports) + "declare " +
          (x.Expected ? std::string("the expected result")
                      : declaredWhat(several, replaced, quotedList(replaced))) +
          " ('" + advice + "')";
    }
    break;
  }
  }
  error(loc, msg);
  return false;
}

const void *Sema::exitOwner() const {
  if (!CurrentResult.Fn && !LambdaStack.empty())
    return LambdaStack.back().Node;
  return CurrentResult.Fn;
}

void Sema::reportInferredExits(ast::Type *result) {
  const void *owner = exitOwner();
  auto mine = [&](const InferredExitError &p) { return p.Owner == owner; };
  // The result written out, its set holding every error its expression
  // lets leave, so that the advice applied compiles.
  // An error the function cannot name is passed for the nearest base it
  // can (declarableErrors); with none, there is no result to advise.
  // A lambda's is the result it is expected to have, which every error
  // left to declare fits (checkErrorsLeave) (#548).
  std::string advice;
  std::vector<std::string> imports;
  const ErrorExit x = errorExit();
  if (result && result != Ctx.getVoidTy() &&
      std::all_of(InferredExitErrors.begin(), InferredExitErrors.end(),
                  [&](const InferredExitError &p) {
                    return !mine(p) || p.CanDeclare;
                  })) {
    auto *ft = ast::dyn_cast<ast::FallibleType>(result);
    std::vector<ast::Type *> declared;
    if (ft)
      declared = ft->getErrorTypes();
    for (const InferredExitError &p : InferredExitErrors)
      if (mine(p))
        declared = withMembers(std::move(declared), p.Declarable);
    advice =
        "-> " +
        adviceName(typeName(x.Expected ? x.Expected
                                       : Ctx.getFallibleType(
                                             ft ? ft->getSuccessType() : result,
                                             declared)),
                   imports);
  }
  for (const InferredExitError &p : InferredExitErrors) {
    if (!mine(p))
      continue;
    const char *them = p.Unfit.size() > 1 ? "them" : "it";
    std::string msg = p.Head;
    msg += " does not return ";
    msg += them;
    msg += " (its result is inferred, and an error set never is): handle ";
    msg += them;
    msg += " with 'match'";
    if (!advice.empty()) {
      msg += ", or " + importsFirst(imports) + "declare ";
      msg += x.Expected ? std::string("the expected result")
                        : declaredWhat(p.Unfit.size() > 1, p.Replaced,
                                       quotedList(p.Replaced));
      msg += " ('" + advice + "')";
    }
    error(p.Loc, msg);
  }
  std::erase_if(InferredExitErrors, mine);
}

// -- `try`

std::string Sema::errorSource(const ast::Expr *e) const {
  if (const auto *c = ast::dyn_cast<ast::CallExpr>(e))
    return "'" +
           (c->calleeIsValue() ? c->getCalleeName()
                               : writtenName(displayName(c->getCalleeName()))) +
           "'";
  if (const auto *m = ast::dyn_cast<ast::MethodCallExpr>(e))
    return "'" + m->getMethodName() + "'";
  if (const auto *v = ast::dyn_cast<ast::CallValueExpr>(e))
    return "'" + placeText(v->getCallee()) + "'";
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e)) {
    if (u->getOpcode() == ast::UnaryOpcode::Await)
      return "the awaited future";
    if (u->getOpcode() == ast::UnaryOpcode::Move)
      return errorSource(u->getOperand());
  }
  if (const auto *id = ast::dyn_cast<ast::Identifier>(e)) {
    // An `e: _` binding's set came from its match's subject.
    if (CurrentScope)
      if (auto it = SetValueSources.find(varKey(id->getName()));
          it != SetValueSources.end())
        return it->second;
  }
  return "'" + placeText(e) + "'";
}

void Sema::instanceParamBounds(const std::vector<const std::string *> *&params,
                               const ast::TypeParamBounds *&bounds,
                               const ast::TypeParamBounds **block) const {
  const ast::Decl *tmpl = InstantiatingTemplates.back().Template;
  if (const auto *fd = ast::dyn_cast<ast::FuncDecl>(tmpl)) {
    params = &fd->getTypeParams();
    bounds = &fd->getTypeParamBounds();
    return;
  }
  if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl)) {
    params = &cd->getTypeParams();
    bounds = &cd->getTypeParamBounds();
  } else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl)) {
    params = &sd->getTypeParams();
    bounds = &sd->getTypeParamBounds();
  } else {
    return;
  }
  // The block the method being checked is in: its parameters are the
  // type's by position (its records name them so: cloneImplFor).
  if (block)
    if (auto it = ImplMethodBlocks.find(enclosingFunction());
        it != ImplMethodBlocks.end())
      *block = &it->second->getTypeParamBounds();
}

const ast::FuncDecl *Sema::boundRequirement(const ast::MethodCallExpr *call,
                                            std::string *trait,
                                            const std::string **receiverHead,
                                            bool anyTrait) const {
  ast::Type *recv = call->getReceiver()->getResolvedType();
  if (!recv || InstantiatingTemplates.empty() || !CurrentInstanceArgs)
    return nullptr;
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(recv))
    recv = qt->getInnerType();
  const std::vector<const std::string *> *params = nullptr;
  const ast::TypeParamBounds *bounds = nullptr;
  const ast::TypeParamBounds *block = nullptr;
  instanceParamBounds(params, bounds, &block);
  if (!params || !bounds)
    return nullptr;
  // The type parameters whose argument is the receiver's type and whose
  // bound requires the method, with the requirement: first, so that the
  // receiver is read only where it may matter (a chain of other calls
  // reads none of its receivers).
  struct Candidate {
    const std::string *Param;
    const ast::FuncDecl *Req;
    const std::string *Trait;
  };
  std::vector<Candidate> candidates;
  const std::vector<ast::Type *> &args = *CurrentInstanceArgs;
  for (size_t i = 0; i < params->size() && i < args.size(); ++i) {
    ast::Type *arg = args[i];
    if (auto *qt = ast::dyn_cast<ast::QualifiedType>(arg))
      arg = qt->getInnerType();
    if (arg != recv)
      continue;
    auto add = [&](const std::vector<ast::Type *> &list) {
      for (const ast::Type *bound : list) {
        auto t = Traits.find(traitAnnotationName(bound));
        if (t == Traits.end() ||
            (!anyTrait &&
             (t->second.IsBuiltin || !t->second.Decl->getTypeParams().empty())))
          continue;
        for (const ast::FuncDecl *req : t->second.Decl->getMethods())
          if (req->getName() == call->getMethodName())
            candidates.push_back({(*params)[i], req, &t->first});
      }
    };
    // The template's bounds, and its block's (a class with none of its own
    // has an empty list).
    if (i < bounds->size())
      add((*bounds)[i]);
    if (block && i < block->size())
      add((*block)[i]);
  }
  if (candidates.empty())
    return nullptr;
  // Only on positive evidence: a receiver the template writes as the
  // bounded parameter.  Another (`s` with `s: S`, `p.0` with `p: (S, T)`,
  // `self`) calls its own method in the template, whatever its type is in
  // this instance.
  const std::string *head = typeIsParam(call->getReceiver());
  if (receiverHead)
    *receiverHead = head;
  for (const Candidate &c : candidates)
    if (head && *c.Param == *head) {
      if (trait)
        *trait = *c.Trait;
      return c.Req;
    }
  return nullptr;
}

ast::Type *Sema::throughBound(ast::Expr *e, ast::Type *ty) {
  auto *call = ast::cast<ast::MethodCallExpr>(e);
  std::string trait;
  const ast::FuncDecl *req = boundRequirement(call, &trait);
  if (!req)
    return ty;
  // Of a trait whose own checks failed: the call is a follow-on of that
  // error.
  if (auto t = Traits.find(trait);
      t != Traits.end() &&
      (t->second.Erroneous || BadBounds.count(t->second.Decl))) {
    ++SuppressedFollowOns;
    return nullptr;
  }
  ast::Type *recv = call->getReceiver()->getResolvedType();
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(recv))
    recv = qt->getInnerType();
  // As the receiver's block met it, which reported what does not resolve;
  // an archetype, which has no block, as the trait writes it.
  RequiredSig sig;
  if (const std::optional<RequiredSig> *met = requiredSigOf(recv, req)) {
    if (!*met)
      return ty;
    sig = **met;
  } else if (Subst subst{{std::string(names::kSelfType), recv}};
             !resolveRequirement(req, subst, trait, sig)) {
    return ty;
  }
  if (!sig.Ret)
    return ty;
  // The requirement's result, when the implementation's converts to it (its
  // own set is no larger: checked at its `impl` block).
  if (sig.Ret != ty && ast::isa<ast::FallibleType>(sig.Ret) &&
      resultAssignable(sig.Ret, ty)) {
    e->setResolvedType(sig.Ret);
    return sig.Ret;
  }
  return ty;
}

std::string Sema::tryOfPlaceText(const ast::Expr *p) {
  ast::Type *ty = const_cast<ast::Expr *>(p)->getResolvedType();
  if (ty && isCopyablePart(ty, qualifierOf(p)))
    return "(try " + placeText(p) + ")";
  const auto *id = ast::dyn_cast<ast::Identifier>(p);
  if (!id || !isOwnedBinder(id) || LoopDepth > 0)
    return "";
  // Its last use: no later statement of the blocks around names it.
  for (const auto &[stmts, i] : StmtCursor)
    for (size_t j = i + 1; j < stmts->size(); ++j)
      if (detail::stmtMentions((*stmts)[j], id->getName()))
        return "";
  return "(try move " + id->getName() + ")";
}

ast::Type *Sema::coverResult(ast::Expr *e, ast::Type *ty) {
  auto *ft = ast::dyn_cast<ast::FallibleType>(ty);
  if (!ft || !isCallish(e) || TryStack.empty() || !TryStack.back().Try)
    return ty;
  TryFrame &frame = TryStack.back();
  // Passed as it is to a slot that takes a result.
  if (auto x = CoverExpectations.find(e); x != CoverExpectations.end()) {
    ast::Type *want = x->second;
    CoverExpectations.erase(x);
    if (want && ast::isa<ast::FallibleType>(ast::stripOptional(want)))
      return ty;
  }
  if (std::find(frame.Covered.begin(), frame.Covered.end(), e) !=
      frame.Covered.end())
    return ft->getSuccessType(); // visited again (an inference)
  frame.Covered.push_back(e);
  frame.CoveredTypes.push_back(ty);
  if (!frame.Closed) {
    checkErrorsLeave(ft->getErrorTypes(), errorSource(e), e->getLocation());
    // A failing `try` leaves here: every task is awaited or moved by now.
    // Reported once per `try`.
    if (!frame.TasksReported) {
      const size_t before = Diags.getErrorCount();
      checkTasksAwaitedUpTo(FunctionScope ? FunctionScope->Parent : nullptr,
                            "try", frame.Try->getLocation());
      frame.TasksReported = Diags.getErrorCount() != before;
    }
  }
  return ft->getSuccessType();
}

ast::Type *Sema::ExprChecker::visitTryExpr(ast::TryExpr *node) {
  // Where it may leave from.
  bool closed = false;
  if (S.errorExit().K == ErrorExit::Kind::Outside) {
    S.error(node->getLocation(),
            "'try' is outside a function: it passes an error up to a caller");
    closed = true;
  } else if (const char *block = S.closedExit()) {
    S.error(node->getLocation(),
            std::string("'try' cannot pass an error out of ") + block +
                ": handle it with 'match' inside it");
    closed = true;
  }
  S.TryStack.push_back({node, {}, {}, closed, false});
  ast::Type *ty = visit(node->getOperand());
  TryFrame frame = std::move(S.TryStack.back());
  S.TryStack.pop_back();
  if (!ty)
    return nullptr;
  ast::Expr *operand = node->getOperand();
  // The operand itself, a place or any other expression of a result: read
  // into the `try` as into a variable (an owning slot), which keeps its
  // value's form (qualifierOf).  (A call unwrapped already gives its
  // success, which may be a result itself: it stays.)
  const bool operandCovered =
      std::find(frame.Covered.begin(), frame.Covered.end(), operand) !=
      frame.Covered.end();
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty); ft && !operandCovered) {
    if (!S.checkQualifiedFlow(S.qualifierOf(operand), operand,
                              "the value of 'try'", operand->getLocation()))
      return nullptr;
    // A borrow's value stays with its owner, as a `return` or a `raise` of
    // it does: only a Copyable result is copied out.
    if (S.sharesStorage(ty))
      if (std::string why = S.viewOf(operand);
          !why.empty() && !S.copiesArgumentForm(operand, ty)) {
        S.error(operand->getLocation(), why + "; 'try' cannot take its value");
        return nullptr;
      }
    frame.Covered.push_back(operand);
    frame.CoveredTypes.push_back(ty);
    if (!closed) {
      S.checkErrorsLeave(ft->getErrorTypes(), S.errorSource(operand),
                         operand->getLocation());
      if (!frame.TasksReported)
        S.checkTasksAwaitedUpTo(S.FunctionScope ? S.FunctionScope->Parent
                                                : nullptr,
                                "try", node->getLocation());
    }
    ty = ft->getSuccessType();
  }
  if (frame.Covered.empty()) {
    std::string msg = "'try' covers no result: ";
    if (auto *tt = ast::dyn_cast<ast::TaskType>(ty); tt && isCallish(operand)) {
      msg += S.errorSource(operand) + " returns a future ('" + typeName(tt) +
             "'); write 'try await' before the call";
    } else if (tt) {
      msg += "'" + placeText(operand) + "' is a future ('" + typeName(tt) +
             "'); write 'try await " + placeText(operand) + "'";
    } else if (isCallish(operand)) {
      msg += S.errorSource(operand) + " returns '" + typeName(ty) +
             "', which cannot fail";
    } else {
      msg += "'" + placeText(operand) + "' is " + article(typeName(ty)) +
             ", which cannot fail";
    }
    S.error(node->getLocation(), msg);
    return nullptr;
  }
  node->setCovered(std::move(frame.Covered), std::move(frame.CoveredTypes));
  if (closed)
    return nullptr;
  return ty;
}

// -- `raise`

bool Sema::visitRaiseStmt(ast::RaiseStmt *node) {
  ast::Expr *operand = node->getError();
  ErrorExit x = errorExit();
  // Where it cannot leave from.
  if (x.K == ErrorExit::Kind::Outside) {
    error(node->getLocation(), "'raise' is outside a function");
    return false;
  }
  if (const char *block = closedExit()) {
    error(node->getLocation(), std::string("'raise' cannot leave ") + block);
    return false;
  }
  if (x.K == ErrorExit::Kind::Init) {
    error(node->getLocation(),
          "'raise' cannot leave '__init__': an initializer cannot fail; check "
          "in a 'static fn' that makes the object");
    return false;
  }
  if (x.K == ErrorExit::Kind::Deinit) {
    error(node->getLocation(),
          "'raise' cannot leave '__deinit__': it runs as a value is "
          "destroyed, and cannot fail");
    return false;
  }
  ast::Type *ty = resolveExprType(operand);
  if (!ty)
    return false;
  // `fn(x: int) => raise E();`: the parser kept it as a lambda whose body
  // is this raise (docs/language/20-errors.md, "Rule 4").
  if (!CurrentResult.Fn && !LambdaStack.empty())
    if (ast::LambdaExpr *le = LambdaStack.back().Node;
        le->hasInferredResult() && le->getBody()->getStatements().size() == 1 &&
        le->getBody()->getStatements().front() == node && isRaisable(ty))
      return reportRaiseLambda(node, le, ty);
  // Rule 3: an error, never a result.  An `e: _` that may hold the success
  // says which arm is missing.
  if (const auto *id = ast::dyn_cast<ast::Identifier>(operand);
      id && ast::isa<ast::FallibleType>(ty))
    if (auto w = WildcardSuccess.find(varKey(id->getName()));
        w != WildcardSuccess.end()) {
      auto *subject = ast::cast<ast::FallibleType>(w->second);
      ast::Type *success = subject->getSuccessType();
      error(operand->getLocation(),
            success == Ctx.getVoidTy()
                ? "'" + id->getName() + "' may be the success of '" +
                      typeName(subject) +
                      "'; 'raise' takes only errors: add a 'void' arm before "
                      "'" +
                      id->getName() + ": _'"
                : "'" + id->getName() + "' may be the value ('" +
                      typeName(success) +
                      "'); 'raise' takes only errors: add " +
                      article(typeName(success)) + " arm before '" +
                      id->getName() + ": _'");
      return false;
    }
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty)) {
    const std::string subject = placeText(operand);
    std::string msg = "'raise' takes an error, and '" + subject +
                      "' is a result ('" + typeName(ty) +
                      "'): 'match' it, and raise in its error arm";
    // The advised `match` compiles as it stands only where the operand can
    // be moved and the empty success arm may fall through.
    const bool temporary = isCallish(operand);
    const bool movable = temporary || isOwnedBinder(operand);
    if (movable && x.Success == Ctx.getVoidTy()) {
      const std::string successArm =
          ft->getSuccessType() == Ctx.getVoidTy()
              ? std::string("void { }")
              : "v: " + typeName(ft->getSuccessType()) + " { }";
      msg += " ('match " + (temporary ? subject : "move " + subject) + " { " +
             successArm + " e: _ { raise e; } }')";
    }
    error(operand->getLocation(), msg);
    return false;
  }
  if (!isRaisable(ty)) {
    error(operand->getLocation(),
          std::string("'raise' takes an error, and '") + typeName(ty) +
              "' does not implement trait '" + names::kTraitRaisable + "'");
    return false;
  }
  // Ownership: a raise moves its operand, as a `return` does.
  {
    const ast::Expr *savedImplicit = std::exchange(ImplicitMoveSource, operand);
    const bool flows =
        checkQualifiedFlow(ast::Qualifier{}, operand, "the raised error",
                           operand->getLocation(), /*implicitMove=*/true);
    ImplicitMoveSource = savedImplicit;
    if (!flows)
      return false;
  }
  if (sharesStorage(ty))
    if (std::string why = viewOf(operand); !why.empty()) {
      error(operand->getLocation(), why + "; it cannot be raised");
      return false;
    }
  // Rule 1: the error is in the declared set.
  if (x.K == ErrorExit::Kind::Main) {
    error(node->getLocation(), "'raise' leaves 'main' with " +
                                   article(typeName(ty)) +
                                   ", and 'main' cannot fail");
    return false;
  }
  bool ok = true;
  if (ast::isa<ast::ErrorSetType>(ty)) {
    // A set value: as a `try` of its source.
    ok = checkErrorsLeave(errorsOf(ty), errorSource(operand),
                          operand->getLocation());
  } else if (!memberInto(ty, x.Declared)) {
    limitErrorExit(x);
    std::string msg = "'raise' leaves " + x.Who + " with " +
                      article(typeName(ty)) + ", which it ";
    if (x.K == ErrorExit::Kind::Fixed &&
        (x.Ceiling.empty() || !memberInto(ty, x.Ceiling))) {
      msg += "cannot return: " + x.Reason;
    } else {
      // Only an error the function can name, or the nearest base of it
      // that it can (declarableErrors); with none, no declaration.  The
      // declaration is code, as the `try` advice's is (adviceName).
      std::vector<ast::Type *> declarable;
      std::vector<ast::Type *> replaced;
      msg += "does not return (" +
             (x.Arrow.empty() ? std::string("it returns nothing")
                              : "'" + x.Arrow + "'") +
             ")";
      if (declarableErrors(x, {ty}, declarable, replaced)) {
        std::vector<std::string> imports;
        const std::string advice = adviceName(
            typeName(x.Expected
                         ? x.Expected
                         : Ctx.getFallibleType(
                               x.Success, withMembers(x.Declared, declarable))),
            imports);
        msg += ": " + importsFirst(imports) + "declare " +
               (x.Expected ? std::string("the expected result")
                           : declaredWhat(false, replaced, "")) +
               " ('-> " + advice + "')";
      }
    }
    error(node->getLocation(), msg);
    ok = false;
  }
  // Every future is spent before the function leaves.
  checkTasksAwaitedUpTo(FunctionScope ? FunctionScope->Parent : nullptr,
                        "raise", node->getLocation());
  return ok;
}

std::string Sema::sourceText(ast::SourceLocation loc) const {
  const std::vector<std::string> *lines = Diags.getSourceLines();
  if (!lines || !loc.isValid() || loc.getLineStart() != loc.getLineEnd() ||
      loc.getLineStart() > lines->size())
    return "";
  const std::string &line = (*lines)[loc.getLineStart() - 1];
  if (loc.getColumnStart() == 0 || loc.getColumnEnd() < loc.getColumnStart() ||
      loc.getColumnEnd() > line.size() + 1)
    return "";
  return line.substr(loc.getColumnStart() - 1,
                     loc.getColumnEnd() - loc.getColumnStart());
}

bool Sema::reportRaiseLambda(const ast::RaiseStmt *node,
                             ast::LambdaExpr *lambda, ast::Type *ty) {
  std::string params;
  for (const ast::Param &p : lambda->getParams()) {
    if (!params.empty())
      params += ", ";
    params += p.getName() + ": ";
    if (p.Mode != ast::ParamMode::Value)
      params += std::string(ast::paramModeName(p.Mode)) + " ";
    params += typeName(p.ParamType);
  }
  std::string operand = sourceText(node->getError()->getLocation());
  if (operand.empty())
    operand = placeText(node->getError());
  std::string msg = "'raise' is a statement: write the lambda with a block";
  auto e = LambdaExpectations.find(lambda);
  ast::Type *result = nullptr;
  if (e == LambdaExpectations.end()) {
    result = Ctx.getFallibleType(Ctx.getVoidTy(), {ty});
  } else if (auto *rf = ast::dyn_cast<ast::FallibleType>(
                 e->second.Type->getReturnType());
             rf && memberInto(ty, rf->getErrorTypes())) {
    result = rf;
  }
  if (result)
    msg += " and its result type, 'fn(" + params + ") -> " + typeName(result) +
           " { raise " + operand + "; }'";
  else
    msg +=
        "; " + e->second.How + ", which cannot return " + article(typeName(ty));
  error(node->getLocation(), msg);
  return false;
}

// -- Rule 2

bool Sema::resultWrittenFallible(const ast::Expr *e) const {
  if (const auto *c = ast::dyn_cast<ast::CallExpr>(e)) {
    if (c->calleeIsValue())
      return true;
    const FunctionSig *sig = lookupFunction(c->getCalleeName());
    return !sig || !sig->ResultWrittenPlain;
  }
  if (const auto *m = ast::dyn_cast<ast::MethodCallExpr>(e)) {
    ast::Type *recv = m->getReceiver()->getResolvedType();
    const ast::MethodDecl *md =
        recv ? methodOf(ast::stripOptional(recv), m->getMethodName()) : nullptr;
    return !md || !md->isResultWrittenPlain();
  }
  return true;
}

bool Sema::checkResultUsed(ast::Expr *e, ast::Type *ty) {
  if (!ty || !ast::isa<ast::FallibleType>(ty))
    return true;
  // In a template's instance, a result the template wrote as a `T` is the
  // template's to drop: `self.items.pop();` in a `List<int ! E>`.
  if (inInstanceCode() && !resultWrittenFallible(e))
    return true;
  error(e->getLocation(),
        "the result of " + errorSource(e) + " ('" + typeName(ty) +
            "') is not used: pass its error up with 'try', or handle it "
            "with 'match' (a '_ { }' arm drops it)");
  return false;
}

void Sema::noteWrittenResult(const ast::FuncDecl *fn) {
  if (fn->getReturnType() && !writtenFallible(Ctx, fn->getReturnType()))
    PlainWrittenResults.insert(fn);
}

bool Sema::checkResultWellFormed(const ast::FuncDecl *fn, ast::Type *ret,
                                 bool native) {
  if (!writtenFallible(Ctx, fn->getReturnType()) &&
      !(ret && ast::isa<ast::FallibleType>(ret) &&
        !PlainWrittenResults.count(fn)))
    return true;
  if (fn->getResultMode() != ast::ParamMode::Value) {
    error(fn->getLocation(), "a borrowed result cannot fail: return the value "
                             "('-> " +
                                 typeName(ret) + "')");
    return false;
  }
  if (native) {
    error(fn->getLocation(),
          "a 'native fn' cannot fail: C has no error results; return a code, "
          "and raise in a Paykan function that calls it");
    return false;
  }
  return true;
}

// -- Out of the recursive visitors

void Sema::noteExpectation(ast::Expr *e, ast::Type *expected) {
  if (!TryStack.empty())
    CoverExpectations[e] = expected;
  // A lambda passed where a function type is expected is that type.
  if (auto *fnt =
          expected ? ast::dyn_cast<ast::FunctionType>(expected) : nullptr)
    if (auto *le = ast::dyn_cast<ast::LambdaExpr>(e);
        le && !LambdaExpectations.count(le))
      LambdaExpectations[le] = {fnt,
                                "it is passed as a '" + typeName(fnt) + "'"};
}

void Sema::noteLambdaArgs(const ast::CallExpr *node, const FunctionSig *sig,
                          const std::vector<ast::Type *> &paramTys) {
  (void)sig;
  for (size_t i = 0; i < node->getNumArguments() && i < paramTys.size(); ++i) {
    auto *fnt = ast::dyn_cast<ast::FunctionType>(paramTys[i]);
    auto *le = ast::dyn_cast<ast::LambdaExpr>(node->getArguments()[i]);
    if (!fnt || !le)
      continue;
    // The parameter by its name, when the declaration is at hand.
    std::string param = sig->Modes.name(i);
    if (param.empty() && Unit)
      for (const ast::FuncDecl *fd : Unit->getFuncDecls())
        if (fd->getName() == node->getCalleeName() &&
            i < fd->getParams().size())
          param = fd->getParams()[i].getName();
    LambdaExpectations[le] = {
        fnt, "it is passed as a '" + typeName(fnt) + "' (" +
                 (param.empty() ? "argument " + std::to_string(i + 1)
                                : "parameter '" + param + "'") +
                 " of '" + displayName(node->getCalleeName()) + "')"};
  }
}

void Sema::noteLambdaStored(const ast::VarDecl *node, ast::Type *declTy) {
  auto *fnt = declTy ? ast::dyn_cast<ast::FunctionType>(declTy) : nullptr;
  auto *le = ast::dyn_cast<ast::LambdaExpr>(node->getInitExpr());
  if (fnt && le)
    LambdaExpectations[le] = {fnt, "it is stored as a '" + typeName(fnt) +
                                       "' ('" + node->getName() + "')"};
}

bool Sema::resultEquality(const ast::BinaryExpr *node, ast::Type *lhs,
                          ast::Type *rhs, ast::Type *&out) {
  // `==` and `!=` compare two results of one type, or two values of one
  // set, as a tagged union: the same case and equal values.  Neither
  // operand converts, into a result or into a wider set (D11).
  out = nullptr;
  if (node->getOpcode() != ast::BinaryOpcode::Eq &&
      node->getOpcode() != ast::BinaryOpcode::Ne)
    return false;
  const auto isResult = [](ast::Type *t) {
    return ast::isa<ast::FallibleType>(t);
  };
  const auto isSet = [](ast::Type *t) {
    return ast::isa<ast::ErrorSetType>(t);
  };
  if (!isResult(lhs) && !isResult(rhs) && !isSet(lhs) && !isSet(rhs))
    return false;
  if (lhs == rhs) {
    // A part without `==` is reported as any type without it is.
    if (!comparesAsCarrier(lhs, node->getOpcode()))
      return false;
    out = Ctx.getBoolTy();
    return true;
  }
  ast::Type *tagged =
      isResult(lhs) || (isSet(lhs) && !isResult(rhs)) ? lhs : rhs;
  ast::Type *other = tagged == lhs ? rhs : lhs;
  const auto spell = [&](ast::Type *t) {
    return std::string(isResult(t) ? "result '"
                       : isSet(t)  ? "error set value '"
                                   : "'") +
           typeName(t) + "'";
  };
  std::string msg =
      "cannot compare " + spell(lhs) + " with " + spell(rhs) + ": ";
  const ast::Expr *otherExpr = tagged == lhs ? node->getRHS() : node->getLHS();
  const ast::BinaryOpcode op = node->getOpcode();
  // The advice takes the values out only where those compare.
  const auto pair = [](ast::Type *a, ast::Type *b) {
    return article(typeName(a)) + " and " + article(typeName(b));
  };
  if (isResult(tagged) && isSet(other)) {
    msg += "a result compares only with a result of the same type, and a "
           "set value only with a value of the same set";
  } else if (isResult(tagged)) {
    // `try` is advised where it compiles before the operand as written:
    // its errors may leave from here, it is a call's result or copies, and
    // no task is running (D9).
    const ErrorExit x = errorExit();
    bool tryFits =
        !closedExit() &&
        (x.K == ErrorExit::Kind::Function || x.K == ErrorExit::Kind::Fixed) &&
        !tasksPendingUpTo(FunctionScope ? FunctionScope->Parent : nullptr);
    for (const ast::Expr *e : {node->getLHS(), node->getRHS()})
      if (auto *ft =
              ast::dyn_cast<ast::FallibleType>(e == node->getLHS() ? lhs : rhs))
        tryFits = tryFits &&
                  unfitMembers(ft->getErrorTypes(), x.Declared).empty() &&
                  (isCallish(e) || isCopyablePart(ft, qualifierOf(e)));
    const std::string how = tryFits ? "'match' or 'try'" : "'match'";
    ast::Type *value = ast::cast<ast::FallibleType>(tagged)->getSuccessType();
    if (isResult(other)) {
      ast::Type *otherValue =
          ast::cast<ast::FallibleType>(other)->getSuccessType();
      msg += "a result compares only with a result of the same type, and "
             "neither converts to the other";
      if (value == Ctx.getVoidTy() || otherValue == Ctx.getVoidTy())
        msg += "; " +
               article(typeName(value == Ctx.getVoidTy() ? tagged : other)) +
               " has no value to compare";
      else if (valuesCompare(value, otherValue, nullptr, op))
        msg += "; take their values with " + how + ", then compare those";
      else
        msg +=
            "; nor do their values, " + pair(value, otherValue) + ", compare";
    } else {
      msg += "a result compares only with a result of the same type";
      if (value == Ctx.getVoidTy())
        msg += "; " + article(typeName(tagged)) + " has no value to compare";
      else if (valuesCompare(value, other, otherExpr, op))
        msg += "; take its value with " + how + ", then compare that";
      else
        msg += "; nor does its value, " + article(typeName(value)) +
               ", compare with " + article(typeName(other));
    }
  } else {
    // A set's members are taken in its arms: one of them compares.
    const std::vector<ast::Type *> members = errorsOf(tagged);
    const auto anyMember = [&](ast::Type *with, const ast::Expr *withExpr) {
      return std::any_of(members.begin(), members.end(), [&](ast::Type *m) {
        return valuesCompare(m, with, withExpr, op);
      });
    };
    if (isSet(other)) {
      const std::vector<ast::Type *> others = errorsOf(other);
      msg += "a set value compares only with a value of the same set, and "
             "neither converts to the other";
      if (std::any_of(others.begin(), others.end(),
                      [&](ast::Type *o) { return anyMember(o, nullptr); }))
        msg += "; take their members with 'match', then compare those";
      else
        msg += "; nor do any of their members compare";
    } else {
      msg += "a set value compares only with a value of the same set";
      if (anyMember(other, otherExpr))
        msg += "; take its member with 'match', then compare that";
      else
        msg += "; nor does any of its members compare with " +
               article(typeName(other));
    }
  }
  error(node->getLocation(), msg);
  return true;
}

bool Sema::comparesAsCarrier(ast::Type *ty, ast::BinaryOpcode op) {
  // The success and every error compare, a result or a set value in them
  // (`(int ! A) ! B`, `(bool ! A)? ! B`) by this rule in turn.  (A type
  // is a tree: a part reaching itself again is a struct's, whose own `==`
  // decides; the list stops a walk that would loop all the same.)
  std::vector<const ast::Type *> seen;
  std::function<bool(ast::Type *)> compares = [&](ast::Type *t) {
    if (t == Ctx.getVoidTy())
      return true;
    ast::Type *value = ast::stripOptional(t);
    if (!ast::isa<ast::FallibleType>(value) &&
        !ast::isa<ast::ErrorSetType>(value))
      return t->hasBinaryOp(op, t);
    if (std::find(seen.begin(), seen.end(), value) != seen.end())
      return false;
    seen.push_back(value);
    if (auto *ft = ast::dyn_cast<ast::FallibleType>(value))
      if (!compares(ft->getSuccessType()))
        return false;
    for (ast::Type *m : errorsOf(value))
      if (!compares(m))
        return false;
    return true;
  };
  return compares(ty);
}

bool Sema::valuesCompare(ast::Type *a, ast::Type *b, const ast::Expr *bExpr,
                         ast::BinaryOpcode op) {
  // visitBinaryExpr's rules for `==` and `!=`, past None (an operand of
  // these messages is never None).
  if (!a || !b || a == Ctx.getVoidTy() || b == Ctx.getVoidTy())
    return false;
  auto *abt = ast::dyn_cast<ast::BuiltinType>(a);
  if (bExpr && ExprChecker::isNumericLiteral(bExpr) && abt && abt->isNumeric())
    return true;
  const auto related = [](ast::Type *x, ast::Type *y) {
    auto *xc = ast::dyn_cast<ast::ClassType>(x);
    auto *yc = ast::dyn_cast<ast::ClassType>(y);
    return xc && yc && (xc->isSubtypeOf(yc) || yc->isSubtypeOf(xc));
  };
  auto *ao = ast::dyn_cast<ast::OptionalType>(a);
  auto *bo = ast::dyn_cast<ast::OptionalType>(b);
  if (ao || bo) {
    if (!ao || !bo)
      return false;
    ast::Type *ai = ao->getInnerType();
    ast::Type *bi = bo->getInnerType();
    return typesEqual(ai, bi) || sameShapeOfParts(ai, bi) || related(ai, bi);
  }
  if (ast::isa<ast::FallibleType>(a) || ast::isa<ast::ErrorSetType>(a) ||
      ast::isa<ast::FallibleType>(b) || ast::isa<ast::ErrorSetType>(b))
    return a == b && comparesAsCarrier(a, op);
  if (!a->hasBinaryOp(op, b))
    return false;
  auto *bbt = ast::dyn_cast<ast::BuiltinType>(b);
  if (abt && bbt && abt->isNumeric() && bbt->isNumeric())
    return a == b || promotedOperandType(a, b);
  return typesEqual(a, b) || sameShapeOfParts(a, b) || related(a, b);
}

ast::Type *Sema::joinResultArms(ast::Type *a, ast::Type *b) {
  // Sets are never unioned: one arm's type takes the other.
  for (ast::Type *to : {a, b}) {
    ast::Type *from = to == a ? b : a;
    if ((ast::isa<ast::FallibleType>(to) || ast::isa<ast::ErrorSetType>(to)) &&
        isAssignable(to, from))
      return to;
  }
  return nullptr;
}

bool Sema::resultMethodCall(ast::MethodCallExpr *node, ast::Type *recvTy,
                            ast::Type *&out) {
  out = nullptr;
  const std::string &mname = node->getMethodName();
  // A set value's `message()` is its member's.
  if (ast::isa<ast::ErrorSetType>(recvTy) && mname == names::kMethodMessage &&
      node->getNumArguments() == 0) {
    node->setResolvedType(Ctx.getStrTy());
    out = Ctx.getStrTy();
    return true;
  }
  // A `try` unwraps no variable inside its operand: `(try r).foo()`.
  if (ast::isa<ast::FallibleType>(recvTy) && !TryStack.empty() &&
      TryStack.back().Try && !isCallish(node->getReceiver())) {
    const std::string r = placeText(node->getReceiver());
    std::string msg = "'try' does not unwrap the variable '" + r + "' ('" +
                      typeName(recvTy) + "') inside its operand: ";
    // The code, when the arguments can be spelled too (a name, a number).
    std::string code = tryOfPlaceText(node->getReceiver());
    std::string args;
    for (const ast::Expr *a : node->getArguments()) {
      if (!args.empty())
        args += ", ";
      if (const auto *id = ast::dyn_cast<ast::Identifier>(a))
        args += id->getName();
      else if (const auto *lit = ast::dyn_cast<ast::IntegerLiteral>(a))
        args += lit->isAboveInt64Max() ? std::to_string(lit->getUnsignedValue())
                                       : std::to_string(lit->getValue());
      else
        code.clear();
    }
    if (!code.empty())
      msg += "write '" + code + "." + mname + "(" + args + ")'";
    else
      msg += "'match' it, and call '" + mname +
             "' on the value in its success arm";
    error(node->getLocation(), msg);
    return true;
  }
  return false;
}

ast::Type *Sema::resolveResultAnnotation(ast::Type *ty, ast::SourceLocation loc,
                                         const TypeContext &context) {
  // Canonical already when Sema made it.  A set value is only ever Sema's
  // (an instance's copy of one is resolved member by member).
  if (Ctx.isInternedResultType(ty))
    return ty;
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty))
    return resolveFallibleAnnotation(ft, loc, context);
  std::vector<ast::Type *> members;
  for (ast::Type *m : ast::cast<ast::ErrorSetType>(ty)->getMembers()) {
    ast::Type *r = resolveType(m, loc, context);
    if (!r)
      return nullptr;
    members.push_back(r);
  }
  return Ctx.getErrorSetType(std::move(members));
}

bool Sema::reportReturnedSet(const ast::ReturnStmt *node, ast::Type *valTy) {
  // The success types agree and only the sets differ: the errors that do
  // not fit are named, as a `try`'s are.
  auto *vf = ast::dyn_cast<ast::FallibleType>(valTy);
  if (!vf || CurrentResult.Mode != ast::ParamMode::Value)
    return false;
  auto *rf = CurrentReturnType
                 ? ast::dyn_cast<ast::FallibleType>(CurrentReturnType)
                 : nullptr;
  ast::Type *want = rf ? rf->getSuccessType() : CurrentReturnType;
  if (want != vf->getSuccessType())
    return false;
  checkErrorsLeave(vf->getErrorTypes(), errorSource(node->getReturnValue()),
                   node->getReturnValue()->getLocation());
  return true;
}

std::string Sema::textBeforeArrow(ast::SourceLocation from,
                                  ast::SourceLocation value) const {
  const std::vector<std::string> *lines = Diags.getSourceLines();
  if (!lines || !from.isValid() || !value.isValid() ||
      from.getLineStart() == 0 || from.getColumnStart() == 0 ||
      value.getColumnStart() == 0 || value.getLineStart() > lines->size() ||
      from.getLineStart() > value.getLineStart() ||
      (from.getLineStart() == value.getLineStart() &&
       from.getColumnStart() >= value.getColumnStart()))
    return "";
  auto trim = [](const std::string &s) {
    const size_t a = s.find_first_not_of(" \t");
    if (a == std::string::npos)
      return std::string();
    const size_t b = s.find_last_not_of(" \t\r");
    return s.substr(a, b - a + 1);
  };
  // The lines it spans, each trimmed and joined by a space.
  std::string text;
  for (unsigned l = from.getLineStart(); l <= value.getLineStart(); ++l) {
    const std::string &line = (*lines)[l - 1];
    const size_t a = l == from.getLineStart() ? from.getColumnStart() - 1 : 0;
    const size_t b =
        l == value.getLineStart() ? value.getColumnStart() - 1 : line.size();
    if (a > line.size() || b > line.size() || a > b)
      return "";
    const std::string part = trim(line.substr(a, b - a));
    if (part.find("//") != std::string::npos ||
        part.find("/*") != std::string::npos)
      return ""; // a comment would end up inside the advised code
    if (part.empty())
      continue;
    if (!text.empty())
      text += " ";
    text += part;
  }
  if (text.size() < 2 || text.compare(text.size() - 2, 2, "=>") != 0)
    return "";
  return trim(text.substr(0, text.size() - 2));
}

std::string Sema::movableMatchSubject(const std::string &binding) {
  const Scope *owner =
      CurrentScope ? CurrentScope->findOwner(binding) : nullptr;
  // A borrowing arm of a place, whether it says so (`e: view A`) or binds a
  // move-only part by the copy rule: both borrow the subject, and `match
  // move` is what ends the borrow.
  if (!owner || (varKind(binding) != VarKind::ViewBinding &&
                 varKind(binding) != VarKind::ViewLocal))
    return "";
  auto it = owner->ViewSubjects.find(binding);
  if (it == owner->ViewSubjects.end())
    return "";
  const ast::Expr *subject = it->second;
  const auto *id = ast::dyn_cast<ast::Identifier>(subject);
  if (!id || !isOwnedBinder(id) || qualifierOf(id).isSharedForm())
    return "";
  const std::string &name = id->getName();
  // A loop around the `match` that the variable is declared outside of
  // would move it again on its next iteration.  (The depth here is the
  // `return`'s, at least the `match`'s; a method's or a lambda's parameter
  // has no entry, and is outside every loop of its body.)
  const auto d = DeclLoopDepth.find(varKey(name));
  if ((d == DeclLoopDepth.end() ? 0u : d->second) < LoopDepth)
    return "";
  // Moved at the `match`, it is used by none of the arms and nothing after.
  const ast::MatchStmt *match = nullptr;
  for (const auto &[stmts, i] : StmtCursor) {
    if (const auto *m = ast::dyn_cast<ast::MatchStmt>((*stmts)[i]);
        m && m->getSubject() == subject)
      match = m;
    for (size_t j = i + 1; j < stmts->size(); ++j)
      if (detail::stmtMentions((*stmts)[j], name))
        return "";
  }
  if (!match)
    return "";
  for (const ast::MatchArm *arm : match->getArms())
    if (arm->getBody() && detail::stmtMentions(arm->getBody(), name))
      return "";
  return name;
}

bool Sema::reportReturnedError(const ast::ReturnStmt *node, ast::Type *valTy) {
  auto *rf = CurrentReturnType
                 ? ast::dyn_cast<ast::FallibleType>(CurrentReturnType)
                 : nullptr;
  if (!rf || CurrentResult.Mode != ast::ParamMode::Value)
    return false;
  // An error of the declared set, a subclass of one, or a set value of
  // them; any other error is a plain mismatch.
  const std::vector<ast::Type *> &declared = rf->getErrorTypes();
  std::string msg;
  if (const auto *set = ast::dyn_cast<ast::ErrorSetType>(valTy)) {
    for (ast::Type *m : set->getMembers())
      if (!memberInto(m, declared))
        return false;
    msg = "'" + typeName(valTy) + "' holds an error of '" + typeName(rf) + "'";
  } else {
    ast::Type *member = memberInto(valTy, declared);
    if (!member)
      return false;
    msg = "'" + typeName(valTy) + "' is an error of '" + typeName(rf) + "'";
    if (member != valTy)
      msg += " (a subclass of '" + typeName(member) + "')";
  }
  // The operand as written, where `raise` takes it as it stands: a call's
  // result, a variable the function owns, or a place whose value shares
  // nothing (a copy).  A place `raise` cannot take (a borrow, a field, a
  // `shared` variable, a call's `view` or `inout` result) is raised as a
  // copy when its type is Cloneable, and otherwise only a new error can be
  // raised.
  const ast::Expr *value = node->getReturnValue();
  auto borrowedCall = [&](const ast::Expr *e) {
    return isCallish(e) && (e->isInoutResult() || borrowResultOf(e));
  };
  auto isPlace = [&](const ast::Expr *e) {
    return ast::isa<ast::Identifier>(e) || ast::isa<ast::MemberAccessExpr>(e) ||
           ast::isa<ast::SubscriptExpr>(e) ||
           ast::isa<ast::TupleIndexExpr>(e) || borrowedCall(e);
  };
  auto owns = [&](const ast::Expr *e) {
    const ast::Expr *n = e;
    if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
        u && u->getOpcode() == ast::UnaryOpcode::Move)
      n = u->getOperand();
    return (isCallish(e) && !borrowedCall(e)) ||
           (isOwnedBinder(n) && !qualifierOf(n).isSharedForm());
  };
  const bool place = isPlace(value);
  const bool shares = sharesStorage(valTy);
  const bool raisable = owns(value) || (place && !shares);
  // A place the function cannot raise (also as a branch of a conditional),
  // and whether a copy of it can be.
  bool borrowed = place && !raisable;
  if (ast::isa<ast::TernaryExpr>(value) && shares)
    for (const ast::Expr *b : conditionalBranches(value))
      borrowed = borrowed || (isPlace(b) && !owns(b));
  const bool copy = borrowed && isCloneable(valTy);
  const std::string written = sourceText(value->getLocation());
  std::string operand;
  if (raisable)
    operand = written;
  else if (copy && place && !written.empty())
    operand = written + ".clone()";
  // What to raise, before its code.
  std::string what = "raise it";
  if (copy)
    what = "raise a copy of it";
  else if (borrowed)
    what = std::string("raise a new ") +
           (ast::isa<ast::ErrorSetType>(valTy) ? "error"
                                               : "'" + typeName(valTy) + "'") +
           " (" + (written.empty() || !place ? "it" : "'" + written + "'") +
           " cannot be raised as it is)";
  // The statements the advice gives, where it gives any.
  std::string code = operand.empty() ? "" : "raise " + operand + ";";
  // A borrow of what the function owns is ended instead, so the error
  // itself is raised: a `match` binding's subject is moved by `match move`,
  // and a tuple's element is taken out by destructuring the tuple.
  if (const auto *id = ast::dyn_cast<ast::Identifier>(value); borrowed && id) {
    const std::string subject = movableMatchSubject(id->getName());
    if (!subject.empty()) {
      what = "'" + id->getName() + "' borrows from '" + subject +
             "'; match with 'match move " + subject + "' and raise it";
      code = "raise " + id->getName() + ";";
    }
  } else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(value);
             borrowed && ti) {
    const auto *tuple = ast::dyn_cast<ast::Identifier>(ti->getTuple());
    const ast::Type *tupleTy =
        tuple ? const_cast<ast::Identifier *>(tuple)->getResolvedType()
              : nullptr;
    if (const auto *qt =
            tupleTy ? ast::dyn_cast<ast::QualifiedType>(tupleTy) : nullptr)
      tupleTy = qt->getInnerType();
    const auto *tt = tupleTy ? ast::dyn_cast<ast::TupleType>(tupleTy) : nullptr;
    if (tt && isOwnedBinder(tuple) && !qualifierOf(tuple).isSharedForm()) {
      // A name nothing in scope has: `e`, else `e2`, `e3`, ...
      std::string fresh = "e";
      for (int n = 2; CurrentScope->findOwner(fresh) ||
                      isTypeNameForVariable(fresh) || lookupFunction(fresh);
           ++n)
        fresh = "e" + std::to_string(n);
      std::string targets;
      for (size_t i = 0; i < tt->getArity(); ++i)
        targets +=
            (i ? ", " : "") + (i == ti->getIndex() ? fresh : std::string("_"));
      what = "'" + placeText(value) + "' is part of '" + tuple->getName() +
             "'; take it out and raise it";
      code = targets + " = move " + tuple->getName() + "; raise " + fresh + ";";
    }
  }
  // A written `return` starts with its keyword; a `=> e` body's does not.
  bool arrowBody = false;
  if (const std::vector<std::string> *lines = Diags.getSourceLines()) {
    const ast::SourceLocation at = node->getLocation();
    if (at.isValid() && at.getLineStart() >= 1 &&
        at.getLineStart() <= lines->size() && at.getColumnStart() >= 1) {
      const std::string &line = (*lines)[at.getLineStart() - 1];
      const size_t col = at.getColumnStart() - 1;
      if (col < line.size()) {
        const bool keyword =
            line.compare(col, 6, "return") == 0 &&
            (col + 6 == line.size() ||
             !(std::isalnum(static_cast<unsigned char>(line[col + 6])) ||
               line[col + 6] == '_'));
        arrowBody = !keyword;
      }
    }
  }
  if (!arrowBody) {
    if (!code.empty())
      msg += ": " + what + ", '" + code + "'";
    else if (copy)
      msg += ": " + what + ", made with 'clone()'";
    else if (borrowed)
      msg += ": " + what;
    else
      msg += ": raise it with 'raise'";
    error(node->getLocation(), msg);
    return true;
  }
  // `=> e`: `raise` is a statement, which a block holds.
  const bool lambda = !CurrentResult.Fn && !LambdaStack.empty();
  const bool method = CurrentClassCtx && !CurrentClassCtx->MethodName.empty();
  std::string decl;
  if (lambda) {
    decl = textBeforeArrow(LambdaStack.back().Node->getLocation(),
                           value->getLocation());
  } else if (CurrentResult.Fn) {
    decl =
        textBeforeArrow(CurrentResult.Fn->getLocation(), value->getLocation());
    // A `static fn`'s declaration starts at its `fn`.
    if (!decl.empty() && CurrentResult.Fn->isStatic())
      decl = "static " + decl;
  }
  msg += ": " + what + ", which is a statement: write the ";
  msg += lambda ? "lambda"
         : method || (CurrentResult.Fn && CurrentResult.Fn->isStatic())
             ? "method"
             : "function";
  msg += " with a block";
  if (!decl.empty() && !code.empty())
    msg += ", '" + decl + " { " + code + " }'";
  error(node->getLocation(), msg);
  return true;
}

// -- What an instance's template writes (a call through a bound)

const ast::WrittenDecl *Sema::writtenDecl(const void *decl) const {
  auto it = decl ? WrittenDecls.find(decl) : WrittenDecls.end();
  return it == WrittenDecls.end() ? nullptr : &it->second;
}

void Sema::noteFieldWritten(const std::string &owner, const ast::VarDecl *field,
                            bool instance) {
  const std::string key = owner + "." + field->getName();
  forgetValuesWritten();
  if (const ast::WrittenDecl *w = writtenDecl(field))
    FieldWritten[key] = *w;
  else if (!instance)
    FieldWritten[key] = ast::WrittenDecl{}; // no template, no parameter
  else
    FieldWritten.erase(key);
}

void Sema::noteDestructured(const std::string &name, const ast::Expr *value,
                            size_t index) {
  if (!inInstanceCode())
    return;
  const std::string key = varKey(name);
  forgetValuesWritten();
  VarHeadParam.erase(key);
  VarHeadWritten.erase(key);
  VarElementWritten.erase(key);
  const ast::WrittenDecl w = valueWritten(value);
  forgetValuesWritten();
  if (w.Array || w.Result || w.Function || index >= w.Parts.size())
    return;
  const ast::WrittenDecl &part = w.Parts[index];
  if (!part.Parts.empty())
    VarElementWritten[key] = part;
  bool whole = false;
  if (part.Head)
    VarHeadParam[key] = part.Head;
  else if (writtenPart(value, &whole) && whole)
    VarHeadWritten.insert(key); // an element the template writes
}

void Sema::noteWildcardWritten(const std::string &name,
                               const ast::Expr *subject, bool value,
                               bool result) {
  if (!inInstanceCode())
    return;
  const std::string key = varKey(name);
  forgetValuesWritten();
  VarHeadParam.erase(key);
  VarElementWritten.erase(key);
  if (!value && !result)
    return;
  // The success the subject's type writes (`S` of `r: S ! A`).
  const ast::WrittenDecl subj = valueWritten(subject);
  forgetValuesWritten();
  ast::WrittenDecl success;
  if (subj.Result && subj.Parts.size() == 1)
    success = subj.Parts.front();
  ast::WrittenDecl w;
  if (value) {
    w = std::move(success);
  } else {
    w.Result = true;
    w.Parts.push_back(std::move(success));
  }
  if (w.Head)
    VarHeadParam[key] = w.Head;
  if (!w.Parts.empty())
    VarElementWritten[key] = std::move(w);
}

bool Sema::annotationIsParam(const std::string &key) const {
  if (auto it = VarWritten.find(key); it != VarWritten.end())
    return it->second.Head != nullptr;
  auto it = VarAnnotation.find(key);
  return it == VarAnnotation.end() || isInstanceArg(it->second);
}

void Sema::noteWritten(const std::string &name, const ast::Type *annotation,
                       const ast::Expr *init, const ast::WrittenDecl *written) {
  if (!inInstanceCode())
    return;
  // A written type is read when a call asks (typeIsParam); an inferred one
  // is its initializer's, read now, in the scope it is in.
  const std::string key = varKey(name);
  // (Read again after each change: a record is read by these.)
  forgetValuesWritten();
  VarHeadWritten.erase(key);
  VarWritten.erase(key);
  VarHeadParam.erase(key);
  VarElementWritten.erase(key);
  if (annotation) {
    VarAnnotation[key] = annotation;
    if (written)
      VarWritten[key] = *written;
    return;
  }
  // What its initializer writes, read now, in the scope it is in: a
  // tuple or an array literal's elements, a value the template writes.
  VarAnnotation.erase(key);
  if (init) {
    ast::WrittenDecl w = valueWritten(init);
    if (w.Head)
      VarHeadParam[key] = w.Head;
    if (!w.Parts.empty())
      VarElementWritten[key] = std::move(w);
  }
  if (init && headWritten(init))
    VarHeadWritten.insert(key);
  forgetValuesWritten();
}

void Sema::declareParamWritten(const ast::Param &p) {
  if (!inInstanceCode())
    return;
  const std::string key = varKey(CurrentScope, p.getName());
  forgetValuesWritten();
  VarHeadWritten.erase(key);
  if (p.ParamType)
    VarAnnotation[key] = p.ParamType;
  else
    VarAnnotation.erase(key);
  if (const ast::WrittenDecl *w = p.ParamType ? writtenDecl(&p) : nullptr)
    VarWritten[key] = *w;
  else
    VarWritten.erase(key);
  VarHeadParam.erase(key);
  VarElementWritten.erase(key);
}

const Sema::InstanceSpellings &Sema::instanceSpellings() const {
  // The spellings of the instance's type arguments, made once per instance
  // (a type argument may be a long tuple), and what was found of each type
  // asked about since.
  // By the arguments themselves: a vector of them may be a local, whose
  // address another instance's may take later.
  if (Spellings.Args != *CurrentInstanceArgs || !Spellings.Made) {
    Spellings = InstanceSpellings{};
    Spellings.Args = *CurrentInstanceArgs;
    Spellings.Made = true;
    for (ast::Type *arg : *CurrentInstanceArgs) {
      if (auto *qt = arg ? ast::dyn_cast<ast::QualifiedType>(arg) : nullptr)
        arg = qt->getInnerType();
      if (auto *ot = arg ? ast::dyn_cast<ast::OptionalType>(arg) : nullptr)
        arg = ot->getInnerType();
      Spellings.Bare.push_back(arg ? ast::typeName(arg) : std::string());
    }
  }
  return Spellings;
}

bool Sema::isInstanceArg(const ast::Type *ty) const {
  if (!CurrentInstanceArgs || !ty)
    return false;
  const InstanceSpellings &spelt = instanceSpellings();
  if (auto it = spelt.IsArg.find(ty); it != spelt.IsArg.end())
    return it->second;
  // `t: T`, `t: view T`, `t: T?`: the argument, whatever it is.
  auto *plain = const_cast<ast::Type *>(ty);
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(plain))
    plain = qt->getInnerType();
  if (auto *ot = plain ? ast::dyn_cast<ast::OptionalType>(plain) : nullptr)
    plain = ot->getInnerType();
  const std::string name = plain ? ast::typeName(plain) : std::string();
  const bool is = std::find(spelt.Bare.begin(), spelt.Bare.end(), name) !=
                      spelt.Bare.end() ||
                  std::find(spelt.Bare.begin(), spelt.Bare.end(),
                            std::string()) != spelt.Bare.end();
  Spellings.IsArg[ty] = is;
  return is;
}

bool Sema::headWritten(const ast::Expr *e) const {
  if (const auto *id = e ? ast::dyn_cast<ast::Identifier>(e) : nullptr) {
    if (id->getName() == names::kSelf)
      return true;
    const std::string key = varKey(id->getName());
    if (VarAnnotation.count(key))
      return !annotationIsParam(key);
    return VarHeadWritten.count(key) != 0;
  }
  return false;
}

namespace {
/// @p e without the `move`s around it.
const ast::Expr *unmoved(const ast::Expr *e) {
  while (const auto *u = e ? ast::dyn_cast<ast::UnaryExpr>(e) : nullptr) {
    if (u->getOpcode() != ast::UnaryOpcode::Move)
      break;
    e = u->getOperand();
  }
  return e;
}

/// The name of the class or struct of @p e's type, a qualifier aside: ""
/// where it is neither.
std::string ownerOf(const ast::Expr *e) {
  ast::Type *ty = e->getResolvedType();
  if (const auto *qt = ty ? ast::dyn_cast<ast::QualifiedType>(ty) : nullptr)
    ty = qt->getInnerType();
  if (const auto *ct = ty ? ast::dyn_cast<ast::ClassType>(ty) : nullptr)
    return ct->getName();
  if (const auto *st = ty ? ast::dyn_cast<ast::StructType>(ty) : nullptr)
    return st->getName();
  return "";
}
} // namespace

std::optional<ast::WrittenDecl> Sema::writtenPart(const ast::Expr *e,
                                                  bool *whole) const {
  // The elements and fields down to the variable, innermost last.
  std::vector<const ast::Expr *> links;
  for (e = unmoved(e);; e = unmoved(e)) {
    const ast::Expr *inner = nullptr;
    if (const auto *t = ast::dyn_cast<ast::TupleIndexExpr>(e))
      inner = t->getTuple();
    else if (const auto *x = ast::dyn_cast<ast::SubscriptExpr>(e))
      inner = x->getArray();
    else if (const auto *m = ast::dyn_cast<ast::MemberAccessExpr>(e))
      inner = m->getReceiver();
    if (!inner)
      break;
    links.push_back(e);
    e = inner;
  }
  const auto *id = ast::dyn_cast<ast::Identifier>(e);
  // A part of a value that is not a variable (`(move s, 0).0`,
  // `Bx(move s).v`, `id(move p).0`): by what that value writes.
  std::optional<ast::WrittenDecl> root;
  if (!id) {
    if (links.empty())
      return std::nullopt;
    root = valueWritten(e);
  }
  const ast::WrittenDecl *w = root ? &*root : nullptr;
  // A field's record read with its receiver's type arguments.
  std::optional<ast::WrittenDecl> held;
  if (id && id->getName() != names::kSelf)
    w = varWritten(id->getName());
  for (auto at = links.rbegin(); at != links.rend(); ++at) {
    if (const auto *m = ast::dyn_cast<ast::MemberAccessExpr>(*at)) {
      // A field of a value whose class the template writes (`self`, `b`
      // with `b: Box<T>`, `Box(move t)`), not a type argument's (`t.r`
      // with `t: T`).
      const bool first = at == links.rbegin();
      if (!(first ? (id && headWritten(id)) || (w && w->Class) : w && !w->Head))
        return std::nullopt;
      auto f = FieldWritten.find(ownerOf(m->getReceiver()) + "." +
                                 m->getFieldName());
      if (f == FieldWritten.end())
        return std::nullopt;
      // The field's record writes its class's parameters: `self`'s are
      // the template's own, another value's its type arguments as written
      // (`b.t` with `b: Box<S>` is an `S`), none where those are unknown.
      const bool own = first && id && id->getName() == names::kSelf;
      if (own || (w && w->Class && *w->Class == names::kSelfType)) {
        w = &f->second;
        continue;
      }
      ast::WrittenDecl next =
          inClassArgs(f->second, m->getReceiver()->getResolvedType(),
                      w && w->Class ? &w->Parts.items() : nullptr);
      held = std::move(next);
      w = &*held;
      continue;
    }
    if (!w)
      return std::nullopt;
    const auto *t = ast::dyn_cast<ast::TupleIndexExpr>(*at);
    const bool down = t ? !w->Array && !w->Result && !w->Function &&
                              !w->Class && t->getIndex() < w->Parts.size()
                        : w->Array && w->Parts.size() == 1;
    if (!down) {
      // The rest is a part of what this writes, unless a field is.
      if (std::any_of(at + 1, links.rend(), [](const ast::Expr *link) {
            return ast::isa<ast::MemberAccessExpr>(link);
          }))
        return std::nullopt;
      if (whole)
        *whole = false;
      return *w;
    }
    w = &w->Parts[t ? t->getIndex() : 0];
  }
  if (whole)
    *whole = w != nullptr;
  if (!w)
    return std::nullopt;
  return *w;
}

const ast::Decl *Sema::genericTemplateOf(const ast::Type *ty) const {
  if (const auto *qt = ty ? ast::dyn_cast<ast::QualifiedType>(ty) : nullptr)
    ty = qt->getInnerType();
  if (const auto *ct = ty ? ast::dyn_cast<ast::ClassType>(ty) : nullptr) {
    auto it = ClassInstantiationInfo.find(const_cast<ast::ClassType *>(ct));
    return it == ClassInstantiationInfo.end() ? nullptr : it->second.Template;
  }
  if (const auto *st = ty ? ast::dyn_cast<ast::StructType>(ty) : nullptr) {
    auto it = StructInstantiationInfos.find(const_cast<ast::StructType *>(st));
    return it == StructInstantiationInfos.end() ? nullptr : it->second.Template;
  }
  return nullptr;
}

namespace {
/// The type parameters of @p decl, a class or a struct template: null
/// where it is neither.
const std::vector<const std::string *> *typeParamsOf(const ast::Decl *decl) {
  if (const auto *cd = decl ? ast::dyn_cast<ast::ClassDecl>(decl) : nullptr)
    return &cd->getTypeParams();
  if (const auto *sd = decl ? ast::dyn_cast<ast::StructDecl>(decl) : nullptr)
    return &sd->getTypeParams();
  return nullptr;
}

/// @p rec with each type parameter of @p params it writes replaced by the
/// same element of @p args (none where @p args is null or shorter).
ast::WrittenDecl replaceParams(const ast::WrittenDecl &rec,
                               const std::vector<const std::string *> &params,
                               const std::vector<ast::WrittenDecl> *args) {
  if (rec.Head) {
    for (size_t i = 0; i < params.size(); ++i)
      if (*params[i] == *rec.Head)
        return args && i < args->size() ? (*args)[i] : ast::WrittenDecl{};
    return {};
  }
  ast::WrittenDecl w = rec;
  for (size_t i = 0; i < rec.Parts.size(); ++i)
    w.Parts[i] = replaceParams(rec.Parts[i], params, args);
  return w;
}
} // namespace

ast::WrittenDecl
Sema::inClassArgs(const ast::WrittenDecl &rec, const ast::Type *owner,
                  const std::vector<ast::WrittenDecl> *args) const {
  static const std::vector<const std::string *> none;
  const std::vector<const std::string *> *params =
      typeParamsOf(genericTemplateOf(owner));
  return replaceParams(rec, params ? *params : none, args);
}

namespace {
/// A type annotation @p ty without its qualifier.
const ast::Type *unqualified(const ast::Type *ty) {
  if (const auto *qt = ty ? ast::dyn_cast<ast::QualifiedType>(ty) : nullptr)
    return qt->getInnerType();
  return ty;
}

/// Which of @p params the annotation @p ty is (a qualifier and an optional
/// aside): null where none.
const std::string *paramNamed(const ast::Type *ty,
                              const std::vector<const std::string *> &params) {
  ty = unqualified(ty);
  if (const auto *ot = ty ? ast::dyn_cast<ast::OptionalType>(ty) : nullptr)
    ty = ot->getInnerType();
  const auto *ct = ty ? ast::dyn_cast<ast::ClassType>(ty) : nullptr;
  if (!ct)
    return nullptr;
  auto it = std::find_if(params.begin(), params.end(),
                         [&](const auto *p) { return *p == ct->getName(); });
  return it == params.end() ? nullptr : *it;
}

using WrittenBindings = std::unordered_map<std::string, ast::WrittenDecl>;

/// Whether @p a and @p b name one class or struct template, each as its
/// module or an importer spells it (`lib::Box`, `Box`): a value's record
/// and the parameter it is given for, which the call's types match.
bool sameTemplateName(const std::string &a, const std::string &b) {
  auto last = [](const std::string &n) {
    const size_t sep = n.rfind(names::kQualSep);
    return sep == std::string::npos ? std::string_view(n)
                                    : std::string_view(n).substr(sep + 2);
  };
  return last(a) == last(b);
}

/// Bind each of @p params the annotation @p ty writes to what @p w, the
/// record of the value given for it, writes there, where it is not bound
/// already.
void bindWritten(const ast::Type *ty, const ast::WrittenDecl &w,
                 const std::vector<const std::string *> &params,
                 WrittenBindings &out) {
  if (const std::string *p = paramNamed(ty, params)) {
    if (w.Head || !w.Parts.empty())
      out.try_emplace(*p, w);
    return;
  }
  ty = unqualified(ty);
  if (const auto *tt = ty ? ast::dyn_cast<ast::TupleType>(ty) : nullptr) {
    const std::vector<ast::Type *> &elements = tt->getElementTypes();
    if (!w.Array && !w.Result && !w.Function && !w.Class &&
        w.Parts.size() == elements.size())
      for (size_t i = 0; i < elements.size(); ++i)
        bindWritten(elements[i], w.Parts[i], params, out);
    return;
  }
  // `Box<U>` against a value written `Box<S>`: by its type arguments.
  if (const auto *gt = ty ? ast::dyn_cast<ast::GenericType>(ty) : nullptr) {
    if (w.Class && sameTemplateName(*w.Class, gt->getName()) &&
        w.Parts.size() == gt->getArgs().size())
      for (size_t i = 0; i < w.Parts.size(); ++i)
        bindWritten(gt->getArgs()[i], w.Parts[i], params, out);
    return;
  }
  const ast::Type *part = nullptr;
  bool fits = false;
  if (const auto *ft = ty ? ast::dyn_cast<ast::FallibleType>(ty) : nullptr) {
    // A value given for a result is its success (`pass(wrap(move s))` in
    // a `try`, which covers `wrap(move s)`: an `S`, given for `U ! A`).
    if (!w.Result) {
      bindWritten(ft->getSuccessType(), w, params, out);
      return;
    }
    part = ft->getSuccessType();
    fits = true;
  } else if (const auto *at =
                 ty ? ast::dyn_cast<ast::ArrayType>(ty) : nullptr) {
    part = at->getElementType();
    fits = w.Array;
  } else if (const auto *xt =
                 ty ? ast::dyn_cast<ast::FixedArrayType>(ty) : nullptr) {
    part = xt->getElementType();
    fits = w.Array;
  } else if (const auto *fnt =
                 ty ? ast::dyn_cast<ast::FunctionType>(ty) : nullptr) {
    part = fnt->getReturnType();
    fits = w.Function;
  }
  if (part && fits && w.Parts.size() == 1)
    bindWritten(part, w.Parts.front(), params, out);
}

/// What the annotation @p ty writes, each of @p params as @p bound says.
ast::WrittenDecl substWritten(const ast::Type *ty,
                              const std::vector<const std::string *> &params,
                              const WrittenBindings &bound) {
  ast::WrittenDecl w;
  if (const std::string *p = paramNamed(ty, params)) {
    auto it = bound.find(*p);
    if (it == bound.end())
      return w;
    // `U?` holds what `U` does: its type parameter, not its parts.
    if (ast::isa<ast::OptionalType>(unqualified(ty)))
      w.Head = it->second.Head;
    else
      w = it->second;
    return w;
  }
  ty = unqualified(ty);
  if (const auto *tt = ty ? ast::dyn_cast<ast::TupleType>(ty) : nullptr) {
    for (const ast::Type *e : tt->getElementTypes())
      w.Parts.push_back(substWritten(e, params, bound));
    return w;
  }
  if (const auto *gt = ty ? ast::dyn_cast<ast::GenericType>(ty) : nullptr) {
    for (const ast::Type *a : gt->getArgs())
      w.Parts.push_back(substWritten(a, params, bound));
    w.Class = &gt->getName();
    return w;
  }
  const ast::Type *part = nullptr;
  if (const auto *ft = ty ? ast::dyn_cast<ast::FallibleType>(ty) : nullptr) {
    part = ft->getSuccessType();
    w.Result = true;
  } else if (const auto *at =
                 ty ? ast::dyn_cast<ast::ArrayType>(ty) : nullptr) {
    part = at->getElementType();
    w.Array = true;
  } else if (const auto *xt =
                 ty ? ast::dyn_cast<ast::FixedArrayType>(ty) : nullptr) {
    part = xt->getElementType();
    w.Array = true;
  } else if (const auto *fnt =
                 ty ? ast::dyn_cast<ast::FunctionType>(ty) : nullptr) {
    part = fnt->getReturnType();
    w.Function = true;
  }
  if (part)
    w.Parts.push_back(substWritten(part, params, bound));
  return w;
}
} // namespace

ast::WrittenDecl
Sema::genericCallWritten(const ast::FuncDecl *fd, const ast::Expr *call,
                         const std::vector<ast::Expr *> &args,
                         const std::vector<const std::string *> *ownerParams,
                         const std::vector<ast::WrittenDecl> *ownerArgs) const {
  std::vector<const std::string *> tps = fd->getTypeParams();
  const std::vector<ast::Param> &params = fd->getParams();
  // The result as written, or as the one `return` of an inferred one
  // writes it where that is a parameter (`=> u`, `=> move u`).
  const ast::Type *result = fd->getReturnType();
  if (!result && fd->hasInferredResult() && fd->getBody() &&
      fd->getBody()->getStatements().size() == 1)
    if (const auto *r = ast::dyn_cast<ast::ReturnStmt>(
            fd->getBody()->getStatements().front()))
      if (const ast::Expr *v = unmoved(r->getReturnValue());
          const auto *id = v ? ast::dyn_cast<ast::Identifier>(v) : nullptr)
        for (const ast::Param &p : params)
          if (p.getName() == id->getName())
            result = p.ParamType;
  if (!result)
    return {};
  WrittenBindings bound;
  // A type argument written binds its parameter (`id<S>(s)`), as the
  // template's copy of the call records it.
  if (const ast::WrittenDecl *written = writtenDecl(call))
    for (size_t i = 0; i < written->Parts.size() && i < tps.size(); ++i)
      bound.emplace(*tps[i], written->Parts[i]);
  // Its owner's parameters are its receiver's type arguments, and hold
  // none of the template's where those are not known (`Bx(G())`, whose
  // record has none): never what an argument writes, which would read a
  // `Bx<G>`'s `T` as an `S` where an argument is one.
  if (ownerParams) {
    for (size_t i = 0; i < ownerParams->size(); ++i)
      bound.emplace(*(*ownerParams)[i], ownerArgs && i < ownerArgs->size()
                                            ? (*ownerArgs)[i]
                                            : ast::WrittenDecl{});
    tps.insert(tps.end(), ownerParams->begin(), ownerParams->end());
  }
  for (size_t i = 0; i < params.size() && i < args.size(); ++i)
    if (params[i].ParamType)
      bindWritten(params[i].ParamType, valueWritten(args[i]), tps, bound);
  return substWritten(result, tps, bound);
}

const ast::FuncDecl *
Sema::templateMethod(const ast::Decl *tmpl, const std::string &name,
                     const std::vector<const std::string *> *&params) const {
  const std::vector<ast::FuncDecl *> *own = nullptr;
  if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl))
    own = &cd->getMethods();
  else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl))
    own = &sd->getMethods();
  for (const ast::FuncDecl *fd : own ? *own : std::vector<ast::FuncDecl *>{})
    if (fd->getName() == name) {
      params = typeParamsOf(tmpl);
      return fd;
    }
  if (auto it = TemplateImpls.find(tmpl); it != TemplateImpls.end())
    for (const ast::ImplDecl *block : it->second)
      for (const ast::FuncDecl *fd : block->getMethods())
        if (fd->getName() == name) {
          params = &block->getTypeParams();
          return fd;
        }
  return nullptr;
}

std::optional<std::vector<ast::WrittenDecl>>
Sema::receiverArgs(const ast::Expr *recv) const {
  // `self`, or a value written `Self`: the template's own parameters.
  auto own = [&]() -> std::optional<std::vector<ast::WrittenDecl>> {
    const std::vector<const std::string *> *params =
        typeParamsOf(genericTemplateOf(recv->getResolvedType()));
    if (!params)
      return std::nullopt;
    std::vector<ast::WrittenDecl> args(params->size());
    for (size_t i = 0; i < params->size(); ++i)
      args[i].Head = (*params)[i];
    return args;
  };
  const ast::Expr *bare = unmoved(recv);
  if (const auto *id = ast::dyn_cast<ast::Identifier>(bare);
      id && id->getName() == names::kSelf)
    return own();
  ast::WrittenDecl w = valueWritten(recv);
  if (!w.Class)
    return std::nullopt;
  if (*w.Class == names::kSelfType)
    return own();
  return w.Parts.items();
}

ast::WrittenDecl Sema::constructorWritten(const ast::CallExpr *c) const {
  const ast::Decl *tmpl = genericTemplateOf(c->getResolvedType());
  const std::vector<const std::string *> *tps = typeParamsOf(tmpl);
  if (!tps)
    return {};
  WrittenBindings bound;
  // Its type arguments as written (`Box<S>(move s)`), or as its
  // `__init__`'s parameters, or a struct's fields, take its arguments.
  if (const ast::WrittenDecl *written = writtenDecl(c)) {
    for (size_t i = 0; i < written->Parts.size() && i < tps->size(); ++i)
      bound.emplace(*(*tps)[i], written->Parts[i]);
  } else {
    const std::vector<const std::string *> *params = nullptr;
    const std::vector<ast::Expr *> &args = c->getArguments();
    if (const ast::FuncDecl *init =
            templateMethod(tmpl, names::kMethodInit, params)) {
      for (size_t i = 0;
           params && i < init->getParams().size() && i < args.size(); ++i)
        if (init->getParams()[i].ParamType)
          bindWritten(init->getParams()[i].ParamType, valueWritten(args[i]),
                      *params, bound);
      // By the block's names, which are the template's in order (`impl
      // P<Y, X>` of a `class P<X, Y>`: the block's `Y` is the class's `X`).
      WrittenBindings byClass;
      for (size_t i = 0; params && i < params->size() && i < tps->size(); ++i)
        if (auto it = bound.find(*(*params)[i]); it != bound.end())
          byClass.emplace(*(*tps)[i], it->second);
      bound = std::move(byClass);
    } else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl)) {
      for (size_t i = 0; i < sd->getFields().size() && i < args.size(); ++i)
        bindWritten(sd->getFields()[i]->getType(), valueWritten(args[i]), *tps,
                    bound);
    }
  }
  ast::WrittenDecl w;
  bool any = false;
  for (const std::string *p : *tps) {
    auto it = bound.find(*p);
    w.Parts.push_back(it == bound.end() ? ast::WrittenDecl{} : it->second);
    any = any || it != bound.end();
  }
  if (!any)
    return {};
  if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl))
    w.Class = &cd->getName();
  else
    w.Class = &ast::cast<ast::StructDecl>(tmpl)->getName();
  return w;
}

ast::WrittenDecl Sema::templateCallWritten(const ast::CallExpr *c) const {
  const std::string &name = c->getCalleeName();
  const size_t open = name.find('<');
  if (c->calleeIsValue() || open == std::string::npos)
    return {};
  if (c->hasOwnerTypeArgs())
    return ownerStaticWritten(c);
  if (auto t = FuncTemplates.find(name.substr(0, open));
      t != FuncTemplates.end())
    return genericCallWritten(t->second, c, c->getArguments());
  // A generic `static fn` (`Own::sid(move s)`): its instance's template.
  if (auto m = MemberInstantiations.find(name);
      m != MemberInstantiations.end() && m->second.Fn)
    if (auto t = MemberInstanceOf.find(m->second.Fn);
        t != MemberInstanceOf.end() && t->second.Fn)
      return genericCallWritten(t->second.Fn, c, c->getArguments());
  // A generic class's or struct's constructor (`Box(move s)`).
  return constructorWritten(c);
}

ast::WrittenDecl Sema::ownerStaticWritten(const ast::CallExpr *c) const {
  // The owner's parameters are its type arguments as written
  // (`Box<S>::make(move s)`), as the template's copy of the call records
  // them.
  const std::string &name = c->getCalleeName();
  const ast::WrittenDecl *owner = writtenDecl(&c->getOwnerTypeArgs());
  const std::vector<ast::WrittenDecl> *ownerArgs =
      owner ? &owner->Parts.items() : nullptr;
  // A generic one (`Box<S>::tagged<int>(move s)`): its instance's template,
  // its block's parameters the owner's.
  if (auto m = MemberInstantiations.find(name);
      m != MemberInstantiations.end() && m->second.Fn) {
    auto t = MemberInstanceOf.find(m->second.Fn);
    if (t == MemberInstanceOf.end() || !t->second.Fn)
      return {};
    const std::vector<const std::string *> *block =
        t->second.Impl ? &t->second.Impl->getTypeParams() : nullptr;
    return genericCallWritten(t->second.Fn, c, c->getArguments(), block,
                              ownerArgs);
  }
  // Another: the template's, found by the instance it is a function of.
  const size_t sep = name.rfind(names::kQualSep);
  if (sep == std::string::npos)
    return {};
  const std::string type = name.substr(0, sep);
  const ast::Type *ty = Ctx.lookupClassType(type);
  if (!ty)
    ty = Ctx.lookupStructType(type);
  const ast::Decl *tmpl = genericTemplateOf(ty);
  const std::vector<const std::string *> *params = nullptr;
  const ast::FuncDecl *fd =
      tmpl ? templateMethod(tmpl, name.substr(sep + 2), params) : nullptr;
  if (!fd || !params || !fd->getTypeParams().empty())
    return {};
  return genericCallWritten(fd, c, c->getArguments(), params, ownerArgs);
}

ast::WrittenDecl Sema::methodCallWritten(const ast::MethodCallExpr *m) const {
  // The method's own name: an instance's is `m<G>`.
  const std::string &name = m->getMethodName();
  const std::string method = name.substr(0, name.find('<'));
  // The receiver's type parameter, where it was read (once: a chain of
  // calls reads its receivers in turn).
  const std::string *head = nullptr;
  if (const ast::FuncDecl *req = boundRequirement(m, nullptr, &head)) {
    // `Self` is the receiver's type parameter.
    static const std::string self(names::kSelfType);
    const std::vector<const std::string *> selfParam{&self};
    WrittenBindings bound;
    bound[self].Head = head;
    return substWritten(req->getReturnType(), selfParam, bound);
  }
  // `s.clone()` with `S is Cloneable` (or Copyable, which implies it) is
  // an `S` too: the built-in trait's `view fn clone() -> Self`.
  if (method == "clone" && m->getArguments().empty()) {
    if (!head)
      head = typeIsParam(m->getReceiver());
    if (head &&
        paramBoundBy(*head, {names::kTraitCloneable, names::kTraitCopyable})) {
      ast::WrittenDecl w;
      w.Head = head;
      return w;
    }
  }
  // A generic method (`h.id(move s)`), of a generic class's instance too,
  // whose parameters are then its receiver's type arguments as written.
  const std::string owner = ownerOf(m->getReceiver());
  if (auto o = MethodTemplates.find(owner); o != MethodTemplates.end())
    if (auto mt = o->second.find(method);
        mt != o->second.end() && mt->second.Fn) {
      const std::vector<const std::string *> *block =
          mt->second.Impl ? &mt->second.Impl->getTypeParams() : nullptr;
      const std::optional<std::vector<ast::WrittenDecl>> args =
          block && !block->empty() ? receiverArgs(m->getReceiver())
                                   : std::nullopt;
      return genericCallWritten(mt->second.Fn, m, m->getArguments(), block,
                                args ? &*args : nullptr);
    }
  // A method of a generic class's or struct's instance (`b.get()` with
  // `b: Box<S>` and `fn get() -> T`): its result as its template writes
  // it, with the receiver's type arguments.
  const ast::Decl *tmpl =
      genericTemplateOf(m->getReceiver()->getResolvedType());
  const std::vector<const std::string *> *params = nullptr;
  const ast::FuncDecl *fd =
      tmpl ? templateMethod(tmpl, method, params) : nullptr;
  if (!fd || !params || !fd->getTypeParams().empty())
    return {};
  // One written `-> Self` (`view fn me() -> view Self`) makes what its
  // receiver is: `self`'s class, or a value's as its record writes it.
  const ast::Type *result = unqualified(fd->getReturnType());
  if (const auto *ct = result ? ast::dyn_cast<ast::ClassType>(result) : nullptr;
      ct && ct->getName() == names::kSelfType) {
    const auto *recv =
        ast::dyn_cast<ast::Identifier>(unmoved(m->getReceiver()));
    if (recv && recv->getName() == names::kSelf) {
      static const std::string self(names::kSelfType);
      ast::WrittenDecl w;
      w.Class = &self;
      return w;
    }
    ast::WrittenDecl w = valueWritten(m->getReceiver());
    return w.Class ? w : ast::WrittenDecl{};
  }
  const std::optional<std::vector<ast::WrittenDecl>> args =
      receiverArgs(m->getReceiver());
  return genericCallWritten(fd, m, m->getArguments(), params,
                            args ? &*args : nullptr);
}

bool Sema::paramBoundBy(const std::string &param,
                        std::initializer_list<const char *> traits) const {
  if (InstantiatingTemplates.empty())
    return false;
  const std::vector<const std::string *> *params = nullptr;
  const ast::TypeParamBounds *bounds = nullptr;
  const ast::TypeParamBounds *block = nullptr;
  instanceParamBounds(params, bounds, &block);
  auto names = [&](const std::vector<ast::Type *> &list) {
    for (const ast::Type *bound : list)
      for (const char *trait : traits)
        if (traitAnnotationName(bound) == trait)
          return true;
    return false;
  };
  for (size_t i = 0;
       params && bounds && i < params->size() && i < bounds->size(); ++i)
    if (*(*params)[i] == param &&
        (names((*bounds)[i]) ||
         (block && i < block->size() && names((*block)[i]))))
      return true;
  return false;
}

const ast::WrittenDecl *Sema::varWritten(const std::string &name) const {
  const std::string key = varKey(name);
  if (VarAnnotation.count(key)) {
    auto it = VarWritten.find(key);
    return it == VarWritten.end() ? nullptr : &it->second;
  }
  auto it = VarElementWritten.find(key);
  return it == VarElementWritten.end() ? nullptr : &it->second;
}

const std::string *Sema::typeIsParam(const ast::Expr *e) const {
  e = unmoved(e);
  if (const auto *id = ast::dyn_cast<ast::Identifier>(e);
      id && !VarAnnotation.count(varKey(id->getName()))) {
    auto it = VarHeadParam.find(varKey(id->getName()));
    return it == VarHeadParam.end() ? nullptr : it->second;
  }
  // A conditional whose branches are both one, a call that makes one
  // (`id(move s)`, `id<S>(move s)`, `f(move s)` with `f: fn(S) -> S`), the
  // success of a `try` of a result whose success is one (`try move r`).
  if (ast::isa<ast::TernaryExpr>(e) || ast::isa<ast::CallExpr>(e) ||
      ast::isa<ast::CallValueExpr>(e) || ast::isa<ast::MethodCallExpr>(e) ||
      ast::isa<ast::TryExpr>(e))
    return valueWritten(e).Head;
  bool whole = false;
  const std::optional<ast::WrittenDecl> w = writtenPart(e, &whole);
  return w && whole ? w->Head : nullptr;
}

namespace {
/// Whether @p a and @p b write the same.
bool sameWritten(const ast::WrittenDecl &a, const ast::WrittenDecl &b) {
  if (a.Head != b.Head || a.Array != b.Array || a.Result != b.Result ||
      a.Function != b.Function || a.Class != b.Class ||
      a.Parts.size() != b.Parts.size())
    return false;
  for (size_t i = 0; i < a.Parts.size(); ++i)
    if (!sameWritten(a.Parts[i], b.Parts[i]))
      return false;
  return true;
}
} // namespace

ast::WrittenDecl Sema::valueWritten(const ast::Expr *e) const {
  // Once per expression and type (a call's type may change as it is
  // checked: a `try` covers it, a bound gives its result).
  const ast::Type *ty = e ? e->getResolvedType() : nullptr;
  auto known = [&](const ast::Expr *x) {
    auto it = ValuesWritten.find(x);
    return it != ValuesWritten.end() && it->second.Type == x->getResolvedType();
  };
  if (ty && known(e))
    return ValuesWritten.find(e)->second.Written;
  // A chain of links (`b.f().f()...`, `p.0.v`) is read from its innermost
  // link out, each once, so that no link's reading recurses down the rest
  // (2,000 links overflowed a sanitized compiler's stack).
  std::vector<const ast::Expr *> below;
  for (const ast::Expr *x = unmoved(e);;) {
    const ast::Expr *op =
        ast::isa<ast::BinaryExpr>(x) ? nullptr : ast::chainOperand(x);
    op = op ? unmoved(op) : nullptr;
    if (!op || !op->getResolvedType() || known(op))
      break;
    below.push_back(op);
    x = op;
  }
  for (auto it = below.rbegin(); it != below.rend(); ++it)
    valueWritten(*it);
  ast::WrittenDecl w = valueWrittenNow(e);
  if (ty)
    ValuesWritten[e] = ValueWrittenEntry{ty, w};
  return w;
}

ast::WrittenDecl Sema::valueWrittenNow(const ast::Expr *e) const {
  ast::WrittenDecl w;
  const ast::Expr *lit = unmoved(e);
  if (const auto *t = ast::dyn_cast<ast::TupleLiteralExpr>(lit)) {
    for (const ast::Expr *element : t->getElements())
      w.Parts.push_back(valueWritten(element));
    return w;
  }
  if (const auto *a = ast::dyn_cast<ast::ArrayLiteralExpr>(lit)) {
    // One element for all, as `xs: [T]` writes it: what each writes alike.
    w.Array = true;
    ast::WrittenDecl element;
    for (size_t i = 0; i < a->getElements().size(); ++i) {
      ast::WrittenDecl here = valueWritten(a->getElements()[i]);
      if (i == 0) {
        element = std::move(here);
      } else if (!sameWritten(element, here)) {
        element = ast::WrittenDecl{};
        break;
      }
    }
    w.Parts.push_back(std::move(element));
    return w;
  }
  // A call: of a function value or a lambda, what its result is written
  // as (`f(move s)` with `f = fn(y: S) -> S { ... }`); of a template of
  // this module, what its result is made of (`wrap(move s)` with
  // `fn wrap<U>(u: U) -> U ! A` is an `S ! A`).
  auto resultOf = [](const ast::WrittenDecl *fn) {
    return fn && fn->Function && fn->Parts.size() == 1 ? fn->Parts.front()
                                                       : ast::WrittenDecl{};
  };
  // A call a `try` covers is its success (`try wrap(move s).read()`, whose
  // receiver is the success of `wrap(move s)`): its type is no result.
  auto covered = [&](ast::WrittenDecl rec) {
    const ast::Type *ty = unqualified(lit->getResolvedType());
    if (rec.Result && rec.Parts.size() == 1 && ty &&
        !ast::isa<ast::FallibleType>(ty))
      return rec.Parts.front();
    return rec;
  };
  if (const auto *c = ast::dyn_cast<ast::CallExpr>(lit))
    return covered(c->calleeIsValue() ? resultOf(varWritten(c->getCalleeName()))
                                      : templateCallWritten(c));
  if (const auto *c = ast::dyn_cast<ast::CallValueExpr>(lit)) {
    const ast::WrittenDecl fn = valueWritten(c->getCallee());
    return covered(resultOf(&fn));
  }
  if (const auto *m = ast::dyn_cast<ast::MethodCallExpr>(lit))
    return covered(methodCallWritten(m));
  if (const auto *l = ast::dyn_cast<ast::LambdaExpr>(lit)) {
    if (const ast::WrittenDecl *fn = writtenDecl(l))
      return *fn;
    if (auto it = LambdaResultWritten.find(l);
        it != LambdaResultWritten.end()) {
      w.Function = true;
      w.Parts.push_back(it->second);
    }
    return w;
  }
  // `try r`: the success of what `r` writes (`S` of an `r: S ! A`); a
  // call it covers is its success already.
  if (const auto *t = ast::dyn_cast<ast::TryExpr>(lit)) {
    const ast::WrittenDecl r = valueWritten(t->getOperand());
    if (r.Result && r.Parts.size() == 1)
      return r.Parts.front();
    return detail::isCallish(unmoved(t->getOperand())) ? r : w;
  }
  // A conditional: what both branches write alike, or their one type
  // parameter.
  if (const auto *t = ast::dyn_cast<ast::TernaryExpr>(lit)) {
    ast::WrittenDecl yes = valueWritten(t->getTrueExpr());
    const ast::WrittenDecl no = valueWritten(t->getFalseExpr());
    if (sameWritten(yes, no))
      return yes;
    w.Head = yes.Head == no.Head ? yes.Head : nullptr;
    return w;
  }
  bool whole = false;
  if (std::optional<ast::WrittenDecl> p = writtenPart(e, &whole); p && whole)
    w = std::move(*p);
  if (!w.Head)
    w.Head = typeIsParam(e);
  return w;
}

// -- Result mode

bool Sema::checkResultMatch(ast::MatchStmt *node, ast::Type *subjectTy) {
  auto *ft = ast::dyn_cast<ast::FallibleType>(subjectTy);
  ast::Type *success = ft ? ft->getSuccessType() : nullptr;
  const std::vector<ast::Type *> members = errorsOf(subjectTy);
  const std::string subjName = typeName(subjectTy);
  const ast::Expr *subject = node->getSubject();
  // An arm's side is written: an unmarked arm takes the value, and an arm
  // marked `!` an error, also where the value's type is one of the errors
  // (`err::Status ! err::Status`) or a strict subclass of one (`S ! A`).
  const bool both =
      ft && std::find(members.begin(), members.end(), success) != members.end();
  // The cases no arm above took.
  bool successLeft = ft != nullptr;
  std::vector<ast::Type *> left = members;
  auto everyCaseTaken = [&] { return !successLeft && left.empty(); };
  // An arm above is named by its type as it is written: in an instance, as
  // its template writes it (`T`, not `A | B`) (#561).
  std::string valueTaker; // the arm that took the value
  // The members an arm above took, each with that arm: an arm after it
  // naming one of them is unreachable because of it.
  std::vector<std::pair<ast::Type *, std::string>> takers;
  auto takersOf = [&](const std::vector<ast::Type *> &taken) {
    std::vector<std::string> arms;
    for (ast::Type *m : taken) {
      auto by = std::find_if(takers.begin(), takers.end(),
                             [&](const auto &t) { return t.first == m; });
      const std::string arm = by != takers.end() ? by->second : typeName(m);
      if (std::find(arms.begin(), arms.end(), arm) == arms.end())
        arms.push_back(arm);
    }
    return arms;
  };
  // The classes an arm above takes every error of, a strict subclass of a
  // member or a superclass of some, each with that arm: an arm takes an
  // error of its class or of a subclass of it (#471).
  std::vector<std::pair<ast::ClassType *, std::string>> classesTaken;
  // The arm above that takes every error of class @p t, or null.
  auto takenBy = [&](ast::Type *t) -> const std::string * {
    auto *ct = ast::dyn_cast<ast::ClassType>(t);
    if (!ct)
      return nullptr;
    for (const auto &[above, arm] : classesTaken)
      if (ct->isSubtypeOf(above))
        return &arm;
    return nullptr;
  };
  // The members that are strict subclasses of the class @p t: the errors a
  // marked arm naming a superclass of them takes, every one of which is of
  // its class.  No two members are related, so @p t is no member then.
  auto membersUnder = [&](ast::Type *t) {
    std::vector<ast::Type *> under;
    if (auto *ct = ast::dyn_cast<ast::ClassType>(t))
      for (ast::Type *m : members)
        if (auto *mc = ast::dyn_cast<ast::ClassType>(m);
            mc && mc != ct && mc->isSubtypeOf(ct))
          under.push_back(m);
    return under;
  };
  // What the type @p t of an arm is of the subject's errors, as a '!' arm
  // reads it: one of them, a set of them (a type parameter that stands for
  // a set value), a strict subclass of a class one, or a superclass of
  // some (`is an error`); empty where it is none of these.
  auto errorArmNames = [&](ast::Type *t) -> std::string {
    if (ast::isa<ast::FallibleType>(t))
      return "";
    if (std::vector<ast::Type *> named = errorsOf(t);
        !named.empty() && unfitMembers(named, members).empty() &&
        std::all_of(named.begin(), named.end(), [&](ast::Type *n) {
          return std::find(members.begin(), members.end(), n) != members.end();
        }))
      return named.size() == 1 && named.front() == t ? "is an error"
                                                     : "is a set of errors";
    if (ast::Type *base = memberInto(t, members); base && base != t)
      return "is a subclass of '" + typeName(base) + "', an error";
    if (const std::vector<ast::Type *> under = membersUnder(t); !under.empty())
      return "is a superclass of " + quotedList(under) +
             (under.size() == 1 ? ", an error" : ", errors");
    return "";
  };
  bool ok = true;
  bool seenWildcard = false;
  for (size_t index = 0; index < node->getArms().size(); ++index) {
    ast::MatchArm *arm = node->getArms()[index];
    arm->setTakesError(false);
    // The advice for an arm written for an error without its mark, held
    // until the arm is checked as marked: reported only where that has no
    // error of its own, which is the one reported then, so that the
    // advice applied compiles.  The errors reported before the check.
    std::string unmarkedAdvice;
    unsigned errorsBeforeMarked = 0;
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
      if (everyCaseTaken()) {
        error(arm->getLocation(),
              "unreachable arm: the arms above match every value of '" +
                  subjName + "'");
        ok = false;
      } else if (arm->hasBinding()) {
        // `e: _`: what the arms above leave (docs/language/20-errors.md,
        // "What e: _ binds").
        ast::Type *bindTy = nullptr;
        if (!successLeft)
          bindTy = Ctx.getErrorSetType(left);
        else if (left.empty() && success == Ctx.getVoidTy())
          error(arm->getLocation(),
                "'" + arm->getBinding() + "' would bind the success of '" +
                    subjName + "', which has no value: write the arm as '_'");
        else if (left.empty())
          bindTy = success;
        else
          bindTy = Ctx.getFallibleType(success, left);
        if (!bindTy) {
          ok = false;
          declarePoisoned(CurrentScope, arm->getBinding());
        } else {
          // Only errors are left: the binding holds an error (bindArmName
          // reads the side).
          arm->setTakesError(!successLeft);
          if (!bindArmName(arm, subject, bindTy)) {
            ok = false;
          } else {
            arm->setBindType(bindTy);
            // A set value raised from it came from the subject (rule 1).
            if (ast::isa<ast::ErrorSetType>(bindTy) || !successLeft)
              SetValueSources[varKey(arm->getBinding())] = errorSource(subject);
            // One that may hold the success is no error (rule 3).
            if (successLeft && ast::isa<ast::FallibleType>(bindTy))
              WildcardSuccess[varKey(arm->getBinding())] = subjectTy;
            // Its value is the subject's: so is what the template writes
            // for it, the success's where it holds the value (`S` of an
            // `r: S ! A`).
            noteWritten(arm->getBinding(), nullptr, subject);
            noteWildcardWritten(arm->getBinding(), subject,
                                successLeft && left.empty(),
                                successLeft && !left.empty());
          }
        }
      }
      successLeft = false;
      left.clear();
    } else if (arm->isLiteral()) {
      error(arm->getLocation(), "match on '" + subjName +
                                    "' requires type-name arms, not literal "
                                    "patterns");
      ok = false;
    } else {
      // An arm of a template naming a type parameter `T` that is an optional
      // `X?` is copied as the arm on `X`, for an optional subject (ASTCloner).
      // A result's value is matched whole: the arm names the `X?` itself.
      if (arm->getBindType() != arm->getArmType()) {
        arm->setArmType(arm->getBindType());
        arm->setBindType(nullptr);
      }
      TypeContext what("match arm");
      what.setFunction(enclosingFunction());
      // The arm's type as its template writes it, the binding's annotation.
      const ast::Type *annotation = arm->getArmType();
      const auto [armTy, written] =
          resolveSlot(arm->getArmType(), arm->getLocation(), what);
      arm->setArmType(armTy);
      const std::string armText = arm->getSpelling() ? *arm->getSpelling()
                                  : armTy            ? typeName(armTy)
                                                     : std::string();
      ast::Type *bindTy = nullptr;
      // `! e: E`: the arm takes an error, never the value.
      bool marked = arm->hasErrorMark();
      // `the 'A' arm above already matches it`, `the 'A' and 'B' arms`.
      auto unreachable = [&](const std::vector<std::string> &above) {
        std::string msg = "unreachable arm: the ";
        for (size_t i = 0; i < above.size(); ++i)
          msg += (i == 0                  ? "'"
                  : i + 1 == above.size() ? " and '"
                                          : ", '") +
                 above[i] + "'";
        msg += above.size() > 1 ? " arms above already match it"
                                : " arm above already matches it";
        error(arm->getLocation(), msg);
        ok = false;
      };
      // The arm marked, its type spelled as written (`err::Status`).  In an
      // instance, as the template's own module writes it (the cloner's
      // spelling): a type parameter (`! x: U`), a type built from one
      // (`! x: W<U>`), and that module's names (`err::Status`, `Failed`),
      // so that the advice applied to the template's source compiles in
      // every instance.
      auto markedText = [&] {
        if (const std::string *spelling = arm->getSpelling())
          return markedArmText(arm, *spelling);
        return markedArmText(arm,
                             typeName(const_cast<ast::Type *>(annotation)));
      };
      // A type a marked arm reads as errors of the subject though it is the
      // value's type too: a strict subclass of a class error (`! s: Sub` on
      // a `Sub ! Base`, a class test), a superclass of some (`! a: Animal`
      // on an `Animal ! Dog`), or a set of its errors (`! e: T` on a `T ! A |
      // B`, `T` an `A | B`).  Never a result (`! x: Str ! B`).
      auto namesErrors = [&](ast::Type *t) {
        return !ast::isa<ast::FallibleType>(t) &&
               (unfitMembers(errorsOf(t), members).empty() ||
                !membersUnder(t).empty());
      };
      // An unmarked arm of a result takes its value: an arm naming an
      // error that is not the value is the arm written for the error
      // without its mark.  So is one naming the value's type after the
      // value was taken, where it names errors left too: an error of the
      // value's type, a strict subclass of one no arm above tests, or a
      // set of errors some of which are left (`w: T` on a `T ! A | B`).
      // Either is read as marked, so the arm counts for the errors it
      // names, and reported once.  On a set value, which has no value,
      // every arm names an error unmarked.
      if (armTy && !marked && ft && armTy != success) {
        if (const std::string what = errorArmNames(armTy); !what.empty()) {
          unmarkedAdvice = "'" + typeName(armTy) + "' ";
          unmarkedAdvice += what;
          unmarkedAdvice += " of '" + subjName;
          unmarkedAdvice += "', and an error arm starts with '!': write '";
          unmarkedAdvice += markedText() + "'";
        }
      } else if (armTy && !marked && ft && !successLeft) {
        ast::Type *base = memberInto(armTy, members);
        bool markable =
            base && std::find(left.begin(), left.end(), base) != left.end() &&
            (base == armTy || !takenBy(armTy));
        auto anyLeft = [&](const std::vector<ast::Type *> &named) {
          return std::any_of(named.begin(), named.end(), [&](auto *n) {
            return std::find(left.begin(), left.end(), n) != left.end();
          });
        };
        if (!base && !membersUnder(armTy).empty())
          markable = anyLeft(membersUnder(armTy));
        else if (!base && namesErrors(armTy))
          markable = anyLeft(errorsOf(armTy));
        if (markable)
          unmarkedAdvice = "unreachable arm: the '" + typeName(armTy) +
                           "' arm above takes the value of '" + subjName +
                           "': write '" + markedText() + "' for the error";
      }
      if (!unmarkedAdvice.empty()) {
        ok = false;
        marked = true;
        errorsBeforeMarked = Diags.getErrorCount();
      }
      if (!armTy) {
        ok = false;
      } else if (ft && armTy == success && !marked) {
        if (!successLeft) {
          // The value is taken, and the arm names no error left.
          unreachable({valueTaker});
        } else if (armTy == Ctx.getVoidTy() && arm->hasBinding()) {
          error(arm->getLocation(),
                "a 'void' arm binds nothing: write the arm as 'void'");
          ok = false;
        } else {
          successLeft = false;
          valueTaker = armText;
          bindTy = armTy == Ctx.getVoidTy() ? nullptr : armTy;
        }
      } else if (marked && ft && armTy == success && !both &&
                 !namesErrors(armTy)) {
        error(arm->getLocation(),
              "'" + typeName(armTy) + "' is the " +
                  (armTy == Ctx.getVoidTy() ? "success" : "value") + " of '" +
                  subjName + "', not an error: drop the '!'");
        ok = false;
      } else if (std::vector<ast::Type *> named = errorsOf(armTy);
                 !ast::isa<ast::FallibleType>(armTy) && !named.empty() &&
                 unfitMembers(named, members).empty() &&
                 std::all_of(named.begin(), named.end(), [&](ast::Type *n) {
                   return std::find(members.begin(), members.end(), n) !=
                          members.end();
                 })) {
        // One member, or a set of members (a type parameter's set value):
        // the arm takes those the arms above left.
        std::vector<ast::Type *> taken;
        for (ast::Type *n : named)
          if (std::find(left.begin(), left.end(), n) != left.end())
            taken.push_back(n);
        if (taken.empty()) {
          unreachable(takersOf(named));
        } else {
          for (ast::Type *n : taken) {
            std::erase(left, n);
            takers.emplace_back(n, armText);
          }
          bindTy = Ctx.getErrorSetType(taken);
          arm->setTakesError(true);
        }
      } else if (ast::Type *base = memberInto(armTy, members);
                 base && base != armTy) {
        // A strict subclass of a class member: a runtime class test on the
        // errors of that member's tag, before its arm, which takes an error
        // of the class or of a subclass of it.
        if (std::find(left.begin(), left.end(), base) == left.end()) {
          unreachable(takersOf({base}));
        } else if (const std::string *above = takenBy(armTy)) {
          unreachable({*above});
        } else {
          classesTaken.emplace_back(ast::cast<ast::ClassType>(armTy), armText);
          bindTy = armTy;
          arm->setTakesError(true);
        }
      } else if (const std::vector<ast::Type *> under = membersUnder(armTy);
                 !under.empty()) {
        // A superclass of some members: every error of theirs is of its
        // class, so the arm takes those the arms above left, as an object
        // of the superclass.
        std::vector<ast::Type *> taken;
        for (ast::Type *m : under)
          if (std::find(left.begin(), left.end(), m) != left.end())
            taken.push_back(m);
        auto *armCt = ast::cast<ast::ClassType>(armTy);
        if (taken.empty()) {
          unreachable(takersOf(under));
        } else {
          // The arm takes them even when its binding is rejected below, so
          // an arm after it naming one of them names this arm.
          for (ast::Type *m : taken) {
            std::erase(left, m);
            takers.emplace_back(m, armText);
          }
          classesTaken.emplace_back(armCt, armText);
          if (arm->hasBinding() && arm->getMode() == ast::ParamMode::Inout) {
            // What it binds goes back as the member's error, which an
            // object of the superclass written through it need not be.
            error(arm->getLocation(),
                  "'inout' arm '" + arm->getBinding() + "' cannot bind " +
                      quotedList(taken) + " as " +
                      (taken.size() == 1 ? "its" : "their") + " superclass '" +
                      typeName(armTy) + "': an object of '" + typeName(armTy) +
                      "' written through it need not be " +
                      (taken.size() == 1 ? "one" : "one of them") +
                      "; bind it without 'inout'");
            ok = false;
          } else {
            bindTy = armTy;
            arm->setTakesError(true);
          }
        }
      } else {
        // An unmarked arm that is not the value names neither side; a
        // result is never an error, though it names errors (`x: Str ! B` on
        // `A ! A | B`).  The subject's own type is the whole result (`x: T !
        // A` on a `T ! A`), which no arm names either.
        const bool whole = !marked && ft && armTy == subjectTy;
        const char *is = "not an error";
        if (whole)
          is = success == Ctx.getVoidTy()
                   ? "the whole result, not its success or an error"
                   : "the whole result, not its value or an error";
        else if (!marked && ft)
          is = success == Ctx.getVoidTy() ? "neither the success nor an error"
                                          : "neither the value nor an error";
        std::string msg = "'" + typeName(armTy) + "' is " + is;
        if (!whole)
          msg += " of '" + subjName + "'";
        if (marked)
          msg += ": a '!' arm names one of its errors";
        else if (ft)
          msg += success == Ctx.getVoidTy()
                     ? ": an unmarked arm names 'void' (its success), and a "
                       "'!' arm one of its errors"
                     : ": an unmarked arm names the value type ('" +
                           typeName(success) +
                           "'), and a '!' arm one of its errors";
        error(arm->getLocation(), msg);
        ok = false;
      }
      // An arm whose side is already wrong (an error arm without its `!`) is
      // not told how it binds on top of that.
      bool bound = false;
      if (arm->hasBinding() && bindTy) {
        const bool savedSide =
            std::exchange(ArmSideUnmarked, !unmarkedAdvice.empty());
        bound = bindArmName(arm, subject, bindTy, written);
        ArmSideUnmarked = savedSide;
      }
      if (arm->hasBinding()) {
        if (!bindTy) {
          declarePoisoned(CurrentScope, arm->getBinding());
        } else if (!bound) {
          ok = false;
        } else {
          arm->setBindType(bindTy);
          if (ast::isa<ast::ErrorSetType>(bindTy))
            SetValueSources[varKey(arm->getBinding())] = errorSource(subject);
          noteWritten(arm->getBinding(), annotation, nullptr, writtenDecl(arm));
        }
      } else if (bindTy && !written.FromArgument &&
                 !checkArmForm(subject, bindTy, written, "the arm matches",
                               arm->getLocation())) {
        ok = false;
      }
    }
    if (!unmarkedAdvice.empty() && Diags.getErrorCount() == errorsBeforeMarked)
      error(arm->getLocation(), unmarkedAdvice);
    if (!visitArmBody(arm, subject))
      ok = false;
  }
  // A `match` on a result handles every case: dropping an error silently is
  // what rule 2 forbids.  One on a set value need not.
  if (ok && ft && !everyCaseTaken()) {
    // An error that is the value's type too is named as one, and its arm
    // marked: `the error 'err::Status'`, `a '! err::Status' arm`.
    auto caseName = [&](ast::Type *t) {
      return t == success ? "the error '" + typeName(t) + "'"
                          : "'" + typeName(t) + "'";
    };
    // The arms are code: another module's types by its qualifier, and a
    // module no import names imported first.
    std::vector<std::string> imports;
    auto armName = [&](ast::Type *t) {
      return "a '! " + adviceName(typeName(t), imports) + "'";
    };
    std::string cases;
    std::string arm;
    if (successLeft) {
      cases = success == Ctx.getVoidTy()
                  ? std::string("success")
                  : "the value ('" + typeName(success) + "')";
      arm = success == Ctx.getVoidTy()
                ? std::string("a 'void'")
                : article(adviceName(typeName(success), imports));
    }
    if (!left.empty()) {
      std::string errs;
      for (size_t i = 0; i < left.size(); ++i) {
        if (i)
          errs += i + 1 == left.size() ? " and " : ", ";
        errs += caseName(left[i]);
      }
      cases +=
          cases.empty() ? errs : (left.size() == 1 ? " and " : ", ") + errs;
      if (arm.empty() && left.size() == 1)
        arm = armName(left.front());
    }
    const bool several = (successLeft ? 1 : 0) + left.size() > 1;
    // Each arm as it starts: the value's unmarked, an error's marked.
    std::vector<std::string> starts;
    if (successLeft)
      starts.push_back("'" + adviceName(typeName(success), imports) + "'");
    for (ast::Type *t : left)
      starts.push_back("'! " + adviceName(typeName(t), imports) + "'");
    std::string their = "their arms (";
    for (size_t i = 0; i < starts.size(); ++i) {
      if (i)
        their += i + 1 == starts.size() ? " and " : ", ";
      their += starts[i];
    }
    their += ")";
    // Where the arms need an import, the fallback needs none.
    error(node->getLocation(),
          "the 'match' on '" + subjName + "' does not handle " + cases + ": " +
              importsFirst(imports) + "add " +
              (several ? their : arm + " arm") +
              (imports.empty() ? ", or an" : ", or add an") +
              " 'e: _' or '_' arm");
    ok = false;
  }
  return ok;
}

} // namespace sema
} // namespace paykan
