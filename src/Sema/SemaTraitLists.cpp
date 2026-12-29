// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Sema: the traits a type declares in its header, `class B extn A is Named
// & Into<int> { ... }` (docs/language/06-traits.md).  An entry of a class's
// or struct's list is the bodiless `impl Named for B;` it means
// (ast::listImpls), checked as that block is (checkTraitImpl) once every
// method of the type is known, with two differences: a missing method is
// reported at the entry, with the method to write; and a trait the type has
// by its structure, built in or from a superclass may be listed, a claim
// that is checked and adds nothing.  An enum has no `impl` blocks, so its
// list is checked here (checkEnumTraits).

#include "ASTClone.h"
#include "Names.h"
#include "Sema.h"

#include <algorithm>

namespace paykan {
namespace sema {

namespace {

/// Whether @p name is a built-in trait a type has by what it is, which no
/// declaration implements: an entry naming it is always a claim.
bool isStructuralTrait(const std::string &name) {
  return name == names::kTraitCopyable || name == names::kTraitSendable ||
         name == names::kTraitValueType || name == names::kTraitDeinitializable;
}

/// The type parameters and the name of @p d, a class, struct or enum.
const std::vector<const std::string *> &typeParamsOf(const ast::Decl *d) {
  if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(d))
    return cd->getTypeParams();
  if (const auto *sd = ast::dyn_cast<ast::StructDecl>(d))
    return sd->getTypeParams();
  return ast::cast<ast::EnumDecl>(d)->getTypeParams();
}

const std::string &nameOf(const ast::Decl *d) {
  if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(d))
    return cd->getName();
  if (const auto *sd = ast::dyn_cast<ast::StructDecl>(d))
    return sd->getName();
  return ast::cast<ast::EnumDecl>(d)->getName();
}

const char *declKindWord(const ast::Decl *d) {
  if (ast::isa<ast::ClassDecl>(d))
    return "class";
  if (ast::isa<ast::StructDecl>(d))
    return "struct";
  return "enum";
}

} // namespace

bool Sema::addListImpls(ast::TranslationUnit *tu) {
  std::vector<const ast::Decl *> decls;
  for (const auto *list : {&tu->getClassDecls(), &tu->getGenericClassDecls()})
    decls.insert(decls.end(), list->begin(), list->end());
  for (const auto *list : {&tu->getStructDecls(), &tu->getGenericStructDecls()})
    decls.insert(decls.end(), list->begin(), list->end());
  std::vector<const ast::Decl *> all = decls;
  for (const auto *list : {&tu->getEnumDecls(), &tu->getGenericEnumDecls()})
    all.insert(all.end(), list->begin(), list->end());
  // An entry that repeats one before it, by its spelling, is reported here
  // and stands for no block; one that repeats it by what it resolves to is
  // reported where the claims are checked (checkListClaim).  An entry whose
  // trait a bounded `impl ... for` block of the type also declares is
  // reported here too, and stands for no block either: the entry would
  // declare the trait for every instance, the block only for some.
  bool ok = true;
  const ast::TraitBlockIndex blocks(Ctx, tu->getImplDecls());
  for (const ast::Decl *d : all) {
    const std::vector<ast::Type *> &list = ast::traitListOf(d);
    const auto &params = typeParamsOf(d);
    const std::vector<bool> repeated = ast::repeatedEntries(Ctx, list, params);
    for (size_t i = 0; i < list.size(); ++i) {
      if (repeated[i]) {
        // `is Copyable & !Copyable`: the entry it repeats says the other.
        size_t first = 0;
        const std::string spelled = ast::traitSpelling(Ctx, list[i], params);
        while (ast::traitSpelling(Ctx, list[first], params) != spelled)
          ++first;
        const bool no = ast::traitEntryNegated(d, i);
        error(list[i]->getLocation(),
              std::string(declKindWord(d)) + " '" + nameOf(d) + "' lists '" +
                  typeName(list[i]) +
                  (no == ast::traitEntryNegated(d, first)
                       ? "' twice: a trait is named once in an 'is' list"
                       : "' and '!" + typeName(list[i]) +
                             "': a type implements a trait or opts out of "
                             "it, not both"));
        ok = false;
        continue;
      }
      // (`is !Cloneable` beside a block for it: checkOptOutConflicts.)
      if (!ast::traitEntryNegated(d, i) &&
          blocks.declares(nameOf(d), params.size(),
                          ast::traitSpelling(Ctx, list[i], params), true)) {
        error(list[i]->getLocation(),
              std::string(declKindWord(d)) + " '" + nameOf(d) + "' lists '" +
                  typeName(list[i]) +
                  "' and also has a bounded block for it: drop one");
        ok = false;
        // An enum's entry is checked of each instance (checkEnumTraits).
        if (ast::isa<ast::EnumDecl>(d))
          BadEnumEntries.insert(list[i]);
      }
    }
  }
  tu->setImplDecls(ast::listImpls(Ctx, tu->getImplDecls(), decls));
  return checkOptOutConflicts(tu, all) && ok;
}

