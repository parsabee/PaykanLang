// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// AST -> PIR lowering: enums (docs/language/07-enums.md).
//
// An enum whose variants have no fields is its variant's index, an i64.  A
// tagged union (`enum E { A, B(x: int, s: Str) }`) is a value held in memory
// (LoweringMem.cpp), laid out as the tuple enumCarrier() gives: its tag, then
// each variant's fields, a struct, one after another.  A value has its
// variant's fields set and every other variant's all zeros, so a copy's
// retains and a release's releases are a tuple's (a null reference is
// skipped), and a container's type descriptor marks each reference in it
// nullable; all zeros is the first variant with zero fields, so the
// descriptor tells storage never set by the tag and that variant's words
// when those are no value (emitTypeDescriptor).  What is the enum's own:
//
//   * a variant is made in place (`E::B(1, s)`): zeros, the tag, then each
//     field initialised as a struct's is;
//   * a match switches on the tag; an arm's binding (`b: B { ... }`) is a
//     copy of the variant's fields, which with `inout` goes back to the
//     subject as variant B;
//   * its text and equality are the runtime's, through a layout of every
//     variant's name and fields (Runtime.h, "Enums").  An enum without
//     fields is written to a local first, so both kinds share them.

#include "LoweringInternal.h"
#include "Names.h"

#include <cassert>

