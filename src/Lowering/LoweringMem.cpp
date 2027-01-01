// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// AST -> PIR lowering: values held in memory, fixed-size arrays (`[T; n]`,
// docs/language/09-arrays.md) and tuples (docs/language/10-tuples.md).
//
// Such a value is never in an SSA value: a variable is a `mem` local of its
// bytes (an `edit` one a `ptr` local holding the address of the value it
// names), and an expression of its type is lowered to the address of its
// bytes.  Its elements are read and written in place: an array's at its
// address plus the index times the element's size, after a bounds check
// that panics (Paykan_panic_index), a tuple's at their offsets, laid out like
// a C struct's fields.  An element held in memory is an address again.
// Initialising or assigning a whole value copies its bytes (mem.copy).
//
// An element of a reference type is its box, and its slot owns a reference
// to it, as a variable does: a copy retains every reference, an assignment
// releases the ones it replaces, and a variable's are released when its
// scope ends.  A temporary (a call's result, a literal) owns its references:
// the place it initialises takes them over, and any other use releases them
// once it is done (MemTemps).  A field is in its object's bytes
// (field.addr); the object of a call-rooted one is released the same way.

#include "LoweringInternal.h"
#include "Names.h"
#include "TypeQueries.h"

#include <cmath>

namespace paykan::lowering {

using pir::CmpPred;
using pir::Opcode;
using pir::Type;

namespace {

/// The innermost elements of a (nested) fixed-size array: their type, and
/// how many there are, one after another.
std::pair<ast::Type *, int64_t> innermostElements(ast::FixedArrayType *ft) {
  int64_t n = ft->getLength();
  while (auto *inner =
             ast::dyn_cast<ast::FixedArrayType>(ft->getElementType())) {
    ft = inner;
    n *= ft->getLength();
  }
  return {ft->getElementType(), n};
}

/// Whether a value of @p ty holds a reference: is one, or holds one (a
/// function value holds its closure's): in an optional of a tuple, a
/// fixed-size array, a tuple or a struct, a result, a set value or a tagged
/// union.
bool holdsRef(const ast::Type *ty) {
  static const char tag = 0;
  ast::TypeAnswers local;
  return ast::anyPart(
      ty,
      [](const ast::Type *t, std::vector<const ast::Type *> &parts) {
        if (!t)
          return ast::PartVerdict::No;
        if (ast::isCountedRef(t) || ast::isFunctionValue(t))
          return ast::PartVerdict::Yes;
        if (ast::isMemOptional(t) || ast::isa<ast::FixedArrayType>(t) ||
            ast::isa<ast::TupleType>(t) || ast::isa<ast::FallibleType>(t) ||
            ast::isa<ast::ErrorSetType>(t) || ast::isa<ast::EnumType>(t)) {
          ast::partsHeld(t, parts);
          return ast::PartVerdict::Parts;
        }
        return ast::PartVerdict::No;
      },
      ast::TypeQueryScope::answers(&tag, local));
}

/// Whether letting go of a value of @p ty does something: it holds a
/// reference to release, or a struct whose `__deinit__` runs (#378).
bool needsDrop(const ast::Type *ty) {
  return holdsRef(ty) || ast::holdsDeinit(ty);
}

int64_t alignTo(int64_t n, int64_t align) {
  return (n + align - 1) / align * align;
}

/// Up to this many slots are visited one by one; more in a loop.
constexpr int64_t kUnrolledSlots = 4;

/// A value of up to this many references is released in place wherever it
/// is released; one of more, on a way out of a scope or as a temporary, by
/// a call of its type's drop function once the function has written
/// kWayOutReleasesInPlace such releases in place (emitMemDrop).
constexpr size_t kReleasesInPlace = 4;

/// Whether @p e is a literal whose value is all zero bits.
bool isZeroLiteral(const ast::Expr *e) {
  if (const auto *i = ast::dyn_cast<ast::IntegerLiteral>(e))
    return i->getValue() == 0;
  if (const auto *f = ast::dyn_cast<ast::FloatLiteral>(e))
    return f->getValue() == 0.0 && !std::signbit(f->getValue());
  if (const auto *b = ast::dyn_cast<ast::BoolLiteral>(e))
    return !b->getValue();
  if (const auto *c = ast::dyn_cast<ast::CharLiteral>(e))
    return c->getValue() == 0;
  return false;
}

} // namespace

bool ModuleLowering::memHoldsRefs(const ast::Type *ty) {
  return ast::isMemType(ty) && needsDrop(ty);
}

// A struct with a `__deinit__` has one byte after its fields (#378): nonzero
// while the storage holds a value of it.  The constructor sets it, a move
// out of the storage clears it (emitMemMovedOut), and storage that is all
// zeros (None, a tagged union's other variants, a slot never set) holds
// none.  So what is let go of runs `__deinit__` exactly where a value is.
int64_t ModuleLowering::deinitFlagOffset(const ast::StructType *st) {
  int64_t size = 0;
  for (ast::Type *e : st->getElementTypes()) {
    MemLayout el = memLayout(e);
    size = alignTo(size, el.Align) + el.Size;
  }
  return size;
}

ModuleLowering::MemLayout ModuleLowering::memLayout(ast::Type *ty) {
  // A type's layout is asked for at each of its parts' offsets, and a
  // value nests (a chain of instances of `(T, T, T)`, or of results of
  // them): each one's is worked out once.
  if (auto it = MemLayouts.find(ty); it != MemLayouts.end())
    return it->second;
  const MemLayout l = computeMemLayout(ty);
  MemLayouts.emplace(ty, l);
  return l;
}

ModuleLowering::MemLayout ModuleLowering::computeMemLayout(ast::Type *ty) {
  if (ast::Type *shape = memShapeOf(ty); shape != ty)
    return memLayout(shape);
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty)) {
    MemLayout elem = elementLayout(ft->getElementType(), ft->getElemMode());
    return {elem.Size * ft->getLength(), elem.Align};
  }
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    MemLayout l;
    for (size_t i = 0; i < tt->getArity(); ++i) {
      MemLayout el = elementLayout(tt->getElementType(i), tt->getElemMode(i));
      l.Size = alignTo(l.Size, el.Align) + el.Size;
      l.Align = std::max(l.Align, el.Align);
    }
    // The byte that says a struct with a `__deinit__` holds a value.
    if (auto *st = ast::dyn_cast<ast::StructType>(tt);
        st && st->getDeinitMethod())
      l.Size += 1;
    return {alignTo(l.Size, l.Align), l.Align};
  }
  Type t = toPIRType(ty);
  return {pir::storeSize(t), pir::storeAlign(t)};
}

ModuleLowering::MemLayout ModuleLowering::elementLayout(ast::Type *ty,
                                                        ast::ParamMode mode) {
  if (mode == ast::ParamMode::Inout)
    return {pir::storeSize(Type::Ptr), pir::storeAlign(Type::Ptr)};
  return memLayout(ty);
}

int64_t ModuleLowering::tupleElementOffset(const ast::TupleType *tt, size_t i) {
  int64_t offset = 0;
  for (size_t k = 0; k <= i; ++k) {
    MemLayout el = elementLayout(tt->getElementType(k), tt->getElemMode(k));
    offset = alignTo(offset, el.Align);
    if (k < i)
      offset += el.Size;
  }
  return offset;
}

ast::Type *ModuleLowering::memTypeOf(ast::Expr *e) {
  // An array of numbers made an array of cells is that array (emitNewCells).
  if (makesCells(e))
    return e->getNewAtomicCell();
  // A value converted into a result or a set value is the carrier made of
  // it (emitResultConvert), or the optional that carrier is the present
  // value of.
  if (isResultWrap(e))
    return wrapsBeforeConverting(e) ? e->getCoercedType()
                                    : e->getResultCoercion();
  ast::Type *coerced = e->getCoercedType();
  if (coerced && ast::isMemType(coerced) &&
      (isMemOptionalWrap(e) || ast::isa<ast::NoneLiteral>(e)))
    return coerced;
  // `edit` elements read out of their places: the value they make.
  if (readsEdits(e))
    return e->getEditsReadInto();
  if (ast::isa<ast::NoneLiteral>(e) && !ast::isMemType(e->getResolvedType()))
    return functionValueShape(); // an optional function value's, by default
  return e->getResolvedType();
}

bool ModuleLowering::readsEdits(const ast::Expr *e) const {
  return e != EditsReadExpr && e->getEditsReadInto() &&
         !ast::isa<ast::SliceType>(e->getEditsReadInto());
}

void ModuleLowering::emitEditsRead(const Val &src, ast::Type *srcTy,
                                   const Val &dst, ast::Type *dstTy) {
  using M = ast::ParamMode;
  // One element or part: an `edit` one kept as it is (the address of its
  // place), or read; a value copied, as copyToTemporary copies one.
  auto part = [&](Val from, ast::Type *ty, M fromMode, const Val &to,
                  ast::Type *toTy, M toMode) {
    if (fromMode == M::Inout && toMode == M::Inout) {
      B.ptrStore(to, B.ptrLoad(from, Type::Ptr, "elem.place"));
      return;
    }
    if (fromMode == M::Inout)
      from = B.ptrLoad(from, Type::Ptr, "elem.place");
    if (ty != toTy && ast::holdsEditElement(ty)) {
      emitEditsRead(from, ty, to, toTy);
      return;
    }
    B.memCopy(to, from, Val::i64(memLayout(ty).Size));
    emitMemRetain(to, ty);
    emitMemMovedOut(to, ty);
  };
  if (auto *st = ast::dyn_cast<ast::TupleType>(srcTy)) {
    auto *dt = ast::cast<ast::TupleType>(dstTy);
    for (size_t i = 0; i < st->getArity(); ++i) {
      const int64_t from = tupleElementOffset(st, i);
      const int64_t to = tupleElementOffset(dt, i);
      part(from == 0 ? src : B.ptrAdd(src, Val::i64(from), "elem.addr"),
           st->getElementType(i), st->getElemMode(i),
           to == 0 ? dst : B.ptrAdd(dst, Val::i64(to), "elem.addr"),
           dt->getElementType(i), dt->getElemMode(i));
    }
    return;
  }
  auto *sf = ast::cast<ast::FixedArrayType>(srcTy);
  auto *df = ast::cast<ast::FixedArrayType>(dstTy);
  const int64_t fromStride =
      elementLayout(sf->getElementType(), sf->getElemMode()).Size;
  const int64_t toStride =
      elementLayout(df->getElementType(), df->getElemMode()).Size;
  // Element i of each, a number of slots into its array (forEachSlot's
  // walk, over two arrays).
  auto element = [&](const Val &i) {
    part(B.ptrAdd(src,
                  B.binary(Opcode::Mul, i, Val::i64(fromStride), "from.off"),
                  "from.addr"),
         sf->getElementType(), sf->getElemMode(),
         B.ptrAdd(dst, B.binary(Opcode::Mul, i, Val::i64(toStride), "to.off"),
                  "to.addr"),
         df->getElementType(), df->getElemMode());
  };
  if (sf->getLength() <= kUnrolledSlots) {
    for (int64_t i = 0; i < sf->getLength(); ++i)
      part(i == 0 ? src : B.ptrAdd(src, Val::i64(i * fromStride), "from.addr"),
           sf->getElementType(), sf->getElemMode(),
           i == 0 ? dst : B.ptrAdd(dst, Val::i64(i * toStride), "to.addr"),
           df->getElementType(), df->getElemMode());
    return;
  }
  forEachIndex(Val::i64(sf->getLength()), element);
}

