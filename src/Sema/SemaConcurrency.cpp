// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The concurrency prototype's checks (docs/design/concurrency.md): what a
// `parallel for` body may read and write, what an async call takes across
// to its task (the send check), and assignments to `atomic` variables.

#include "ModuleName.h"
#include "Names.h"
#include "NativeABI.h"
#include "Sema.h"
#include "SemaInternal.h"

#include <algorithm>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace paykan::sema {

namespace {

std::string at(ast::SourceLocation loc) {
  return std::to_string(loc.getLineStart()) + ":" +
         std::to_string(loc.getColumnStart());
}

/// A value of plain parts: a number, bool, char, a result or an enum whose
/// variants' fields are plain (a payload's reference would be counted from
/// every iteration's thread, `E<shared Node>`).  With @p cells, a
/// part may be a cell too (`[Counter; 4]` with a `hits: atomic int` field):
/// the iterations reach it where it stands, by its atomic operations, as
/// they do an `atomic` variable; one an iteration would copy is no part of
/// it.
bool isPlainValue(ast::Type *ty, bool cells = false) {
  if (auto *bt = ast::dyn_cast<ast::BuiltinType>(ty))
    return bt->getTypeKind() != ast::BuiltinType::Void;
  if (cells && ast::isa<ast::AtomicType>(ty))
    return true;
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return isPlainValue(ot->getInnerType(), cells);
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty))
    return isPlainValue(ft->getElementType(), cells);
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) { // a struct too
    for (ast::Type *e : tt->getElementTypes())
      if (!isPlainValue(e, cells))
        return false;
    return true;
  }
  // A result or a set value, as a tagged union: its success (none for
  // `! E`) and every member (docs/language/20-errors.md).
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty)) {
    ast::Type *success = ft->getSuccessType();
    auto *bt = ast::dyn_cast<ast::BuiltinType>(success);
    if (!(bt && bt->getTypeKind() == ast::BuiltinType::Void) &&
        !isPlainValue(success, cells))
      return false;
    for (ast::Type *m : ft->getErrorTypes())
      if (!isPlainValue(m, cells))
        return false;
    return true;
  }
  if (auto *st = ast::dyn_cast<ast::ErrorSetType>(ty)) {
    for (ast::Type *m : st->getMembers())
      if (!isPlainValue(m, cells))
        return false;
    return true;
  }
  auto *et = ast::dyn_cast<ast::EnumType>(ty);
  if (!et)
    return false;
  for (size_t i = 0; i < et->getNumVariants(); ++i)
    if (ast::StructType *p = et->getPayload(i))
      if (!isPlainValue(p, cells))
        return false;
  return true;
}

/// The classes, structs, enums and set values Sema::uncrossable has found
/// crossable while one question is asked of it from outside the walk, each
/// walked once (#431): a chain of subclasses, or a struct with two fields
/// of one type, would otherwise be walked once for every path to each of
/// its types.  What is on the way is assumed crossable, and a failure ends
/// the whole walk, so an answer found holds until the question ends, when
/// it is dropped; a run of questions (CrossableQuestion) keeps the answers
/// of each that finds nothing.
struct CrossableMemo {
  std::unordered_set<const ast::Type *> Types;
  /// Types, in the order they were found.
  std::vector<const ast::Type *> Found;
  /// The questions, and runs of them, being asked.
  unsigned Asking = 0;

  void add(const ast::Type *t) {
    if (Types.insert(t).second)
      Found.push_back(t);
  }
  /// Drop what was found after the first @p kept.
  void dropAfter(size_t kept) {
    while (Found.size() > kept) {
      Types.erase(Found.back());
      Found.pop_back();
    }
  }
};
thread_local CrossableMemo Crossable;

/// One question asked of Sema::uncrossable, or a run of them: what is
/// found crossable is dropped when the outermost ends.
class CrossableQuestion {
public:
  CrossableQuestion() { ++Crossable.Asking; }
  ~CrossableQuestion() {
    if (--Crossable.Asking == 0)
      Crossable.dropAfter(0);
  }
  CrossableQuestion(const CrossableQuestion &) = delete;
  CrossableQuestion &operator=(const CrossableQuestion &) = delete;
};

} // namespace

bool Sema::isOuterScope(Scope *owner) const {
  if (ParallelStack.empty() || !owner)
    return false;
  for (Scope *s = owner; s; s = s->Parent)
    if (s == ParallelStack.back().Boundary)
      return false; // bound by the loop, or inside its body
  return true;
}

void Sema::forEachParallelOutside(
    Scope *owner, const std::function<void(ParallelContext &)> &f) {
  for (size_t i = ParallelStack.size(); i-- > ReturnParallelBase;) {
    for (Scope *s = owner; s; s = s->Parent)
      if (s == ParallelStack[i].Boundary)
        return; // bound by this loop, or inside its body
    f(ParallelStack[i]);
  }
}

bool Sema::checkParallelRead(const ast::Expr *node, const std::string &name,
                             ast::Type *ty, ast::SourceLocation loc) {
  Scope *owner = CurrentScope->findOwner(name);
  if (!isOuterScope(owner))
    return true;
  forEachParallelOutside(owner, [&](ParallelContext &loop) {
    loop.Reads.push_back({node, name});
  });
  // A plain value its module keeps on the thread that made it (`impl
  // !Sendable`) is not the pool's threads' to read.
  ast::Type *pinned = nullptr;
  // What the iterations reach where it stands may hold cells; an error each
  // copies may not.
  auto value = [&](ast::Type *t, bool cells = true) {
    if (!isPlainValue(t, cells))
      return false;
    if (isSendable(t))
      return true;
    pinned = t;
    return false;
  };
  if (ast::isa<ast::AtomicType>(ty) || value(ty))
    return true;
  auto refuse = [&](const std::string &shown, const std::string &why) {
    error(loc, "'" + name + "' (a '" + shown +
                   "') cannot be used in a 'parallel for' body: " + why);
    return false;
  };
  // A `mem::Buffer<T>` of plain values: read at any index, written at the
  // loop's variable only (checkParallelBufferCall), its object never
  // counted by the body.
  if (ast::Type *elem = bufferElementType(ty); elem && value(elem))
    return true;
  // A handle: a `mutex` cell or an `atomic` object.  A result's form is
  // its value's (#554): its errors are values each iteration copies, and
  // must be plain ones, as they must be held anywhere else.
  if (const ast::Qualifier q = qualifierOfVar(name);
      q.Form == ast::QualForm::Mutex || q.Form == ast::QualForm::Atomic) {
    const auto *ft = ast::dyn_cast<ast::FallibleType>(ty);
    for (ast::Type *e : ft ? ft->getErrorTypes() : std::vector<ast::Type *>{}) {
      pinned = nullptr;
      if (value(e, /*cells=*/false))
        continue;
      std::string why = "its error '" + typeName(e) + "' ";
      why += "is no value of plain parts";
      const auto *st = ast::dyn_cast<ast::StructType>(e);
      for (size_t i = 0; st && i < st->getNumFields(); ++i)
        if (!isPlainValue(st->getElementType(i))) {
          why += ": its field '" + st->getFieldName(i) + "' is a '";
          why += qualifiedName(st->findFieldQualifier(st->getFieldName(i)),
                               st->getElementType(i));
          why += "'";
          break;
        }
      return refuse(qualifiedName(q.form(), ty),
                    pinned ? notSendableReason(pinned) : why);
    }
    return true;
  }
  // An array of handles (`[mutex Node; 4]`, `[atomic Node; 4]`, nested or
  // lent as a slice): each element is reached where it stands, as a handle
  // variable is.
  for (ast::Type *t = ty;;) {
    ast::Qualifier eq;
    if (auto *f = ast::dyn_cast<ast::FixedArrayType>(t)) {
      eq = f->getElemQual();
      t = f->getElementType();
    } else if (auto *s = ast::dyn_cast<ast::SliceType>(t)) {
      eq = s->getElemQual();
      t = s->getElementType();
    } else {
      break;
    }
    if (eq.Form == ast::QualForm::Mutex || eq.Form == ast::QualForm::Atomic)
      return true;
  }
  ast::Type *elem = nullptr;
  if (auto *a = ast::dyn_cast<ast::ArrayType>(ty))
    elem = a->getElementType();
  else if (auto *f = ast::dyn_cast<ast::FixedArrayType>(ty))
    elem = f->getElementType();
  else if (auto *s = ast::dyn_cast<ast::SliceType>(ty))
    elem = s->getElementType();
  if (elem && value(elem))
    return true;
  if (pinned)
    return refuse(typeName(ty), notSendableReason(pinned));
  return refuse(typeName(ty), "an iteration uses only values, arrays of values "
                              "and 'atomic' variables of the enclosing "
                              "function");
}

bool Sema::checkParallelAssign(ast::AssignStmt *node, ast::Type *varTy) {
  const std::string &name = node->getVarName();
  ast::Expr *value = node->getValue();
  ast::Type *valTy = resolveExprType(value, varTy);
  if (!valTy)
    return false;
  // `s += e`, `s -= e` or `s *= e` on a number: a reduction.
  auto *bt = ast::dyn_cast<ast::BuiltinType>(varTy);
  auto *be = ast::dyn_cast<ast::BinaryExpr>(value);
  auto *lhs = be ? ast::dyn_cast<ast::Identifier>(be->getLHS()) : nullptr;
  const bool reduction = bt && bt->isNumeric() && lhs &&
                         lhs->getName() == name &&
                         (be->getOpcode() == ast::BinaryOpcode::Add ||
                          be->getOpcode() == ast::BinaryOpcode::Sub ||
                          be->getOpcode() == ast::BinaryOpcode::Mul);
  // `s op= e` reads `s` only as this statement, right or wrong.
  if (lhs && lhs->getName() == name)
    ReductionOperands.insert(lhs);
  if (!reduction) {
    // The reduction is a number's.
    error(node->getLocation(),
          "cannot assign to '" + name +
              "' in a 'parallel for' body: a variable of the enclosing "
              "function " +
              (bt && bt->isNumeric()
                   ? "changes only by a reduction ('" + name + " += e', '" +
                         name + " -= e', '" + name +
                         " *= e') or, if 'atomic', by its operations"
                   : "is not changed by an iteration (a number changes by a "
                     "reduction, an 'atomic' variable by its operations)"));
    return false;
  }
  if (!checkAssignable(varTy, valTy, value)) {
    error(node->getLocation(), "cannot assign value of type '" +
                                   typeName(valTy) + "' to variable '" + name +
                                   "' of type '" + typeName(varTy) + "'");
    return false;
  }
  // The variable is a reduction of every enclosing loop it is outside of, or
  // the fold of an inner one would be a write to it from several threads.
  const auto isMul = [](ast::BinaryOpcode op) {
    return op == ast::BinaryOpcode::Mul;
  };
  bool ok = true;
  const std::string &interned = Ctx.intern(name);
  forEachParallelOutside(
      CurrentScope->findOwner(name), [&](ParallelContext &loop) {
        for (const ast::ForStmt::Reduction &r : loop.Loop->getReductions())
          if (r.Name == &interned && isMul(r.Op) != isMul(be->getOpcode()))
            ok = false;
        loop.Loop->addReduction(interned, be->getOpcode());
      });
  if (!ok)
    error(node->getLocation(),
          "'" + name +
              "' is a reduction of this 'parallel for' by another operation: "
              "'+=' and '-=' combine with each other, '*=' with itself");
  return ok;
}

Sema::ParallelContext::ElementPath Sema::elementPath(const ast::Expr *place,
                                                     const ast::Expr *last) {
  ParallelContext::ElementPath path;
  const auto addIndex = [&](const ast::Expr *index) {
    path.Indices.push_back(index);
    const auto *id = ast::dyn_cast<ast::Identifier>(index);
    path.Owners.push_back(id ? CurrentScope->findOwner(id->getName())
                             : nullptr);
  };
  if (last)
    addIndex(last);
  for (const ast::Expr *e = place;;) {
    if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
      addIndex(se->getIndex());
      e = se->getArray();
    } else if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
      e = ma->getReceiver();
    } else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
      e = ti->getTuple();
    } else {
      return path;
    }
  }
}

bool Sema::checkParallelWrite(const ast::Expr *place, const ast::Expr *last,
                              const std::string &how, ast::SourceLocation loc,
                              const std::string *field, ast::Type *fieldTy) {
  // (A move says so itself: checkNotReadByArm.)
  if (how != "moved" && !checkNotLookedAt(place, how, loc, field))
    return false;
  if (ParallelStack.empty())
    return true;
  const ast::Identifier *root = placeRoot(place);
  if (!root)
    return true; // what a call returned, or a temporary
  const ParallelContext::ElementPath path = elementPath(place, last);
  bool ok = true;
  forEachParallelOutside(
      CurrentScope->findOwner(root->getName()), [&](ParallelContext &loop) {
        if (!ok)
          return;
        const std::string &var = loop.Loop->getVar()->getName();
        for (size_t i = 0; i < path.Indices.size(); ++i) {
          const auto *id = ast::dyn_cast<ast::Identifier>(path.Indices[i]);
          if (id && id->getName() == var && path.Owners[i] == loop.Boundary) {
            loop.Writes.push_back({root->getName(), place, path});
            ParallelOuterWrites[loop.Loop].push_back({place, fieldTy});
            return;
          }
        }
        ok = false;
        if (path.Indices.empty()) {
          error(loc, "'" + placeText(place) + "' is " + how +
                         " in a 'parallel for' body: what the enclosing "
                         "function holds changes only by a reduction of a "
                         "variable, or at the loop's variable in an array");
          return;
        }
        error(path.Indices.back()->getLocation(),
              "'" + root->getName() + "' is " + how +
                  " in a 'parallel for' body at an index other than the "
                  "loop's variable '" +
                  var + "': two iterations could write one element");
      });
  return ok;
}

void Sema::noteParallelElementRead(const ast::Expr *e) {
  const ast::Identifier *root = placeRoot(e);
  if (!root)
    return;
  for (ParallelContext &loop : ParallelStack)
    for (auto r = loop.Reads.rbegin(); r != loop.Reads.rend(); ++r)
      if (r->Node == root) {
        r->Element = e;
        r->Path = elementPath(e);
        break;
      }
}

void Sema::noteParallelNoElementRead(const ast::Expr *root) {
  for (ParallelContext &loop : ParallelStack)
    for (auto r = loop.Reads.rbegin(); r != loop.Reads.rend(); ++r)
      if (r->Node == root) {
        r->ReadsNoElement = true;
        break;
      }
}

bool Sema::checkWrittenArraysNotRead(const ParallelContext &loop) {
  bool ok = true;
  for (const ParallelContext::Read &read : loop.Reads) {
    if (read.ReadsNoElement)
      continue;
    for (const ParallelContext::Write &write : loop.Writes) {
      if (write.Name != read.Name)
        continue;
      bool same = read.Element && read.Path.Indices == write.Path.Indices;
      if (read.Element && !same &&
          read.Path.Indices.size() == write.Path.Indices.size()) {
        same = true;
        for (size_t i = 0; same && i < read.Path.Indices.size(); ++i)
          same = read.Path.Owners[i] == write.Path.Owners[i] &&
                 sameIndex(read.Path.Indices[i], write.Path.Indices[i]);
      }
      if (same)
        continue;
      if (ReportedReductionReads.insert(read.Node).second)
        error(read.Node->getLocation(),
              "'" + read.Name +
                  "' is written in a 'parallel for' body and "
                  "cannot be read there except at the place "
                  "written: another iteration could be "
                  "writing what it reads");
      ok = false;
      break;
    }
  }
  return ok;
}

bool Sema::checkReductionsNotRead(const ParallelContext &loop) {
  bool ok = true;
  for (const ParallelContext::Read &read : loop.Reads) {
    if (ReductionOperands.count(read.Node))
      continue;
    for (const ast::ForStmt::Reduction &r : loop.Loop->getReductions())
      if (*r.Name == read.Name) {
        if (ReportedReductionReads.insert(read.Node).second)
          error(read.Node->getLocation(),
                "'" + read.Name +
                    "' is a reduction of this 'parallel for' and cannot be "
                    "read in its body: an iteration sees only part of it");
        ok = false;
      }
  }
  return ok;
}

// -- Atomic places (the prototype): a variable or a class field of an
// `atomic` type is a cell, and an assignment to it one atomic operation.

ast::AtomicType *Sema::cellSlot(ast::Type *want) {
  if (!want)
    return nullptr;
  if (auto *at = ast::dyn_cast<ast::AtomicType>(want))
    return at;
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(want))
    return ast::dyn_cast<ast::AtomicType>(ot->getInnerType());
  return nullptr;
}

ast::Type *Sema::cellContents(ast::Type *want) {
  ast::AtomicType *cell = cellSlot(want);
  return cell ? cell->getInnerType() : want;
}

bool Sema::isPlaceChain(const ast::Expr *e) {
  if (ast::isa<ast::Identifier>(e))
    return true;
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
      u && u->getOpcode() == ast::UnaryOpcode::Move)
    return ast::isa<ast::Identifier>(u->getOperand());
  // A field, of a place or of an element of one (`gs[1].n`, #434): a cell
  // held there is reached where it stands.
  if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e))
    return isPlaceChain(ma->getReceiver());
  // A tuple's element, and an array's, are places of its storage, as a
  // field is (`a[1]` of an `[atomic int; 4]` is a cell).
  if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e))
    return isPlaceChain(ti->getTuple());
  if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e))
    return isPlaceChain(se->getArray());
  return false;
}

bool Sema::givesCell(ast::Type *slot, const ast::Expr *e) {
  return (!slot || cellSlot(slot)) && isPlaceChain(e);
}

bool Sema::receiverTakesCell(const ast::Expr *e) {
  // A place, an element of one, or a field or element of any value: the
  // cell where it stands, a temporary's included (`mk().state.num()`).
  return isPlaceChain(e) || isElementOfPlace(e) ||
         ast::isa<ast::MemberAccessExpr>(e) || ast::isa<ast::TupleIndexExpr>(e);
}

bool Sema::movesPlace(const ast::Expr *e) {
  while (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e))
    e = ma->getReceiver();
  const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
  return u && u->getOpcode() == ast::UnaryOpcode::Move;
}

bool Sema::isElementOfPlace(const ast::Expr *e) {
  const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e);
  return se && isPlaceChain(se->getArray());
}

ast::Type *Sema::readCellArg(ast::Expr *arg, ast::AtomicType *at) {
  // The place, as its read names it (`c` of `move c`).
  ast::Expr *place = arg;
  if (auto *u = ast::dyn_cast<ast::UnaryExpr>(place);
      u && u->getOpcode() == ast::UnaryOpcode::Move)
    place = u->getOperand();
  // What a place typed without the handle is: the number, and no handle of
  // the cell to let go of (visitIdentifier).
  if (auto *id = ast::dyn_cast<ast::Identifier>(place))
    id->setAtomicHandle(false);
  else if (auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(place))
    ma->setAtomicHandle(false);
  else if (auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(place))
    ti->setAtomicHandle(false);
  else if (auto *se = ast::dyn_cast<ast::SubscriptExpr>(place))
    se->setAtomicHandle(false);
  ast::Type *inner = at->getInnerType();
  place->setResolvedType(inner);
  arg->setResolvedType(inner);
  return inner;
}

bool Sema::checkAtomicElementAssign(ast::SubscriptAssignStmt *node,
                                    ast::AtomicType *at) {
  // (`let` stops at the cell: it fixes which cell the element holds, which
  // no operation changes, as at a cell field.)
  ast::SubscriptExpr place(node->getLocation(), node->getArray(),
                           node->getIndex());
  if (!checkCellWritable(node->getArray(), &place, node->getLocation()))
    return false;
  auto kind =
      checkAtomicValue(&place, node->getValue(), at, node->getLocation());
  if (!kind)
    return false;
  // The copy of the target `+=` reads is never evaluated, but every pass
  // walks it.
  if (*kind != ast::AssignStmt::AtomicKind::Store &&
      !resolveExprType(ast::cast<ast::BinaryExpr>(node->getValue())->getLHS()))
    return false;
  if (const ast::Identifier *root = placeRoot(node->getArray());
      root && !checkNotMoved(root->getName(), node->getLocation(), root))
    return false;
  node->setAtomicKind(*kind);
  warnAtomicEveryIteration(&place, node->getLocation(),
                           *kind != ast::AssignStmt::AtomicKind::Store);
  return true;
}

bool Sema::sameIndex(const ast::Expr *a, const ast::Expr *b) {
  if (a->getKind() != b->getKind())
    return false;
  if (const auto *x = ast::dyn_cast<ast::IntegerLiteral>(a))
    return x->getValue() == ast::cast<ast::IntegerLiteral>(b)->getValue();
  if (const auto *x = ast::dyn_cast<ast::UnaryExpr>(a)) {
    const auto *y = ast::cast<ast::UnaryExpr>(b);
    return x->getOpcode() == y->getOpcode() &&
           sameIndex(x->getOperand(), y->getOperand());
  }
  if (const auto *x = ast::dyn_cast<ast::BinaryExpr>(a)) {
    const auto *y = ast::cast<ast::BinaryExpr>(b);
    return x->getOpcode() == y->getOpcode() &&
           sameIndex(x->getLHS(), y->getLHS()) &&
           sameIndex(x->getRHS(), y->getRHS());
  }
  auto sameArgs = [](const std::vector<ast::Expr *> &p,
                     const std::vector<ast::Expr *> &q) {
    if (p.size() != q.size())
      return false;
    for (size_t i = 0; i < p.size(); ++i)
      if (!sameIndex(p[i], q[i]))
        return false;
    return true;
  };
  if (const auto *x = ast::dyn_cast<ast::CallExpr>(a)) {
    const auto *y = ast::cast<ast::CallExpr>(b);
    return x->getCalleeName() == y->getCalleeName() &&
           sameArgs(x->getArguments(), y->getArguments());
  }
  if (const auto *x = ast::dyn_cast<ast::MethodCallExpr>(a)) {
    const auto *y = ast::cast<ast::MethodCallExpr>(b);
    return x->getMethodName() == y->getMethodName() &&
           sameIndex(x->getReceiver(), y->getReceiver()) &&
           sameArgs(x->getArguments(), y->getArguments());
  }
  return samePlace(a, b);
}

