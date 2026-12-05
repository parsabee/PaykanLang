// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Semantic analysis: error results (docs/language/20-errors.md).
//
// A result `T ! E` is a value of the success type `T` or of one of the
// error types of its set `E`; `! E` has no value on success.  An error set
// is canonical (ASTContext::canonicalMembers): its members expanded from the
// named sets (`errors FileErrors = NotFound | Denied;`), sorted by their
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
#include <optional>

namespace paykan {
namespace sema {

namespace {

/// An instantiation shown by its template's name, as it was written.
std::string writtenName(const std::string &shown) {
  return shown.substr(0, shown.find('<'));
}

/// Whether @p ty, an annotation, is a result written with `!` (a parsed
/// FallibleType, or an instance's copy of one), not a canonical result a
/// type argument put there.
bool writtenFallible(const ast::ASTContext &ctx, const ast::Type *ty) {
  return ty && ast::isa<ast::FallibleType>(ty) && !ctx.isInternedResultType(ty);
}

/// @p arm as it would be written naming the type parameter @p param, with
/// its mode: `v: inout T`.
std::string valueArmText(const ast::MatchArm *arm, const std::string &param) {
  std::string text;
  if (arm->hasBinding())
    text += arm->getBinding() + ": ";
  if (arm->getMode() != ast::ParamMode::Value)
    text += std::string(ast::paramModeName(arm->getMode())) + " ";
  return text + param;
}

/// @p spelled with each name qualified by @p qual (`holds::`) written
/// without it: `holds::Box<holds::Failed>` is `Box<Failed>`.
std::string withoutQualifier(const std::string &spelled,
                             const std::string &qual) {
  std::string out;
  for (size_t i = 0; i < spelled.size();) {
    const bool start =
        i == 0 ||
        (std::isalnum(static_cast<unsigned char>(spelled[i - 1])) == 0 &&
         spelled[i - 1] != '_' && spelled[i - 1] != ':');
    if (start && spelled.compare(i, qual.size(), qual) == 0) {
      i += qual.size();
      continue;
    }
    out += spelled[i++];
  }
  return out;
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

std::string detail::article(const std::string &spelling) {
  const char c = spelling.empty() ? 'x' : spelling.front();
  return std::string(std::string_view("aeiouAEIOU").find(c) !=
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

// -- Named sets

bool Sema::declareErrorSets(ast::TranslationUnit *tu) {
  bool ok = true;
  for (ast::ErrorSetDecl *es : tu->getErrorSetDecls()) {
    if (!checkDeclNameAvailable(es->getName(), es->getLocation(),
                                DeclKind::ErrorSet)) {
      ok = false;
      continue;
    }
    ErrorSets[es->getName()].Decl = es;
  }
  return ok;
}

const Sema::ErrorSetInfo *Sema::resolveErrorSet(const std::string &name) {
  auto it = ErrorSets.find(name);
  if (it == ErrorSets.end())
    return nullptr;
  ErrorSetInfo &info = it->second;
  switch (info.St) {
  case ErrorSetInfo::State::Done:
    return &info;
  case ErrorSetInfo::State::Failed:
    ++SuppressedFollowOns;
    return &info;
  case ErrorSetInfo::State::InProgress:
    error(info.Decl->getLocation(), "error set '" + name + "' names itself");
    info.St = ErrorSetInfo::State::Failed;
    return &info;
  case ErrorSetInfo::State::Pending:
    break;
  }
  info.St = ErrorSetInfo::State::InProgress;
  const std::string setText = "error set '" + name + "'";
  TypeContext what(setText);
  what.setBlockTrait(); // no type parameter can stand there
  std::vector<ast::Type *> members;
  const bool ok = resolveErrorMembers(info.Decl->getMembers(), setText,
                                      /*named=*/true, info.Decl->getLocation(),
                                      what, members);
  // (A cycle reported above failed it on the way.)
  if (info.St == ErrorSetInfo::State::Failed)
    return &info;
  if (!ok) {
    info.St = ErrorSetInfo::State::Failed;
    return &info;
  }
  if (!checkUnrelatedMembers(members, setText, nullptr,
                             info.Decl->getLocation())) {
    info.St = ErrorSetInfo::State::Failed;
    return &info;
  }
  info.Members = std::move(members);
  info.St = ErrorSetInfo::State::Done;
  return &info;
}

bool Sema::resolveErrorSets(ast::TranslationUnit *tu) {
  bool ok = true;
  for (ast::ErrorSetDecl *es : tu->getErrorSetDecls()) {
    auto it = ErrorSets.find(es->getName());
    if (it == ErrorSets.end() || it->second.Decl != es)
      continue; // its name was refused
    const ErrorSetInfo *info = resolveErrorSet(es->getName());
    if (!info || info->St != ErrorSetInfo::State::Done) {
      ok = false;
      continue;
    }
    // A public set is a public surface: an importer names its members.
    if (isModuleOwnName(es->getName()))
      continue;
    for (ast::Type *m : info->Members)
      if (std::string priv = privateTypeIn(m); !priv.empty()) {
        error(es->getLocation(), "error set '" + es->getName() +
                                     "' is public but names the private "
                                     "type '" +
                                     priv +
                                     "'; make the error set private or the "
                                     "type public");
        ReportedPrivateMembers.insert(priv);
        ok = false;
        break;
      }
  }
  return ok;
}

bool Sema::resolveErrorMembers(const std::vector<ast::Type *> &written,
                               const std::string &setText, bool named,
                               ast::SourceLocation loc,
                               const TypeContext &context,
                               std::vector<ast::Type *> &out) {
  bool ok = true;
  std::vector<ast::Type *> all;
  // The members as written, each once: a type, or a named set by name.
  std::vector<const void *> direct;
  auto once = [&](const void *key, const std::string &shown,
                  ast::SourceLocation at) {
    if (std::find(direct.begin(), direct.end(), key) != direct.end()) {
      error(at, "'" + shown + "' is named twice in " + setText);
      ok = false;
      return false;
    }
    direct.push_back(key);
    return true;
  };
  for (ast::Type *w : written) {
    const ast::SourceLocation at =
        w->getLocation().isValid() ? w->getLocation() : loc;
    if (auto *ct = ast::dyn_cast<ast::ClassType>(w);
        ct && isErrorSetName(ct->getName()) &&
        !Ctx.lookupClassType(ct->getName())) {
      const ErrorSetInfo *info = resolveErrorSet(ct->getName());
      if (!info || info->St != ErrorSetInfo::State::Done) {
        ok = false;
        continue;
      }
      if (once(info, ct->getName(), at))
        all.insert(all.end(), info->Members.begin(), info->Members.end());
      continue;
    }
    ast::Type *m = resolveType(w, at, context);
    (void)takeQualifier(); // a member takes none (the parser's rule)
    if (!m) {
      ok = false;
      continue;
    }
    // (A named set of one member resolves to the member: named twice when
    // the member is too.)
    if (!once(m, typeName(m), at))
      continue;
    all.push_back(m);
    PendingRaisable p{m, setText, named, at};
    if (RaisablesKnown) {
      if (!checkMemberRaisable(p))
        ok = false;
    } else {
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
                                 ast::SourceLocation loc) {
  // A subclass goes into the set as its base, so every error has one tag.
  for (ast::Type *sub : members) {
    auto *sc = ast::dyn_cast<ast::ClassType>(sub);
    if (!sc)
      continue;
    for (ast::Type *base : members) {
      auto *bc = ast::dyn_cast<ast::ClassType>(base);
      if (!bc || bc == sc || !sc->isSubtypeOf(bc))
        continue;
      std::vector<ast::Type *> rest = members;
      std::erase(rest, sub);
      const std::string carrier =
          success ? typeName(Ctx.getFallibleType(success, rest))
                  : typeName(Ctx.getErrorSetType(rest));
      std::string msg =
          "'" + typeName(sub) + "' and '" + typeName(base) + "' are both in ";
      msg += setText;
      msg += ", and '" + typeName(sub) + "' is a subclass of '" +
             typeName(base) + "': '";
      msg += carrier;
      // On a result, the arm that tests it is marked: `! Sub`.
      msg += "' carries it, and a '" + std::string(success ? "! " : "") +
             typeName(sub) + "' arm matches it";
      error(loc, msg);
      return false;
    }
  }
  return true;
}

ast::Type *Sema::resolveFallibleAnnotation(ast::FallibleType *ft,
                                           ast::SourceLocation loc,
                                           const TypeContext &context) {
  const ast::SourceLocation at =
      ft->getLocation().isValid() ? ft->getLocation() : loc;
  // A member its template wrote as a type parameter (generics over error
  // sets come later).
  if (!ft->getParamMembers().empty()) {
    error(at, "an error set cannot name a type parameter ('" +
                  *ft->getParamMembers().front() + "') yet");
    return nullptr;
  }
  const size_t deferred = DeferredOptionalChecks.size();
  const std::string setText = "'" + typeName(ft) + "'";
  // The members first: the success's qualifier is what the slot keeps.
  TypeContext what("the error set of " + setText);
  what.setBlockTrait(); // no type parameter can stand there
  what.setFunction(context.function());
  std::vector<ast::Type *> members;
  if (!resolveErrorMembers(ft->getErrorTypes(), setText, /*named=*/false, at,
                           what, members))
    return nullptr;
  ast::Type *success = ft->getSuccessType();
  if (auto *bt = ast::dyn_cast<ast::BuiltinType>(success);
      bt && bt->getTypeKind() == ast::BuiltinType::Void) {
    typeSlot() = {};
    success = Ctx.getVoidTy();
  } else {
    // Held as a variant's field is (docs/language/07-enums.md): a fixed-size
    // array is not one yet.
    FixedArrayAllowed = true;
    success = resolveType(success, loc, context);
    if (!success)
      return nullptr;
    if (success == Ctx.getVoidTy()) {
      error(at, context.str() + " cannot have type 'void ! ...': write '" +
                    typeName(Ctx.getFallibleType(Ctx.getVoidTy(), members)) +
                    "'");
      return nullptr;
    }
    if (ast::isa<ast::FixedArrayType>(success)) {
      error(at, "a result's value cannot be a fixed-size array yet ('" +
                    typeName(ft) + "')");
      return nullptr;
    }
    // A cell in it would be shared by every copy of the result, as in a
    // struct's field (cells are kept in classes for now).
    if (ast::isa<ast::AtomicType>(success)) {
      error(at, "a result's value cannot be an 'atomic' cell yet ('" +
                    typeName(Ctx.getFallibleType(success, members)) +
                    "'): hold the cell in a class");
      return nullptr;
    }
  }
  if (!checkUnrelatedMembers(members, setText, success, at))
    return nullptr;
  ast::Type *canonical = Ctx.getFallibleType(success, std::move(members));
  if (DeferredOptionalChecks.size() == deferred)
    ResolvedTypes.insert(canonical);
  return canonical;
}

// -- Raisable

bool Sema::isRaisable(ast::Type *ty) {
  if (!ty)
    return false;
  if (ast::isa<ast::ErrorSetType>(ty))
    return true;
  if (!ast::isa<ast::ClassType>(ty) && !ast::isa<ast::StructType>(ty))
    return false;
  if (hasBuiltinTraitImpl(ty, names::kTraitRaisable))
    return true;
  auto t = Traits.find(names::kTraitRaisable);
  return t != Traits.end() && traitImplOwner(ty, TraitRef{&t->second, {}});
}

bool Sema::checkMemberRaisable(const PendingRaisable &p) {
  if (isRaisable(p.Member))
    return true;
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
  for (const PendingRaisable &p : pending)
    if (!checkMemberRaisable(p))
      ok = false;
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
  if (!method)
    return x;
  // A trait implementation's method: its set fits the requirement's. The
  // method meets it in the trait's own block, or in another block of the
  // type (`impl F { ... }` beside `impl Source for F;`).
  const ast::FuncDecl *decl = nullptr;
  const ast::ImplDecl *block = blockOfFunction(fn, decl);
  std::vector<const ast::ImplDecl *> traitBlocks;
  if (block && block->getTrait()) {
    traitBlocks.push_back(block);
  } else if (block) {
    auto add = [&](const std::vector<ast::ImplDecl *> &blocks) {
      for (const ast::ImplDecl *im : blocks)
        if (im->getTrait() && im->getTypeName() == block->getTypeName())
          traitBlocks.push_back(im);
    };
    if (auto it = ImplsByClass.find(block->getTypeName());
        it != ImplsByClass.end())
      add(it->second);
    for (const auto &[tmpl, blocks] : TemplateImpls)
      add(blocks);
  }
  for (const ast::ImplDecl *tb : traitBlocks) {
    const std::string trait = traitAnnotationName(tb->getTrait());
    auto t = Traits.find(trait);
    if (t != Traits.end())
      for (const ast::FuncDecl *req : t->second.Decl->getMethods())
        if (req->getName() == name) {
          // The requirement's result as the trait writes it.
          std::string arrow;
          if (req->getReturnType()) {
            arrow = "-> ";
            arrow += typeName(req->getReturnType());
          }
          x.K = ErrorExit::Kind::Fixed;
          x.Reason = "it implements '" + trait;
          x.Reason += "." + name + "' ('";
          x.Reason += arrow;
          x.Reason += "')";
          if (auto *rf =
                  req->getReturnType()
                      ? ast::dyn_cast<ast::FallibleType>(
                            const_cast<ast::Type *>(req->getReturnType()))
                      : nullptr) {
            // Members as the trait resolves them, by name.
            for (ast::Type *m : rf->getErrorTypes())
              if (ast::Type *r = Ctx.lookupType(typeName(m)))
                x.Ceiling.push_back(r);
          }
          return x;
        }
  }
  // An override, or a method another overrides: the same set exactly.
  if (ast::ClassType *ct = CurrentClassCtx->ClassType) {
    for (ast::ClassType *s = ct->getSuperClass(); s; s = s->getSuperClass())
      if (ast::MethodDecl *m = s->findMethod(name); m && m->isVirtual()) {
        x.K = ErrorExit::Kind::Fixed;
        x.Reason = "it overrides '" + displayName(s->getName()) + "." + name +
                   "' ('-> " + typeName(m->getReturnType()) + "')";
        return x;
      }
    if (Unit)
      for (const ast::ClassDecl *cd : Unit->getClassDecls()) {
        ast::ClassType *sub = Ctx.lookupClassType(cd->getName());
        if (!sub || sub == ct || !sub->isSubtypeOf(ct))
          continue;
        for (const ast::FuncDecl *m : cd->getMethods())
          if (m->getName() == name) {
            x.K = ErrorExit::Kind::Fixed;
            x.Reason = "it is overridden by '" + cd->getName() + "." + name +
                       "' ('-> " + typeName(ret) + "')";
            return x;
          }
      }
  }
  return x;
}

bool Sema::checkErrorsLeave(const std::vector<ast::Type *> &errs,
                            const std::string &source,
                            ast::SourceLocation loc) {
  ErrorExit x = errorExit();
  std::vector<ast::Type *> unfit = unfitMembers(errs, x.Declared);
  if (unfit.empty())
    return true;
  const bool several = unfit.size() > 1;
  std::string msg = quotedList(unfit) + " from " + source +
                    (several ? " are" : " is") + " not handled, and ";
  const char *them = several ? "them" : "it";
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
  case ErrorExit::Kind::Fixed:
    // A trait's requirement that holds the errors lets the implementation
    // declare them.
    if (x.Ceiling.empty() || !unfitMembers(unfit, x.Ceiling).empty()) {
      msg += x.Who + " cannot return " + them + ": " + x.Reason + ": handle " +
             them + " with 'match'";
      break;
    }
    [[fallthrough]];
  case ErrorExit::Kind::Function: {
    // Its result is the expression's type, known at its `return`.
    if (x.Inferred) {
      InferredExitErrors.push_back({exitOwner(), loc, msg + x.Who, unfit});
      return false;
    }
    const std::string advice =
        "-> " + typeName(Ctx.getFallibleType(x.Success,
                                             withMembers(x.Declared, unfit)));
    msg += x.Who + " does not return " + them + " (" +
           (x.Arrow.empty() ? std::string("it returns nothing")
                            : "'" + x.Arrow + "'") +
           "): handle " + them + " with 'match', or declare " + them + " ('" +
           advice + "')";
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
  std::string advice;
  if (result && result != Ctx.getVoidTy()) {
    auto *ft = ast::dyn_cast<ast::FallibleType>(result);
    std::vector<ast::Type *> declared;
    if (ft)
      declared = ft->getErrorTypes();
    for (const InferredExitError &p : InferredExitErrors)
      if (mine(p))
        declared = withMembers(std::move(declared), p.Unfit);
    advice = "-> " + typeName(Ctx.getFallibleType(
                         ft ? ft->getSuccessType() : result, declared));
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
      msg += ", or declare ";
      msg += them;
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
      return "the awaited task";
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

const ast::FuncDecl *Sema::boundRequirement(const ast::MethodCallExpr *call,
                                            std::string *trait) const {
  ast::Type *recv = call->getReceiver()->getResolvedType();
  if (!recv || InstantiatingTemplates.empty() || !CurrentInstanceArgs)
    return nullptr;
  // Only on positive evidence: a receiver the template writes as the
  // bounded parameter.  Another (`s` with `s: S`, `p.0` with `p: (S, T)`,
  // `self`) calls its own method in the template, whatever its type is in
  // this instance.
  const std::string *head = typeIsParam(call->getReceiver());
  if (!head)
    return nullptr;
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(recv))
    recv = qt->getInnerType();
  const ast::Decl *tmpl = InstantiatingTemplates.back().Template;
  const std::vector<const std::string *> *params = nullptr;
  const ast::TypeParamBounds *bounds = nullptr;
  if (const auto *fd = ast::dyn_cast<ast::FuncDecl>(tmpl)) {
    params = &fd->getTypeParams();
    bounds = &fd->getTypeParamBounds();
  } else if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl)) {
    params = &cd->getTypeParams();
    bounds = &cd->getTypeParamBounds();
  } else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl)) {
    params = &sd->getTypeParams();
    bounds = &sd->getTypeParamBounds();
  }
  if (!params || !bounds)
    return nullptr;
  const std::vector<ast::Type *> &args = *CurrentInstanceArgs;
  for (size_t i = 0;
       i < params->size() && i < args.size() && i < bounds->size(); ++i) {
    ast::Type *arg = args[i];
    if (auto *qt = ast::dyn_cast<ast::QualifiedType>(arg))
      arg = qt->getInnerType();
    if (arg != recv || *(*params)[i] != *head)
      continue;
    for (const ast::Type *bound : (*bounds)[i]) {
      auto t = Traits.find(traitAnnotationName(bound));
      if (t == Traits.end() || t->second.IsBuiltin ||
          !t->second.Decl->getTypeParams().empty())
        continue;
      for (const ast::FuncDecl *req : t->second.Decl->getMethods()) {
        if (req->getName() != call->getMethodName())
          continue;
        if (trait)
          *trait = t->first;
        return req;
      }
    }
  }
  return nullptr;
}

ast::Type *Sema::throughBound(ast::Expr *e, ast::Type *ty) {
  auto *call = ast::cast<ast::MethodCallExpr>(e);
  std::string trait;
  const ast::FuncDecl *req = boundRequirement(call, &trait);
  if (!req)
    return ty;
  ast::Type *recv = call->getReceiver()->getResolvedType();
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(recv))
    recv = qt->getInnerType();
  RequiredSig sig;
  Subst subst{{std::string(names::kSelfType), recv}};
  if (!resolveRequirement(req, subst, trait, sig) || !sig.Ret)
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
  if (ty && isCopyable(ty))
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
  // into the `try` as into a variable (an owning slot).  (A call unwrapped
  // already gives its success, which may be a result itself: it stays.)
  const bool operandCovered =
      std::find(frame.Covered.begin(), frame.Covered.end(), operand) !=
      frame.Covered.end();
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty); ft && !operandCovered) {
    if (!S.checkQualifiedFlow(ast::Qualifier{}, operand, "the value of 'try'",
                              operand->getLocation()))
      return nullptr;
    // A borrow's value stays with its owner, as a `return` or a `raise` of
    // it does: only a Copyable result is copied out.
    if (sharesStorage(ty))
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
      msg += S.errorSource(operand) + " returns a task ('" + typeName(tt) +
             "'); write 'try await' before the call";
    } else if (tt) {
      msg += "'" + placeText(operand) + "' is a task ('" + typeName(tt) +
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
  const ErrorExit x = errorExit();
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
    std::string msg = "'raise' leaves " + x.Who + " with " +
                      article(typeName(ty)) + ", which it ";
    if (x.K == ErrorExit::Kind::Fixed &&
        (x.Ceiling.empty() || !memberInto(ty, x.Ceiling))) {
      msg += "cannot return: " + x.Reason;
    } else {
      const std::vector<ast::Type *> declared = withMembers(x.Declared, {ty});
      msg += "does not return (" +
             (x.Arrow.empty() ? std::string("it returns nothing")
                              : "'" + x.Arrow + "'") +
             "): declare it ('-> " +
             typeName(Ctx.getFallibleType(x.Success, declared)) + "')";
    }
    error(node->getLocation(), msg);
    ok = false;
  }
  // Every task handle is spent before the function leaves.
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
            "') is not used: pass its error up with 'try', handle it with "
            "'match', or store it");
  return false;
}

void Sema::noteWrittenResult(const ast::FuncDecl *fn) {
  if (fn->getReturnType() && !writtenFallible(Ctx, fn->getReturnType()))
    PlainWrittenResults.insert(fn);
  if (const WrittenSuccess w = writtenSuccessOf(fn->getReturnType());
      w != WrittenSuccess::Unknown)
    ResultWrittenSuccess[fn] = w;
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
                  (isCallish(e) || isCopyable(ft));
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

bool Sema::reportSetCall(const ast::CallExpr *node) {
  const std::string &callee = node->getCalleeName();
  if (!isErrorSetName(callee))
    return false;
  const ErrorSetInfo *info = resolveErrorSet(callee);
  std::string msg = "'" + callee + "' is an error set";
  if (info && info->St == ErrorSetInfo::State::Done)
    msg += "; make one of its errors: '" + typeName(info->Members.front()) +
           "(...)'";
  error(node->getLocation(), msg);
  return true;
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
  if (!owner || varKind(binding) != VarKind::ViewBinding)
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

// -- Result mode

Sema::WrittenSuccess Sema::writtenSuccessOf(const ast::Type *annotation) const {
  if (const auto *qt =
          annotation ? ast::dyn_cast<ast::QualifiedType>(annotation) : nullptr)
    annotation = qt->getInnerType();
  // A function value's: its result's, which a call of it has.
  if (const auto *fn =
          annotation ? ast::dyn_cast<ast::FunctionType>(annotation) : nullptr)
    annotation = fn->getReturnType();
  if (const auto *qt =
          annotation ? ast::dyn_cast<ast::QualifiedType>(annotation) : nullptr)
    annotation = qt->getInnerType();
  if (!writtenFallible(Ctx, annotation))
    return WrittenSuccess::Unknown;
  return ast::cast<ast::FallibleType>(annotation)->successWithParam()
             ? WrittenSuccess::Param
             : WrittenSuccess::Concrete;
}

const ast::WrittenDecl *Sema::writtenDecl(const void *decl) const {
  auto it = decl ? WrittenDecls.find(decl) : WrittenDecls.end();
  return it == WrittenDecls.end() ? nullptr : &it->second;
}

void Sema::noteFieldWritten(const std::string &owner, const ast::VarDecl *field,
                            bool instance) {
  const std::string key = owner + "." + field->getName();
  if (const ast::WrittenDecl *w = writtenDecl(field))
    FieldWritten[key] = *w;
  else if (!instance)
    FieldWritten[key] = ast::WrittenDecl{}; // no template, no parameter
  else
    FieldWritten.erase(key);
}

const ast::WrittenDecl *Sema::writtenArm(const ast::MatchArm *arm) const {
  if (const ast::WrittenDecl *w = writtenDecl(arm))
    return w;
  // With no record, an arm written with a type parameter names one; which,
  // if it is one, is not known.
  static const ast::WrittenDecl none{};
  return arm->writtenWithParam() ? nullptr : &none;
}

void Sema::noteDestructured(const std::string &name, const ast::Expr *value,
                            size_t index) {
  if (!inInstanceCode())
    return;
  const std::string key = varKey(name);
  VarHeadParam.erase(key);
  VarHeadWritten.erase(key);
  VarAsWritten.erase(key);
  bool whole = false;
  const ast::WrittenDecl *w = writtenPart(value, &whole);
  if (!w || !whole || w->Array || index >= w->Parts.size())
    return;
  const ast::WrittenDecl &part = w->Parts[index];
  if (part.Head)
    VarHeadParam[key] = part.Head;
  else
    VarHeadWritten.insert(key);
  if (!part.NamesParam)
    VarAsWritten.insert(key);
}

bool Sema::annotationNamesParam(const std::string &key) const {
  if (auto it = VarWritten.find(key); it != VarWritten.end())
    return it->second.NamesParam;
  auto it = VarAnnotation.find(key);
  return it == VarAnnotation.end() || spellsInstanceArg(it->second);
}

bool Sema::annotationIsParam(const std::string &key) const {
  if (auto it = VarWritten.find(key); it != VarWritten.end())
    return it->second.Head != nullptr;
  auto it = VarAnnotation.find(key);
  return it == VarAnnotation.end() || isInstanceArg(it->second);
}

void Sema::noteWrittenSuccess(const std::string &name,
                              const ast::Type *annotation,
                              const ast::Expr *init,
                              const ast::WrittenDecl *written) {
  if (!inInstanceCode())
    return;
  const WrittenSuccess side = annotation ? writtenSuccessOf(annotation)
                              : init     ? writtenSuccessSide(init)
                                         : WrittenSuccess::Unknown;
  const std::string key = varKey(name);
  if (side == WrittenSuccess::Unknown)
    VarWrittenSuccess.erase(key);
  else
    VarWrittenSuccess[key] = side;
  // A written type is read when a match asks (spellsInstanceArg); an
  // inferred one is its initializer's, read now, in the scope it is in.
  VarAsWritten.erase(key);
  VarHeadWritten.erase(key);
  VarElementSides.erase(key);
  VarWritten.erase(key);
  VarSuccessTied.erase(key);
  VarHeadParam.erase(key);
  VarElementWritten.erase(key);
  if (annotation) {
    VarAnnotation[key] = annotation;
    if (written)
      VarWritten[key] = *written;
    return;
  }
  // A tuple literal's elements, read now, in the scope they are in.
  const ast::Expr *lit = init;
  if (const auto *u = lit ? ast::dyn_cast<ast::UnaryExpr>(lit) : nullptr;
      u && u->getOpcode() == ast::UnaryOpcode::Move)
    lit = u->getOperand();
  if (const auto *t =
          lit ? ast::dyn_cast<ast::TupleLiteralExpr>(lit) : nullptr) {
    std::vector<WrittenSuccess> &sides = VarElementSides[key];
    ast::WrittenDecl &written = VarElementWritten[key];
    for (const ast::Expr *element : t->getElements()) {
      sides.push_back(writtenSuccessSide(element));
      ast::WrittenDecl part;
      part.NamesParam = !asWritten(element);
      part.Head = typeIsParam(element);
      written.NamesParam = written.NamesParam || part.NamesParam;
      written.Parts.push_back(part);
    }
  }
  VarAnnotation.erase(key);
  if (const std::string *tied = init ? successTiedTo(init) : nullptr)
    VarSuccessTied[key] = tied;
  if (const std::string *head = init ? typeIsParam(init) : nullptr)
    VarHeadParam[key] = head;
  if (init && asWritten(init))
    VarAsWritten.insert(key);
  if (init && headWritten(init))
    VarHeadWritten.insert(key);
}

void Sema::noteParamWrittenSuccess(const ast::Param &p) {
  if (const WrittenSuccess w = writtenSuccessOf(p.ParamType);
      w != WrittenSuccess::Unknown)
    ParamWrittenSuccess[&p] = w;
}

void Sema::declareParamWrittenSuccess(const ast::Param &p) {
  if (!inInstanceCode())
    return;
  const std::string key = varKey(CurrentScope, p.getName());
  if (auto it = ParamWrittenSuccess.find(&p); it != ParamWrittenSuccess.end())
    VarWrittenSuccess[key] = it->second;
  VarAsWritten.erase(key);
  VarHeadWritten.erase(key);
  if (p.ParamType)
    VarAnnotation[key] = p.ParamType;
  else
    VarAnnotation.erase(key);
  if (const ast::WrittenDecl *w = p.ParamType ? writtenDecl(&p) : nullptr)
    VarWritten[key] = *w;
  else
    VarWritten.erase(key);
  VarSuccessTied.erase(key);
  VarHeadParam.erase(key);
  VarElementWritten.erase(key);
}

bool Sema::partOfWritten(const ast::Expr *e) const {
  auto stripped = [](const ast::Expr *x) {
    ast::Type *t = x->getResolvedType();
    if (auto *qt = t ? ast::dyn_cast<ast::QualifiedType>(t) : nullptr)
      t = qt->getInnerType();
    return t;
  };
  // A loop, not a recursion: a chain of any length costs no stack.
  for (;;) {
    ast::Type *ty = e ? e->getResolvedType() : nullptr;
    if (!ty || isInstanceArg(ty))
      return false;
    if (const auto *id = ast::dyn_cast<ast::Identifier>(e))
      return VarAnnotation.count(varKey(id->getName())) != 0;
    if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
        u && u->getOpcode() == ast::UnaryOpcode::Move) {
      e = u->getOperand();
      continue;
    }
    // A struct's field is its declaration's, not a part of the annotation.
    if (const auto *t = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
      ast::Type *of = stripped(t->getTuple());
      if (!of || !ast::isa<ast::TupleType>(of) || ast::isa<ast::StructType>(of))
        return false;
      e = t->getTuple();
      continue;
    }
    if (const auto *x = ast::dyn_cast<ast::SubscriptExpr>(e)) {
      ast::Type *of = stripped(x->getArray());
      if (!of ||
          !(ast::isa<ast::ArrayType>(of) || ast::isa<ast::FixedArrayType>(of) ||
            ast::isa<ast::SliceType>(of)))
        return false;
      e = x->getArray();
      continue;
    }
    return false;
  }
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
      Spellings.Whole.push_back(arg ? ast::typeName(arg) : std::string());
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
  return asWritten(e);
}

bool Sema::spellsInstanceArg(const ast::Type *ty) const {
  if (!CurrentInstanceArgs)
    return false;
  if (!ty)
    return true;
  const InstanceSpellings &spelt = instanceSpellings();
  if (auto it = spelt.Spells.find(ty); it != spelt.Spells.end())
    return it->second;
  // ast::typeName spells a type the same way wherever it is a part
  // (`Box<int>`, `(int, Str)`, `int?`).
  auto isNameChar = [](char ch) {
    return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_';
  };
  const std::string spelling = ast::typeName(const_cast<ast::Type *>(ty));
  bool spells = false;
  for (const std::string &part : spelt.Whole) {
    if (part.empty()) {
      spells = true; // not known: as if it did
      break;
    }
    for (size_t at = spelling.find(part); at != std::string::npos && !spells;
         at = spelling.find(part, at + 1)) {
      const size_t end = at + part.size();
      spells = (at == 0 || !isNameChar(spelling[at - 1])) &&
               (end == spelling.size() || !isNameChar(spelling[end]));
    }
    if (spells)
      break;
  }
  Spellings.Spells[ty] = spells;
  return spells;
}

bool Sema::asWritten(const ast::Expr *root) const {
  // A worklist, not a recursion: a chain or a nesting of any length costs
  // no stack.  Each expression on it must be as written: a chain is
  // followed in place (`continue`, and `break` once a link is as written),
  // and the operands, arguments or elements whose types decide an
  // expression's are put on it.  An element that is a part of a
  // written type makes the elements around it parts too, so a run of
  // elements is asked about once, at its outside.
  std::vector<std::pair<const ast::Expr *, bool>> work{{root, false}};
  auto pushAll = [&](const std::vector<ast::Expr *> &es) {
    for (const ast::Expr *x : es)
      work.emplace_back(x, false);
  };
  while (!work.empty()) {
    auto [e, inElements] = work.back();
    work.pop_back();
    for (;;) {
      if (!e)
        return false;
      if (const auto *id = ast::dyn_cast<ast::Identifier>(e)) {
        bool fixed = false;
        if (id->getName() == names::kSelf) {
          fixed = !spellsInstanceArg(id->getResolvedType());
        } else if (id->isFunctionRef()) {
          // A function named as a value: one that is no template's
          // instance.
          fixed = id->getFunctionRef().find('<') == std::string::npos &&
                  lookupFunction(id->getFunctionRef()) != nullptr;
        } else {
          const std::string key = varKey(id->getName());
          fixed = VarAnnotation.count(key) ? !annotationNamesParam(key)
                                           : VarAsWritten.count(key) != 0;
        }
        if (!fixed)
          return false;
        break;
      }
      // A literal's type is its own (`none` takes its context's).
      if (ast::isa<ast::IntegerLiteral>(e) || ast::isa<ast::FloatLiteral>(e) ||
          ast::isa<ast::BoolLiteral>(e) || ast::isa<ast::CharLiteral>(e) ||
          ast::isa<ast::StringLiteral>(e))
        break;
      if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e)) {
        if (u->getOpcode() == ast::UnaryOpcode::Await)
          return false;
        e = u->getOperand();
        continue;
      }
      // An operator's result: its operands' types decide it.
      if (const auto *b = ast::dyn_cast<ast::BinaryExpr>(e)) {
        work.emplace_back(b->getRHS(), false);
        e = b->getLHS();
        inElements = false;
        continue;
      }
      // A conditional's branches, a `try`'s operand.
      if (const auto *t = ast::dyn_cast<ast::TernaryExpr>(e)) {
        work.emplace_back(t->getFalseExpr(), false);
        e = t->getTrueExpr();
        inElements = false;
        continue;
      }
      if (const auto *t = ast::dyn_cast<ast::TryExpr>(e)) {
        e = t->getOperand();
        inElements = false;
        continue;
      }
      // A field or a method of a value whose type is fixed: fixed, unless the
      // method has type parameters of its own (`m<int>`, inferred).  A field
      // its class writes without a type parameter, of a variable whose
      // class the template names (`self.h`, `b.s` with `b: Box<T>`): fixed.
      if (const auto *m = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
        if (ast::isa<ast::Identifier>(m->getReceiver()) &&
            headWritten(m->getReceiver())) {
          ast::Type *recv = m->getReceiver()->getResolvedType();
          if (const auto *qt =
                  recv ? ast::dyn_cast<ast::QualifiedType>(recv) : nullptr)
            recv = qt->getInnerType();
          std::string owner;
          if (const auto *ct =
                  recv ? ast::dyn_cast<ast::ClassType>(recv) : nullptr)
            owner = ct->getName();
          else if (const auto *st =
                       recv ? ast::dyn_cast<ast::StructType>(recv) : nullptr)
            owner = st->getName();
          if (auto it = FieldWritten.find(owner + "." + m->getFieldName());
              it != FieldWritten.end() && !it->second.NamesParam)
            break;
        }
        inElements = false;
        e = m->getReceiver();
        continue;
      }
      if (const auto *m = ast::dyn_cast<ast::MethodCallExpr>(e)) {
        if (m->getMethodName().find('<') != std::string::npos)
          return false;
        inElements = false;
        e = m->getReceiver();
        continue;
      }
      // An element: of a value whose type is fixed, or a part of a written
      // type that names no type parameter.
      if (ast::isa<ast::TupleIndexExpr>(e) || ast::isa<ast::SubscriptExpr>(e)) {
        // As the template writes it, where it is known: `p.0` with
        // `p: (S, T)` is an `S` in every instance, `p.1` is not.
        if (const ast::WrittenDecl *w = inElements ? nullptr : writtenPart(e)) {
          if (w->NamesParam)
            return false;
          break;
        }
        if (!inElements && partOfWritten(e) &&
            !spellsInstanceArg(e->getResolvedType()))
          break;
        inElements = true;
        e = ast::isa<ast::TupleIndexExpr>(e)
                ? ast::cast<ast::TupleIndexExpr>(e)->getTuple()
                : ast::cast<ast::SubscriptExpr>(e)->getArray();
        continue;
      }
      // A literal of elements that are each fixed.
      if (const auto *t = ast::dyn_cast<ast::TupleLiteralExpr>(e)) {
        pushAll(t->getElements());
        break;
      }
      if (const auto *a = ast::dyn_cast<ast::ArrayLiteralExpr>(e)) {
        if (a->isEmpty())
          return false;
        pushAll(a->getElements());
        break;
      }
      // A lambda whose parameters and result are (found when it was
      // checked).
      if (const auto *l = ast::dyn_cast<ast::LambdaExpr>(e)) {
        if (!LambdasAsWritten.count(l))
          return false;
        break;
      }
      // A call of a function value whose type is fixed.
      if (const auto *v = ast::dyn_cast<ast::CallValueExpr>(e)) {
        inElements = false;
        e = v->getCallee();
        continue;
      }
      if (const auto *c = ast::dyn_cast<ast::CallExpr>(e)) {
        // A function value's call: of a variable whose type is fixed.
        if (c->calleeIsValue()) {
          const std::string key = varKey(c->getCalleeName());
          if (!(VarAnnotation.count(key) ? !annotationNamesParam(key)
                                         : VarAsWritten.count(key) != 0))
            return false;
          break;
        }
        // Type arguments written without a type parameter
        // (`Buffer<Status>()`): as the template writes them, where that is
        // known (`mk<S>(...)` is not `mk<T>(...)` at `T = S`).
        if (c->hasTypeArgs() || c->hasOwnerTypeArgs()) {
          if (const ast::WrittenDecl *w = writtenDecl(c)) {
            if (w->NamesParam)
              return false;
            break;
          }
          auto plain = [&](const std::vector<ast::Type *> &args) {
            return std::none_of(args.begin(), args.end(), [&](ast::Type *t) {
              return spellsInstanceArg(t);
            });
          };
          if (!plain(c->getTypeArgs()) || !plain(c->getOwnerTypeArgs()))
            return false;
          break;
        }
        if (lookupFunction(c->getCalleeName()) == nullptr)
          return false;
        // A template's instance, its type arguments inferred (it is named
        // with them, `first<int>`): from its arguments, which must be
        // fixed.  A function that is none: fixed.
        if (c->getCalleeName().find('<') != std::string::npos)
          pushAll(c->getArguments());
        break;
      }
      return false;
    }
  }
  return true;
}

Sema::WrittenSuccess Sema::writtenSuccessSide(const ast::Expr *e) const {
  // A part of another value: a callee's or a field's success is written
  // with the parameters of its own template, the template's being checked
  // only on `self`.
  auto ours = [](WrittenSuccess w, bool self) {
    return w == WrittenSuccess::Param && !self ? WrittenSuccess::Unknown : w;
  };
  auto isSelf = [](const ast::Expr *x) {
    const auto *id = ast::dyn_cast<ast::Identifier>(x);
    return id && id->getName() == names::kSelf;
  };
  // A variable noted (noteWrittenSuccess), or, below, one whose type is the
  // same in every instance (a function named as a value).
  if (const auto *id = ast::dyn_cast<ast::Identifier>(e)) {
    if (auto it = VarWrittenSuccess.find(varKey(id->getName()));
        it != VarWrittenSuccess.end())
      return it->second;
  }
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
      u && u->getOpcode() == ast::UnaryOpcode::Move)
    return writtenSuccessSide(u->getOperand());
  // A value whose type is the same in every instance: the template wrote
  // the success as it is.
  if (asWritten(e))
    return WrittenSuccess::Concrete;
  // A lambda's written result.
  if (const auto *l = ast::dyn_cast<ast::LambdaExpr>(e)) {
    auto it = LambdaWrittenSuccess.find(l);
    return it == LambdaWrittenSuccess.end() ? WrittenSuccess::Unknown
                                            : it->second;
  }
  // An element of a tuple literal, or of a local it initialized: the
  // element's (the local's type is its initializer's).
  if (const auto *t = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
    const ast::Expr *of = t->getTuple();
    if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(of);
        u && u->getOpcode() == ast::UnaryOpcode::Move)
      of = u->getOperand();
    if (const auto *lit = ast::dyn_cast<ast::TupleLiteralExpr>(of))
      return t->getIndex() < lit->getNumElements()
                 ? writtenSuccessSide(lit->getElements()[t->getIndex()])
                 : WrittenSuccess::Unknown;
    const auto *id = ast::dyn_cast<ast::Identifier>(of);
    auto it = id ? VarElementSides.find(varKey(id->getName()))
                 : VarElementSides.end();
    return it == VarElementSides.end() || t->getIndex() >= it->second.size()
               ? WrittenSuccess::Unknown
               : it->second[t->getIndex()];
  }
  if (const auto *m = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    ast::Type *recv = m->getReceiver()->getResolvedType();
    if (const auto *qt =
            recv ? ast::dyn_cast<ast::QualifiedType>(recv) : nullptr)
      recv = qt->getInnerType();
    std::string owner;
    if (const auto *ct = recv ? ast::dyn_cast<ast::ClassType>(recv) : nullptr)
      owner = ct->getName();
    else if (const auto *st =
                 recv ? ast::dyn_cast<ast::StructType>(recv) : nullptr)
      owner = st->getName();
    // Of a value a type argument reaches (`t.r` with `t: T`), the field is
    // the argument's, not the template's: only `self`'s counts.
    auto it = FieldWrittenSuccess.find(owner + "." + m->getFieldName());
    return it == FieldWrittenSuccess.end() || !headWritten(m->getReceiver())
               ? WrittenSuccess::Unknown
               : ours(it->second, isSelf(m->getReceiver()));
  }
  if (const auto *c = ast::dyn_cast<ast::CallExpr>(e)) {
    // A function value's: what its variable notes for its result.
    if (c->calleeIsValue()) {
      auto it = VarWrittenSuccess.find(varKey(c->getCalleeName()));
      return it == VarWrittenSuccess.end() ? WrittenSuccess::Unknown
                                           : it->second;
    }
    auto it = FunctionWrittenSuccess.find(c->getCalleeName());
    return it == FunctionWrittenSuccess.end() ? WrittenSuccess::Unknown
                                              : ours(it->second, false);
  }
  if (const auto *m = ast::dyn_cast<ast::MethodCallExpr>(e)) {
    ast::Type *recv = m->getReceiver()->getResolvedType();
    // A call through a bound has the trait's result (throughBound): its
    // success is written with a type parameter where it names `Self`, the
    // receiver's.  Only on a receiver the template writes as the bounded
    // parameter: another (`p.0` with `p: (S, T)`) calls its own method in
    // the template, though its type is the argument in this instance.
    if (const ast::FuncDecl *req = boundRequirement(m, nullptr)) {
      if (const auto *qt =
              recv ? ast::dyn_cast<ast::QualifiedType>(recv) : nullptr)
        recv = qt->getInnerType();
      ast::ASTCloner cloner(Ctx, Subst{{std::string(names::kSelfType), recv}});
      return req->getReturnType()
                 ? writtenSuccessOf(cloner.cloneType(req->getReturnType()))
                 : WrittenSuccess::Unknown;
    }
    const ast::MethodDecl *md =
        recv ? methodOf(ast::stripOptional(recv), m->getMethodName()) : nullptr;
    auto it = md ? MethodWrittenSuccess.find(md) : MethodWrittenSuccess.end();
    return it == MethodWrittenSuccess.end() || !headWritten(m->getReceiver())
               ? WrittenSuccess::Unknown
               : ours(it->second, isSelf(m->getReceiver()));
  }
  return WrittenSuccess::Unknown;
}

