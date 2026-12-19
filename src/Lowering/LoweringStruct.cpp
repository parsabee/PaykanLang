// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// AST -> PIR lowering: structs (docs/language/11-structs.md).
//
// A struct is a tuple of its fields to the lowering (ast::StructType is a
// TupleType): a value held in memory (LoweringMem.cpp), copied, retained and
// released as a tuple is, printed and compared through a layout that also
// holds its name and its fields' names (Runtime.h, "Structs").  What is the
// struct's own:
//
//   * its fields are read and written in place, at their offsets, as a
//     tuple's elements are (a field of a reference type owns its box);
//   * its methods are the functions `S.m(self: ptr, ...)`, called directly:
//     `self` is the address of the receiver's storage (a variable's, a
//     field's, an element's, or a temporary's), so a method that is not a
//     `view fn` changes the receiver itself, as an `inout` parameter does;
//   * its constructor is the function `S(..., out: ptr)`: it zeroes the
//     value at `out`, where the caller's temporary is (a result held in
//     memory, as for any function), and runs `S.__init__` on it.

#include "LoweringInternal.h"
#include "Names.h"

#include <cassert>
#include <utility>

namespace paykan::lowering {

using namespace names;
using pir::Type;

// -- Signatures

pir::Signature ModuleLowering::structMethodSignature(ast::MethodDecl *md) {
  // The receiver's address first; the parameters as a class method's (a
  // reference consumed as a box); a result held in memory written where a
  // last parameter points, an `inout` one its storage's address.
  pir::Signature sig;
  sig.Params.push_back(Type::Ptr);
  for (size_t i = 0; i < md->getNumParams(); ++i) {
    appendParamTypes(sig.Params, md->getParamTypes()[i],
                     md->getParamModes().mode(i));
    if (sig.Params.back() == Type::Void)
      sig.Params.back() = Type::Box;
  }
  sig.Ret = md->getReturnType()
                ? toPIRType(canonicalizeDeclType(md->getReturnType()))
                : Type::Void;
  if (md->getParamModes().Result == ast::ParamMode::Inout) {
    sig.Ret = Type::Ptr;
  } else if (ast::isMemType(md->getReturnType())) {
    sig.Params.push_back(Type::Ptr);
    sig.Ret = Type::Void;
  }
  return sig;
}

pir::Signature ModuleLowering::structConstructorSignature(ast::StructType *st) {
  pir::Signature sig;
  if (auto *initMd = st->findMethod(kMethodInit))
    for (size_t i = 0; i < initMd->getNumParams(); ++i) {
      appendParamTypes(sig.Params, initMd->getParamTypes()[i],
                       initMd->getParamModes().mode(i));
      if (sig.Params.back() == Type::Void)
        sig.Params.back() = Type::Box;
    }
  sig.Params.push_back(Type::Ptr); // the value to make
  sig.Ret = Type::Void;
  return sig;
}

// -- Declarations and bodies

void ModuleLowering::declareStruct(ast::StructDecl *sd) {
  auto *st = ASTCtx.lookupStructType(sd->getName());
  assert(st && "StructType must have been registered by Sema");
  for (auto *funcDecl : sd->getMethods()) {
    auto *md = st->findMethod(funcDecl->getName());
    if (!md)
      continue;
    pir::Function *fn =
        getOrCreateFunction(sd->getName() + kNameSep + funcDecl->getName(),
                            structMethodSignature(md));
    fn->Params[0].Name = kSelf;
    nameParams(*fn, 1, funcDecl->getParams());
    Bodies[fn->Name] = funcDecl;
    BodyOwners[funcDecl] = st;
  }
  pir::Function *ctor =
      getOrCreateFunction(sd->getName(), structConstructorSignature(st));
  for (auto *m : sd->getMethods())
    if (m->getName() == kMethodInit)
      nameParams(*ctor, 0, m->getParams());
  ctor->Params.back().Name = "out";
}

void ModuleLowering::lowerStructMethod(ast::StructDecl *sd, ast::StructType *st,
                                       ast::FuncDecl *funcDecl) {
  auto *md = st->findMethod(funcDecl->getName());
  if (!md)
    return;
  pir::Function *fn =
      FuncByName.at(sd->getName() + kNameSep + funcDecl->getName());
  ast::Type *resultTy = md->getReturnType();
  if (funcDecl->isAsync()) {
    resultTy = canonicalizeDeclType(funcDecl->getReturnType());
    pir::Function *task = declareAsyncTask(fn, resultTy, AsyncReceiver::Struct);
    task->Params[0].Name = kSelf;
    nameParams(*task, 1, funcDecl->getParams());
    emitAsyncStart(*fn, *task, md->getParamTypes(), funcDecl->getParams(),
                   AsyncReceiver::Struct);
    fn = task;
  }
  FunctionStateGuard fnState(*this, fn, resultTy, /*methodClassTy=*/nullptr);
  // The `self` of an `__init__` is the value it makes, which no other code
  // has yet (variableMayBeReached).
  const pir::Function *outerInit = std::exchange(
      StructInit, funcDecl->getName() == kMethodInit ? fn : StructInit);
  {
    ScopeGuard guard(*this);
    // `self` names the receiver's storage, as an `inout` parameter of the
    // struct's type names its caller's.
    declareMemParam(kSelf, fn->Params[0], st, ast::ParamMode::Inout);
    size_t at = 1;
    for (size_t i = 0; i < funcDecl->getParams().size(); ++i)
      at += declareParam(funcDecl->getParams()[i].getName(), fn->Params, at,
                         md->getParamTypes()[i], funcDecl->getParams()[i].Mode,
                         funcDecl->getParams()[i].Qual);
    emitBody(funcDecl->getBody());
  }
  StructInit = outerInit;
  emitImplicitReturn(fn->Sig);
}

// A copy of an import's instantiation (readImportedCopies) is that module's,
// which the program links, but its file keeps of a copy it does not expose
// only what its own code reaches (docs/design/pkm.md §5.13): the
// `mem::Buffer<Str>` behind `collections::List<Str>`'s private field has no
// `grow`, which this module may call.  A method the exporting module does
// not define is this module's to emit, from the copy Sema checked, as a
// shared copy of its own: the program keeps one of each.
void ModuleLowering::declareDroppedCopyMethods() {
  // And the instantiations of generic methods (#353) on a type another
  // module defines, which are this module's to emit the same way: a module
  // that made the same one defines it, and any other leaves it to its
  // callers.
  std::vector<ast::StructDecl *> structs = SemaCtx.ImportedInstanceStructs;
  structs.insert(structs.end(), SemaCtx.ForeignMethodStructs.begin(),
                 SemaCtx.ForeignMethodStructs.end());
  std::vector<ast::ClassDecl *> classes = SemaCtx.ImportedInstanceClasses;
  classes.insert(classes.end(), SemaCtx.ForeignMethodClasses.begin(),
                 SemaCtx.ForeignMethodClasses.end());
  for (ast::StructDecl *sd : structs) {
    ast::StructType *st = ASTCtx.lookupStructType(sd->getName());
    const std::string *origin = st ? typeOrigin(sd->getName()) : nullptr;
    if (!origin || *origin == Mod.Name)
      continue;
    auto modIt = PL.ByName.find(*origin);
    const pir::Module *def = modIt == PL.ByName.end() ? nullptr : modIt->second;
    for (ast::FuncDecl *funcDecl : sd->getMethods()) {
      ast::MethodDecl *md = st->findMethod(funcDecl->getName());
      if (!md || !funcDecl->getBody())
        continue;
      const std::string symbol = sd->getName() + kNameSep + funcDecl->getName();
      const pir::Function *f = def ? def->findFunction(symbol) : nullptr;
      if ((f && def->defines(*f)) || FuncByName.count(symbol))
        continue;
      pir::Function *fn =
          getOrCreateFunction(symbol, structMethodSignature(md));
      fn->Params[0].Name = kSelf;
      nameParams(*fn, 1, funcDecl->getParams());
      DroppedCopyMethods.emplace_back(sd, funcDecl);
      DroppedCopyFunctions.insert(symbol);
    }
  }
  // A class copy's `impl` methods, the same way: `gen::Box<int>` made by a
  // module that calls none of them has none in its file.
  for (ast::ClassDecl *cd : classes) {
    ast::ClassType *ct = ASTCtx.lookupClassType(cd->getName());
    const std::string *origin = ct ? typeOrigin(cd->getName()) : nullptr;
    if (!origin || *origin == Mod.Name)
      continue;
    auto modIt = PL.ByName.find(*origin);
    const pir::Module *def = modIt == PL.ByName.end() ? nullptr : modIt->second;
    for (ast::FuncDecl *funcDecl : cd->getMethods()) {
      ast::MethodDecl *md = ct->findMethod(funcDecl->getName());
      if (!md || !md->isImpl() || !funcDecl->getBody() ||
          ct->implOwner(funcDecl->getName()) != ct)
        continue;
      const std::string symbol = cd->getName() + kNameSep + funcDecl->getName();
      const pir::Function *f = def ? def->findFunction(symbol) : nullptr;
      if ((f && def->defines(*f)) || FuncByName.count(symbol))
        continue;
      pir::Function *fn = getOrCreateFunction(symbol, methodSignature(md));
      fn->Params[0].Name = kSelf;
      nameParams(*fn, 1, funcDecl->getParams());
      Bodies[fn->Name] = funcDecl;
      BodyOwners[funcDecl] = ct;
      DroppedClassCopyMethods.emplace_back(cd, funcDecl);
      DroppedCopyFunctions.insert(symbol);
    }
  }
}

void ModuleLowering::lowerDroppedCopyMethods() {
  for (auto &[sd, funcDecl] : DroppedCopyMethods)
    lowerStructMethod(sd, ASTCtx.lookupStructType(sd->getName()), funcDecl);
  for (auto &[cd, funcDecl] : DroppedClassCopyMethods)
    lowerClassMethod(cd, ASTCtx.lookupClassType(cd->getName()), funcDecl);
}

Val ModuleLowering::lowerStructDecl(ast::StructDecl *sd) {
  auto *st = ASTCtx.lookupStructType(sd->getName());
  assert(st && "StructType must have been registered by Sema");
  declareStruct(sd);

  // 1. Method bodies.
  for (auto *funcDecl : sd->getMethods())
    lowerStructMethod(sd, st, funcDecl);

  // 2. The constructor: the value starts out all zero (so an optional field
  //    `__init__` leaves alone is None, and a reference field it assigns
  //    releases nothing), then `__init__` fills it in.
  pir::Function *ctorFn = FuncByName.at(sd->getName());
  FunctionStateGuard fnState(*this, ctorFn, nullptr, nullptr);
  Val out(pir::Operand::value(ctorFn->Params.back()), Type::Ptr);
  B.memZero(out, Val::i64(memLayout(st).Size));
  if (st->findMethod(kMethodInit)) {
    pir::Function *initFn = lookupTypeFunction(
        sd->getName(), sd->getName() + kNameSep + kMethodInit);
    assert(initFn && "__init__ must have been declared with the struct");
    std::vector<Val> initArgs = {out};
    for (size_t i = 0; i + 1 < ctorFn->Params.size(); ++i)
      initArgs.push_back(
          Val(pir::Operand::value(ctorFn->Params[i]), ctorFn->Params[i].Ty));
    B.call(initFn->Name, initFn->Sig, initArgs);
  }
  // A value of a struct with a `__deinit__` from here (deinitFlagOffset).
  if (st->getDeinitMethod())
    B.ptrStore(B.ptrAdd(out, Val::i64(deinitFlagOffset(st)), "live.addr"),
               Val::boolean(true));
  B.emitRetVoid();
  return Val();
}

// -- Fields

ast::StructType *ModuleLowering::getExprStructType(ast::Expr *e) {
  ast::Type *ty = e->getResolvedType();
  if (auto *id = ast::dyn_cast<ast::Identifier>(e); id && CurrentScope)
    if (ast::Type *t = CurrentScope->lookupASTType(id->getName()))
      ty = t;
  if (!ty)
    return nullptr;
  if (auto *st = ast::dyn_cast<ast::StructType>(canonicalizeDeclType(ty)))
    return st;
  return nullptr;
}

Val ModuleLowering::lowerStructFieldRead(ast::MemberAccessExpr *node,
                                         ast::StructType *st) {
  int idx = st->fieldIndex(node->getFieldName());
  assert(idx >= 0 && "Sema should have verified the field exists");
  // Read in place; a temporary's field, or a held one, is a +1 box
  // (exprProducesFreshBox).
  size_t mark = MemTemps.size();
  Val addr =
      emitTupleElementAddress(node->getReceiver(), static_cast<size_t>(idx));
  if (!addr)
    return Val();
  // A cell field: the slot holds the cell, so the read is the cell itself
  // where one is wanted, and otherwise an atomic load of what it holds.
  if (auto *at = ast::dyn_cast<ast::AtomicType>(
          st->getElementType(static_cast<size_t>(idx)))) {
    Val cell = B.ptrLoad(addr, Type::Box, node->getFieldName() + ".cell");
    // The cell itself leaves with a reference of its own where the read is a
    // temporary's (exprProducesFreshBox); its value needs none.
    Val out = node->isAtomicHandle() ? cell
                                     : emitAtomicLoad(at->getInnerType(), cell,
                                                      node->getFieldName());
    if (node->isAtomicHandle() && exprProducesFreshBox(node))
      emitRetain(cell, /*lend=*/false, at);
    releaseMemTemps(mark);
    return out;
  }
  return ownElementRead(
      node, emitElementLoad(addr, node->getResolvedType(), isStableRead(node)),
      mark);
}

Val ModuleLowering::lowerStructFieldAssign(ast::MemberAssignStmt *node,
                                           ast::StructType *st) {
  int idx = st->fieldIndex(node->getFieldName());
  assert(idx >= 0 && "Sema should have verified the field exists");
  ast::Type *fieldTy = st->getElementType(static_cast<size_t>(idx));
  size_t mark = MemTemps.size();
  Val addr =
      emitTupleElementAddress(node->getReceiver(), static_cast<size_t>(idx));
  if (!addr)
    return Val();
  if (auto *at = ast::dyn_cast<ast::AtomicType>(fieldTy)) {
    if (!emitAtomicSlotAssign(node, at, addr))
      return Val();
    releaseMemTemps(mark);
    return Val();
  }
  if (ast::isMemType(fieldTy)) {
    emitMemAssign(addr, fieldTy, node->getValue(),
                  placeMayBeReached(node->getReceiver()));
  } else if (ast::isCountedRef(fieldTy)) {
    // The slot owns a box: the new reference is taken before the old one
    // goes (`p.s = p.s;`); a zeroed slot's null box releases as nothing.
    if (Val box = emitAsShared(node->getValue())) {
      Val old = B.ptrLoad(addr, Type::Box, "old");
      B.ptrStore(addr, box);
      emitRelease(old);
    }
  } else if (Val v = emitExpr(node->getValue())) {
    B.ptrStore(addr, coerceTo(v, toPIRType(fieldTy)));
  }
  releaseMemTemps(mark);
  return Val();
}

// -- Method calls

ast::Type *ModuleLowering::bufferElementType(ast::StructType *st) {
  // On Sema's word (SemaContext::BufferTypes): which module declares the
  // struct is its to know, and a struct of a program with the name and the
  // shape holds whatever object the program gives it.
  if (!SemaCtx.BufferTypes.count(st->getName()))
    return nullptr;
  const ast::MethodDecl *at = st->findMethod("at");
  return at ? at->getReturnType() : nullptr;
}

bool ModuleLowering::isBufferReadInPlace(ast::MethodCallExpr *mc) {
  ast::StructType *st = getExprStructType(mc->getReceiver());
  ast::Type *elem = st ? bufferElementType(st) : nullptr;
  if (!elem)
    return false;
  const std::string &m = mc->getMethodName();
  if (m == names::kMethodLength)
    return mc->getNumArguments() == 0;
  if ((m != "at" && m != "get") || mc->getNumArguments() != 1)
    return false;
  // A number: an 8-byte slot in the buffer, loaded as the i64 or f64 it is
  // held as (ExprEmitter::emitBufferRead).
  const pir::Type et = toPIRType(elem);
  return et == pir::Type::I64 || et == pir::Type::F64;
}

ast::Expr *ModuleLowering::bufferReadBox(ast::MethodCallExpr *mc) {
  if (!isBufferReadInPlace(mc))
    return nullptr;
  ast::StructType *st = getExprStructType(mc->getReceiver());
  auto *get = ast::dyn_cast<ast::MethodCallExpr>(mc->getReceiver());
  if (!get || get->getNumArguments() != 0 ||
      (get->getMethodName() != "value" && get->getMethodName() != "get"))
    return nullptr;
  // The standard library's box (SemaContext::BoxTypes), whose `value()` and
  // `get()` are its field: a class of a program with a `__data` and methods
  // of those names returns what it likes.
  ast::ClassType *ct = getExprClassType(get->getReceiver());
  if (!ct || !SemaCtx.BoxTypes.count(ct->getName()))
    return nullptr;
  const auto *fst = ast::dyn_cast<ast::StructType>(ct->findField("__data"));
  return fst && fst->getName() == st->getName() ? get->getReceiver() : nullptr;
}

bool ModuleLowering::runsNoCode(ast::Expr *e) {
  auto scalar = [](const ast::Expr *x) {
    return ast::isa<ast::BuiltinType>(x->getResolvedType());
  };
  if (ast::isa<ast::IntegerLiteral>(e) || ast::isa<ast::FloatLiteral>(e) ||
      ast::isa<ast::BoolLiteral>(e) || ast::isa<ast::CharLiteral>(e))
    return true;
  if (auto *id = ast::dyn_cast<ast::Identifier>(e))
    return !id->isFunctionRef();
  if (auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e))
    return runsNoCode(ma->getReceiver());
  if (auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e))
    return runsNoCode(ti->getTuple());
  if (auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    ast::Type *arrTy = se->getArray()->getResolvedType();
    return (ast::isa<ast::FixedArrayType>(arrTy) ||
            ast::isa<ast::SliceType>(arrTy)) &&
           runsNoCode(se->getArray()) && runsNoCode(se->getIndex());
  }
  if (auto *u = ast::dyn_cast<ast::UnaryExpr>(e))
    return u->getOpcode() != ast::UnaryOpcode::Move &&
           u->getOpcode() != ast::UnaryOpcode::Await && scalar(u) &&
           runsNoCode(u->getOperand());
  // `==` of objects calls `equals`, and `+` of strings makes one.
  if (auto *b = ast::dyn_cast<ast::BinaryExpr>(e))
    return scalar(b->getLHS()) && scalar(b->getRHS()) &&
           runsNoCode(b->getLHS()) && runsNoCode(b->getRHS());
  if (auto *t = ast::dyn_cast<ast::TernaryExpr>(e))
    return runsNoCode(t->getCondition()) && runsNoCode(t->getTrueExpr()) &&
           runsNoCode(t->getFalseExpr());
  // `unsigned<int>(i)` & co.: no call of the program (BorrowedReads).
  if (auto *ce = ast::dyn_cast<ast::CallExpr>(e)) {
    ast::Type *target = nullptr;
    ast::Type *source = nullptr;
    return conversionTypes(ce->getCalleeName(), target, source) &&
           ast::isa<ast::BuiltinType>(target) &&
           ast::isa<ast::BuiltinType>(source) &&
           ce->getArguments().size() == 1 && runsNoCode(ce->getArguments()[0]);
  }
  // Another buffer's length or number, or an array's or a slice's length.
  if (auto *mc = ast::dyn_cast<ast::MethodCallExpr>(e)) {
    ast::Type *rt = mc->getReceiver()->getResolvedType();
    if (mc->getMethodName() == names::kMethodLength &&
        mc->getNumArguments() == 0 &&
        (ast::isa<ast::FixedArrayType>(rt) || ast::isa<ast::SliceType>(rt)))
      return runsNoCode(mc->getReceiver());
    if (!isBufferReadInPlace(mc))
      return false;
    ast::Expr *box = bufferReadBox(mc);
    return runsNoCode(box ? box : mc->getReceiver()) &&
           (mc->getNumArguments() == 0 || runsNoCode(mc->getArguments()[0]));
  }
  return false;
}