bool Sema::checkCrossedClasses(const ast::TranslationUnit *tu) {
  // Where each of the module's classes is declared.
  std::unordered_map<std::string, ast::SourceLocation> declared;
  for (const ast::ClassDecl *cd : tu->getClassDecls())
    declared.emplace(cd->getName(), cd->getLocation());
  // A class derived from one that is sent is sent as it, and is reported of
  // the nearest such ancestor (the classes uncrossable records on its walk
  // are not this check's).  The errors go in source order, by file, line
  // and column, then by name: CrossedClasses is a set of pointers, whose
  // order changes from run to run.
  const std::unordered_set<const ast::ClassType *> crossed = CrossedClasses;
  struct Report {
    std::string File;
    ast::SourceLocation Where;
    std::string Name;
    std::string Message;
    const ModuleTemplates *Origin = nullptr;
    std::vector<InstantiationFrame> Frames;
  };
  std::vector<Report> reports;
  // One run of questions: a class found crossable for one class is not
  // walked again for the next (#431).  The answers of a question that
  // finds a class that cannot cross are dropped, since they may rest on
  // it.
  const CrossableQuestion run;
  for (ast::ClassType *other : Ctx.getClassesInOrder()) {
    const ast::ClassType *ct = other->getSuperClass();
    while (ct && !crossed.count(ct))
      ct = ct->getSuperClass();
    if (!ct)
      continue;
    std::string why;
    {
      // A subclass of what is sent is sent as it.
      const bool saved = std::exchange(RecordCrossings, true);
      const size_t kept = Crossable.Found.size();
      why = uncrossable(other, {}, "");
      if (!why.empty())
        Crossable.dropAfter(kept);
      RecordCrossings = saved;
    }
    if (why.empty())
      continue;
    // Where the class is declared: an instance's is its template's, and
    // the notes say where the instance was asked for.
    Report r;
    r.Where = other->getLocation();
    if (auto at = declared.find(other->getName()); at != declared.end()) {
      r.Where = at->second;
    } else if (auto site = InstantiationSites.find(other->getName());
               site != InstantiationSites.end() && site->second.Template) {
      r.Where = site->second.Template->getLocation();
      r.Origin = foreignOrigin(site->second.Template);
      r.Frames = site->second.Frames;
      r.Frames.push_back(site->second.Request);
    }
    r.File = r.Origin ? r.Origin->File : Diags.getSourceName();
    r.Name = other->getName();
    r.Message = "class '" + other->getName() + "' extends '" + ct->getName() +
                "', which is sent to another thread: " + why;
    reports.push_back(std::move(r));
  }
  std::sort(reports.begin(), reports.end(),
            [](const Report &a, const Report &b) {
              if (a.File != b.File)
                return a.File < b.File;
              if (a.Where.getLineStart() != b.Where.getLineStart())
                return a.Where.getLineStart() < b.Where.getLineStart();
              if (a.Where.getColumnStart() != b.Where.getColumnStart())
                return a.Where.getColumnStart() < b.Where.getColumnStart();
              return a.Name < b.Name;
            });
  for (Report &r : reports) {
    OriginSource inOrigin(*this, r.Origin);
    const std::vector<InstantiationFrame> saved =
        std::exchange(InstantiationStack, std::move(r.Frames));
    error(r.Where, r.Message);
    InstantiationStack = saved;
  }
  return reports.empty();
}

bool Sema::isAtomicPlace(const ast::Expr *e) {
  ast::Type *ty = nullptr;
  if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    // An array's element, which is a cell where it holds cells.
    ast::Type *at = const_cast<ast::Expr *>(se->getArray())->getResolvedType();
    if (const auto *f = at ? ast::dyn_cast<ast::FixedArrayType>(at) : nullptr)
      ty = f->getElementType();
    else if (const auto *sl = at ? ast::dyn_cast<ast::SliceType>(at) : nullptr)
      ty = sl->getElementType();
  } else if (const auto *id = ast::dyn_cast<ast::Identifier>(e)) {
    ty = CurrentScope ? CurrentScope->lookup(id->getName()) : nullptr;
  } else if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    // A class's field, or a struct's, whose slot holds the cell.
    ast::Type *rt = ast::stripOptional(
        const_cast<ast::Expr *>(ma->getReceiver())->getResolvedType());
    if (const auto *ct = rt ? ast::dyn_cast<ast::ClassType>(rt) : nullptr)
      ty = ct->findField(ma->getFieldName());
    else if (const auto *st = rt ? ast::dyn_cast<ast::StructType>(rt) : nullptr)
      ty = st->findField(ma->getFieldName());
  } else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
    ast::Type *rt = const_cast<ast::Expr *>(ti->getTuple())->getResolvedType();
    if (const auto *tt = rt ? ast::dyn_cast<ast::TupleType>(rt) : nullptr;
        tt && ti->getIndex() < tt->getArity())
      ty = tt->getElementType(ti->getIndex());
  }
  return ty && ast::isa<ast::AtomicType>(ty);
}

bool Sema::samePlace(const ast::Expr *a, const ast::Expr *b) {
  if (const auto *sa = ast::dyn_cast<ast::SubscriptExpr>(a)) {
    const auto *sb = ast::dyn_cast<ast::SubscriptExpr>(b);
    if (!sb || !samePlace(sa->getArray(), sb->getArray()))
      return false;
    return sameIndex(sa->getIndex(), sb->getIndex());
  }
  const auto *ia = ast::dyn_cast<ast::Identifier>(a);
  const auto *ib = ast::dyn_cast<ast::Identifier>(b);
  if (ia || ib)
    return ia && ib && ia->getName() == ib->getName();
  // A tuple's element (`t.0`, `ts[i].0`), a place of the tuple's storage.
  const auto *ta = ast::dyn_cast<ast::TupleIndexExpr>(a);
  const auto *tb = ast::dyn_cast<ast::TupleIndexExpr>(b);
  if (ta || tb)
    return ta && tb && ta->getIndex() == tb->getIndex() &&
           samePlace(ta->getTuple(), tb->getTuple());
  const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(a);
  const auto *mb = ast::dyn_cast<ast::MemberAccessExpr>(b);
  return ma && mb && ma->getFieldName() == mb->getFieldName() &&
         samePlace(ma->getReceiver(), mb->getReceiver());
}

/// Whether @p e reads @p place: a walk of the operators, accesses and calls
/// of an expression (any read of an atomic place on the right of an `=` to
/// it would read and write the cell separately).
bool Sema::readsPlace(const ast::Expr *e, const ast::Expr *place) {
  if (!e)
    return false;
  if (samePlace(e, place))
    return true;
  if (const auto *be = ast::dyn_cast<ast::BinaryExpr>(e))
    return readsPlace(be->getLHS(), place) || readsPlace(be->getRHS(), place);
  if (const auto *ue = ast::dyn_cast<ast::UnaryExpr>(e))
    return readsPlace(ue->getOperand(), place);
  if (const auto *te = ast::dyn_cast<ast::TryExpr>(e))
    return readsPlace(te->getOperand(), place);
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(e))
    return readsPlace(te->getCondition(), place) ||
           readsPlace(te->getTrueExpr(), place) ||
           readsPlace(te->getFalseExpr(), place);
  if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e))
    return readsPlace(ma->getReceiver(), place);
  if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e))
    return readsPlace(ti->getTuple(), place);
  if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e))
    return readsPlace(se->getArray(), place) ||
           readsPlace(se->getIndex(), place);
  if (const auto *ce = ast::dyn_cast<ast::CallExpr>(e)) {
    for (const ast::Expr *arg : ce->getArguments())
      if (readsPlace(arg, place))
        return true;
    return false;
  }
  if (const auto *mc = ast::dyn_cast<ast::MethodCallExpr>(e)) {
    if (readsPlace(mc->getReceiver(), place))
      return true;
    for (const ast::Expr *arg : mc->getArguments())
      if (readsPlace(arg, place))
        return true;
  }
  return false;
}

std::optional<ast::AssignStmt::AtomicKind>
Sema::checkAtomicValue(const ast::Expr *place, ast::Expr *value,
                       ast::AtomicType *at, ast::SourceLocation loc,
                       ast::Type *valTy) {
  using K = ast::AssignStmt::AtomicKind;
  const std::string what = placeText(place);
  ast::Type *inner = at->getInnerType();
  // `+=` and `-=` add, so they are a number's: a `bool` or a `char` cell
  // has no arithmetic, as neither has outside a cell.
  const auto *innerBT = ast::dyn_cast<ast::BuiltinType>(inner);
  const bool arith = innerBT && innerBT->isNumeric();
  std::string ops = arith ? "'+=', '-=', " : "'=', ";
  ops += "'exchange' and 'compareExchange'";
  // `x += e` and `x -= e` (the parser's `x = x + e`): one atomic add.  The
  // other compound operators would read and write the cell separately.
  if (auto *be = ast::dyn_cast<ast::BinaryExpr>(value);
      be && samePlace(be->getLHS(), place)) {
    const bool add = be->getOpcode() == ast::BinaryOpcode::Add;
    const bool sub = be->getOpcode() == ast::BinaryOpcode::Sub;
    if (!add && !sub) {
      std::string msg = "'";
      msg += what;
      msg += "' is 'atomic': this operator reads and writes it separately; ";
      msg += "its atomic operations are ";
      msg += ops;
      error(loc, msg);
      return std::nullopt;
    }
    if (!arith) {
      std::string msg = "'";
      msg += what;
      msg += "' is an '";
      msg += typeName(at);
      msg += "': '";
      msg += typeName(inner);
      msg += "' has no arithmetic, so neither '+=' nor '-='; its atomic "
             "operations are ";
      msg += ops;
      error(loc, msg);
      return std::nullopt;
    }
    ast::Type *rhsTy = resolveExprType(be->getRHS(), inner);
    if (!rhsTy)
      return std::nullopt;
    if (!checkAssignable(inner, rhsTy, be->getRHS())) {
      error(loc, "cannot add a '" + typeName(rhsTy) + "' to '" + what +
                     "', an '" + typeName(at) + "'");
      return std::nullopt;
    }
    be->getLHS()->setResolvedType(inner); // the parser's copy: never read
    be->setResolvedType(inner);
    return add ? K::Add : K::Sub;
  }
  if (readsPlace(value, place)) {
    // (A cell with no arithmetic has no `+=` to offer.)
    error(loc, "'" + what + "' is 'atomic': '" + what +
                   " = ...' reads and writes it separately; " +
                   (arith ? "write '" + what + " += e', or use " : "use ") +
                   "'exchange' or 'compareExchange'");
    return std::nullopt;
  }
  if (!valTy)
    valTy = resolveExprType(value, inner);
  if (!valTy)
    return std::nullopt;
  if (!checkAssignable(inner, valTy, value)) {
    error(loc, "cannot store a '" + typeName(valTy) + "' in '" + what +
                   "', an '" + typeName(at) + "'");
    return std::nullopt;
  }
  return K::Store;
}

bool Sema::checkAtomicAssign(ast::AssignStmt *node, ast::AtomicType *at) {
  // `let` stops at the cell, as it stops at a class's reference: it fixes
  // which cell the name holds, and `=`, `+=` and `-=` write what the cell
  // holds, not which cell that is.  (Nothing rebinds a cell's name either
  // way -- a later `=` stores -- so a `let` one refuses nothing a plain one
  // allows, and a borrow that bumps it, `view atomic int`, takes a `let`
  // cell too.)
  auto kind = checkAtomicValue(node->getLHS(), node->getValue(), at,
                               node->getLocation());
  if (!kind)
    return false;
  if (!checkNotMoved(node->getVarName(), node->getLocation(), node))
    return false;
  node->setAtomicKind(*kind);
  warnAtomicEveryIteration(node->getLHS(), node->getLocation(),
                           *kind != ast::AssignStmt::AtomicKind::Store);
  return true;
}

void Sema::warnAtomicEveryIteration(const ast::Expr *place,
                                    ast::SourceLocation loc, bool counts) {
  // The body's own statements run every iteration, up to a `continue`; one
  // in an `if` or a `match` inside it is in a scope of its own below the
  // body's.
  if (ParallelStack.empty() ||
      CurrentScope->Parent != ParallelStack.back().Boundary ||
      ParallelStack.back().SawContinue)
    return;
  const ast::Identifier *root = placeRoot(place);
  if (!root || !isOuterScope(CurrentScope->findOwner(root->getName())))
    return;
  // A cell at the loop's variable (`cs[i].hits += 1`, `xs[i] += 1`) is each
  // iteration's own.
  const ParallelContext &loop = ParallelStack.back();
  const ParallelContext::ElementPath path = elementPath(place);
  for (size_t i = 0; i < path.Indices.size(); ++i)
    if (const auto *id = ast::dyn_cast<ast::Identifier>(path.Indices[i]);
        id && id->getName() == loop.Loop->getVar()->getName() &&
        path.Owners[i] == loop.Boundary)
      return;
  // A reduction stands in for an add; a store has none to offer.
  warning(loc, "'" + placeText(place) +
                   "' changes on every iteration of the 'parallel for': "
                   "each atomic operation moves its cache line between "
                   "cores, at many times a reduction's cost; " +
                   (counts ? "count in a reduction (a plain variable of the "
                             "enclosing function, '+='), or change"
                           : "change") +
                   " it less often");
}

bool Sema::checkAtomicMemberAssign(ast::MemberAssignStmt *node,
                                   ast::AtomicType *at) {
  using K = ast::AssignStmt::AtomicKind;
  ast::Expr *value = node->getValue();
  ast::Type *valTy = nullptr;
  // `self.f = p` in `__init__`, `p` an `atomic` place: the field takes its
  // cell (the default `__init__` is all such).
  const auto *recv = ast::dyn_cast<ast::Identifier>(node->getReceiver());
  const bool inInit = recv && recv->getName() == names::kSelf &&
                      CurrentClassCtx &&
                      CurrentClassCtx->MethodName == names::kMethodInit;
  if (inInit && isPlaceChain(value)) {
    WantAtomicHandle = true;
    valTy = resolveExprType(value, at->getInnerType());
    WantAtomicHandle = false;
    if (!valTy)
      return false;
    if (ast::isa<ast::AtomicType>(valTy)) {
      if (valTy != at) {
        error(node->getLocation(),
              "cannot give field '" + node->getFieldName() + "', an '" +
                  typeName(at) + "', the cell of an '" + typeName(valTy) + "'");
        return false;
      }
      node->setAtomicKind(K::Cell);
      return true;
    }
  }
  // Synthetic member access of the field, or index of a tuple's element (as
  // `t.0 += 1` spells its copy of the target): the place the value goes to.
  ast::MemberAccessExpr field(node->getLocation(), node->getReceiver(),
                              node->getFieldName());
  std::optional<ast::TupleIndexExpr> element;
  if (ast::Type *rt = node->getReceiver()->getResolvedType();
      rt && ast::isa<ast::TupleType>(rt) && !ast::isa<ast::StructType>(rt))
    element.emplace(node->getLocation(), node->getReceiver(),
                    std::stoul(node->getFieldName()));
  const ast::Expr &place =
      element ? static_cast<const ast::Expr &>(*element) : field;
  if (!checkCellWritable(node->getReceiver(), &place, node->getLocation()))
    return false;
  auto kind = checkAtomicValue(&place, value, at, node->getLocation(), valTy);
  if (!kind)
    return false;
  if (const ast::Identifier *root = placeRoot(node->getReceiver());
      root && !checkNotMoved(root->getName(), node->getLocation(), root))
    return false;
  node->setAtomicKind(*kind);
  warnAtomicEveryIteration(&place, node->getLocation(),
                           *kind != ast::AssignStmt::AtomicKind::Store);
  return true;
}

/// A cell is written through the reference that reaches it: every form may
/// change an object's cells, which are what an `atomic` object writes, so
/// only a `view fn`'s own object refuses.  @p place is the cell.
bool Sema::checkCellWritable(const ast::Expr *recv, const ast::Expr *place,
                             ast::SourceLocation loc) {
  // `self.f`: a `view fn` writes nothing of its object, its cells included,
  // so writing one is an `atomic fn`'s (whose receiver says the cells may
  // change) or a plain `fn`'s (whose receiver may change anything).
  if (isViewFnSelfPart(recv)) {
    error(loc, "'" + placeText(place) +
                   "' is a cell of a 'view fn''s object, and a 'view fn' "
                   "writes nothing of it: declare an 'atomic fn' to write "
                   "its object's 'atomic' fields");
    return false;
  }
  return true;
}

bool Sema::isViewFnSelfPart(const ast::Expr *e) {
  if (!CurrentClassCtx || !CurrentClassCtx->ViewMethod ||
      CurrentClassCtx->MethodName.empty())
    return false;
  const ast::Expr *base = placeBase(e);
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(base))
    return isViewFnSelfPart(te->getTrueExpr()) ||
           isViewFnSelfPart(te->getFalseExpr());
  const auto *id = ast::dyn_cast<ast::Identifier>(base);
  return id && id->getName() == names::kSelf;
}

/// holdsCellInline's walk: @p seen holds the composites on the way, so a
/// type that holds itself (an enum's payload) ends the walk.
static bool cellInline(ast::Type *ty, std::vector<const ast::Type *> &seen) {
  if (!ty)
    return false;
  if (ast::isa<ast::AtomicType>(ty))
    return true;
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return cellInline(ot->getInnerType(), seen);
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty))
    return cellInline(ft->getElementType(), seen);
  if (auto *sl = ast::dyn_cast<ast::SliceType>(ty))
    return cellInline(sl->getElementType(), seen);
  if (!ast::isa<ast::TupleType>(ty) && !ast::isa<ast::EnumType>(ty))
    return false;
  if (std::find(seen.begin(), seen.end(), ty) != seen.end())
    return false;
  seen.push_back(ty);
  bool holds = false;
  // (A struct is a tuple too: its fields are its element types.)
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty))
    for (ast::Type *t : tt->getElementTypes())
      holds = holds || cellInline(t, seen);
  else if (auto *et = ast::dyn_cast<ast::EnumType>(ty))
    for (size_t i = 0; i < et->getNumVariants() && !holds; ++i)
      holds = cellInline(et->getPayload(i), seen);
  seen.pop_back();
  return holds;
}

bool Sema::holdsCellInline(ast::Type *ty) {
  std::vector<const ast::Type *> seen;
  return cellInline(ty, seen);
}

bool Sema::readsCellForMethod(const ast::MethodCallExpr *node,
                              const ast::AtomicType *at) {
  // The cell's own operations are its own, an enum's methods the enum's.
  const std::string &m = node->getMethodName();
  return ast::isa<ast::AtomicCellType>(at) &&
         ast::isa<ast::EnumType>(at->getInnerType()) &&
         m != names::kMethodExchange && m != names::kMethodCompareExchange &&
         m != names::kMethodClone;
}

ast::Type *Sema::checkAtomicMethodCall(ast::MethodCallExpr *node,
                                       ast::AtomicType *at) {
  const std::string &m = node->getMethodName();
  ast::Type *inner = at->getInnerType();
  const bool exchange = m == names::kMethodExchange;
  const bool compare = m == names::kMethodCompareExchange;
  // `clone`: a new cell holding what this one holds now, a cell's being the
  // one copy of a counter that says something true.
  if (m == names::kMethodClone) {
    if (node->getNumArguments() != 0) {
      error(node->getLocation(), "method 'clone' expects 0 argument(s), got " +
                                     std::to_string(node->getNumArguments()));
      return nullptr;
    }
    node->setResolvedType(at);
    return at;
  }
  if (!exchange && !compare) {
    error(node->getLocation(), "'" + typeName(at) + "' has no method '" + m +
                                   "': an atomic place has 'exchange(v)', "
                                   "'compareExchange(expected, desired)' and "
                                   "'clone()'");
    return nullptr;
  }
  // Both change what the cell holds, so a frozen object's is not theirs.
  // (`let` stops at the cell, and a cell field of a `let` object is the
  // object's own: neither refuses them.)  The cell is a field, an element
  // or a tuple's part of whatever the receiver's chain starts at.
  if (!checkCellWritable(node->getReceiver(), node->getReceiver(),
                         node->getLocation()))
    return nullptr;
  const size_t want = exchange ? 1 : 2;
  if (node->getNumArguments() != want) {
    error(node->getLocation(), "method '" + m + "' expects " +
                                   std::to_string(want) + " argument(s), got " +
                                   std::to_string(node->getNumArguments()));
    return nullptr;
  }
  for (size_t i = 0; i < want; ++i) {
    ast::Expr *arg = node->getArguments()[i];
    ast::Type *ty = resolveExprType(arg, inner);
    if (!ty)
      return nullptr;
    if (!checkAssignable(inner, ty, arg)) {
      error(arg->getLocation(), "argument " + std::to_string(i + 1) + " of '" +
                                    m + "' has type '" + typeName(ty) +
                                    "', expected '" + typeName(inner) + "'");
      return nullptr;
    }
    // `expected` is written the value found, as an `edit` argument is.
    if (compare && i == 0) {
      if (!placeRoot(arg) || ty != inner || arg->getNewAtomicCell() ||
          isAtomicPlace(arg)) {
        error(arg->getLocation(),
              "'compareExchange' writes the value it found into its first "
              "argument: it is a variable of type '" +
                  typeName(inner) + "', not a value");
        return nullptr;
      }
      if (std::string why =
              inoutPlaceError(arg, "written by 'compareExchange'");
          !why.empty()) {
        error(arg->getLocation(), why);
        return nullptr;
      }
      if (const ast::Identifier *root = placeRoot(arg);
          root && !ParallelStack.empty() &&
          isOuterScope(CurrentScope->findOwner(root->getName()))) {
        error(arg->getLocation(),
              "'" + root->getName() +
                  "' is written by 'compareExchange' in a 'parallel for' "
                  "body: two iterations could write it");
        return nullptr;
      }
      arg->setChangedByCall(true);
    }
  }
  ast::Type *result = exchange ? inner : Ctx.getBoolTy();
  node->setResolvedType(result);
  return result;
}

// -- Copyable and the send check (docs/design/concurrency.md, "Copies and
// `move`", "The send check")

bool Sema::isCopyablePart(ast::Type *ty, ast::Qualifier q, std::string *why) {
  // A result's success is in its place's form (the place keeps `shared` of
  // `shared view Node ! E`, resolveFallibleAnnotation), and each of its errors
  // is unique: through an optional of it too.
  if (const ast::Type *t = ty ? ast::stripOptional(ty) : nullptr;
      t && ast::isa<ast::FallibleType>(t)) {
    const auto *ft = ast::cast<ast::FallibleType>(t);
    if (!isCopyablePart(ft->getSuccessType(), q, why))
      return false;
    for (ast::Type *m : ft->getErrorTypes())
      if (!isCopyable(m, why))
        return false;
    return true;
  }
  if (ty && ast::isRefType(ty))
    return q.Form == ast::QualForm::Shared || q.Form == ast::QualForm::Atomic ||
           q.Form == ast::QualForm::Mutex;
  return isCopyable(ty, why);
}

