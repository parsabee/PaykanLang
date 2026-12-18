// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Where a `view fn` may be declared (docs/language/05-classes.md, "Methods
// that don't change self"): only a method, never `__init__`, and a method and
// its overrides are all `view fn` or none is, so that a call through a base
// class knows what the method does to its object.  A method that could be one
// but is not gets a warning, so that `view` parameters can call it.

#include "Names.h"
#include "Sema.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace paykan {
namespace sema {

namespace {

/// The class, from @p ct up, that introduces method @p name: where a method
/// and all its overrides start.
ast::ClassType *introducingClass(ast::ClassType *ct, const std::string &name) {
  while (ct->getSuperClass() && ct->getSuperClass()->findMethod(name))
    ct = ct->getSuperClass();
  return ct;
}

} // namespace

bool Sema::checkViewFnDecl(const ast::FuncDecl *method,
                           const ast::MethodDecl *base) {
  if (method->isView() && method->getName() == names::kMethodInit) {
    error(method->getLocation(), "'" + std::string(names::kMethodInit) +
                                     "' cannot be a 'view fn': it sets up "
                                     "'self'");
    return false;
  }
  // A `shared fn`: `self` is shared, which an initializer's is not (it is
  // the new object, the constructor's result).  An override hands `self`
  // on as the method it overrides does.
  if (method->isShared() && method->getName() == names::kMethodInit) {
    error(method->getLocation(),
          "'" + std::string(names::kMethodInit) +
              "' cannot be a 'shared fn': the new object is the "
              "constructor's result, held as its caller declares");
    return false;
  }
  // An `atomic fn` writes its object's `atomic` fields; a `view fn` writes
  // nothing of it.  No method is both.
  if (method->isAtomicMethod() && method->isView()) {
    error(method->getLocation(),
          "a method is an 'atomic fn' or a 'view fn', not both: a 'view fn' "
          "writes nothing, its object's 'atomic' fields included");
    return false;
  }
  if (method->isAtomicMethod() && method->getName() == names::kMethodInit) {
    error(method->getLocation(),
          "'" + std::string(names::kMethodInit) +
              "' cannot be an 'atomic fn': it sets up every field of "
              "'self', not its 'atomic' ones alone");
    return false;
  }
  if (base && base->isAtomicMethod() != method->isAtomicMethod()) {
    error(method->getLocation(),
          "override of '" + method->getName() + "' " +
              (base->isAtomicMethod()
                   ? "must be an 'atomic fn', like the method it overrides"
                   : "cannot be an 'atomic fn': the method it overrides is "
                     "not") +
              " (a call of either takes its receiver as the overridden "
              "method says)");
    return false;
  }
  if (base && base->isShared() != method->isShared()) {
    error(method->getLocation(),
          "override of '" + method->getName() + "' " +
              (base->isShared() ? "must be a 'shared fn', like the method it "
                                  "overrides"
                                : "cannot be a 'shared fn': the method it "
                                  "overrides is not") +
              " (a call of either takes its receiver as the overridden "
              "method says)");
    return false;
  }
  if (!base || base->isView() == method->isView())
    return true;
  if (base->isView())
    error(method->getLocation(),
          "override of '" + method->getName() +
              "' must be a 'view fn', like the method it overrides");
  else
    error(method->getLocation(),
          "override of '" + method->getName() +
              "' cannot be a 'view fn': the method it overrides may change "
              "'self'");
  return false;
}

bool Sema::rejectFreeViewFns(ast::TranslationUnit *tu) {
  bool ok = true;
  for (auto *fns : {&tu->getFuncDecls(), &tu->getGenericFuncDecls()})
    for (auto *fn : *fns)
      if (fn->isView() || fn->isShared() || fn->isAtomicMethod()) {
        error(fn->getLocation(), std::string("only a method can be an '") +
                                     (fn->isShared()         ? "shared"
                                      : fn->isAtomicMethod() ? "atomic"
                                                             : "view") +
                                     " fn': '" + fn->getName() +
                                     "' is a free function, with no 'self'");
        ok = false;
      }
  return ok;
}

void Sema::warnMissingViewFns() {
  // A method and its overrides form a family, keyed by the class that
  // introduces it: all of them are `view fn` or none is.  A family could be
  // one when no member changes `self` and every `self.m()` in its members
  // calls a family that could be one too (a fixed point, so that a getter
  // calling another getter is found in one compile).  A struct's method is
  // a family of its own (a struct inherits nothing).
  // A generic method's instantiations (`map<Str>`, `map<int>`, #353) are
  // one method, by its template's name: called directly and never
  // overridden, it is a family of its own in the class that declares it.
  using Family = std::pair<ast::Type *, std::string>;
  auto familyOf = [](const MethodUse &use, const std::string &name) -> Family {
    const size_t args = name.find('<');
    if (ast::Type *value = use.value())
      return {value, name.substr(0, args)};
    if (args != std::string::npos) {
      ast::ClassType *owner = use.Class->implOwner(name);
      return {owner ? owner : use.Class, name.substr(0, args)};
    }
    return {introducingClass(use.Class, name), name};
  };
  auto ownerOf = [](const MethodUse &use) -> ast::Type * {
    ast::Type *value = use.value();
    return value ? value : use.Class;
  };
  std::map<Family, std::vector<const MethodUse *>> families;
  for (const MethodUse &use : MethodUses)
    families[familyOf(use, use.Decl->getName())].push_back(&use);
  auto templateOf = [&](ast::Type *t) -> const void * {
    if (auto *ct = ast::dyn_cast<ast::ClassType>(t))
      if (const InstantiationInfo *info = instantiationInfo(ct))
        return info->Template;
    if (auto *st = ast::dyn_cast<ast::StructType>(t))
      if (const StructInstantiationInfo *info = structInstantiationInfo(st))
        return info->Template;
    return t; // not an instance: its own
  };
  // The declaration a family's method is, one for all the instances of a
  // template: the template's method of that name, of the class body or of
  // the `impl` block that gives it, since two blocks with different bounds
  // may each give one name, to the instances that meet them
  // (docs/language/13-generics.md).
  using Declared = std::tuple<const void *, std::string, const ast::ImplDecl *>;
  std::map<Family, Declared> declarations;
  std::set<Family> could;
  for (const auto &[family, members] : families) {
    const auto *intro = methodOf(family.first, family.second);
    FoundMethodTemplate generic;
    const bool isGeneric =
        !intro &&
        findMethodTemplate(ast::dyn_cast<ast::ClassType>(family.first),
                           ast::dyn_cast<ast::StructType>(family.first),
                           family.second, generic);
    // The block: a generic method's, or the one an instance's method was
    // copied from (none for a class body's, nor for a type that is no
    // instance, which gives a name once).
    const ast::ImplDecl *block = isGeneric ? generic.T.Impl : nullptr;
    for (const MethodUse *m : members)
      if (!isGeneric && ownerOf(*m) == family.first)
        if (auto it = ImplMethodBlocks.find(m->Decl);
            it != ImplMethodBlocks.end())
          block = it->second;
    declarations.emplace(
        family, Declared{templateOf(family.first), family.second, block});
    // A family started outside this module (Obj's toString, an imported
    // class's method, another module's template) keeps its marker: there is
    // nothing to suggest.
    if (ImportedTypeOrigins.count(typeName(family.first)) ||
        (isGeneric && foreignOrigin(generic.T.Fn)))
      continue;
    bool introducedHere = false;
    bool changes = false;
    for (const MethodUse *m : members) {
      introducedHere |= ownerOf(*m) == family.first;
      changes |= m->ChangesSelf;
      // A `shared fn` hands on a `shared mutable` self, which a `view fn`'s is
      // not: it is no family to suggest the marker for.
      changes |= m->Decl->isShared();
      // Nor is an `atomic fn`, which writes its object's cells: a `view fn`
      // writes nothing of its object, so the marker it is already declared
      // with is the narrower one, and suggesting `view` would be an error.
      changes |= m->Decl->isAtomicMethod();
    }
    if (introducedHere && !changes &&
        (intro ? !intro->isView() : isGeneric && !generic.T.Fn->isView()))
      could.insert(family);
  }
  // A generic type's instances share their template's declarations: its
  // method is one for all of them, warned about only when it could be a
  // `view fn` in every instance, and then once.  So it is not when it
  // returns or stores part of `self` holding a type argument: `Box<int>`'s
  // `get` could, but `Box<Str>`'s returns a reference its caller may change
  // (or keeps one in a local, an array or a tuple), and an importer of the
  // module may make a `Box<Str>` the module never sees.
  std::set<Declared> cannot;
  for (const auto &[family, members] : families)
    if (!could.count(family) ||
        std::any_of(members.begin(), members.end(),
                    [](const MethodUse *m) { return m->CopiesTypeArgument; }))
      cannot.insert(declarations.at(family));
  // A method that meets a requirement of a trait is declared as the
  // requirement is (sameSignature): one that is not a `view fn` keeps its
  // marker, with its family, an inherited one too.  The module's own
  // conformances are all there are: a built-in trait's requirements are
  // `view fn`s, an importer's instance of a template does not implement the
  // module's own trait (#147), and what the archetype check made
  // (`Leaf<%T>`) is not the module's.
  for (const auto &[implementer, traits] : TraitImpls) {
    auto *type = const_cast<ast::Type *>(implementer);
    auto *ct = ast::dyn_cast<ast::ClassType>(type);
    if ((!ct && !ast::isa<ast::StructType>(type)) ||
        ArchetypeMade.count(typeName(type)))
      continue;
    for (const TraitRef &tr : traits)
      for (const ast::FuncDecl *req : tr.Trait->Decl->getMethods()) {
        const std::string &name = req->getName();
        if (req->isView() || !methodOf(type, name))
          continue;
        const Family family{
            ct ? static_cast<ast::Type *>(introducingClass(ct, name)) : type,
            name};
        if (auto it = declarations.find(family); it != declarations.end())
          cannot.insert(it->second);
      }
  }
  // A family stays one only while its declaration does, and each `self.m()`
  // its members make calls one that stays.
  for (bool changed = true; changed;) {
    changed = false;
    for (auto it = could.begin(); it != could.end();) {
      const Declared &declared = declarations.at(*it);
      bool stays = !cannot.count(declared);
      for (const MethodUse *m : families[*it])
        for (const std::string &callee : m->SelfCalls)
          if (!could.count(familyOf(*m, callee)))
            stays = false;
      if (stays) {
        ++it;
      } else {
        cannot.insert(declared);
        it = could.erase(it);
        changed = true;
      }
    }
  }
  // Each declaration once (a template's method is one for all its
  // instances, a generic method one for all its instantiations), in source
  // order: `could` is ordered by the types' addresses, which change from
  // run to run.  Every declaration warned about is the module's own, in its
  // one file (a family started outside it was skipped above), so its place
  // is its line and column, then its name; MethodUses is in the order the
  // bodies were checked, which settles what is left.
  struct Suggestion {
    ast::SourceLocation Loc;
    std::string Name;
    bool Overridden;
  };
  std::vector<Suggestion> suggestions;
  std::set<Declared> suggested;
  for (const MethodUse &use : MethodUses) {
    const Family family = familyOf(use, use.Decl->getName());
    // `__deinit__` is declared as it is, whatever it does.
    if (ownerOf(use) != family.first || !could.count(family) ||
        family.second == names::kMethodDeinit ||
        !suggested.insert(declarations.at(family)).second)
      continue;
    // (A generic method's members are its instantiations.)
    const bool overridden = families[family].size() > 1 &&
                            use.Decl->getName().find('<') == std::string::npos;
    suggestions.push_back({use.Decl->getLocation(), family.second, overridden});
  }
  std::stable_sort(suggestions.begin(), suggestions.end(),
                   [](const Suggestion &a, const Suggestion &b) {
                     if (a.Loc.getLineStart() != b.Loc.getLineStart())
                       return a.Loc.getLineStart() < b.Loc.getLineStart();
                     if (a.Loc.getColumnStart() != b.Loc.getColumnStart())
                       return a.Loc.getColumnStart() < b.Loc.getColumnStart();
                     return a.Name < b.Name;
                   });
  for (const Suggestion &s : suggestions)
    warning(s.Loc, "'" + s.Name +
                       "' never changes 'self': make it a 'view fn'" +
                       (s.Overridden ? " (and its overrides)" : "") +
                       " so 'view' parameters can call it");
}

} // namespace sema
} // namespace paykan