void ModuleLowering::forEachIndex(const Val &n,
                                  const std::function<void(Val)> &fn) {
  pir::LocalId i = B.addLocal("i", Type::I64);
  B.store(i, Val::i64(0));
  pir::While *w = B.openWhile();
  B.enter(*w->CondBlock);
  B.setWhileCond(w, B.cmp(CmpPred::Lt, B.load(i, "i"), n, "more"));
  B.leave();
  B.enterLoopBody(*w->Body);
  Val iv = B.load(i, "i");
  fn(iv);
  B.store(i, B.binary(Opcode::Add, iv, Val::i64(1), "i.next"));
  B.leaveLoopBody();
}

Val ModuleLowering::readEditsIntoSlice(const Val &addr, const Val &len,
                                       ast::SliceType *from,
                                       ast::SliceType *to) {
  const int64_t fromStride =
      elementLayout(from->getElementType(), from->getElemMode()).Size;
  const int64_t toStride =
      elementLayout(to->getElementType(), to->getElemMode()).Size;
  Val size = B.binary(Opcode::Mul, len, Val::i64(toStride), "read.size");
  Val copy = callRuntime(names::kPaykanMalloc, {size}, "read.elems");
  // Each element as a one-element array's, read by emitEditsRead.
  auto *one = ASTCtx.getFixedArrayType(
      from->getElementType(), 1, from->getElemQual(), from->getElemMode());
  auto *into = ASTCtx.getFixedArrayType(to->getElementType(), 1,
                                        to->getElemQual(), to->getElemMode());
  forEachIndex(len, [&](const Val &i) {
    emitEditsRead(
        B.ptrAdd(addr, B.binary(Opcode::Mul, i, Val::i64(fromStride), "off"),
                 "from.addr"),
        one,
        B.ptrAdd(copy, B.binary(Opcode::Mul, i, Val::i64(toStride), "off"),
                 "to.addr"),
        into);
  });
  MemTemps.emplace_back(copy, to, len);
  return copy;
}

bool ModuleLowering::makesCells(const ast::Expr *e) const {
  return e != CellsMadeExpr && e->getNewAtomicCell() &&
         ast::isa<ast::FixedArrayType>(e->getNewAtomicCell());
}

void ModuleLowering::emitNewCells(ast::Expr *e, const Val &dst) {
  // The numbers, read as the array they are, every row's in turn.
  const size_t mark = MemTemps.size();
  const ast::Expr *saved = std::exchange(CellsMadeExpr, e);
  Val from = emitMemAddress(e);
  CellsMadeExpr = saved;
  if (!from)
    return;
  ast::Type *number = e->getResolvedType();
  int64_t count = 1;
  while (auto *f = ast::dyn_cast<ast::FixedArrayType>(number)) {
    count *= f->getLength();
    number = f->getElementType();
  }
  ast::Type *cell = e->getNewAtomicCell();
  while (auto *f = ast::dyn_cast<ast::FixedArrayType>(cell))
    cell = f->getElementType();
  ast::Type *inner = ast::cast<ast::AtomicType>(cell)->getInnerType();
  const int64_t stride = memLayout(number).Size;
  const int64_t slot = memLayout(cell).Size;
  const Type numberTy = toPIRType(number);
  auto make = [&](const Val &i) {
    Val v = B.ptrLoad(
        B.ptrAdd(from, B.binary(Opcode::Mul, i, Val::i64(stride), "num.off"),
                 "num.addr"),
        numberTy, "num");
    B.ptrStore(B.ptrAdd(dst,
                        B.binary(Opcode::Mul, i, Val::i64(slot), "cell.off"),
                        "cell.addr"),
               emitAtomicNew(inner, v, "cell"));
  };
  if (count <= kUnrolledSlots) {
    for (int64_t i = 0; i < count; ++i)
      make(Val::i64(i));
  } else {
    pir::LocalId i = B.addLocal("i", Type::I64);
    B.store(i, Val::i64(0));
    pir::While *w = B.openWhile();
    B.enter(*w->CondBlock);
    B.setWhileCond(w,
                   B.cmp(CmpPred::Lt, B.load(i, "i"), Val::i64(count), "more"));
    B.leave();
    B.enterLoopBody(*w->Body);
    Val iv = B.load(i, "i");
    make(iv);
    B.store(i, B.binary(Opcode::Add, iv, Val::i64(1), "i.next"));
    B.leaveLoopBody();
  }
  releaseMemTemps(mark);
}

void ModuleLowering::emitMemOptionalWrap(ast::Expr *e, const Val &dst) {
  // The flag, then the value in place: its own initialisation, not wrapped
  // again.
  ast::Type *optTy = e->getCoercedType();
  B.memZero(dst, Val::i64(memLayout(optTy).Size));
  B.ptrStore(dst, Val::boolean(true));
  const ast::Expr *saved = std::exchange(UnwrappedExpr, e);
  emitMemInit(e, B.ptrAdd(dst, Val::i64(memOptionalPayloadOffset(optTy)),
                          "opt.value.addr"));
  UnwrappedExpr = saved;
}

bool ModuleLowering::wrapsBeforeConverting(const ast::Expr *e) const {
  if (!isMemOptionalWrap(e) || e == UnwrappedExpr)
    return false;
  const auto *ft =
      isResultWrap(e) ? ast::dyn_cast<ast::FallibleType>(e->getResultCoercion())
                      : nullptr;
  return !ft || ft->getSuccessType() != e->getCoercedType();
}

namespace {

/// `await t`, whose value held in memory is a temporary, as a call's is.
bool isAwait(const ast::Expr *e) {
  const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
  return u && u->getOpcode() == ast::UnaryOpcode::Await;
}

} // namespace

ModuleLowering::MemValue ModuleLowering::emitMemValue(ast::Expr *e) {
  MemValue v = emitMemRead(e);
  // A slice's elements are copied by their number (emitSliceArg).
  if (!v.Addr || v.Temp || !SnapshotReads.count(e) ||
      ast::isa<ast::SliceType>(e->getResolvedType()))
    return v;
  // Read where it is, and used once operands after it have run, which may
  // write it (noteBorrowedReads): the value it has now, in a temporary.
  return {copyToTemporary(v.Addr, memTypeOf(e), "snap"), /*Temp=*/true};
}

Val ModuleLowering::copyToTemporary(const Val &addr, ast::Type *ty,
                                    const std::string &name) {
  MemLayout l = memLayout(ty);
  pir::LocalId tmp = B.addMemLocal(name, l.Size, l.Align);
  Val copy = B.localAddr(tmp, name + ".addr");
  B.memCopy(copy, addr, Val::i64(l.Size));
  emitMemRetain(copy, ty);
  // The value stays where it was read: the copy holds what it holds, and
  // runs no `__deinit__` of its own.
  emitMemMovedOut(copy, ty);
  return copy;
}

Val ModuleLowering::copySliceToTemporary(const Val &addr, const Val &len,
                                         ast::SliceType *st) {
  ast::Type *elemTy = st->getElementType();
  const bool edits = st->getElemMode() == ast::ParamMode::Inout;
  const int64_t stride = elementLayout(elemTy, st->getElemMode()).Size;
  Val size = B.binary(Opcode::Mul, len, Val::i64(stride), "snap.size");
  Val copy = callRuntime(names::kPaykanMalloc, {size}, "snap.elems");
  B.memCopy(copy, addr, size);
  // (`edit` elements are addresses, which own nothing.)
  if (!edits && (holdsRef(elemTy) || ast::holdsDeinit(elemTy)))
    forEachSlotUpTo(copy, 0, len, stride, [&](const Val &at) {
      emitMemRetain(at, elemTy);
      emitMemMovedOut(at, elemTy); // the elements stay where they are
    });
  MemTemps.emplace_back(copy, st, len);
  return copy;
}

void ModuleLowering::releaseSliceCopy(const Val &copy, const Val &len,
                                      ast::SliceType *st) {
  if (ast::Type *elemTy = st->getElementType();
      st->getElemMode() != ast::ParamMode::Inout && needsDrop(elemTy))
    forEachSlotUpTo(copy, 0, len, memLayout(elemTy).Size,
                    [&](const Val &at) { emitMemRelease(at, elemTy); });
  callRuntime(names::kPaykanFree, {copy});
}

