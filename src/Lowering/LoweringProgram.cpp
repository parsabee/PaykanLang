// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// AST -> PIR lowering: the program driver.  Imports are lowered before their
// importer (each module once; one the resolver loaded from a `.pkm` is
// decoded instead), and the importer declares what it uses from them as
// `extern ... module "<name>"`.  Modules are named by their canonical
// module name (ModuleName.h), never by a file path, so the PIR -- and every
// backend's output -- is the same wherever the sources live (#102).

#include "LoweringInternal.h"
#include "ModuleName.h"
#include "Names.h"
#include "paykan/lowering/Lowering.h"
#include "paykan/modules/ModuleCode.h"
#include "paykan/pir/Verifier.h"

#include <string_view>
#include <variant>

namespace paykan::lowering {

using namespace names;

const sema::SemaContext *
ProgramLowering::lookupImportContext(const std::string &canonical) {
  if (!Indexed) {
    Indexed = true;
    // Depth-first over the SemaContext tree; the first context seen for a
    // module wins (there is normally exactly one).
    std::vector<const sema::SemaContext *> work{&Top};
    while (!work.empty()) {
      const auto *ctx = work.back();
      work.pop_back();
      for (auto &[name, child] : ctx->ImportedContexts) {
        if (!child)
          continue;
        if (Contexts.try_emplace(std::string(name), child.get()).second)
          work.push_back(child.get());
      }
    }
  }
  auto it = Contexts.find(canonical);
  return it == Contexts.end() ? nullptr : it->second;
}

void ProgramLowering::warn(const sema::SemaContext::SourceFile &file,
                           ast::SourceLocation loc, const std::string &msg) {
  if (!Warned.insert({file.Name, loc.getLineStart(), loc.getColumnStart()})
           .second)
    return;
  Warnings.setSourceInfo(file.Name, file.Lines);
  Warnings.warning(loc, msg);
}

const pir::Module *ProgramLowering::hiddenOrigin(const std::string &name,
                                                 std::string &symbol) const {
  const std::string_view prefix(kHiddenQualPrefix);
  if (!name.starts_with(prefix))
    return nullptr;
  // From the right, but not into the type arguments (`$m::f<lib::x::T>`).
  for (size_t sep = name.rfind(kQualSep, name.find('<'));
       sep != std::string::npos && sep > prefix.size();
       sep = name.rfind(kQualSep, sep - 1)) {
    auto it = ByCanonical.find(name.substr(prefix.size(), sep - prefix.size()));
    if (it == ByCanonical.end() || !it->second)
      continue;
    symbol = name.substr(sep + std::string_view(kQualSep).size());
    return it->second;
  }
  return nullptr;
}

std::string ProgramLowering::claimName(const std::string &name) {
  std::string unique = name;
  for (unsigned n = 2; !UsedNames.insert(unique).second; ++n)
    unique = name + kNameSep + std::to_string(n);
  return unique;
}

pir::Module *ProgramLowering::lowerImport(const std::string &name) {
  if (auto it = ByCanonical.find(name); it != ByCanonical.end())
    return it->second;
  // Reserve the registry slot first: Sema rejects import cycles, but a
  // cycle that slipped through must not recurse forever.
  ByCanonical[name] = nullptr;
  if (Resolver && Resolver->isLoaded(name)) {
    // A module loaded from a `.pkm`: its dependencies first (they are in
    // the program whether they were loaded or built), then its own CODE,
    // which the resolver decoded and verified when it loaded the file
    // (docs/design/pkm.md §8.4).  The decoded module carries the
    // canonical name; a clash with a module already named so would be two
    // modules of one identity.
    for (const std::string &dep : Resolver->dependencies(name))
      if (!lowerImport(dep))
        return nullptr;
    StatusOr<pir::Module> mod = Resolver->loadCode(name);
    if (!mod) {
      Errs << "error: " << mod.status().message() << "\n";
      return nullptr;
    }
    if (!UsedNames.insert((*mod).Name).second) {
      Errs << "internal compiler error: two modules named '" << (*mod).Name
           << "'\n";
      return nullptr;
    }
    Modules.push_back(std::move(*mod));
    pir::Module &m = Modules.back();
    for (const pir::Class &cls : m.Classes)
      if (m.defines(cls))
        ClassOrigins.try_emplace(cls.Name, m.Name);
    // A struct has no PIR item: its methods and constructor are the module's
    // functions `S.m` and `S`, so the struct `S` is defined where a
    // function `S.<name>` is (names::kNameSep cannot occur in a Paykan
    // identifier).
    for (const pir::Function &fn : m.Functions) {
      size_t sep = m.defines(fn) ? fn.Name.find(kNameSep) : std::string::npos;
      if (sep != std::string::npos && sep > 0)
        ClassOrigins.try_emplace(fn.Name.substr(0, sep), m.Name);
    }
    ByCanonical[name] = &m;
    ByName[m.Name] = &m;
    ImportsOf[name] = Resolver->dependencies(name);
    return &m;
  }
  const sema::SemaContext *modCtx = lookupImportContext(name);
  if (!modCtx || !modCtx->Root)
    return nullptr;
  // One module per canonical name.  claimName() keeps the main module's
  // name apart should an import share it.
  ModuleLowering ml(*this, *modCtx, claimName(name), name);
  if (!ml.run(modCtx->Root))
    return nullptr; // its importer reports it

  Modules.push_back(ml.takeModule());
  // A module built from source whose code a module file holds is what its
  // file will hold, before an importer is lowered against it: an importer
  // then emits what the file drops (a copy's method its module does not
  // call) as it does when the module comes from its file, so a program and
  // its cache entries are the same whether the module was built in this
  // run, read from the cache or not cached at all.
  if (Resolver && Resolver->isBuiltModule(name))
    if (const pkm::Interface *iface = Resolver->builtInterface(name))
      modules::trimModuleCode(Modules.back(), *iface);
  ByCanonical[name] = &Modules.back();
  ByName[Modules.back().Name] = &Modules.back();
  return &Modules.back();
}

bool ModuleLowering::processImports(ast::TranslationUnit *tu) {
  // Record where this module's own classes and structs live before anything
  // references them (instantiations count as local declarations).
  for (auto *cls : tu->getClassDecls()) {
    PL.ClassOrigins.try_emplace(cls->getName(), Mod.Name);
    OwnTypes.insert(cls->getName());
  }
  for (auto *sd : tu->getStructDecls()) {
    PL.ClassOrigins.try_emplace(sd->getName(), Mod.Name);
    OwnTypes.insert(sd->getName());
  }
  // An enum with methods is a struct as far as a caller is concerned: its
  // methods are the module's functions `E.m` (#578).
  for (auto *ed : tu->getEnumDecls()) {
    PL.ClassOrigins.try_emplace(ed->getName(), Mod.Name);
    OwnTypes.insert(ed->getName());
  }

  // The imported modules come first, by name, as a module loaded from its
  // file has its dependencies (ModuleResolver::built sorts them): the
  // program's modules are in one order whether each was built from source
  // in this run or read from its file.
  std::vector<std::string> byName;
  for (auto *imp : tu->getImports())
    for (auto &m : imp->getModules())
      byName.push_back(module_name::canonicalImportName(imp->modulePath(m),
                                                        imp->isSystem()));
  std::sort(byName.begin(), byName.end());
  byName.erase(std::unique(byName.begin(), byName.end()), byName.end());
  for (const std::string &canonical : byName)
    if (!PL.lowerImport(canonical)) {
      // Nothing of this module can be lowered without it.
      reportInternalError("lowering failed for imported module '" + canonical +
                          "'");
      return false;
    }

  for (auto *imp : tu->getImports()) {
    for (auto &m : imp->getModules()) {
      std::string modulePath = imp->modulePath(m);
      const std::string &qualifier = m.qualifier();
      std::string canonical =
          module_name::canonicalImportName(modulePath, imp->isSystem());
      DirectImports.push_back(canonical);
      pir::Module *defMod = PL.lowerImport(canonical);
      if (!defMod) {
        // Nothing of this module can be lowered without it.
        reportInternalError("lowering failed for imported module '" +
                            canonical + "'");
        return false;
      }
      // Every function the module defines is reachable under this import
      // site's qualifier and under the full module path.
      // A function named after a type of the module (its constructor, a
      // `static fn`) is named by the type's canonical name there
      // (`$lib::tree::Node`), and qualified here by the name the module
      // writes (`tree::Node`).
      const std::string ownHead =
          std::string(kHiddenQualPrefix) + canonical + kQualSep;
      for (const auto &fn : defMod->Functions) {
        if (!defMod->defines(fn))
          continue;
        const std::string written = fn.Name.starts_with(ownHead)
                                        ? fn.Name.substr(ownHead.size())
                                        : fn.Name;
        // An aliased import's full path yields to another module's
        // function of the name (`lib::Node::mk`, a `static fn` of module
        // `lib`'s type), whichever import comes first, as Sema's does
        // (#529); two that do not were reported where they are used.
        auto bind = [&](const std::string &head, bool yields) {
          std::string key = head;
          key.append(kQualSep).append(written);
          if (yields)
            ImportedFunctions.try_emplace(key,
                                          ImportedFn{defMod->Name, fn.Name});
          else
            ImportedFunctions[key] = {defMod->Name, fn.Name};
        };
        bind(qualifier, false);
        if (qualifier != modulePath)
          bind(modulePath, !imp->isSystem() && !m.Alias->empty());
      }
    }
  }

  if (!Canonical.empty())
    PL.ImportsOf[Canonical] = DirectImports;

  // Instantiations of other modules' templates: every module that uses one
  // lowers its own copy, so its PIR is the same in every program (and its
  // CODE can be cached); shareInstantiations keeps one per program.  The
  // origins record the first copy for a use that is not one of this
  // module's (noteExternUse).
  for (auto *cls : SemaCtx.ForeignClasses) {
    PL.ClassOrigins.try_emplace(cls->getName(), Mod.Name);
    OwnTypes.insert(cls->getName());
    PL.ForeignInstantiations.insert(cls->getName());
    ForeignClasses.push_back(cls);
  }
  for (auto *fn : SemaCtx.ForeignFunctions) {
    PL.FuncOrigins.try_emplace(fn->getName(), Mod.Name);
    PL.ForeignInstantiations.insert(fn->getName());
    ForeignFuncs.push_back(fn);
  }
  for (auto *sd : SemaCtx.ForeignStructs) {
    PL.ClassOrigins.try_emplace(sd->getName(), Mod.Name);
    OwnTypes.insert(sd->getName());
    PL.ForeignInstantiations.insert(sd->getName());
    ForeignStructs.push_back(sd);
  }
  for (auto *ed : SemaCtx.ForeignEnums) {
    PL.ClassOrigins.try_emplace(ed->getName(), Mod.Name);
    OwnTypes.insert(ed->getName());
    PL.ForeignInstantiations.insert(ed->getName());
    ForeignEnums.push_back(ed);
  }
  return true;
}

// -- One copy of each instantiation per program

void ModuleLowering::markShared() {
  for (pir::Class &c : Classes_)
    c.Shared = c.Name.find('<') != std::string::npos;
  auto shared = [&](const std::string &name) {
    const std::string owner(ownerTypeName(name));
    // An instantiation of a generic method or `static fn` (#353) carries
    // its own type arguments after its owner (`Point.scaled<int>`,
    // `Point::make<int>`): every module that asks for it makes it.
    const bool member = owner.size() < name.size() &&
                        name.find('<', owner.size()) != std::string::npos;
    return (name.starts_with(kHiddenQualPrefix) &&
            name.find('<') != std::string::npos) ||
           (owner.find('<') != std::string::npos && OwnTypes.count(owner)) ||
           member || DroppedCopyFunctions.count(name);
  };
  for (pir::Function &f : Funcs) {
    if (f.IsExtern)
      continue; // an extern is as shared as its definition (declareExternFrom)
    // The task an `async fn` runs as goes with the function that starts it
    // (emitAsyncStart): both are kept as code, or neither.
    const std::string_view task(names::kAsyncTaskSuffix);
    f.Shared = shared(f.Name) ||
               (f.Name.ends_with(task) &&
                shared(f.Name.substr(0, f.Name.size() - task.size())));
  }
}

void shareInstantiations(pir::Program &program) {
  // Who keeps each shared class and function: the first module that
  // defines it, imports first (the order they were lowered in), the main
  // module last.  Each symbol has its own keeper: a module keeps only the
  // part of an instantiation it uses (a constructor without the class), and
  // shared items link by a name of their own, so the parts need not be kept
  // together.
  std::vector<pir::Module *> order;
  for (size_t i = 1; i < program.Modules.size(); ++i)
    order.push_back(&program.Modules[i]);
  if (!program.Modules.empty())
    order.push_back(&program.Modules.front());
  std::unordered_map<std::string, const pir::Module *> classKeeper, fnKeeper;
  for (const pir::Module *m : order) {
    for (const pir::Class &c : m->Classes)
      if (c.Shared && !c.IsExtern)
        classKeeper.try_emplace(c.Name, m);
    for (const pir::Function &f : m->Functions)
      if (f.Shared && !f.IsExtern)
        fnKeeper.try_emplace(f.Name, m);
  }
  if (classKeeper.empty() && fnKeeper.empty())
    return;
  auto keeper = [](const auto &map, const std::string &name) {
    auto it = map.find(name);
    return it == map.end() ? nullptr : it->second;
  };

  for (pir::Module *m : order) {
    // A vcall names the class whose vtable it reads; once that class is an
    // extern (whose vtable is not described) it carries the slot's
    // signature instead, as a vcall on an imported class does.
    std::unordered_map<std::string, std::vector<pir::VTableEntry>> vtables;
    for (pir::Class &c : m->Classes) {
      const pir::Module *k = c.Shared ? keeper(classKeeper, c.Name) : nullptr;
      if (!k || k == m)
        continue;
      if (!c.IsExtern)
        vtables[c.Name] = std::move(c.VTable);
      c.IsExtern = true;
      c.Module = k->Name;
      c.VTable.clear();
    }
    for (pir::Function &f : m->Functions) {
      const pir::Module *k =
          f.Shared ? keeper(fnKeeper, f.linkName()) : nullptr;
      if (!k || k == m)
        continue;
      if (f.IsExtern) {
        f.Module = k->Name;
        continue;
      }
      f.IsExtern = true;
      f.Module = k->Name;
      f.Symbol.clear();
      f.Params.clear();
      f.Locals.clear();
      f.Body = pir::Block();
      f.NextValueId = 1;
    }
    if (vtables.empty())
      continue;
    std::function<void(pir::Block &)> visit = [&](pir::Block &b) {
      for (pir::Stmt &s : b.Stmts) {
        if (auto *in = std::get_if<pir::Instr>(&s)) {
          if (in->Op != pir::Opcode::VCall || in->ClassName.empty())
            continue;
          auto it = vtables.find(in->ClassName);
          if (it == vtables.end() || in->Slot >= it->second.size())
            continue;
          in->Sig = it->second[in->Slot].Sig;
          in->ClassName.clear();
        } else if (auto *i = std::get_if<pir::If>(&s)) {
          visit(*i->Then);
          if (i->Else)
            visit(*i->Else);
        } else if (auto *w = std::get_if<pir::While>(&s)) {
          visit(*w->CondBlock);
          visit(*w->Body);
        } else if (auto *sw = std::get_if<pir::Switch>(&s)) {
          for (auto &c : sw->Cases)
            visit(*c.Body);
          if (sw->Default)
            visit(*sw->Default);
        }
      }
    };
    for (pir::Function &f : m->Functions)
      if (!f.IsExtern)
        visit(f.Body);
  }
}

bool checkNativeSymbols(const pir::Program &program, std::ostream &errs) {
  const std::vector<pir::CSymbolClash> clashes = pir::cSymbolClashes(program);
  for (const pir::CSymbolClash &c : clashes) {
    const bool firstNative = pir::isNativeName(c.First->Name);
    const bool otherNative = pir::isNativeName(c.Other->Name);
    if (firstNative && otherNative)
      errs << "error: native functions of modules '" << c.FirstModule->Name
           << "' and '" << c.OtherModule->Name << "' bind C symbol '"
           << c.Symbol << "' with different signatures\n";
    else if (firstNative || otherNative)
      errs << "error: a native function of module '"
           << (firstNative ? c.FirstModule : c.OtherModule)->Name
           << "' binds C symbol '" << c.Symbol
           << "', a function of the runtime, with a different signature\n";
    else
      errs << "internal compiler error: modules '" << c.FirstModule->Name
           << "' and '" << c.OtherModule->Name << "' declare runtime function '"
           << c.Symbol << "' with different signatures\n";
  }
  return clashes.empty();
}

bool lowerProgram(const sema::SemaContext &ctx, ast::TranslationUnit *tu,
                  const std::string &mainName, const std::string &projectRoot,
                  pir::Program &out, std::ostream &errs,
                  modules::ModuleResolver *resolver, Copies copies,
                  World world) {
  if (!resolver)
    resolver = ctx.Resolver.get(); // the one Sema made
  ProgramLowering pl(ctx, projectRoot, errs, resolver);
  pl.MainWorld = world;
  // The main module is lowered last (its imports first) but listed first.
  ModuleLowering ml(pl, ctx, pl.claimName(mainName));
  bool ok = ml.run(tu);
  pir::Module mainMod = ml.takeModule();
  out.Modules.clear();
  out.Modules.push_back(std::move(mainMod));
  for (auto &m : pl.Modules)
    out.Modules.push_back(std::move(m));
  if (copies == Copies::Shared)
    shareInstantiations(out);
  return ok;
}

} // namespace paykan::lowering