const std::string *Sema::paramBoundTo(const ast::Type *ty) const {
  if (InstantiatingTemplates.empty() || !CurrentInstanceArgs)
    return nullptr;
  const ast::Decl *tmpl = InstantiatingTemplates.back().Template;
  const std::vector<const std::string *> *params = nullptr;
  if (const auto *fd = ast::dyn_cast<ast::FuncDecl>(tmpl))
    params = &fd->getTypeParams();
  else if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl))
    params = &cd->getTypeParams();
  else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl))
    params = &sd->getTypeParams();
  if (!params)
    return nullptr;
  const std::vector<ast::Type *> &args = *CurrentInstanceArgs;
  const std::string *found = nullptr;
  for (size_t i = 0; i < params->size() && i < args.size(); ++i) {
    const ast::Type *arg = args[i];
    if (const auto *qt = arg ? ast::dyn_cast<ast::QualifiedType>(arg) : nullptr)
      arg = qt->getInnerType();
    if (arg != ty)
      continue;
    if (found)
      return nullptr;
    found = (*params)[i];
  }
  return found;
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

const ast::WrittenDecl *Sema::writtenPart(const ast::Expr *e,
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
  if (!id)
    return nullptr;
  const ast::WrittenDecl *w = nullptr;
  if (id->getName() != names::kSelf) {
    const std::string key = varKey(id->getName());
    if (VarAnnotation.count(key)) {
      if (auto it = VarWritten.find(key); it != VarWritten.end())
        w = &it->second;
    } else if (auto it = VarElementWritten.find(key);
               it != VarElementWritten.end()) {
      w = &it->second;
    }
  }
  for (auto at = links.rbegin(); at != links.rend(); ++at) {
    if (const auto *m = ast::dyn_cast<ast::MemberAccessExpr>(*at)) {
      // A field of a value whose class the template writes (`self`, `b`
      // with `b: Box<T>`), not a type argument's (`t.r` with `t: T`).
      if (!(at == links.rbegin() ? headWritten(id) : w && !w->Head))
        return nullptr;
      auto f = FieldWritten.find(ownerOf(m->getReceiver()) + "." +
                                 m->getFieldName());
      if (f == FieldWritten.end())
        return nullptr;
      w = &f->second;
      continue;
    }
    if (!w)
      return nullptr;
    const auto *t = ast::dyn_cast<ast::TupleIndexExpr>(*at);
    const bool down = t ? !w->Array && t->getIndex() < w->Parts.size()
                        : w->Array && w->Parts.size() == 1;
    if (!down) {
      // The rest is a part of what this writes, unless a field is.
      if (std::any_of(at + 1, links.rend(), [](const ast::Expr *link) {
            return ast::isa<ast::MemberAccessExpr>(link);
          }))
        return nullptr;
      if (whole)
        *whole = false;
      return w;
    }
    w = &w->Parts[t ? t->getIndex() : 0];
  }
  if (whole)
    *whole = w != nullptr;
  return w;
}

