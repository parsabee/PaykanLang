// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Semantic analysis: private names (docs/design/visibility.md).  A field or
// method starting with `__` is private to its class or struct (reachable from
// that type's methods and `static fn`s only, in whatever module they are
// instantiated).  A name starting with one `_` is private to its module: a
// free function, a type, or a field or method, reachable anywhere in the
// declaring module (including its templates' bodies, wherever they are
// instantiated) and never from an importer.  A public declaration cannot hand
// an importer a value of a type it could not name.

#include "Names.h"
#include "Sema.h"
#include "SemaInternal.h"

namespace paykan {
namespace sema {

namespace {

/// The name before any type argument list.
std::string baseName(const std::string &name) {
  return name.substr(0, name.find('<'));
}

/// The last `::`-separated segment of @p name (before any type arguments).
std::string lastSegment(const std::string &name) {
  const std::string base = baseName(name);
  const size_t sep = base.rfind(names::kQualSep);
  return sep == std::string::npos ? base : base.substr(sep + 2);
}

/// Whether @p a and @p b are the same type, or instantiations of the same
/// template (a template's methods are every instantiation's).
bool sameFamily(ast::Type *a, ast::Type *b) {
  if (a == b)
    return true;
  if (!a || !b)
    return false;
  const std::string an = ast::typeName(a), bn = ast::typeName(b);
  return an.find('<') != std::string::npos &&
         bn.find('<') != std::string::npos && baseName(an) == baseName(bn);
}

} // namespace

ast::ClassType *Sema::fieldOwner(ast::ClassType *ct, const std::string &name) {
  for (ast::ClassType *c = ct; c; c = c->getSuperClass())
    for (const auto &[fname, fty] : c->getFields())
      if (fname == name)
        return c;
  return nullptr;
}

ast::ClassType *Sema::declaringClass(ast::ClassType *ct,
                                     const std::string &name) {
  // The nearest class whose superclass does not find the method, or finds
  // another declaration of it (an override).
  for (ast::ClassType *c = ct; c; c = c->getSuperClass()) {
    ast::MethodDecl *m = c->findMethod(name);
    if (!m)
      return nullptr;
    ast::ClassType *super = c->getSuperClass();
    if (!super || super->findMethod(name) != m)
      return c;
  }
  return nullptr;
}

std::string Sema::moduleOf(ast::Type *ty) {
  const ast::Decl *tmpl = nullptr;
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty)) {
    if (const InstantiationInfo *info = instantiationInfo(ct))
      tmpl = info->Template;
  } else if (auto *st = ast::dyn_cast<ast::StructType>(ty)) {
    if (const StructInstantiationInfo *info = structInstantiationInfo(st))
      tmpl = info->Template;
  } else if (auto *et = ast::dyn_cast<ast::EnumType>(ty)) {
    if (const EnumInstantiationInfo *info = enumInstantiationInfo(et))
      tmpl = info->Template;
  }
  if (tmpl) {
    const ModuleTemplates *origin = foreignOrigin(tmpl);
    return origin ? origin->Module : std::string();
  }
  auto it = ImportedTypeOrigins.find(ast::typeName(ty));
  return it == ImportedTypeOrigins.end() ? std::string() : it->second;
}

std::string Sema::currentModule() const {
  return CurrentOrigin ? CurrentOrigin->Module : std::string();
}

bool Sema::checkMemberAccess(ast::Type *owner, const std::string &member,
                             ast::SourceLocation loc) {
  if (!owner)
    return true;
  // A variant's fields are as visible as its enum: the underscore is warned
  // about where the variant is declared.
  if (auto *st = ast::dyn_cast<ast::StructType>(owner);
      st && st->getVariantEnum())
    return true;
  if (names::isModulePrivateName(member)) {
    const std::string module = moduleOf(owner);
    if (module == currentModule())
      return true;
    error(loc, "'" + member + "' of '" + typeName(owner) + "' is private to " +
                   (module.empty() ? std::string("its module")
                                   : "module '" + module + "'"));
    return false;
  }
  if (!names::isTypePrivateName(member))
    return true;
  ast::Type *here = nullptr;
  if (CurrentClassCtx)
    here = CurrentClassCtx->ClassType
               ? static_cast<ast::Type *>(CurrentClassCtx->ClassType)
               : CurrentClassCtx->value();
  if (sameFamily(owner, here) || sameFamily(owner, CurrentStaticOwner))
    return true;
  error(loc, "'" + member + "' is private to '" + typeName(owner) +
                 "': it is reachable only from its own methods");
  return false;
}

