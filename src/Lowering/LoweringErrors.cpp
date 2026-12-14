// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// AST -> PIR lowering: error results (docs/language/20-errors.md).
//
// A result (`T ! E`, `! E`) or an error set's value (`A | B`) is held in
// memory as its carrier: a tagged union laid out as an enum's (LoweringEnum.
// cpp), variant 0 the success (one field, the value; none for `! E` or a
// set value) and variant i the i-th error of the canonical set, one field
// of the error's type.  A tag is the member's index plus one in the
// canonical order, which every module computes alike: the tags are the ABI.
// All zeros is the success of `! E`, and a value that releases nothing.
//
//   * A value converts into a result as its success (tag 0); a result
//     widens into a larger set by a `switch` on its tag, each case moving
//     its payload to the destination's variant of the same error.
//   * `raise e;` writes the function's result as variant tag(e), then
//     leaves by a `return`'s way out (its scopes' releases, then `ret`).
//   * A `try` evaluates each covered expression into a temporary and
//     branches on its tag: the failure edge widens the error into the
//     function's result, releases what the statement holds (TryHolds, the
//     temporaries of MemTemps) and leaves as a `return` does; the success
//     edge takes the value out of variant 0.
//   * `match` switches on the tag, each arm binding its payload's field.

#include "LoweringInternal.h"
#include "Names.h"

#include <algorithm>
#include <cassert>

namespace paykan::lowering {

using pir::CmpPred;
using pir::Type;

// -- The carrier

const std::vector<ast::Type *> &ModuleLowering::errorsOf(const ast::Type *ty) {
  if (const auto *ft = ast::dyn_cast<ast::FallibleType>(ty))
    return ft->getErrorTypes();
  return ast::cast<ast::ErrorSetType>(ty)->getMembers();
}

ast::EnumType *ModuleLowering::resultCarrier(ast::Type *ty) {
  auto [it, added] = ResultCarriers.try_emplace(ty, nullptr);
  if (!added)
    return it->second;
  const std::string name = ast::typeName(ty);
  auto *et = ASTCtx.make<ast::EnumType>(ty->getLocation(), ASTCtx.intern(name));
  // A variant whose payload is one field, `value`, of type @p field (none
  // for a null one).
  auto variant = [&](const std::string &vname, ast::Type *field) {
    et->addVariant(ASTCtx.intern(vname));
    if (!field)
      return;
    const size_t idx = et->getNumVariants() - 1;
    auto *payload = ASTCtx.make<ast::StructType>(
        ty->getLocation(), ASTCtx.intern(name + "::" + vname));
    ast::Qualifier qual;
    if (auto *qt = ast::dyn_cast<ast::QualifiedType>(field)) {
      qual = qt->getQualifier();
      field = qt->getInnerType();
    }
    // (A member may be named by a stub: the struct or enum it names.)
    payload->addField("value", canonicalizeDeclType(field), qual);
    payload->setVariantOf(et, idx);
    et->setPayload(idx, payload);
  };
  ast::Type *success = nullptr;
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty);
      ft && ft->getSuccessType() != ASTCtx.getVoidTy())
    success = ft->getSuccessType();
  variant("value", success);
  for (ast::Type *m : errorsOf(ty))
    variant(ast::typeName(m), m);
  it->second = et;
  return et;
}

ast::EnumType *ModuleLowering::payloadEnum(ast::Type *ty) {
  if (!ty)
    return nullptr;
  if (ast::isPayloadEnum(ty))
    return ast::cast<ast::EnumType>(ty);
  if (isResultType(ty))
    return resultCarrier(ty);
  return nullptr;
}

int64_t ModuleLowering::errorTag(ast::Type *ty, ast::Type *err) {
  const std::vector<ast::Type *> &members = errorsOf(ty);
  // Types are named alike across the import graph: a member is found by its
  // spelling, whichever node a module holds for it.
  const std::string want = ast::typeName(err);
  for (size_t i = 0; i < members.size(); ++i)
    if (ast::typeName(members[i]) == want)
      return static_cast<int64_t>(i) + 1;
  // A class error goes in as the member it derives from (no two members
  // are related, so there is one at most).
  auto *ct = ast::dyn_cast<ast::ClassType>(err);
  if (ct)
    if (auto *canonical = ASTCtx.lookupClassType(ct->getName()))
      ct = canonical;
  for (const ast::ClassType *c = ct ? ct->getSuperClass() : nullptr; c;
       c = c->getSuperClass()) {
    const std::string base = c->getName();
    for (size_t i = 0; i < members.size(); ++i)
      if (ast::typeName(members[i]) == base)
        return static_cast<int64_t>(i) + 1;
  }
  return -1;
}

// -- Conversions

Val ModuleLowering::ownedTemporary(const MemValue &v, ast::Type *ty,
                                   const std::string &name) {
  if (!v.Addr || v.Temp)
    return v.Addr;
  return copyToTemporary(v.Addr, ty, name);
}

bool ModuleLowering::leavesAtTail(const ast::Expr *e) {
  const auto *id = ast::dyn_cast<ast::Identifier>(e);
  return id && isTailReturnLeaf(e) && CurrentScope &&
         CurrentScope->findOwner(id->getName()) &&
         CurrentScope->inoutType(id->getName()) == Type::Void;
}