const std::string *Sema::typeIsParam(const ast::Expr *e) const {
  e = unmoved(e);
  if (const auto *id = ast::dyn_cast<ast::Identifier>(e);
      id && !VarAnnotation.count(varKey(id->getName()))) {
    auto it = VarHeadParam.find(varKey(id->getName()));
    return it == VarHeadParam.end() ? nullptr : it->second;
  }
  // A conditional whose branches are both one.
  if (const auto *t = ast::dyn_cast<ast::TernaryExpr>(e)) {
    const std::string *yes = typeIsParam(t->getTrueExpr());
    const std::string *no = yes ? typeIsParam(t->getFalseExpr()) : nullptr;
    return no && *no == *yes ? yes : nullptr;
  }
  // A call of a template of this module whose result is its type parameter
  // `U` (`fn id<U>(u: U) -> U`), inferred: an argument of a parameter
  // written `U` makes it, if that argument is one of ours.
  if (const auto *c = ast::dyn_cast<ast::CallExpr>(e)) {
    const std::string &name = c->getCalleeName();
    const size_t open = name.find('<');
    if (c->calleeIsValue() || c->hasTypeArgs() || c->hasOwnerTypeArgs() ||
        open == std::string::npos)
      return nullptr;
    auto t = FuncTemplates.find(name.substr(0, open));
    if (t == FuncTemplates.end())
      return nullptr;
    auto plainParam = [](const ast::Type *ty) -> const std::string * {
      if (const auto *qt = ty ? ast::dyn_cast<ast::QualifiedType>(ty) : nullptr)
        ty = qt->getInnerType();
      const auto *ct = ty ? ast::dyn_cast<ast::ClassType>(ty) : nullptr;
      return ct ? &ct->getName() : nullptr;
    };
    const ast::FuncDecl *fd = t->second;
    const std::string *result = plainParam(fd->getReturnType());
    const std::vector<const std::string *> &tps = fd->getTypeParams();
    if (!result ||
        std::none_of(tps.begin(), tps.end(),
                     [&](const std::string *p) { return *p == *result; }))
      return nullptr;
    const std::vector<ast::Param> &params = fd->getParams();
    const std::vector<ast::Expr *> &args = c->getArguments();
    for (size_t i = 0; i < params.size() && i < args.size(); ++i)
      if (const std::string *p = plainParam(params[i].ParamType);
          p && *p == *result)
        if (const std::string *ours = typeIsParam(args[i]))
          return ours;
    return nullptr;
  }
  bool whole = false;
  const ast::WrittenDecl *w = writtenPart(e, &whole);
  return w && whole ? w->Head : nullptr;
}