ModuleLowering::MemValue ModuleLowering::emitMemRead(ast::Expr *e) {
  // A part of a compound assignment's target, evaluated already: the
  // statement holds a temporary's bytes.
  if (!EvaluatedOnce.empty())
    if (auto once = EvaluatedOnce.find(e); once != EvaluatedOnce.end())
      return {once->second, /*Temp=*/false};
  // An array of numbers made an array of cells here: the cells, in a
  // temporary of their own.
  if (makesCells(e)) {
    MemLayout l = memLayout(e->getNewAtomicCell());
    pir::LocalId tmp = B.addMemLocal("cells", l.Size, l.Align);
    Val addr = B.localAddr(tmp, "cells.addr");
    emitNewCells(e, addr);
    return {addr, /*Temp=*/true};
  }
  // A result whose value Sema made a cell or a frozen object here: read
  // into a temporary of its own, made so there (#494).  A place's value is
  // unique: a variable a `return` hands on leaves with its bytes, so the
  // freeze finds one owner; any other is copied, its references retained.
  if (makesResult(e)) {
    ast::Type *ty = madeResultType(e);
    const ast::Expr *saved = std::exchange(MadeResult, e);
    MemValue v = emitMemRead(e);
    MadeResult = saved;
    if (!v.Addr)
      return v;
    if (!v.Temp && leavesAtTail(e)) {
      MemLayout l = memLayout(ty);
      pir::LocalId tmp = B.addMemLocal("made", l.Size, l.Align);
      Val addr = B.localAddr(tmp, "made.addr");
      B.memCopy(addr, v.Addr, Val::i64(l.Size));
      B.memZero(v.Addr, Val::i64(l.Size));
      v = {addr, /*Temp=*/true};
    } else if (!v.Temp) {
      v = {copyToTemporary(v.Addr, ty, "made"), /*Temp=*/true};
    }
    emitResultMade(v.Addr, ty, e->getMaterialize());
    return v;
  }
  // A value converted into a result or a set value: the carrier, in a
  // temporary (wrapped first when it is an optional's present value).
  if (isResultWrap(e) && !wrapsBeforeConverting(e)) {
    ast::Type *ty = e->getResultCoercion();
    MemLayout l = memLayout(ty);
    pir::LocalId tmp = B.addMemLocal("res.conv", l.Size, l.Align);
    Val addr = B.localAddr(tmp, "res.conv.addr");
    emitResultConvert(e, ty, addr);
    return {addr, /*Temp=*/true};
  }
  // The success a `try` takes out of a result (emitCovered): a temporary's.
  if (isCoveredNow(e)) {
    Val addr = emitCovered(e);
    return {addr, /*Temp=*/true};
  }
  // `move v` of a value held in memory (the prototype): the value where it
  // is, as emitMemAddress reads it; Sema has ended `v`, whose teardown
  // still drops its own references (a copy of the bytes retains the
  // references among them).
  // (A `move` made the present value of its optional is wrapped below: the
  // coercion is the `move`'s, not its operand's.)
  if (auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
      u && u->getOpcode() == ast::UnaryOpcode::Move &&
      !(isMemOptionalWrap(e) && e != UnwrappedExpr))
    return movesBytes(u) ? emitMemMoved(u) : emitMemRead(u->getOperand());
  // A tuple or a struct made the present value of its optional: the
  // optional, in a temporary.
  if (isMemOptionalWrap(e) && e != UnwrappedExpr) {
    MemLayout l = memLayout(e->getCoercedType());
    pir::LocalId tmp = B.addMemLocal("opt", l.Size, l.Align);
    Val addr = B.localAddr(tmp, "opt.addr");
    emitMemOptionalWrap(e, addr);
    return {addr, /*Temp=*/true};
  }
  // `try e`: its operand's value, with the expressions it covers unwrapped
  // (visitTryExpr), a success held in memory in the temporary emitCovered
  // gives over.
  if (auto *t = ast::dyn_cast<ast::TryExpr>(e)) {
    const auto &covered = t->getCovered();
    const auto &types = t->getCoveredTypes();
    for (size_t i = 0; i < covered.size() && i < types.size(); ++i)
      CoveredNow[covered[i]] = types[i];
    MemValue v = emitMemRead(t->getOperand());
    for (const ast::Expr *c : covered)
      CoveredNow.erase(c);
    return v;
  }
  // `edit` elements read out of their places: the value they make, in a
  // temporary; what the value it is read of held for it goes then.
  if (readsEdits(e)) {
    ast::Type *into = e->getEditsReadInto();
    const size_t mark = MemTemps.size();
    const ast::Expr *saved = std::exchange(EditsReadExpr, e);
    MemValue from = emitMemRead(e);
    EditsReadExpr = saved;
    if (!from.Addr)
      return {};
    MemLayout l = memLayout(into);
    pir::LocalId tmp = B.addMemLocal("read", l.Size, l.Align);
    Val addr = B.localAddr(tmp, "read.addr");
    emitEditsRead(from.Addr, e->getResolvedType(), addr, into);
    if (from.Temp)
      emitMemDrop(from.Addr, e->getResolvedType());
    releaseMemTemps(mark);
    return {addr, /*Temp=*/true};
  }
  // None of an optional held in memory: all zeros.
  if (ast::isa<ast::NoneLiteral>(e)) {
    MemLayout l = memLayout(memTypeOf(e));
    pir::LocalId tmp = B.addMemLocal("none", l.Size, l.Align);
    Val addr = B.localAddr(tmp, "none.addr");
    B.memZero(addr, Val::i64(l.Size));
    return {addr, /*Temp=*/true};
  }
  // A function value made here: a lambda or a named function, written into
  // a temporary.
  if (isFunctionValueExpr(e)) {
    MemLayout l = memLayout(functionValueShape());
    pir::LocalId tmp = B.addMemLocal("fn", l.Size, l.Align);
    Val addr = B.localAddr(tmp, "fn.addr");
    if (auto *le = ast::dyn_cast<ast::LambdaExpr>(e)) {
      emitLambdaInto(le, addr);
    } else {
      auto *fnt = ast::cast<ast::FunctionType>(e->getResolvedType());
      auto *ev = ast::dyn_cast<ast::EnumValueExpr>(e);
      emitFunctionRefInto(ev ? *ev->getFunctionRef()
                             : ast::cast<ast::Identifier>(e)->getFunctionRef(),
                          fnt, addr);
    }
    return {addr, /*Temp=*/true};
  }
  // A tagged union's variant made here: written into a temporary.
  if (isVariantExpr(e)) {
    MemLayout l = memLayout(e->getResolvedType());
    pir::LocalId tmp = B.addMemLocal("variant", l.Size, l.Align);
    Val addr = B.localAddr(tmp, "variant.addr");
    emitMemInit(e, addr);
    return {addr, /*Temp=*/true};
  }
  if (auto *id = ast::dyn_cast<ast::Identifier>(e)) {
    pir::LocalId local = CurrentScope->lookup(id->getName());
    Val addr = CurrentScope->inoutType(id->getName()) != Type::Void
                   ? B.load(local, id->getName() + ".addr")
                   : B.localAddr(local, id->getName() + ".addr");
    if (!isHeldRead(id))
      return {addr};
    // A read its statement may change the variable under (noteHeldReads):
    // a copy of its own, in a temporary.
    return {copyToTemporary(addr, CurrentScope->lookupASTType(id->getName()),
                            "held"),
            /*Temp=*/true};
  }
  // An element, or a struct's field, in the bytes of the value it is part
  // of, at its offset: the whole's address first, then each part's in it,
  // outward.  A loop, as a chain of parts (`s.a.b.c`, `t.0.1`) may be
  // thousands long (frontend::kMaxChain).
  if (wholeOf(e)) {
    std::vector<ast::Expr *> parts;
    ast::Expr *whole = e;
    for (; wholeOf(whole); whole = wholeOf(whole))
      parts.push_back(whole);
    Val addr = emitMemAddress(whole);
    for (auto it = parts.rbegin(); addr && it != parts.rend(); ++it)
      addr = emitPartAddress(*it, addr);
    return {addr};
  }
  // A field, in its object: a call-rooted one (`mk().xs`) is kept until the
  // consumer is done with the address.
  if (auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    Receiver recv = emitReceiver(ma->getReceiver(), "obj");
    if (!recv)
      return {};
    ast::ClassType *ct = getExprClassType(ma->getReceiver());
    if (!ct) {
      reportInternalError("the address of field '" + ma->getFieldName() +
                          "' of a receiver of no class");
      return {};
    }
    getOrCreateClass(ct);
    if (recv.Owned.isOwned())
      MemTemps.emplace_back(recv.Owned.V, nullptr);
    return {B.fieldAddr(recv.Raw, ct->getName(), ma->getFieldName(),
                        ma->getFieldName() + ".addr")};
  }
  // A call's result, in the temporary the call wrote, or for an `edit`
  // result the storage it names, which is not the consumer's to drop.
  if (ast::isa<ast::CallExpr>(e) || ast::isa<ast::MethodCallExpr>(e) ||
      ast::isa<ast::CallValueExpr>(e) || isAwait(e))
    return {emitExpr(e), /*Temp=*/!e->isInoutResult()};
  if (ast::isa<ast::ArrayLiteralExpr>(e) ||
      ast::isa<ast::TupleLiteralExpr>(e)) {
    MemLayout l = memLayout(e->getResolvedType());
    pir::LocalId tmp = B.addMemLocal("lit", l.Size, l.Align);
    Val addr = B.localAddr(tmp, "lit.addr");
    emitMemInit(e, addr);
    return {addr, /*Temp=*/true};
  }
  // A conditional: the chosen branch's value, in a temporary.
  if (auto *te = ast::dyn_cast<ast::TernaryExpr>(e)) {
    Val cond = emitExpr(te->getCondition());
    if (!cond)
      return {};
    MemLayout l = memLayout(e->getResolvedType());
    pir::LocalId tmp = B.addMemLocal("sel", l.Size, l.Align);
    Val addr = B.localAddr(tmp, "sel.addr");
    pir::If *s = B.openIf(cond, /*withElse=*/true);
    B.enter(*s->Then);
    emitMemInit(te->getTrueExpr(), addr);
    B.leave();
    B.enter(*s->Else);
    emitMemInit(te->getFalseExpr(), addr);
    B.leave();
    return {addr, /*Temp=*/true};
  }
  reportInternalError("a value held in memory that is not a variable, a "
                      "field, an element, a literal, a conditional or a call");
  return {};
}

