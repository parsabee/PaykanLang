// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Semantic analysis: struct declarations and their method bodies
// (docs/language/11-structs.md).  A struct is a value type with named,
// mutable fields and the methods of its `impl` blocks, which are called
// directly: it has no vtable, no superclass and no subclasses.  Its type is
// an ast::StructType, which is a TupleType of its field types by its name,
// so the lowering treats it as a tuple; Sema keeps it nominal.
//
// A struct's declaration goes through the phases a class's does, in step
// with the classes: its name and a stub come first (declareStructs), so a
// class field or a signature can name it; its fields, `impl` methods,
// `__init__` and constructor function come after the classes
// (populateStructs), so a field can name a class; its method bodies last
// (checkStructBodies), when every function of the module is declared.

#include "ASTClone.h"
#include "Names.h"
#include "Sema.h"
#include "SemaInternal.h"

#include <algorithm>
#include <functional>
#include <utility>

namespace paykan {
namespace sema {

const char *Sema::typeKindWord(const ast::Type *ty) {
  if (ast::isa<ast::StructType>(ty))
    return "struct";
  if (ast::isa<ast::EnumType>(ty))
    return "enum";
  return "class";
}

ast::Type *Sema::asValueType(ast::Type *ty) {
  return ty && (ast::isa<ast::StructType>(ty) || ast::isa<ast::EnumType>(ty))
             ? ty
             : nullptr;
}

std::string Sema::typeKindPhrase(const ast::Type *ty) {
  const char *word = typeKindWord(ty);
  return (*word == 'e' ? "an " : "a ") + std::string(word);
}

ast::MethodDecl *Sema::methodOf(ast::Type *ty, const std::string &name) {
  // A class's own search walks up its chain; every other named type has its
  // method table and nothing else.
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty))
    return ct->findMethod(name);
  const ast::MethodTable *mt = ty ? ty->methods() : nullptr;
  return mt ? mt->find(name) : nullptr;
}

bool Sema::declareStructs(ast::TranslationUnit *tu) {
  bool ok = true;
  // A generic struct is a template (registerGenericTemplates): it is
  // instantiated where it is used, never registered as a type itself.
  // A struct whose name is taken is dropped (its name keeps resolving to
  // whatever owns it, and the calls by it are follow-ons); every other one
  // is registered as a stub, fields to come.
  StringSet seen;
  for (auto *sd : tu->getStructDecls()) {
    const std::string &name = sd->getName();
    if (!seen.insert(name).second) {
      error(sd->getLocation(), "redefinition of struct '" + name + "'");
      ok = false;
      continue;
    }
    if (!checkDeclNameAvailable(name, sd->getLocation(), DeclKind::Struct)) {
      ErroneousNames.insert(name);
      ok = false;
      continue;
    }
    Ctx.registerStructType(name, sd->getLocation());
    DeclaredStructs.push_back(sd);
  }
  return ok;
}

namespace {

/// The names of the structs a value of the annotation @p ty holds in place:
/// a struct named outright, as an element of a tuple or a fixed-size array,
/// as the value of an optional (`P?` holds its P in place; a slice, a class
/// and a type argument hold nothing in place), or as a result's success or
/// error (`int ! P`).  An enum holds the structs of its variants' fields
/// (@p enumPayloads).  @p ty is a parser annotation: a struct or an enum is
/// a ClassType stub.
void heldStructNames(const ast::Type *ty, const StringSet &structs,
                     const StringMap<std::vector<std::string>> &enumPayloads,
                     std::vector<std::string> &out) {
  const auto held = [&](const ast::Type *part) {
    heldStructNames(part, structs, enumPayloads, out);
  };
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(ty)) {
    if (structs.count(ct->getName()))
      out.push_back(ct->getName());
    if (auto it = enumPayloads.find(ct->getName()); it != enumPayloads.end())
      out.insert(out.end(), it->second.begin(), it->second.end());
  } else if (const auto *st = ast::dyn_cast<ast::StructType>(ty)) {
    out.push_back(st->getName());
  } else if (const auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    for (const ast::Type *e : tt->getElementTypes())
      held(e);
  } else if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty)) {
    held(ft->getElementType());
  } else if (const auto *ot = ast::dyn_cast<ast::OptionalType>(ty)) {
    held(ot->getInnerType());
  } else if (const auto *rt = ast::dyn_cast<ast::FallibleType>(ty)) {
    held(rt->getSuccessType());
    for (const ast::Type *e : rt->getErrorTypes())
      held(e);
  } else if (const auto *es = ast::dyn_cast<ast::ErrorSetType>(ty)) {
    for (const ast::Type *m : es->getMembers())
      held(m);
  }
}

} // namespace

// static
std::string Sema::describeStruct(const ast::StructType *st) {
  if (const ast::EnumType *et = st->getVariantEnum())
    return "variant '" + *et->getVariants()[st->getVariantIndex()] +
           "' of enum '" + et->getName() + "'";
  return "struct '" + st->getName() + "'";
}