bool Sema::checkOptOutConflicts(const ast::TranslationUnit *tu,
                                const std::vector<const ast::Decl *> &decls) {
  // Every block and entry of a type is its module's, so a trait it both
  // implements and opts out of is seen here, by spelling: the blocks (an
  // entry of a class or a struct is one now) and an enum's entries.
  struct Said {
    const std::string *Type;
    size_t Arity;
    std::string Trait;
    bool Negated;
    ast::SourceLocation Loc;
    const ast::ImplDecl *Block = nullptr; // or an enum's entry:
    const ast::Type *Entry = nullptr;
  };
  std::vector<Said> said;
  std::unordered_map<std::string, const char *> kinds;
  for (const ast::Decl *d : decls) {
    kinds[nameOf(d)] = declKindWord(d);
    if (const auto *ed = ast::dyn_cast<ast::EnumDecl>(d)) {
      // (One that repeats an entry was reported: addListImpls.)
      const auto &list = ed->getTraits();
      const std::vector<bool> repeated =
          ast::repeatedEntries(Ctx, list, ed->getTypeParams());
      for (size_t i = 0; i < list.size(); ++i)
        if (!repeated[i])
          said.push_back({&ed->getName(), ed->getTypeParams().size(),
                          ast::traitSpelling(Ctx, list[i], ed->getTypeParams()),
                          ast::traitEntryNegated(ed, i), list[i]->getLocation(),
                          nullptr, list[i]});
    }
  }
  for (const ast::ImplDecl *im : tu->getImplDecls())
    if (im->getTrait())
      said.push_back(
          {&im->getTypeName(), im->getTypeParams().size(),
           ast::traitSpelling(Ctx, im->getTrait(), im->getTypeParams()),
           im->isNegative(), im->getLocation(), im});
  auto before = [](ast::SourceLocation a, ast::SourceLocation b) {
    return std::pair(a.getLineStart(), a.getColumnStart()) <
           std::pair(b.getLineStart(), b.getColumnStart());
  };
  bool ok = true;
  for (const Said &no : said) {
    if (!no.Negated)
      continue;
    auto kind = kinds.find(*no.Type);
    if (kind == kinds.end())
      continue; // not a type of the module's: reported with its block
    for (const Said &yes : said) {
      if (yes.Negated || *yes.Type != *no.Type || yes.Arity != no.Arity)
        continue;
      std::string why;
      if (yes.Trait == no.Trait)
        why = "implements '" + no.Trait + "' and opts out of it";
      else if (no.Trait == names::kTraitCloneable &&
               yes.Trait == names::kTraitCopyable)
        why = "lists 'Copyable' and opts out of 'Cloneable', which every "
              "Copyable type implements";
      else if (no.Trait == names::kTraitEquatable &&
               yes.Trait == names::kTraitHashable)
        why = "implements 'Hashable' and opts out of 'Equatable', which "
              "every Hashable type implements";
      else
        continue;
      const bool laterNo =
          !no.Loc.isValid() || (yes.Loc.isValid() && before(yes.Loc, no.Loc));
      error(laterNo ? no.Loc : yes.Loc, std::string(kind->second) + " '" +
                                            *no.Type + "' " + why +
                                            ": drop one");
      // The trait it says it implements is not checked as well.
      if (yes.Block)
        RefusedImpls.insert(yes.Block);
      if (yes.Entry)
        BadEnumEntries.insert(yes.Entry);
      ok = false;
    }
  }
  return ok;
}