ast::Expr *ModuleLowering::memValueVisitsFirst(ast::Expr *e) {
  // As emitMemValue, branch by branch.
  if (isResultWrap(e) || isCoveredNow(e))
    return nullptr;
  if (isMemOptionalWrap(e) || ast::isa<ast::NoneLiteral>(e) ||
      isFunctionValueExpr(e) || isVariantExpr(e) ||
      ast::isa<ast::Identifier>(e))
    return nullptr;
  if (wholeOf(e)) {
    ast::Expr *whole = e;
    while (wholeOf(whole))
      whole = wholeOf(whole);
    return memValueVisitsFirst(whole);
  }
  if (auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e))
    return ma->getReceiver();
  if (ast::isa<ast::CallExpr>(e) || ast::isa<ast::MethodCallExpr>(e) ||
      ast::isa<ast::CallValueExpr>(e) || isAwait(e))
    return e->isInoutResult() && ast::isMemType(e->getResolvedType()) ? nullptr
                                                                      : e;
  return nullptr;
}

Val ModuleLowering::emitMemAddress(ast::Expr *e) {
  // `move v` of a value held in memory (the prototype): the value where it
  // is; Sema has ended `v`, whose teardown still drops its own references
  // (a copy of the bytes retains the references among them).
  // (Not one whose result is made a cell or frozen: emitMemRead's.)
  if (auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
      u && u->getOpcode() == ast::UnaryOpcode::Move && !movesBytes(u) &&
      !(isMemOptionalWrap(e) && e != UnwrappedExpr) && !makesResult(e) &&
      !makesCells(e))
    return emitMemAddress(u->getOperand());
  MemValue v = emitMemValue(e);
  // The temporary is what emitMemValue built: a tuple or a struct made the
  // present value of its optional is the optional (memTypeOf), whose
  // references sit after the presence flag.
  ast::Type *ty = memTypeOf(e);
  if (v.Temp && v.Addr && memHoldsRefs(ty))
    MemTemps.emplace_back(v.Addr, ty);
  return v.Addr;
}

void ModuleLowering::releaseMemTemps(size_t mark) {
  if (KeepMemTempsIn && B.block() == KeepMemTempsIn)
    return;
  while (MemTemps.size() > mark) {
    auto [v, ty, len] = MemTemps.back();
    MemTemps.pop_back();
    releaseMemTemp(v, ty, len);
  }
}

void ModuleLowering::releaseMemTemp(const Val &v, ast::Type *ty,
                                    const Val &len) {
  if (auto *st = ty ? ast::dyn_cast<ast::SliceType>(ty) : nullptr)
    releaseSliceCopy(v, len, st);
  else if (ty)
    emitMemDrop(v, ty);
  else
    emitRelease(v);
}

void ModuleLowering::forEachMemRef(
    const Val &addr, ast::Type *ty,
    const std::function<void(Val, ast::Type *)> &fn, bool set) {
  if (!addr || !holdsRef(ty))
    return;
  if (ast::Type *shape = memShapeOf(ty); shape != ty) {
    forEachMemRef(addr, shape, fn, /*set=*/false);
    return;
  }
  if (ast::isCountedRef(ty)) {
    fn(B.ptrLoad(addr, Type::Box, "elem"), set ? ty : nullptr);
    return;
  }
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    // (An `edit` element holds an address, which owns nothing.)
    for (size_t i = 0; i < tt->getArity(); ++i) {
      if (tt->getElemMode(i) == ast::ParamMode::Inout ||
          !holdsRef(tt->getElementType(i)))
        continue;
      int64_t off = tupleElementOffset(tt, i);
      forEachMemRef(off == 0 ? addr
                             : B.ptrAdd(addr, Val::i64(off), "elem.addr"),
                    tt->getElementType(i), fn, set);
    }
    return;
  }
  const auto inner = innermostElements(ast::cast<ast::FixedArrayType>(ty));
  ast::Type *elemTy = inner.first;
  forEachSlot(addr, 0, inner.second, memLayout(elemTy).Size,
              [&](const Val &at) { forEachMemRef(at, elemTy, fn, set); });
}

void ModuleLowering::forEachSlot(const Val &base, int64_t from, int64_t to,
                                 int64_t stride,
                                 const std::function<void(Val)> &fn) {
  if (to - from <= kUnrolledSlots) {
    for (int64_t i = from; i < to; ++i)
      fn(i == 0 ? base : B.ptrAdd(base, Val::i64(i * stride), "elem.addr"));
    return;
  }
  forEachSlotUpTo(base, from, Val::i64(to), stride, fn);
}

void ModuleLowering::forEachSlotUpTo(const Val &base, int64_t from,
                                     const Val &to, int64_t stride,
                                     const std::function<void(Val)> &fn) {
  pir::LocalId i = B.addLocal("i", Type::I64);
  B.store(i, Val::i64(from));
  pir::While *w = B.openWhile();
  B.enter(*w->CondBlock);
  B.setWhileCond(w, B.cmp(CmpPred::Lt, B.load(i, "i"), to, "more"));
  B.leave();
  B.enterLoopBody(*w->Body);
  Val iv = B.load(i, "i");
  Val off = B.binary(Opcode::Mul, iv, Val::i64(stride), "elem.off");
  fn(B.ptrAdd(base, off, "elem.addr"));
  B.store(i, B.binary(Opcode::Add, iv, Val::i64(1), "i.next"));
  B.leaveLoopBody();
}

void ModuleLowering::emitMemRetain(const Val &addr, ast::Type *ty) {
  // A class value of a set value's is never null (neverNull).
  forEachMemRef(addr, ty, [&](const Val &box, ast::Type *refTy) {
    emitRetain(box, /*lend=*/false, refTy);
  });
}

void ModuleLowering::emitMemRelease(const Val &addr, ast::Type *ty) {
  // A struct's `__deinit__` runs before its fields are let go: the walk
  // that knows where each struct starts.
  if (ast::holdsDeinit(ty)) {
    emitMemReleaseByTag(addr, ty);
    return;
  }
  forEachMemRef(addr, ty,
                [&](const Val &box, ast::Type *) { emitRelease(box); });
}

void ModuleLowering::emitMemMovedOut(const Val &src, ast::Type *ty) {
  if (src && ast::holdsDeinit(ty))
    emitMemReleaseByTag(src, ty, /*movedOut=*/true);
}

void ModuleLowering::emitMemDrop(const Val &local, ast::Type *ty) {
  const size_t n = memReleaseCount(ty);
  if (local && n > kReleasesInPlace) {
    if (n > ReleasesInPlaceLeft) {
      B.call(dropFunction(ty), {{Type::Ptr}, Type::Void}, {local});
      return;
    }
    ReleasesInPlaceLeft -= n;
  }
  emitMemRelease(local, ty);
}

size_t ModuleLowering::memReleaseCount(ast::Type *ty) {
  if (!needsDrop(ty))
    return 0;
  if (auto it = MemReleaseCounts.find(ty); it != MemReleaseCounts.end())
    return it->second;
  size_t n = 0;
  if (ast::Type *shape = memShapeOf(ty); shape != ty) {
    n = memReleaseCount(shape);
  } else if (ast::isCountedRef(ty)) {
    n = 1;
  } else if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    for (size_t i = 0; i < tt->getArity(); ++i)
      if (tt->getElemMode(i) != ast::ParamMode::Inout)
        n += memReleaseCount(tt->getElementType(i));
    // (A `__deinit__` is as much code as a release.)
    if (auto *st = ast::dyn_cast<ast::StructType>(tt);
        st && st->getDeinitMethod())
      ++n;
  } else {
    const auto inner = innermostElements(ast::cast<ast::FixedArrayType>(ty));
    const size_t each = memReleaseCount(inner.first);
    n = inner.second <= kUnrolledSlots
            ? static_cast<size_t>(inner.second) * each
            : each;
  }
  MemReleaseCounts[ty] = n;
  return n;
}

std::string ModuleLowering::dropFunction(ast::Type *ty) {
  const std::string name = std::string(pir::kDropPrefix) + ast::typeName(ty);
  if (FuncByName.count(name))
    return name;
  pir::Function *fn = getOrCreateFunction(name, {{Type::Ptr}, Type::Void});
  fn->Params[0].Name = "at";
  FunctionStateGuard fnState(*this, fn, nullptr, nullptr);
  emitMemReleaseByTag(Val(pir::Operand::value(fn->Params[0]), Type::Ptr), ty);
  B.emitRetVoid();
  return name;
}

void ModuleLowering::emitMemReleaseByTag(const Val &addr, ast::Type *ty,
                                         bool movedOut) {
  // Letting go visits what there is to let go of; a move out, the structs
  // whose `__deinit__` the value it left would run.
  auto visits = [&](const ast::Type *t) {
    return movedOut ? ast::holdsDeinit(t) : needsDrop(t);
  };
  if (!visits(ty))
    return;
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ty)) {
    emitMemReleaseByTag(addr, qt->getInnerType(), movedOut);
    return;
  }
  if (ast::EnumType *et = payloadEnum(ty)) {
    // The tag's variant only: every other one's fields are zeros.
    pir::Switch *s = B.openSwitch(B.ptrLoad(addr, Type::I64, "tag"));
    for (size_t i = 0; i < et->getNumVariants(); ++i) {
      ast::StructType *payload = et->getPayload(i);
      if (!payload || !visits(payload))
        continue;
      B.enter(B.addCase(s, Val::i64(static_cast<int64_t>(i))));
      emitMemReleaseByTag(
          B.ptrAdd(addr, Val::i64(variantPayloadOffset(et, i)), "variant.addr"),
          payload, movedOut);
      B.leave();
    }
    return;
  }
  if (ast::Type *shape = memShapeOf(ty); shape != ty) {
    emitMemReleaseByTag(addr, shape, movedOut);
    return;
  }
  if (ast::isCountedRef(ty)) {
    if (!movedOut)
      emitRelease(B.ptrLoad(addr, Type::Box, "elem"));
    return;
  }
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    // A struct's own `__deinit__` first, on the whole value; then its
    // fields, each in turn.  One moved out of has none to run.
    if (auto *st = ast::dyn_cast<ast::StructType>(tt);
        st && st->getDeinitMethod()) {
      Val flag = B.ptrAdd(addr, Val::i64(deinitFlagOffset(st)), "live.addr");
      if (movedOut) {
        B.ptrStore(flag, Val::boolean(false));
      } else {
        pir::If *live =
            B.openIf(B.ptrLoad(flag, Type::Bool, "live"), /*withElse=*/false);
        B.enter(*live->Then);
        B.ptrStore(flag, Val::boolean(false));
        pir::Function *deinit =
            lookupTypeFunction(st->getName(), st->getName() + names::kNameSep +
                                                  names::kMethodDeinit);
        if (deinit)
          B.call(deinit->Name, deinit->Sig, {addr});
        else
          reportInternalError("no function for '" + st->getName() + "." +
                              names::kMethodDeinit + "'");
        B.leave();
      }
    }
    for (size_t i = 0; i < tt->getArity(); ++i) {
      if (tt->getElemMode(i) == ast::ParamMode::Inout ||
          !visits(tt->getElementType(i)))
        continue;
      const int64_t off = tupleElementOffset(tt, i);
      emitMemReleaseByTag(off == 0 ? addr
                                   : B.ptrAdd(addr, Val::i64(off), "elem.addr"),
                          tt->getElementType(i), movedOut);
    }
    return;
  }
  const auto inner = innermostElements(ast::cast<ast::FixedArrayType>(ty));
  ast::Type *elemTy = inner.first;
  forEachSlot(
      addr, 0, inner.second, memLayout(elemTy).Size,
      [&](const Val &at) { emitMemReleaseByTag(at, elemTy, movedOut); });
}