bool Sema::populateStructs() {
  bool ok = true;
  StringMap<ast::StructDecl *> byName;
  StringSet names;
  // A field's annotation names a type of the module's own as the module
  // writes it (`S`, for `$lib::S`: qualifyOwnTypes), so it is found by
  // that name too, and so is an enum's variants' fields.
  StringMap<std::vector<std::string>> payloads = EnumPayloadStructs;
  for (const auto &[name, held] : EnumPayloadStructs)
    if (isOwnTypeName(name))
      payloads.try_emplace(shortTypeName(name), held);
  for (auto *sd : DeclaredStructs) {
    byName[sd->getName()] = sd;
    names.insert(sd->getName());
    if (isOwnTypeName(sd->getName())) {
      byName.try_emplace(shortTypeName(sd->getName()), sd);
      names.insert(shortTypeName(sd->getName()));
    }
  }
  // The structs in an order where every struct a field holds in place comes
  // first, so its size is known when the holder's is computed.  A struct
  // that holds itself, through other structs or not, has no size: it is
  // reported once, where the cycle closes, and left without fields.
  StringMap<uint8_t> color; // 0 = white, 1 = in progress, 2 = done
  std::vector<std::string> path;
  StringSet reported;
  std::function<void(ast::StructDecl *)> visit = [&](ast::StructDecl *sd) {
    const std::string &name = sd->getName();
    if (color[name] == 2)
      return;
    if (color[name] == 1) {
      // Another edge back to a struct reported already (`a: S; b: S;`, or
      // `(S, S)`, or a second variant holding the enum) adds nothing.
      if (!reported.insert(name).second)
        return;
      // The edge that closes the cycle: path holds the structs from the
      // first visit of `name` to the holder.
      size_t start = path.size();
      while (start > 0 && path[start - 1] != name)
        --start;
      std::string through;
      for (size_t i = start; i < path.size(); ++i) {
        if (!through.empty())
          through += ", ";
        through += "'";
        through += path[i];
        through += "'";
      }
      const ast::StructType *st = Ctx.lookupStructType(name);
      if (const ast::EnumType *et = st->getVariantEnum())
        // A variant's fields that hold the enum, directly or through
        // structs: `enum L { Nil, Cons(tail: L) }`.
        error(sd->getLocation(),
              "enum '" + et->getName() + "' contains itself: variant '" +
                  *et->getVariants()[st->getVariantIndex()] + "'" +
                  (through.empty()
                       ? std::string(" holds an '" + et->getName() + "'")
                       : " holds it through " + through) +
                  "; an enum is held in place, so its variants cannot hold "
                  "it (hold it in a class instead)");
      else
        error(sd->getLocation(),
              "struct '" + name + "' contains itself" +
                  (through.empty()
                       ? std::string(": a field holds a '" + name + "'")
                       : " (through " + through + ")") +
                  "; a struct is held in place, so it cannot hold one of "
                  "its own (hold it in a class instead)");
      ErroneousClasses.insert(name);
      ok = false;
      return;
    }
    color[name] = 1;
    path.push_back(name);
    for (auto *field : sd->getFields()) {
      std::vector<std::string> held;
      heldStructNames(field->getType(), names, payloads, held);
      for (const std::string &h : held)
        if (auto it = byName.find(h); it != byName.end())
          visit(it->second);
    }
    path.pop_back();
    color[name] = 2;
    SortedStructs.push_back(sd);
  };
  for (auto *sd : DeclaredStructs)
    visit(sd);

  for (auto *sd : SortedStructs) {
    auto *st = Ctx.lookupStructType(sd->getName());
    assert(st && "StructType stub must exist after declareStructs");
    if (ErroneousClasses.count(sd->getName()))
      continue; // it contains itself: reported, no fields
    if (!populateStructType(sd, st)) {
      ok = false;
      ErroneousClasses.insert(sd->getName());
      continue;
    }
    if (!st->getVariantEnum()) // a variant's fields: `E::V(1)` is the enum
      declareConstructor(sd, st);
  }
  return ok;
}

bool Sema::populateStructType(ast::StructDecl *sd, ast::StructType *st) {
  bool ok = true;
  const std::string &name = sd->getName();
  const std::string what = describeStruct(st);
  // An instantiation's field names are its template's (a generic struct's,
  // or a generic enum's for a variant's fields), checked there.
  const ast::Decl *tmpl = nullptr;
  if (const StructInstantiationInfo *info = structInstantiationInfo(st))
    tmpl = info->Template;
  else if (ast::EnumType *et = st->getVariantEnum())
    if (const EnumInstantiationInfo *info = enumInstantiationInfo(et))
      tmpl = info->Template;
  tmpl = localTemplate(tmpl);
  if (tmpl)
    checkTemplateFieldNames(tmpl);
  StringSet fieldNames;
  bool selfHeld = false; // a field holding the struct was reported
  for (auto *field : sd->getFields()) {
    const TypeContext context({"field '", field->getName(), "' in ", what});
    // What it writes with a type parameter (Sema::typeIsParam).
    noteFieldWritten(sd->getName(), field, tmpl != nullptr);
    if (!fieldNames.insert(field->getName()).second) {
      error(field->getLocation(),
            "duplicate field '" + field->getName() + "' in " + what);
      ok = false;
      continue;
    }
    // Checked here, whether or not the struct writes its `__init__` (a
    // variant's fields too, which have none).
    if (tmpl && isTypeNameForVariable(field->getName())) {
      ++SuppressedFollowOns; // reported at the template
      ok = false;
      continue;
    }
    if (!tmpl &&
        (!checkBinderName(field->getName(), field->getLocation(),
                          /*binds=*/false, "a field name") ||
         !checkNotCompilerMember(field->getName(), field->getLocation(), st))) {
      ok = false;
      continue;
    }
    if (tmpl && names::compilerMemberRole(field->getName())) {
      ++SuppressedFollowOns; // reported at the template
      ok = false;
      continue;
    }
    // Resolved as a class field is (so a fixed-size array parses), then
    // the array is reported: a struct cannot hold one yet, like a tuple.
    FixedArrayAllowed = true;
    NoArrayHolder =
        st->getVariantEnum() ? "a variant's field" : "a struct field";
    const SlotType slot =
        resolveValueSlot(field->getType(), field->getLocation(), context);
    auto *fty = slot.Ty;
    if (!fty) {
      ok = false;
      continue;
    }
    const ast::Qualifier fieldQual = slot.Qual; // the prototype
    // (A cell field is allowed: the cell is move-only, so the struct holding
    // it is too, and no copy of the struct shares it.)
    if (holdsFixedArray(fty)) {
      error(field->getLocation(),
            context.str() + " has type '" + typeName(fty) +
                (st->getVariantEnum()
                     ? "': a variant's field cannot be a fixed-size array yet"
                     : "': a struct field cannot be a fixed-size array yet"));
      ok = false;
      continue;
    }
    // A struct it holds in place was populated first (populateStructs);
    // one that failed is reported with its declaration.
    if (auto *held = ast::dyn_cast<ast::StructType>(fty);
        held && ErroneousClasses.count(held->getName())) {
      ++SuppressedFollowOns;
      ok = false;
      continue;
    }
    // A struct held in place cannot hold itself.  The module's own structs
    // are ordered so that a cycle is found before any of them is populated
    // (populateStructs); an instantiation's fields are resolved as they
    // come (its own instantiation resolving to the stub), so the field is
    // checked here, and left out, so that no type holds itself.  As there,
    // the struct (a variant) is reported once, whatever the number of its
    // fields that hold it.
    if (holdsStruct(fty, st)) {
      ok = false;
      if (std::exchange(selfHeld, true)) {
        ++SuppressedFollowOns;
        continue;
      }
      std::string msg;
      if (const ast::EnumType *et = st->getVariantEnum()) {
        msg = "enum '";
        msg += et->getName();
        msg += "' contains itself: variant '";
        msg += *et->getVariants()[st->getVariantIndex()];
        msg += "' holds it in field '";
        msg += field->getName();
        msg += "'; an enum is held in place, so its variants cannot hold it "
               "(hold it in a class instead)";
      } else {
        msg = what;
        msg += " contains itself: field '";
        msg += field->getName();
        msg += "' holds a '";
        msg += name;
        msg += "'; a struct is held in place, so it cannot hold one of its "
               "own (hold it in a class instead)";
      }
      error(field->getLocation(), msg);
      continue;
    }
    field->setType(fty); // canonical write-back for the lowering
    st->addField(field->getName(), fty, fieldQual);
    if (!names::isPrivateName(field->getName()) &&
        !isModuleOwnName(sd->getName()) &&
        sd->getName().find('<') == std::string::npos &&
        !checkPublicSurface("field '" + field->getName() + "' of '" +
                                sd->getName() + "' is public but it",
                            "field", fty, field->getLocation()))
      ok = false;
  }
  if (st->getVariantEnum())
    return ok; // a variant's fields: no methods, no constructor
  if (!populateImplMethods(sd, st))
    ok = false;
  if (!st->findMethod(names::kMethodInit) && !declareDefaultInit(sd, st))
    ok = false;
  return ok;
}