const std::string *Sema::listedAs(const ast::Type *ty,
                                  const TraitRef &tr) const {
  for (const ListedConformance &c : ListedConformances)
    if (c.Type == ty && sameTraitRef(c.Ref, tr))
      return &c.Written;
  return nullptr;
}

std::string Sema::writtenTrait(const ast::ImplDecl *im) const {
  if (auto of = ImplCopyOf.find(im); of != ImplCopyOf.end())
    im = of->second;
  return typeName(im->getTrait());
}

std::string Sema::claimReason(ast::Type *ty, const TraitRef &tr) {
  const std::string &trait = tr.Trait->Decl->getName();
  if (std::string no = optOutReason(ty, trait); !no.empty())
    return no;
  if (trait == names::kTraitCopyable) {
    if (ast::isa<ast::ClassType>(ty))
      return "a unique reference is not Copyable";
    auto notCopyable = [&](const std::string &part, ast::Type *t,
                           ast::Qualifier q) {
      return part + " has type '" + qualifiedName(q, t) +
             "', which is not Copyable";
    };
    if (auto *st = ast::dyn_cast<ast::StructType>(ty)) {
      if (st->getDeinitMethod())
        return "a struct with a '__deinit__' is move-only";
      for (size_t i = 0; i < st->getNumFields(); ++i) {
        const ast::Qualifier q = st->findFieldQualifier(st->getFieldName(i));
        if (!isCopyablePart(st->getElementType(i), q))
          return notCopyable("its field '" + st->getFieldName(i) + "'",
                             st->getElementType(i), q);
      }
    }
    if (auto *et = ast::dyn_cast<ast::EnumType>(ty))
      for (size_t v = 0; v < et->getNumVariants(); ++v)
        if (const ast::StructType *p = et->getPayload(v))
          for (size_t i = 0; i < p->getNumFields(); ++i) {
            const ast::Qualifier q = p->findFieldQualifier(p->getFieldName(i));
            if (!isCopyablePart(p->getElementType(i), q))
              return notCopyable("its field '" + p->getFieldName(i) +
                                     "' of variant '" + *et->getVariants()[v] +
                                     "'",
                                 p->getElementType(i), q);
          }
    return "it holds a part that is not Copyable";
  }
  if (trait == names::kTraitSendable)
    return notSendableReason(ty);
  if (trait == names::kTraitValueType)
    return "a class is shared by reference, not held in place";
  if (trait == names::kTraitDeinitializable)
    return ast::isa<ast::EnumType>(ty)
               ? "an enum has no '__deinit__'"
               : "it declares no '__deinit__' (a struct is Deinitializable "
                 "with one)";
  if (trait == names::kTraitShowable)
    return noTextReason(ty);
  if (trait == names::kTraitEquatable)
    return notEquatableReason(ty);
  if (trait == names::kTraitCloneable) {
    std::string why;
    isCloneable(ty, &why);
    return why;
  }
  return "";
}

bool Sema::checkClaim(const ast::ImplDecl *im, ast::Type *ty,
                      const TraitRef &tr) {
  if (traitImplOwner(ty, tr))
    return true;
  std::string why = claimReason(ty, tr);
  error(im->getLocation(), std::string(typeKindWord(ty)) + " '" + typeName(ty) +
                               "' is not '" + traitRefName(tr) + "'" +
                               (why.empty() ? "" : ": " + why));
  return false;
}