bool Sema::isCopyable(ast::Type *ty, std::string *why) {
  auto part = [&](const std::string &what, ast::Type *t, ast::Qualifier q) {
    // (A result is named with its form: `(atomic Node ! E)?`.)
    if (why && why->empty())
      *why = what + " ('" +
             (ast::isa<ast::FallibleType>(ast::stripOptional(t))
                  ? formName(q, t)
                  : qualifiedName(q, t)) +
             "')";
  };
  if (!ty || ast::isa<ast::PoisonType>(ty) || ast::isa<ast::BuiltinType>(ty))
    return true;
  // A cell is the storage it names, so a copy would be a second cell with
  // the value of the first, which is no counter at all: it moves, and is
  // reached where it stands by `view`.  A leaf names no part of itself;
  // what holds one is named by the walk below.  (The frozen object's
  // `atomic`, a reference, is a QualifiedType and copies below.)
  if (ast::isa<ast::AtomicType>(ty))
    return false;
  // A qualified type argument (#368): `T` with T = `shared view Node` copies.
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ty))
    return isCopyablePart(qt->getInnerType(), qt->getQualifier(), why);
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return isCopyable(ot->getInnerType(), why);
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty)) {
    if (isCopyablePart(ft->getElementType(), ft->getElemQual(), why))
      return true;
    part("elements", ft->getElementType(), ft->getElemQual());
    return false;
  }
  // A container's storage, a `mem::Buffer<T>`: named as that, not by the
  // buffer's private field.
  if (ast::Type *elem = bufferElementType(ty)) {
    if (why && why->empty())
      *why = "storage ('" + typeName(ty) + "' of '" + typeName(elem) + "')";
    return false;
  }
  // A struct's fields carry qualifiers (a `shared` one copies), as a
  // tuple's elements do.  Before the tuple case, which a struct is too.
  if (auto *st = ast::dyn_cast<ast::StructType>(ty)) {
    // One with a `__deinit__` is move-only: each copy would run it (#378);
    // so is one that opts out (`!Copyable`).
    if (st->getDeinitMethod() || optOutOf(st, names::kTraitCopyable))
      return false;
    const auto &types = st->getElementTypes();
    for (size_t i = 0; i < types.size() && i < st->getNumFields(); ++i) {
      const ast::Qualifier q = st->findFieldQualifier(st->getFieldName(i));
      if (!isCopyablePart(types[i], q, why)) {
        part("field '" + st->getFieldName(i) + "'", types[i], q);
        return false;
      }
    }
    return true;
  }
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    const auto &types = tt->getElementTypes();
    for (size_t i = 0; i < types.size(); ++i)
      if (!isCopyablePart(types[i], tt->getElemQual(i), why)) {
        part("element '." + std::to_string(i) + "'", types[i],
             tt->getElemQual(i));
        return false;
      }
    return true;
  }
  if (auto *et = ast::dyn_cast<ast::EnumType>(ty)) {
    if (optOutOf(et, names::kTraitCopyable))
      return false;
    for (size_t i = 0; i < et->getNumVariants(); ++i)
      if (ast::StructType *p = et->getPayload(i); p && !isCopyable(p, why))
        return false;
    return true;
  }
  // A result or a set value, as a tagged union: its success and every
  // member (docs/language/20-errors.md).
  if (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::ErrorSetType>(ty)) {
    auto *ft = ast::dyn_cast<ast::FallibleType>(ty);
    if (ft && !isCopyable(ft->getSuccessType(), why))
      return false;
    for (ast::Type *m : errorsOf(ty))
      if (!isCopyable(m, why))
        return false;
    return true;
  }
  // A function value: its closure, when it has one, is shared by its
  // copies (a copy counts it), and holds copies of Copyable captures and
  // `weak` references.  One with no captures is a function's address.
  if (ast::isa<ast::FunctionType>(ty))
    return true;
  // `Str`, a class, a task: move-only.
  return false;
}

bool Sema::hasBuiltinTraitImpl(const ast::Type *ty, const char *trait) {
  auto has = [&](const ast::Type *t) {
    if (auto it = TraitImpls.find(t); it != TraitImpls.end())
      for (const auto &impl : it->second)
        if (impl.Trait->IsBuiltin && impl.Trait->Decl->getName() == trait)
          return true;
    // A block of this module not checked yet (checkTraitImpl records it):
    // the classes are populated before any is.
    const auto *ct = ast::dyn_cast<ast::ClassType>(t);
    const auto *st = ast::dyn_cast<ast::StructType>(t);
    if (!ct && !st)
      return false;
    auto it = ImplsByClass.find(ct ? ct->getName() : st->getName());
    if (it == ImplsByClass.end())
      return false;
    for (const ast::ImplDecl *im : it->second)
      if (im->getTrait() && !im->isNegative() &&
          namesBuiltinTrait(im->getTrait()) &&
          traitAnnotationName(im->getTrait()) == trait &&
          // A struct's `Cloneable` entry is a claim when its parts are
          // Cloneable, which it adds nothing to (checkListClaim): it counts
          // once it is checked, and a block (recorded above), or when the
          // struct writes its own `clone`.
          !(st && im->isListEntry() &&
            traitAnnotationName(im->getTrait()) == names::kTraitCloneable &&
            !st->findMethod(names::kMethodClone)))
        return true;
    return false;
  };
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(ty)) {
    for (const ast::ClassType *c = ct; c; c = c->getSuperClass())
      if (has(c))
        return true;
    return false;
  }
  return has(ty);
}

bool Sema::isCloneablePart(ast::Type *ty, ast::Qualifier q, std::string *why) {
  if (!ty || q.Form == ast::QualForm::Unique)
    return isCloneable(ty, why);
  if (ast::isRefType(ty))
    return true; // the same object in the clone
  // A result (or an optional of one) held so holds its value so.
  if (ast::Type *inner = ast::stripOptional(ty);
      ast::isa<ast::FallibleType>(inner))
    return isResultCloneable(inner, q, why);
  return isCloneable(ty, why);
}

bool Sema::isResultCloneable(ast::Type *ty, ast::Qualifier q,
                             std::string *why) {
  auto fails = [&](const std::string &what, ast::Type *t, ast::Qualifier held) {
    if (isCloneablePart(t, held))
      return false;
    if (why && why->empty())
      *why = "its " + what + " ('" + typeName(t) + "') is not Cloneable";
    return true;
  };
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty);
      ft && fails("value", ft->getSuccessType(), q))
    return false;
  // An error is unique whatever form the value is held in.
  for (ast::Type *e : errorsOf(ty))
    if (fails("error", e, {}))
      return false;
  return true;
}

bool Sema::isCloneable(ast::Type *ty, std::string *why) {
  if (!CloneableFound) {
    std::unordered_set<const ast::Type *> found;
    CloneableFound = &found;
    const bool yes = isCloneableWalk(ty, why);
    CloneableFound = nullptr;
    return yes;
  }
  // (A question asked with a class assumed Cloneable has its own set while
  // it is asked: underivableField.)
  std::unordered_set<const ast::Type *> *found = CloneableFound;
  if (found->count(ty))
    return true;
  const bool yes = isCloneableWalk(ty, why);
  if (yes)
    found->insert(ty);
  return yes;
}

bool Sema::isCloneableWalk(ast::Type *ty, std::string *why) {
  auto part = [&](const std::string &what, ast::Type *t, ast::Qualifier q) {
    if (why && why->empty())
      *why = "its " + what + " ('" + qualifiedName(q, t) + "') " +
             (what == "elements" ? "are" : "is") + " not Cloneable";
  };
  // One that opts out (`!Cloneable`), or whose superclass does.
  if (std::string no = optOutReason(ty, names::kTraitCloneable); !no.empty()) {
    if (why && why->empty())
      *why = no;
    return false;
  }
  // A clone of an array or a tuple with borrowed elements would be one too,
  // which nothing returns: its elements are copied out instead.
  if (ty && ast::holdsBorrow(ty)) {
    if (why && why->empty())
      *why = "an array or a tuple with borrowed elements is not Cloneable: "
             "copy its elements out";
    return false;
  }
  // Every Copyable type is Cloneable: its clone is the copy (one already
  // reported, with no type, too).
  if (!ty || isCopyable(ty) || ty == Ctx.getStrTy())
    return true;
  // A cell clones to a new cell holding the value this one holds now -- the
  // one thing a copy of a counter could honestly mean -- as a class's
  // `atomic` field already does in the `clone` the compiler writes.
  if (ast::isa<ast::AtomicType>(ty))
    return true;
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ty))
    return isCloneablePart(qt->getInnerType(), qt->getQualifier(), why);
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return isCloneable(ot->getInnerType(), why);
  if (auto *ct = ast::dyn_cast<ast::ClassType>(ty)) {
    if (hasBuiltinTraitImpl(ct, names::kTraitCloneable) ||
        ct == AssumedCloneable)
      return true;
    if (why && why->empty()) {
      // An instance whose template is Cloneable under a bound it does not
      // meet says so: there is no block to write for it.
      const std::string unmet =
          unmetBlockOf(ct->getName(), names::kMethodClone);
      std::string fix = isListFix(ct->getName(), names::kTraitCloneable);
      if (!underivableField(ct).empty())
        fix.clear(); // declared so, it could not derive its `clone`
      // (Another module's class is declared so there.)
      const std::string module = declaringModule(ct->getName());
      *why = !unmet.empty() ? unmet.substr(2) // past its ": "
             : !fix.empty()
                 ? "a class is Cloneable only when declared so: " + fix
                 : "a class is Cloneable only when declared so" +
                       (module.empty() ? ""
                                       : ", in its module ('" + module + "')");
    }
    return false;
  }
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty)) {
    if (isCloneablePart(ft->getElementType(), ft->getElemQual()))
      return true;
    part("elements", ft->getElementType(), ft->getElemQual());
    return false;
  }
  // A struct with an `impl Cloneable for` block clones as it says; else a
  // struct's fields carry qualifiers.  Before the tuple case.
  if (auto *st = ast::dyn_cast<ast::StructType>(ty)) {
    if (hasBuiltinTraitImpl(st, names::kTraitCloneable))
      return true;
    // No clone is built in for a struct with a `__deinit__`: a copy of its
    // fields is a second value to destroy, which only its own code can say
    // how to make (#378).
    if (st->getDeinitMethod()) {
      // (An instance whose template's block has a bound it does not meet
      // says so.)
      if (why && why->empty()) {
        const std::string unmet =
            unmetBlockOf(st->getName(), names::kMethodClone);
        *why = !unmet.empty()
                   ? unmet.substr(2) // past its ": "
                   : "a struct with a '__deinit__' is Cloneable only with " +
                         blockFor(st->getName(), names::kTraitCloneable);
      }
      return false;
    }
    const auto &types = st->getElementTypes();
    for (size_t i = 0; i < types.size() && i < st->getNumFields(); ++i) {
      const ast::Qualifier q = st->findFieldQualifier(st->getFieldName(i));
      if (!isCloneablePart(types[i], q)) {
        part("field '" + st->getFieldName(i) + "'", types[i], q);
        return false;
      }
    }
    return true;
  }
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    const auto &types = tt->getElementTypes();
    for (size_t i = 0; i < types.size(); ++i)
      if (!isCloneablePart(types[i], tt->getElemQual(i))) {
        part("element '." + std::to_string(i) + "'", types[i],
             tt->getElemQual(i));
        return false;
      }
    return true;
  }
  // An enum's value clones as its variant's fields do, as a struct's; an
  // enum with an `impl Cloneable for` block clones as it says.
  if (auto *et = ast::dyn_cast<ast::EnumType>(ty)) {
    if (hasBuiltinTraitImpl(et, names::kTraitCloneable))
      return true;
    for (size_t v = 0; v < et->getNumVariants(); ++v) {
      const ast::StructType *payload = et->getPayload(v);
      if (!payload)
        continue;
      const auto &types = payload->getElementTypes();
      for (size_t i = 0; i < types.size() && i < payload->getNumFields(); ++i) {
        const ast::Qualifier q =
            payload->findFieldQualifier(payload->getFieldName(i));
        if (!isCloneablePart(types[i], q)) {
          part("field '" + payload->getFieldName(i) + "' of variant '" +
                   *et->getVariants()[v] + "'",
               types[i], q);
          return false;
        }
      }
    }
    return true;
  }
  if (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::ErrorSetType>(ty))
    return isResultCloneable(ty, {}, why);
  if (why && why->empty())
    *why = "a future is never Cloneable";
  return false;
}

/// Whether @p name is an instance of `::memory`'s template @p base: its
/// key (Sema::templateKey) is that module's in every module, `::memory`
/// included, and no other module's template has it.
static bool isMemoryInstance(const std::string &name, std::string_view base) {
  const std::string key = names::kHiddenQualPrefix +
                          std::string(names::kModuleMemory) + names::kQualSep +
                          std::string(base) + "<";
  return name.starts_with(key);
}

void Sema::setModuleName(std::string_view canonical) {
  ModuleName = canonical;
  SystemModule = canonical.starts_with(module_name::kSep);
}

ast::Type *Sema::bufferElementType(ast::Type *ty) const {
  const auto *st = ty ? ast::dyn_cast<ast::StructType>(ty) : nullptr;
  if (!st)
    return nullptr;
  const std::string &n = st->getName();
  if (!isMemoryInstance(n, "Buffer") || st->getNumFields() != 1 ||
      st->getFieldName(0) != "__data" ||
      st->getElementTypes()[0] != Ctx.getObjTy())
    return nullptr;
  // `view fn at(i: unsigned) -> view T`: its result is `T`, qualified as
  // T's argument is (#368).
  const ast::MethodDecl *at = st->findMethod("at");
  return at ? Ctx.getQualifiedType(at->getResultQual(), at->getReturnType())
            : nullptr;
}

bool Sema::isMemoryBox(const ast::ClassType *ct) const {
  return isMemoryInstance(ct->getName(), "Box") && ct->getNumFields() == 1 &&
         ct->getFields()[0].first == "__data";
}

bool Sema::checkParallelBufferCall(const ast::MethodCallExpr *node,
                                   const std::string &name) {
  const std::string &m = node->getMethodName();
  if (m == "at" || m == "get" || m == "len")
    return true;
  std::string var = ParallelStack.back().Loop->getVar()->getName();
  if (m == "set" && node->getNumArguments() == 2) {
    // `set(i, v)`, or `set(unsigned<int>(i), v)`: the index is the loop's
    // variable, possibly converted, of each loop the buffer is outside of.
    const ast::Expr *idx = node->getArguments()[0];
    if (const auto *conv = ast::dyn_cast<ast::CallExpr>(idx);
        conv && conv->getNumArguments() == 1 &&
        isConversionTarget(conv->getCalleeName()))
      idx = conv->getArguments()[0];
    const auto *id = ast::dyn_cast<ast::Identifier>(idx);
    bool atEveryLoop = true;
    forEachParallelOutside(
        CurrentScope->findOwner(name), [&](ParallelContext &loop) {
          const std::string &v = loop.Loop->getVar()->getName();
          if (atEveryLoop && (!id || id->getName() != v ||
                              CurrentScope->findOwner(v) != loop.Boundary)) {
            atEveryLoop = false;
            var = v;
          }
        });
    if (atEveryLoop)
      return true;
    error(node->getArguments()[0]->getLocation(),
          "'" + name +
              "' is written in a 'parallel for' body at an index other than "
              "the loop's variable '" +
              var + "': two iterations could write one element");
    return false;
  }
  error(node->getLocation(),
        "'" + name + "' (a '" +
            typeName(node->getReceiver()->getResolvedType()) +
            "' of the enclosing function) is read ('at', 'get', 'len') and "
            "written at the loop's variable ('set') in a 'parallel for' "
            "body; '" +
            m + "' could move its storage under the other iterations");
  return false;
}

std::string Sema::uncrossable(ast::Type *ty, ast::Qualifier q,
                              const std::string &path, bool held) {
  const CrossableQuestion question;
  // The reason's subject: the value itself, or the part of it at @p path (a
  // tuple's element, and an element's element, is `.1`, `.0.1`; a part of
  // each element of an array or a buffer is `[].1`, `items[].cache`).  It
  // "is" @p what, or "holds" it: the elements of an array or a buffer.
  auto subject = [&]() -> std::string {
    if (path.empty())
      return "it";
    // `.1`, `.0.1`, `[].1`: indices only.
    auto digit = [&](size_t i) {
      return i < path.size() && path[i] >= '0' && path[i] <= '9';
    };
    bool element = true;
    for (size_t i = 0; i < path.size() && element; ++i)
      element = path[i] == '.'   ? digit(i + 1)
                : path[i] == '[' ? path.compare(i, 2, "[]") == 0
                : path[i] == ']' ? i > 0 && path[i - 1] == '['
                                 : digit(i);
    return (element ? "element '" : "field '") + path + "'";
  };
  // The path of a part named @p name (`.1`, `f`) of what is looked at:
  // of each element, where what is looked at is held.
  auto part = [&](const std::string &name) {
    std::string sub = path + (held ? "[]" : "");
    if (!sub.empty() && name[0] != '.')
      sub += '.';
    return sub + name;
  };
  auto at = [&](const std::string &what) {
    return subject() + (held ? " holds " : " is ") + what;
  };
  if (!ty || ast::isa<ast::PoisonType>(ty) || ast::isa<ast::BuiltinType>(ty) ||
      ast::isa<ast::AtomicType>(ty))
    return "";
  if (ast::isa<ast::FunctionType>(ty))
    return at("a function value, whose captures are not known");
  // A qualified type argument (#368): `mem::Buffer<shared view Node>`'s
  // elements are `shared`.
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ty))
    return uncrossable(qt->getInnerType(), qt->getQualifier(), path, held);
  if (auto *tt = ast::dyn_cast<ast::TaskType>(ty))
    return uncrossable(tt->getInnerType(), {}, path, held);
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return uncrossable(ot->getInnerType(), q, path, held);
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty))
    return uncrossable(ft->getElementType(),
                       ft->getElemQual().isUnique() ? q : ft->getElemQual(),
                       path, /*held=*/true);
  // A type reached again on the way (a list's `next: Node?`, a struct that
  // holds a container of itself) is being checked already.
  // (Each with the number of times it is: a chain of subclasses puts
  // hundreds on the way, #431.)
  static thread_local std::unordered_map<const ast::Type *, unsigned> onTheWay;
  struct OnTheWay {
    const ast::Type *T;
    explicit OnTheWay(const ast::Type *t) : T(t) { ++onTheWay[t]; }
    ~OnTheWay() {
      if (auto it = onTheWay.find(T); --it->second == 0)
        onTheWay.erase(it);
    }
    OnTheWay(const OnTheWay &) = delete;
    OnTheWay &operator=(const OnTheWay &) = delete;
  };
  auto already = [&](const ast::Type *t) {
    return onTheWay.count(t) || Crossable.Types.count(t) ||
           // Found Sendable by itself (isSendable), nothing on the way
           // assumed.
           (SendableTypes && !RecordCrossings && SendableTypes->count(t));
  };
  // @p t, walked, crosses: "".
  auto crosses = [&](const ast::Type *t) {
    Crossable.add(t);
    return std::string();
  };
  // A type its module keeps on the thread that made it (#378).
  auto pinned = [&](const ast::Type *t, const std::string &name) {
    auto it = OptOuts.find(t);
    return it != OptOuts.end() && it->second.count(names::kTraitSendable)
               ? at("'" + name +
                    "', which its module keeps on the thread that made it "
                    "('!Sendable')")
               : std::string();
  };
  if (auto *st = ast::dyn_cast<ast::StructType>(ty)) {
    if (std::string why = pinned(st, st->getName()); !why.empty())
      return why;
    // `mem::Buffer<T>` crosses when `T` does (the design's table): its one
    // field is the runtime's buffer object, whose walk freezes the
    // elements (PaykanBuffer_walk), so the check is of `T`, by `at`'s
    // result.
    if (already(st))
      return "";
    const OnTheWay walking(st);
    if (ast::Type *elem = bufferElementType(st)) {
      std::string why = uncrossable(elem, {}, path, /*held=*/true);
      return why.empty() ? crosses(st) : why;
    }
    const auto &types = st->getElementTypes();
    for (size_t i = 0; i < types.size() && i < st->getNumFields(); ++i) {
      const std::string &f = st->getFieldName(i);
      std::string why =
          uncrossable(types[i], st->findFieldQualifier(f), part(f));
      if (!why.empty())
        return why;
    }
    return crosses(st);
  }
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    const auto &types = tt->getElementTypes();
    for (size_t i = 0; i < types.size(); ++i) {
      std::string why = uncrossable(types[i], tt->getElemQual(i),
                                    part("." + std::to_string(i)));
      if (!why.empty())
        return why;
    }
    return "";
  }
  if (auto *et = ast::dyn_cast<ast::EnumType>(ty)) {
    if (already(et))
      return "";
    const OnTheWay walking(et);
    for (size_t i = 0; i < et->getNumVariants(); ++i)
      if (ast::StructType *p = et->getPayload(i))
        if (std::string why = uncrossable(p, {}, path, held); !why.empty())
          return why;
    return crosses(et);
  }
  // A result or a set value, walked as a tagged union: its success and
  // each member (docs/language/20-errors.md).
  if (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::ErrorSetType>(ty)) {
    if (already(ty))
      return "";
    const OnTheWay walking(ty);
    if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty))
      if (std::string why = uncrossable(ft->getSuccessType(), q, path, held);
          !why.empty())
        return why;
    for (ast::Type *m : errorsOf(ty))
      if (std::string why = uncrossable(m, {}, path, held); !why.empty())
        return why;
    // A set value is its members, each walked as itself; a result's
    // success is walked with the qualifier it is reached by, so a result
    // is walked again (#431).
    return ast::isa<ast::ErrorSetType>(ty) ? crosses(ty) : std::string();
  }
  // A reference: by its qualifier, then by what the object holds.
  // (The value itself is named with its type by whoever asks.)
  if (q.Form == ast::QualForm::Shared)
    return (path.empty() && !held ? std::string()
                                  : at("'" + qualifiedName(q, ty) + "': ")) +
           "a 'shared' reference is aliased on its own thread";
  if (q.Form == ast::QualForm::Mutex || q.Form == ast::QualForm::Atomic)
    return ""; // a handle: its contents were checked when it was made
  auto *ct = ast::dyn_cast<ast::ClassType>(ty);
  if (!ct || ct == Ctx.getStrTy())
    return "";
  if (ct == Ctx.getObjTy())
    return at("an 'Obj', which may be any class");
  for (const ast::ClassType *c = ct; c; c = c->getSuperClass())
    if (std::string why = pinned(c, c->getName()); !why.empty())
      return why;
  // A type parameter in its template's own check (#373): what its bounds
  // say, `T is Sendable` (#378).
  if (Archetypes && Archetypes->Classes.count(ct)) {
    const std::string *param = unsendableArchetype(ct);
    if (!param)
      return "";
    UnsentArchetype = ct;
    return at("a '" + *param + "', which is not bounded 'Sendable'");
  }
  if (already(ct))
    return "";
  const OnTheWay walking(ct);
  // Only what is sent: asking whether a type is Sendable sends nothing.
  if (RecordCrossings)
    CrossedClasses.insert(ct);
  // The fields @p c declares.
  auto fieldsOf = [&](const ast::ClassType *c) -> std::string {
    for (const auto &[f, fty] : c->getFields()) {
      const std::string sub = part(f);
      if (c->isWeakField(f))
        return "field '" + sub +
               "' is 'weak': a 'weak' reference watches an object of its "
               "own thread";
      if (std::string why = uncrossable(fty, c->findFieldQualifier(f), sub);
          !why.empty())
        return why;
    }
    return "";
  };
  // The class's own and inherited fields.
  for (const ast::ClassType *c = ct; c; c = c->getSuperClass())
    if (std::string why = fieldsOf(c); !why.empty())
      return why;
  // A value typed as this class may be of a class derived from it, at any
  // depth.  Each is sent as this class, and adds the fields it declares
  // (its inherited ones are walked here, or as the class it derives from):
  // the first that cannot cross, in the order the classes were declared,
  // is named (#431).  One on the way (the value's own class, reached
  // through a field of its base's type) has its fields walked there, and
  // one found crossable needs no walk.
  std::vector<const ast::ClassType *> walked;
  for (const ast::ClassType *d : Ctx.getDerivedClasses(ct)) {
    if (already(d))
      continue;
    const OnTheWay walkingDerived(d);
    if (RecordCrossings)
      CrossedClasses.insert(d);
    std::string why = pinned(d, d->getName());
    if (why.empty())
      why = fieldsOf(d);
    if (!why.empty())
      return why + " (of class '" + d->getName() + "', derived from '" +
             ct->getName() + "')";
    walked.push_back(d);
  }
  // Each derived class walked crosses too: what it inherits was walked as
  // this class or a class derived from it, and so was every class derived
  // from it.
  for (const ast::ClassType *d : walked)
    crosses(d);
  return crosses(ct);
}