bool Sema::checkValueSlotMethod(const ast::FuncDecl *fn,
                                const ast::ImplDecl *im,
                                const std::vector<ast::ImplDecl *> &impls,
                                ast::Type *owner) {
  const std::string &name = fn->getName();
  const char *trait = name == names::kMethodEquals     ? names::kTraitEquatable
                      : name == names::kMethodToString ? names::kTraitShowable
                                                       : nullptr;
  if (!trait)
    return true;
  // In the trait's block, or any block of a type whose list names it.
  auto gives = [&](const ast::ImplDecl *b) {
    return b->getTrait() && namesBuiltinTrait(b->getTrait()) &&
           traitAnnotationName(b->getTrait()) == trait;
  };
  if (gives(im) ||
      std::any_of(impls.begin(), impls.end(), [&](const ast::ImplDecl *b) {
        return b->isListEntry() && gives(b);
      }))
    return true;
  const std::string type = typeName(owner);
  std::string msg = "'";
  msg += name;
  msg += "' of ";
  msg += typeKindWord(owner);
  msg += " '" + type + "' is its ";
  msg += name == names::kMethodEquals ? "'=='" : "text";
  // The type as a block writes it: `Pair<A, B>` for an instance of the
  // template `struct Pair<A, B>`.
  std::string written = type;
  const std::string base = type.substr(0, type.find('<'));
  const std::vector<const std::string *> *params = nullptr;
  if (auto t = StructTemplates.find(base); t != StructTemplates.end())
    params = &t->second->getTypeParams();
  else if (auto e = EnumTemplates.find(base); e != EnumTemplates.end())
    params = &e->second->getTypeParams();
  if (params && base != type) {
    written = base;
    for (size_t i = 0; i < params->size(); ++i)
      written += (i ? ", " : "<") + *(*params)[i];
    written += ">";
  }
  msg += ": write it in an 'impl ";
  msg += trait;
  msg += " for " + written + "' block";
  error(fn->getLocation(), msg);
  return false;
}

bool Sema::populateImplMethods(ast::StructDecl *sd, ast::StructType *st,
                               const ast::ImplDecl *only) {
  auto it = ImplsByClass.find(sd->getName());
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
          of != ImplCopyOf.end() && !joinGenericMembers(st, of->second))
        ok = false;
  for (auto *im : impls)
    for (auto *fn : im->getMethods()) {
      if (only && im != only)
        break;
      if (fn->isStatic())
        continue; // the module's function `S::f` (checkImplDecls)
      if (rejectReservedDestroy(fn, st)) {
        ok = false;
        continue;
      }
      const std::string &name = fn->getName();
      if (name == names::kMethodDeinit && !checkDeinitDecl(fn, st)) {
        ok = false;
        continue;
      }
      // A generic method (#353) is a template of the struct: declared by
      // its instantiations, where it is called.
      if (!fn->getTypeParams().empty()) {
        if (std::string has;
            name == names::kMethodToString || name == names::kMethodEquals ||
            st->findMethod(name) || methodTemplateOwner(st, name, has)) {
          error(fn->getLocation(), "struct '" + sd->getName() +
                                       "' already has a method '" + name + "'");
          ok = false;
        } else if (!checkMethodTemplate(sd->getName(), fn, im)) {
          ok = false;
        } else {
          noteMethodTemplate(fn, im, nullptr);
          MethodTemplates[st->getName()][name] = MethodTemplate{fn, im};
        }
        continue;
      }
      if (std::string has;
          st->findMethod(name) || methodTemplateOwner(st, name, has)) {
        error(fn->getLocation(), "struct '" + sd->getName() +
                                     "' already has a method '" + name + "'");
        ok = false;
        continue;
      }
      // `toString` and `equals` are every struct's, by its fields (the
      // builtin `Showable` and `Equatable`): its own is its trait's.
      if (!checkValueSlotMethod(fn, im, impls, st)) {
        ok = false;
        continue;
      }
      std::optional<TypeParamScope> params;
      implTypeParamScope(params, fn);
      if (auto *md = declareMethod(fn, st, nullptr,
                                   name == names::kMethodInit ||
                                           name == names::kMethodDeinit
                                       ? ast::MethodDecl::None
                                       : ast::MethodDecl::Impl,
                                   ok)) {
        st->addMethod(md);
        sd->addMethod(fn); // checked and lowered with the struct
      } else {
        ok = false;
      }
    }
  return ok;
}

ast::FuncDecl *Sema::defaultInit(ast::StructType *st, ast::SourceLocation loc) {
  // `fn __init__(x: int, y: int) { self.x = x; self.y = y; }`
  std::vector<ast::Param> params;
  std::vector<ast::Stmt *> body;
  for (size_t i = 0; i < st->getNumFields(); ++i) {
    const std::string &interned = Ctx.intern(st->getFieldName(i));
    params.push_back({&interned, st->getElementType(i), ast::ParamMode::Value,
                      st->findFieldQualifier(st->getFieldName(i)), loc});
    // The field takes the parameter by `move` (the copy rule), but an
    // `atomic` handle, which copies into the cell's handle.  Not decided by
    // Copyable: a struct field's struct may not have its fields yet.
    ast::Expr *value = Ctx.make<ast::Identifier>(loc, interned);
    if (!ast::isa<ast::AtomicType>(st->getElementType(i)))
      value = Ctx.make<ast::UnaryExpr>(loc, ast::UnaryOpcode::Move, value);
    body.push_back(Ctx.make<ast::MemberAssignStmt>(
        loc, Ctx.make<ast::Identifier>(loc, Ctx.intern(names::kSelf)), interned,
        value));
  }
  return Ctx.make<ast::FuncDecl>(
      loc, Ctx.intern(names::kMethodInit), std::move(params), nullptr,
      Ctx.make<ast::CompoundStmt>(loc, std::move(body)));
}

