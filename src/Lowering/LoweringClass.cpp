// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// AST -> PIR lowering: classes.  Layouts and vtables become pir::Class
// items; methods, the synthetic destructor and the constructor become
// ordinary functions; member access/assignment carry their retain/release.

#include "LoweringInternal.h"
#include "Names.h"

#include <algorithm>
#include <cassert>

namespace paykan::lowering {

using namespace names;
using pir::CmpPred;
using pir::Type;

std::vector<std::pair<std::string, ast::Type *>>
ModuleLowering::allFieldsInOrder(ast::ClassType *ct) const {
  if (!ct)
    return {};
  auto fields = allFieldsInOrder(ct->getSuperClass());
  for (auto &[name, ty] : ct->getFields())
    fields.emplace_back(name, ty);
  return fields;
}

ast::Type *ModuleLowering::fieldASTType(ast::ClassType *ct,
                                        const std::string &name) const {
  for (auto &[fname, fty] : allFieldsInOrder(ct))
    if (fname == name)
      return fty;
  return nullptr;
}

ast::ClassType *ModuleLowering::getExprClassType(ast::Expr *expr) const {
  if (auto *id = ast::dyn_cast<ast::Identifier>(expr)) {
    if (CurrentScope) {
      auto *astTy = CurrentScope->lookupASTType(id->getName());
      if (auto *ct = ast::dyn_cast<ast::ClassType>(astTy)) {
        if (auto *canonical = ASTCtx.lookupClassType(ct->getName()))
          return canonical;
        return ct;
      }
    }
    if (id->getName() == kSelf && CurrentMethodClassType)
      return CurrentMethodClassType;
  }
  // Any other expression of a class type (a field, a call, an element, a
  // conditional `(if c then a else b)`): the type Sema resolved.
  auto *ct = ast::dyn_cast<ast::ClassType>(expr->getResolvedType());
  if (!ct)
    return nullptr;
  if (auto *canonical = ASTCtx.lookupClassType(ct->getName()))
    return canonical;
  return ct;
}

// -- Signatures

pir::Signature ModuleLowering::methodSignature(ast::MethodDecl *md) {
  // Receiver first.  Runtime methods borrow ref-typed arguments as raw
  // objects, except the virtual `equals`, whose `other` is a consumed box
  // (user classes may override it); user methods consume every ref-typed
  // argument as a box.
  pir::Signature sig;
  sig.Params.push_back(Type::Obj);
  for (size_t i = 0; i < md->getNumParams(); ++i) {
    appendParamTypes(sig.Params, md->getParamTypes()[i],
                     md->getParamModes().mode(i));
    if (sig.Params.back() == Type::Void)
      sig.Params.back() = Type::Box;
  }
  sig.Ret = md->getReturnType()
                ? toPIRType(canonicalizeDeclType(md->getReturnType()))
                : Type::Void;
  // The address of the storage it names, also of a value held in memory.
  if (md->getParamModes().Result == ast::ParamMode::Inout)
    sig.Ret = Type::Ptr;
  // A result held in memory is written where a last parameter points.
  else if (ast::isMemType(md->getReturnType())) {
    sig.Params.push_back(Type::Ptr);
    sig.Ret = Type::Void;
  }
  // The virtual `equals` returns int64_t in the runtime (every `*_equals`
  // implementation); a user override is emitted with the same return type and
  // call sites convert the result back to bool.
  if (md->getName() == kMethodEquals && sig.Ret == Type::Bool)
    sig.Ret = Type::I64;
  // The superclass link returns its superclass's vtable (emitParent).
  if (md->getName() == kMethodParent)
    sig.Ret = Type::Ptr;
  return sig;
}

pir::Signature ModuleLowering::slotSignature(ast::ClassType *ct,
                                             ast::MethodDecl *md) {
  // Through a runtime class's vtable, ref-typed arguments are borrowed as
  // raw objects (except `equals`'s consumed box); user classes consume
  // boxes.  The slot of an inherited runtime method keeps the runtime
  // convention whichever class the vtable belongs to.
  pir::Signature sig = methodSignature(md);
  bool runtimeMethod = false;
  for (ast::ClassType *c = ct; c; c = c->getSuperClass())
    if (c->findMethod(md->getName()) == md) {
      runtimeMethod = c->isBuiltin();
      break;
    }
  if (runtimeMethod && md->getName() != kMethodEquals)
    for (size_t i = 1; i < sig.Params.size(); ++i)
      if (sig.Params[i] == Type::Box)
        sig.Params[i] = Type::Obj;
  return sig;
}

pir::Signature ModuleLowering::constructorSignature(ast::ClassType *ct) {
  pir::Signature sig;
  if (auto *initMd = ct->findMethod(kMethodInit))
    for (size_t i = 0; i < initMd->getNumParams(); ++i) {
      appendParamTypes(sig.Params, initMd->getParamTypes()[i],
                       initMd->getParamModes().mode(i));
      if (sig.Params.back() == Type::Void)
        sig.Params.back() = Type::Box;
    }
  sig.Ret = Type::Box;
  return sig;
}

// -- Runtime method symbols

const char *ModuleLowering::builtinMethodSymbol(ast::ClassType *ct,
                                                const std::string &name) {
  if (ct == ASTCtx.getObjTy()) {
    if (name == kMethodDestroy)
      return kPaykanObjectDestroy;
    if (name == kMethodToString)
      return kPaykanObjectToString;
    if (name == kMethodEquals)
      return kPaykanObjectEquals;
    if (name == kMethodWalk)
      return kPaykanObjectWalk;
    if (name == kMethodParent)
      return kPaykanObjectParent;
    return nullptr;
  }
  if (ct == ASTCtx.getStrTy()) {
    if (name == kMethodWalk)
      return kPaykanObjectWalk;
    if (name == kMethodParent)
      return kPaykanObjectParent;
    if (name == kMethodDestroy)
      return kPaykanStringDestroy;
    if (name == kMethodToString)
      return kPaykanStringToString;
    if (name == kMethodEquals)
      return kPaykanStringEquals;
    if (name == kMethodLength)
      return kPaykanStringLength;
    return nullptr;
  }
  return nullptr;
}

std::string
ModuleLowering::findConcreteMethodFuncName(ast::ClassType *ct,
                                           const std::string &name) {
  if (!ct)
    return "";
  if (ct->isBuiltin()) {
    if (const char *sym = builtinMethodSymbol(ct, name))
      return declareRuntime(sym).Name;
    return "";
  }
  std::string mangled = ct->getName() + kNameSep + name;
  if (lookupClassFunction(ct, mangled))
    return mangled;
  return findConcreteMethodFuncName(ct->getSuperClass(), name);
}

pir::Function *
ModuleLowering::lookupOwnMethodFunction(ast::ClassType *ct,
                                        const std::string &methodName) {
  return lookupClassFunction(ct, ct->getName() + kNameSep + methodName);
}

// -- Class items

pir::Class *ModuleLowering::getOrCreateClass(ast::ClassType *ct) {
  if (auto it = ClassByName.find(ct->getName()); it != ClassByName.end())
    return it->second;
  // A user superclass (local or imported) is declared first, so the item's
  // `: Super` names a class of this module; the runtime root `Obj` is not a
  // PIR class, so a class deriving from it is a root class.
  ast::ClassType *super = ct->getSuperClass();
  if (super && !super->isBuiltin())
    getOrCreateClass(super);
  Classes_.emplace_back();
  pir::Class &cls = Classes_.back();
  cls.Name = ct->getName();
  cls.Super = (super && !super->isBuiltin()) ? super->getName() : "";
  for (auto &[name, ty] : allFieldsInOrder(ct)) {
    // A `weak` field holds a weak reference (docs/pir.md §5).
    Type t = ct->isWeakField(name) ? Type::Weak : toPIRType(ty);
    cls.Fields.push_back({name, t == Type::Void ? Type::Box : t});
    if (t == Type::Mem) { // an array or a tuple, held inline
      MemLayout l = memLayout(ty);
      cls.Fields.back().Size = l.Size;
      cls.Fields.back().Align = l.Align;
    }
  }
  const std::string *origin =
      OwnTypes.count(cls.Name) ? nullptr : typeOrigin(cls.Name);
  if (origin && *origin != Mod.Name) {
    cls.IsExtern = true;
    cls.Module = *origin;
    noteExternUse(cls.Name);
  }
  ClassByName[cls.Name] = &cls;
  return &cls;
}

Val ModuleLowering::emitIsInstance(const Val &rawObjPtr, ast::ClassType *ct,
                                   ast::ClassType *known) {
  // What the subject's type says already: an object of the class (`known`
  // is one of it).  So is every object of `Obj`.
  for (ast::ClassType *c = known; c; c = c->getSuperClass())
    if (c == ct)
      return Val::boolean(true);
  if (ct == ASTCtx.getObjTy())
    return Val::boolean(true);
  // `Str` is final: an object of it is of no subclass.
  if (ct->isBuiltin())
    return emitIsExactType(rawObjPtr, ct);
  getOrCreateClass(ct);
  Val vt = B.vtableAddr(ct->getName(), "vtable.expected." + ct->getName());
  Val is =
      callRuntime(kPaykanInstanceOf, {rawObjPtr, vt}, "is." + ct->getName());
  return B.cmp(CmpPred::Ne, is, Val::i64(0), "is." + ct->getName());
}

Val ModuleLowering::emitIsExactType(const Val &rawObjPtr, ast::ClassType *ct) {
  Val loaded = B.vtableLoad(rawObjPtr, "vtable." + ct->getName());
  Val expected;
  const char *runtimeVT = nullptr;
  if (ct == ASTCtx.getObjTy()) {
    runtimeVT = kPaykanObjectVtable;
  } else if (ct == ASTCtx.getStrTy()) {
    runtimeVT = kPaykanStringVtable;
  }
  if (runtimeVT) {
    // Runtime class: its vtable global is the type identity.
    expected = B.vtableAddrExtern(externVTable(runtimeVT),
                                  "vtable.expected." + ct->getName());
  } else {
    getOrCreateClass(ct);
    expected = B.vtableAddr(ct->getName(), "vtable.expected." + ct->getName());
  }
  return B.cmp(CmpPred::Eq, loaded, expected, "is." + ct->getName());
}

void ModuleLowering::declareClass(ast::ClassDecl *node) {
  auto *ct = ASTCtx.lookupClassType(node->getName());
  assert(ct && "ClassType must have been registered by Sema");
  pir::Class *cls = getOrCreateClass(ct);
  if (!cls->VTable.empty() || cls->IsExtern)
    return;
  // Vtable shape (targets are filled in by lowerClassDecl).
  for (auto *md : ct->getVTable())
    cls->VTable.push_back({md->getName(), "", slotSignature(ct, md)});

  // Method functions `Class.method(obj self, params...)`; `destroy` is the
  // synthetic destructor declared below.
  for (auto *funcDecl : node->getMethods()) {
    if (funcDecl->getName() == kMethodDestroy ||
        funcDecl->getName() == kMethodWalk ||
        funcDecl->getName() == kMethodParent)
      continue;
    if (auto *md = ct->findMethod(funcDecl->getName())) {
      pir::Function *fn =
          getOrCreateFunction(node->getName() + kNameSep + funcDecl->getName(),
                              methodSignature(md));
      fn->Params[0].Name = kSelf;
      nameParams(*fn, 1, funcDecl->getParams());
      Bodies[fn->Name] = funcDecl;
      BodyOwners[funcDecl] = ct;
    }
  }
  pir::Function *dtor = getOrCreateFunction(
      node->getName() + kNameSep + kMethodDestroy, {{Type::Obj}, Type::Void});
  dtor->Params[0].Name = kSelf;
  // The walk (the concurrency prototype): generated like the destructor.
  pir::Function *walk = getOrCreateFunction(
      node->getName() + kNameSep + kMethodWalk, {{Type::Obj}, Type::Void});
  walk->Params[0].Name = kSelf;
  // The superclass link (#471): generated like the walk.
  pir::Function *parent = getOrCreateFunction(
      node->getName() + kNameSep + kMethodParent, {{Type::Obj}, Type::Ptr});
  parent->Params[0].Name = kSelf;
  // Constructor `Class(initParams...) -> box`; an abstract class, which
  // nothing constructs, has none (its `__init__` is its subclasses').
  if (ct->isAbstract())
    return;
  pir::Function *ctor =
      getOrCreateFunction(node->getName(), constructorSignature(ct));
  for (auto *m : node->getMethods())
    if (m->getName() == kMethodInit)
      nameParams(*ctor, 0, m->getParams());
}

// A class's `__init__` (docs/language/05-classes.md, "Every field before
// self"): while it runs, the object is one of its class, as in C++, from the
// point every field of the class's body has a value.  Its superclass's
// `__init__`, called first, made it one of the superclass; it stays one
// until the statement Sema marks completesInit, the assignment of the last
// field on its path, makes it one of this class (lowerMemberAssignStmt), or
// until `__super__(...)` returns when no field needs assigning (an optional
// one starts as None).  So a method called while a superclass's fields are
// set up is the superclass's (a pure virtual one's trap,
// Paykan_panic_pure_virtual, for an abstract class), and so is one reached
// through a reference the superclass's `__init__` gave away, never an
// override that would read a field of this class not assigned yet; the
// constructor's object leaves the outermost `__init__` one of its own class.
void ModuleLowering::emitInitBody(ast::CompoundStmt *body, ast::ClassType *ct,
                                  pir::LocalId self) {
  const auto &stmts = body->getStatements();
  size_t first = 0;
  if (!stmts.empty())
    if (auto *es = ast::dyn_cast<ast::ExprStmt>(stmts.front()))
      if (auto *call = ast::dyn_cast<ast::CallExpr>(es->getExpr());
          call && call->getCalleeName() == kMethodSuper) {
        visit(stmts.front());
        first = 1;
      }
  const auto &fields = ct->getFields();
  bool selfUsable =
      std::none_of(fields.begin(), fields.end(), [](const auto &f) {
        return !ast::isa<ast::OptionalType>(f.second);
      });
  if (selfUsable)
    B.vtableStore(B.load(self, kSelf), ct->getName());
  // The leading statements that assign a field of the class's body for the
  // first time find it null: `new` zeroed the object, `__super__(...)`
  // assigns only the superclass's fields, and nothing else reaches the
  // object's fields while `self` is only the place they are assigned in
  // (docs/language/05-classes.md, "Every field before self") or while the
  // values assigned are variables, which run no code.  So they release no
  // old value (lowerMemberAssignStmt); the default `__init__` is all such.
  StringSet assigned;
  for (size_t i = first; i < stmts.size(); ++i) {
    auto *ma = ast::dyn_cast<ast::MemberAssignStmt>(stmts[i]);
    auto *recv =
        ma ? ast::dyn_cast<ast::Identifier>(ma->getReceiver()) : nullptr;
    // `self.f = move p` (the generated `__init__`, the prototype) is a
    // variable's value too.
    const ast::Expr *value = ma ? ma->getValue() : nullptr;
    if (const auto *u = value ? ast::dyn_cast<ast::UnaryExpr>(value) : nullptr;
        u && u->getOpcode() == ast::UnaryOpcode::Move)
      value = u->getOperand();
    if (!recv || recv->getName() != kSelf ||
        std::none_of(
            fields.begin(), fields.end(),
            [&](const auto &f) { return f.first == ma->getFieldName(); }) ||
        !assigned.insert(ma->getFieldName()).second ||
        (selfUsable && !ast::isa<ast::Identifier>(value) &&
         !isNoneForOptional(ma->getValue())))
      break;
    FirstFieldStores.insert(ma);
    selfUsable = selfUsable || ma->completesInit();
  }
  const bool outerInit = std::exchange(InInitBody, true);
  const auto viewEnds = sema::viewHoldEnds(stmts);
  for (size_t i = first; i < stmts.size(); ++i) {
    visit(stmts[i]);
    if (!B.isTerminated())
      for (const ast::VarDecl *vd : viewEnds[i])
        endViewHold(vd);
  }
  InInitBody = outerInit;
  FirstFieldStores.clear();
}

// A pure virtual method's function: its slot's target until a subclass
// implements it.  No object of an abstract class exists, so only a broken
// program (a hand-written PIR one, say) reaches it: it panics, naming the
// method by the class that declares it pure (as Sema's errors do), not by a
// subclass that declares it pure again.
void ModuleLowering::emitPureVirtualTrap(pir::Function *fn, ast::ClassType *ct,
                                         const std::string &method) {
  FunctionStateGuard fnState(*this, fn, nullptr, ct);
  const std::string cls = writtenTypeName(ct->pureSlotOwner(method)->getName());
  callRuntime(kPaykanPanicPureVirtual,
              {internString(cls), Val::i64(static_cast<int64_t>(cls.size())),
               internString(method),
               Val::i64(static_cast<int64_t>(method.size()))});
  B.emitUnreachable();
}

void ModuleLowering::lowerClassMethod(ast::ClassDecl *node, ast::ClassType *ct,
                                      ast::FuncDecl *funcDecl) {
  if (funcDecl->getName() == kMethodDestroy ||
      funcDecl->getName() == kMethodWalk ||
      funcDecl->getName() == kMethodParent)
    return;
  auto *md = ct->findMethod(funcDecl->getName());
  if (!md)
    return;
  pir::Function *fn =
      FuncByName.at(node->getName() + kNameSep + funcDecl->getName());
  if (md->isPure()) {
    emitPureVirtualTrap(fn, ct, funcDecl->getName());
    return;
  }
  // The `clone` an empty `impl Cloneable for` block derives (#369).
  if (funcDecl->isDerivedClone()) {
    emitDerivedClone(fn, ct);
    return;
  }
  // An `async fn`: the body is its task's, which holds its receiver.
  ast::Type *resultTy = md->getReturnType();
  const bool task = funcDecl->isAsync();
  if (task) {
    resultTy = canonicalizeDeclType(funcDecl->getReturnType());
    pir::Function *body = declareAsyncTask(fn, resultTy, AsyncReceiver::Object);
    body->Params[0].Name = kSelf;
    nameParams(*body, 1, funcDecl->getParams());
    emitAsyncStart(*fn, *body, md->getParamTypes(), funcDecl->getParams(),
                   AsyncReceiver::Object);
    fn = body;
  }
  FunctionStateGuard fnState(*this, fn, resultTy, ct);
  {
    ScopeGuard guard(*this);
    // `self` is a raw object pointer, not ref-counted by the body.
    pir::LocalId selfLocal = B.addLocal(kSelf, Type::Obj);
    if (task) {
      Val box(pir::Operand::value(fn->Params[0]), Type::Box);
      pir::LocalId held = B.addLocal("self.held", Type::Box);
      B.store(held, box);
      CurrentScope->declare("self.held", held, ct);
      B.store(selfLocal, B.unbox(box, kSelf));
    } else {
      B.store(selfLocal, Val(pir::Operand::value(fn->Params[0]), Type::Obj));
    }
    CurrentScope->declareUnowned(kSelf, selfLocal, ct);
    CurrentScope->markStable(kSelf);
    size_t at = 1;
    for (size_t i = 0; i < funcDecl->getParams().size(); ++i)
      at += declareParam(funcDecl->getParams()[i].getName(), fn->Params, at,
                         md->getParamTypes()[i], funcDecl->getParams()[i].Mode,
                         funcDecl->getParams()[i].Qual);
    if (funcDecl->getName() == kMethodInit) {
      EmittingInit = true;
      emitInitBody(funcDecl->getBody(), ct, selfLocal);
      EmittingInit = false;
    } else {
      emitBody(funcDecl->getBody());
    }
  }
  emitImplicitReturn(fn->Sig);
}

Val ModuleLowering::lowerClassDecl(ast::ClassDecl *node) {
  auto *ct = ASTCtx.lookupClassType(node->getName());
  assert(ct && "ClassType must have been registered by Sema");
  declareClass(node);
  pir::Class *cls = getOrCreateClass(ct);

  // 1. Method bodies.
  for (auto *funcDecl : node->getMethods())
    lowerClassMethod(node, ct, funcDecl);

  // 2. The synthetic destructor (so the destroy slot names it), the walk
  //    (the concurrency prototype) and the superclass link.
  emitDestructor(node, ct);
  emitWalk(node, ct);
  emitParent(node, ct);

  // 3. Vtable targets: the most-derived concrete function per slot.
  const auto &vtable = ct->getVTable();
  for (size_t i = 0; i < vtable.size(); ++i)
    cls->VTable[i].Target =
        findConcreteMethodFuncName(ct, vtable[i]->getName());

  // 4. The constructor: allocate, box BEFORE __init__ (so `self` used as a
  //    value inside __init__ recovers the caller's box), run __init__,
  //    return the box.  Each __init__ makes the object one of its own class
  //    while its body runs (emitInitBody), the class's last.  An abstract
  //    class has no constructor.
  if (ct->isAbstract())
    return Val();
  auto *initMd = ct->findMethod(kMethodInit);
  pir::Function *ctorFn = FuncByName.at(node->getName());
  FunctionStateGuard fnState(*this, ctorFn, nullptr, nullptr);
  Val rawPtr = B.newObject(node->getName(), "obj");
  Val shared = emitSharedNew(rawPtr, node->getName() + ".shared");
  if (initMd) {
    pir::Function *initFn = lookupOwnMethodFunction(ct, kMethodInit);
    assert(initFn && "__init__ must have been declared with the class");
    std::vector<Val> initArgs = {rawPtr};
    for (auto &arg : ctorFn->Params)
      initArgs.push_back(Val(pir::Operand::value(arg), arg.Ty));
    B.call(initFn->Name, initFn->Sig, initArgs);
  }
  B.emitRet(shared);
  return Val();
}

// `void Class.__walk(obj self)` (the concurrency prototype): shows the
// runtime what the object holds, for Paykan_freeze and for the check of a
// moved value (#368): every reference field but a `weak` one, marked if it
// is a unique one, and the references in every field held in memory.
void ModuleLowering::emitWalk(ast::ClassDecl *node, ast::ClassType *ct) {
  pir::Function *fn = FuncByName.at(node->getName() + kNameSep + kMethodWalk);
  FunctionStateGuard fnState(*this, fn, nullptr, ct);
  Val self(pir::Operand::value(fn->Params[0]), Type::Obj);
  for (auto &[fname, fty] : allFieldsInOrder(ct)) {
    if (ast::isMemType(fty)) {
      if (memHoldsRefs(fty))
        callRuntime(kPaykanFreezeMem,
                    {emitTypeDescriptor(ASTCtx.getQualifiedType(
                         ct->findFieldQualifier(fname), fty)),
                     B.fieldAddr(self, ct->getName(), fname, fname + ".addr")});
      continue;
    }
    if (!ast::isCountedRef(fty) || ct->isWeakField(fname))
      continue;
    Val box = B.fieldLoad(self, ct->getName(), fname, Type::Box, fname);
    const bool unique =
        ct->findFieldQualifier(fname).Form == ast::QualForm::Unique;
    callRuntime(kPaykanWalkChild,
                {emitSharedGet(box, fname + ".obj"), Val::i64(unique ? 1 : 0)});
  }
  B.emitRetVoid();
}

// `ptr Class.__parent(obj self)`: the vtable of the class's superclass,
// `Obj`'s for a class that names none, which Paykan_instance_of follows
// from an object's vtable to test it for a class arm of a `match` (#471).
// A superclass of another module is an extern class, whose vtable address
// may be taken.
void ModuleLowering::emitParent(ast::ClassDecl *node, ast::ClassType *ct) {
  pir::Function *fn = FuncByName.at(node->getName() + kNameSep + kMethodParent);
  FunctionStateGuard fnState(*this, fn, nullptr, ct);
  ast::ClassType *super = ct->getSuperClass();
  if (!super || super->isBuiltin()) {
    B.emitRet(
        B.vtableAddrExtern(externVTable(kPaykanObjectVtable), "vtable.parent"));
    return;
  }
  getOrCreateClass(super);
  B.emitRet(B.vtableAddr(super->getName(), "vtable.parent"));
}

// `void Class.destroy(obj self)`: the user `destroy` body (if any), then a
// release of every ref-typed field and of the references in every
// fixed-size array field.  The runtime frees the object after the destroy
// (or keeps it for its weak references, docs/pir.md §5).
void ModuleLowering::emitDestructor(ast::ClassDecl *node, ast::ClassType *ct) {
  pir::Function *fn =
      FuncByName.at(node->getName() + kNameSep + kMethodDestroy);
  ast::FuncDecl *userDestroy = nullptr;
  for (auto *m : node->getMethods())
    if (m->getName() == kMethodDestroy) {
      userDestroy = m;
      break;
    }

  FunctionStateGuard fnState(*this, fn, nullptr, ct);
  Val self(pir::Operand::value(fn->Params[0]), Type::Obj);

  if (userDestroy && userDestroy->getBody()) {
    // The user body runs inside its own scope with `self` bound.
    ScopeGuard guard(*this);
    pir::LocalId selfLocal = B.addLocal(kSelf, Type::Obj);
    B.store(selfLocal, self);
    CurrentScope->declareUnowned(kSelf, selfLocal, ct);
    emitBody(userDestroy->getBody());
  }
  // A top-level `return` in the user body (its scope cleanup already
  // emitted before it) falls through to the field teardown instead of
  // leaving the destructor, exactly as the former block redirect did.
  // Returns nested in deeper blocks keep their meaning as plain exits.
  {
    auto &stmts = fn->Body.Stmts;
    if (!stmts.empty() && std::holds_alternative<pir::Return>(stmts.back()))
      stmts.pop_back();
  }

  // `__deinit__` (#378): the class's own, then each superclass's, while
  // everything the object holds is still alive.  Each is a class's own
  // function, called directly: this `destroy` is the object's class's.
  // They are the program's code: between `Paykan_deinit_begin` and
  // `Paykan_deinit_end` the object can be referred to, and what they drop
  // is destroyed where it is dropped (src/Runtime/Shared.c).
  Val token;
  for (ast::ClassType *c = ct; c; c = c->getSuperClass()) {
    if (!c->getDeinitMethod())
      continue;
    pir::Function *deinit = lookupOwnMethodFunction(c, kMethodDeinit);
    if (!deinit) {
      reportInternalError("no function for '" + c->getName() + "." +
                          kMethodDeinit + "' called by the destructor of '" +
                          ct->getName() + "'");
      continue;
    }
    if (!token)
      token = callRuntime(kPaykanDeinitBegin, {self}, "deinit");
    B.call(deinit->Name, deinit->Sig, {self});
  }
  if (token)
    callRuntime(kPaykanDeinitEnd, {self, token});

  // Release every ref-typed field (null-safe).
  for (auto &[fname, fty] : allFieldsInOrder(ct)) {
    if (ast::isMemType(fty)) {
      if (memHoldsRefs(fty))
        emitMemRelease(B.fieldAddr(self, ct->getName(), fname, fname + ".addr"),
                       fty);
      continue;
    }
    if (!ast::isCountedRef(fty))
      continue;
    if (ct->isWeakField(fname)) {
      B.weakRelease(B.fieldLoad(self, ct->getName(), fname, Type::Weak, fname));
      continue;
    }
    Val box = B.fieldLoad(self, ct->getName(), fname, Type::Box, fname);
    emitRelease(box);
  }
  B.emitRetVoid();
}

// -- Member assignment / access

Val ModuleLowering::lowerMemberAssignStmt(ast::MemberAssignStmt *node) {
  // A struct's field is written in place (LoweringStruct.cpp).
  if (auto *st = getExprStructType(node->getReceiver()))
    return lowerStructFieldAssign(node, st);
  // A tuple's cell element or `edit` element (the only ones Sema lets
  // through, tuples being immutable): the element holds the cell, written
  // in place as a struct's cell field is, or names the place it writes.
  if (auto *tt = ast::dyn_cast<ast::TupleType>(
          node->getReceiver()->getResolvedType())) {
    const size_t index = std::stoul(node->getFieldName());
    const size_t mark = MemTemps.size();
    Val addr = emitTupleElementAddress(node->getReceiver(), index);
    if (!addr)
      return Val();
    ast::Type *elemTy = tt->getElementType(index);
    if (tt->getElemMode(index) == ast::ParamMode::Inout)
      emitStoreAt(addr, elemTy, node->getValue(), /*reached=*/true);
    else if (!emitAtomicSlotAssign(node, ast::cast<ast::AtomicType>(elemTy),
                                   addr))
      return Val();
    releaseMemTemps(mark);
    return Val();
  }
  Receiver recv = emitReceiver(node->getReceiver(), "obj");
  if (!recv)
    return Val();
  const Val &objPtr = recv.Raw;

  ast::ClassType *ct = getExprClassType(node->getReceiver());
  if (!ct) {
    reportInternalError("an assignment to field '" + node->getFieldName() +
                        "' of a receiver of no class");
    return Val();
  }
  getOrCreateClass(ct);
  ast::Type *fieldASTTy = fieldASTType(ct, node->getFieldName());
  assert(fieldASTTy && "Sema should have verified field exists");

  // A field's first value in `__init__` replaces nothing (emitInitBody).
  // Any other replaces what another reference to the object may reach.
  const bool first = FirstFieldStores.count(node) != 0;
  if (auto *at = ast::dyn_cast<ast::AtomicType>(fieldASTTy)) {
    // An `atomic` field (the prototype): one operation on its cell.
    if (!emitAtomicFieldAssign(node, at, ct, objPtr))
      return Val();
  } else if (ast::isMemType(fieldASTTy)) {
    emitMemAssign(B.fieldAddr(objPtr, ct->getName(), node->getFieldName(),
                              node->getFieldName() + ".addr"),
                  fieldASTTy, node->getValue(), /*reached=*/!first);
  } else if (ct->isWeakField(node->getFieldName())) {
    // A `weak` field takes a weak reference to what the value names, and
    // drops the one it held (null-safe), which a first store has none of.
    Val weak = emitWeakOf(node->getValue(), node->getFieldName() + ".weak");
    if (!weak)
      return Val();
    if (!first)
      B.weakRelease(B.fieldLoad(objPtr, ct->getName(), node->getFieldName(),
                                Type::Weak, "old.field"));
    B.fieldStore(objPtr, ct->getName(), node->getFieldName(), weak);
  } else if (fieldASTTy && ast::isCountedRef(fieldASTTy)) {
    // The slot owns a box: retain/steal the new one, release the old one.
    Val newShared;
    // A unique value flowing into an `atomic` or `mutex` field (the
    // prototype) is frozen, or made a cell, at this store, as one flowing
    // into a variable or a parameter of that form is (emitAsShared).
    const ast::QualForm made = node->getValue()->getMaterialize();
    if (made == ast::QualForm::Atomic || made == ast::QualForm::Mutex) {
      newShared = emitAsShared(node->getValue(), /*lend=*/false);
      if (!newShared)
        return Val();
    } else if (isNoneForOptional(node->getValue()))
      newShared = Val::null(Type::Box);
    if (auto *rhsId = ast::dyn_cast<ast::Identifier>(node->getValue());
        rhsId && !newShared) {
      if (CurrentScope && holdsBox(rhsId->getName())) {
        newShared = loadVarBox(rhsId->getName());
        emitRetain(newShared, /*lend=*/false,
                   CurrentScope->lookupASTType(rhsId->getName()));
      }
    }
    if (!newShared) {
      Val rhs = emitExpr(node->getValue());
      if (!rhs)
        return Val();
      newShared = exprAlreadyShared(node->getValue())
                      ? takeSharedOwnership(node->getValue(), rhs)
                      : emitSharedNew(rhs, "field.shared");
    }

    // Release the old value only if it is non-null, and after the store
    // when a `__deinit__` it runs may reach the field (releaseAfterStore).
    const Val old =
        first ? Val()
              : B.fieldLoad(objPtr, ct->getName(), node->getFieldName(),
                            Type::Box, "old.field");
    auto releaseOld = [&] {
      Val isNull = B.cmp(CmpPred::Eq, old, Val::null(Type::Box), "is.null");
      pir::If *s = B.openIf(isNull, true);
      B.enter(*s->Else);
      emitRelease(old);
      B.leave();
    };
    const bool after = old && releaseAfterStore(fieldASTTy, /*reached=*/true);
    if (old && !after)
      releaseOld();
    B.fieldStore(objPtr, ct->getName(), node->getFieldName(), newShared);
    if (after)
      releaseOld();
  } else {
    Val rhs = emitExpr(node->getValue());
    if (!rhs)
      return Val();
    B.fieldStore(objPtr, ct->getName(), node->getFieldName(),
                 coerceTo(rhs, toPIRType(fieldASTTy)));
  }
  // The last field of an `__init__`'s class has its value: the object
  // becomes one of the class (emitInitBody).
  if (node->completesInit())
    B.vtableStore(objPtr, ct->getName());
  releaseIfOwned(recv.Owned);
  return Val();
}

Val ModuleLowering::lowerMemberAccessExpr(ast::MemberAccessExpr *node) {
  // A field held in memory: its address, in its object (or in its struct).
  if (ast::isMemType(node->getResolvedType()))
    return emitMemAddress(node);
  // A struct's field is read in place (LoweringStruct.cpp).
  if (auto *st = getExprStructType(node->getReceiver()))
    return lowerStructFieldRead(node, st);
  // A call-rooted receiver (`makeH().a`) is a fresh +1 box torn down after
  // the read; a ref-typed field is retained first so it survives.
  Receiver recv = emitReceiver(node->getReceiver(), "obj");
  if (!recv)
    return Val();
  const Val &objPtr = recv.Raw;

  ast::ClassType *ct = getExprClassType(node->getReceiver());
  if (!ct) {
    reportInternalError("a read of field '" + node->getFieldName() +
                        "' of a receiver of no class");
    return Val();
  }
  getOrCreateClass(ct);
  ast::Type *fieldASTTy = fieldASTType(ct, node->getFieldName());
  assert(fieldASTTy && "Sema should have verified field exists");
  // An `atomic` field (the prototype): its cell as a handle, or its value.
  if (auto *at = ast::dyn_cast<ast::AtomicType>(fieldASTTy)) {
    Val cell = B.fieldLoad(objPtr, ct->getName(), node->getFieldName(),
                           Type::Box, node->getFieldName() + ".cell");
    Val out = node->isAtomicHandle() ? cell
                                     : emitAtomicLoad(at->getInnerType(), cell,
                                                      node->getFieldName());
    // A temporary's cell, as a handle, outlives the temporary; a held read
    // has a reference of its own (exprProducesFreshBox).
    if (node->isAtomicHandle() && (recv.Owned.isOwned() || isHeldRead(node)))
      emitRetain(cell, /*lend=*/false, fieldASTTy);
    releaseIfOwned(recv.Owned);
    return out;
  }
  const bool weak = ct->isWeakField(node->getFieldName());
  Type fieldTy = weak ? Type::Weak : toPIRType(fieldASTTy);
  if (fieldTy == Type::Void)
    fieldTy = Type::Box;

  Val fieldVal = B.fieldLoad(objPtr, ct->getName(), node->getFieldName(),
                             fieldTy, node->getFieldName(),
                             fieldTy == Type::Box && isStableRead(node));
  // A `weak` field reads as a fresh +1 box, or null once the object is
  // gone (exprProducesFreshBox).
  if (weak)
    fieldVal = B.weakLoad(fieldVal, node->getFieldName());
  // The field of a temporary, or a held read (noteBorrowedReads), is a +1
  // box (exprProducesFreshBox).
  if (ast::isCountedRef(fieldASTTy) && !weak &&
      (recv.Owned.isOwned() || isHeldRead(node)))
    emitRetain(fieldVal, /*lend=*/false, fieldASTTy);
  releaseIfOwned(recv.Owned);
  return fieldVal;
}

} // namespace paykan::lowering