ast::Expr *ModuleLowering::wholeOf(ast::Expr *e) {
  if (auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    ast::Type *arrTy = se->getArray()->getResolvedType();
    return ast::isa<ast::FixedArrayType>(arrTy) ||
                   ast::isa<ast::SliceType>(arrTy)
               ? se->getArray()
               : nullptr;
  }
  if (auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e))
    return ti->getTuple();
  if (auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e))
    return getExprStructType(ma->getReceiver()) ? ma->getReceiver() : nullptr;
  return nullptr;
}

Val ModuleLowering::emitPartAddress(ast::Expr *e, const Val &whole) {
  if (auto *se = ast::dyn_cast<ast::SubscriptExpr>(e))
    return elementAddressIn(se->getArray(), se->getIndex(), whole);
  if (auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e))
    return tupleElementIn(ti->getTuple(), ti->getIndex(), whole);
  // A struct's field is in the struct's bytes, at its offset, like a
  // tuple's element.
  auto *ma = ast::cast<ast::MemberAccessExpr>(e);
  int idx =
      getExprStructType(ma->getReceiver())->fieldIndex(ma->getFieldName());
  assert(idx >= 0 && "Sema should have verified the field exists");
  return tupleElementIn(ma->getReceiver(), static_cast<size_t>(idx), whole);
}

Val ModuleLowering::emitFixedElementAddress(ast::Expr *array,
                                            ast::Expr *index) {
  Val base = emitMemAddress(array);
  if (!base)
    return Val();
  return elementAddressIn(array, index, base);
}

Val ModuleLowering::elementAddressIn(ast::Expr *array, ast::Expr *index,
                                     const Val &base) {
  auto *ft = ast::dyn_cast<ast::FixedArrayType>(array->getResolvedType());
  auto *st = ft ? nullptr : ast::cast<ast::SliceType>(array->getResolvedType());
  ast::Type *elemTy = ft ? ft->getElementType() : st->getElementType();
  const ast::ParamMode mode = ft ? ft->getElemMode() : st->getElemMode();
  int64_t elemSize = elementLayout(elemTy, mode).Size;
  // An `edit` element's slot holds the address of its place, which is the
  // element's (docs/language/09-arrays.md, "Borrowed elements").
  auto place = [&](const Val &slot) {
    return mode == ast::ParamMode::Inout
               ? B.ptrLoad(slot, Type::Ptr, "elem.place")
               : slot;
  };
  // Sema checked a constant index into a fixed-size array.
  if (auto *lit = ast::dyn_cast<ast::IntegerLiteral>(index); lit && ft)
    return place(lit->getValue() == 0
                     ? base
                     : B.ptrAdd(base, Val::i64(lit->getValue() * elemSize),
                                "elem.addr"));
  Val idx = emitExpr(index);
  if (!idx)
    return Val();
  Val len = ft ? Val::i64(ft->getLength()) : emitSliceLength(array);
  Val neg = B.cmp(CmpPred::Lt, idx, Val::i64(0), "idx.neg");
  Val over = B.cmp(CmpPred::Ge, idx, len, "idx.over");
  pir::If *s = B.openIf(B.select(neg, Val::boolean(true), over, "idx.bad"),
                        /*withElse=*/false);
  B.enter(*s->Then);
  callRuntime(names::kPaykanPanicIndex, {idx, len});
  B.emitUnreachable();
  B.leave();
  Val off = B.binary(Opcode::Mul, idx, Val::i64(elemSize), "elem.off");
  return place(B.ptrAdd(base, off, "elem.addr"));
}

Val ModuleLowering::emitTupleElementAddress(ast::Expr *tuple, size_t index) {
  Val base = emitMemAddress(tuple);
  if (!base)
    return Val();
  return tupleElementIn(tuple, index, base);
}

Val ModuleLowering::tupleElementIn(ast::Expr *tuple, size_t index,
                                   const Val &base) {
  auto *tt = ast::cast<ast::TupleType>(tuple->getResolvedType());
  int64_t off = tupleElementOffset(tt, index);
  Val slot = off == 0 ? base : B.ptrAdd(base, Val::i64(off), "elem.addr");
  // An `edit` element's slot holds its place's address.
  return tt->getElemMode(index) == ast::ParamMode::Inout
             ? B.ptrLoad(slot, Type::Ptr, "elem.place")
             : slot;
}

Val ModuleLowering::emitElementLoad(const Val &addr, ast::Type *ty,
                                    bool stable) {
  const bool ref = ast::isCountedRef(ty);
  return B.ptrLoad(addr, ref ? Type::Box : toPIRType(ty), "elem",
                   ref && stable);
}

Val ModuleLowering::ownElementRead(ast::Expr *node, const Val &elem,
                                   size_t mark) {
  if (elem.Ty == Type::Box && exprProducesFreshBox(node))
    emitRetain(elem, /*lend=*/false, node->getResolvedType());
  releaseMemTemps(mark);
  return elem;
}

void ModuleLowering::emitMemInit(ast::Expr *e, const Val &dst) {
  // An array of numbers made an array of cells here.
  if (makesCells(e)) {
    emitNewCells(e, dst);
    return;
  }
  // A result whose value Sema made a cell or a frozen object here: written,
  // then made so in place (#494); a variable a `return` hands on, made so
  // as it leaves (emitMemRead).
  if (makesResult(e)) {
    ast::Type *ty = madeResultType(e);
    if (leavesAtTail(e)) {
      if (MemValue v = emitMemRead(e); v.Addr)
        B.memCopy(dst, v.Addr, Val::i64(memLayout(ty).Size));
      return;
    }
    const ast::Expr *saved = std::exchange(MadeResult, e);
    emitMemInit(e, dst);
    MadeResult = saved;
    emitResultMade(dst, ty, e->getMaterialize());
    return;
  }
  // A value converted into a result or a set value: the carrier is built
  // in place (wrapped first when it is an optional's present value).
  if (isResultWrap(e) && !wrapsBeforeConverting(e)) {
    emitResultConvert(e, e->getResultCoercion(), dst);
    return;
  }
  // `move v` of a value held in memory (the prototype): the value as it
  // is; Sema has ended `v`.
  if (isMemOptionalWrap(e) && e != UnwrappedExpr) {
    emitMemOptionalWrap(e, dst);
    return;
  }
  if (auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
      u && u->getOpcode() == ast::UnaryOpcode::Move) {
    if (movesBytes(u)) {
      if (Val from = emitMemMoved(u).Addr)
        B.memCopy(dst, from,
                  Val::i64(memLayout(memTypeOf(u->getOperand())).Size));
      return;
    }
    e = u->getOperand();
  }
  // `edit` elements read out of their places (emitMemRead's temporary,
  // whose references move here).
  if (readsEdits(e)) {
    if (MemValue v = emitMemRead(e); v.Addr)
      B.memCopy(dst, v.Addr, Val::i64(memLayout(e->getEditsReadInto()).Size));
    return;
  }
  ast::Type *ty = e == UnwrappedExpr ? e->getResolvedType() : memTypeOf(e);
  // A local a `return` hands on (Sema: its last use) leaves with its
  // bytes when it holds a struct with a `__deinit__` (#378), or when its
  // result is made a cell or frozen there (#494): the result is the value,
  // and the local's teardown finds zeros.
  if ((ast::holdsDeinit(ty) && leavesAtTail(e)) || leavesIntoMade(e)) {
    MemValue from = emitMemRead(e);
    if (from.Addr && !from.Temp) {
      const Val size = Val::i64(memLayout(ty).Size);
      B.memCopy(dst, from.Addr, size);
      B.memZero(from.Addr, size);
      return;
    }
  }
  // A tagged union's variant: its tag, then its fields, in place.
  if (auto *call = ast::dyn_cast<ast::CallExpr>(e);
      call && call->getVariantEnum()) {
    TryHoldMark holds(*this);
    holdInPlace(e, ty, dst);
    emitVariantInit(call, dst);
    return;
  }
  if (auto *ev = ast::dyn_cast<ast::EnumValueExpr>(e);
      ev && isVariantExpr(ev)) {
    B.memZero(dst, Val::i64(memLayout(ty).Size));
    B.ptrStore(dst, Val::i64(ev->getValue()));
    return;
  }
  // A literal whose elements hold a `try` is built in held storage.
  TryHoldMark holds(*this);
  if (ast::isa<ast::TupleLiteralExpr>(e) || ast::isa<ast::ArrayLiteralExpr>(e))
    holdInPlace(e, ty, dst);
  if (auto *tl = ast::dyn_cast<ast::TupleLiteralExpr>(e)) {
    auto *tt = ast::cast<ast::TupleType>(ty);
    for (size_t i = 0; i < tl->getNumElements(); ++i) {
      int64_t off = tupleElementOffset(tt, i);
      Val at = off == 0 ? dst : B.ptrAdd(dst, Val::i64(off), "elem.addr");
      if (tt->getElemMode(i) == ast::ParamMode::Inout)
        emitEditElementInit(tl->getElements()[i], at);
      else
        emitElementInit(tl->getElements()[i], tt->getElementType(i), at);
    }
    return;
  }
  auto *lit = ast::dyn_cast<ast::ArrayLiteralExpr>(e);
  if (!lit) {
    // A temporary's references move here; any other value's are shared.
    size_t mark = MemTemps.size();
    MemValue src = emitMemValue(e);
    if (!src.Addr)
      return;
    B.memCopy(dst, src.Addr, Val::i64(memLayout(ty).Size));
    if (!src.Temp) {
      emitMemRetain(dst, ty);
      // A struct with a `__deinit__` is never copied.  A part of a
      // temporary leaves it (Sema): the temporary, which ends with the
      // statement, lets go of the part without its `__deinit__`.  Any
      // other read is the compiler's own second look at a value that
      // stays where it is.
      emitMemMovedOut(e->leavesTemporary() ? src.Addr : dst, ty);
    }
    releaseMemTemps(mark);
    return;
  }
  auto *ft = ast::cast<ast::FixedArrayType>(ty);
  ast::Type *elemTy = ft->getElementType();
  const bool edits = ft->getElemMode() == ast::ParamMode::Inout;
  int64_t elemSize = elementLayout(elemTy, ft->getElemMode()).Size;
  if (lit->isRepeat()) {
    emitFixedRepeat(lit, ft, dst);
    return;
  }
  for (size_t i = 0; i < lit->getNumElements(); ++i) {
    Val at = i == 0
                 ? dst
                 : B.ptrAdd(dst, Val::i64(static_cast<int64_t>(i) * elemSize),
                            "elem.addr");
    if (edits)
      emitEditElementInit(lit->getElements()[i], at);
    else
      emitElementInit(lit->getElements()[i], elemTy, at);
  }
}