bool Sema::declareDefaultInit(ast::StructDecl *sd, ast::StructType *st) {
  ast::FuncDecl *fn = defaultInit(st, sd->getLocation());
  bool ok = true;
  DeclaringDefaultInit = true; // its parameters are the fields, checked
  auto *md = declareMethod(fn, st, nullptr, ast::MethodDecl::None, ok);
  DeclaringDefaultInit = false;
  if (!md)
    return false;
  st->addMethod(md);
  sd->addMethod(fn); // checked and lowered like a written one
  DefaultInits[sd->getName()] = fn;
  return ok;
}

void Sema::declareConstructor(ast::StructDecl *sd, ast::StructType *st,
                              [[maybe_unused]] bool again) {
  auto *initDecl = st->findMethod(names::kMethodInit);
  std::vector<ast::Type *> ctorParams;
  if (initDecl)
    ctorParams = initDecl->getParamTypes();
  // The struct's name was checked to be free of any function but the
  // struct's own constructor, declared again.
  assert((again || !lookupFunction(sd->getName())) &&
         "constructor would overwrite a registered function");
  declareFunction(sd->getName(), st, ctorParams);
  if (initDecl) {
    FunctionTable[sd->getName()].Modes = initDecl->getParamModes();
    FunctionTable[sd->getName()].ParamQuals = initDecl->getParamQuals();
  }
}

// -- Generic structs

// static
bool Sema::holdsStruct(const ast::Type *ty, const ast::StructType *target) {
  std::unordered_set<const ast::Type *> seen;
  return holdsStruct(ty, target, seen);
}

// static
bool Sema::holdsStruct(const ast::Type *ty, const ast::StructType *target,
                       std::unordered_set<const ast::Type *> &seen) {
  if (ty == target)
    return true;
  if (const auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    if (!seen.insert(tt).second)
      return false; // looked into by another path
    for (const ast::Type *e : tt->getElementTypes())
      if (holdsStruct(e, target, seen))
        return true;
    return false;
  }
  if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty))
    return holdsStruct(ft->getElementType(), target, seen);
  // An optional struct or tuple holds its value in place.
  if (const auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return holdsStruct(ot->getInnerType(), target, seen);
  // A result holds its success and its errors in place, a set value its
  // members.
  if (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::ErrorSetType>(ty)) {
    if (!seen.insert(ty).second)
      return false; // looked into by another path
    const auto *ft = ast::dyn_cast<ast::FallibleType>(ty);
    if (ft && holdsStruct(ft->getSuccessType(), target, seen))
      return true;
    for (const ast::Type *m :
         ft ? ft->getErrorTypes()
            : ast::cast<ast::ErrorSetType>(ty)->getMembers())
      if (holdsStruct(m, target, seen))
        return true;
    return false;
  }
  // An enum holds its variants' fields (those resolved so far: an
  // instantiation of a generic enum is populated as it is made).
  if (const auto *et = ast::dyn_cast<ast::EnumType>(ty)) {
    if (!seen.insert(et).second)
      return false; // looked into by another path
    for (size_t i = 0; i < et->getNumVariants(); ++i)
      if (const ast::StructType *p = et->getPayload(i)) {
        if (p == target)
          return true;
        for (const ast::Type *f : p->getElementTypes())
          if (holdsStruct(f, target, seen))
            return true;
      }
  }
  return false;
}