bool Sema::isSendable(ast::Type *ty) {
  const bool memo = SendableTypes && !RecordCrossings;
  if (memo && SendableTypes->count(ty))
    return true;
  const bool yes = uncrossable(ty, {}, "").empty();
  if (yes && memo)
    SendableTypes->insert(ty);
  return yes;
}

std::string Sema::notSendableReason(ast::Type *ty) {
  ast::Qualifier q;
  ast::Type *inner = ty;
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(ty)) {
    q = qt->getQualifier();
    inner = qt->getInnerType();
  }
  return uncrossable(inner, q, "");
}

bool Sema::checkAsyncDecl(const ast::FuncDecl *fn, ast::Type *result) {
  const std::string name = displayName(fn->getName());
  if (fn->hasInferredResult()) {
    error(fn->getLocation(), "the result type of 'async fn' '" + name +
                                 "' is not inferred: write it, 'async fn " +
                                 name + "(...) -> T => ...'");
    return false;
  }
  // Its result crosses back to the awaiting thread: the send check.  A
  // generic type's method is every instance's: one that only the instances
  // whose arguments cross can have goes in a conditional block.
  PendingAsyncResult check{fn, result, nullptr, {}, CurrentOrigin, {}};
  if (!InstantiatingTemplates.empty()) {
    const ast::Decl *tmpl = InstantiatingTemplates.back().Template;
    if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl))
      check.Owner = &cd->getName();
    else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl))
      check.Owner = &sd->getName();
    const std::vector<ast::Type *> *args = CurrentInstanceArgs;
    if (!MakingInstances.empty() && MakingInstances.back().first == tmpl)
      args = MakingInstances.back().second;
    if (check.Owner && args)
      check.Args = *args;
  }
  // What a type holds is known once the module's types and its `impl`
  // blocks are (an `impl !Sendable` block, a class declared later), and an
  // instance being made, once it is whole: the check waits for that.  The
  // archetype check runs after both.
  if (!Archetypes && (!TraitImplsKnown || MakingInstances.size() > 1)) {
    check.Frames = InstantiationStack;
    PendingAsyncResults.push_back(std::move(check));
    return checkAsyncModes(fn);
  }
  return checkAsyncResult(check) && checkAsyncModes(fn);
}

bool Sema::checkAsyncResultForm(const ast::FuncDecl *fn, ast::Type *result) {
  const std::string name = displayName(fn->getName());
  // A call of it is the future of its result, which the future owns: a
  // value of its own, not another future, nor a handle others hold.
  // (A requirement's result is as written: its qualifier on the type.)
  ast::Qualifier q = fn->getResultQual();
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(result)) {
    q = qt->getQualifier();
    result = qt->getInnerType();
  }
  if (auto *tt = ast::dyn_cast<ast::TaskType>(result)) {
    error(fn->getLocation(),
          "'async fn' '" + name + "' cannot return a future ('" + typeName(tt) +
              "'): a call of it is the future of what it "
              "returns; await the inner future in the task and return its "
              "value ('-> " +
              typeName(tt->getInnerType()) + "')");
    return false;
  }
  if (q.Form != ast::QualForm::Atomic && q.Form != ast::QualForm::Mutex &&
      !ast::isa<ast::AtomicType>(result))
    return true;
  ast::Type *value = result;
  std::string form(q.spelling());
  if (auto *at = ast::dyn_cast<ast::AtomicType>(result)) {
    value = at->getInnerType();
    form = "atomic";
  }
  error(fn->getLocation(),
        "the result of 'async fn' '" + name + "' (a '" +
            qualifiedName(q, result) +
            "') is a handle every thread holds, and a future owns its "
            "value: return a '" +
            typeName(value) + "', and make it '" + form +
            "' once it is awaited");
  return false;
}

bool Sema::checkAsyncResult(const PendingAsyncResult &check) {
  const ast::FuncDecl *fn = check.Fn;
  if (!checkAsyncResultForm(fn, check.Result))
    return false;
  std::string why = unsent(check.Result, fn->getResultQual(), fn->getLocation(),
                           "to return it from an 'async fn'");
  if (why.empty())
    return true;
  // The hint, when a bound would keep the method from this instance.
  std::string where;
  if (check.Owner &&
      std::any_of(check.Args.begin(), check.Args.end(),
                  [&](ast::Type *arg) { return !isSendable(arg); }))
    where = "; put the method in an 'impl " + *check.Owner +
            "<...>' block that bounds the parameter 'Sendable', which only "
            "the instances that meet the bound have";
  error(fn->getLocation(),
        "the result of 'async fn' '" + displayName(fn->getName()) + "' (a '" +
            qualifiedName(fn->getResultQual(), check.Result) +
            "') cannot cross to the task's awaiter: " + why + where);
  return false;
}

bool Sema::checkPendingAsyncResults() {
  bool ok = true;
  // One checked here may ask for an instance, whose own wait in turn.
  while (!PendingAsyncResults.empty()) {
    std::vector<PendingAsyncResult> pending =
        std::exchange(PendingAsyncResults, {});
    for (PendingAsyncResult &check : pending) {
      std::vector<InstantiationFrame> saved =
          std::exchange(InstantiationStack, std::move(check.Frames));
      {
        OriginSource inOrigin(*this, check.Origin);
        if (!checkAsyncResult(check))
          ok = false;
      }
      InstantiationStack = std::move(saved);
    }
  }
  return ok;
}

bool Sema::checkAsyncModes(const ast::FuncDecl *fn) {
  const std::string name = displayName(fn->getName());
  if (fn->isShared()) {
    error(fn->getLocation(),
          "'" + name +
              "' cannot be both 'async' and a 'shared fn': a 'shared' "
              "receiver is aliased on its own thread, and cannot cross to "
              "the task");
    return false;
  }
  if (fn->getResultMode() != ast::ParamMode::Value) {
    error(fn->getLocation(),
          "an 'async fn' returns a value: its result cannot be 'view' or "
          "'edit'");
    return false;
  }
  for (const ast::Param &p : fn->getParams())
    if (p.Mode != ast::ParamMode::Value) {
      error(p.Loc, "parameter '" + p.getName() + "' of 'async fn' '" + name +
                       "' cannot be '" + ast::paramModeName(p.Mode) +
                       "': a task outlives the call that starts it");
      return false;
    } else if (p.ParamType && ast::holdsBorrow(p.ParamType)) {
      error(p.Loc, "parameter '" + p.getName() + "' of 'async fn' '" + name +
                       "' has type '" + typeName(p.ParamType) +
                       "', whose borrowed elements name what its caller "
                       "holds: a task outlives the call that starts it");
      return false;
    }
  return true;
}

ast::Type *Sema::taskOf(ast::Type *result) {
  // A unique result is its awaiter's to write (a fresh object, as a
  // temporary is): a future of a `Node` is a `future Node`, in a variable, an
  // override and a requirement alike.  Any other form is refused where the
  // `async fn` is declared.
  return Ctx.getTaskType(result);
}

bool Sema::checkSendArgs(const ast::MethodCallExpr *call,
                         const ast::MethodDecl *method) {
  FunctionSig sig;
  sig.ParamTypes = method->getParamTypes();
  return checkSendArgs(call->getLocation(), call->getArguments(), sig);
}

bool Sema::checkAsyncMethodCall(const ast::MethodCallExpr *call,
                                const ast::MethodDecl *method) {
  // The task uses the receiver on another thread: it has to cross, and
  // unless it is frozen (a handle, which the task holds a reference of its
  // own to) nothing else may touch it meanwhile, which the caller's waiting
  // in place guarantees.  A conditional is each of its branches.  (The
  // contents of a `mutex` object are reached in a `lock` block only, a
  // borrow there.)
  bool handles = true;
  const std::function<bool(const ast::Expr *)> crosses =
      [&](const ast::Expr *receiver) {
        if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(receiver))
          return crosses(te->getTrueExpr()) && crosses(te->getFalseExpr());
        ast::Type *ty = const_cast<ast::Expr *>(receiver)->getResolvedType();
        const ast::Qualifier q = qualifierOf(receiver);
        if (std::string why =
                unsent(ast::stripOptional(ty), q, receiver->getLocation(),
                       "to call an 'async fn' on it");
            !why.empty()) {
          error(receiver->getLocation(),
                "the receiver of 'async fn' '" + method->getName() + "' ('" +
                    placeText(receiver) + "', a '" + qualifiedName(q, ty) +
                    "') cannot cross to its task: " + why);
          return false;
        }
        handles = handles && q.Form == ast::QualForm::Atomic;
        return true;
      };
  if (!crosses(call->getReceiver()))
    return false;
  if (!handles && call != AwaitOperand) {
    // Inside an `await`'s operand, the `await` is of something else
    // (`await c.dup().n` awaits the field).
    error(call->getLocation(),
          "'" + placeText(call) + "' lends '" + placeText(call->getReceiver()) +
              "' to the task it starts: " +
              (AwaitOperand ? "'await' the call itself, '(await " +
                                  placeText(call) + ")'"
                            : "'await' it where it is called"));
    return false;
  }
  // A struct's method is given its receiver's storage, which the task uses
  // while the caller waits (docs/design/concurrency.md, "Borrows across a
  // wait").  Storage the frame owns is the task's meanwhile.  Any other may
  // change under it: a method that changes `self` cannot borrow it, and a
  // `view fn` is lent a copy made here, which only a Copyable value has.
  // (A frozen object's never changes.)
  const ast::Expr *recv = call->getReceiver();
  ast::Type *recvTy = const_cast<ast::Expr *>(recv)->getResolvedType();
  if (recvTy && ast::isa<ast::StructType>(recvTy)) {
    // (Nothing writes a frozen object's storage, or a `shared` one's.)
    bool stable = false;
    const std::string why = reachedThrough(recv, &stable);
    if (why.empty() || (stable && method->isView()))
      return true;
    if (!method->isView()) {
      // (A `view` cannot call a method that changes `self`: reported.)
      if (why.starts_with("through 'view'"))
        return false;
      error(recv->getLocation(),
            "'" + placeText(recv) + "' is reached " + why +
                "; it cannot be borrowed 'edit' across an 'await': another "
                "task may change it there");
      return false;
    }
    if (!isCopyable(recvTy)) {
      error(recv->getLocation(),
            "'" + placeText(recv) + "' is reached " + why +
                " and is not Copyable; it cannot be lent to an awaited call: "
                "another task may change it there");
      return false;
    }
    const_cast<ast::MethodCallExpr *>(call)->setSnapshotReceiver(true);
  }
  return true;
}

bool Sema::checkSendArgs(const ast::CallExpr *call, const FunctionSig &sig) {
  return checkSendArgs(call->getLocation(), call->getArguments(), sig);
}

bool Sema::checkSendArgs(ast::SourceLocation loc,
                         const std::vector<ast::Expr *> &args,
                         const FunctionSig &sig) {
  if (!ParallelStack.empty()) {
    error(loc, "a task cannot be started in a 'parallel for' body");
    return false;
  }
  bool ok = true;
  for (size_t i = 0; i < args.size() && i < sig.ParamTypes.size(); ++i) {
    ast::Type *p = sig.ParamTypes[i];
    ast::Expr *arg = args[i];
    ast::Type *ty = arg->getResolvedType();
    if (!ty || ast::isa<ast::AtomicType>(p) || ast::isa<ast::AtomicType>(ty))
      continue; // a cell: its handle is shared
    const ast::Qualifier q = qualifierOf(arg);
    auto *u = ast::dyn_cast<ast::UnaryExpr>(arg);
    const bool moved = u && u->getOpcode() == ast::UnaryOpcode::Move;
    const ast::Expr *inner = moved ? u->getOperand() : arg;
    const bool place = isPlaceChain(inner) ||
                       ast::isa<ast::SubscriptExpr>(inner) ||
                       ast::isa<ast::TupleIndexExpr>(inner);
    const std::string text = placeText(inner);
    // A handle (`mutex`, `atomic`) is copied; a `shared`
    // reference never crosses; a unique one crosses by
    // `move`, or as a temporary of the caller's.
    if (ast::isRefType(ty)) {
      if (q.Form == ast::QualForm::Shared) {
        error(arg->getLocation(),
              "'" + text + "' is '" + qualifiedName(q, ty) +
                  "': it never crosses to a task (a 'shared' reference is "
                  "aliased on its own thread)");
        ok = false;
        continue;
      }
      if (q.Form == ast::QualForm::Mutex || q.Form == ast::QualForm::Atomic)
        continue; // a handle: another reference to the same cell or object
      if (place && !moved) {
        noteArchetypeCopy(arg->getLocation(), ty, "to copy it into a task");
        error(arg->getLocation(),
              "cannot copy '" + text + "' (a unique '" + typeName(ty) +
                  "') into a task: " +
                  (ast::isa<ast::Identifier>(inner)
                       ? "write 'move " + text + "' to transfer it"
                       : "move it out first ('move " + text +
                             "' of an owned variable, or 'mem::replace')"));
        ok = false;
        continue;
      }
    } else if (!sharesStorage(ty) && isSendable(ty)) {
      continue; // a plain value: copied (one its module pins is not)
    } else if (place && !moved) {
      // A value holding references: a Copyable one (shared parts, handles)
      // copies; one holding a unique part moves.
      // (A result's success is in the argument's form: a cell's handle, or
      // a frozen object, copies.)
      std::string part;
      if (!isCopyablePart(ty, q, &part)) {
        noteArchetypeCopy(arg->getLocation(), ty, "to copy it into a task");
        const std::string tyText =
            q.Form != ast::QualForm::Unique ? formName(q, ty) : typeName(ty);
        std::string msg = "cannot copy '";
        msg += text;
        msg += "' (";
        if (part.empty()) {
          msg += "a move-only '";
          msg += tyText;
          msg += "'";
        } else {
          msg += "a '";
          msg += tyText;
          msg += "' holding ";
          msg += part;
        }
        msg += ") into a task: write 'move ";
        msg += text;
        msg += "' to transfer it";
        error(arg->getLocation(), msg);
        ok = false;
        continue;
      }
    }
    // What crosses holds nothing of this thread: no `shared` or `weak`
    // part, no function value, no `Obj`.
    if (std::string why =
            unsent(ty, q, args[i]->getLocation(), "to send it to a task");
        !why.empty()) {
      // (A value with no name of its own: a literal, an operator's result.)
      std::string msg = text == "..." ? "cannot send this value"
                                      : "cannot send '" + text + "'";
      msg += " (a '";
      msg += qualifiedName(q, ty);
      msg += "'): ";
      msg += why;
      error(arg->getLocation(), msg);
      ok = false;
    }
  }
  return ok;
}

bool Sema::checkBorrowQualifier(ast::Qualifier q, const ast::Type *written,
                                ast::ParamMode mode, const std::string &what,
                                ast::SourceLocation loc) {
  // By what is written on the borrow: a qualifier only a type argument
  // gives (a canonical QualifiedType put in) is the object's form.
  const auto *qt =
      written ? ast::dyn_cast<ast::QualifiedType>(written) : nullptr;
  if (mode == ast::ParamMode::Value || q.isUnique() || !qt ||
      qt->isCanonical() || qt->getQualifier().isUnique())
    return true;
  // A borrow is written with no qualifier: it borrows the object whatever
  // its qualifier and counts nothing.  A `view` is read-only already, and
  // an `edit` of an immutable object could not change it.
  const char *m = ast::paramModeName(mode);
  error(loc, what + " is '" + m + " " + q.spelling() +
                 "': a borrow carries no qualifier; a 'view' takes every "
                 "form of the object (read-only through it) and an 'edit' "
                 "a unique or a 'shared' one; write it without '" +
                 q.spelling() + "'");
  return false;
}

bool Sema::checkWeakStore(const ast::Expr *src, ast::Qualifier want,
                          ast::Type *slotTy, const std::string &what,
                          ast::SourceLocation loc) {
  if (!src || ast::isa<ast::NoneLiteral>(src))
    return true;
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(src))
    return checkWeakStore(te->getTrueExpr(), want, slotTy, what, loc) &&
           checkWeakStore(te->getFalseExpr(), want, slotTy, what, loc);
  const ast::Qualifier q = qualifierOf(src);
  if (q == want)
    return true;
  ast::Type *ty = const_cast<ast::Expr *>(src)->getResolvedType();
  const char *form = want.Mutable ? "weak" : "weak view";
  const auto *id = ast::dyn_cast<ast::Identifier>(src);
  std::string msg = "cannot store '" + placeText(src) + "' (a '" +
                    qualifiedName(q, ty) + "') in " + what + ", a '" + form +
                    " " + typeName(slotTy) + "': a '" + form +
                    "' reference names a '" + qualifiedName(want, nullptr) +
                    "' object";
  if (id && id->getName() == names::kSelf && CurrentClassCtx &&
      CurrentClassCtx->MethodName == names::kMethodInit)
    msg += "; an initializer's 'self' is the new object, which its caller "
           "holds as it declares";
  else if (id && id->getName() == names::kSelf)
    msg += std::string("; a '") +
           (want.Mutable ? "shared fn" : "shared view fn") + "' has a '" +
           qualifiedName(want, nullptr) + "' 'self'";
  else if (id && q.Form == ast::QualForm::Unique)
    msg +=
        "; declare '" + id->getName() + "' '" + qualifiedName(want, ty) + "'";
  error(loc, msg);
  return false;
}

bool Sema::checkBorrowQualifiers(const ast::ParamModes &modes,
                                 const std::vector<ast::Qualifier> &quals,
                                 const std::vector<ast::Expr *> &args,
                                 const std::string &callee) {
  bool ok = true;
  for (size_t i = 0; i < args.size(); ++i) {
    if (modes.mode(i) == ast::ParamMode::Value)
      continue;
    ast::Type *ty = args[i]->getResolvedType();
    // A result whose value is a reference is held in that reference's form
    // (ast::resultReference, #494): a cell's is reached in a `lock` block.
    if (!ty || (!ast::isRefType(ty) && !ast::resultReference(ty)))
      continue;
    // A `shared` object passes to a `view` or an `edit` as a unique one
    // does, with no retain or release; an immutable one is frozen
    // (inoutPlaceError) and a cell is reached in a `lock` block.
    const ast::Qualifier q = qualifierOf(args[i]);
    const std::string text = placeText(args[i]);
    const char *mode = ast::paramModeName(modes.mode(i));
    // A borrow whose form a template's type argument gave (`view T`,
    // `edit T` with T = `shared view Node`, #368) reads as that form, and the
    // callee may keep a copy of it (its clone is the copy) or trade it for
    // another (`mem::replace`): it takes a reference of exactly that form.
    // A `view` also takes a fresh unique value, which nothing else holds and
    // which becomes that form (frozen, for `atomic`).  An `edit` of a
    // unique T takes a unique one, a `view` of one any form.
    const ast::Qualifier want = i < quals.size() ? quals[i] : ast::Qualifier{};
    const bool copied =
        want.isSharedForm() || want.Form == ast::QualForm::Mutex;
    if (want.FromArgument &&
        ((modes.mode(i) == ast::ParamMode::Inout && !want.isUnique()) ||
         (modes.mode(i) == ast::ParamMode::View && copied))) {
      if (!checkBorrowForm(args[i], want, modes.mode(i),
                           "parameter '" + modes.name(i) + "' of '" + callee +
                               "'"))
        ok = false;
      continue;
    }
    // A `view shared` parameter is a weak field's in a generated `__init__`
    // (a program writes none): a `weak` field names a `shared` object, a
    // `weak view` one a `shared view` object.
    if (modes.mode(i) == ast::ParamMode::View && i < quals.size() &&
        quals[i].Form == ast::QualForm::Shared && !isNoneValue(args[i]) &&
        !(q == quals[i])) {
      const char *form = quals[i].Mutable ? "weak" : "weak view";
      std::string msg = "cannot pass '";
      msg += text;
      msg += "' (a '";
      msg += qualifiedName(q, ty);
      msg += "') to parameter '";
      msg += modes.name(i);
      msg += "' of '";
      msg += callee;
      msg += "', a '";
      msg += form;
      msg += "' field's: a '";
      msg += form;
      msg += "' reference names a '";
      msg += qualifiedName(quals[i], nullptr);
      msg += "' object";
      error(args[i]->getLocation(), msg);
      ok = false;
      continue;
    }
    if (q.Form == ast::QualForm::Mutex) {
      std::string msg = "'";
      msg += text;
      msg += "' is a '";
      msg += qualifiedName(q, ty);
      msg += "': a cell's contents are reached in a 'lock' block, not "
             "borrowed by '";
      msg += mode;
      msg += "' parameter '";
      msg += modes.name(i);
      msg += "' of '";
      msg += callee;
      msg += "'";
      error(args[i]->getLocation(), msg);
      ok = false;
    }
  }
  return ok;
}