namespace paykan::lowering {

using namespace names;
using pir::CmpPred;
using pir::Type;

namespace {

/// The variant the enum match arm @p arm names (its type-name stub).
std::string armVariant(const ast::MatchArm *arm) {
  if (auto *stub = ast::dyn_cast<ast::ClassType>(arm->getArmType()))
    return stub->getName();
  if (auto *et = ast::dyn_cast<ast::EnumType>(arm->getArmType()))
    return et->getName();
  return "";
}

} // namespace

// static
bool ModuleLowering::isVariantExpr(const ast::Expr *expr) {
  if (const auto *call = ast::dyn_cast<ast::CallExpr>(expr))
    return call->getVariantEnum() != nullptr;
  const auto *ev = ast::dyn_cast<ast::EnumValueExpr>(expr);
  return ev && !ev->getFunctionRef() &&
         ast::isPayloadEnum(ev->getResolvedType());
}

ast::TupleType *ModuleLowering::enumCarrier(ast::EnumType *et) {
  auto [it, added] = EnumCarriers.try_emplace(et, nullptr);
  if (added) {
    std::vector<ast::Type *> elems{ASTCtx.getIntTy()};
    for (size_t i = 0; i < et->getNumVariants(); ++i)
      if (ast::StructType *payload = et->getPayload(i))
        elems.push_back(payload);
    it->second = ASTCtx.getTupleType(std::move(elems));
  }
  return it->second;
}

int64_t ModuleLowering::variantPayloadOffset(ast::EnumType *et, size_t i) {
  size_t element = 1; // after the tag
  for (size_t k = 0; k < i; ++k)
    if (et->getPayload(k))
      ++element;
  return tupleElementOffset(enumCarrier(et), element);
}

void ModuleLowering::emitVariantInit(ast::CallExpr *call, const Val &dst) {
  ast::EnumType *et = call->getVariantEnum();
  const size_t idx = call->getVariantIndex();
  ast::StructType *payload = et->getPayload(idx);
  assert(payload && "Sema makes a variant without fields an EnumValueExpr");
  B.memZero(dst, Val::i64(memLayout(et).Size));
  B.ptrStore(dst, Val::i64(static_cast<int64_t>(idx)));
  Val fields =
      B.ptrAdd(dst, Val::i64(variantPayloadOffset(et, idx)), "variant.addr");
  for (size_t i = 0; i < call->getNumArguments(); ++i) {
    int64_t off = tupleElementOffset(payload, i);
    emitElementInit(call->getArguments()[i], payload->getElementType(i),
                    off == 0 ? fields
                             : B.ptrAdd(fields, Val::i64(off), "field.addr"));
  }
}

Val ModuleLowering::emitEnumLayout(ast::EnumType *et,
                                   std::vector<ast::Type *> &customs) {
  std::vector<int64_t> words;
  appendEnumLayout(words, et, customs);
  return internLayout(InternedEnumLayouts, kEnumLayoutGlobalName,
                      std::move(words));
}

Val ModuleLowering::emitEnumToStringAt(const Val &addr, ast::EnumType *et) {
  std::vector<ast::Type *> customs;
  Val layout = emitEnumLayout(et, customs);
  return callRuntime(kPaykanEnumToString,
                     {addr, layout, emitSlotTable(customs, /*text=*/true)},
                     "enum.str");
}

Val ModuleLowering::emitEnumToString(ast::Expr *e) {
  auto *et = ast::cast<ast::EnumType>(e->getResolvedType());
  size_t mark = MemTemps.size();
  Val addr;
  if (ast::isPayloadEnum(et)) {
    addr = emitMemAddress(e);
  } else if (Val v = emitExpr(e)) {
    pir::LocalId tag = B.addLocal("enum", Type::I64);
    B.store(tag, v);
    addr = B.localAddr(tag, "enum.addr");
  }
  if (!addr)
    return Val();
  Val str = emitEnumToStringAt(addr, et);
  releaseMemTemps(mark);
  trackStringTemp(str);
  return str;
}

Val ModuleLowering::emitEnumEquals(ast::Expr *a, ast::Expr *b) {
  size_t mark = MemTemps.size();
  Val pa = emitMemAddress(a);
  Val pb = pa ? emitMemAddress(b) : Val();
  if (!pb)
    return Val();
  ast::EnumType *et = payloadEnum(a->getResolvedType());
  // An enum's own `equals` (Equatable); a result's carrier writes none.
  if (ownSlotMethod(et, kMethodEquals)) {
    Val eq = emitOwnEquals(et, pa, pb);
    releaseMemTemps(mark);
    return eq;
  }
  std::vector<ast::Type *> customs;
  Val layout = emitEnumLayout(et, customs);
  Val eq = callRuntime(kPaykanEnumEquals,
                       {pa, pb, layout, emitSlotTable(customs, /*text=*/false)},
                       "enum.eq");
  releaseMemTemps(mark);
  return B.cmp(CmpPred::Ne, eq, Val::i64(0), "eq");
}

Val ModuleLowering::emitPayloadEnumMatch(ast::MatchStmt *node) {
  auto *et = ast::cast<ast::EnumType>(node->getSubject()->getResolvedType());
  // The subject, copied into a slot of the match's scope: its references are
  // held until the match ends, on every way out of it.  With a `b: inout B`
  // arm it is read from its storage, where b goes back (emitMatchPlace).
  ScopeGuard matchGuard(*this);
  MemLayout l = memLayout(et);
  pir::LocalId subj = B.addMemLocal("match.subj", l.Size, l.Align);
  Val addr = B.localAddr(subj, "match.subj.addr");
  std::optional<pir::LocalId> place;
  // Read for its tag alone: nothing is held.
  const bool holdsNothing = matchHoldsNothing(node);
  Val tag;
  if (holdsNothing) {
    const size_t mark = MemTemps.size();
    addr = emitMemAddress(node->getSubject());
    if (!addr)
      return Val();
    tag = B.ptrLoad(addr, Type::I64, "enum.tag");
    releaseMemTemps(mark);
  } else {
    if (!emitMemMatchSubject(node, addr, place))
      return Val();
    CurrentScope->declare("match.subj", subj, et);
    tag = B.ptrLoad(addr, Type::I64, "enum.tag");
  }

  pir::Switch *s = B.openSwitch(tag);
  for (ast::MatchArm *arm : node->getArms()) {
    if (arm->isWildcard())
      continue;
    const int64_t idx = et->findVariant(armVariant(arm));
    assert(idx >= 0 && "Sema should have verified the variant exists");
    B.enter(B.addCase(s, Val::i64(idx)));
    if (!arm->hasBinding()) {
      if (!holdsNothing)
        dropMatchSlot(addr, et);
      emitMatchArmBody(arm);
      B.leave();
      continue;
    }
    {
      ScopeGuard armGuard(*this);
      const std::string &name = arm->getBinding();
      ast::StructType *payload = et->getPayload(static_cast<size_t>(idx));
      const int64_t off = variantPayloadOffset(et, static_cast<size_t>(idx));
      // The binding's own copy of the variant's fields; `b: inout B` writes
      // it back as variant B after its last use (bindInoutArm).
      MemLayout pl = memLayout(payload);
      pir::LocalId local = B.addMemLocal(name, pl.Size, pl.Align);
      if (arm->getMode() == ast::ParamMode::View)
        B.markView(local);
      Val own = B.localAddr(local, name + ".addr");
      Val from = B.ptrAdd(addr, Val::i64(off), "variant.addr");
      B.memCopy(own, from, Val::i64(pl.Size));
      takeFromMatchSlot(arm, own, from, payload);
      CurrentScope->declare(name, local, payload);
      if (arm->getMode() == ast::ParamMode::Inout && place)
        bindInoutArm(arm, local, *place, placeMayBeReached(node->getSubject()),
                     et, payload, off, Val::i64(idx));
      emitArmBody(arm);
    }
    B.leave();
  }
  if (ast::MatchArm *wildcard = findWildcardArm(node)) {
    B.enter(B.addDefault(s));
    if (!holdsNothing)
      dropMatchSlot(addr, et);
    emitMatchArmBody(wildcard);
    B.leave();
  }
  return Val();
}

// -- Methods (#578)
//
// An enum's methods are the functions `E.m(self: ptr, ...)`, as a struct's
// are: `self` is the address of the receiver's storage, so a method that is
// not a `view fn` changes the receiver itself.  An enum without fields is an
// i64 in that storage, a tagged union the bytes enumCarrier() lays out.

ast::EnumType *ModuleLowering::getExprEnumType(ast::Expr *e) {
  ast::Type *ty = e->getResolvedType();
  if (auto *id = ast::dyn_cast<ast::Identifier>(e); id && CurrentScope)
    if (ast::Type *t = CurrentScope->lookupASTType(id->getName()))
      ty = t;
  if (!ty)
    return nullptr;
  return ast::dyn_cast<ast::EnumType>(canonicalizeDeclType(ty));
}

const std::string &ModuleLowering::valueTypeName(const ast::Type *ty) {
  if (const auto *et = ast::dyn_cast<ast::EnumType>(ty))
    return et->getName();
  return ast::cast<ast::StructType>(ty)->getName();
}

bool ModuleLowering::receiverIsPlace(const ast::Expr *recv) {
  return ast::isa<ast::Identifier>(recv) ||
         ast::isa<ast::MemberAccessExpr>(recv) ||
         ast::isa<ast::SubscriptExpr>(recv) ||
         ast::isa<ast::TupleIndexExpr>(recv);
}

Val ModuleLowering::emitReceiverAddress(ast::Expr *recv, ast::Type *owner,
                                        std::vector<Val> &keep,
                                        bool readsCell) {
  // A value held in memory: its bytes, a temporary's included.
  if (ast::isMemType(owner))
    return emitMemAddress(recv);
  if (!readsCell) {
    // A tuple's element: its address in the tuple's bytes (a tuple is never
    // assigned to, so Sema lets a `view fn` alone reach one).
    if (auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(recv))
      return emitTupleElementAddress(ti->getTuple(), ti->getIndex());
    // A place of its own: its storage, which the method may assign to.
    if (receiverIsPlace(recv))
      return emitInoutArg(recv, keep);
  }
  // A temporary (a variant, a call's result, a cell's tag): a slot of its
  // own, which nothing reads after the call.
  Val v = emitExpr(recv);
  if (!v)
    return Val();
  pir::LocalId slot = B.addLocal("recv", v.Ty);
  B.store(slot, v);
  return B.localAddr(slot, "recv.addr");
}

void ModuleLowering::declareEnum(ast::EnumDecl *ed) {
  auto *et = ASTCtx.lookupEnumType(ed->getName());
  if (!et)
    return;
  for (auto *funcDecl : ed->getMethods()) {
    auto *md = et->findMethod(funcDecl->getName());
    if (!md)
      continue;
    pir::Function *fn =
        getOrCreateFunction(ed->getName() + kNameSep + funcDecl->getName(),
                            structMethodSignature(md));
    fn->Params[0].Name = kSelf;
    nameParams(*fn, 1, funcDecl->getParams());
    Bodies[fn->Name] = funcDecl;
    BodyOwners[funcDecl] = et;
  }
}

void ModuleLowering::lowerEnumMethod(ast::EnumDecl *ed, ast::EnumType *et,
                                     ast::FuncDecl *funcDecl) {
  auto *md = et->findMethod(funcDecl->getName());
  if (!md)
    return;
  pir::Function *fn =
      FuncByName.at(ed->getName() + kNameSep + funcDecl->getName());
  FunctionStateGuard fnState(*this, fn, md->getReturnType(),
                             /*methodClassTy=*/nullptr);
  ScopeGuard guard(*this);
  // `self` names the receiver's storage, as an `inout` parameter of the
  // enum's type names its caller's.
  size_t at = declareParam(kSelf, fn->Params, 0, et, ast::ParamMode::Inout, {});
  for (size_t i = 0; i < funcDecl->getParams().size(); ++i)
    at += declareParam(funcDecl->getParams()[i].getName(), fn->Params, at,
                       md->getParamTypes()[i], funcDecl->getParams()[i].Mode,
                       funcDecl->getParams()[i].Qual);
  emitBody(funcDecl->getBody());
  emitImplicitReturn(fn->Sig);
}

Val ModuleLowering::lowerEnumDecl(ast::EnumDecl *ed) {
  auto *et = ASTCtx.lookupEnumType(ed->getName());
  if (!et)
    return Val();
  for (auto *funcDecl : ed->getMethods())
    lowerEnumMethod(ed, et, funcDecl);
  return Val();
}

} // namespace paykan::lowering