ast::StructType *Sema::instantiateStruct(const std::string &name,
                                         const std::vector<ast::Type *> &args,
                                         ast::SourceLocation loc,
                                         const ast::ASTNode *written) {
  auto tIt = StructTemplates.find(name);
  if (tIt == StructTemplates.end()) {
    // Only resolveType and resolveGenericCall come here, with a template.
    if (!reportPrivateImport(name, loc))
      error(loc, "unknown generic struct '" + name + "'");
    return nullptr;
  }
  ast::StructDecl *tmpl = tIt->second;
  if (!checkTypeArgs(name, args, loc))
    return nullptr;
  if (args.size() != tmpl->getTypeParams().size()) {
    error(loc, "generic struct '" + name + "' expects " +
                   std::to_string(tmpl->getTypeParams().size()) +
                   " type argument(s), got " + std::to_string(args.size()));
    return nullptr;
  }
  if (!checkBounds(tmpl, name, tmpl->getTypeParams(),
                   tmpl->getTypeParamBounds(), args, loc))
    return nullptr;

  // As for classes, an instantiation is named by its template's own name:
  // it is one struct in every module that uses it.
  const ModuleTemplates *origin = foreignOrigin(tmpl);
  const std::string instName = typeInstanceName(tmpl->getName(), args);
  noteInstantiationRequest(instName);
  if (auto cIt = StructInstantiations.find(instName);
      cIt != StructInstantiations.end()) {
    auto info = cIt->second ? StructInstantiationInfos.find(cIt->second)
                            : StructInstantiationInfos.end();
    if (info == StructInstantiationInfos.end() ||
        info->second.Template == tmpl) {
      if (!cIt->second)
        ++SuppressedFollowOns; // reported at its first request
      return cIt->second;
    }
    reportInstantiationClash(tmpl, instName, loc);
    return nullptr;
  }

  if (auto *existing = Ctx.lookupStructType(instName)) {
    // An imported module exported `Pair<int>` as a concrete struct: the
    // very instantiation, when the template is that module's.
    auto o = ImportedTypeOrigins.find(instName);
    if (origin && o != ImportedTypeOrigins.end() &&
        o->second == origin->Module) {
      if (!lookupFunction(instName)) { // its constructor, by its name
        auto *init = existing->findMethod(names::kMethodInit);
        declareFunction(instName, existing,
                        init ? init->getParamTypes()
                             : std::vector<ast::Type *>{},
                        /*isBuiltin=*/true);
        if (init)
          FunctionTable[instName].Modes = init->getParamModes();
      }
      StructInstantiationInfos[existing] = StructInstantiationInfo{tmpl, args};
      StructInstantiations[instName] = existing;
      // Its methods are compiled there; what they do is read from a copy.
      copyImportedInstance(existing, loc);
      return existing;
    }
    reportInstantiationClash(tmpl, instName, loc);
    StructInstantiations[instName] = nullptr;
    return nullptr;
  }
  if (Ctx.lookupType(instName)) {
    reportInstantiationClash(tmpl, instName, loc);
    StructInstantiations[instName] = nullptr;
    return nullptr;
  }
  if (lookupFunction(instName)) {
    // The module's own generic function of the template's name, instantiated
    // with these arguments (`fn Buffer<T>` and `mem::Buffer<int>`): the
    // constructor would take its place.
    reportFunctionClash(tmpl, instName, loc);
    StructInstantiations[instName] = nullptr;
    return nullptr;
  }
  if (instantiationDepth() >= kMaxInstantiationDepth) {
    error(loc, "instantiating '" + instName +
                   "' exceeds the maximum instantiation depth (" +
                   std::to_string(kMaxInstantiationDepth) +
                   "); a generic struct may not instantiate itself with an "
                   "ever-growing type argument");
    StructInstantiations[instName] = nullptr;
    return nullptr;
  }
  const std::vector<uint64_t> *argParams = writtenArgParams(written);
  if (!checkGrowingInstantiation(tmpl, instName, argParams, loc)) {
    StructInstantiations[instName] = nullptr;
    return nullptr;
  }

  // Clone the template with the type parameters substituted, and its
  // `impl` blocks, each by its own names for the type parameters.
  Subst subst;
  for (size_t i = 0; i < args.size(); ++i)
    subst[*tmpl->getTypeParams()[i]] = args[i];
  ast::ASTCloner cloner(Ctx, std::move(subst), nullptr, origin != nullptr);
  cloner.recordTypeArgs(WrittenTypeArgs, tmpl->getTypeParams(), instName);
  cloner.recordWrittenDecls(WrittenDecls);
  ast::StructDecl *clone = cloner.cloneStructDecl(tmpl, instName);
  const InstantiationFrame request = frameAt(instName, loc);
  const size_t late = LateImpls.size();
  if (auto it = TemplateImpls.find(tmpl); it != TemplateImpls.end())
    for (auto *im : it->second) {
      // A block bounded on its parameters (`impl List<T is Cloneable>`) joins
      // only the instances whose arguments meet the bounds (#369): now, or
      // once what the bounds ask can be told (joinLateImpls).  One that
      // lays the type out joins now if they hold already.
      const bool later = joinsLater(im, args);
      if ((!later || laysOut(im, /*ofClass=*/false)) &&
          implBoundsHold(im, args)) {
        cloneImplFor(im, instName, args, tmpl->getTypeParams(),
                     origin != nullptr);
      } else if (later) {
        LateImpls.push_back(
            {tmpl, im, instName, args, origin, InstantiationStack, {}});
        LateImpls.back().Frames.push_back(request);
      }
    }

  recordInstantiationSite(tmpl, request);
  InstantiationStack.push_back(request);
  const InstantiatingTemplate self{tmpl, &clone->getName(), argParams};
  InstantiatingTemplates.push_back(self);
  std::optional<MakingInstance> making(std::in_place, *this, tmpl, args);
  OriginSource inOrigin(*this, origin);

  ast::StructType *st = Ctx.registerStructType(instName, loc);
  // Cached before the fields are resolved: a field naming this very
  // instantiation resolves to the stub, and is then reported below.
  StructInstantiations[instName] = st;
  StructInstantiationInfos[st] = StructInstantiationInfo{tmpl, args};
  InstancesMadeHere.insert(st);
  HalfMade.insert(st);
  if (origin)
    ImportedTypeOrigins[instName] = origin->Module;

  bool ok;
  {
    TypeParamScope params(*this, tmpl->getTypeParams());
    ok = populateStructType(clone, st);
    if (ok)
      declareConstructor(clone, st);
  }
  // A copy: checking one may ask for an instance, whose blocks join the
  // table this list is in.
  const std::vector<ast::ImplDecl *> traitImpls = ImplsByClass[instName];
  for (auto *im : traitImpls) {
    if (!ok || !im->getTrait())
      continue;
    if (!ImplsChecked)
      PendingTraitImpls.push_back({im, st, InstantiationStack, origin});
    else if (!checkTraitImpl(im, st))
      ok = false;
  }

  PendingInstantiation pending;
  pending.Struct = clone;
  pending.Name = instName;
  pending.Depth = instantiationDepth();
  pending.RequestLoc = loc;
  pending.Origin = origin;
  pending.RequestFile = request.File;
  pending.RequestLines = request.Lines;
  for (auto *p : tmpl->getTypeParams())
    pending.TypeParams.insert(*p);
  pending.Args = args;
  pending.Templates = InstantiatingTemplates;
  // (Its own request is on the stack still.)
  pending.Frames.assign(InstantiationStack.begin(),
                        InstantiationStack.end() - 1);
  // Its blocks that wait are its own from here: before the outermost
  // instance is whole (making), which joins them.
  if (ok)
    for (size_t i = late; i < LateImpls.size(); ++i)
      if (LateImpls[i].Inst == instName)
        LateImpls[i].Base = pending;
  HalfMade.erase(st);
  making.reset();
  InstantiatingTemplates.pop_back();
  InstantiationStack.pop_back();

  if (!ok) {
    ErroneousClasses.insert(instName);
    StructInstantiations[instName] = nullptr;
    return nullptr;
  }

  PendingInstantiations.push_back(pending);
  if (ast::Type *elem = bufferElementType(st)) {
    BufferElementChecks.push_back({elem, InstantiationStack});
    BufferElementChecks.back().Frames.push_back(request);
  }
  (origin ? ForeignInstantiatedStructDecls : InstantiatedStructDecls)
      .push_back(clone);
  if (origin)
    noteForeignSource(clone, *origin);
  declareInstantiationStatics(instName, st, pending);
  return st;
}