bool ModuleLowering::leavesIntoMade(const ast::Expr *e) {
  if (!MadeResult || !leavesAtTail(e))
    return false;
  std::function<bool(const ast::Expr *)> in = [&](const ast::Expr *r) {
    if (r == e)
      return true;
    const auto *te = ast::dyn_cast<ast::TernaryExpr>(r);
    return te && (in(te->getTrueExpr()) || in(te->getFalseExpr()));
  };
  return in(MadeResult);
}

void ModuleLowering::emitResultConvert(ast::Expr *e, ast::Type *dstTy,
                                       const Val &dst, bool raised) {
  ast::Type *srcTy = e->getResolvedType();
  ast::EnumType *det = payloadEnum(dstTy);
  const MemLayout dl = memLayout(dstTy);
  const ast::Expr *saved = std::exchange(ResultUnwrapped, e);
  auto *df = ast::dyn_cast<ast::FallibleType>(dstTy);
  // A result of another success is a value too (`r: int ! A` into `(int !
  // A) ! B` or `(int ! A)? ! B`): a result widens only into one of its
  // success (Sema::resultAssignable).
  auto *sf = ast::dyn_cast<ast::FallibleType>(srcTy);
  if (df && !raised &&
      (!isResultType(srcTy) ||
       (sf && sf->getSuccessType() != df->getSuccessType()))) {
    // A value is the success: tag 0, then the value as the field.
    B.memZero(dst, Val::i64(dl.Size));
    if (ast::StructType *payload = det->getPayload(0)) {
      ast::Type *success = payload->getElementType(0);
      const Val at =
          B.ptrAdd(dst, Val::i64(variantPayloadOffset(det, 0)), "ok.addr");
      // A success that is a result itself is made of the value in turn
      // (`5` into `(int ! A) ! B`), and so is the present value of an
      // optional one (`True` or `r: bool ! A` into `(bool ! A)? ! B`, which
      // Sema records as the outer conversion only).
      auto *so = ast::dyn_cast<ast::OptionalType>(success);
      const std::string from = ast::typeName(srcTy);
      if (isResultType(success) && from != ast::typeName(success)) {
        emitResultConvert(e, success, at);
      } else if (so && isResultType(so->getInnerType()) &&
                 !ast::isa<ast::OptionalType>(srcTy) &&
                 !ast::isa<ast::NoneLiteral>(e)) {
        ast::Type *inner = so->getInnerType();
        B.ptrStore(at, Val::boolean(true));
        const Val value = B.ptrAdd(
            at, Val::i64(memOptionalPayloadOffset(success)), "opt.value.addr");
        const ast::Expr *unwrapped = std::exchange(UnwrappedExpr, e);
        if (from != ast::typeName(inner))
          emitResultConvert(e, inner, value);
        else
          emitElementInit(e, inner, value);
        UnwrappedExpr = unwrapped;
      } else {
        emitElementInit(e, success, at);
      }
    }
  } else if (!isResultType(srcTy)) {
    // An error goes in as its member.
    const int64_t tag = errorTag(dstTy, srcTy);
    if (tag < 0) {
      reportInternalError("'" + ast::typeName(srcTy) + "' is no error of '" +
                          ast::typeName(dstTy) + "'");
    } else {
      B.memZero(dst, Val::i64(dl.Size));
      B.ptrStore(dst, Val::i64(tag));
      ast::StructType *payload = det->getPayload(static_cast<size_t>(tag));
      emitElementInit(e, payload->getElementType(0),
                      B.ptrAdd(dst,
                               Val::i64(variantPayloadOffset(
                                   det, static_cast<size_t>(tag))),
                               "err.addr"));
    }
  } else {
    // A result or a set value widened: its payload moves from a temporary,
    // or from the variable a `return` or a `raise` hands on (a place's
    // value is copied into one first).
    const size_t mark = MemTemps.size();
    MemValue v = emitMemValue(e);
    Val src = v.Addr && !v.Temp && leavesAtTail(e)
                  ? v.Addr
                  : ownedTemporary(v, srcTy, "widen.src");
    if (src)
      emitWiden(src, srcTy, dstTy, dst);
    releaseMemTemps(mark);
  }
  ResultUnwrapped = saved;
}