bool Sema::checkStaticMemberUse(const std::string &qualified,
                                ast::SourceLocation loc) {
  const std::string base = baseName(qualified);
  const size_t sep = base.rfind(names::kQualSep);
  if (sep == std::string::npos || !names::isPrivateName(base.substr(sep + 2)))
    return true;
  const std::string prefix = base.substr(0, sep);
  ast::Type *owner = Ctx.lookupClassType(prefix);
  if (!owner)
    owner = Ctx.lookupStructType(prefix);
  if (!owner)
    return true; // `m::__f`, or an unknown name: reported by the caller
  return checkMemberAccess(owner, base.substr(sep + 2), loc);
}

bool Sema::isOthersPrivateType(const std::string &name) const {
  // An imported module's type is named by its module (`$lib::_Node`).
  const bool canonical = !name.empty() && name.front() == '$';
  return names::isModulePrivateName(canonical ? lastSegment(name) : name) &&
         (canonical || name.find(names::kQualSep) == std::string::npos) &&
         ImportedTypeOrigins.count(name) != 0;
}

std::string Sema::privateTypeIn(ast::Type *ty) {
  if (!ty)
    return "";
  // A module's type keeps its module (`$lib::_Node`), so that whose it is
  // can be told (isOthersPrivateType); error() shows it as written.
  auto named = [&](const std::string &name) {
    const std::string seg = lastSegment(name);
    if (!names::isModulePrivateName(seg))
      return std::string();
    if (name.front() != '$' && name.find(names::kQualSep) != std::string::npos)
      return std::string();
    std::string p = name.front() == '$' ? name : seg;
    return SurfaceSkip.count(p) ? std::string() : p;
  };
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty)) {
    if (std::string p = named(ct->getName()); !p.empty())
      return p;
    if (const InstantiationInfo *info = instantiationInfo(ct))
      for (ast::Type *arg : info->Args)
        if (std::string p = privateTypeIn(arg); !p.empty())
          return p;
    return "";
  }
  if (auto *st = ast::dyn_cast<ast::StructType>(ty)) {
    if (std::string p = named(st->getName()); !p.empty())
      return p;
    if (const StructInstantiationInfo *info = structInstantiationInfo(st))
      for (ast::Type *arg : info->Args)
        if (std::string p = privateTypeIn(arg); !p.empty())
          return p;
    return "";
  }
  if (auto *et = ast::dyn_cast<ast::EnumType>(ty)) {
    if (std::string p = named(et->getName()); !p.empty())
      return p;
    if (const EnumInstantiationInfo *info = enumInstantiationInfo(et))
      for (ast::Type *arg : info->Args)
        if (std::string p = privateTypeIn(arg); !p.empty())
          return p;
    return "";
  }
  // A result's success, then its members, and a set value's members: a
  // member found says so (PrivateInErrorSet), for the message.
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty)) {
    if (std::string p = privateTypeIn(ft->getSuccessType()); !p.empty())
      return p;
    for (ast::Type *m : ft->getErrorTypes())
      if (std::string p = privateTypeIn(m); !p.empty()) {
        PrivateInErrorSet = true;
        return p;
      }
    return "";
  }
  if (auto *st = ast::dyn_cast<ast::ErrorSetType>(ty)) {
    for (ast::Type *m : st->getMembers())
      if (std::string p = privateTypeIn(m); !p.empty()) {
        PrivateInErrorSet = true;
        return p;
      }
    return "";
  }
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return privateTypeIn(ot->getInnerType());
  if (auto *at = ast::dyn_cast<ast::ArrayType>(ty))
    return privateTypeIn(at->getElementType());
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty))
    return privateTypeIn(ft->getElementType());
  if (auto *sl = ast::dyn_cast<ast::SliceType>(ty))
    return privateTypeIn(sl->getElementType());
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    for (ast::Type *e : tt->getElementTypes())
      if (std::string p = privateTypeIn(e); !p.empty())
        return p;
    return "";
  }
  if (auto *fnt = ast::dyn_cast<ast::FunctionType>(ty)) {
    for (ast::Type *p : fnt->getParamTypes())
      if (std::string n = privateTypeIn(p); !n.empty())
        return n;
    return privateTypeIn(fnt->getReturnType());
  }
  if (auto *gt = ast::dyn_cast<ast::GenericType>(ty)) {
    if (std::string p = named(gt->getName()); !p.empty())
      return p;
    for (ast::Type *arg : gt->getArgs())
      if (std::string p = privateTypeIn(arg); !p.empty())
        return p;
  }
  return "";
}