ast::EnumType *Sema::instantiateEnum(const std::string &name,
                                     const std::vector<ast::Type *> &args,
                                     ast::SourceLocation loc,
                                     const ast::ASTNode *written) {
  auto tIt = EnumTemplates.find(name);
  if (tIt == EnumTemplates.end()) {
    // Only resolveType and a variant of a template come here, with one.
    if (!reportPrivateImport(name, loc))
      error(loc, "unknown generic enum '" + name + "'");
    return nullptr;
  }
  ast::EnumDecl *tmpl = tIt->second;
  if (!checkTypeArgs(name, args, loc))
    return nullptr;
  if (args.size() != tmpl->getTypeParams().size()) {
    error(loc, "generic enum '" + name + "' expects " +
                   std::to_string(tmpl->getTypeParams().size()) +
                   " type argument(s), got " + std::to_string(args.size()));
    return nullptr;
  }
  if (!checkBounds(tmpl, name, tmpl->getTypeParams(),
                   tmpl->getTypeParamBounds(), args, loc))
    return nullptr;

  // Named by its template's own name, as a struct's instantiation is.
  const ModuleTemplates *origin = foreignOrigin(tmpl);
  const std::string instName = typeInstanceName(tmpl->getName(), args);
  noteInstantiationRequest(instName);
  if (auto cIt = EnumInstantiations.find(instName);
      cIt != EnumInstantiations.end()) {
    auto info = cIt->second ? EnumInstantiationInfos.find(cIt->second)
                            : EnumInstantiationInfos.end();
    if (info == EnumInstantiationInfos.end() || info->second.Template == tmpl) {
      if (!cIt->second)
        ++SuppressedFollowOns; // reported at its first request
      return cIt->second;
    }
    reportInstantiationClash(tmpl, instName, loc);
    return nullptr;
  }

  if (auto *existing = Ctx.lookupEnumType(instName)) {
    // An imported module exported `Maybe<int>` as a concrete enum: the
    // very instantiation, when the template is that module's.
    auto o = ImportedTypeOrigins.find(instName);
    if (origin && o != ImportedTypeOrigins.end() &&
        o->second == origin->Module) {
      EnumInstantiationInfos[existing] = EnumInstantiationInfo{tmpl, args};
      return EnumInstantiations[instName] = existing;
    }
    reportInstantiationClash(tmpl, instName, loc);
    EnumInstantiations[instName] = nullptr;
    return nullptr;
  }
  if (Ctx.lookupType(instName)) {
    reportInstantiationClash(tmpl, instName, loc);
    EnumInstantiations[instName] = nullptr;
    return nullptr;
  }
  if (lookupFunction(instName)) {
    // The module's own generic function of the template's name, as for a
    // struct: an enum has no constructor, but a function may not be named
    // like a type (checkDeclNameAvailable).
    reportFunctionClash(tmpl, instName, loc);
    EnumInstantiations[instName] = nullptr;
    return nullptr;
  }
  if (instantiationDepth() >= kMaxInstantiationDepth) {
    error(loc, "instantiating '" + instName +
                   "' exceeds the maximum instantiation depth (" +
                   std::to_string(kMaxInstantiationDepth) +
                   "); a generic enum may not instantiate itself with an "
                   "ever-growing type argument");
    EnumInstantiations[instName] = nullptr;
    return nullptr;
  }
  const std::vector<uint64_t> *argParams = writtenArgParams(written);
  if (!checkGrowingInstantiation(tmpl, instName, argParams, loc)) {
    EnumInstantiations[instName] = nullptr;
    return nullptr;
  }

  Subst subst;
  for (size_t i = 0; i < args.size(); ++i)
    subst[*tmpl->getTypeParams()[i]] = args[i];
  ast::ASTCloner cloner(Ctx, std::move(subst), nullptr, origin != nullptr);
  cloner.recordTypeArgs(WrittenTypeArgs, tmpl->getTypeParams(), instName);
  cloner.recordWrittenDecls(WrittenDecls);
  ast::EnumDecl *clone = cloner.cloneEnumDecl(tmpl, instName);

  const InstantiationFrame request = frameAt(instName, loc);
  // Its template's `impl` blocks, each by its own names for the type
  // parameters, as a generic struct's are (#578).
  const size_t late = LateImpls.size();
  if (auto it = TemplateImpls.find(tmpl); it != TemplateImpls.end())
    for (auto *im : it->second) {
      // A block bounded on its parameters (`impl Maybe<T is Cloneable>`)
      // joins only the instances whose arguments meet the bounds, now or
      // once what the bounds ask can be told (joinLateImpls).
      const bool later = joinsLater(im, args);
      if (!later && implBoundsHold(im, args)) {
        cloneImplFor(im, instName, args, tmpl->getTypeParams(),
                     origin != nullptr);
      } else if (later) {
        LateImpls.push_back(
            {tmpl, im, instName, args, origin, InstantiationStack, {}});
        LateImpls.back().Frames.push_back(request);
      }
    }
  recordInstantiationSite(tmpl, request);
  InstantiationStack.push_back(request);
  InstantiatingTemplates.push_back({tmpl, &clone->getName(), argParams});
  std::optional<MakingInstance> making(std::in_place, *this, tmpl, args);
  OriginSource inOrigin(*this, origin);

  // Cached before the fields are resolved: a field naming this very
  // instantiation resolves to it, and is then reported (populateStructType).
  ast::EnumType *et = Ctx.registerEnumType(instName, loc);
  EnumInstantiations[instName] = et;
  EnumInstantiationInfos[et] = EnumInstantiationInfo{tmpl, args};
  // Made here, so its template's blocks join it here (methodTemplatesOf
  // joins an imported instance's generic members itself).
  InstancesMadeHere.insert(et);
  HalfMade.insert(et);
  if (origin)
    ImportedTypeOrigins[instName] = origin->Module;

  // The variants (their names were checked with the template), and each
  // one's fields, the struct `Maybe<int>::Just`, as visitEnumDecl makes it.
  std::vector<std::pair<ast::StructDecl *, ast::StructType *>> payloads;
  StringSet seen;
  for (size_t i = 0; i < clone->getNumVariants(); ++i) {
    const std::string &variant = *clone->getVariants()[i];
    if (!seen.insert(variant).second)
      continue;
    et->addVariant(variant);
    const auto &fields = clone->getPayload(i);
    if (fields.empty())
      continue;
    const std::string &pname =
        Ctx.intern(names::variantStructName(instName, variant));
    auto *sd =
        Ctx.make<ast::StructDecl>(fields.front()->getLocation(), pname, fields);
    auto *st = Ctx.registerStructType(pname, sd->getLocation());
    st->setVariantOf(et, et->getNumVariants() - 1);
    et->setPayload(et->getNumVariants() - 1, st);
    EnumPayloadStructs[instName].push_back(pname);
    if (origin)
      ImportedTypeOrigins[pname] = origin->Module;
    payloads.emplace_back(sd, st);
  }
  bool ok = true;
  {
    TypeParamScope params(*this, tmpl->getTypeParams());
    for (auto [sd, st] : payloads)
      if (!populateStructType(sd, st)) {
        ErroneousClasses.insert(sd->getName());
        ok = false;
      }
    // The methods of the blocks that joined it, whose signatures may name
    // the type parameters.
    if (ok && !populateImplMethods(clone, et))
      ok = false;
  }
  HalfMade.erase(et);
  // A copy: checking one may ask for an instance, whose blocks join the
  // table this list is in.
  const std::vector<ast::ImplDecl *> traitImpls = ImplsByClass[instName];
  for (auto *im : traitImpls) {
    if (!ok || !im->getTrait())
      continue;
    if (!ImplsChecked)
      PendingTraitImpls.push_back({im, et, InstantiationStack, origin});
    else if (!checkTraitImpl(im, et))
      ok = false;
  }
  // Its method bodies, checked as a struct instance's are.
  PendingInstantiation pending;
  pending.Enum = clone;
  pending.Name = instName;
  pending.Depth = instantiationDepth();
  pending.RequestLoc = loc;
  pending.Origin = origin;
  pending.RequestFile = request.File;
  pending.RequestLines = request.Lines;
  for (auto *p : tmpl->getTypeParams())
    pending.TypeParams.insert(*p);
  pending.Args = args;
  pending.Templates = InstantiatingTemplates;
  // (Its own request is on the stack still.)
  pending.Frames.assign(InstantiationStack.begin(),
                        InstantiationStack.end() - 1);
  // Its blocks that wait are its own from here.
  if (ok)
    for (size_t i = late; i < LateImpls.size(); ++i)
      if (LateImpls[i].Inst == instName)
        LateImpls[i].Base = pending;
  // Its template's `is` list, of this instance: reported at the entries,
  // the instance is made all the same (as a class's whose block fails).
  if (ok) {
    Subst params;
    for (size_t i = 0; i < args.size(); ++i)
      params[*tmpl->getTypeParams()[i]] = args[i];
    noteEnumTraits(tmpl, et, std::move(params));
  }
  making.reset();
  InstantiatingTemplates.pop_back();
  InstantiationStack.pop_back();

  if (!ok) {
    EnumInstantiations[instName] = nullptr;
    return nullptr;
  }
  declareInstantiationStatics(instName, et, pending);
  PendingInstantiations.push_back(std::move(pending));
  (origin ? ForeignInstantiatedEnumDecls : InstantiatedEnumDecls)
      .push_back(clone);
  return et;
}