bool Sema::isFreshValue(const ast::Expr *e) {
  if (!e)
    return false;
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(e)) {
    // A returned conditional hands on the locals its branches name.
    const ast::Expr *returning = ImplicitMoveSource;
    if (e == returning)
      ImplicitMoveSource = te->getTrueExpr();
    const bool t = isFreshValue(te->getTrueExpr());
    if (e == returning)
      ImplicitMoveSource = te->getFalseExpr();
    const bool f = isFreshValue(te->getFalseExpr());
    ImplicitMoveSource = returning;
    return t && f;
  }
  if (ast::isa<ast::TupleLiteralExpr>(e) ||
      ast::isa<ast::ArrayLiteralExpr>(e) || ast::isa<ast::NoneLiteral>(e))
    return true;
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e))
    return u->getOpcode() == ast::UnaryOpcode::Move;
  // A `try`'s value is its operand's success, moved out of it.
  if (const auto *t = ast::dyn_cast<ast::TryExpr>(e))
    return isFreshValue(t->getOperand()) ||
           !ast::isa<ast::Identifier>(t->getOperand());
  // A local or a by-value parameter a `return` hands on (its last use).
  if (e == ImplicitMoveSource && isOwnedBinder(e))
    return true;
  // A call's result by value is the caller's own; a borrowed one is not.
  if (ast::isa<ast::CallExpr>(e) || ast::isa<ast::MethodCallExpr>(e) ||
      ast::isa<ast::CallValueExpr>(e))
    return !borrowResultOf(e) && !e->isInoutResult();
  return false;
}

bool Sema::checkBorrowForm(ast::Expr *arg, ast::Qualifier want,
                           ast::ParamMode mode, const std::string &what) {
  if (!arg || ast::isa<ast::NoneLiteral>(arg))
    return true;
  // Each branch of a conditional is a reference the borrow may name.
  if (auto *te = ast::dyn_cast<ast::TernaryExpr>(arg)) {
    const bool t = checkBorrowForm(te->getTrueExpr(), want, mode, what);
    return checkBorrowForm(te->getFalseExpr(), want, mode, what) && t;
  }
  const ast::Qualifier have = qualifierOf(arg);
  if (have == want)
    return true;
  // A fresh unique value (`Node(1)`, a unique result, `move u`) becomes
  // the form, as it would flowing into a slot of it.
  if (mode == ast::ParamMode::View && have.Form == ast::QualForm::Unique &&
      isFreshValue(arg))
    return checkQualifiedFlow(want, arg, what, arg->getLocation(),
                              /*implicitMove=*/false, /*materialize=*/true);
  ast::Type *ty = arg->getResolvedType();
  error(arg->getLocation(),
        "cannot pass '" + placeText(arg) + "' (a '" + qualifiedName(have, ty) +
            "') to " + what + ", " +
            (mode == ast::ParamMode::Inout ? "an '" : "a '") +
            ast::paramModeName(mode) + " " + qualifiedName(want, ty) +
            "': a borrow of a type argument's form takes that form, which the "
            "callee may keep a copy of");
  return false;
}

// -- Moves (docs/design/concurrency.md, "Use after move")

ast::Type *Sema::awaitedValueOf(const std::string &name, ast::Type *ty) const {
  auto *tt = ty ? ast::dyn_cast<ast::TaskType>(ty) : nullptr;
  if (!tt || !CurrentScope)
    return ty;
  const Scope *owner = CurrentScope->findOwner(name);
  if (!owner)
    return ty;
  // Inside a lambda, the moves of the body the variable belongs to, where
  // the outermost lambda that captures it is written (captureVariable).
  const MovedMap *moves = &MovedVars;
  for (const LambdaContext &lc : LambdaStack) {
    bool inside = false;
    for (const Scope *s = owner; s && !inside; s = s->Parent)
      inside = s == lc.Boundary;
    if (!inside) {
      if (lc.OuterMoves)
        moves = lc.OuterMoves;
      break;
    }
  }
  auto st = moves->find(varKey(owner, name));
  if (st == moves->end() || !holdsAwaitedValue(st->second))
    return ty;
  ast::Type *value = tt->getInnerType();
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(value))
    value = qt->getInnerType();
  return value;
}

void Sema::noteFutureReported(const ast::Expr *e) {
  const auto *id = ast::dyn_cast<ast::Identifier>(e);
  if (!id || id->isFunctionRef() || !CurrentScope)
    return;
  const ast::Type *held = CurrentScope->lookup(id->getName());
  if (held && ast::isa<ast::TaskType>(held) &&
      CurrentScope->findOwner(id->getName()))
    MovedVars[varKey(id->getName())] =
        MovedState{id->getLocation(), false, "await"};
}

void Sema::noteAwaitRefused(const ast::Expr *e) {
  const auto *id = ast::dyn_cast<ast::Identifier>(e);
  if (!id || id->isFunctionRef() || !CurrentScope)
    return;
  Scope *owner = CurrentScope->findOwner(id->getName());
  ast::Type *held = owner ? owner->lookup(id->getName()) : nullptr;
  const auto *tt = held ? ast::dyn_cast<ast::TaskType>(held) : nullptr;
  if (!tt || !tt->getInnerType())
    return;
  const std::string key = varKey(owner, id->getName());
  owner->retype(id->getName(), tt->getInnerType());
  TaskLocals.erase(key);
  MovedVars.erase(key);
}

std::string Sema::varKey(const Scope *owner, std::string_view name) {
  std::string key(name);
  key += '#';
  key += std::to_string(owner ? owner->Id : 0);
  return key;
}

std::string Sema::varKey(std::string_view name) const {
  return varKey(CurrentScope ? CurrentScope->findOwner(name) : nullptr, name);
}

std::string_view Sema::keyName(std::string_view key) {
  return key.substr(0, key.rfind('#'));
}

unsigned Sema::keyScope(std::string_view key) {
  return static_cast<unsigned>(
      std::stoul(std::string(key.substr(key.rfind('#') + 1))));
}

Sema::MatchMovesGuard::MatchMovesGuard(Sema &s, ast::MatchStmt *node) : S(s) {
  S.MatchMoveStack.push_back({node, S.MovedVars, {}, true});
}

Sema::MatchMovesGuard::~MatchMovesGuard() {
  MatchMoves m = std::move(S.MatchMoveStack.back());
  S.MatchMoveStack.pop_back();
  // A match no arm of which takes the subject falls through as it came.
  if (!detail::matchIsExhaustive(m.Node)) {
    m.Arms.push_back(std::move(m.Entry));
    m.AllEnded = false;
  }
  S.joinMoves(m.Arms, "match", m.Node->getLocation());
  S.FlowEnded = m.AllEnded;
}

Sema::ArmMovesGuard::ArmMovesGuard(Sema &s) : S(s) {
  S.MovedVars = S.MatchMoveStack.back().Entry;
  S.FlowEnded = false;
}

Sema::ArmMovesGuard::~ArmMovesGuard() {
  MatchMoves &m = S.MatchMoveStack.back();
  if (S.FlowEnded)
    return;
  m.Arms.push_back(S.MovedVars);
  m.AllEnded = false;
}

void Sema::joinMoves(const std::vector<MovedMap> &paths, const char *what,
                     ast::SourceLocation loc) {
  if (paths.empty())
    return; // nothing after is reached
  MovedMap joined;
  for (const MovedMap &p : paths)
    for (const auto &[name, st] : p) {
      auto it = joined.find(name);
      if (it == joined.end())
        joined[name] = st;
      else if (st.Maybe && !it->second.Maybe)
        it->second = st;
      // A future awaited on one path and moved on another is spent on
      // both, and holds its value on the first only.
      else if (!st.Maybe && !it->second.Maybe &&
               (st.By == "await") != (it->second.By == "await"))
        it->second.By = "await-some";
    }
  for (auto &[name, st] : joined) {
    if (st.Maybe)
      continue;
    const bool onEveryPath =
        std::all_of(paths.begin(), paths.end(),
                    [&](const MovedMap &p) { return p.count(name) != 0; });
    if (!onEveryPath) {
      st.Maybe = true;
      st.By =
          (std::string(what) == "loop" ? "the loop"
                                       : "the '" + std::string(what) + "'") +
          " at " + at(loc);
    }
  }
  MovedVars = std::move(joined);
}

void Sema::beginLoopMoves(ast::SourceLocation loc) {
  LoopMoveStack.push_back({loc, LoopDepth + 1, MovedVars, {}, CurrentScope});
  FlowEnded = false;
}

void Sema::finishLoopMoves() {
  LoopMoves loop = std::move(LoopMoveStack.back());
  LoopMoveStack.pop_back();
  // The body's end is an iteration's end.
  if (!FlowEnded)
    checkLoopIteration(loop, loop.Loc);
  // After the loop: no iteration at all, the last one's end, or a `break`.
  std::vector<MovedMap> paths{loop.NoIteration ? std::move(*loop.NoIteration)
                                               : std::move(loop.Entry)};
  if (!FlowEnded)
    paths.push_back(MovedVars);
  for (MovedMap &b : loop.Breaks)
    paths.push_back(std::move(b));
  joinMoves(paths, "loop", loop.Loc);
  FlowEnded = false;
}

void Sema::checkLoopIteration(const LoopMoves &loop, ast::SourceLocation loc) {
  // The scopes the loop stands in: their variables are the enclosing
  // function's.  The body's own (its locals, an arm's or a lock block's
  // binding) are declared anew each iteration.
  std::set<unsigned> outer;
  for (const Scope *s = loop.Outer; s; s = s->Parent)
    outer.insert(s->Id);
  for (const auto &[key, st] : MovedVars) {
    if (loop.Entry.count(key))
      continue; // moved before the loop: reported at its use
    if (auto d = DeclLoopDepth.find(key);
        (d != DeclLoopDepth.end() && d->second >= loop.Depth) ||
        !outer.count(keyScope(key)))
      continue;
    if (!LoopMovesReported.insert(key + "@" + at(loop.Loc)).second)
      continue;
    const std::string name(keyName(key));
    // A future, which nothing assigns: one the loop's body declares is new
    // in each iteration.
    bool future = false;
    for (const Scope *s = loop.Outer; s; s = s->Parent)
      if (s->Id == keyScope(key)) {
        auto held = s->Locals.find(name);
        future = held != s->Locals.end() && held->second &&
                 ast::isa<ast::TaskType>(held->second);
        break;
      }
    std::string msg = "'";
    msg += name;
    msg += "' is ";
    if (future)
      msg += !st.Maybe && st.By.rfind("await", 0) == 0 ? "awaited"
             : st.Maybe                                ? "awaited or moved"
                                                       : "moved";
    else
      msg += st.By == "await" ? "awaited" : "moved";
    msg += " in the loop at ";
    msg += at(loop.Loc);
    msg += future ? ", and the next iteration finds it spent"
                  : " and not assigned again before the next iteration";
    if (at(loc) != at(loop.Loc)) {
      msg += " (the 'continue' at ";
      msg += at(loc);
      msg += ")";
    }
    if (future)
      msg += ": declare the future in the loop's body";
    error(st.At, msg);
  }
}

std::string Sema::lookedAtBy(const std::string &path) const {
  // Two places overlap when one is the other or a part of it; any two
  // elements of one array may be one.
  auto whole = [](std::string p) {
    if (const size_t at = p.find('['); at != std::string::npos)
      p.erase(at);
    return p;
  };
  auto within = [](const std::string &outer, const std::string &inner) {
    return inner.size() >= outer.size() &&
           inner.compare(0, outer.size(), outer) == 0 &&
           (inner.size() == outer.size() || inner[outer.size()] == '.');
  };
  const std::string written = whole(path);
  for (const Scope *s = CurrentScope; s; s = s->Parent)
    for (const auto &[binding, subject] : s->ViewSubjects) {
      if (!ast::holdsDeinit(
              const_cast<ast::Expr *>(subject)->getResolvedType()))
        continue;
      // The places the subject is in: its own, or the ones a call that
      // lent it borrowed (`pin(t).held` is in `t`).
      std::vector<std::string> reads;
      const_cast<Sema *>(this)->borrowedPaths(subject, reads);
      if (reads.empty() && placeRoot(subject))
        reads.push_back(placeText(subject));
      for (const std::string &r : reads) {
        const std::string read = whole(r);
        if (within(written, read) || within(read, written))
          return binding;
      }
    }
  return "";
}

bool Sema::checkNotLookedAt(const ast::Expr *place, const std::string &how,
                            ast::SourceLocation loc, const std::string *field) {
  if (!placeRoot(place))
    return true;
  std::string path = placeText(place);
  if (field)
    path += "." + *field;
  const std::string binding = lookedAtBy(path);
  if (binding.empty())
    return true;
  // A write of what the binding looks at would destroy the value it reads.
  error(loc, "'" + path + "' cannot be " + how + " here: 'match' binding '" +
                 binding +
                 "' reads a value of it that runs a '__deinit__' where it "
                 "is replaced, until its arm ends");
  return false;
}

bool Sema::checkNotReadByArm(const std::string &name, ast::SourceLocation loc) {
  if (!isViewBindingSubject(name))
    return true;
  error(loc, "'" + name +
                 "' is read by a 'match' binding until its arm ends; "
                 "it cannot be moved there");
  return false;
}

ast::Type *Sema::checkPartialMove(ast::UnaryExpr *node,
                                  ast::MemberAccessExpr *ma) {
  const ast::SourceLocation loc = node->getLocation();
  const std::string what = placeText(ma);
  // The root: an owned local or by-value parameter.
  const ast::Expr *e = ma;
  while (const auto *link = ast::dyn_cast<ast::MemberAccessExpr>(e))
    e = link->getReceiver();
  const auto *root = ast::dyn_cast<ast::Identifier>(e);
  // `mem::replace(x.f, v)` is offered only where it compiles as written: for
  // a field of the root itself (a longer path may cross a link nothing is
  // written through), and not of a `view fn`'s `self`.
  const std::string replace =
      ma->getReceiver() == e ? "; write 'mem::replace(" + what + ", v)'" : "";
  if (!root || root->getName() == names::kSelf) {
    const bool readOnly = CurrentClassCtx && CurrentClassCtx->ViewMethod;
    error(loc, "cannot move '" + what +
                   "': 'move' takes a variable, or a field of one it owns" +
                   (root && !readOnly ? replace : ""));
    return nullptr;
  }
  const std::string &name = root->getName();
  if (!checkNotReadByArm(name, loc))
    return nullptr;
  switch (varKind(name)) {
  case VarKind::Plain:
  case VarKind::Let:
    break;
  case VarKind::Inout:
    error(loc, "cannot move '" + what + "': '" + name +
                   "' is an 'edit' borrow, and what it names stays whole" +
                   replace);
    return nullptr;
  case VarKind::View:
  case VarKind::ViewLocal:
  case VarKind::ViewBinding:
    error(loc, "cannot move '" + what + "': '" + name +
                   "' is a 'view' borrow, which changes nothing");
    return nullptr;
  case VarKind::Weak:
  case VarKind::WeakView:
    error(loc, "cannot move '" + what + "': '" + name +
                   "' is a 'weak' reference, which owns nothing");
    return nullptr;
  default: // a capture
    error(loc, "cannot move '" + what + "': '" + name +
                   "' is not an owned variable of this function");
    return nullptr;
  }
  ast::Type *ty = resolveExprType(ma); // the root live, not moved, not lent
  if (!ty)
    return nullptr;
  // What a handle reaches, others reach too: they would find the field
  // empty.
  if (const ast::Qualifier rq = qualifierOf(root);
      rq.Form != ast::QualForm::Unique) {
    error(loc,
          "cannot move '" + what + "': '" + name + "' is a '" +
              qualifiedName(
                  rq, const_cast<ast::Identifier *>(root)->getResolvedType()) +
              "', which other references reach" +
              (rq.Mutable && rq.Form == ast::QualForm::Shared ? replace : ""));
    return nullptr;
  }
  // Every link a unique field: a `shared` one is an alias, a
  // `weak` one no owner.
  for (const ast::Expr *x = ma;
       const auto *link = ast::dyn_cast<ast::MemberAccessExpr>(x);
       x = link->getReceiver()) {
    const ast::Qualifier q = qualifierOf(link);
    const auto *ct = ast::dyn_cast<ast::ClassType>(
        ast::stripOptional(link->getReceiver()->getResolvedType()));
    if (ct && ct->isWeakField(link->getFieldName())) {
      error(loc, "cannot move '" + placeText(link) +
                     "': it is a 'weak' field, which owns nothing");
      return nullptr;
    }
    // A `__deinit__` runs on the whole object: one that may run on this
    // one would read the field after it left (#378).
    bool finalHelps = false;
    if (const std::string why =
            ct ? deinitOfObject(ct, &finalHelps) : std::string();
        !why.empty()) {
      error(loc, "cannot move '" + placeText(link) + "' out of '" +
                     placeText(link->getReceiver()) + "': " + why +
                     keepWholeAdvice(ct, finalHelps, placeText(link)));
      return nullptr;
    }
    // In a template's code, the part moved holding a type argument's
    // Copyable form (`value: T` with T = `shared view Node`, #368) moves as its
    // copy, as a Copyable value does, and stays: `move n.value` of a node of
    // a `LinkedList<shared view Node>`.  The links on the way are unique.
    if (q.Form != ast::QualForm::Unique && x == ma && inInstanceCode() &&
        q.FromArgument && isCopyablePart(link->getResolvedType(), q)) {
      node->setMoveIsCopy(true);
      continue;
    }
    // A result's value is in the field's form, and its errors are unique:
    // one that is not Copyable so (`shared view Node ! Status`) is a unique
    // part.
    const bool uniqueResult = x == ma &&
                              ast::isa<ast::FallibleType>(ast::stripOptional(
                                  link->getResolvedType())) &&
                              !isCopyablePart(link->getResolvedType(), q);
    if (q.Form != ast::QualForm::Unique && !uniqueResult) {
      error(loc, "cannot move '" + placeText(link) + "': it is '" +
                     qualifiedName(q, link->getResolvedType()) +
                     "', not a unique part of '" + name + "'");
      return nullptr;
    }
    // A struct's `__deinit__` runs on the whole value (#378).
    if (const auto *st = ast::dyn_cast<ast::StructType>(
            ast::stripOptional(link->getReceiver()->getResolvedType()));
        st && st->getDeinitMethod()) {
      error(loc, "cannot move '" + placeText(link) + "' out of '" +
                     placeText(link->getReceiver()) + "': a '" + st->getName() +
                     "' has a '__deinit__', which runs on the whole value; "
                     "write 'mem::replace(" +
                     placeText(link) + ", v)'");
      return nullptr;
    }
  }
  // A value moves out as a copy of its bytes, which takes over the
  // references among them; a Copyable one is the copy, so that generic code
  // writes `move x.f` for any type (#369).  `x` ends either way.
  if (std::string why = viewedBy(name); !why.empty()) {
    error(loc, why + "; it cannot be moved out of");
    return nullptr;
  }
  MovedVars[varKey(name)] = MovedState{loc, false, ""};
  return ty;
}

bool Sema::partLeavesTemporary(const ast::Expr *e) {
  if (!ast::isa<ast::MemberAccessExpr>(e) && !ast::isa<ast::SubscriptExpr>(e) &&
      !ast::isa<ast::TupleIndexExpr>(e))
    return false;
  if (isCopyPlace(e))
    return false;
  for (const ast::Expr *p = e;;) {
    // What a call lent stays where it is: a part of it is a look.
    if (borrowResultOf(p))
      return false;
    const ast::Expr *next = nullptr;
    if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(p))
      next = ma->getReceiver();
    else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(p))
      next = se->getArray();
    else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(p))
      next = ti->getTuple();
    if (!next)
      return true;
    p = next;
  }
}

bool Sema::noteLeavesTemporary(ast::Expr *subject, bool branch) {
  if (auto *te = ast::dyn_cast<ast::TernaryExpr>(subject)) {
    bool ok = true;
    for (ast::Expr *b : conditionalBranches(te))
      ok = noteLeavesTemporary(b, /*branch=*/true) && ok;
    return ok;
  }
  ast::Type *ty = subject->getResolvedType();
  if (!ast::holdsDeinit(ty))
    return true;
  if (partLeavesTemporary(subject)) {
    subject->setLeavesTemporary();
    return true;
  }
  // What a branch reads from a temporary that keeps it (an object others
  // may hold, the value a `view` result is in) is gone when the branch
  // ends.
  const bool part = ast::isa<ast::MemberAccessExpr>(subject) ||
                    ast::isa<ast::SubscriptExpr>(subject) ||
                    ast::isa<ast::TupleIndexExpr>(subject) ||
                    borrowResultOf(subject);
  std::vector<std::string> places;
  if (branch && part && !placeRoot(subject)) {
    borrowedPaths(subject, places);
    if (places.empty()) {
      error(subject->getLocation(),
            "a branch of a 'match' subject cannot read '" + placeText(subject) +
                "': it is in a temporary, which is destroyed before the "
                "arms run, and a '" +
                typeName(ty) +
                "' runs a '__deinit__' there; bind the temporary to a "
                "variable first");
      return false;
    }
  }
  return true;
}