void ModuleLowering::emitEditElementInit(ast::Expr *e, const Val &dst) {
  std::vector<Val> keep;
  Val addr = emitInoutArg(e, keep, /*keepObject=*/ElementKeeps != nullptr);
  if (!addr)
    return;
  B.ptrStore(dst, addr);
  for (const Val &box : keep) {
    if (ElementKeeps)
      ElementKeeps->push_back(box);
    else
      MemTemps.emplace_back(box, nullptr);
  }
}

void ModuleLowering::emitElementInit(ast::Expr *e, ast::Type *ty,
                                     const Val &dst) {
  if (ast::isMemType(ty)) {
    emitMemInit(e, dst);
    return;
  }
  if (ast::isCountedRef(ty)) { // the slot owns a reference
    // An element destructured into a `weak` variable: its weak reference,
    // made here (emitWeakOf), and none in the slot.
    if (auto it = WeakElements.find(e); it != WeakElements.end()) {
      if (Val weak = emitWeakOf(e, "elem.weak")) {
        B.store(it->second, weak);
        B.ptrStore(dst, Val::null(Type::Box));
      }
      return;
    }
    if (Val box = emitAsShared(e))
      B.ptrStore(dst, box);
    return;
  }
  if (Val v = emitExpr(e))
    B.ptrStore(dst, coerceTo(v, toPIRType(ty)));
}

void ModuleLowering::emitFixedRepeat(ast::ArrayLiteralExpr *lit,
                                     ast::FixedArrayType *ft, const Val &dst) {
  ast::Expr *elem = lit->getElements().front();
  ast::Type *elemTy = ft->getElementType();
  const int64_t elemSize = memLayout(elemTy).Size;
  // A value that is not Copyable: evaluated for each element, in order.
  if (lit->isEachElement()) {
    forEachSlot(dst, 0, ft->getLength(), elemSize,
                [&](const Val &at) { emitElementInit(elem, elemTy, at); });
    return;
  }
  // A number into cells (`[0; 4]` into `[atomic int; 4]`): evaluated once,
  // and a new cell holding it for each element, each a counter of its own.
  if (auto *at = ast::dyn_cast<ast::AtomicType>(elemTy);
      at && elem->getNewAtomicCell()) {
    Val v = emitExpr(elem);
    if (!v)
      return;
    forEachSlot(dst, 0, ft->getLength(), elemSize, [&](const Val &slot) {
      B.ptrStore(slot, emitAtomicNew(at->getInnerType(), v, "cell"));
    });
    return;
  }
  if (ast::isa<ast::BuiltinType>(elemTy) && isZeroLiteral(elem)) {
    B.memZero(dst, Val::i64(memLayout(ft).Size));
    return;
  }
  // The value is evaluated once, into the first slot; the others copy it.
  const bool inMem = ast::isMemType(elemTy);
  const bool ref = ast::isCountedRef(elemTy);
  Val v;
  if (inMem) {
    emitMemInit(elem, dst);
  } else {
    v = ref ? emitAsShared(elem) : emitExpr(elem);
    if (!v)
      return;
    if (!ref)
      v = coerceTo(v, toPIRType(elemTy));
    B.ptrStore(dst, v);
  }
  forEachSlot(dst, 1, ft->getLength(), elemSize, [&](const Val &at) {
    if (inMem) {
      B.memCopy(at, dst, Val::i64(elemSize));
      emitMemRetain(at, elemTy);
      return;
    }
    B.ptrStore(at, v);
    if (ref) // each slot owns a reference
      emitRetain(v, /*lend=*/false, elemTy);
  });
}

pir::LocalId ModuleLowering::declareMemVar(const std::string &name,
                                           ast::Type *ty, ast::Expr *init) {
  MemLayout l = memLayout(ty);
  pir::LocalId local = B.addMemLocal(name, l.Size, l.Align);
  Val addr = B.localAddr(local, name + ".addr");
  // A variable with `edit` elements keeps the objects of the places they
  // name for as long as it can be used, as an `edit` local does.
  std::vector<Val> keep;
  std::vector<Val> *savedKeeps = std::exchange(
      ElementKeeps, init && ast::holdsEditElement(ty) ? &keep : nullptr);
  if (init)
    emitMemInit(init, addr);
  else
    B.memZero(addr, Val::i64(l.Size));
  ElementKeeps = savedKeeps;
  if (!keep.empty())
    holdObjects(name, std::move(keep), MemTemps.size());
  CurrentScope->declare(name, local, ty);
  return local;
}

void ModuleLowering::declareMemParam(const std::string &name,
                                     const pir::Value &arg, ast::Type *ty,
                                     ast::ParamMode mode, ast::Qualifier qual) {
  Val addr(pir::Operand::value(arg), Type::Ptr);
  if (mode == ast::ParamMode::Value) {
    // The callee's own copy: what it changes, the caller's value keeps.  A
    // value holding a unique reference reaches here only by moving or as a
    // temporary, so its references are taken over, and the caller's
    // teardown of its storage finds zeros: nothing is counted twice.  (A
    // result's success is in the parameter's form: `shared view Node ! E`
    // copies.)
    MemLayout l = memLayout(ty);
    pir::LocalId local = B.addMemLocal(name, l.Size, l.Align);
    Val own = B.localAddr(local, name + ".addr");
    B.memCopy(own, addr, Val::i64(l.Size));
    if (B.function()->IsAsync) {
      // A task's own already (emitAsyncStart): only its block is left.
      callRuntime(names::kPaykanFree, {addr});
      CurrentScope->declare(name, local, ty);
      return;
    }
    if (holdsUnique(ty, qual)) {
      B.memZero(addr, Val::i64(l.Size));
    } else {
      emitMemRetain(own, ty);
      // A struct with a `__deinit__` a borrowed element names runs it
      // where it is, not in this copy.
      emitMemMovedOut(own, ty);
    }
    CurrentScope->declare(name, local, ty);
    return;
  }
  pir::LocalId local = B.addLocal(name, Type::Ptr);
  if (mode == ast::ParamMode::View)
    B.markView(local);
  B.store(local, addr);
  CurrentScope->declareInout(name, local, Type::Mem, ty);
  CurrentScope->markStable(name);
}

bool ModuleLowering::isSliceArg(const ast::Expr *arg) {
  return ast::dyn_cast<ast::SliceType>(arg->getCoercedType()) ||
         ast::dyn_cast<ast::SliceType>(arg->getResolvedType());
}

bool ModuleLowering::emitSliceArg(ast::Expr *arg, std::vector<Val> &args) {
  // A fixed-size array's bytes (a temporary is released after the call),
  // or the elements of the slice passed on: a copy of them, released after
  // the call too, when an argument after it may write them (SnapshotReads),
  // as an array's are copied (emitMemValue).
  Val addr = emitMemAddress(arg);
  if (!addr)
    return false;
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(arg->getResolvedType())) {
    args.push_back(addr);
    args.push_back(Val::i64(ft->getLength()));
    return true;
  }
  Val len = emitSliceLength(arg);
  // `edit` elements read out of their places, into memory of the call's:
  // a copy made now, which no later argument writes.
  if (auto *into = arg->getEditsReadInto()
                       ? ast::dyn_cast<ast::SliceType>(arg->getEditsReadInto())
                       : nullptr) {
    args.push_back(readEditsIntoSlice(
        addr, len, ast::cast<ast::SliceType>(arg->getResolvedType()), into));
    args.push_back(len);
    return true;
  }
  if (auto snap = SnapshotReads.find(arg); snap != SnapshotReads.end()) {
    // The elements, as many as the slice has when the call runs, in memory
    // allocated for the call: the one copy of a value read where it is that
    // costs an allocation, so the program is told where it is made, once a
    // place (ProgramLowering::warn).
    PL.warn(*Source, arg->getLocation(),
            callLabel(snap->second.Writer) +
                " in a later argument may write the elements of slice '" +
                ast::cast<ast::Identifier>(arg)->getName() +
                "': they are copied to the heap before the call to " +
                callLabel(snap->second.User));
    addr = copySliceToTemporary(
        addr, len, ast::cast<ast::SliceType>(arg->getResolvedType()));
  }
  args.push_back(addr);
  args.push_back(len);
  return true;
}