void ModuleLowering::emitWiden(const Val &src, ast::Type *srcTy,
                               ast::Type *dstTy, const Val &dst,
                               bool errorsOnly) {
  ast::EnumType *set = payloadEnum(srcTy);
  ast::EnumType *det = payloadEnum(dstTy);
  const int64_t dstSize = memLayout(dstTy).Size;
  // One case per variant the source may hold: zeros, the destination's tag,
  // then the payload's bytes, which leave the source.
  auto moveVariant = [&](size_t from, int64_t to) {
    B.memZero(dst, Val::i64(dstSize));
    if (to != 0)
      B.ptrStore(dst, Val::i64(to));
    ast::StructType *payload = set->getPayload(from);
    if (!payload)
      return;
    const int64_t size = memLayout(payload).Size;
    const Val at =
        B.ptrAdd(src, Val::i64(variantPayloadOffset(set, from)), "widen.from");
    B.memCopy(
        B.ptrAdd(dst,
                 Val::i64(variantPayloadOffset(det, static_cast<size_t>(to))),
                 "widen.to"),
        at, Val::i64(size));
    B.memZero(at, Val::i64(size));
  };
  pir::Switch *s = B.openSwitch(B.ptrLoad(src, Type::I64, "widen.tag"));
  if (!errorsOnly && ast::isa<ast::FallibleType>(srcTy) &&
      ast::isa<ast::FallibleType>(dstTy)) {
    B.enter(B.addCase(s, Val::i64(0)));
    moveVariant(0, 0);
    B.leave();
  }
  const std::vector<ast::Type *> &members = errorsOf(srcTy);
  for (size_t i = 0; i < members.size(); ++i) {
    const int64_t to = errorTag(dstTy, members[i]);
    if (to < 0) {
      reportInternalError("'" + ast::typeName(members[i]) +
                          "' is no error of '" + ast::typeName(dstTy) + "'");
      continue;
    }
    B.enter(B.addCase(s, Val::i64(static_cast<int64_t>(i) + 1)));
    moveVariant(i + 1, to);
    B.leave();
  }
}

// -- A result whose value becomes a cell or a frozen object

bool ModuleLowering::makesResult(const ast::Expr *e) const {
  return e && e != MadeResult && e->getMaterialize() != ast::QualForm::Unique &&
         ast::resultReference(const_cast<ast::Expr *>(e)->getResolvedType());
}

ast::Type *ModuleLowering::madeResultType(ast::Expr *e) {
  // As emitMemInit and emitMemRead write it.
  if (isResultWrap(e) && !wrapsBeforeConverting(e))
    return e->getResultCoercion();
  return e == UnwrappedExpr ? e->getResolvedType() : memTypeOf(e);
}

void ModuleLowering::emitResultMade(const Val &addr, ast::Type *ty,
                                    ast::QualForm form) {
  // An optional of a result: its present value.
  if (ast::isMemOptional(ty)) {
    auto *ot = ast::cast<ast::OptionalType>(ty);
    pir::If *s = B.openIf(B.ptrLoad(addr, Type::Bool, "made.present"),
                          /*withElse=*/false);
    B.enter(*s->Then);
    emitResultMade(B.ptrAdd(addr, Val::i64(memOptionalPayloadOffset(ot)),
                            "made.value.addr"),
                   ot->getInnerType(), form);
    B.leave();
    return;
  }
  // A result: its success (variant 0), the value in its payload's one
  // field.
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty)) {
    ast::EnumType *et = payloadEnum(ty);
    if (!et || !et->getPayload(0))
      return;
    Val ok = B.cmp(CmpPred::Eq, B.ptrLoad(addr, Type::I64, "made.tag"),
                   Val::i64(0), "made.ok");
    pir::If *s = B.openIf(ok, /*withElse=*/false);
    B.enter(*s->Then);
    emitResultMade(
        B.ptrAdd(addr, Val::i64(variantPayloadOffset(et, 0)), "made.ok.addr"),
        ft->getSuccessType(), form);
    B.leave();
    return;
  }
  if (!ast::isRefType(ty))
    return;
  // The reference (an optional's None stays None), as emitAsShared makes a
  // new one: the cell takes the +1 box; a frozen object is counted
  // atomically from here on.
  Val box = B.ptrLoad(addr, Type::Box, "made.box");
  pir::If *s =
      B.openIf(B.cmp(CmpPred::Ne, box, Val::null(Type::Box), "made.some"),
               /*withElse=*/false);
  B.enter(*s->Then);
  if (form == ast::QualForm::Mutex)
    B.ptrStore(addr, callRuntime(names::kPaykanMutexNew, {box}, "cell"));
  else
    callRuntime(names::kPaykanFreeze, {emitSharedGet(box, "frozen")});
  B.leave();
}

// -- Leaving with a result

bool ModuleLowering::returnsNoValueResult() const {
  if (!CurrentFuncReturnASTType)
    return false;
  auto *ft = ast::dyn_cast<ast::FallibleType>(CurrentFuncReturnASTType);
  return ft && ft->getSuccessType() == ASTCtx.getVoidTy();
}

Val ModuleLowering::resultDestination() {
  if (B.function()->IsAsync)
    return callRuntime(names::kPaykanMalloc,
                       {Val::i64(memLayout(CurrentFuncReturnASTType).Size)},
                       "result");
  const pir::Value &slot = B.function()->Params.back();
  return Val(pir::Operand::value(slot), Type::Ptr);
}

void ModuleLowering::emitResultExit(const Val &dst) {
  emitAllScopesCleanup();
  if (B.function()->IsAsync)
    B.emitRet(dst);
  else
    B.emitRetVoid();
}

void ModuleLowering::emitSuccessNoValue(bool cleanup) {
  const Val dst = resultDestination();
  B.memZero(dst, Val::i64(memLayout(CurrentFuncReturnASTType).Size));
  if (cleanup)
    emitAllScopesCleanup();
  if (B.function()->IsAsync)
    B.emitRet(dst);
  else
    B.emitRetVoid();
}