bool Sema::claimsWait() const {
  // What a type holds is known once the module's blocks are (an `impl
  // !Sendable` one, below the entry, and the bounded blocks that join its
  // parts' instances), and once every instance being made is whole: the
  // fields of one whose fields are being resolved are not all there.
  return !ImplsChecked || !ConformancesKnown || JoiningLateImpls ||
         !MakingInstances.empty();
}

std::optional<bool> Sema::checkListClaim(ast::ImplDecl *im, ast::Type *ty,
                                         const TraitRef &tr) {
  const bool builtin = tr.Trait->IsBuiltin;
  const std::string &trait = tr.Trait->Decl->getName();
  if (builtin && isStructuralTrait(trait)) {
    // The archetype check asks nothing of a claim: each instance does,
    // unless its template's was said (a class's `Copyable`).
    auto of = ImplCopyOf.find(im);
    if (Archetypes ||
        (of != ImplCopyOf.end() && FalseTemplateClaims.count(of->second)))
      return true;
    if (claimsWait()) {
      PendingClaims.push_back({im, ty, InstantiationStack, CurrentOrigin});
      return true;
    }
    return checkClaim(im, ty, tr);
  }
  // A struct or an enum that writes its own `toString` or `equals`, in any
  // of its blocks, has `Showable` or `Equatable` by the entry, as by an
  // `impl` block (checkTraitImpl).
  const bool valueSlot =
      builtin && !ast::isa<ast::ClassType>(ty) &&
      ((trait == names::kTraitShowable &&
        methodOf(ty, names::kMethodToString)) ||
       (trait == names::kTraitEquatable && methodOf(ty, names::kMethodEquals)));
  if (valueSlot)
    return std::nullopt;
  // A struct's `Cloneable`, `Showable` and `Equatable` are its parts'
  // (below): the entry waits for them as a claim does, and then is checked
  // again.
  auto *st = ast::dyn_cast<ast::StructType>(ty);
  if (builtin && st && !Archetypes && claimsWait() &&
      ((trait == names::kTraitCloneable && !st->getDeinitMethod()) ||
       trait == names::kTraitShowable || trait == names::kTraitEquatable)) {
    PendingClaims.push_back({im, ty, InstantiationStack, CurrentOrigin});
    return true;
  }
  if (builtin && trait == names::kTraitCloneable) {
    // A struct whose every field is Cloneable has its `clone` built in; any
    // other struct writes one, and a class derives one (#369), as an empty
    // `impl Cloneable for` block says today.
    if (!st || st->getDeinitMethod())
      return std::nullopt;
    for (size_t i = 0; i < st->getNumFields(); ++i)
      if (!isCloneablePart(st->getElementType(i),
                           st->findFieldQualifier(st->getFieldName(i))))
        return std::nullopt;
    return true;
  }
  if (const ast::Type *owner = traitImplOwner(ty, tr)) {
    // Another entry of the list resolved to this trait (`Into<int>` and
    // `Into<i64>` of one alias).
    if (const std::string *before = owner == ty ? listedAs(ty, tr) : nullptr) {
      error(im->getLocation(),
            std::string(typeKindWord(ty)) + " '" + typeName(ty) + "' lists '" +
                traitRefName(tr) + "' twice" + twiceSpellings(*before, im) +
                ": a trait is named once in an 'is' list");
      return false;
    }
    // Built in, from a superclass, or declared by a block too: once.
    return true;
  }
  // A struct's `toString` and `equals` are built in, when each field has a
  // text or compares.
  if (builtin &&
      (trait == names::kTraitShowable || trait == names::kTraitEquatable) &&
      ast::isa<ast::StructType>(ty))
    return checkClaim(im, ty, tr);
  return std::nullopt;
}