std::string Sema::wholeSelfLent(const ast::Expr *e) const {
  const auto *self = e ? ast::dyn_cast<ast::Identifier>(e) : nullptr;
  if (!self || self->getName() != names::kSelf || !CurrentClassCtx ||
      !CurrentClassCtx->Struct || !CurrentClassCtx->Struct->getDeinitMethod())
    return "";
  return "a '" + CurrentClassCtx->Struct->getName() +
         "' has a '__deinit__', and what a method is called on stays the "
         "value it is (lend its fields)";
}

std::string Sema::keepWholeAdvice(const ast::ClassType *ct, bool finalHelps,
                                  const std::string &place) const {
  std::string advice = ", which runs on the whole object; ";
  if (finalHelps) {
    // An instance's class is its template's.
    auto info = ClassInstantiationInfo.find(const_cast<ast::ClassType *>(ct));
    advice += "declare '";
    advice += info != ClassInstantiationInfo.end()
                  ? info->second.Template->getName()
                  : ct->getName();
    advice += "' a 'final class', or ";
  }
  advice += "write 'mem::replace(";
  advice += place;
  advice += ", v)'";
  return advice;
}

std::string Sema::deinitOfObject(const ast::ClassType *ct,
                                 bool *finalHelps) const {
  if (finalHelps)
    *finalHelps = false;
  for (const ast::ClassType *c = ct; c; c = c->getSuperClass())
    if (c->getDeinitMethod())
      return c == ct ? "a '" + ct->getName() + "' has a '__deinit__'"
                     : "a '" + ct->getName() + "' runs the '__deinit__' of '" +
                           c->getName() + "'";
  // No class derives from a `final class` or from `Str`.
  if (ct->isFinal())
    return "";
  // The classes this module derives from it.  (One another module derives
  // is not known here: docs/language/16-memory.md, "Fields and elements".)
  if (!Unit)
    return "";
  auto declares = [&](const ast::ClassDecl *cd) {
    auto has = [](const std::vector<ast::FuncDecl *> &methods) {
      return std::any_of(methods.begin(), methods.end(),
                         [](const ast::FuncDecl *fn) {
                           return fn->getName() == names::kMethodDeinit;
                         });
    };
    bool own = has(cd->getMethods());
    if (auto impls = TemplateImpls.find(cd); impls != TemplateImpls.end())
      for (const ast::ImplDecl *im : impls->second)
        own = own || has(im->getMethods());
    return own;
  };
  const auto info =
      ClassInstantiationInfo.find(const_cast<ast::ClassType *>(ct));
  const ast::ClassDecl *ownTemplate =
      info != ClassInstantiationInfo.end() ? info->second.Template : nullptr;
  // An instance of a generic class is one of its superclasses' objects too,
  // whichever instances the program makes: of an instance of a generic
  // class on its chain (`class W<T> extn Base<T>` and a `Base<int>`), with
  // any arguments.
  for (const ast::ClassDecl *cd : Unit->getGenericClassDecls()) {
    if (cd == ownTemplate || !derivesFrom(cd, ct))
      continue;
    // A class between them with a `__deinit__`.
    std::string with;
    bool reached = false;
    const TemplateAncestry up = templateAncestry(cd);
    for (const ast::ClassDecl *t : up.Templates) {
      reached = t == ownTemplate;
      if (reached)
        break;
      if (with.empty() && declares(t))
        with = t->getName();
    }
    if (!reached && !up.ClassName.empty())
      for (const ast::ClassType *c = Ctx.lookupClassType(up.ClassName);
           c && c != ct; c = c->getSuperClass())
        if (with.empty() && c->getDeinitMethod())
          with = c->getName();
    if (declares(cd) || !with.empty())
      return "a '" + ct->getName() + "' may be a '" + cd->getName() +
             "', which runs the '__deinit__' of '" +
             (declares(cd) ? cd->getName() : with) + "'";
  }
  // An instance of the module's own generic class is the module's.
  bool own = ownTemplate && !foreignOrigin(ownTemplate);
  for (const ast::ClassDecl *cd : Unit->getClassDecls()) {
    const ast::ClassType *d = Ctx.lookupClassType(cd->getName());
    own = own || d == ct;
    const ast::ClassType *with = nullptr;
    for (const ast::ClassType *c = d; c && c != ct; c = c->getSuperClass()) {
      if (c->getDeinitMethod() && !with)
        with = c;
      if (c->getSuperClass() == ct && with)
        return "a '" + ct->getName() + "' may be a '" + d->getName() +
               "', which runs the '__deinit__' of '" + with->getName() + "'";
    }
  }
  // Only a program's main module knows every class derived from one of its
  // own (as for a virtual call in a `parallel for` body): another module
  // may derive one from any other class that is not `final`, with a
  // `__deinit__`.
  const auto &free = Unit->getFuncDecls();
  const bool program =
      !OpenWorld &&
      std::any_of(free.begin(), free.end(), [](const ast::FuncDecl *fn) {
        return fn->getName() == names::kMain;
      });
  if (own && program)
    return "";
  if (finalHelps)
    *finalHelps = own;
  return "a class another module derives from '" + ct->getName() +
         "' may declare a '__deinit__'";
}

bool Sema::checkMovable(const std::string &name, ast::SourceLocation loc,
                        const char *what) {
  const std::string head = std::string("cannot ") + what + " '" + name + "'";
  switch (varKind(name)) {
  case VarKind::Plain:
  case VarKind::Let:
  case VarKind::ForVar: // an integer: read as it is
    return true;
  // A borrow, whatever made it: a parameter, a local, a `match` arm's
  // binding, a `lock` block's.
  case VarKind::Inout:
    error(loc, head + ": it is an 'edit' borrow, and what it names stays "
                      "with its owner");
    return false;
  case VarKind::View:
  case VarKind::ViewLocal:
  case VarKind::ViewBinding:
    error(loc, head + ": it is a 'view' borrow, and what it names stays "
                      "with its owner");
    return false;
  case VarKind::Weak:
  case VarKind::WeakView:
    error(loc, head + ": a 'weak' variable holds no strong reference");
    return false;
  case VarKind::Captured:
  case VarKind::CapturedWeak:
    error(loc, head + ": the function captures it by copy");
    return false;
  }
  return true;
}

std::string Sema::tupleLeavesAdvice(const ast::TupleIndexExpr *ti) const {
  const ast::Expr *tuple = ti->getTuple();
  // A tuple reached through an array's element is no variable to move.
  for (const ast::Expr *e = tuple; e;) {
    if (ast::isa<ast::SubscriptExpr>(e))
      return "take the tuple out of its array by 'mem::replace'";
    if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e))
      e = ma->getReceiver();
    else if (const auto *in = ast::dyn_cast<ast::TupleIndexExpr>(e))
      e = in->getTuple();
    else
      break;
  }
  // (A `move`'s operand is checked before it is typed: a variable's tuple
  // is its declared one.)
  size_t arity = 2;
  const ast::Type *ty = const_cast<ast::Expr *>(tuple)->getResolvedType();
  if (const auto *id = ast::dyn_cast<ast::Identifier>(tuple);
      !ty && id && CurrentScope)
    ty = CurrentScope->lookup(id->getName());
  if (const auto *tt = ty ? ast::dyn_cast<ast::TupleType>(ty) : nullptr)
    arity = tt->getArity();
  std::string names;
  for (size_t i = 0; i < arity; ++i)
    names += (i ? ", " : "") + (arity <= 26
                                    ? std::string(1, static_cast<char>('a' + i))
                                    : "e" + std::to_string(i));
  return "destructure it ('" + names + " = move " + placeText(tuple) + ";')";
}

ast::Type *Sema::checkMove(ast::UnaryExpr *node) {
  // `move` leaves zeros behind: it writes what it moves from.
  if (!checkParallelWrite(node->getOperand(), nullptr, "moved",
                          node->getLocation()))
    return nullptr;
  // `move x.f` (the prototype): the field leaves, and x ends.
  if (auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(node->getOperand()))
    return checkPartialMove(node, ma);
  auto *id = ast::dyn_cast<ast::Identifier>(node->getOperand());
  if (id && !checkNotReadByArm(id->getName(), node->getLocation()))
    return nullptr;
  if (!id) {
    ast::Expr *operand = node->getOperand();
    // A borrowed element names what another owns (docs/language/09-arrays.md,
    // "Borrowed elements"); its array's or tuple's type says so.
    const ast::Identifier *root = placeRoot(operand);
    ast::Type *rootTy =
        root && CurrentScope ? CurrentScope->lookup(root->getName()) : nullptr;
    if (rootTy && ast::holdsBorrow(rootTy) &&
        (ast::isa<ast::SubscriptExpr>(operand) ||
         ast::isa<ast::TupleIndexExpr>(operand)) &&
        resolveExprType(operand))
      if (const ast::Expr *el = borrowedElementOf(operand)) {
        error(node->getLocation(),
              "cannot move '" + placeText(operand) + "': '" + placeText(el) +
                  "' is " +
                  (elementModeOf(el) == ast::ParamMode::View ? "a 'view'"
                                                             : "an 'edit'") +
                  " element, and what it names stays with its owner");
        return nullptr;
      }
    if (ast::isa<ast::SubscriptExpr>(operand)) {
      error(node->getLocation(),
            "cannot move '" + placeText(operand) +
                "': an element leaves by 'mem::replace' (or 'mem::take', "
                "where it is optional)");
      return nullptr;
    }
    // (A tuple's element is no `edit` place.)
    if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(operand)) {
      error(node->getLocation(),
            "cannot move '" + placeText(operand) +
                "': an element leaves its tuple only with the others; " +
                tupleLeavesAdvice(ti));
      return nullptr;
    }
    // A conditional moves a branch: write `move` in each (#368: as a whole
    // it moves neither).
    if (ast::isa<ast::TernaryExpr>(operand)) {
      error(node->getLocation(),
            "cannot move a conditional: write 'move' in each branch that "
            "names a variable");
      return nullptr;
    }
    // `move None` (#394): nothing holds a None for a move to take.
    if (ast::isa<ast::NoneLiteral>(operand)) {
      errorNoneAlone(node->getLocation(), "move");
      return nullptr;
    }
    // `move` before a temporary (a call, a constructor, a literal): it is
    // owned already, and nothing happens.  A borrowed result names storage
    // another owner holds, which a move would not take from it.
    ast::Type *ty = resolveExprType(operand);
    if (ty && (borrowResultOf(operand) || operand->isInoutResult())) {
      error(node->getLocation(),
            "cannot move '" + placeText(operand) +
                "': it is a borrow of storage its owner keeps; write "
                "'mem::replace' or 'mem::take' to take it from there");
      return nullptr;
    }
    return ty;
  }
  const std::string &name = id->getName();
  if (name == names::kSelf) {
    error(node->getLocation(),
          "cannot move 'self': a method borrows its receiver");
    return nullptr;
  }
  if (!checkMovable(name, node->getLocation(), "move"))
    return nullptr;
  ast::Type *ty = resolveExprType(id); // live, not moved, not lent edit
  if (!ty)
    return nullptr;
  // Its borrowed elements name what others own: they go where it goes,
  // passed on or copied, never moved.
  if (ast::holdsBorrow(ty)) {
    error(node->getLocation(),
          "cannot move '" + name + "': it has type '" + typeName(ty) +
              "', whose borrowed elements name what others own; pass it on "
              "as it is");
    return nullptr;
  }
  // A move is a write: not while a `view` local reads the variable.
  if (std::string why = viewedBy(name); !why.empty()) {
    error(node->getLocation(), why + "; it cannot be moved");
    return nullptr;
  }
  // A future is spent on every path: moved in an operand that runs on
  // some paths only, its task is left running, unawaited, on the others.
  if (ast::isa<ast::TaskType>(ty) && ConditionalOperand > 0) {
    error(node->getLocation(), "future '" + name +
                                   "' would be moved on some paths only: "
                                   "move it before the condition");
    MovedVars[varKey(name)] = MovedState{node->getLocation(), false, ""};
    return nullptr;
  }
  // (A move in a loop of a variable declared outside it is checked at the
  // iteration's end: checkLoopIteration.)
  MovedVars[varKey(name)] = MovedState{node->getLocation(), false, ""};
  return ty;
}

bool Sema::checkNotMoved(const std::string &name, ast::SourceLocation loc,
                         const ast::ASTNode *node, const Scope *owner) {
  std::string key = owner ? varKey(owner, name) : varKey(name);
  auto moved = MovedVars.find(key);
  // Typed before an operand that runs before it, a use is decided in the
  // order they run (MovesInRunOrder).  (A use in a lambda's body, or in a
  // generic instance checked on the way, is one of that body's.)
  CheckedUses *const record =
      RecordedUses && RecordedUses->Body == FunctionScope ? RecordedUses
                                                          : nullptr;
  // A future its `await` made its value is no variable moved.
  if (moved == MovedVars.end() || holdsAwaitedValue(moved->second)) {
    if (record)
      record->Uses.push_back({std::move(key), name, loc, node, std::nullopt});
    return true;
  }
  // After a move made since such operands began to be typed, the use is an
  // error all the same, but which move it runs after is known only once
  // what runs before them is typed.
  if (record && !record->Root->count(key)) {
    record->Uses.push_back({std::move(key), name, loc, node, moved->second});
    return false;
  }
  reportMoved(name, moved->second, loc);
  return false;
}

bool Sema::checkNotAwaited(const std::string &name, ast::SourceLocation loc,
                           const ast::ASTNode *node) {
  std::string key = varKey(name);
  auto moved = MovedVars.find(key);
  const bool awaited =
      moved != MovedVars.end() && holdsAwaitedValue(moved->second);
  // As checkNotMoved decides a use, typed before an operand that runs
  // before it.
  CheckedUses *const record =
      RecordedUses && RecordedUses->Body == FunctionScope ? RecordedUses
                                                          : nullptr;
  if (record && (!awaited || !record->Root->count(key))) {
    std::optional<MovedState> after;
    if (awaited)
      after = moved->second;
    record->Uses.push_back(
        {std::move(key), name, loc, node, std::move(after), /*Awaits=*/true});
    return !awaited;
  }
  if (!awaited)
    return true;
  reportMoved(name, moved->second, loc);
  return false;
}

void Sema::reportMoved(const std::string &name, const MovedState &st,
                       ast::SourceLocation loc) {
  // A future: its value is there once every path awaits it.
  if (const ast::Type *held = CurrentScope->lookup(name);
      held && ast::isa<ast::TaskType>(held)) {
    if (holdsAwaitedValue(st)) {
      ast::Type *value = ast::cast<ast::TaskType>(held)->getInnerType();
      if (auto *qt = ast::dyn_cast<ast::QualifiedType>(value))
        value = qt->getInnerType();
      error(loc, "'" + name + "' was awaited at " + at(st.At) +
                     ": it is its value now, a '" + typeName(value) +
                     "', which is read as '" + name + "'");
      return;
    }
    if (st.By == "await-out") {
      error(loc, "'" + name + "' gave its value on at its 'await' (" +
                     at(st.At) +
                     "), as a move: await it in a statement of its own "
                     "('await " +
                     name + ";') to keep the value in '" + name + "'");
      return;
    }
    if (st.By == "await-some") {
      error(loc, "'" + name +
                     "' is awaited on some paths and moved on others "
                     "(at " +
                     at(st.At) + "): its value is there on some paths only");
      return;
    }
    if (st.Maybe) {
      error(loc, "'" + name + "' is spent on some paths only (by " + st.By +
                     "): it is a future on the others; await it on every "
                     "path before reading it");
      return;
    }
  }
  if (st.Maybe)
    error(loc, "'" + name + "' may have been moved (by " + st.By + ", at " +
                   at(st.At) + "); it cannot be used after a move");
  else
    error(loc, "'" + name + "' was moved at " + at(st.At) +
                   "; it cannot be used after the move");
}

Sema::MovesInRunOrder::MovesInRunOrder(Sema &s, const ast::Expr *first)
    : S(s), Before(s.MovedVars), Outer(s.RecordedUses),
      Errors(s.Diags.getErrorCount()) {
  Record.Body = S.FunctionScope;
  Record.Root = Outer && Outer->Body == Record.Body ? Outer->Root : &Before;
  S.RecordedUses = &Record;
  // What the first operand's `move`s end (`move x`, `move x.f`) has ended
  // when the second runs: the second is typed with them made, so that a
  // use there fails as one after a move does, its type unknown.  The first
  // makes them when it is typed, or says why it cannot.
  for (const ast::UnaryExpr *mv : detail::movesIn(first)) {
    const ast::Expr *e = mv->getOperand();
    while (const auto *link = ast::dyn_cast<ast::MemberAccessExpr>(e))
      e = link->getReceiver();
    const auto *root = ast::dyn_cast<ast::Identifier>(e);
    if (!root || root->getName() == names::kSelf)
      continue;
    std::string key = S.varKey(root->getName());
    if (S.MovedVars
            .try_emplace(key, MovedState{mv->getLocation(), false, "", true})
            .second)
      Predicted.push_back(std::move(key));
  }
}

Sema::MovesInRunOrder::~MovesInRunOrder() {
  if (S.RecordedUses == &Record)
    S.RecordedUses = Outer;
}

void Sema::MovesInRunOrder::typedSecond() {
  S.RecordedUses = Outer;
  Second = std::exchange(S.MovedVars, Before);
  for (const std::string &key : Predicted)
    if (auto it = Second.find(key); it != Second.end() && it->second.Predicted)
      Second.erase(it);
}

void Sema::MovesInRunOrder::finish() {
  // MovedVars holds what the first operand moved: a use in the second of
  // a variable it moved runs after that move, whatever the second did
  // with the variable before (a move of it there is a use after the
  // first's).  A pair typed out of order that this one is in decides in
  // its turn, as its first operand runs before this one; the outermost
  // reports, once a use however often its expression was typed (a generic
  // call types an argument that gives an `atomic` place's handle again).
  const bool inner = Outer && Outer->Body == Record.Body;
  // A `move` the first operand did not make was refused, with an error of
  // its own (or the operand stopped at an error before it).
  const bool refused = S.Diags.getErrorCount() != Errors;
  // A use is told from another by its node and its variable, not by where
  // it is: a frontend may give the nodes of a line one location
  // (docs/plugins/ast-format.md), and each of those uses is its own error,
  // while one node typed twice is one use however often it was typed.
  std::vector<std::pair<const ast::ASTNode *, std::string_view>> reported;
  for (CheckedUse &use : Record.Uses) {
    if (!Before.count(use.Key))
      if (auto moved = S.MovedVars.find(use.Key);
          moved != S.MovedVars.end() &&
          (!holdsAwaitedValue(moved->second) || use.Awaits))
        use.After = moved->second;
    if (inner) {
      Outer->Uses.push_back(std::move(use));
      continue;
    }
    const std::pair<const ast::ASTNode *, std::string_view> which{use.Node,
                                                                  use.Key};
    if (!use.After || (use.After->Predicted && refused) ||
        std::find(reported.begin(), reported.end(), which) != reported.end())
      continue;
    S.reportMoved(use.Name, *use.After, use.Loc);
    reported.push_back(which);
  }
  // What the second moved stays moved; of a variable both move, the
  // first's move is kept (the second's was a use after it).
  for (auto &[key, st] : Second)
    if (!Before.count(key))
      S.MovedVars.try_emplace(key, std::move(st));
}

void Sema::checkTasksAwaited(const Scope *s, const char *exit,
                             ast::SourceLocation loc) {
  for (const auto &[name, ty] : s->Locals) {
    if (!ty || !ast::isa<ast::TaskType>(ty))
      continue;
    auto moved = MovedVars.find(varKey(s, name));
    if (moved != MovedVars.end() && !moved->second.Maybe)
      continue;
    auto decl = TaskLocals.find(varKey(s, name));
    const ast::SourceLocation where = exit                       ? loc
                                      : decl != TaskLocals.end() ? decl->second
                                                                 : loc;
    // A `try` leaves only when what it covers fails
    // (docs/language/20-errors.md).
    const std::string when = exit ? std::string(" before this '") + exit + "'" +
                                        (std::string_view(exit) == "try"
                                             ? ", which may pass an error up"
                                             : "")
                                  : "";
    if (moved == MovedVars.end())
      error(where, "future '" + name + "' is " +
                       (exit ? "not awaited" + when : "never awaited") +
                       ": every path awaits a future (or moves it) before "
                       "its scope ends");
    else
      error(where, "future '" + name + "' is not awaited on every path" +
                       (exit ? when : " before its scope ends") +
                       ": it is spent on some paths only (by " +
                       moved->second.By + ", at " + at(moved->second.At) +
                       "); every path awaits it, or moves it");
  }
}

void Sema::checkTasksAwaitedUpTo(const Scope *stop, const char *exit,
                                 ast::SourceLocation loc) {
  for (const Scope *s = CurrentScope; s && s != stop; s = s->Parent)
    checkTasksAwaited(s, exit, loc);
}

bool Sema::tasksPendingUpTo(const Scope *stop) {
  for (const Scope *s = CurrentScope; s && s != stop; s = s->Parent)
    for (const auto &[name, ty] : s->Locals) {
      if (!ty || !ast::isa<ast::TaskType>(ty))
        continue;
      auto moved = MovedVars.find(varKey(s, name));
      if (moved == MovedVars.end() || moved->second.Maybe)
        return true;
    }
  return false;
}

// -- Qualifiers on places (docs/design/concurrency.md, "The qualifiers")

ast::Qualifier Sema::qualifierOfVar(std::string_view name) const {
  for (const Scope *s = CurrentScope; s; s = s->Parent)
    if (const ast::Qualifier *q = s->formHere(name))
      return *q;
  return {};
}

