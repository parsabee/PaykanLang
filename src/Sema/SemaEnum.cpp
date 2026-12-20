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
  // An instance's copy of a block leaves the block's generic methods
  // (#353) out: they join the instance as templates, by name.
  for (auto *im : impls)
    if (!only || im == only)
      if (auto of = ImplCopyOf.find(im);
          of != ImplCopyOf.end() && !joinGenericMembers(et, of->second))
        ok = false;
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
      // `toString` and `equals` are every enum's (the builtin `Showable` and
      // `Equatable`): its variant's text, and its payload's fields; its own
      // is its trait's, and never generic.
      const auto taken = [&](bool generic) {
        std::string has;
        if (!(generic && (name == names::kMethodToString ||
                          name == names::kMethodEquals)) &&
            !et->findMethod(name) && !methodTemplateOwner(et, name, has))
          return false;
        error(fn->getLocation(), "enum '" + ed->getName() +
                                     "' already has a method '" + name + "'");
        return true;
      };
      // A generic method (#353) is a template of the enum: declared by its
      // instantiations, where it is called, as a struct's is.
      if (!fn->getTypeParams().empty()) {
        if (taken(true) || !checkMethodTemplate(ed->getName(), fn, im)) {
          ok = false;
        } else {
          noteMethodTemplate(fn, im, nullptr);
          MethodTemplates[et->getName()][name] = MethodTemplate{fn, im};
        }
        continue;
      }
      if (taken(false) || !checkValueSlotMethod(fn, im, impls, et)) {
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

void Sema::errorStaticNamedLikeVariant(const ast::FuncDecl *fn,
                                       const std::string &owner) {
  std::string msg =
      "a 'static fn' of an enum cannot be named like a variant: '";
  msg += owner;
  msg += names::kQualSep;
  msg += fn->getName();
  msg += "' is variant '";
  msg += fn->getName();
  msg += "' of enum '";
  msg += owner;
  msg += "'";
  error(fn->getLocation(), msg);
}

bool Sema::checkEnumMethodBodies(ast::EnumDecl *node) {
  auto *et = Ctx.lookupEnumType(node->getName());
  // An erroneous enum is incomplete: its bodies would only produce
  // follow-on errors.
  if (!et || node->getMethods().empty() ||
      ErroneousClasses.count(node->getName()))
    return true;
  return checkValueBodies(et, node->getName(), node->getMethods(), nullptr);
}

bool Sema::checkEnumBodies(ast::TranslationUnit *tu) {
  bool ok = true;
  for (auto *ed : tu->getEnumDecls())
    if (!checkEnumMethodBodies(ed))
      ok = false;
  return ok;
}

} // namespace sema
} // namespace paykan