std::string Sema::twiceSpellings(const std::string &before,
                                 const ast::ImplDecl *im) const {
  // When the two entries are spelled apart (`Into<T>` and `Into<int>` of an
  // instance), both.
  const std::string here = writtenTrait(im);
  return before == here ? "" : " ('" + before + "' and '" + here + "')";
}

bool Sema::checkPendingClaims() {
  bool ok = true;
  std::vector<PendingClaim> pending = std::exchange(PendingClaims, {});
  std::unordered_set<const ast::Type *> sendable;
  auto *const outer = std::exchange(SendableTypes, &sendable);
  for (PendingClaim &p : pending) {
    std::vector<InstantiationFrame> saved =
        std::exchange(InstantiationStack, std::move(p.Frames));
    {
      OriginSource inOrigin(*this, p.Origin);
      // As the entry's block, now that its claim can be told.
      if (!checkTraitImpl(p.Impl, p.Type))
        ok = false;
    }
    InstantiationStack = std::move(saved);
  }
  SendableTypes = outer;
  return ok;
}

std::string Sema::listAdvice(const ast::ImplDecl *block,
                             const ast::FuncDecl *req) {
  // As the block's template writes its type and the trait: `Self` is
  // `Box<T>`, and the trait's parameters its type arguments as written.
  std::vector<ast::Type *> params;
  for (const std::string *p : block->getTypeParams())
    params.push_back(
        Ctx.make<ast::ClassType>(block->getLocation(), Ctx.intern(*p)));
  const std::string &owner = Ctx.intern(block->getTypeName());
  ast::Type *self =
      params.empty()
          ? static_cast<ast::Type *>(
                Ctx.make<ast::ClassType>(block->getLocation(), owner))
          : Ctx.make<ast::GenericType>(block->getLocation(), owner, params);
  Subst subst{{std::string(names::kSelfType), self}};
  auto it = Traits.find(traitAnnotationName(block->getTrait()));
  if (const auto *gt = ast::dyn_cast<ast::GenericType>(block->getTrait());
      gt && it != Traits.end()) {
    const auto &tps = it->second.Decl->getTypeParams();
    for (size_t i = 0; i < tps.size() && i < gt->getNumArgs(); ++i)
      subst[*tps[i]] = gt->getArgs()[i];
  }
  return signatureAdvice(req, std::move(subst));
}

std::string Sema::signatureAdvice(const ast::FuncDecl *req, Subst subst) {
  ast::ASTCloner cloner(Ctx, std::move(subst));
  std::string s = req->isAsync() ? "async " : "";
  s += req->isShared() ? "shared " : "";
  s += req->isView() ? "view fn " : "fn ";
  s += req->getName() + "(";
  for (size_t i = 0; i < req->getParams().size(); ++i) {
    const ast::Param &p = req->getParams()[i];
    if (i)
      s += ", ";
    s += p.getName() + ": ";
    if (p.Mode != ast::ParamMode::Value)
      s += std::string(ast::paramModeName(p.Mode)) + " ";
    s += typeName(cloner.cloneType(p.ParamType));
  }
  s += ")";
  if (req->getReturnType()) {
    s += " -> ";
    if (req->getResultMode() != ast::ParamMode::Value)
      s += std::string(ast::paramModeName(req->getResultMode())) + " ";
    s += typeName(cloner.cloneType(req->getReturnType()));
  }
  return s;
}

std::string Sema::missingListMethod(const ast::ImplDecl *im, ast::Type *ty,
                                    const TraitRef &tr,
                                    const ast::FuncDecl *req) {
  // An instance's copy is told of by its template's block.
  const ast::ImplDecl *block = im;
  if (auto of = ImplCopyOf.find(im); of != ImplCopyOf.end())
    block = of->second;
  std::string where = block->getTypeName();
  for (size_t i = 0; i < block->getTypeParams().size(); ++i)
    (where += i ? ", " : "<") += *block->getTypeParams()[i];
  if (!block->getTypeParams().empty())
    where += ">";
  std::string msg = "'" + typeName(ty) + "' is '" + traitRefName(tr) +
                    "' but has no method '" + req->getName() + "': add '";
  msg += listAdvice(block, req);
  msg += "' in an 'impl " + where + "' block";
  return msg;
}