ast::Qualifier Sema::qualifierOf(const ast::Expr *e) {
  if (!e)
    return {};
  // A conditional is held as both its branches are: a unique one joins a
  // `shared` one's form (it converts into it); two writable unique ones
  // are writable.  Branches of two other forms are each checked as they
  // flow (checkQualifiedFlow).
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(e)) {
    ast::Qualifier t = qualifierOf(te->getTrueExpr());
    const ast::Qualifier f = qualifierOf(te->getFalseExpr());
    if (t.Form == ast::QualForm::Unique && f.Form == ast::QualForm::Unique) {
      t.Mutable = t.Mutable && f.Mutable;
      return t;
    }
    if (t.Form == ast::QualForm::Unique)
      return f;
    return t;
  }
  // `try e` gives e's value, in the form e's place (or its call's result)
  // keeps for it: the success of a `shared view Node ! E` is a `shared view
  // Node`.
  if (const auto *te = ast::dyn_cast<ast::TryExpr>(e))
    return qualifierOf(te->getOperand());
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(e)) {
    if (u->getOpcode() == ast::UnaryOpcode::Move)
      return qualifierOf(u->getOperand());
    // `await` hands on a unique result's form (taskOf): the call's,
    // awaited where it is written.
    if (u->getOpcode() == ast::UnaryOpcode::Await)
      if (const ast::Type *opTy =
              const_cast<ast::Expr *>(u->getOperand())->getResolvedType();
          opTy && ast::isa<ast::TaskType>(opTy)) {
        if (const auto *ce = ast::dyn_cast<ast::CallExpr>(u->getOperand())) {
          if (!ce->calleeIsValue())
            if (const FunctionSig *sig = lookupFunction(ce->getCalleeName()))
              return sig->ResultQual;
        } else if (ast::isa<ast::MethodCallExpr>(u->getOperand())) {
          return qualifierOf(u->getOperand());
        }
      }
    return ast::Qualifier{};
  }
  if (const auto *id = ast::dyn_cast<ast::Identifier>(e))
    return id->isFunctionRef() ? ast::Qualifier{}
                               : qualifierOfVar(id->getName());
  if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    const ast::Qualifier recv = qualifierOf(ma->getReceiver());
    ast::Type *rt = ast::stripOptional(
        const_cast<ast::Expr *>(ma->getReceiver())->getResolvedType());
    ast::Qualifier q;
    bool recvMutable = recv.Mutable;
    if (const auto *ct = ast::dyn_cast<ast::ClassType>(rt)) {
      q = ct->findFieldQualifier(ma->getFieldName());
    } else if (const auto *st = ast::dyn_cast<ast::StructType>(rt)) {
      q = st->findFieldQualifier(ma->getFieldName());
      // A struct is a value: the objects it holds follow the variable
      // that holds it (its `let`), or the object it is part of.
      recvMutable = valueRootWritable(ma->getReceiver());
    }
    // A unique field follows its root: written under a writable receiver,
    // immutable under an immutable one.  A `shared` field is the object's
    // own form, kept through any root (`shared` is written through
    // every alias); a cell and a frozen field are what they are.
    if (q.Form == ast::QualForm::Unique)
      q.Mutable = recvMutable;
    return q;
  }
  if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    // An element declared `shared` (#368) is that object's form through
    // any root, as a `shared` field is.
    const ast::Type *arr = se->getArray()->getResolvedType();
    ast::Qualifier part;
    if (const auto *ft =
            arr ? ast::dyn_cast<ast::FixedArrayType>(arr) : nullptr)
      part = ft->getElemQual();
    else if (const auto *st =
                 arr ? ast::dyn_cast<ast::SliceType>(arr) : nullptr)
      part = st->getElemQual();
    if (!part.isUnique()) {
      // A type argument's form, in a template's code (an element of a
      // `[T]` with T = `shared view Node`).
      part.FromArgument = isArgumentForm(
          part, const_cast<ast::SubscriptExpr *>(se)->getResolvedType());
      return part;
    }
    // An element of a fixed-size array (a value) follows the variable that
    // holds the array; a slice's its array's writability (`edit [T]`).
    ast::Qualifier q = qualifierOf(se->getArray());
    if (q.Form == ast::QualForm::Unique)
      q.Mutable = valueRootWritable(se->getArray());
    return q;
  }
  if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
    const ast::Type *tup = ti->getTuple()->getResolvedType();
    if (const auto *tt = tup ? ast::dyn_cast<ast::TupleType>(tup) : nullptr;
        tt && !tt->getElemQual(ti->getIndex()).isUnique()) {
      ast::Qualifier part = tt->getElemQual(ti->getIndex());
      part.FromArgument =
          isArgumentForm(part, tt->getElementType(ti->getIndex()));
      return part;
    }
    ast::Qualifier q = qualifierOf(ti->getTuple());
    if (q.Form == ast::QualForm::Unique)
      q.Mutable = valueRootWritable(ti->getTuple());
    return q;
  }
  // A call through a function value: its type's result (#368).
  if (auto it = ValueCallResultQuals.find(e); it != ValueCallResultQuals.end())
    return it->second;
  if (const auto *ce = ast::dyn_cast<ast::CallExpr>(e)) {
    if (ce->calleeIsValue())
      return {};
    // A task has no form until it is awaited.
    if (ce->getResolvedType() &&
        ast::isa<ast::TaskType>(
            const_cast<ast::CallExpr *>(ce)->getResolvedType()))
      return {};
    if (const FunctionSig *sig = lookupFunction(ce->getCalleeName()))
      return sig->ResultQual;
    return {};
  }
  if (const auto *mc = ast::dyn_cast<ast::MethodCallExpr>(e)) {
    // A Copyable reference's clone is the copy: the same object, held as
    // the receiver is.
    if (mc->cloneInForm())
      return qualifierOf(mc->getReceiver());
    ast::Type *rt = ast::stripOptional(
        const_cast<ast::Expr *>(mc->getReceiver())->getResolvedType());
    if (const auto *ct = ast::dyn_cast<ast::ClassType>(rt))
      if (const ast::MethodDecl *m = ct->findMethod(mc->getMethodName()))
        return m->getResultQual();
    // A struct's method too (`mem::Buffer<shared view Node>`'s `pop`).
    if (const auto *st = ast::dyn_cast<ast::StructType>(rt))
      if (const ast::MethodDecl *m = st->findMethod(mc->getMethodName()))
        return m->getResultQual();
    return {};
  }
  return {};
}

std::string Sema::qualifiedName(ast::Qualifier q, ast::Type *ty) {
  std::string s = q.spelling();
  if (!s.empty() && ty)
    s += ' ';
  return s + (ty ? typeName(ty) : std::string());
}

std::string Sema::functionValueQualifierError(ast::Qualifier q,
                                              const std::string &type) {
  return std::string("a function value takes no qualifier ('") + q.spelling() +
         " " + type + "'): it is Copyable, and its copies share its closure";
}

bool Sema::checkQualifierApplies(ast::Qualifier q, ast::Type *inner,
                                 ast::SourceLocation loc, bool isValue) {
  const std::string why =
      qualifierRefusal(q, inner, isValue, ResolvingWeakDecl, this);
  if (why.empty())
    return true;
  error(loc, why);
  return false;
}

std::string Sema::qualifierRefusal(ast::Qualifier q, ast::Type *inner,
                                   bool isValue, bool weakDecl,
                                   const Sema *code) {
  if (q.isUnique() || !inner)
    return {};
  // A result's qualifier is its value's: `shared view Node ! E` keeps `shared`
  // in the slot and the result holds `Node` (resolveFallibleAnnotation).  So a
  // qualifier over a result, as a type argument gives it (`T` with T =
  // `shared view Node ! E`), applies where it applies to the value.
  if (const auto *ft = ast::dyn_cast<ast::FallibleType>(inner)) {
    const auto *bt = ast::dyn_cast<ast::BuiltinType>(ft->getSuccessType());
    if (!bt || bt->getTypeKind() != ast::BuiltinType::Void)
      return qualifierRefusal(q, ft->getSuccessType(), false, weakDecl, code);
  }
  // An array is a value, its elements' form in its brackets.
  if (std::string why = arrayQualifierRefusal(q, inner); !why.empty())
    return why;
  // A future is its one owner's, which awaits it, as the parser says of a
  // written one (`shared view future int`).
  if (ast::isa<ast::TaskType>(inner))
    return std::string("a future takes no qualifier: '") + q.spelling() +
           " future' is not a form, as a future has one owner, which awaits "
           "it";
  // A struct, a tuple or an array is a value wherever it is, whatever it
  // holds: it takes no qualifier.  One to share, or to freeze for every
  // thread, goes in a `mem::Box<T>`, an object (`atomic
  // mem::Box<Buffer<float>>`).
  const bool ref =
      !isValue && (ast::isRefType(inner) || ast::isa<ast::AtomicType>(inner));
  // A weak declaration's form is its parser's: what it may name is
  // checkWeakType's to say.
  if (weakDecl && q.Form == ast::QualForm::Shared && !ref)
    return {};
  // A function value is one kind of value: its closure, when it has one,
  // is shared by its copies, and nothing changes it.
  if (ast::isFunctionValue(inner))
    return functionValueQualifierError(q, typeName(inner));
  const std::string boxed = "mem::Box<" +
                            (code ? code->adviceName(typeName(inner))
                                  : plainAdviceName(typeName(inner))) +
                            ">";
  const std::string value =
      "'" + typeName(inner) + "' is a value" +
      (!sharesStorage(inner)
           ? ""
           : ": box it ('" + boxed + "') to share what it holds");
  // A tagged union is no cell's contents, as an enum without fields is: a
  // cell holds one number, and a variant's fields are more than its tag.
  // (`atomic Shape?` is the optional of a cell.)
  if (q.Form == ast::QualForm::Atomic) {
    ast::Type *contents = ast::stripOptional(inner);
    if (const auto *et = ast::dyn_cast<ast::EnumType>(contents);
        et && et->hasPayloads())
      for (size_t i = 0; i < et->getNumVariants(); ++i)
        if (et->getPayload(i))
          return notAtomicContentsError(typeName(contents), false) +
                 ": its variant '" + *et->getVariants()[i] + "' has fields";
  }
  switch (q.Form) {
  case ast::QualForm::Unique: // the bare type, reported above
    return {};
  // `atomic` over a number is the cell, and never reaches here
  // (resolveAtomicAnnotation); over anything else it names a reference, as
  // `shared` does.
  case ast::QualForm::Shared:
  case ast::QualForm::Atomic:
    if (!ref)
      return std::string("'") + q.spelling() + "' qualifies a reference; " +
             value;
    return {};
  case ast::QualForm::Mutex:
    // A lock guards an object.  A number is shared as a cell, which its
    // atomic operations change; any other value is locked in a box.
    if (isValue || !ast::isRefType(inner)) {
      const std::string name = typeName(inner);
      return std::string("'") + q.spelling() + "' holds an object, not '" +
             name + "': " +
             (isAtomicContents(inner) ? "share it as 'atomic " + name + "'"
                                      : "lock a '" + boxed + "'");
    }
    return {};
  }
  return {};
}

bool Sema::isArgumentForm(ast::Qualifier q, ast::Type *ty) const {
  if (!CurrentInstanceArgs || !ty || q.isUnique() ||
      !(q.isSharedForm() || q.Form == ast::QualForm::Mutex))
    return false;
  for (const ast::Type *a : *CurrentInstanceArgs)
    if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(a);
        qt && qt->getQualifier() == q && qt->getInnerType() == ty)
      return true;
  return false;
}

bool Sema::joinQualifiers(ast::Qualifier outer, ast::Qualifier inner,
                          ast::Qualifier &out) {
  // docs/design/concurrency.md, "Generics and Copyable": a qualifier
  // written on `T` joins T's own, as `T?` joins T's None.  A bare `T` is the
  // argument's own form, and a unique argument takes the qualifier written
  // on it; two forms are two qualifiers, which no type takes.
  if (outer.isUnique() || outer == inner) {
    out = inner;
    return true;
  }
  if (inner.isUnique()) {
    out = outer;
    return true;
  }
  return false;
}

bool Sema::checkPartQualifier(ast::Qualifier q, PartKind kind,
                              ast::SourceLocation loc) {
  const std::string why = partQualifierRefusal(q, kind);
  if (why.empty())
    return true;
  error(loc, why);
  return false;
}

std::string Sema::partQualifierRefusal(ast::Qualifier q, PartKind kind) {
  if (q.isUnique())
    return {};
  const std::string spelled = std::string("'") + q.spelling() + "'";
  switch (kind) {
  case PartKind::TypeArgument:
    // A template's code reaches its `T` as it is: a cell's contents are
    // reached in a `lock` block, which it does not know.
    if (q.Form == ast::QualForm::Mutex)
      return spelled + " cannot qualify a type argument yet: a cell's contents "
                       "are reached in a 'lock' block, which a template's code "
                       "does not write";
    return {};
  case PartKind::ArrayElement:
  case PartKind::TupleElement:
  case PartKind::FunctionPart:
  case PartKind::Whole:
    return {}; // the declaration's (qualifierRefusal)
  }
  return {};
}

bool Sema::isOwnedBinder(const ast::Expr *e) {
  const auto *id = e ? ast::dyn_cast<ast::Identifier>(e) : nullptr;
  if (!id || id->isFunctionRef() || id->getName() == names::kSelf ||
      !CurrentScope || !CurrentScope->findOwner(id->getName()))
    return false;
  const VarKind k = varKind(id->getName());
  return k == VarKind::Plain || k == VarKind::Let;
}

std::vector<ast::Expr *> Sema::conditionalBranches(const ast::Expr *e) {
  std::vector<ast::Expr *> out;
  std::function<void(const ast::Expr *)> walk = [&](const ast::Expr *b) {
    if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(b)) {
      walk(te->getTrueExpr());
      walk(te->getFalseExpr());
    } else {
      out.push_back(const_cast<ast::Expr *>(b));
    }
  };
  walk(e);
  return out;
}

bool Sema::checkQualifiedFlow(ast::Qualifier dst, ast::Expr *src,
                              const std::string &what, ast::SourceLocation loc,
                              bool implicitMove, bool materialize,
                              bool stored) {
  // A conditional's value is one of its branches: each flows as it would
  // alone; the conditional is what becomes a cell or a frozen object.
  if (auto *te = src ? ast::dyn_cast<ast::TernaryExpr>(src) : nullptr) {
    bool ok = true;
    BranchWalk walk(*this);
    for (ast::Expr *b : conditionalBranches(te))
      ok = checkQualifiedFlow(dst, b, what, loc, implicitMove,
                              /*materialize=*/false, stored) &&
           ok;
    // Made a cell or frozen as a whole, so its branches are both new values
    // or both of the form: a cell beside a new object would be one, or two.
    // Every branch, through nested conditionals; a None is neither.
    bool anyNew = false, anyForm = false;
    std::function<void(const ast::Expr *)> branches = [&](const ast::Expr *b) {
      if (const auto *nt = ast::dyn_cast<ast::TernaryExpr>(b)) {
        branches(nt->getTrueExpr());
        branches(nt->getFalseExpr());
      } else if (!ast::isa<ast::NoneLiteral>(b)) {
        (qualifierOf(b).Form == ast::QualForm::Unique ? anyNew : anyForm) =
            true;
      }
    };
    branches(te);
    if (ok && materialize &&
        (dst.Form == ast::QualForm::Mutex ||
         dst.Form == ast::QualForm::Atomic) &&
        anyNew && anyForm) {
      error(loc, "a conditional flowing into " + what + " (" +
                     qualifiedName(dst, src->getResolvedType()) +
                     ") has a branch of that form and a new value: make the "
                     "new value '" +
                     dst.spelling() + "' first, so both branches are");
      return false;
    }
    if (ok && materialize)
      materializeFlow(dst, src, loc);
    return ok;
  }
  ast::Type *ty = src ? src->getResolvedType() : nullptr;
  // A result's value is a reference when its innermost success is one: its
  // place keeps that reference's form (`shared` of `shared view Node ! E`,
  // resolveFallibleAnnotation), so it converts as the reference does, and
  // is named as it.
  ast::Type *const held = ast::resultReference(ty);
  // A value (a function value too) copies: the forms are of references,
  // so it skips the conversions below, but not the copy rule, which sees
  // the unique references it holds.
  const bool value = ty && !ast::isa<ast::PoisonType>(ty) &&
                     !ast::isRefType(ast::stripOptional(ty)) &&
                     !ast::isa<ast::AtomicType>(ty) &&
                     !ast::isa<ast::TaskType>(ty) && !held;
  // A future read from a variable into an owning slot (a result,
  // another variable) leaves with it: the variable is spent, as by
  // `await` (the prototype's typestate, checkTasksAwaited).
  if (ty && ast::isa<ast::TaskType>(ty))
    if (const auto *id = ast::dyn_cast<ast::Identifier>(src);
        id && !id->isFunctionRef() && CurrentScope &&
        CurrentScope->findOwner(id->getName()))
      MovedVars[varKey(id->getName())] =
          MovedState{src->getLocation(), false, "its use as a value"};
  // (What an `edit` element names is copied under the copy rule.)
  if (!ty || (!sharesStorage(ty) && !ast::holdsEditElement(ty)) ||
      ast::isa<ast::PoisonType>(ty))
    return true; // a value is copied
  if (ast::isa<ast::NoneLiteral>(src))
    return true;
  const ast::Expr *inner = src;
  bool moved = implicitMove && isOwnedBinder(src);
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(src);
      u && u->getOpcode() == ast::UnaryOpcode::Move) {
    moved = true;
    inner = u->getOperand();
  }
  const bool place = isCopyPlace(inner);
  const ast::Qualifier sq = qualifierOf(src);
  // The conversions: a unique reference flows into any form, and becomes a
  // `mutex` cell only by `move` (or as a temporary, which nobody else
  // holds), since a cell is reached in a `lock` block and the name it was
  // read from reaches it outside one; a `shared` reference, a frozen object
  // and a cell convert only as they are.  (A unique reference read from a
  // place and not moved is the copy rule's: it has one owner, whatever the
  // slot it flows into.)
  bool ok = value || sq == dst;
  if (!ok && sq.Form == ast::QualForm::Unique)
    ok = dst.Form != ast::QualForm::Mutex || moved || !place;
  if (!ok) {
    // The slot by its form: its type may be wider than the value's (an
    // `Obj`, a superclass).
    // (A `mutex` form is a cell's.)
    auto noun = [](const ast::Qualifier &q) {
      return q.Form == ast::QualForm::Mutex ? "' cell" : "' reference";
    };
    const std::string slot =
        dst.isUnique() ? std::string("a unique reference")
                       : std::string("a '") + dst.spelling() + noun(dst);
    error(loc, "cannot store a '" + qualifiedName(sq, held ? held : ty) +
                   "' in " + what + ", " + slot + ": " +
                   (sq.Form != ast::QualForm::Unique
                        ? std::string("a '") + sq.spelling() + noun(sq) +
                              " is stored only as '" + sq.spelling() + "'"
                        : std::string("a reference becomes a 'mutex' only by "
                                      "'move'")));
    return false;
  }
  if (materialize && !value && !materializeFlow(dst, src, loc))
    return false;
  // A string literal is one static object for every evaluation (#363),
  // which nothing can tell from a string of its own while it is where no
  // string is changed in place: on its way through an expression, into a
  // parameter or out of a result.  Where it comes to rest it is made a
  // string of its own (the lowering: PaykanString_owned; a literal is
  // simply a new string), because that storage is one `concat` can reach:
  //  - a unique place (@p stored), a variable, a field, an element or a
  //    payload: written through its owner, so appended to and lent `edit`;
  //  - any shared form, `shared`, `shared`, `atomic`, a cell:
  //    several names hold it, a change shows through all of them, and a
  //    `weak` reference sees it go.
  // So a read of such a place always names the string a later change is
  // made to.  A `Str` held as an `Obj` is one still: a `match` gives it
  // back.
  if (!value && sq.Form == ast::QualForm::Unique &&
      ast::mayBeStringLiteral(ty, Ctx.getStrTy(), Ctx.getObjTy()) &&
      (stored || dst.Form != ast::QualForm::Unique))
    src->setUnshared();
  return checkCopyRule(src, loc, implicitMove);
}

bool Sema::materializeFlow(ast::Qualifier dst, ast::Expr *src,
                           ast::SourceLocation loc) {
  // A unique value that becomes a cell, or a frozen object,
  // is made into one at this use: the send check runs on what it holds.
  const ast::Qualifier sq = qualifierOf(src);
  if (sq.Form != ast::QualForm::Unique || dst.Form == ast::QualForm::Unique ||
      dst.Form == ast::QualForm::Shared)
    return true;
  const ast::Expr *inner = src;
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(src);
      u && u->getOpcode() == ast::UnaryOpcode::Move)
    inner = u->getOperand();
  ast::Type *ty = src->getResolvedType();
  // A result's value is what is made (its error stays unique): the
  // lowering makes the cell, or freezes the object, in its success.
  ast::Type *const held = ast::resultReference(ty);
  if (std::string why =
          unsent(held ? held : ty, sq, loc,
                 std::string("to make it '") + dst.spelling() + "'");
      !why.empty()) {
    error(loc, "cannot make '" + placeText(inner) + "' (a '" +
                   qualifiedName(sq, ty) + "') '" + dst.spelling() +
                   "': " + why);
    return false;
  }
  src->setMaterialize(dst.Form);
  return true;
}

void Sema::unshareTemporary(ast::Expr *e) {
  if (ast::isa<ast::TernaryExpr>(e)) {
    for (ast::Expr *b : conditionalBranches(e))
      unshareTemporary(b);
    return;
  }
  if (!isCopyPlace(e))
    e->setUnshared();
}

bool Sema::isCopyPlace(const ast::Expr *e) {
  if (!e)
    return false;
  // An `edit` result, or a part of one, names the storage it borrows
  // (#368): what it holds stays there, so a copy of it is another owner.
  // (A `view` result cannot be stored at all: checkViewNotStored.)
  if (const BorrowResult *r = borrowResultOf(e);
      r && r->Mode == ast::ParamMode::Inout)
    return true;
  // A part of a conditional is a part of one of its branches.
  if (const ast::Expr *base = placeBase(e);
      base != e && ast::isa<ast::TernaryExpr>(base)) {
    for (const ast::Expr *b : conditionalBranches(base))
      if (isCopyPlace(b) || borrowResultOf(b))
        return true;
    return false;
  }
  // A named function is no place: naming it makes a new function value.
  if (const auto *id = ast::dyn_cast<ast::Identifier>(e))
    return !id->isFunctionRef();
  if (!ast::isa<ast::MemberAccessExpr>(e) && !ast::isa<ast::SubscriptExpr>(e) &&
      !ast::isa<ast::TupleIndexExpr>(e))
    return false;
  if (placeRoot(e))
    return true;
  // A part of a temporary (`make().a`) is no place either: the temporary
  // ends with the statement, so its part leaves it.  Past a handle
  // (`id(h).n`) it stays where it is: others reach it.
  for (const ast::Expr *p = e;;) {
    const ast::Expr *next = nullptr;
    if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(p))
      next = ma->getReceiver();
    else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(p))
      next = se->getArray();
    else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(p))
      next = ti->getTuple();
    if (!next)
      return false;
    if (qualifierOf(next).Form != ast::QualForm::Unique)
      return true;
    p = next;
  }
}