bool Sema::checkStructBodies() {
  bool ok = true;
  for (auto *sd : SortedStructs) {
    // An erroneous struct is incomplete: its bodies would only produce
    // follow-on errors.
    if (ErroneousClasses.count(sd->getName()))
      continue;
    if (!visitStructDecl(sd))
      ok = false;
  }
  return ok;
}

bool Sema::visitStructDecl(ast::StructDecl *node) {
  auto *st = Ctx.lookupStructType(node->getName());
  assert(st && "StructType must exist before its bodies are checked");
  return checkValueBodies(st, node->getName(), node->getMethods(), st);
}

bool Sema::checkValueBodies(ast::Type *owner, const std::string &name,
                            const std::vector<ast::FuncDecl *> &methods,
                            ast::StructType *st) {
  const std::string kind = typeKindWord(owner);
  const std::string aKind = typeKindPhrase(owner);

  ClassContext ctx;
  ctx.Struct = st;
  ctx.Enum = ast::dyn_cast<ast::EnumType>(owner);
  auto *savedCtx = CurrentClassCtx;
  CurrentClassCtx = &ctx;
  bool ok = true;

  for (auto *method : methods) {
    ctx.MethodName = method->getName();
    ctx.ViewMethod = method->isView();
    // A value type's `self` is the receiver's storage, which is never
    // shared.
    if (method->isShared()) {
      error(method->getLocation(),
            aKind + "'s method cannot be a 'shared fn': its 'self' is the "
                    "receiver's storage, a value, which is never shared");
      ok = false;
      continue;
    }
    // Nor is it ever frozen, so it has no form to hold its cells open: a
    // value's cells are written through the place the value is in.
    if (method->isAtomicMethod()) {
      error(method->getLocation(),
            aKind + "'s method cannot be an 'atomic fn': its 'self' is the "
                    "receiver's storage, a value, which is never frozen");
      ok = false;
      continue;
    }
    std::optional<TypeParamScope> params;
    implTypeParamScope(params, method);

    // The signature was resolved when the method joined the type
    // (populateImplMethods); resolveType is idempotent.
    ast::Type *retTy = Ctx.getVoidTy();
    // The result's qualifier (`-> shared N`) is what its `return`s flow
    // into, as a class method's is.
    ast::Qualifier resultQual = method->getResultQual();
    if (method->getReturnType()) {
      FixedArrayAllowed = true;
      const SlotType ret =
          resolveSlot(method->getReturnType(), method->getLocation(),
                      "method '" + method->getName() + "'");
      retTy = ret.Ty;
      if (resultQual.isUnique())
        resultQual = ret.Qual;
    }
    std::vector<ast::Type *> paramTys;
    for (auto &p : method->getParams()) {
      FixedArrayAllowed = true;
      // (The parameter's form is recorded on it, p.Qual.)
      auto *pty = resolveSlot(p.ParamType, method->getLocation(),
                              "parameter '" + p.getName() + "'")
                      .Ty;
      paramTys.push_back(pty ? pty : Ctx.getPoisonTy());
    }
    auto *savedRetTy = CurrentReturnType;
    const ResultContext savedResult = CurrentResult;
    const ast::Qualifier savedResultQual =
        std::exchange(CurrentResultQual, resultQual);
    CurrentReturnType = retTy;
    {
      ScopeGuard guard(*this);
      // `self` is the receiver's storage: read-only in a `view fn`
      // (frozenPlace), the caller's variable, field or element to change
      // in any other method, as an `inout` parameter is.
      CurrentScope->declare(names::kSelf, owner, {});
      for (size_t i = 0; i < method->getParams().size(); ++i) {
        const ast::Param &p = method->getParams()[i];
        CurrentScope->declare(p.getName(), paramTys[i], p.Qual);
        declareParamWritten(p);
      }
      declareParamKinds(method);

      if (method->getName() != names::kMethodInit) {
        CurrentMethodUse = &MethodUses.emplace_back();
        CurrentMethodUse->Struct = st;
        CurrentMethodUse->Enum = ctx.Enum;
        CurrentMethodUse->Decl = method;
      }
      // The method's moves, task handles and loop depths are its own (the
      // prototype); a generic instance's methods are checked in the middle
      // of another body, whose state comes back after.
      Scope *savedFunctionScope = std::exchange(FunctionScope, CurrentScope);
      std::unordered_map<std::string, ast::SourceLocation> savedTasks =
          std::exchange(TaskLocals, {});
      MovedMap savedMoves = std::exchange(MovedVars, {});
      std::vector<LoopMoves> savedLoopMoves = std::exchange(LoopMoveStack, {});
      const bool savedFlowEnded = std::exchange(FlowEnded, false);
      std::unordered_map<std::string, unsigned> savedDeclDepths =
          std::exchange(DeclLoopDepth, {});
      const unsigned savedLoopDepth = std::exchange(LoopDepth, 0u);
      TryBarrier ownCalls(*this); // checked in the middle of another body
      bool bodyOk = visitBody(method->getBody()->getStatements());
      if (bodyOk && !FlowEnded)
        checkTasksAwaited(CurrentScope, nullptr, method->getLocation());
      LoopDepth = savedLoopDepth;
      DeclLoopDepth = std::move(savedDeclDepths);
      FlowEnded = savedFlowEnded;
      LoopMoveStack = std::move(savedLoopMoves);
      MovedVars = std::move(savedMoves);
      FunctionScope = savedFunctionScope;
      TaskLocals = std::move(savedTasks);
      CurrentMethodUse = nullptr;

      if (!bodyOk) {
        ok = false;
      } else {
        if (!returnsNoValue(retTy) &&
            !detail::blockAlwaysReturns(method->getBody()->getStatements())) {
          std::string msg = "non-void method '";
          msg += method->getName();
          msg += "' in " + kind + " '";
          msg += name;
          msg += "' does not always return a value";
          error(method->getLocation(), msg);
          ok = false;
        }
        // Every field is set on every path out of `__init__` (an enum has
        // neither).
        if (st && method->getName() == names::kMethodInit) {
          std::vector<std::pair<std::string, ast::Type *>> fields;
          fields.reserve(st->getNumFields());
          for (size_t i = 0; i < st->getNumFields(); ++i)
            fields.emplace_back(st->getFieldName(i), st->getElementType(i));
          if (!checkInitFieldsAssigned(fields, method->getBody(),
                                       method->getLocation(), "struct", name))
            ok = false;
        }
      }
    }
    CurrentReturnType = savedRetTy;
    CurrentResult = savedResult;
    CurrentResultQual = savedResultQual;
  }

  CurrentClassCtx = savedCtx;
  return ok;
}