bool Sema::checkInferredSurface(const std::string &name,
                                const std::string &what, const std::string &fix,
                                ast::Type *ty, ast::SourceLocation loc) {
  if (CurrentInstanceArgs)
    for (ast::Type *arg : *CurrentInstanceArgs)
      for (std::string p = privateTypeIn(arg); !p.empty();
           p = privateTypeIn(arg))
        SurfaceSkip.insert(std::move(p));
  const std::string key = detail::writtenName(name);
  const bool hidden = !privateTypeIn(ty).empty();
  const bool ok = !hidden || (InferredSurfaceReported.count(key) == 0 &&
                              checkPublicSurface(what, fix, ty, loc));
  if (!ok)
    InferredSurfaceReported.insert(key);
  SurfaceSkip.clear();
  return ok;
}

bool Sema::checkTemplateSurfaces(ast::TranslationUnit *node) {
  // Not under an instantiation: the template's own error.
  std::vector<InstantiationFrame> frames =
      std::exchange(InstantiationStack, {});
  bool ok = true;
  auto check = [&](const std::vector<const std::string *> &params,
                   ast::Type *ty, const std::string &what, const char *fix,
                   ast::SourceLocation loc) {
    for (const std::string *p : params)
      SurfaceSkip.insert(*p);
    if (ty && !checkPublicSurface(what, fix, ty, loc))
      ok = false;
    SurfaceSkip.clear();
  };
  // A function's parameters and written result.
  auto signature = [&](const std::vector<const std::string *> &params,
                       const ast::FuncDecl *fn, const std::string &who,
                       const char *fix) {
    check(params, fn->getReturnType(), who + "its result", fix,
          fn->getLocation());
    for (const ast::Param &p : fn->getParams())
      check(params, p.ParamType, who + "parameter '" + p.getName() + "'", fix,
            fn->getLocation());
  };
  for (const ast::FuncDecl *fn : node->getGenericFuncDecls())
    if (isPublicFunction(fn->getName()))
      signature(fn->getTypeParams(), fn,
                "'" + displayName(fn->getName()) + "' is public but ",
                "function");
  // A public type's public fields and methods, and its blocks' (a generic
  // method's are checkMethodTemplate's).
  auto members = [&](const ast::Decl *tmpl, const std::string &name,
                     const std::vector<const std::string *> &params,
                     const std::vector<ast::VarDecl *> &fields,
                     const std::vector<ast::FuncDecl *> &methods) {
    if (isModuleOwnName(name))
      return;
    for (const ast::VarDecl *f : fields)
      if (!names::isPrivateName(f->getName()))
        check(params, f->getType(),
              "field '" + f->getName() + "' of '" + name + "' is public but it",
              "field", f->getLocation());
    auto method = [&](const std::vector<const std::string *> &ps,
                      const ast::FuncDecl *fn) {
      if (names::isPrivateName(fn->getName()) || !fn->getTypeParams().empty())
        return;
      if (fn->isStatic())
        signature(ps, fn,
                  "'" + name + names::kQualSep + fn->getName() +
                      "' is public but ",
                  "function");
      else
        signature(ps, fn,
                  "method '" + fn->getName() + "' of '" + name +
                      "' is public but ",
                  "method");
    };
    for (const ast::FuncDecl *fn : methods)
      method(params, fn);
    if (auto it = TemplateImpls.find(tmpl); it != TemplateImpls.end())
      for (const ast::ImplDecl *im : it->second)
        for (const ast::FuncDecl *fn : im->getMethods())
          method(im->getTypeParams(), fn);
  };
  for (const ast::ClassDecl *cd : node->getGenericClassDecls())
    members(cd, cd->getName(), cd->getTypeParams(), cd->getFields(),
            cd->getMethods());
  for (const ast::StructDecl *sd : node->getGenericStructDecls())
    members(sd, sd->getName(), sd->getTypeParams(), sd->getFields(), {});
  for (const ast::EnumDecl *ed : node->getGenericEnumDecls())
    members(ed, ed->getName(), ed->getTypeParams(), {}, {});
  InstantiationStack = std::move(frames);
  return ok;
}