const std::string *Sema::successTiedTo(const ast::Expr *e) const {
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
      u && u->getOpcode() == ast::UnaryOpcode::Move)
    e = u->getOperand();
  if (InstantiatingTemplates.empty())
    return nullptr;
  // An inferred local or an `e: _` binding: its initializer's.
  if (const auto *id = ast::dyn_cast<ast::Identifier>(e)) {
    auto it = VarSuccessTied.find(varKey(id->getName()));
    return it == VarSuccessTied.end() ? nullptr : it->second;
  }
  // The type parameter a written type is, a qualifier aside.
  auto named = [](const ast::Type *t) -> const std::string * {
    if (const auto *qt = t ? ast::dyn_cast<ast::QualifiedType>(t) : nullptr)
      t = qt->getInnerType();
    const auto *ct = t ? ast::dyn_cast<ast::ClassType>(t) : nullptr;
    return ct ? &ct->getName() : nullptr;
  };
  auto successOf = [&](const ast::Type *t) -> const std::string * {
    if (const auto *qt = t ? ast::dyn_cast<ast::QualifiedType>(t) : nullptr)
      t = qt->getInnerType();
    const auto *ft = t ? ast::dyn_cast<ast::FallibleType>(t) : nullptr;
    return ft ? named(ft->getSuccessType()) : nullptr;
  };
  auto isOneOf = [](const std::string *name,
                    const std::vector<const std::string *> &params) {
    return name &&
           std::any_of(params.begin(), params.end(),
                       [&](const std::string *p) { return *p == *name; });
  };
  // A call of a template of this module whose result's success is one of
  // its type parameters (`fn mk<U>(u: U, k: int) -> U ! A`), or of a generic
  // method or `static fn` (`h.pass(...)`, `H::pass(...)`): written as one of
  // ours (`mk<T>(...)`), or inferred from an argument that is a value of one
  // of ours (`mk(move t, k)`), or a result whose value is
  // (`pass(mk(move t, k))` with `fn pass<V>(r: V ! A) -> V ! A`).
  const ast::FuncDecl *fd = nullptr;
  const ast::CallExpr *written = nullptr;
  auto member = [&](const std::string &owner,
                    const std::string &name) -> const ast::FuncDecl * {
    auto of = MethodTemplates.find(owner);
    if (of == MethodTemplates.end())
      return nullptr;
    auto it = of->second.find(name.substr(0, name.find('<')));
    return it == of->second.end() ? nullptr : it->second.Fn;
  };
  if (const auto *c = ast::dyn_cast<ast::CallExpr>(e)) {
    const std::string &name = c->getCalleeName();
    const std::string owner(names::ownerTypeName(name));
    const std::string own =
        owner.size() < name.size() ? name.substr(owner.size() + 2) : name;
    if (c->calleeIsValue() || c->hasOwnerTypeArgs() ||
        (!c->hasTypeArgs() && own.find('<') == std::string::npos))
      return nullptr;
    if (owner.size() < name.size()) {
      fd = member(owner, own);
    } else if (auto t = FuncTemplates.find(name.substr(0, name.find('<')));
               t != FuncTemplates.end()) {
      fd = t->second;
    }
    if (!fd)
      return nullptr;
    if (c->hasTypeArgs())
      written = c;
  } else if (const auto *mc = ast::dyn_cast<ast::MethodCallExpr>(e);
             mc && mc->getMethodName().find('<') != std::string::npos) {
    if (!mc->getTypeArgs().empty())
      return nullptr;
    fd = member(ownerOf(mc->getReceiver()), mc->getMethodName());
    if (!fd)
      return nullptr;
  }
  if (fd) {
    const std::string *success = successOf(fd->getReturnType());
    const std::vector<const std::string *> &tps = fd->getTypeParams();
    if (!isOneOf(success, tps))
      return nullptr;
    if (written) {
      const ast::WrittenDecl *w = writtenDecl(written);
      for (size_t j = 0; w && j < tps.size() && j < w->Parts.size(); ++j)
        if (*tps[j] == *success)
          return w->Parts[j].Head;
      return nullptr;
    }
    const std::vector<ast::Param> &params = fd->getParams();
    const std::vector<ast::Expr *> &args =
        ast::isa<ast::CallExpr>(e)
            ? ast::cast<ast::CallExpr>(e)->getArguments()
            : ast::cast<ast::MethodCallExpr>(e)->getArguments();
    for (size_t i = 0; i < params.size() && i < args.size(); ++i) {
      if (const std::string *p = named(params[i].ParamType);
          p && *p == *success)
        if (const std::string *ours = typeIsParam(args[i]))
          return ours;
      if (const std::string *p = successOf(params[i].ParamType);
          p && *p == *success)
        if (const std::string *ours = successTiedTo(args[i]))
          return ours;
    }
    return nullptr;
  }
  // A call through a bound whose trait's requirement's success is one of
  // the trait's type parameters, on a value of ours: what the bound gives
  // that parameter (`T is Mk<U>`, `t.make(k)`: `U`).
  const auto *m = ast::dyn_cast<ast::MethodCallExpr>(e);
  const std::string *recv = m ? typeIsParam(m->getReceiver()) : nullptr;
  if (!recv)
    return nullptr;
  const ast::Decl *tmpl = InstantiatingTemplates.back().Template;
  const std::vector<const std::string *> *params = nullptr;
  const ast::TypeParamBounds *bounds = nullptr;
  if (const auto *fd = ast::dyn_cast<ast::FuncDecl>(tmpl)) {
    params = &fd->getTypeParams();
    bounds = &fd->getTypeParamBounds();
  } else if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl)) {
    params = &cd->getTypeParams();
    bounds = &cd->getTypeParamBounds();
  } else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl)) {
    params = &sd->getTypeParams();
    bounds = &sd->getTypeParamBounds();
  }
  if (!params || !bounds)
    return nullptr;
  for (size_t i = 0; i < params->size() && i < bounds->size(); ++i) {
    if (*(*params)[i] != *recv)
      continue;
    for (const ast::Type *bound : (*bounds)[i]) {
      const auto *gt = ast::dyn_cast<ast::GenericType>(bound);
      auto t = Traits.find(traitAnnotationName(bound));
      if (!gt || t == Traits.end() || t->second.IsBuiltin)
        continue;
      const ast::TraitDecl *trait = t->second.Decl;
      for (const ast::FuncDecl *req : trait->getMethods()) {
        if (req->getName() != m->getMethodName())
          continue;
        const std::string *success = successOf(req->getReturnType());
        const std::vector<const std::string *> &tps = trait->getTypeParams();
        for (size_t j = 0; success && j < tps.size(); ++j)
          if (*tps[j] == *success && j < gt->getArgs().size())
            if (const std::string *ours = named(gt->getArgs()[j]);
                isOneOf(ours, *params))
              return ours;
      }
    }
  }
  return nullptr;
}