Val ModuleLowering::visitRaiseStmt(ast::RaiseStmt *node) {
  ast::Expr *err = node->getError();
  ast::Type *errTy = err->getResolvedType();
  ast::Type *retTy = CurrentFuncReturnASTType;
  if (!isResultType(retTy) || !errTy) {
    reportInternalError("a 'raise' in a function that returns no result");
    return Val();
  }
  // An error made with a `try` in it is built where a failure edge cannot
  // reach (the result's storage is what such an edge writes), and moved
  // into the result once complete.
  const bool viaTemp = containsTry(err);
  // A variable raised leaves with its bytes, as a variable returned does
  // (emitMemInit, leavesAtTail): the raise is its last use.
  const ast::Expr *savedTail = std::exchange(TailReturn, err);
  struct RestoreTail {
    const ast::Expr *&Slot;
    const ast::Expr *Saved;
    ~RestoreTail() { Slot = Saved; }
  } restoreTail{TailReturn, savedTail};
  TryHoldMark holds(*this);
  const MemLayout l = memLayout(retTy);
  Val dst;
  if (viaTemp) {
    pir::LocalId tmp = B.addMemLocal("raised", l.Size, l.Align);
    dst = B.localAddr(tmp, "raised.addr");
    // (What a failing `try` finds written is held where it was built.)
    B.memZero(dst, Val::i64(l.Size));
  } else {
    dst = resultDestination();
  }
  // Built as a conversion of the error into the result: its member's
  // variant, or a set value widened.
  const ast::Expr *saved = std::exchange(ResultUnwrapped, nullptr);
  emitResultConvert(err, retTy, dst, /*raised=*/true);
  ResultUnwrapped = saved;
  if (B.isTerminated())
    return Val();
  if (viaTemp) {
    const Val out = resultDestination();
    B.memCopy(out, dst, Val::i64(l.Size));
    B.memZero(dst, Val::i64(l.Size));
    emitResultExit(out);
    return Val();
  }
  emitResultExit(dst);
  return Val();
}

// -- `try`

bool ModuleLowering::containsTry(const ast::Expr *e) {
  if (!e)
    return false;
  if (auto it = ContainsTry.find(e); it != ContainsTry.end())
    return it->second;
  bool found = false;
  auto any = [&](const std::vector<ast::Expr *> &es) {
    for (const ast::Expr *x : es)
      if (containsTry(x))
        return true;
    return false;
  };
  switch (e->getKind()) {
  case ast::ASTNode::NK_TryExpr:
    found = true;
    break;
  case ast::ASTNode::NK_UnaryExpr:
    found = containsTry(ast::cast<ast::UnaryExpr>(e)->getOperand());
    break;
  case ast::ASTNode::NK_BinaryExpr:
    found = containsTry(ast::cast<ast::BinaryExpr>(e)->getLHS()) ||
            containsTry(ast::cast<ast::BinaryExpr>(e)->getRHS());
    break;
  case ast::ASTNode::NK_CallExpr:
    found = any(ast::cast<ast::CallExpr>(e)->getArguments());
    break;
  case ast::ASTNode::NK_CallValueExpr:
    found = containsTry(ast::cast<ast::CallValueExpr>(e)->getCallee()) ||
            any(ast::cast<ast::CallValueExpr>(e)->getArguments());
    break;
  case ast::ASTNode::NK_MethodCallExpr:
    found = containsTry(ast::cast<ast::MethodCallExpr>(e)->getReceiver()) ||
            any(ast::cast<ast::MethodCallExpr>(e)->getArguments());
    break;
  case ast::ASTNode::NK_TernaryExpr: {
    const auto *te = ast::cast<ast::TernaryExpr>(e);
    found = containsTry(te->getCondition()) || containsTry(te->getTrueExpr()) ||
            containsTry(te->getFalseExpr());
    break;
  }
  case ast::ASTNode::NK_MemberAccessExpr:
    found = containsTry(ast::cast<ast::MemberAccessExpr>(e)->getReceiver());
    break;
  case ast::ASTNode::NK_ArrayLiteralExpr:
    found = any(ast::cast<ast::ArrayLiteralExpr>(e)->getElements());
    break;
  case ast::ASTNode::NK_SubscriptExpr:
    found = containsTry(ast::cast<ast::SubscriptExpr>(e)->getArray()) ||
            containsTry(ast::cast<ast::SubscriptExpr>(e)->getIndex());
    break;
  case ast::ASTNode::NK_TupleLiteralExpr:
    found = any(ast::cast<ast::TupleLiteralExpr>(e)->getElements());
    break;
  case ast::ASTNode::NK_TupleIndexExpr:
    found = containsTry(ast::cast<ast::TupleIndexExpr>(e)->getTuple());
    break;
  default: // a lambda's body is another function's
    break;
  }
  ContainsTry[e] = found;
  return found;
}

Val ModuleLowering::ExprEmitter::visitTryExpr(ast::TryExpr *node) {
  const auto &covered = node->getCovered();
  const auto &types = node->getCoveredTypes();
  for (size_t i = 0; i < covered.size() && i < types.size(); ++i)
    L.CoveredNow[covered[i]] = types[i];
  Val v = visit(node->getOperand());
  for (const ast::Expr *c : covered)
    L.CoveredNow.erase(c);
  return v;
}