bool Sema::checkPublicSurface(const std::string &what, const std::string &fix,
                              ast::Type *ty, ast::SourceLocation loc) {
  PrivateInErrorSet = false;
  const std::string priv = privateTypeIn(ty);
  if (priv.empty())
    return true;
  std::string subject = what;
  // A member of an error set (docs/language/20-errors.md): "its error set".
  if (PrivateInErrorSet) {
    const size_t but = subject.rfind(" but ");
    const std::string head =
        but == std::string::npos ? "" : subject.substr(0, but + 5);
    const std::string part =
        but == std::string::npos ? subject : subject.substr(but + 5);
    subject = head + (part == "its result" || part == "it"
                          ? std::string("its error set")
                          : "the error set of " + part);
  }
  error(loc, subject + " names the private type '" + priv + "'; make the " +
                 fix + " private or the type public");
  return false;
}

bool Sema::reportPrivateImport(const std::string &name,
                               ast::SourceLocation loc) {
  const std::string base = baseName(name);
  const size_t sep = base.rfind(names::kQualSep);
  if (sep == std::string::npos ||
      !names::isModulePrivateName(base.substr(sep + 2)))
    return false;
  const std::string qualifier = base.substr(0, sep);
  const std::string *module = nullptr;
  if (CurrentOrigin) {
    if (auto it = CurrentOrigin->Qualifiers.find(qualifier);
        it != CurrentOrigin->Qualifiers.end())
      module = &it->second;
  } else if (auto it = ImportQualifiers.find(qualifier);
             it != ImportQualifiers.end()) {
    module = &it->second.Module;
  }
  if (!module)
    return false;
  error(loc, "'" + base + "' is private to module '" + *module + "'");
  return true;
}

bool Sema::hiddenFromTemplate(std::string_view name) const {
  if (!CurrentOrigin || name.starts_with(names::kHiddenQualPrefix))
    return false;
  const std::string_view head = name.substr(0, name.find(names::kQualSep));
  if (CurrentTypeParams && CurrentTypeParams->count(head))
    return false;
  if (OwnDeclNames.count(head))
    return true;
  for (size_t sep = name.find(names::kQualSep); sep != std::string_view::npos;
       sep = name.find(names::kQualSep, sep + 1)) {
    const std::string_view q = name.substr(0, sep);
    if (ImportQualifiers.count(q) || ClaimedImportQualifiers.count(q) ||
        FailedImportQualifiers.count(q))
      return true;
  }
  return false;
}

bool Sema::checkConstructible(const std::string &typeName,
                              const std::string &written,
                              const ast::MethodDecl *init, const char *verb,
                              ast::SourceLocation loc) {
  if (!init || !init->isModulePrivateInit())
    return true;
  // This module's own type is constructed anywhere in the module.
  auto origin = ImportedTypeOrigins.find(typeName);
  if (origin == ImportedTypeOrigins.end())
    return true;
  // Another module's template instantiated here runs that module's code.
  if (CurrentOrigin && CurrentOrigin->Module == origin->second)
    return true;
  error(loc, "'" + displayName(written) + "' cannot be " + verb +
                 " here: its initializer '" + names::kMethodInitModulePrivate +
                 "' is private to module '" + origin->second + "'");
  return false;
}

bool Sema::isModuleOwnName(const std::string &name) const {
  // A type's canonical name by the name its module writes.
  const std::string base = baseName(shortTypeName(name));
  const size_t sep = base.find(names::kQualSep);
  return names::isModulePrivateName(
      sep == std::string::npos ? base : base.substr(0, sep));
}

bool Sema::isPublicFunction(const std::string &name) const {
  if (isModuleOwnName(name))
    return false;
  // The last segment outside any type arguments (`Box<lib::X>::make`).
  const std::string shown = shortTypeName(name);
  size_t depth = 0, at = std::string::npos;
  for (size_t i = 0; i < shown.size(); ++i) {
    if (shown[i] == '<')
      ++depth;
    else if (shown[i] == '>' && depth)
      --depth;
    else if (!depth && shown.compare(i, 2, names::kQualSep) == 0)
      at = i + 2;
  }
  return at == std::string::npos ||
         !names::isPrivateName(baseName(shown.substr(at)));
}