bool Sema::instanceArmSides(ast::MatchStmt *node, ast::Type *subjectTy,
                            std::vector<bool> &errorSide) {
  auto *ft = ast::cast<ast::FallibleType>(subjectTy);
  ast::Type *success = ft->getSuccessType();
  const std::vector<ast::MatchArm *> &arms = node->getArms();
  errorSide.assign(arms.size(), false);
  // Each type arm's type, resolved as the arms' loop resolves it, reporting
  // nothing: that loop reports what does not resolve.
  std::vector<ast::Type *> types(arms.size(), nullptr);
  {
    const bool muted = Diags.isMuted();
    const DiagEngine::Mark mark = muted ? DiagEngine::Mark{} : Diags.mute();
    const unsigned suppressed = SuppressedFollowOns;
    for (size_t i = 0; i < arms.size(); ++i) {
      ast::MatchArm *arm = arms[i];
      if (arm->isWildcard() || arm->isLiteral())
        continue;
      ast::Type *written = arm->getBindType() != arm->getArmType()
                               ? arm->getBindType()
                               : arm->getArmType();
      TypeContext what("match arm");
      what.setFunction(enclosingFunction());
      types[i] = resolveType(written, arm->getLocation(), what);
      static_cast<void>(takeQualifier());
    }
    SuppressedFollowOns = suppressed;
    if (!muted)
      Diags.unmute(mark);
  }
  const WrittenSuccess subject = writtenSuccessSide(node->getSubject());
  // An `inout` arm on what is no place: the arm itself is the error (its
  // arm's check reports it), on either side.
  const ast::Expr *subj = node->getSubject();
  const bool place = ast::isa<ast::Identifier>(subj) ||
                     ast::isa<ast::MemberAccessExpr>(subj) ||
                     ast::isa<ast::SubscriptExpr>(subj) || isInoutResult(subj);
  for (size_t i = 0; i < arms.size(); ++i) {
    const ast::MatchArm *arm = arms[i];
    if (types[i] != success || arm->hasErrorMark() || arm->writtenWithParam())
      continue;
    if (arm->getMode() == ast::ParamMode::Inout && !place)
      continue;
    // Written without a type parameter: the error where the template wrote
    // the subject's success with one (`r: T ! Status`, `e: Status`; or
    // `r: T ! A`, `s: S`, the exact test of the error's class), the value
    // where it wrote it without (it is the value in the template too).
    if (subject != WrittenSuccess::Unknown) {
      errorSide[i] = subject == WrittenSuccess::Param;
      continue;
    }
    // No written type says: the other arms may.  A marked arm of the type
    // is its error, so this is its value; an arm written with a type
    // parameter is its value, so this is its error.
    bool decided = false;
    for (size_t j = 0; j < arms.size() && !decided; ++j) {
      if (j == i || types[j] != success)
        continue;
      if (arms[j]->hasErrorMark()) {
        decided = true;
      } else if (arms[j]->writtenWithParam()) {
        errorSide[i] = true;
        decided = true;
      }
    }
    if (!decided) {
      // Either side may be the template's: the advice gives both, the
      // arm's mode kept.
      const std::vector<ast::Type *> &errors = ft->getErrorTypes();
      std::string msg = "'" + typeName(success) + "' ";
      if (std::find(errors.begin(), errors.end(), success) != errors.end()) {
        msg += "is both the value and an error of '";
        msg += typeName(subjectTy);
      } else {
        msg += "is the value of '";
        msg += typeName(subjectTy);
        msg += "' and a subclass of its error '";
        msg += typeName(memberInto(success, errors));
      }
      msg += "' in this instance, and the template's types do not say which "
             "this arm takes: write '";
      msg += markedArmText(arm, typeName(success));
      msg += "' if it takes the error";
      // The value is named with the type parameter bound to it, which takes
      // the value in every instance where the template's types make the
      // value one of its values (successTiedTo); with none, or two, or no
      // such type, no arm does.  An `inout` arm binds the value only where
      // the subject may be written.
      const std::string *param = paramBoundTo(success);
      if (const std::string *tied = successTiedTo(node->getSubject());
          !param || !tied || *tied != *param)
        param = nullptr;
      if (param && arm->getMode() == ast::ParamMode::Inout) {
        const bool saved = std::exchange(InoutArmBindsError, false);
        if (!inoutPlaceError(node->getSubject(), "bound").empty())
          param = nullptr;
        InoutArmBindsError = saved;
      }
      // Nor where, with this arm taking the value, another arm would take
      // nothing in some instance: a wildcard after arms that take every
      // error (`s: T`, `! a: A`, `_` on a `T ! A`: at every type argument),
      // or an unmarked arm of a type another type argument may make the
      // value (`ss: T` before or after `s: S`: at `T = S`).
      if (param) {
        const std::vector<ast::Type *> members = errorsOf(subjectTy);
        auto isMember = [&](ast::Type *n) {
          return std::find(members.begin(), members.end(), n) != members.end();
        };
        std::vector<ast::Type *> left = members;
        for (size_t j = 0; j < arms.size() && param; ++j) {
          const ast::MatchArm *other = arms[j];
          if (other->isWildcard()) {
            if (left.empty())
              param = nullptr;
            break;
          }
          if (j == i || !types[j] || other->isLiteral() ||
              ast::isa<ast::FallibleType>(types[j]) ||
              (types[j] == success && !other->hasErrorMark()))
            continue;
          if (!other->hasErrorMark() && !other->writtenWithParam() &&
              !isMember(types[j])) {
            param = nullptr;
            break;
          }
          // An arm of members of the subject's errors takes them (a strict
          // subclass's is an exact test, which takes no member whole).
          const std::vector<ast::Type *> named = errorsOf(types[j]);
          if (!named.empty() &&
              std::all_of(named.begin(), named.end(), isMember))
            for (ast::Type *n : named)
              std::erase(left, n);
        }
      }
      if (param) {
        msg += ", or '";
        msg += valueArmText(arm, *param);
        msg += "' if it takes the value";
      }
      // Once: an arm after it of the same type repeats it.
      error(arm->getLocation(), msg);
      return false;
    }
  }
  return true;
}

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
  // The strict subclasses an arm above tests for exactly.
  std::vector<ast::Type *> exactTaken;
  // What the type @p t of an arm is of the subject's errors, as a '!' arm
  // reads it: one of them, a named set of them, or a strict subclass of a
  // class one (`is an error`); empty where it is none of these.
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
    return "";
  };
  bool ok = true;
  bool seenWildcard = false;
  for (size_t index = 0; index < node->getArms().size(); ++index) {
    ast::MatchArm *arm = node->getArms()[index];
    arm->setTakesError(false);
    // Set while what an unmarked error arm would report more is dropped.
    std::optional<DiagEngine::Mark> unmarkedError;
    unsigned unmarkedSuppressed = 0;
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
          if (!bindArmName(arm, subject, bindTy, ast::Qualifier{})) {
            ok = false;
          } else if (!CurrentScope->declare(arm->getBinding(), bindTy)) {
            error(arm->getLocation(),
                  "redeclaration of '" + arm->getBinding() + "' in match arm");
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
            // for it.
            noteWrittenSuccess(arm->getBinding(), nullptr, subject);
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
      ast::Type *armTy =
          resolveType(arm->getArmType(), arm->getLocation(), what);
      const ast::Qualifier written = takeQualifier();
      arm->setArmType(armTy);
      ast::Type *bindTy = nullptr;
      // `! e: E`: the arm takes an error, never the value.
      bool marked = arm->hasErrorMark();
      auto unreachable = [&](ast::Type *t) {
        error(arm->getLocation(), "unreachable arm: the '" + typeName(t) +
                                      "' arm above already matches it");
        ok = false;
      };
      // The arm marked, its type spelled as written (`err::Status`).  In an
      // instance, as the template writes it: a type parameter (`! x: U`),
      // and the names of a template of another module as that module
      // spells them (its own types without its name).
      auto markedText = [&] {
        std::string spelled = typeName(const_cast<ast::Type *>(annotation));
        if (inInstanceCode()) {
          if (const ast::WrittenDecl *w = writtenDecl(arm);
              w && w->Head && w->Parts.empty())
            spelled = *w->Head;
          const std::string &name = *InstantiatingTemplates.back().Name;
          const std::string tmpl = name.substr(0, name.find('<'));
          if (const size_t sep = tmpl.rfind("::"); sep != std::string::npos)
            spelled = withoutQualifier(spelled, tmpl.substr(0, sep + 2));
        }
        return markedArmText(arm, spelled);
      };
      // A type a marked arm reads as errors of the subject though it is the
      // value's type too: a strict subclass of a class error (`! s: Sub` on
      // a `Sub ! Base`, tested exactly), or a set of its errors (`! e: AB`
      // on an `AB ! A | B`).  Never a result (`! x: Str ! B`).
      auto namesErrors = [&](ast::Type *t) {
        return !ast::isa<ast::FallibleType>(t) &&
               unfitMembers(errorsOf(t), members).empty();
      };
      // An unmarked arm of a result takes its value: one naming an error
      // that is not the value is the arm written for the error without its
      // mark.  It is reported once, and read as marked, so the arm counts
      // for the error it names and nothing else is reported of it.
      if (armTy && ft && !marked && armTy != success)
        if (const std::string what = errorArmNames(armTy); !what.empty()) {
          std::string msg = "'" + typeName(armTy) + "' ";
          msg += what;
          msg += " of '" + subjName;
          msg += "', and an error arm starts with '!': write '";
          msg += markedText() + "'";
          error(arm->getLocation(), msg);
          ok = false;
          marked = true;
          if (!Diags.isMuted()) {
            unmarkedError = Diags.mute();
            unmarkedSuppressed = SuppressedFollowOns;
          }
        }
      if (!armTy) {
        ok = false;
      } else if (ft && armTy == success && !marked) {
        if (!successLeft) {
          // The value is taken: an arm written for the error needs its mark
          // (an error of the value's type, or a strict subclass of one no
          // arm above tests).
          ast::Type *base = memberInto(armTy, members);
          const bool markable =
              base && std::find(left.begin(), left.end(), base) != left.end() &&
              (base == armTy ||
               (std::find(exactTaken.begin(), exactTaken.end(), armTy) ==
                    exactTaken.end() &&
                !ast::cast<ast::ClassType>(armTy)->isAbstract()));
          if (markable) {
            error(arm->getLocation(),
                  "unreachable arm: the '" + typeName(armTy) +
                      "' arm above takes the value of '" + subjName +
                      "': write '" + markedText() + "' for the error");
            ok = false;
          } else {
            unreachable(armTy);
          }
        } else if (armTy == Ctx.getVoidTy() && arm->hasBinding()) {
          error(arm->getLocation(),
                "a 'void' arm binds nothing: write the arm as 'void'");
          ok = false;
        } else {
          successLeft = false;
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
        // One member, or a named set of members: the arm takes those the
        // arms above left.
        std::vector<ast::Type *> taken;
        for (ast::Type *n : named)
          if (std::find(left.begin(), left.end(), n) != left.end())
            taken.push_back(n);
        if (taken.empty()) {
          unreachable(named.size() == 1 ? named.front() : armTy);
        } else {
          for (ast::Type *n : taken)
            std::erase(left, n);
          bindTy = Ctx.getErrorSetType(taken);
          arm->setTakesError(true);
        }
      } else if (ast::Type *base = memberInto(armTy, members);
                 base && base != armTy) {
        // A strict subclass of a class member: an exact runtime test on the
        // errors of that member's tag, before its arm.
        auto *armCt = ast::cast<ast::ClassType>(armTy);
        if (std::find(left.begin(), left.end(), base) == left.end()) {
          unreachable(base);
        } else if (std::find(exactTaken.begin(), exactTaken.end(), armTy) !=
                   exactTaken.end()) {
          unreachable(armTy);
        } else if (armCt->isAbstract()) {
          reportAbstractArm(arm, armCt);
          ok = false;
        } else {
          exactTaken.push_back(armTy);
          bindTy = armTy;
          arm->setTakesError(true);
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
      if (arm->hasBinding()) {
        if (!bindTy) {
          declarePoisoned(CurrentScope, arm->getBinding());
        } else if (!bindArmName(arm, subject, bindTy, written)) {
          ok = false;
        } else if (!CurrentScope->declare(arm->getBinding(), bindTy)) {
          error(arm->getLocation(),
                "redeclaration of '" + arm->getBinding() + "' in match arm");
          ok = false;
        } else {
          arm->setBindType(bindTy);
          if (ast::isa<ast::ErrorSetType>(bindTy))
            SetValueSources[varKey(arm->getBinding())] = errorSource(subject);
          noteWrittenSuccess(arm->getBinding(), annotation, nullptr,
                             writtenArm(arm));
        }
      } else if (bindTy && !written.FromArgument &&
                 !checkArmForm(subject, bindTy, written, "the arm matches",
                               arm->getLocation())) {
        ok = false;
      }
    }
    if (unmarkedError) {
      Diags.unmute(*unmarkedError);
      SuppressedFollowOns = unmarkedSuppressed;
    }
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
    auto armName = [&](ast::Type *t) { return "a '! " + typeName(t) + "'"; };
    std::string cases;
    std::string arm;
    if (successLeft) {
      cases = success == Ctx.getVoidTy()
                  ? std::string("success")
                  : "the value ('" + typeName(success) + "')";
      arm = success == Ctx.getVoidTy() ? std::string("a 'void'")
                                       : article(typeName(success));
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
      starts.push_back("'" + typeName(success) + "'");
    for (ast::Type *t : left)
      starts.push_back("'! " + typeName(t) + "'");
    std::string their = "their arms (";
    for (size_t i = 0; i < starts.size(); ++i) {
      if (i)
        their += i + 1 == starts.size() ? " and " : ", ";
      their += starts[i];
    }
    their += ")";
    error(node->getLocation(), "the 'match' on '" + subjName +
                                   "' does not handle " + cases + ": add " +
                                   (several ? their : arm + " arm") +
                                   ", or an 'e: _' or '_' arm");
    ok = false;
  }
  return ok;
}

} // namespace sema
} // namespace paykan