void ModuleLowering::holdInPlace(ast::Expr *e, ast::Type *ty, const Val &dst) {
  if (!containsTry(e))
    return;
  // An element of a literal held already is in that literal's storage,
  // which zeros were written to and which is released as a whole.
  if (!HeldElements.count(e) && !isTryHeld(dst)) {
    B.memZero(dst, Val::i64(memLayout(ty).Size));
    if (memHoldsRefs(ty))
      TryHolds.push_back({dst, ty});
  }
  const std::vector<ast::Expr *> *elems = nullptr;
  if (auto *tl = ast::dyn_cast<ast::TupleLiteralExpr>(e))
    elems = &tl->getElements();
  else if (auto *al = ast::dyn_cast<ast::ArrayLiteralExpr>(e))
    elems = &al->getElements();
  else if (auto *call = ast::dyn_cast<ast::CallExpr>(e))
    elems = &call->getArguments();
  if (elems)
    HeldElements.insert(elems->begin(), elems->end());
}

void ModuleLowering::releaseTryHolds() {
  for (auto it = TryHolds.rbegin(); it != TryHolds.rend(); ++it) {
    if (it->String)
      callRuntime(names::kPaykanDispose, {it->V});
    else if (it->Ty)
      emitMemRelease(it->V, it->Ty);
    else
      emitRelease(it->V);
  }
  for (auto it = MemTemps.rbegin(); it != MemTemps.rend(); ++it)
    releaseMemTemp(it->V, it->Ty, it->Len);
}

Val ModuleLowering::emitCovered(ast::Expr *e) {
  ast::Type *resultTy = CoveredNow.at(e);
  ast::Type *success = e->getResolvedType();
  // The result itself, in a temporary of its own.
  e->setResolvedType(resultTy);
  const ast::Expr *savedCovered = std::exchange(EmittingCovered, e);
  const size_t mark = MemTemps.size();
  MemValue v = emitMemValue(e);
  Val tmp = ownedTemporary(v, resultTy, "try.copy");
  EmittingCovered = savedCovered;
  e->setResolvedType(success);
  releaseMemTemps(mark);
  if (!tmp)
    return Val();
  // The failure edge: the error into the function's result, then out.
  ast::EnumType *et = payloadEnum(resultTy);
  Val tag = B.ptrLoad(tmp, Type::I64, "try.tag");
  pir::If *fail =
      B.openIf(B.cmp(CmpPred::Ne, tag, Val::i64(0), "try.failed"), false);
  B.enter(*fail->Then);
  {
    const Val dst = resultDestination();
    emitWiden(tmp, resultTy, CurrentFuncReturnASTType, dst,
              /*errorsOnly=*/true);
    releaseTryHolds();
    emitResultExit(dst);
  }
  B.leave();
  // The success edge: the value out of variant 0.
  ast::StructType *payload = et->getPayload(0);
  if (!payload)
    return Val();
  ast::Type *field = payload->getElementType(0);
  Val at =
      B.ptrAdd(tmp, Val::i64(variantPayloadOffset(et, 0)), "try.value.addr");
  if (ast::isMemType(field)) // the caller takes the bytes over
    return at;
  if (ast::isCountedRef(field)) {
    // The box leaves the temporary (a place's copy, retained by
    // ownedTemporary): the `try` gives a +1 box (exprAlreadyShared,
    // exprProducesFreshBox).
    Val box = B.ptrLoad(at, Type::Box, "try.value");
    B.ptrStore(at, Val::null(Type::Box));
    return box;
  }
  return B.ptrLoad(at, toPIRType(field), "try.value");
}

// -- `match`