std::string ModuleLowering::callLabel(const ast::Expr *e) const {
  if (const auto *ce = ast::dyn_cast<ast::CallExpr>(e)) {
    // As Sema names it, though in another module's template, as the
    // template's file does: that module's functions unqualified.  Another
    // module's (a submodule's too) keep the module's full name, as Sema's
    // errors in the instantiation give it: the qualifier the file imports
    // it under is not known here.
    const std::string &name = ce->getCalleeName();
    if (!Source->Module.empty()) {
      auto own = PL.ByCanonical.find(Source->Module);
      std::string symbol;
      if (own != PL.ByCanonical.end() && own->second &&
          PL.hiddenOrigin(name, symbol) == own->second)
        return "'" + symbol + "'";
    }
    return "'" + sema::Sema::plainDisplayName(name) + "'";
  }
  if (const auto *mc = ast::dyn_cast<ast::MethodCallExpr>(e))
    return "'" + mc->getMethodName() + "'";
  if (const auto *be = ast::dyn_cast<ast::BinaryExpr>(e))
    return "'" + std::string(be->getOpcodeStr()) + "'";
  return "a function value";
}

Val ModuleLowering::emitSliceLength(ast::Expr *e) {
  const std::string &name = ast::cast<ast::Identifier>(e)->getName();
  return B.load(CurrentScope->lookup(name + ".len"), name + ".len");
}

Val ModuleLowering::emitMemResultSlot(ast::Type *ty) {
  MemLayout l = memLayout(ty);
  pir::LocalId tmp = B.addMemLocal("res", l.Size, l.Align);
  return B.localAddr(tmp, "res.addr");
}

void ModuleLowering::emitMemAssign(const Val &dst, ast::Type *placeTy,
                                   ast::Expr *value, bool reached) {
  // A literal is built in a temporary first: its elements may read the
  // value it replaces (`xs = [xs[1], xs[0]];`, `t = (t.1, t.0);`).
  ast::Type *ty = memTypeOf(value);
  size_t mark = MemTemps.size();
  MemValue src = emitMemValue(value);
  if (!src.Addr)
    return;
  // The new references are taken before the old ones go (`xs = xs;`).
  if (!src.Temp)
    emitMemRetain(src.Addr, ty);
  // The old value is the place's: of its type, whose release may run a
  // `__deinit__` where the new value's may not.
  const Val old = emitMemSetAside(dst, placeTy, reached);
  B.memCopy(dst, src.Addr, Val::i64(memLayout(ty).Size));
  if (!src.Temp) // as in emitMemInit
    emitMemMovedOut(value->leavesTemporary() ? src.Addr : dst, ty);
  if (old)
    emitMemRelease(old, placeTy);
  releaseMemTemps(mark);
}

Val ModuleLowering::emitMemSetAside(const Val &dst, ast::Type *ty,
                                    bool reached) {
  // A `__deinit__` is the program's code, a struct's in the value or an
  // object's that dies with it: it may reach the storage the value is in,
  // through another reference to the object that holds it, and read or
  // assign it.  So the value leaves the storage first, and is destroyed
  // once the new one is there, as a reference that is replaced is released
  // after the store (releaseAfterStore).  A value that runs a struct's
  // `__deinit__` goes so wherever it is (#378).
  if (!ast::holdsDeinit(ty) && !releaseAfterStore(ty, reached)) {
    emitMemRelease(dst, ty);
    return Val();
  }
  const MemLayout l = memLayout(ty);
  const pir::LocalId slot = B.addMemLocal("mem.old", l.Size, l.Align);
  const Val old = B.localAddr(slot, "mem.old.addr");
  B.memCopy(old, dst, Val::i64(l.Size));
  return old;
}

bool ModuleLowering::releaseAfterStore(ast::Type *ty, bool reached) {
  return reached && mayRunDeinit(ty);
}

bool ModuleLowering::placeMayBeReached(ast::Expr *place) {
  // A struct's field and a fixed-size array's element are in the storage
  // of what holds them; an object's field, a slice's element and what a
  // call's `edit` result names are not the function's own.
  for (;;) {
    if (auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(place)) {
      if (!getExprStructType(ma->getReceiver()))
        return true;
      place = ma->getReceiver();
    } else if (auto *se = ast::dyn_cast<ast::SubscriptExpr>(place)) {
      if (!ast::isa<ast::FixedArrayType>(se->getArray()->getResolvedType()))
        return true;
      place = se->getArray();
    } else {
      break;
    }
  }
  const auto *id = ast::dyn_cast<ast::Identifier>(place);
  return !id || variableMayBeReached(id->getName());
}

ast::Type *ModuleLowering::variablePlaceType(const std::string &name,
                                             ast::Type *valueTy) {
  // An `edit` name's storage is of the type it is declared with; a
  // variable's own, of its type (a value held in memory is never narrowed
  // to its value's, as a reference variable is).
  ast::Type *ty = CurrentScope->inoutType(name) != Type::Void
                      ? CurrentScope->inoutPlaceType(name)
                      : CurrentScope->lookupASTType(name);
  return ty ? ty : valueTy;
}

bool ModuleLowering::variableMayBeReached(const std::string &name) {
  // The value a struct's `__init__` makes is where its caller's temporary
  // is (lowerStructDecl), which no other code names.
  if (name == names::kSelf && StructInit && B.function() == StructInit)
    return false;
  return CurrentScope->inoutType(name) != Type::Void;
}

// -- Tuples and structs: their layouts, text and equality

std::string writtenTypeName(const std::string &name) {
  auto nameChar = [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
  };
  std::string shown;
  for (size_t i = 0; i < name.size(); ++i) {
    if (name[i] != '$' || (i > 0 && nameChar(name[i - 1]))) {
      shown += name[i];
      continue;
    }
    // A type's canonical name, `$<module>::<name>`: its last part.
    size_t end = i + 1;
    while (end < name.size() && (nameChar(name[end]) || name[end] == ':'))
      ++end;
    const size_t sep = name.rfind(names::kQualSep, end);
    if (sep == std::string::npos || sep <= i) {
      shown += name[i];
      continue;
    }
    i = sep + std::string_view(names::kQualSep).size() - 1;
  }
  return shown;
}

namespace {

/// Append @p name as a layout writes it (Runtime.h, "Structs"): its length,
/// then its bytes packed eight to a word, the first byte in the lowest eight
/// bits.
void appendName(std::vector<int64_t> &words, const std::string &name) {
  words.push_back(static_cast<int64_t>(name.size()));
  for (size_t i = 0; i < name.size(); i += 8) {
    uint64_t word = 0;
    for (size_t k = 0; k < 8 && i + k < name.size(); ++k)
      word |= static_cast<uint64_t>(static_cast<unsigned char>(name[i + k]))
              << (8 * k);
    words.push_back(static_cast<int64_t>(word));
  }
}

/// The kind of a layout entry for the tuple or struct @p t.
int64_t aggregateKind(const ast::TupleType *t) {
  return ast::isa<ast::StructType>(t) ? int64_t{names::kNativeKindStruct}
                                      : int64_t{names::kNativeKindTuple};
}

} // namespace

void ModuleLowering::appendTupleLayout(std::vector<int64_t> &words,
                                       ast::TupleType *t,
                                       std::vector<ast::Type *> &customs) {
  auto *st = ast::dyn_cast<ast::StructType>(t);
  words.push_back(static_cast<int64_t>(t->getArity()));
  // A variant's fields are shown under the variant's name, `Move(x: 1)`.
  if (st && st->getVariantEnum())
    appendName(words,
               *st->getVariantEnum()->getVariants()[st->getVariantIndex()]);
  else if (st)
    appendName(words, writtenTypeName(st->getName()));
  for (size_t i = 0; i < t->getArity(); ++i) {
    if (st)
      appendName(words, st->getFieldName(i));
    appendLayoutEntry(words, t->getElementType(i), tupleElementOffset(t, i),
                      customs);
  }
}

void ModuleLowering::appendLayoutEntry(std::vector<int64_t> &words,
                                       ast::Type *e, int64_t off,
                                       std::vector<ast::Type *> &customs) {
  // A struct or an enum that writes its own `equals` or `toString`: its
  // index in the caller's table of functions, which of the two it writes,
  // then its entry, for what it does not write.
  const bool ownEq = ownSlotMethod(e, names::kMethodEquals) != nullptr;
  const bool ownText = ownSlotMethod(e, names::kMethodToString) != nullptr;
  if (ownEq || ownText) {
    auto at = std::find(customs.begin(), customs.end(), e);
    if (at == customs.end())
      at = customs.insert(at, e);
    words.push_back(names::kNativeKindCustom);
    words.push_back(off);
    words.push_back(static_cast<int64_t>(at - customs.begin()));
    words.push_back(ownEq ? 1 : 0);
    words.push_back(ownText ? 1 : 0);
  }
  if (auto *et = isResultType(e) ? resultCarrier(e)
                                 : ast::dyn_cast<ast::EnumType>(e)) {
    words.push_back(names::kNativeKindEnum);
    words.push_back(off);
    appendEnumLayout(words, et, customs);
    return;
  }
  // A fixed-size array: its elements one after another, each an entry at
  // its own start.
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(e)) {
    words.push_back(names::kNativeKindArray);
    words.push_back(off);
    words.push_back(static_cast<int64_t>(ft->getLength()));
    words.push_back(memLayout(ft->getElementType()).Size);
    appendLayoutEntry(words, ft->getElementType(), 0, customs);
    return;
  }
  // An optional enum: the presence flag at the entry's offset, then a
  // whole entry for the value (Runtime.h, "Tuples"), as an optional
  // struct's is; an enum without fields is the payload of an inline
  // optional (8 bytes in).  An optional result or set value is one of its
  // carrier.
  ast::Type *optValue =
      ast::isa<ast::OptionalType>(e) ? ast::stripOptional(e) : nullptr;
  if (auto *et = !optValue ? nullptr
                 : isResultType(optValue)
                     ? resultCarrier(optValue)
                     : ast::dyn_cast<ast::EnumType>(optValue)) {
    words.push_back(names::kNativeKindOptional);
    words.push_back(off);
    words.push_back(names::kNativeKindEnum);
    appendLayoutEntry(words, optValue,
                      off + (ast::isPayloadEnum(et)
                                 ? memOptionalPayloadOffset(e)
                                 : int64_t{8}),
                      customs);
    return;
  }
  ast::TupleType *nested = ast::isFunctionValue(e)
                               ? functionValueShape()
                               : ast::dyn_cast<ast::TupleType>(e);
  words.push_back(nested ? aggregateKind(nested) : int64_t{nativeTypeKind(e)});
  words.push_back(off);
  if (nested) {
    appendTupleLayout(words, nested, customs);
  } else if (ast::isMemOptional(e)) {
    // An optional tuple or struct: the presence flag at the entry's
    // offset, then a whole entry for the value (Runtime.h, "Tuples").
    auto *value = ast::cast<ast::TupleType>(ast::stripOptional(e));
    words.push_back(aggregateKind(value));
    appendLayoutEntry(words, value, off + memOptionalPayloadOffset(e), customs);
  } else if (ast::isa<ast::OptionalType>(e)) {
    words.push_back(ast::isValueOptional(e)
                        ? int64_t{nativeTypeKind(ast::stripOptional(e))}
                        : int64_t{names::kNativeKindObject});
  }
}