const ast::Decl *Sema::ownTypeDecl(const std::string &type) const {
  // An instance, `Box<int>`, is declared by the generic type its name starts
  // with, by that type's key (whatever module its arguments' types are of).
  // A type of the module's own is named by its canonical name, as its
  // declaration is (qualifyOwnTypes).
  const size_t lt = type.find('<');
  const std::string name = type.substr(0, lt);
  if (!Unit ||
      (!isOwnTypeName(name) &&
       name.find(names::kQualSep) != std::string::npos) ||
      ImportedTypeOrigins.count(type))
    return nullptr;
  if (lt == std::string::npos) {
    for (const ast::ClassDecl *cd : Unit->getClassDecls())
      if (cd->getName() == name)
        return cd;
    for (const ast::StructDecl *sd : Unit->getStructDecls())
      if (sd->getName() == name)
        return sd;
    return nullptr;
  }
  for (const ast::ClassDecl *cd : Unit->getGenericClassDecls())
    if (templateKey(cd) == name)
      return cd;
  for (const ast::StructDecl *sd : Unit->getGenericStructDecls())
    if (templateKey(sd) == name)
      return sd;
  return nullptr;
}

std::string Sema::blockType(const std::string &type) const {
  const size_t lt = type.find('<');
  const ast::Decl *tmpl =
      lt == std::string::npos ? nullptr : typeTemplate(type.substr(0, lt));
  if (!tmpl)
    return shortTypeName(type);
  std::string written = shortTypeName(nameOf(tmpl));
  const std::vector<const std::string *> &params = typeParamsOf(tmpl);
  for (size_t i = 0; i < params.size(); ++i)
    written += (i ? ", " : "<") + *params[i];
  return written + ">";
}

std::string Sema::declaringModule(const std::string &type) const {
  // (An instance of another module's template is that module's too.)
  auto it = ImportedTypeOrigins.find(type);
  return it == ImportedTypeOrigins.end() ? "" : it->second;
}

std::string Sema::blockFor(const std::string &type,
                           const std::string &trait) const {
  std::string s = "an 'impl " + trait + " for " + blockType(type) + "' block";
  if (std::string module = declaringModule(type); !module.empty())
    s += " in module '" + module + "'";
  return s;
}

std::string Sema::isListFix(const std::string &type,
                            const std::string &trait) const {
  const ast::Decl *d = ownTypeDecl(type);
  if (!d)
    return "";
  const auto *cd = ast::dyn_cast<ast::ClassDecl>(d);
  if (!ast::traitListOf(d).empty())
    return "add '" + trait + "' to " + nameOf(d) + "'s 'is' list";
  // The header as written, with the list: `class Box<T is Showable> extn
  // Base is Cloneable`.
  std::string h = cd && cd->isFinal() ? "final " : "";
  h += std::string(declKindWord(d)) + " " + nameOf(d);
  const auto &params = typeParamsOf(d);
  const ast::TypeParamBounds &bounds =
      cd ? cd->getTypeParamBounds()
         : ast::cast<ast::StructDecl>(d)->getTypeParamBounds();
  for (size_t i = 0; i < params.size(); ++i) {
    (h += i ? ", " : "<") += *params[i];
    if (i < bounds.size())
      for (size_t j = 0; j < bounds[i].size(); ++j)
        (h += j ? " & " : " is ") += typeName(bounds[i][j]);
  }
  if (!params.empty())
    h += ">";
  if (cd && cd->getSuperGeneric())
    h += " extn " + typeName(cd->getSuperGeneric());
  else if (cd && !cd->getSuperClassName().empty())
    h += " extn " + cd->getSuperClassName();
  return "declare it '" + h + " is " + trait + "'";
}