Val ModuleLowering::emitResultMatch(ast::MatchStmt *node) {
  ast::Type *subjTy = node->getSubject()->getResolvedType();
  ast::EnumType *et = payloadEnum(subjTy);
  auto *ft = ast::dyn_cast<ast::FallibleType>(subjTy);
  const std::vector<ast::Type *> &members = errorsOf(subjTy);
  ScopeGuard matchGuard(*this);
  const MemLayout l = memLayout(subjTy);
  pir::LocalId subj = B.addMemLocal("match.subj", l.Size, l.Align);
  Val addr = B.localAddr(subj, "match.subj.addr");
  std::optional<pir::LocalId> place;
  const bool holdsNothing = matchHoldsNothing(node);
  Val tag;
  if (holdsNothing) {
    const size_t mark = MemTemps.size();
    addr = emitMemAddress(node->getSubject());
    if (!addr)
      return Val();
    tag = B.ptrLoad(addr, Type::I64, "result.tag");
    releaseMemTemps(mark);
  } else {
    if (!emitMemMatchSubject(node, addr, place))
      return Val();
    CurrentScope->declare("match.subj", subj, subjTy);
    tag = B.ptrLoad(addr, Type::I64, "result.tag");
  }

  // Each arm's tags, in order: the success (0), its members (named, or,
  // for a type parameter's set value, those the arms above left), a strict
  // subclass's member's with a class test (one of it or of a subclass of
  // it, #471), a superclass's members those above left, or for `_` what is
  // left.
  struct Plan {
    ast::MatchArm *Arm;
    std::vector<int64_t> Tags;
    ast::ClassType *Test = nullptr;
  };
  std::vector<Plan> plans;
  std::vector<int64_t> left;
  if (ft)
    left.push_back(0);
  for (size_t i = 0; i < members.size(); ++i)
    left.push_back(static_cast<int64_t>(i) + 1);
  auto take = [&](int64_t t) {
    auto it = std::find(left.begin(), left.end(), t);
    if (it == left.end())
      return false;
    left.erase(it);
    return true;
  };
  for (ast::MatchArm *arm : node->getArms()) {
    Plan p{arm, {}};
    if (arm->isWildcard()) {
      p.Tags = left;
      left.clear();
    } else if (ast::Type *armTy = arm->getArmType();
               ft && !arm->takesError() &&
               ast::typeName(armTy) == ast::typeName(ft->getSuccessType())) {
      // (An arm that takes an error of the value's type, `! e: Status` on a
      // `Status ! Status`, tests its tag, below.)
      if (take(0))
        p.Tags.push_back(0);
    } else if (ast::isa<ast::ErrorSetType>(armTy)) {
      for (ast::Type *m : errorsOf(armTy))
        if (int64_t t = errorTag(subjTy, m); t > 0 && take(t))
          p.Tags.push_back(t);
    } else if (int64_t t = errorTag(subjTy, armTy); t > 0) {
      const std::string armName = ast::typeName(armTy);
      if (armName == ast::typeName(members[static_cast<size_t>(t) - 1])) {
        if (take(t))
          p.Tags.push_back(t);
      } else {
        // A strict subclass of member t: tested, its tag stays.
        p.Tags.push_back(t);
        p.Test = ast::dyn_cast<ast::ClassType>(armTy);
        if (p.Test)
          if (auto *canonical = ASTCtx.lookupClassType(p.Test->getName()))
            p.Test = canonical;
      }
    } else if (auto *armCt = ast::dyn_cast<ast::ClassType>(armTy)) {
      // A superclass of some members: each of theirs the arms above left,
      // found by name as errorTag finds a member.
      const std::string want = armCt->getName();
      for (size_t i = 0; i < members.size(); ++i) {
        auto *mc = ast::dyn_cast<ast::ClassType>(members[i]);
        if (mc)
          if (auto *canonical = ASTCtx.lookupClassType(mc->getName()))
            mc = canonical;
        for (const ast::ClassType *c = mc ? mc->getSuperClass() : nullptr; c;
             c = c->getSuperClass())
          if (c->getName() == want) {
            if (take(static_cast<int64_t>(i) + 1))
              p.Tags.push_back(static_cast<int64_t>(i) + 1);
            break;
          }
      }
    }
    plans.push_back(std::move(p));
  }

  // The arm each tag takes: the first whose tags hold it, after the class
  // tests of the subclass arms before it.
  const Val none = Val::i64(-1);
  pir::LocalId chosen = B.addLocal("match.arm", Type::I64);
  B.store(chosen, none);
  {
    pir::Switch *s = B.openSwitch(tag);
    std::vector<int64_t> tags;
    for (const Plan &p : plans)
      for (int64_t t : p.Tags)
        if (std::find(tags.begin(), tags.end(), t) == tags.end())
          tags.push_back(t);
    for (int64_t t : tags) {
      B.enter(B.addCase(s, Val::i64(t)));
      bool tested = false;
      for (size_t k = 0; k < plans.size(); ++k) {
        const Plan &p = plans[k];
        if (std::find(p.Tags.begin(), p.Tags.end(), t) == p.Tags.end())
          continue;
        if (!p.Test) {
          if (!tested) {
            B.store(chosen, Val::i64(static_cast<int64_t>(k)));
            break;
          }
          // (A class test above may have chosen already.)
          Val open = B.cmp(CmpPred::Eq, B.load(chosen, "match.arm"), none,
                           "match.open");
          B.store(chosen, B.select(open, Val::i64(static_cast<int64_t>(k)),
                                   B.load(chosen, "match.arm"), "match.arm"));
          break;
        }
        tested = true;
        // The object's class, or a superclass of it.
        Val box = B.ptrLoad(
            B.ptrAdd(addr,
                     Val::i64(variantPayloadOffset(et, static_cast<size_t>(t))),
                     "variant.addr"),
            Type::Box, "err.box");
        Val is = emitIsInstance(emitSharedGet(box, "err.obj"), p.Test, nullptr);
        Val open =
            B.cmp(CmpPred::Eq, B.load(chosen, "match.arm"), none, "match.open");
        Val pick = B.select(open, is, Val::boolean(false), "match.pick");
        B.store(chosen, B.select(pick, Val::i64(static_cast<int64_t>(k)),
                                 B.load(chosen, "match.arm"), "match.arm"));
      }
      B.leave();
    }
  }

  // An arm naming a superclass of several members (#471) binds the object
  // of the case the subject holds, taken as one case's is below.  Sema
  // refuses such an arm `inout`.
  auto bindSuperclass = [&](const std::vector<int64_t> &tags,
                            const std::string &name, ast::Type *bindTy) {
    pir::LocalId local = B.addLocal(name, Type::Box);
    pir::Switch *ts = B.openSwitch(B.ptrLoad(addr, Type::I64, "tag"));
    for (int64_t t : tags) {
      B.enter(B.addCase(ts, Val::i64(t)));
      const Val from = B.ptrAdd(
          addr, Val::i64(variantPayloadOffset(et, static_cast<size_t>(t))),
          "variant.addr");
      Val box = B.ptrLoad(from, Type::Box, name);
      if (holdsUnique(bindTy))
        B.ptrStore(from, Val::null(Type::Box));
      else
        emitRetain(box, /*lend=*/false, bindTy);
      B.store(local, box);
      B.leave();
    }
    CurrentScope->declare(name, local, bindTy);
  };

  // Each arm's body, once, with its binding.
  pir::Switch *s = B.openSwitch(B.load(chosen, "match.arm"));
  for (size_t k = 0; k < plans.size(); ++k) {
    const Plan &p = plans[k];
    ast::MatchArm *arm = p.Arm;
    if (p.Tags.empty())
      continue;
    B.enter(B.addCase(s, Val::i64(static_cast<int64_t>(k))));
    if (!arm->hasBinding()) {
      if (!holdsNothing)
        dropMatchSlot(addr, subjTy);
      emitMatchArmBody(arm);
      B.leave();
      continue;
    }
    {
      ScopeGuard armGuard(*this);
      const std::string &name = arm->getBinding();
      ast::Type *bindTy = arm->getBindType();
      if (p.Tags.size() > 1 && ast::isa<ast::ClassType>(bindTy)) {
        bindSuperclass(p.Tags, name, bindTy);
        emitArmBody(arm);
      } else if (p.Tags.size() > 1) {
        // Several cases: a set value, or a narrower result, of the cases
        // the arm takes, their payloads moved out of the match's slot (a
        // Copyable one copied when the subject is held elsewhere).
        const MemLayout bl = memLayout(bindTy);
        pir::LocalId local = B.addMemLocal(name, bl.Size, bl.Align);
        Val own = B.localAddr(local, name + ".addr");
        B.memZero(own, Val::i64(bl.Size));
        ast::EnumType *bet = payloadEnum(bindTy);
        // An `inout` arm's binding goes back as the subject's case of its
        // own: each of its tags, the subject's.  A struct with a
        // `__deinit__` in it is the binding's while the arm uses it, as
        // bindInoutArm makes it.
        const bool inout = arm->getMode() == ast::ParamMode::Inout && place;
        const bool takeDeinit =
            inout && ast::holdsDeinit(bindTy) && arm->bindingUses() > 0;
        std::vector<std::pair<int64_t, int64_t>> back;
        pir::Switch *ts = B.openSwitch(B.ptrLoad(addr, Type::I64, "tag"));
        for (int64_t t : p.Tags) {
          const int64_t to =
              t == 0 ? 0
                     : errorTag(bindTy, members[static_cast<size_t>(t) - 1]);
          back.emplace_back(to, t);
          B.enter(B.addCase(ts, Val::i64(t)));
          if (to != 0)
            B.ptrStore(own, Val::i64(to));
          if (ast::StructType *pl = et->getPayload(static_cast<size_t>(t))) {
            const int64_t off =
                variantPayloadOffset(et, static_cast<size_t>(t));
            const Val from = B.ptrAdd(addr, Val::i64(off), "variant.addr");
            const Val into = B.ptrAdd(
                own,
                Val::i64(variantPayloadOffset(bet, static_cast<size_t>(to))),
                "bind.addr");
            const int64_t size = memLayout(pl).Size;
            B.memCopy(into, from, Val::i64(size));
            takeFromMatchSlot(arm, into, from, pl);
            if (takeDeinit && place && ast::holdsDeinit(pl)) {
              const Val part = B.ptrAdd(B.load(*place, "subj.addr"),
                                        Val::i64(off), "subj.part.addr");
              B.memCopy(into, part, Val::i64(size));
              emitMemMovedOut(part, pl);
            }
          }
          B.leave();
        }
        CurrentScope->declare(name, local, bindTy);
        if (inout && place)
          CurrentScope->WriteBacks.push_back(
              {arm, *place, local, subjTy, bindTy, 0, Val(), std::move(back),
               placeMayBeReached(node->getSubject())});
        emitArmBody(arm);
      } else {
        // One case: its payload's field.
        const int64_t t = p.Tags.front();
        const Val from = B.ptrAdd(
            addr, Val::i64(variantPayloadOffset(et, static_cast<size_t>(t))),
            "variant.addr");
        if (ast::isMemType(bindTy)) {
          const MemLayout bl = memLayout(bindTy);
          pir::LocalId local = B.addMemLocal(name, bl.Size, bl.Align);
          if (arm->getMode() == ast::ParamMode::View)
            B.markView(local);
          Val own = B.localAddr(local, name + ".addr");
          B.memCopy(own, from, Val::i64(bl.Size));
          takeFromMatchSlot(arm, own, from, bindTy);
          CurrentScope->declare(name, local, bindTy);
          if (arm->getMode() == ast::ParamMode::Inout && place)
            bindInoutArm(arm, local, *place,
                         placeMayBeReached(node->getSubject()), subjTy, bindTy,
                         variantPayloadOffset(et, static_cast<size_t>(t)),
                         Val::i64(t));
        } else {
          // A reference, retained unless it moves out of the slot, or a
          // scalar; an `inout` one goes back as case t (emitWriteBack).
          pir::LocalId local;
          if (ast::isCountedRef(bindTy)) {
            local = B.addLocal(name, Type::Box);
            Val box = B.ptrLoad(from, Type::Box, name);
            if (holdsUnique(bindTy) && arm->getMode() != ast::ParamMode::Inout)
              B.ptrStore(from, Val::null(Type::Box));
            else
              emitRetain(box, /*lend=*/false, bindTy);
            B.store(local, box);
          } else {
            local = B.addLocal(name, toPIRType(bindTy));
            B.store(local, B.ptrLoad(from, toPIRType(bindTy), name));
          }
          CurrentScope->declare(name, local, bindTy);
          if (arm->getMode() == ast::ParamMode::Inout && place)
            bindInoutArm(arm, local, *place,
                         placeMayBeReached(node->getSubject()), subjTy, bindTy,
                         variantPayloadOffset(et, static_cast<size_t>(t)),
                         Val::i64(t));
        }
        emitArmBody(arm);
      }
    }
    B.leave();
  }
  return Val();
}