// -- The size of a value held in place
//
// The lowering's layout (ModuleLowering::memLayout, toPIRType and
// pir::storeSize): what a fixed-size array of a tagged union holds in place
// (fixedElementBytes).

namespace {

struct ValueLayout {
  int64_t Size = 0, Align = 1;
};

int64_t alignUp(int64_t n, int64_t align) {
  return (n + align - 1) / align * align;
}

ValueLayout valueLayout(const ast::Type *ty) {
  if (const auto *bt = ast::dyn_cast<ast::BuiltinType>(ty))
    switch (bt->getTypeKind()) {
    case ast::BuiltinType::Bool:
    case ast::BuiltinType::Char:
      return {1, 1};
    case ast::BuiltinType::Void:
      return {0, 1};
    default:
      return {8, 8}; // every number is held in an 8-byte slot
    }
  if (ast::isFunctionValue(ty))
    return {16, 8}; // the code and the closure (None has no code)
  if (const auto *ot = ast::dyn_cast<ast::OptionalType>(ty)) {
    if (ast::isRefType(ty))
      return {8, 8}; // the reference, NULL for None
    // The presence flag, then the value at its own alignment.
    const ValueLayout inner = valueLayout(ot->getInnerType());
    return {alignUp(alignUp(1, inner.Align) + inner.Size, inner.Align),
            inner.Align};
  }
  if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty)) {
    const ValueLayout elem = valueLayout(ft->getElementType());
    return {elem.Size * std::max<int64_t>(ft->getLength(), 0), elem.Align};
  }
  if (const auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    ValueLayout l;
    for (const ast::Type *e : tt->getElementTypes()) {
      const ValueLayout el = valueLayout(e);
      l.Size = alignUp(l.Size, el.Align) + el.Size;
      l.Align = std::max(l.Align, el.Align);
    }
    // The byte that says a struct with a `__deinit__` holds a value (#378).
    if (const auto *st = ast::dyn_cast<ast::StructType>(tt);
        st && st->getDeinitMethod())
      l.Size += 1;
    return {alignUp(l.Size, l.Align), l.Align};
  }
  // A tagged union: its tag, then each variant's fields in place, as the
  // tuple (int, E::A, E::B, ...) of its variants with fields.
  if (const auto *et = ast::dyn_cast<ast::EnumType>(ty);
      et && et->hasPayloads()) {
    ValueLayout l{8, 8};
    for (size_t i = 0; i < et->getNumVariants(); ++i)
      if (const ast::StructType *p = et->getPayload(i)) {
        const ValueLayout el = valueLayout(p);
        l.Size = alignUp(l.Size, el.Align) + el.Size;
        l.Align = std::max(l.Align, el.Align);
      }
    return {alignUp(l.Size, l.Align), l.Align};
  }
  // A result or a set value: its carrier, a tagged union whose variant 0
  // is the success (none for `! E` and a set value) and variant i the i-th
  // member, each a one-field payload (docs/language/20-errors.md).
  if (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::ErrorSetType>(ty)) {
    ValueLayout l{8, 8};
    auto add = [&](const ast::Type *part) {
      const ValueLayout el = valueLayout(part);
      l.Size = alignUp(l.Size, el.Align) + el.Size;
      l.Align = std::max(l.Align, el.Align);
    };
    const auto *ft = ast::dyn_cast<ast::FallibleType>(ty);
    if (ft)
      add(ft->getSuccessType());
    for (const ast::Type *m :
         ft ? ft->getErrorTypes()
            : ast::cast<ast::ErrorSetType>(ty)->getMembers())
      add(m);
    return {alignUp(l.Size, l.Align), l.Align};
  }
  return {8, 8}; // a reference or an enum
}

} // namespace

// static
int64_t Sema::valueSize(const ast::Type *ty) { return valueLayout(ty).Size; }

} // namespace sema
} // namespace paykan
