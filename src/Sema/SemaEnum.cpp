// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Semantic analysis: an enum's methods (docs/language/07-enums.md, #578).
//
// An enum is a value type, as a struct is: the methods of its `impl` blocks
// are called directly on a value of it, there is no vtable and no
// inheritance, and `self` names the receiver's storage, so a `view fn` reads
// the value and any other method may assign a new variant to it.  What an
// enum has not: a constructor (a variant makes the value, `E::V(...)`) and a
// `__deinit__` (an enum is never Deinitializable).
//
// Its methods join the type after the structs' (populateStructs), so a
// signature may name any type the module declares, and their bodies are
// checked with the structs' (checkEnumBodies).

#include "Names.h"
#include "Sema.h"
#include "SemaInternal.h"

#include <optional>
#include <string>
#include <vector>

namespace paykan {
namespace sema {

bool Sema::populateImplMethods(ast::EnumDecl *ed, ast::EnumType *et,
                               const ast::ImplDecl *only) {
  auto it = ImplsByClass.find(ed->getName());
  if (it == ImplsByClass.end())
    return true;
  bool ok = true;
  // A copy: a method's signature may ask for an instance, whose blocks are
  // added to the table this list is in.
  const std::vector<ast::ImplDecl *> impls = it->second;
  for (auto *im : impls)
    for (auto *fn : im->getMethods()) {
      if (only && im != only)
        break;
      if (fn->isStatic())
        continue; // the module's function `E::f` (checkImplDecls)
      if (rejectReservedDestroy(fn, et)) {
        ok = false;
        continue;
      }
      const std::string &name = fn->getName();
      if (name == names::kMethodInit ||
          name == names::kMethodInitModulePrivate) {
        error(fn->getLocation(),
              "an enum has no '" + name + "': a variant makes its value ('" +
                  typeName(et) + "::" + *et->getVariants().front() + "')");
        ok = false;
        continue;
      }
      if (name == names::kMethodDeinit) {
        error(fn->getLocation(), "an enum has no '" + name +
                                     "': an enum is never Deinitializable");
        ok = false;
        continue;
      }
      // A generic method (#353) of an enum: a struct's is a template of the
      // struct, instantiated where it is called, which nothing does for an
      // enum yet (#578).
      if (!fn->getTypeParams().empty()) {
        error(fn->getLocation(),
              "a generic method of an enum is not supported yet");
        ok = false;
        continue;
      }
      // `toString` is every enum's (the builtin `Showable`): its variant's
      // text, and its payload's fields.
      if (std::string has; name == names::kMethodToString ||
                           et->findMethod(name) ||
                           methodTemplateOwner(et, name, has)) {
        error(fn->getLocation(), "enum '" + ed->getName() +
                                     "' already has a method '" + name + "'");
        ok = false;
        continue;
      }
      std::optional<TypeParamScope> params;
      implTypeParamScope(params, fn);
      if (auto *md =
              declareMethod(fn, et, nullptr, ast::MethodDecl::Impl, ok)) {
        et->addMethod(md);
        ed->addMethod(fn); // checked and lowered with the enum
      } else {
        ok = false;
      }
    }
  return ok;
}

bool Sema::populateEnums(ast::TranslationUnit *tu) {
  bool ok = true;
  for (auto *ed : tu->getEnumDecls())
    if (auto *et = Ctx.lookupEnumType(ed->getName());
        et && !populateImplMethods(ed, et))
      ok = false;
  return ok;
}

bool Sema::checkEnumBodies(ast::TranslationUnit *tu) {
  bool ok = true;
  for (auto *ed : tu->getEnumDecls()) {
    auto *et = Ctx.lookupEnumType(ed->getName());
    // An erroneous enum is incomplete: its bodies would only produce
    // follow-on errors.
    if (!et || ed->getMethods().empty() ||
        ErroneousClasses.count(ed->getName()))
      continue;
    if (!checkValueBodies(et, ed->getName(), ed->getMethods(), nullptr))
      ok = false;
  }
  return ok;
}

} // namespace sema
} // namespace paykan