// -- A call through a bound (docs/language/20-errors.md, "Generic code")

ast::Type *ModuleLowering::implResultOf(ast::MethodCallExpr *mc) {
  ast::Type *want = mc->getResolvedType();
  if (!isResultType(want) || mc->isFieldCall())
    return nullptr;
  ast::Type *recv = mc->getReceiver()->getResolvedType();
  if (auto *qt = recv ? ast::dyn_cast<ast::QualifiedType>(recv) : nullptr)
    recv = qt->getInnerType();
  recv = canonicalizeDeclType(recv);
  const ast::MethodDecl *md = nullptr;
  if (auto *ct = recv ? ast::dyn_cast<ast::ClassType>(recv) : nullptr)
    md = ct->findMethod(mc->getMethodName());
  else if (auto *st = recv ? ast::dyn_cast<ast::StructType>(recv) : nullptr)
    md = st->findMethod(mc->getMethodName());
  if (!md || !md->getReturnType())
    return nullptr;
  ast::Type *own = canonicalizeDeclType(md->getReturnType());
  if (!own || ast::typeName(own) == ast::typeName(want))
    return nullptr;
  return own;
}

Val ModuleLowering::emitBoundCall(ast::MethodCallExpr *mc, ast::Type *own) {
  // The call is the implementation's, of its own result, converted as a
  // value flowing into the requirement's (a value as the success, a
  // result widened).
  ast::Type *want = mc->getResolvedType();
  ast::Type *savedCoercion = mc->getResultCoercion();
  mc->setResolvedType(own);
  mc->setResultCoercion(want);
  const MemLayout l = memLayout(want);
  pir::LocalId tmp = B.addMemLocal("bound.res", l.Size, l.Align);
  const Val addr = B.localAddr(tmp, "bound.res.addr");
  emitResultConvert(mc, want, addr);
  mc->setResultCoercion(savedCoercion);
  mc->setResolvedType(want);
  return addr;
}