bool Sema::checkEnumTraits(const ast::EnumDecl *ed, ast::EnumType *et,
                           const Subst &subst, EnumEntries which) {
  bool ok = true;
  const auto &params = ed->getTypeParams();
  const std::vector<ast::Type *> &list = ed->getTraits();
  // One that repeats an entry by its spelling was reported (addListImpls).
  const std::vector<bool> repeated = ast::repeatedEntries(Ctx, list, params);
  for (size_t i = 0; i < list.size(); ++i) {
    ast::Type *entry = list[i];
    if (which != EnumEntries::All &&
        isEnumClaim(entry) != (which == EnumEntries::Claims))
      continue;
    // One that names no trait was reported, of its template
    // (checkEnumTraitNames).
    if (repeated[i] || BadEnumEntries.count(entry))
      continue;
    // `enum E is !Copyable`: the enum opts out, before its claims are
    // checked (checkEnumTraitNames checked the trait).
    const bool negated = ast::traitEntryNegated(ed, i);
    if (negated && which == EnumEntries::Claims)
      continue;
    const ast::SourceLocation loc = entry->getLocation();
    auto tr = resolveTraitRef(entry, subst, loc);
    if (!tr) {
      ok = false;
      continue;
    }
    if (negated) {
      // (A generic enum's entry is checked once, of its template:
      // checkEnumTraitNames.)
      if (ed->getTypeParams().empty()) {
        auto *im = Ctx.make<ast::ImplDecl>(
            loc, ed->getName(), std::vector<ast::FuncDecl *>{}, entry);
        im->setNegative(true);
        if (!checkImplForm(im, tr->Trait->Decl->getName(), tr->Trait->IsBuiltin,
                           "enum '" + typeName(et) + "'")) {
          ok = false;
          continue;
        }
      }
      recordOptOut(et, tr->Trait->Decl->getName());
      continue;
    }
    const bool builtin = tr->Trait->IsBuiltin;
    // What an enum has built in: by what it holds (Copyable, Sendable,
    // Cloneable), what it is (a ValueType, never Deinitializable) and its
    // variants' texts (Showable).
    if (builtin && isEnumClaim(entry)) {
      if (Archetypes || traitImplOwner(et, *tr))
        continue;
      // One with a part that has no clone may write its own, as a struct
      // may (checkListClaim): the entry is then the block's, below.
      if (tr->Trait->Decl->getName() != names::kTraitCloneable ||
          !methodOf(et, names::kMethodClone)) {
        std::string why = claimReason(et, *tr);
        error(loc, "enum '" + typeName(et) + "' is not '" + traitRefName(*tr) +
                       "'" + (why.empty() ? "" : ": " + why));
        ok = false;
        continue;
      }
    }
    if (traitImplOwner(et, *tr)) {
      // Another entry resolved to this trait (`Into<int>` and `Into<i64>`
      // of one alias).  Declared by a block too: once, as a class's or a
      // struct's entry is.
      if (const std::string *before = listedAs(et, *tr)) {
        error(loc,
              "enum '" + typeName(et) + "' lists '" + traitRefName(*tr) +
                  "' twice" +
                  (*before != typeName(entry)
                       ? " ('" + *before + "' and '" + typeName(entry) + "')"
                       : "") +
                  ": a trait is named once in an 'is' list");
        ok = false;
      }
      continue;
    }
    // A trait with methods: the enum's `impl` blocks have them (#578), as a
    // struct's have those of the block its entry stands for.  One the enum
    // has not is said with the block to write it in, as a class's is
    // (missingListMethod); one it has that does not fit is said as it is.
    if (!tr->Trait->Decl->getMethods().empty()) {
      std::string why;
      for (auto *req : tr->Trait->Decl->getMethods())
        if (!methodOf(et, req->getName())) {
          why = "has no method '" + req->getName() + "'";
          // A generic enum's block is its template's, by the template's
          // name and parameters: the instance's name is no block header.
          std::string where = ed->getName();
          for (size_t p = 0; p < params.size(); ++p)
            (where += p ? ", " : "<") += *params[p];
          if (!params.empty())
            where += ">";
          why += ": add it in an 'impl " + where + "' block";
          break;
        }
      auto report = [this, et, loc, tr = *tr](const std::string &unmet) {
        if (!unmet.empty())
          error(loc, "'" + typeName(et) + "' is '" + traitRefName(tr) +
                         "' but " + unmet);
        return unmet.empty();
      };
      std::vector<const ast::MethodDecl *> waits;
      if (why.empty())
        why = unmetRequirement(et, *tr, &waits);
      if (!report(why)) {
        ok = false;
        continue;
      }
      // A result still to be inferred is compared once it is (#480).
      if (!waits.empty())
        PendingInferredChecks.push_back({std::move(waits),
                                         [this, report, et, tr = *tr] {
                                           return report(
                                               unmetRequirement(et, tr));
                                         },
                                         CurrentOrigin, InstantiationStack});
    }
    // The enum implements it.
    TraitImpls[et].push_back(*tr);
    ListedConformances.push_back({et, *tr, typeName(entry)});
  }
  return ok;
}