std::string Sema::movesWithBorrows(ast::Type *ty) {
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty)) {
    if (ft->getElemMode() != ast::ParamMode::Value)
      return "";
    ast::Type *elem = ft->getElementType();
    if (ast::holdsBorrow(elem))
      return movesWithBorrows(elem);
    return isCopyablePart(elem, ft->getElemQual())
               ? ""
               : "elements ('" + typeName(elem) + "')";
  }
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty);
      tt && !ast::isa<ast::StructType>(ty))
    for (size_t i = 0; i < tt->getArity(); ++i) {
      if (tt->getElemMode(i) != ast::ParamMode::Value)
        continue;
      ast::Type *elem = tt->getElementType(i);
      if (ast::holdsBorrow(elem)) {
        if (std::string own = movesWithBorrows(elem); !own.empty())
          return own;
      } else if (!isCopyablePart(elem, tt->getElemQual(i))) {
        return "element '." + std::to_string(i) + "' ('" + typeName(elem) +
               "')";
      }
    }
  return "";
}

bool Sema::checkPassedOn(ast::Expr *src) {
  if (auto *te = src ? ast::dyn_cast<ast::TernaryExpr>(src) : nullptr) {
    bool ok = true;
    for (ast::Expr *b : conditionalBranches(te))
      ok = checkPassedOn(b) && ok;
    return ok;
  }
  ast::Type *ty = src ? src->getResolvedType() : nullptr;
  if (!ty || !ast::holdsBorrow(ty) || !isCopyPlace(src))
    return true;
  const std::string own = movesWithBorrows(ty);
  if (own.empty())
    return true;
  error(src->getLocation(),
        "cannot pass on '" + placeText(src) + "': '" + typeName(ty) +
            "' holds " + own +
            " of its own, which is not Copyable; an array or a tuple with "
            "borrowed elements is copied when passed on, and never moves");
  return false;
}

bool Sema::checkCopyRule(ast::Expr *src, ast::SourceLocation loc,
                         bool implicitMove) {
  if (auto *te = src ? ast::dyn_cast<ast::TernaryExpr>(src) : nullptr) {
    bool ok = true;
    BranchWalk walk(*this);
    for (ast::Expr *b : conditionalBranches(te))
      ok = checkCopyRule(b, loc, implicitMove) && ok;
    return ok;
  }
  ast::Type *ty = src ? src->getResolvedType() : nullptr;
  // (An `edit` element holds its place's address, which a copy of the
  // value reads: what it copies is the place's value.)
  if (!ty || (!sharesStorage(ty) && !ast::holdsEditElement(ty)) ||
      ast::isa<ast::PoisonType>(ty) || ast::isa<ast::NoneLiteral>(src))
    return true;
  const ast::Expr *inner = src;
  bool moved = implicitMove && isOwnedBinder(src);
  if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(src);
      u && u->getOpcode() == ast::UnaryOpcode::Move) {
    moved = true;
    inner = u->getOperand();
  }
  if (moved)
    return true;
  if (!isCopyPlace(inner)) {
    // A part of a temporary leaves it; one that runs a `__deinit__` is
    // moved, not looked at (#378).
    if (ast::holdsDeinit(ty) && partLeavesTemporary(inner)) {
      // As from a variable (checkPartialMove): an object that runs a
      // `__deinit__` gives up no part of itself.
      for (const ast::Expr *p = inner;;) {
        const ast::Expr *next = nullptr;
        if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(p))
          next = ma->getReceiver();
        else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(p))
          next = se->getArray();
        else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(p))
          next = ti->getTuple();
        if (!next)
          break;
        ast::Type *holder = const_cast<ast::Expr *>(next)->getResolvedType();
        const auto *ct =
            holder ? ast::dyn_cast<ast::ClassType>(ast::stripOptional(holder))
                   : nullptr;
        bool finalHelps = false;
        if (const std::string why =
                ct ? deinitOfObject(ct, &finalHelps) : std::string();
            !why.empty()) {
          error(src->getLocation(),
                "cannot move '" + placeText(inner) + "' out of '" +
                    placeText(next) + "': " + why +
                    keepWholeAdvice(ct, finalHelps, placeText(inner)) +
                    " on a variable that holds it");
          return false;
        }
        p = next;
      }
      src->setLeavesTemporary();
    }
    return true;
  }
  // The copy rule: a move-only value read from a place is moved, never
  // copied.  A `shared` reference, a handle, and a value of such parts are
  // Copyable.  A borrow, or a part reached through one, is the borrow
  // check's (checkViewNotStored, the parameter checks): it says where a
  // `view` may go, before this rule would.
  // A `view` element is one too (docs/language/09-arrays.md).  An array or
  // a tuple with borrowed elements reaches here only on its way into a slot
  // that owns its elements (one that holds borrows takes it as it is): it
  // copies out when Copyable, whatever it is read through.
  if (borrowedElementOf(inner, ast::ParamMode::View))
    return true;
  if (const ast::Identifier *root = placeRoot(inner);
      root && !ast::holdsBorrow(ty)) {
    const VarKind rk = varKind(root->getName());
    if (rk == VarKind::View || rk == VarKind::ViewLocal ||
        rk == VarKind::ViewBinding || rk == VarKind::WeakView)
      return true;
    // So is the read-only `self` of a `view fn`.
    if (root->getName() == names::kSelf && CurrentClassCtx &&
        CurrentClassCtx->ViewMethod)
      return true;
  }
  // (A result's success is in the place's form, and its errors are unique.)
  const ast::Qualifier sq = qualifierOf(src);
  const bool result = ast::isa<ast::FallibleType>(ast::stripOptional(ty));
  std::string part;
  if ((sq.Form != ast::QualForm::Unique && !result) ||
      isCopyablePart(ty, sq, &part))
    return true;
  const std::string text = placeText(inner);
  noteArchetypeCopy(src->getLocation(), ty, "to copy it");
  // A result in another form is named with its success's qualifier.
  const std::string tyText =
      sq.Form != ast::QualForm::Unique ? formName(sq, ty) : typeName(ty);
  // An optional cell is an optional of a counted reference, and so a
  // reference by the test below: it is named as the cell it holds, which no
  // form of its own qualifies and no `shared` makes Copyable.
  const bool cell = ast::isa<ast::AtomicType>(ast::stripOptional(ty));
  std::string msg = "cannot copy '" + text + "'";
  if (ast::isRefType(ty) && !cell)
    msg += " (a unique '" + qualifiedName(sq, ty) + "')";
  else if (std::string no = optOutReason(ty, names::kTraitCopyable);
           part.empty() && !no.empty())
    msg += ": " + no;
  else if (part.empty())
    msg += " (a '" + tyText + "')";
  else
    msg += ": '" + tyText + "' holds move-only " + part;
  const auto *id = ast::dyn_cast<ast::Identifier>(inner);
  const VarKind kind = id ? varKind(id->getName()) : VarKind::Plain;
  // What stands in for the copy: a Cloneable value has one (#369), and a
  // cell has two -- a clone, a new cell holding what this one holds now, and
  // the number itself, taken by naming its type, which is what a reader of a
  // counter other threads bump is after.
  std::string instead =
      isCloneable(ty) ? "'" + text + ".clone()' to copy it" : std::string();
  bool twoWays = false; // `instead` already says "or" of its own
  if (auto *at = ast::dyn_cast<ast::AtomicType>(ty)) {
    instead += " or 'let v: " + typeName(at->getInnerType()) + " = " + text +
               "' to take its value";
    twoWays = true;
  }
  // `shared`, the form that buys the copy (`shared view`, had nothing to
  // write through it, says less; the plain word is the one to reach for).
  const std::string shared =
      ast::isRefType(ty) && !cell
          ? qualifiedName(ast::Qualifier{ast::QualForm::Shared, true}, ty)
          : std::string();
  if (ast::holdsBorrow(ty)) {
    // What borrowed elements name stays with its owner: it is copied out
    // when Copyable, never moved.
    error(loc, msg + "; an array or a tuple with borrowed elements copies out "
                     "only when they are Copyable, and never moves");
    return false;
  }
  if (id && id->getName() == names::kSelf)
    // (Only an object has a `shared fn`.)
    msg += "; a method borrows its receiver" +
           (instead.empty() ? "" : ": write " + instead) +
           (ast::isRefType(ty) ? " (a 'shared fn' hands on a shared one)" : "");
  else if (kind == VarKind::Inout)
    msg += std::string("; it is an 'edit' borrow, and what it names stays "
                       "with its owner") +
           (instead.empty() ? "" : ": write " + instead);
  else if (id)
    msg += "; write 'move " + text + "' to transfer it" +
           (instead.empty()
                ? ""
                : (shared.empty() && !twoWays ? ", or " : ", ") + instead) +
           (shared.empty() ? "" : ", or declare it '" + shared + "'");
  else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(inner);
           se && !cell &&
           ast::isa<ast::FixedArrayType>(se->getArray()->getResolvedType()))
    // A fixed-size array's element is an `edit` place (a cell has no
    // address).
    msg += std::string("; an element leaves its array by 'mem::replace'") +
           (ast::isa<ast::OptionalType>(ty) ? " or 'mem::take'" : "") +
           (instead.empty() ? "" : ", or " + instead);
  else if (ast::isa<ast::SubscriptExpr>(inner))
    msg += std::string("; an element stays its container's") +
           (instead.empty() ? "" : ": write " + instead);
  else {
    // What can be done instead, each as it compiles when written.
    std::vector<std::string> ways;
    const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(inner);
    if (ti) {
      // A tuple's element is no `edit` place: it leaves with the others.
      msg += ": an element leaves its tuple only with the others";
      ways.push_back(tupleLeavesAdvice(ti));
    } else {
      // A field of a variable that owns its object alone leaves by `move`,
      // which ends the variable; a field of what can be written through,
      // in exchange for another (a longer path may cross a link that
      // cannot).
      const ast::Expr *e = inner;
      while (const auto *link = ast::dyn_cast<ast::MemberAccessExpr>(e))
        e = link->getReceiver();
      const auto *root = ast::dyn_cast<ast::Identifier>(e);
      const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(inner);
      const bool self = root && root->getName() == names::kSelf;
      const VarKind rk =
          root && !self ? varKind(root->getName()) : VarKind::View;
      const ast::Qualifier rq = root ? qualifierOf(root) : ast::Qualifier{};
      const bool owned = (rk == VarKind::Plain || rk == VarKind::Let) &&
                         rq.Form == ast::QualForm::Unique;
      const bool written =
          ma && ma->getReceiver() == e &&
          (self ? !(CurrentClassCtx && CurrentClassCtx->ViewMethod)
                : rk == VarKind::Inout || (rk == VarKind::Plain && rq.Mutable &&
                                           (rq.Form == ast::QualForm::Unique ||
                                            rq.Form == ast::QualForm::Shared)));
      if (owned)
        ways.push_back("write 'move " + text + "' to take it (which ends '" +
                       root->getName() + "')");
      else if (written)
        ways.push_back(std::string("write 'mem::replace(") + text +
                       ", v)' to take it in exchange" +
                       (ast::isa<ast::OptionalType>(ty)
                            ? " ('mem::take' leaves None)"
                            : ""));
    }
    if (!instead.empty())
      ways.push_back("write " + instead);
    if (!shared.empty())
      ways.push_back(std::string("declare the ") +
                     (ti ? "element '" : "field '") + shared + "'");
    for (size_t i = 0; i < ways.size(); ++i)
      msg += (i == 0 ? "; " : i + 1 == ways.size() ? ", or " : ", ") + ways[i];
  }
  error(loc, msg);
  return false;
}

/// Sema::formName's: a result's form is its success's, so the qualifier
/// goes on the innermost success, through results and optionals: 'shared
/// K ! N', '(shared K ! N) ! B2', '(shared K ! N)?'.
static std::string formText(const ast::Qualifier &q, ast::Type *ty) {
  const std::string form = q.spelling();
  if (form.empty())
    return typeName(ty);
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty);
      ot && ast::isa<ast::FallibleType>(ot->getInnerType()))
    return "(" + formText(q, ot->getInnerType()) + ")?";
  auto *ft = ast::dyn_cast<ast::FallibleType>(ty);
  auto *bt =
      ft ? ast::dyn_cast<ast::BuiltinType>(ft->getSuccessType()) : nullptr;
  if (!ft || (bt && bt->getTypeKind() == ast::BuiltinType::Void))
    return form + " " + typeName(ty);
  std::string members;
  for (ast::Type *m : ft->getErrorTypes())
    members += (members.empty() ? "" : " | ") + typeName(m);
  const std::string success = formText(q, ft->getSuccessType());
  return (ast::isa<ast::FallibleType>(ft->getSuccessType())
              ? "(" + success + ")"
              : success) +
         " ! " + members;
}

std::string Sema::formName(ast::Qualifier q, ast::Type *ty) {
  return formText(q, ty);
}

/// Why @p what (a variable, a field) cannot be written: its form @p q, of
/// an object of type @p ty, is immutable, with the form that would allow it.
/// Empty for a form that writes: a unique reference, a cell.
static std::string immutableText(const std::string &what,
                                 const ast::Qualifier &q, ast::Type *ty) {
  const auto in = [&](ast::QualForm form, bool writes) {
    return formText(ast::Qualifier{form, writes}, ty);
  };
  switch (q.Form) {
  case ast::QualForm::Unique:
    // Immutable only under an immutable root, which is what to change: the
    // walk reports that root, never the unique link on the way to it.
    break;
  case ast::QualForm::Shared:
    return what + " is immutable (a '" + in(ast::QualForm::Shared, false) +
           "'; write '" + in(ast::QualForm::Shared, true) + "' to change it)";
  case ast::QualForm::Atomic:
    // An `atomic` object changes its cells, and nothing else of itself.
    return what + " is an '" + in(ast::QualForm::Atomic, false) +
           "', which changes its 'atomic' fields and nothing else";
  case ast::QualForm::Mutex: // mutable always
    break;
  }
  return "";
}

bool Sema::valueRootWritable(const ast::Expr *e) {
  // Through the value's links (a struct's field, an array's or a tuple's
  // element) to what holds the value: a variable, writable unless `let`
  // (or a borrow, a loop's copy, a capture), or an object, writable in
  // its form.
  for (const ast::Expr *p = e;;) {
    if (const auto *id = ast::dyn_cast<ast::Identifier>(p)) {
      if (id->isFunctionRef())
        return false;
      ast::Type *ty =
          CurrentScope ? CurrentScope->lookup(id->getName()) : nullptr;
      if (ty && ast::isRefType(ast::stripOptional(ty)))
        return qualifierOfVar(id->getName()).Mutable;
      switch (varKind(id->getName())) {
      case VarKind::Plain:
      case VarKind::Inout:
        return true;
      default:
        return false;
      }
    }
    if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(p)) {
      ast::Type *rt = ast::stripOptional(
          const_cast<ast::Expr *>(ma->getReceiver())->getResolvedType());
      if (rt && ast::isa<ast::ClassType>(rt))
        return qualifierOf(ma->getReceiver()).Mutable;
      p = ma->getReceiver();
    } else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(p)) {
      ast::Type *at =
          const_cast<ast::Expr *>(se->getArray())->getResolvedType();
      if (at && ast::isa<ast::SliceType>(at))
        return varKind(placeRoot(se->getArray())
                           ? placeRoot(se->getArray())->getName()
                           : "") == VarKind::Inout;
      p = se->getArray();
    } else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(p)) {
      p = ti->getTuple();
    } else {
      return false; // a temporary: written by nobody
    }
  }
}

std::string Sema::constPlace(const ast::Expr *e) {
  // The place as reached (qualifierOf: a unique field follows its root, a
  // `shared` one reads immutable under an immutable root).  A value (a
  // struct, an array, a tuple, a number) is written as its `let` allows;
  // the objects it holds are their own.  A unique link that is immutable is
  // so because of its root, which is what to change, as is a `shared`
  // field read under an immutable root: the walk reports the first link
  // that is immutable by its own declaration, else the root.  A `mutex`
  // cell's contents are reached in a `lock` block (checkNotMutex).
  // A result whose success is a reference is changed as an optional of
  // that reference is: through its success, whose form it keeps
  // (docs/language/20-errors.md, a `shared view K ! E` reads immutable).  So is
  // one whose success holds a reference so in turn, a result or an optional
  // of one (`(shared view K ! E) ! F`, `(shared view K ! E)?`): its form is the
  // innermost success's.  Errors take no qualifier: an arm binding one
  // changes it whatever the form.  (The walk goes down a type's tree, into
  // no class, so it ends.)
  const auto holdsRef = [&](ast::Type *ty) {
    while (ty) {
      if (ast::isRefType(ast::stripOptional(ty)))
        return true;
      if (InoutArmBindsError)
        return false;
      if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(ty))
        ty = qt->getInnerType();
      const auto *ft =
          ty ? ast::dyn_cast<ast::FallibleType>(ast::stripOptional(ty))
             : nullptr;
      if (!ft)
        return false;
      ty = ft->getSuccessType();
    }
    return false;
  };
  for (const ast::Expr *p = e;;) {
    ast::Type *ty = const_cast<ast::Expr *>(p)->getResolvedType();
    const bool ref = holdsRef(ty);
    if (const auto *id = ast::dyn_cast<ast::Identifier>(p)) {
      // The value's own storage is `let`'s business (letValueRoot) and so is
      // what `edit` may rebind of it, but the objects it holds are their
      // own: `let` fixes the storage it names, and a field or an element
      // holding a reference names the reference, never what it points at.
      if (!ref)
        return "";
      const ast::Qualifier q = qualifierOfVar(id->getName());
      if (q.Form == ast::QualForm::Mutex)
        return "";
      if (!q.isConst())
        return "";
      return immutableText("'" + id->getName() + "'", q, ty);
    }
    const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(p);
    if (ref) {
      const ast::Qualifier q = qualifierOf(p);
      if (!q.isConst() || q.Form == ast::QualForm::Mutex)
        return "";
      // A slot of a type argument's form, `value: T` with T = `shared view
      // Node`: a template's `edit T` replaces the reference whole.
      if (p == e && q.FromArgument && inInstanceCode())
        return "";
      if (ma && q.Form != ast::QualForm::Unique) {
        // Immutable by its own declaration, or only under its root?
        ast::Type *rt = ast::stripOptional(
            const_cast<ast::Expr *>(ma->getReceiver())->getResolvedType());
        ast::Qualifier declared;
        if (const auto *ct = ast::dyn_cast<ast::ClassType>(rt))
          declared = ct->findFieldQualifier(ma->getFieldName());
        else if (const auto *st = ast::dyn_cast<ast::StructType>(rt))
          declared = st->findFieldQualifier(ma->getFieldName());
        // An `atomic` field holds an object whose own `atomic` fields are
        // written (checkAtomicMemberAssign), never the rest of it, so no
        // root makes the rest writable: the form itself is what to report.
        if (!declared.Mutable || declared.Form == ast::QualForm::Atomic)
          return immutableText("field '" + ma->getFieldName() + "'", q, ty);
      } else if (q.Form != ast::QualForm::Unique &&
                 (ast::isa<ast::SubscriptExpr>(p) ||
                  ast::isa<ast::TupleIndexExpr>(p))) {
        // An element declared `shared` (#368) is immutable by its own
        // declaration, as a field is; a unique one follows its root.
        if (const ast::Qualifier declared = elementQualifier(p);
            !declared.isUnique() && !declared.Mutable)
          return immutableText("element '" + placeText(p) + "'", q, ty);
      } else if (q.Form != ast::QualForm::Unique &&
                 !ast::isa<ast::Identifier>(p) && !ma) {
        // What a call gives held `shared` or frozen (a template's `T`'s
        // form, #368): its own form, through no root.
        return immutableText("'" + placeText(p) + "'", q, ty);
      }
    }
    if (ma)
      p = ma->getReceiver();
    else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(p))
      p = se->getArray();
    else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(p))
      p = ti->getTuple();
    else
      return "";
  }
}

ast::Qualifier Sema::elementQualifier(const ast::Expr *e) {
  if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    const ast::Type *arr = se->getArray()->getResolvedType();
    if (const auto *ft =
            arr ? ast::dyn_cast<ast::FixedArrayType>(arr) : nullptr)
      return ft->getElemQual();
    if (const auto *st = arr ? ast::dyn_cast<ast::SliceType>(arr) : nullptr)
      return st->getElemQual();
  }
  if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
    const ast::Type *tup = ti->getTuple()->getResolvedType();
    if (const auto *tt = tup ? ast::dyn_cast<ast::TupleType>(tup) : nullptr)
      return tt->getElemQual(ti->getIndex());
  }
  return {};
}

bool Sema::checkNotMutex(const ast::Expr *place, ast::SourceLocation loc) {
  if (!place || place == LockOperand)
    return true;
  if (const auto *te =
          LockOperand ? ast::dyn_cast<ast::TernaryExpr>(LockOperand) : nullptr)
    for (const ast::Expr *b : conditionalBranches(te))
      if (b == place)
        return true;
  // A conditional reaches each branch's contents (#368): qualifierOf holds
  // it in its true branch's form, which a `mutex` false branch is not.
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(place))
    return checkNotMutex(te->getTrueExpr(), loc) &&
           checkNotMutex(te->getFalseExpr(), loc);
  const ast::Qualifier q = qualifierOf(place);
  if (q.Form != ast::QualForm::Mutex)
    return true;
  const std::string text = placeText(place);
  ast::Type *ty = place->getResolvedType();
  const std::string shown =
      "'" + text + "' is a '" + qualifiedName(q.form(), ty) + "': ";
  // A result's form is its value's, and an optional's its object's: the
  // cell is what a `match` arm binds (#550).
  if (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::OptionalType>(ty)) {
    error(loc, shown +
                   "'match' it, and reach the contents in 'lock v as c: view "
                   "{ }' on the cell its " +
                   (ast::isa<ast::FallibleType>(ty) ? "success arm" : "arm") +
                   " binds");
    return false;
  }
  error(loc, shown + "reach its contents in 'lock " + text +
                 " as c: view { }' (or 'edit')");
  return false;
}

} // namespace paykan::sema