// -- A set value's `message()`

Val ModuleLowering::emitSetMessage(ast::MethodCallExpr *node) {
  ast::Type *setTy = node->getReceiver()->getResolvedType();
  ast::EnumType *et = payloadEnum(setTy);
  const std::vector<ast::Type *> &members = errorsOf(setTy);
  const size_t mark = MemTemps.size();
  Val addr = emitMemAddress(node->getReceiver());
  if (!addr)
    return Val();
  pir::LocalId out = B.addLocal("set.msg", Type::Box);
  B.store(out, Val::null(Type::Box));
  // Each member's own `message()`, called on the payload where it is: a
  // name for it, then the call, as the program would write it.
  const std::string &errName = ASTCtx.intern("err.payload");
  pir::Switch *s = B.openSwitch(B.ptrLoad(addr, Type::I64, "set.tag"));
  for (size_t i = 0; i < members.size(); ++i) {
    ast::Type *m = members[i];
    B.enter(B.addCase(s, Val::i64(static_cast<int64_t>(i) + 1)));
    {
      ScopeGuard guard(*this);
      const Val at = B.ptrAdd(addr, Val::i64(variantPayloadOffset(et, i + 1)),
                              "set.payload");
      if (ast::isCountedRef(m)) {
        pir::LocalId local = B.addLocal(errName, Type::Box);
        Val box = B.ptrLoad(at, Type::Box, "set.err");
        emitRetain(box, /*lend=*/false, m);
        B.store(local, box);
        CurrentScope->declare(errName, local, m);
      } else {
        pir::LocalId local = B.addLocal(errName, Type::Ptr);
        B.markView(local);
        B.store(local, at);
        CurrentScope->declareInout(errName, local, Type::Mem, m);
        CurrentScope->markStable(errName);
      }
      auto *recv = ASTCtx.make<ast::Identifier>(node->getLocation(), errName);
      recv->setResolvedType(m);
      auto *call = ASTCtx.make<ast::MethodCallExpr>(
          node->getLocation(), recv, ASTCtx.intern(names::kMethodMessage),
          std::vector<ast::Expr *>{});
      call->setResolvedType(ASTCtx.getStrTy());
      if (Val text = emitExpr(call))
        B.store(out, text);
    }
    B.leave();
  }
  releaseMemTemps(mark);
  return B.load(out, "set.msg");
}

} // namespace paykan::lowering