bool Sema::checkEnumTraitNames(const ast::EnumDecl *ed) {
  bool ok = true;
  const auto &params = ed->getTypeParams();
  const std::vector<ast::Type *> &list = ed->getTraits();
  const std::vector<bool> repeated = ast::repeatedEntries(Ctx, list, params);
  for (size_t i = 0; i < list.size(); ++i) {
    if (repeated[i])
      continue;
    // The block the entry would be, for checkImplTrait.
    auto *im = Ctx.make<ast::ImplDecl>(list[i]->getLocation(), ed->getName(),
                                       std::vector<ast::FuncDecl *>{}, list[i],
                                       params);
    im->setListEntry(true);
    im->setNegative(ast::traitEntryNegated(ed, i));
    if (!checkImplTrait(im) ||
        (im->isNegative() && !checkImplForm(im, traitAnnotationName(list[i]),
                                            namesBuiltinTrait(list[i]),
                                            "enum '" + ed->getName() + "'"))) {
      BadEnumEntries.insert(list[i]);
      ok = false;
    }
  }
  return ok;
}

bool Sema::checkEnumTraitLists() {
  bool ok = true;
  std::vector<PendingEnumTraits> pending = std::exchange(PendingEnumLists, {});
  for (PendingEnumTraits &p : pending) {
    std::vector<InstantiationFrame> saved =
        std::exchange(InstantiationStack, std::move(p.Frames));
    {
      OriginSource inOrigin(*this, p.Origin);
      if (!checkEnumTraits(p.Decl, p.Type, p.Args, p.Which))
        ok = false;
    }
    InstantiationStack = std::move(saved);
  }
  return ok;
}

bool Sema::isEnumClaim(const ast::Type *entry) const {
  if (!namesBuiltinTrait(entry))
    return false;
  const std::string trait = traitAnnotationName(entry);
  return isStructuralTrait(trait) || trait == names::kTraitCloneable ||
         trait == names::kTraitShowable;
}

bool Sema::noteEnumTraits(const ast::EnumDecl *ed, ast::EnumType *et,
                          Subst subst) {
  if (ed->getTraits().empty())
    return true;
  if (!ImplsChecked) {
    PendingEnumLists.push_back({ed, et, std::move(subst), EnumEntries::All,
                                InstantiationStack, CurrentOrigin});
    return true;
  }
  if (!claimsWait())
    return checkEnumTraits(ed, et, subst, EnumEntries::All);
  // The traits it implements are its own now, for the bounds asked of it
  // meanwhile; its claims wait for what its payloads hold to be whole.
  const bool ok = checkEnumTraits(ed, et, subst, EnumEntries::Rest);
  PendingEnumLists.push_back({ed, et, std::move(subst), EnumEntries::Claims,
                              InstantiationStack, CurrentOrigin});
  return ok;
}

} // namespace sema
} // namespace paykan