Val ModuleLowering::ExprEmitter::emitValueMethodCall(ast::MethodCallExpr *node,
                                                     ast::Type *owner,
                                                     bool wantAddress) {
  const std::string &mname = node->getMethodName();
  const std::string &ownerName = ModuleLowering::valueTypeName(owner);
  ast::MethodTable *table = owner->methods();
  ast::MethodDecl *method = table ? table->find(mname) : nullptr;
  pir::Function *fn =
      method ? L.lookupTypeFunction(ownerName, ownerName + kNameSep + mname)
             : nullptr;
  if (!fn) {
    L.reportInternalError(
        "no function for method '" + mname + "' of " +
        std::string(ast::isa<ast::EnumType>(owner) ? "enum" : "struct") + " '" +
        ownerName + "'");
    return Val();
  }
  // The receiver's storage, for the whole call: a variable's, a field's or
  // an element's own bytes, or a temporary's, released after the call.
  size_t mark = L.MemTemps.size();
  std::vector<Val> keep;
  Val self = L.emitReceiverAddress(node->getReceiver(), owner, keep,
                                   node->readsCellReceiver());
  if (!self)
    return Val();
  // An awaited `view fn` of storage another task may change while this one
  // waits is lent the value it has now (Sema::checkAsyncMethodCall).
  if (node->snapshotsReceiver()) {
    self = L.copyToTemporary(self, owner, "lent");
    if (L.memHoldsRefs(owner))
      L.MemTemps.emplace_back(self, owner);
  }
  std::vector<Val> args;
  std::vector<ExprValue> ownedArgs;
  // An `inout` result may be in an object the receiver's storage holds, as
  // in one an `inout` argument's does.
  InoutPlaces places;
  if (node->isInoutResult())
    places.emplace_back(self, owner);
  TryHoldMark tryHolds(L);
  if (!emitMethodArgs(node, method, fn->Sig, /*userDefined=*/true, args,
                      ownedArgs, keep, places))
    return Val();
  args.insert(args.begin(), self);
  Val slot;
  if (ast::isMemType(node->getResolvedType()) && fn->Sig.Ret != Type::Ptr) {
    slot = L.emitMemResultSlot(node->getResolvedType());
    args.push_back(slot);
  }
  Val result = L.B.call(fn->Name, fn->Sig, args, "mcall");
  for (const auto &ev : ownedArgs)
    L.releaseIfOwned(ev);
  if (result && result.Ty == Type::Ptr &&
      !ast::isa<ast::TaskType>(node->getResolvedType())) // an `inout` result
    return L.takeInoutResult(result, node, wantAddress, keep, mark, places);
  // Awaited here, the task reads the receiver until then.
  if (L.AwaitedCall == node &&
      ast::isa<ast::TaskType>(node->getResolvedType())) {
    L.AfterAwait = [&L = L, keep, mark] {
      L.releaseAfterCall(keep);
      L.releaseMemTemps(mark);
    };
    return result;
  }
  L.releaseAfterCall(keep);
  L.releaseMemTemps(mark);
  if (slot)
    return slot;
  return result;
}

} // namespace paykan::lowering