void ModuleLowering::appendEnumLayout(std::vector<int64_t> &words,
                                      ast::EnumType *et,
                                      std::vector<ast::Type *> &customs) {
  const auto &variants = et->getVariants();
  words.push_back(static_cast<int64_t>(variants.size()));
  for (size_t i = 0; i < variants.size(); ++i) {
    appendName(words, *variants[i]);
    ast::StructType *payload = et->getPayload(i);
    words.push_back(payload ? 1 : 0);
    if (!payload)
      continue;
    words.push_back(variantPayloadOffset(et, i));
    appendTupleLayout(words, payload, customs);
  }
}

Val ModuleLowering::internLayout(
    std::unordered_map<std::string, std::string> &interned, const char *prefix,
    std::vector<int64_t> words) {
  std::string key;
  for (int64_t w : words) {
    key += std::to_string(w);
    key += '|';
  }
  auto [it, added] = interned.try_emplace(key);
  if (added) {
    it->second = prefix + std::to_string(interned.size() - 1);
    Mod.Datas.push_back({it->second, std::move(words)});
  }
  return Val::symbol(it->second, Type::Ptr);
}

Val ModuleLowering::emitTupleLayout(ast::TupleType *tt,
                                    std::vector<ast::Type *> &customs) {
  std::vector<int64_t> words;
  appendTupleLayout(words, tt, customs);
  // A struct's and a tuple's are named apart, as they were.
  return internLayout(InternedTupleLayouts,
                      ast::isa<ast::StructType>(tt)
                          ? names::kStructLayoutGlobalName
                          : names::kTupleLayoutGlobalName,
                      std::move(words));
}

Val ModuleLowering::emitTupleToString(ast::Expr *e) {
  size_t mark = MemTemps.size();
  Val addr = emitMemAddress(e);
  if (!addr)
    return Val();
  auto *tt = ast::cast<ast::TupleType>(e->getResolvedType());
  std::vector<ast::Type *> customs;
  Val layout = emitTupleLayout(tt, customs);
  Val str = callRuntime(
      ast::isa<ast::StructType>(tt) ? names::kPaykanStructToString
                                    : names::kPaykanTupleToString,
      {addr, layout, emitSlotTable(customs, /*text=*/true)}, "tup.str");
  releaseMemTemps(mark);
  trackStringTemp(str);
  return str;
}

Val ModuleLowering::emitTupleEquals(ast::Expr *a, ast::Expr *b) {
  size_t mark = MemTemps.size();
  Val pa = emitMemAddress(a);
  Val pb = pa ? emitMemAddress(b) : Val();
  if (!pb)
    return Val();
  // A function value compares as its shape: the same code and closure.
  auto *tt = ast::cast<ast::TupleType>(memShapeOf(a->getResolvedType()));
  // A struct's own `equals` (Equatable).
  if (ownSlotMethod(tt, names::kMethodEquals)) {
    Val eq = emitOwnEquals(tt, pa, pb);
    releaseMemTemps(mark);
    return eq;
  }
  std::vector<ast::Type *> customs;
  Val layout = emitTupleLayout(tt, customs);
  Val eq = callRuntime(
      ast::isa<ast::StructType>(tt) ? names::kPaykanStructEquals
                                    : names::kPaykanTupleEquals,
      {pa, pb, layout, emitSlotTable(customs, /*text=*/false)}, "tup.eq");
  releaseMemTemps(mark);
  return B.cmp(CmpPred::Ne, eq, Val::i64(0), "eq");
}

Val ModuleLowering::emitFixedArrayEquals(ast::Expr *a, ast::Expr *b) {
  size_t mark = MemTemps.size();
  Val pa = emitMemAddress(a);
  Val pb = pa ? emitMemAddress(b) : Val();
  if (!pb)
    return Val();
  // The layout of a tuple of the one array, at its start.
  std::vector<ast::Type *> customs;
  std::vector<int64_t> words{1};
  appendLayoutEntry(words, a->getResolvedType(), 0, customs);
  Val layout = internLayout(InternedTupleLayouts, names::kTupleLayoutGlobalName,
                            std::move(words));
  Val eq =
      callRuntime(names::kPaykanTupleEquals,
                  {pa, pb, layout, emitSlotTable(customs, false)}, "array.eq");
  releaseMemTemps(mark);
  return B.cmp(CmpPred::Ne, eq, Val::i64(0), "eq");
}

// -- A struct's or an enum's own `equals` and `toString`

ast::MethodDecl *ModuleLowering::ownSlotMethod(ast::Type *ty,
                                               const std::string &name) {
  // Sema lets a struct or an enum write the two only as Equatable's and
  // Showable's (Sema::checkValueSlotMethod).
  if (!ast::isa<ast::StructType>(ty) && !ast::isa<ast::EnumType>(ty))
    return nullptr;
  ast::MethodTable *table = ty->methods();
  return table ? table->find(name) : nullptr;
}

pir::Function *ModuleLowering::ownSlotFunction(ast::Type *ty,
                                               const std::string &name) {
  const std::string &owner = valueTypeName(ty);
  pir::Function *fn = lookupTypeFunction(owner, owner + names::kNameSep + name);
  if (!fn)
    reportInternalError("no function for the '" + name + "' of '" + owner +
                        "'");
  return fn;
}

Val ModuleLowering::emitOwnEquals(ast::Type *ty, const Val &a, const Val &b) {
  pir::Function *fn = ownSlotFunction(ty, names::kMethodEquals);
  if (!fn)
    return Val();
  // `other: view Self` is the value's address, or an enum without fields
  // itself.
  Val other = fn->Sig.Params[1] == Type::Ptr
                  ? b
                  : B.ptrLoad(b, fn->Sig.Params[1], "other");
  return B.call(fn->Name, fn->Sig, {a, other}, "own.eq");
}

Val ModuleLowering::emitOwnToString(ast::Type *ty, const Val &addr) {
  pir::Function *fn = ownSlotFunction(ty, names::kMethodToString);
  if (!fn)
    return Val();
  return B.call(fn->Name, fn->Sig, {addr}, "own.str");
}

const std::string &ModuleLowering::slotFunction(ast::Type *ty, bool text) {
  auto [it, added] = SlotFunctions.try_emplace({ty, text});
  if (!added)
    return it->second;
  // Function names are global across the program's modules: the module's
  // name is part of them.
  it->second = std::string(names::kSlotFnPrefix) + Mod.Name + names::kNameSep +
               std::to_string(SlotFunctions.size() - 1) + names::kNameSep +
               (text ? names::kSlotFnText : names::kSlotFnEquals);
  pir::Signature sig;
  sig.Params = text ? std::vector<Type>{Type::Ptr}
                    : std::vector<Type>{Type::Ptr, Type::Ptr};
  sig.Ret = text ? Type::Box : Type::I64;
  pir::Function *fn = getOrCreateFunction(it->second, sig);
  FunctionStateGuard state(*this, fn, nullptr, /*methodClassTy=*/nullptr);
  Val a(pir::Operand::value(fn->Params[0]), Type::Ptr);
  if (text) {
    B.emitRet(emitOwnToString(ty, a));
  } else {
    Val b(pir::Operand::value(fn->Params[1]), Type::Ptr);
    B.emitRet(
        B.select(emitOwnEquals(ty, a, b), Val::i64(1), Val::i64(0), "eq.word"));
  }
  return it->second;
}

Val ModuleLowering::emitSlotTable(const std::vector<ast::Type *> &customs,
                                  bool text) {
  if (customs.empty())
    return B.cast(Val::i64(0), Type::Ptr, "no.fns");
  // Two words a type, its `equals` then its `toString`: the one this use
  // calls, the other NULL.
  pir::LocalId table =
      B.addMemLocal("slot.fns", 16 * static_cast<int64_t>(customs.size()), 8);
  Val base = B.localAddr(table, "slot.fns.addr");
  for (size_t k = 0; k < customs.size(); ++k) {
    const bool writes = ownSlotMethod(customs[k], text ? names::kMethodToString
                                                       : names::kMethodEquals);
    Val fn = writes
                 ? B.cast(B.fnAddr(slotFunction(customs[k], text), "slot.fn"),
                          Type::I64, "slot.fn.word")
                 : Val::i64(0);
    B.ptrStore(k == 0 ? base
                      : B.ptrAdd(base, Val::i64(16 * static_cast<int64_t>(k)),
                                 "slot.eq.addr"),
               text ? Val::i64(0) : fn);
    B.ptrStore(B.ptrAdd(base, Val::i64(16 * static_cast<int64_t>(k) + 8),
                        "slot.str.addr"),
               text ? fn : Val::i64(0));
  }
  return base;
}

} // namespace paykan::lowering