bool Sema::rejectTopLevelTypePrivate(ast::TranslationUnit *tu) {
  bool ok = true;
  auto check = [&](const std::string &declared, const char *kind,
                   ast::SourceLocation loc) {
    // A type of the module's own by the name the module writes.
    const std::string name = shortTypeName(declared);
    // `P::make` names a member of whatever `P` names: a type cannot have
    // the name of an import's qualifier.
    std::string module;
    if (auto q = ImportQualifiers.find(name); q != ImportQualifiers.end())
      module = q->second.Module;
    else if (auto c = ClaimedImportQualifiers.find(name);
             c != ClaimedImportQualifiers.end())
      module = c->second;
    if (!module.empty()) {
      std::string msg = kind;
      msg += " '";
      msg += name;
      msg += "': '";
      msg += name;
      msg += "' is the qualifier of module '";
      msg += module;
      msg += "' here, so '";
      msg += name;
      msg += "::...' could name either; rename the ";
      msg += kind;
      msg += " or import the module as another name";
      error(loc, msg);
      // Its `impl` blocks and uses are follow-ons.
      ErroneousNames.insert(declared);
      ErroneousNames.insert(name);
      ok = false;
      return;
    }
    if (!names::isTypePrivateName(name))
      return;
    error(loc, std::string(kind) + " '" + name +
                   "': the '__' prefix makes a member private to its class "
                   "or struct; a module's own " +
                   kind + " is spelled '" + name.substr(1) + "'");
    ok = false;
  };
  auto checkFunction = [&](const ast::FuncDecl *fn) {
    // `___init__` is a class's or a struct's initializer, not a function.
    if (fn->isModulePrivateInit()) {
      error(fn->getLocation(),
            std::string("'") + names::kMethodInitModulePrivate +
                "' is the initializer of a class or a struct, private to its "
                "module; it goes in an 'impl' block");
      ok = false;
      return;
    }
    // `__super__(...)` is the call of a superclass's constructor, which no
    // function of the name could be.
    if (fn->getName() == names::kMethodSuper) {
      error(fn->getLocation(),
            "'__super__' is reserved for the call of a superclass's "
            "constructor and cannot be declared as a function");
      ok = false;
      return;
    }
    check(fn->getName(), "function", fn->getLocation());
  };
  for (auto *fn : tu->getFuncDecls())
    checkFunction(fn);
  for (auto *fn : tu->getGenericFuncDecls())
    checkFunction(fn);
  for (auto *cd : tu->getClassDecls())
    check(cd->getName(), "class", cd->getLocation());
  for (auto *cd : tu->getGenericClassDecls())
    check(cd->getName(), "class", cd->getLocation());
  for (auto *sd : tu->getStructDecls())
    check(sd->getName(), "struct", sd->getLocation());
  for (auto *sd : tu->getGenericStructDecls())
    check(sd->getName(), "struct", sd->getLocation());
  // A variant and its fields are as visible as the enum: an underscore on
  // one marks nothing, so it is warned about.  A variant has no location of
  // its own, so its warning is at the enum.
  auto warnVariants = [&](const ast::EnumDecl *ed) {
    const std::string en = shortTypeName(ed->getName());
    for (size_t i = 0; i < ed->getNumVariants(); ++i) {
      const std::string &v = *ed->getVariants()[i];
      if (names::isPrivateName(v)) {
        std::string msg = "a leading underscore does not make variant '";
        msg += v;
        msg += "' of enum '";
        msg += en;
        msg += "' private: a variant is as visible as its enum";
        warning(ed->getLocation(), msg);
      }
      for (const ast::VarDecl *f : ed->getPayload(i)) {
        // (`__walk` is reserved, which says enough: populateStructType.)
        if (!names::isPrivateName(f->getName()) ||
            names::compilerMemberRole(f->getName()))
          continue;
        std::string msg = "a leading underscore does not make field '";
        msg += f->getName();
        msg += "' of variant '";
        msg += en;
        msg += "::";
        msg += v;
        msg += "' private: a variant's fields are as visible as its enum";
        warning(f->getLocation(), msg);
      }
    }
  };
  for (auto *ed : tu->getEnumDecls()) {
    check(ed->getName(), "enum", ed->getLocation());
    warnVariants(ed);
  }
  for (auto *ed : tu->getGenericEnumDecls()) {
    check(ed->getName(), "enum", ed->getLocation());
    warnVariants(ed);
  }
  for (auto *td : tu->getTraitDecls())
    check(td->getName(), "trait", td->getLocation());
  return ok;
}

} // namespace sema
} // namespace paykan
