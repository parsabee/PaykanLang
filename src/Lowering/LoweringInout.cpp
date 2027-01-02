// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// AST -> PIR lowering: `edit` parameters and locals
// (docs/language/03-functions.md, "Parameter modes";
// docs/language/02-basics.md, "Local borrows").
//
// An `edit` parameter is a PIR `ptr`: the address of its caller's storage.
// The callee keeps the address in the parameter's local and reads and writes
// through it (ptr.load / ptr.store), so every write reaches the caller at
// once.  A caller passes a variable's `local.addr`, for one of its own
// `edit` parameters or locals the address it holds, and for a field of an
// object the field's real address (`field.addr`, never a copy).  Objects do
// not move, so a field's address is valid as long as its object lives, and
// the caller keeps the object alive for the call.  Sema has checked that
// each argument is such a place, of exactly the parameter's type, and that
// no place is passed twice.
//
// An `edit` local (`x: edit = k;`) is a `ptr` local holding the address of
// what it names, the same way; a hidden owned local keeps a field's object
// alive for as long as the local can be used.
//
// A `match` arm's `n: edit T` (docs/language/08-match.md, "Borrowing the
// subject") narrows the subject to T: a variant of a tagged union, the
// value of an optional, a subclass.  Another reference to the subject's
// object (`g = h`, a parameter that is `self`) can change what it holds
// while the arm runs, which no check of names sees, so n is never the
// subject's storage narrowed: it is a variable of its own, a copy of the
// matched value as a plain binding is, assigned back to the subject's
// storage, as `subject = n` would, after n's last use in the arm, or on a
// way out of the arm before it (bindInoutArm, emitArmBody).  Until then the
// subject cannot be used but through n (Sema), so a program sees the
// subject change as n does.  The storage is found once, when the match
// starts, and the matched value is read there (emitMatchPlace): a call on
// the way to it (`b.slot().s`, with an `edit` result) runs once, and n
// goes back where its value came from.
//
// For a reference type the storage holds a box, and the `edit` is a mutable
// reference to it, not a share of it: it retains nothing and releases
// nothing at its end.  Reading it borrows the box, as reading a variable
// does; assigning it replaces the box like an assignment to the variable
// (release the old, store the new).  A `view` parameter is passed by value
// like any other.
//
// So a call can replace what a variable of its caller holds while the
// caller still uses a value it read from the variable earlier in the same
// statement: `s + repl(s)`, `l.greet(repl(l))`, `s.n.greet(s.reset())` (a
// struct's method that may change `self`).  Such a read takes a reference
// of its own (noteHeldReads), as a call's result has one, so that what it
// read lives until it is used, whatever the call does to the variable.

#include "LoweringInternal.h"
#include "Names.h"

#include <algorithm>
#include <cassert>
#include <functional>

namespace paykan::lowering {

using pir::Type;

namespace {

/// Calls @p fn with each operand @p e evaluates; a lambda's body runs when
/// the lambda is called, and what it captures it copies.
void forEachOperand(ast::Expr *e, const std::function<void(ast::Expr *)> &fn) {
  if (auto *x = ast::dyn_cast<ast::BinaryExpr>(e)) {
    fn(x->getLHS());
    fn(x->getRHS());
  } else if (auto *x = ast::dyn_cast<ast::UnaryExpr>(e)) {
    fn(x->getOperand());
  } else if (auto *x = ast::dyn_cast<ast::CallExpr>(e)) {
    for (ast::Expr *a : x->getArguments())
      fn(a);
  } else if (auto *x = ast::dyn_cast<ast::MethodCallExpr>(e)) {
    fn(x->getReceiver());
    for (ast::Expr *a : x->getArguments())
      fn(a);
  } else if (auto *x = ast::dyn_cast<ast::CallValueExpr>(e)) {
    fn(x->getCallee());
    for (ast::Expr *a : x->getArguments())
      fn(a);
  } else if (auto *x = ast::dyn_cast<ast::TernaryExpr>(e)) {
    fn(x->getCondition());
    fn(x->getTrueExpr());
    fn(x->getFalseExpr());
  } else if (auto *x = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    fn(x->getReceiver());
  } else if (auto *x = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    fn(x->getArray());
    fn(x->getIndex());
  } else if (auto *x = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
    fn(x->getTuple());
  } else if (auto *x = ast::dyn_cast<ast::ArrayLiteralExpr>(e)) {
    for (ast::Expr *a : x->getElements())
      fn(a);
  } else if (auto *x = ast::dyn_cast<ast::TupleLiteralExpr>(e)) {
    for (ast::Expr *a : x->getElements())
      fn(a);
  }
}

/// Calls @p fn with @p e and with every expression it evaluates, in no
/// particular order.  A worklist, not recursion: an operator chain may be
/// thousands of operands deep (frontend::kMaxChain).
void forEachEvaluated(ast::Expr *e,
                      const std::function<void(ast::Expr *)> &fn) {
  std::vector<ast::Expr *> work{e};
  while (!work.empty()) {
    ast::Expr *x = work.back();
    work.pop_back();
    fn(x);
    forEachOperand(x, [&](ast::Expr *operand) { work.push_back(operand); });
  }
}

} // namespace

bool ModuleLowering::runsCode(ast::Expr *e) {
  bool calls = false;
  forEachEvaluated(e, [&](ast::Expr *x) {
    const auto *u = ast::dyn_cast<ast::UnaryExpr>(x);
    calls = calls || ast::isa<ast::CallExpr>(x) ||
            ast::isa<ast::MethodCallExpr>(x) ||
            ast::isa<ast::CallValueExpr>(x) ||
            (u && u->getOpcode() == ast::UnaryOpcode::Move);
  });
  return calls;
}

ast::Identifier *ModuleLowering::storageRoot(ast::Expr *place) {
  for (ast::Expr *e = place;;) {
    if (auto *id = ast::dyn_cast<ast::Identifier>(e))
      return id;
    auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e);
    auto *se = ast::dyn_cast<ast::SubscriptExpr>(e);
    if (ma && getExprStructType(ma->getReceiver()))
      e = ma->getReceiver();
    else if (auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e))
      e = ti->getTuple();
    else if (se && ast::dyn_cast<ast::FixedArrayType>(
                       se->getArray()->getResolvedType()))
      e = se->getArray();
    else
      return nullptr;
  }
}

void ModuleLowering::noteHeldReads(ast::Stmt *s) {
  // The statement's own expressions, and the places it assigns to.
  std::vector<ast::Expr *> exprs;
  std::vector<ast::Expr *> targets;
  if (auto *x = ast::dyn_cast<ast::ReturnStmt>(s)) {
    exprs = {x->getReturnValue()};
  } else if (auto *x = ast::dyn_cast<ast::AssignStmt>(s)) {
    exprs = {x->getValue()};
  } else if (auto *x = ast::dyn_cast<ast::DeclStmt>(s)) {
    if (auto *vd = ast::dyn_cast<ast::VarDecl>(x->getDecl()))
      exprs = {vd->getInitExpr()};
  } else if (auto *x = ast::dyn_cast<ast::ExprStmt>(s)) {
    exprs = {x->getExpr()};
  } else if (auto *x = ast::dyn_cast<ast::IfStmt>(s)) {
    exprs = {x->getCondition()};
  } else if (auto *x = ast::dyn_cast<ast::WhileStmt>(s)) {
    exprs = {x->getCondition()};
  } else if (auto *x = ast::dyn_cast<ast::LockStmt>(s)) {
    exprs = {x->getCell()};
  } else if (auto *x = ast::dyn_cast<ast::ForStmt>(s)) {
    exprs = {x->getStart(), x->getEnd(), x->getStep()};
  } else if (auto *x = ast::dyn_cast<ast::MatchStmt>(s)) {
    exprs = {x->getSubject()};
  } else if (auto *x = ast::dyn_cast<ast::DestructureStmt>(s)) {
    exprs = {x->getValue()};
  } else if (auto *x = ast::dyn_cast<ast::MemberAssignStmt>(s)) {
    exprs = {x->getReceiver(), x->getValue()};
    if (getExprStructType(x->getReceiver()))
      targets = {x->getReceiver()};
  } else if (auto *x = ast::dyn_cast<ast::SubscriptAssignStmt>(s)) {
    exprs = {x->getArray(), x->getIndex(), x->getValue()};
    targets = {x->getArray()};
  }
  std::erase(exprs, nullptr);
  // The variables a call of the statement may change, and the places
  // through which it does, which are no reads; nor is the place the
  // statement assigns to in place (a struct's field, an element).  A `move`
  // takes its variable's value away from what an earlier operand read: a
  // value held in memory its bytes, a reference the reference, which the
  // callee given it may let go of, and with it what it holds (#425).  (A
  // part of what a reference reaches, `move a.b`, is noteBorrowedReads'.)
  std::unordered_set<std::string> changed;
  std::unordered_set<std::string> moved;
  std::unordered_set<const ast::Expr *> places;
  auto findChanges = [&](ast::Expr *e) {
    ast::Identifier *root = nullptr;
    const auto *u = ast::dyn_cast<ast::UnaryExpr>(e);
    if (u && u->getOpcode() == ast::UnaryOpcode::Move && !u->moveIsCopy()) {
      ast::Expr *operand = u->getOperand();
      ast::Type *ty = operand->getResolvedType();
      if (ast::isMemType(ty)) {
        root = movesBytes(u) ? storageRoot(operand) : nullptr;
      } else if (auto *id = ast::dyn_cast<ast::Identifier>(operand);
                 id && ast::isCountedRef(ty) &&
                 !ast::isa<ast::AtomicType>(ty) && holdsBox(id->getName())) {
        // (An `atomic` variable's read is its handle or its number,
        // ExprEmitter::visitIdentifier, never a reference of its own.)
        root = id;
      }
      if (root)
        moved.insert(root->getName());
    } else if (e->isChangedByCall()) {
      root = storageRoot(e);
    }
    if (root) {
      changed.insert(root->getName());
      places.insert(root);
    }
  };
  for (ast::Expr *e : exprs)
    forEachEvaluated(e, findChanges);
  HeldVars = changed;
  noteStringsChangedInPlace(exprs);
  if (changed.empty())
    return;
  for (ast::Expr *t : targets)
    if (ast::Identifier *root = storageRoot(t))
      places.insert(root);
  // The receiver of a buffer read emitted in place (`b.at(i)`, `b.len()`:
  // a number loaded at once, ExprEmitter::emitBufferRead) is not held.  A
  // call of the statement outside the read runs before or after it, so it
  // cannot replace what the read uses.  A call in its index runs before
  // the buffer is loaded from the variable, and one that may write the
  // variable has the buffer held where it is read (BorrowedReads::
  // methodCall, SnapshotReads), as a struct's `view fn` receiver is, by an
  // atomic count (Paykan_retain_read).  A hold here would count the
  // buffer's object plainly, which a `parallel for` body may never do: its
  // iterations read a buffer of the enclosing function in place.
  std::unordered_set<const ast::Expr *> inPlace;
  auto findInPlaceReads = [&](ast::Expr *e) {
    if (auto *mc = ast::dyn_cast<ast::MethodCallExpr>(e);
        mc && isBufferReadInPlace(mc))
      inPlace.insert(mc->getReceiver());
  };
  for (ast::Expr *e : exprs)
    forEachEvaluated(e, findInPlaceReads);
  auto findReads = [&](ast::Expr *e) {
    if (auto *id = ast::dyn_cast<ast::Identifier>(e);
        id && !id->isFunctionRef() && changed.count(id->getName()) &&
        !places.count(id) && !inPlace.count(id)) {
      ast::Type *ty = CurrentScope->lookupASTType(id->getName());
      if (ast::isCountedRef(ty) || (ast::isMemType(ty) && memHoldsRefs(ty)))
        HeldReads.insert(id);
    }
  };
  for (ast::Expr *e : exprs)
    forEachEvaluated(e, findReads);
  if (moved.empty())
    return;
  // A string read from a variable the statement moves, whose value its
  // user takes once the move is made (an operand, an argument, an indexed
  // string; not a method's receiver, which is used where it is), is a
  // string of its own: the callee given the moved value owns the string
  // and may change it in place (#425).
  std::vector<ast::Expr *> work(exprs.begin(), exprs.end());
  while (!work.empty()) {
    ast::Expr *x = work.back();
    work.pop_back();
    const auto *u = ast::dyn_cast<ast::UnaryExpr>(x);
    const bool moves = u && u->getOpcode() == ast::UnaryOpcode::Move;
    const auto *mc = ast::dyn_cast<ast::MethodCallExpr>(x);
    forEachOperand(x, [&](ast::Expr *operand) {
      work.push_back(operand);
      if (moves || ast::isa<ast::MemberAccessExpr>(x) ||
          (mc && operand == mc->getReceiver()) || !isStringRead(operand))
        return;
      const ast::Identifier *root = rootOf(operand);
      if (root && moved.count(root->getName()))
        DetachedReads.insert(operand);
    });
  }
}

void ModuleLowering::noteStringsChangedInPlace(
    const std::vector<ast::Expr *> &exprs) {
  // The string reads whose user takes their value: an operand of `+` or
  // `==`, an argument of a `view` parameter or of `Str(s)`, what `equals`
  // is called on (`s.equals(t)` is `s == t`), a branch of a conditional so
  // used.  What an `edit` or a `shared` parameter is given, an element of a
  // literal and what `concat` is called on are the string itself.
  // Each is in use until its user is done with it: the operator or the
  // call, through `Str(s)` and a conditional, which pass it on.
  std::unordered_map<const ast::Expr *, std::string> rootOfRead;
  std::unordered_map<const ast::Expr *, const ast::Expr *> userOf;
  std::vector<std::pair<ast::Expr *, bool>> work;
  work.reserve(exprs.size());
  for (ast::Expr *e : exprs)
    work.emplace_back(e, false);
  while (!work.empty()) {
    auto [x, taken] = work.back();
    work.pop_back();
    // (A read of a call's result has no variable: only the strings other
    // names may reach are what it reads.)
    if (taken && isStringRead(x)) {
      const ast::Identifier *root = rootOf(x);
      rootOfRead[x] = root ? root->getName() : std::string();
    }
    const auto *ce = ast::dyn_cast<ast::CallExpr>(x);
    const bool identity = ce && IdentityCtors.count(ce->getCalleeName()) &&
                          ce->getNumArguments() == 1;
    const bool call = ce || ast::isa<ast::MethodCallExpr>(x) ||
                      ast::isa<ast::CallValueExpr>(x);
    const auto *mc = ast::dyn_cast<ast::MethodCallExpr>(x);
    const auto *te = ast::dyn_cast<ast::TernaryExpr>(x);
    forEachOperand(x, [&](ast::Expr *o) {
      bool value = false;
      const bool passesOn = identity || (te && o != te->getCondition());
      if (ast::isa<ast::BinaryExpr>(x))
        value = true;
      else if (passesOn)
        value = taken;
      else if (mc && o == mc->getReceiver())
        value = mc->getMethodName() != names::kMethodConcat;
      else if (call)
        value = o->isViewedByCall();
      if (passesOn) {
        auto it = userOf.find(x);
        userOf[o] = it == userOf.end() ? nullptr : it->second;
      } else {
        userOf[o] = x;
      }
      work.emplace_back(o, value);
    });
  }
  if (rootOfRead.empty())
    return;
  // In the order the operands are evaluated, each expression once what it
  // evaluates is: a call that may append to a string in place
  // (Effect::ChangesStrings) given a variable, or what it holds, in any of
  // its operands changes what a read of the variable made before the call
  // reads, which is a string of its own, the text it had there.  (A
  // worklist, as an operator chain may be thousands of operands deep.)
  struct Step {
    ast::Expr *E;
    bool OperandsDone;
    size_t ReadsBefore;
  };
  std::vector<const ast::Expr *> reads;
  std::vector<Step> order;
  std::unordered_set<const ast::Expr *> open; // begun, not yet done
  for (auto it = exprs.rbegin(); it != exprs.rend(); ++it)
    order.push_back({*it, false, 0});
  while (!order.empty()) {
    Step step = order.back();
    order.pop_back();
    ast::Expr *x = step.E;
    if (!step.OperandsDone) {
      open.insert(x);
      order.push_back({x, true, reads.size()});
      std::vector<ast::Expr *> operands;
      forEachOperand(x, [&](ast::Expr *o) { operands.push_back(o); });
      for (auto it = operands.rbegin(); it != operands.rend(); ++it)
        order.push_back({*it, false, 0});
      continue;
    }
    open.erase(x);
    if (rootOfRead.count(x)) {
      reads.push_back(x);
      continue;
    }
    if (step.ReadsBefore == 0 ||
        (!ast::isa<ast::CallExpr>(x) && !ast::isa<ast::MethodCallExpr>(x) &&
         !ast::isa<ast::CallValueExpr>(x)))
      continue;
    // The variables it is given, and whether it is given anything that may
    // reach a string another name reaches too.
    std::unordered_set<std::string> given;
    bool givesAny = false;
    forEachOperand(x, [&](ast::Expr *o) {
      const ast::Type *ty = o->getResolvedType();
      givesAny = givesAny || !ty || !ast::isa<ast::BuiltinType>(ty);
      forEachEvaluated(o, [&](ast::Expr *e) {
        if (const auto *id = ast::dyn_cast<ast::Identifier>(e);
            id && !id->isFunctionRef())
          given.insert(id->getName());
      });
    });
    // (A read whose user is done was used before the call.)
    std::vector<const ast::Expr *> reached;
    for (size_t i = 0; i < step.ReadsBefore; ++i)
      if (const ast::Expr *user = userOf[reads[i]];
          user && open.count(user) &&
          (given.count(rootOfRead.at(reads[i])) ||
           (givesAny && reads[i]->isStringReachedElsewhere())) &&
          !isFixedTextRead(reads[i]))
        reached.push_back(reads[i]);
    if (reached.empty())
      continue;
    const Effect effect = callEffect(x);
    if (!effect.Unknown && !effect.ChangesStrings)
      continue;
    // A reference of its own, held where it is read, that the copy
    // replaces.
    for (const ast::Expr *read : reached) {
      DetachedReads.insert(read);
      HeldReads.insert(read);
    }
  }
}

bool ModuleLowering::isStringRead(const ast::Expr *e) const {
  if (!ast::isa<ast::Identifier>(e) && !ast::isa<ast::MemberAccessExpr>(e) &&
      !ast::isa<ast::SubscriptExpr>(e) && !ast::isa<ast::TupleIndexExpr>(e))
    return false;
  const ast::Type *ty = const_cast<ast::Expr *>(e)->getResolvedType();
  return ty &&
         ast::stripOptional(const_cast<ast::Type *>(ty)) == ASTCtx.getStrTy();
}

void ModuleLowering::Scope::declareInout(const std::string &name,
                                         pir::LocalId local, pir::Type pointee,
                                         ast::Type *astTy) {
  Locals[name] = local;
  InoutVars[name] = pointee;
  InoutPlaceTypes[name] = astTy;
  if (astTy)
    ASTTypeMap[name] = astTy;
}

pir::Type ModuleLowering::Scope::inoutType(const std::string &name) const {
  if (Locals.count(name)) {
    auto it = InoutVars.find(name);
    return it == InoutVars.end() ? Type::Void : it->second;
  }
  return Parent ? Parent->inoutType(name) : Type::Void;
}

ast::Type *
ModuleLowering::Scope::inoutPlaceType(const std::string &name) const {
  if (Locals.count(name)) {
    auto it = InoutPlaceTypes.find(name);
    return it == InoutPlaceTypes.end() ? nullptr : it->second;
  }
  return Parent ? Parent->inoutPlaceType(name) : nullptr;
}

Type ModuleLowering::paramPIRType(ast::Type *ty, ast::ParamMode mode) {
  // A value held in memory is passed by address in every mode
  // (LoweringMem.cpp).
  return mode == ast::ParamMode::Inout || ast::isMemType(ty)
             ? Type::Ptr
             : toPIRType(canonicalizeDeclType(ty));
}

void ModuleLowering::appendParamTypes(std::vector<Type> &out, ast::Type *ty,
                                      ast::ParamMode mode) {
  if (ast::dyn_cast<ast::SliceType>(ty)) {
    out.push_back(Type::Ptr);
    out.push_back(Type::I64);
    return;
  }
  out.push_back(paramPIRType(ty, mode));
}

void ModuleLowering::nameParams(pir::Function &fn, size_t first,
                                const std::vector<ast::Param> &params) {
  size_t at = first;
  for (const ast::Param &p : params) {
    if (at < fn.Params.size())
      fn.Params[at++].Name = p.getName();
    if (ast::dyn_cast<ast::SliceType>(p.ParamType) && at < fn.Params.size())
      fn.Params[at++].Name = p.getName() + ".len";
  }
}

// A function that lends (docs/pir.md §3) may be lent each box parameter
// with a bit in its ownership mask: the caller keeps the object alive until
// the call returns.  The body lowered here owns its parameters, releasing
// each at every way out and handing it on at its last use, so a lent one is
// retained first, while the one handed over is taken as it is.  Whatever
// the caller passed, the body after this does what it did before the mask
// existed (docs/pir.md §3).
void ModuleLowering::emitParamPrologue(const pir::Function &fn) {
  if (!pir::lends(fn))
    return;
  for (size_t i = 0; i < fn.Params.size(); ++i) {
    const pir::Value &p = fn.Params[i];
    if (p.Ty != Type::Box || pir::boxIndex(fn.Sig, i) >= pir::kOwnershipBits)
      continue;
    Val param(pir::Operand::value(p), Type::Box);
    const std::string name = p.Name.empty() ? "param" : p.Name;
    Val lent = B.unary(pir::Opcode::Not, B.owned(param, name + ".own"),
                       name + ".lent");
    pir::If *s = B.openIf(lent, /*withElse=*/false);
    B.enter(*s->Then);
    emitRetain(param);
    B.leave();
  }
}

size_t ModuleLowering::declareParam(const std::string &name,
                                    const std::vector<pir::Value> &params,
                                    size_t at, ast::Type *astTy,
                                    ast::ParamMode mode, ast::Qualifier qual) {
  const pir::Value &arg = params[at];
  if (auto *st = ast::dyn_cast<ast::SliceType>(astTy)) {
    // The address of the elements, reached as an `edit` array's, and their
    // number in `<name>.len`.
    pir::LocalId addr = B.addLocal(name, Type::Ptr);
    B.store(addr, Val(pir::Operand::value(arg), Type::Ptr));
    CurrentScope->declareInout(name, addr, Type::Mem, st);
    CurrentScope->markStable(name);
    pir::LocalId len = B.addLocal(name + ".len", Type::I64);
    B.store(len, Val(pir::Operand::value(params[at + 1]), Type::I64));
    CurrentScope->declare(name + ".len", len, ASTCtx.getIntTy());
    return 2;
  }
  if (ast::isMemType(astTy)) {
    declareMemParam(name, arg, canonicalizeDeclType(astTy), mode, qual);
    return 1;
  }
  // A future, the function's own: its task, and the slot its `await` fills.
  if (auto *tt = ast::dyn_cast<ast::TaskType>(astTy)) {
    declareFuture(name, tt, Val(pir::Operand::value(arg), Type::Ptr));
    return 1;
  }
  pir::LocalId local = B.addLocal(name, arg.Ty);
  if (mode == ast::ParamMode::View)
    B.markView(local);
  Val value(pir::Operand::value(arg), arg.Ty);
  // A by-value string parameter is the function's own, and the function
  // changes it in place: never a literal's static object.
  if (mode == ast::ParamMode::Value && arg.Ty == Type::Box &&
      qual.Form == ast::QualForm::Unique &&
      ast::mayBeStringLiteral(astTy, ASTCtx.getStrTy(), ASTCtx.getObjTy()))
    value = callRuntime(names::kPaykanStringOwned, {value}, name + ".str");
  B.store(local, value);
  // Ref-typed parameters arrive as owned +1 boxes: declared as owned, the
  // scope cleanup releases them.
  if (arg.Ty == Type::Ptr)
    CurrentScope->declareInout(name, local,
                               toPIRType(canonicalizeDeclType(astTy)),
                               canonicalizeDeclType(astTy));
  else if (astTy &&
           (ast::isCountedRef(astTy) || ast::isa<ast::AtomicType>(astTy)))
    CurrentScope->declare(name, local, astTy);
  else
    CurrentScope->declare(name, local, nullptr);
  // The caller's storage, or a `view` the function never hands on.
  if (mode != ast::ParamMode::Value)
    CurrentScope->markStable(name);
  return 1;
}

bool ModuleLowering::storeInout(const std::string &name, pir::LocalId local,
                                const Val &v) {
  Type pointee = CurrentScope->inoutType(name);
  if (pointee == Type::Void)
    return false;
  B.ptrStore(B.load(local, name + ".addr"), coerceTo(v, pointee));
  return true;
}

bool ModuleLowering::holdsBox(const std::string &name) const {
  return CurrentScope->isOwned(name) ||
         CurrentScope->inoutType(name) == Type::Box;
}

Val ModuleLowering::loadVarBox(const std::string &name, bool stable) {
  Val slot = B.load(CurrentScope->lookup(name), name);
  if (CurrentScope->inoutType(name) == Type::Box)
    return B.ptrLoad(slot, Type::Box, name, stable);
  return slot;
}

Val ModuleLowering::loadWeakVar(const std::string &name) {
  return B.weakLoad(B.load(CurrentScope->lookup(name), name + ".weak"), name);
}

void ModuleLowering::storeWeakVar(const std::string &name, const Val &box) {
  pir::LocalId local = CurrentScope->lookup(name);
  Val weak = B.weakNew(box, name + ".weak");
  if (!box.isNull())
    emitRelease(box); // the +1 handed over; the weak reference remains
  B.weakRelease(B.load(local, "old.weak"));
  B.store(local, weak);
}

bool ModuleLowering::isWeakFieldAccess(const ast::Expr *e) const {
  const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e);
  if (!ma)
    return false;
  const auto *ct = ast::dyn_cast<ast::ClassType>(
      ma->getReceiver()->getResolvedType()); // null-safe
  if (!ct) // a variable's narrowed type, or `self` (both read-only here)
    ct = getExprClassType(const_cast<ast::Expr *>(ma->getReceiver()));
  return ct && ct->isWeakField(ma->getFieldName());
}

void ModuleLowering::storeVarBox(const std::string &name, const Val &newBox) {
  pir::LocalId local = CurrentScope->lookup(name);
  if (CurrentScope->inoutType(name) == Type::Box) {
    // What the name is for is the caller's storage, an object's field
    // perhaps: a `__deinit__` the release runs may reach it, and finds the
    // new box there (releaseAfterStore).  The type the name is declared
    // with decides: an assignment narrows its type to the value's class
    // (visitAssignStmt), in a branch not taken too, but the storage holds
    // whatever object of the declared type was put there.
    Val addr = B.load(local, name + ".addr");
    Val old = B.ptrLoad(addr, Type::Box, "old.box");
    const bool after = releaseAfterStore(CurrentScope->inoutPlaceType(name),
                                         variableMayBeReached(name));
    if (!after)
      emitRelease(old);
    B.ptrStore(addr, newBox);
    if (after)
      emitRelease(old);
    return;
  }
  emitRelease(B.load(local, "old.box"));
  B.store(local, newBox);
}

Val ModuleLowering::emitInoutArg(ast::Expr *arg, std::vector<Val> &keep,
                                 bool keepObject) {
  // A call's `edit` result: the address it returns (Sema allows no other
  // call here).
  if (ast::isa<ast::CallExpr>(arg) || ast::isa<ast::MethodCallExpr>(arg))
    return emitCallAddress(arg);
  if (auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(arg)) {
    ast::Expr *recvExpr = ma->getReceiver();
    // A struct's field: its address in the struct's bytes, which are a
    // place of their own, a variable's or a field's (Sema takes no
    // temporary's and no element's).  An object holding them is kept as for
    // a field of its own: an alias that replaces it (`g.h = ...` while
    // `o.h.p.s` is bound) cannot free them.
    if (auto *st = getExprStructType(recvExpr)) {
      int idx = st->fieldIndex(ma->getFieldName());
      assert(idx >= 0 && "Sema should have verified the field exists");
      Val base = emitInoutArg(recvExpr, keep, keepObject);
      if (!base)
        return Val();
      int64_t off = tupleElementOffset(st, static_cast<size_t>(idx));
      return off == 0 ? base : B.ptrAdd(base, Val::i64(off), "elem.addr");
    }
    ast::ClassType *ct = getExprClassType(recvExpr);
    if (!ct) {
      reportInternalError("an 'edit' field of a non-class receiver");
      return Val();
    }
    Val obj;
    if (ast::isa<ast::Identifier>(recvExpr) && !keepObject &&
        !isHeldRead(recvExpr)) {
      // A variable, or `self`: it holds the object for the whole call (the
      // callee cannot reassign the caller's variables), unless another part
      // of the statement may (a held read, noteHeldReads).
      obj = emitExpr(recvExpr);
    } else {
      // Anything else (a chain `a.b.f`, a call, an element) may lose its
      // object during the call: the caller keeps a reference of its own.
      Val box = emitAsShared(recvExpr);
      if (!box)
        return Val();
      keep.push_back(box);
      obj = emitSharedGet(box, "inout.obj");
    }
    if (!obj)
      return Val();
    getOrCreateClass(ct);
    return B.fieldAddr(obj, ct->getName(), ma->getFieldName(),
                       ma->getFieldName() + ".addr");
  }
  // An element of a fixed-size array: its address in the array's bytes,
  // which are a place of their own as a struct's are (Sema takes no
  // temporary's); of a slice, in the array its caller lent (#523).  Either
  // after the index's bounds check.
  if (auto *se = ast::dyn_cast<ast::SubscriptExpr>(arg)) {
    Val base = emitInoutArg(se->getArray(), keep, keepObject);
    if (!base)
      return Val();
    return elementAddressIn(se->getArray(), se->getIndex(), base);
  }
  auto *id = ast::dyn_cast<ast::Identifier>(arg);
  if (!id || !CurrentScope->hasLocal(id->getName())) {
    reportInternalError("an 'edit' argument is not a variable or a field");
    return Val();
  }
  pir::LocalId local = CurrentScope->lookup(id->getName());
  if (CurrentScope->inoutType(id->getName()) != Type::Void)
    return B.load(local, id->getName() + ".addr"); // passed on
  return B.localAddr(local, id->getName() + ".addr");
}

Val ModuleLowering::emitInoutLocal(ast::VarDecl *node) {
  emitInoutBinding(node->getName(), node->getInitExpr(),
                   canonicalizeDeclType(node->getType()));
  return Val();
}

void ModuleLowering::holdObjects(const std::string &name, std::vector<Val> keep,
                                 size_t mark) {
  // The objects of a struct's field and of an `edit` result's storage
  // (noteBorrowedReads, takeInoutResult) come in MemTemps past @p mark and
  // are held the same way; a copy of a value held in memory there
  // (holdObjectsIn) moves into a hidden local of its own.  A copy of a
  // slice's elements an argument took (copySliceToTemporary) is no part of
  // the storage, which is never a `view` parameter's: it goes now.
  std::vector<Scope::VarMeta> &holds = CurrentScope->ObjectHolds[name];
  for (size_t i = mark; i < MemTemps.size(); ++i) {
    const auto &[v, ty, len] = MemTemps[i];
    if (!ty) {
      keep.push_back(v);
      continue;
    }
    if (auto *st = ast::dyn_cast<ast::SliceType>(ty)) {
      releaseSliceCopy(v, len, st);
      continue;
    }
    MemLayout l = memLayout(ty);
    pir::LocalId hold = B.addMemLocal(name + ".obj", l.Size, l.Align);
    B.memCopy(B.localAddr(hold, name + ".obj.addr"), v, Val::i64(l.Size));
    CurrentScope->declare(name + ".obj", hold, ty);
    holds.push_back({hold, ty});
  }
  MemTemps.resize(mark);
  for (const Val &box : keep) {
    pir::LocalId hold = B.addLocal(name + ".obj", Type::Box);
    B.store(hold, box);
    CurrentScope->declare(name + ".obj", hold, ASTCtx.getObjTy());
    holds.push_back({hold, nullptr});
  }
}

void ModuleLowering::emitInoutBinding(const std::string &name, ast::Expr *place,
                                      ast::Type *astTy) {
  std::vector<Val> keep;
  const size_t mark = MemTemps.size();
  Val addr = emitInoutArg(place, keep, /*keepObject=*/true);
  if (!addr)
    return;
  holdObjects(name, std::move(keep), mark);
  pir::LocalId local = B.addLocal(name, Type::Ptr);
  B.store(local, addr);
  // A value held in memory is reached through the address
  // (LoweringMem.cpp).
  ast::Type *placeTy = astTy ? astTy : place->getResolvedType();
  if (ast::isMemType(placeTy)) {
    CurrentScope->declareInout(name, local, Type::Mem, placeTy);
    return;
  }
  CurrentScope->declareInout(name, local, toPIRType(astTy), astTy);
}

Val ModuleLowering::emitPlaceAddress(ast::Expr *place) {
  if (auto *te = ast::dyn_cast<ast::TernaryExpr>(place)) {
    Val cond = emitExpr(te->getCondition());
    if (!cond)
      return Val();
    pir::LocalId addr = B.addLocal("res.addr", Type::Ptr);
    pir::If *s = B.openIf(cond, true);
    B.enter(*s->Then);
    if (Val a = emitPlaceAddress(te->getTrueExpr()))
      B.store(addr, a);
    B.leave();
    B.enter(*s->Else);
    if (Val a = emitPlaceAddress(te->getFalseExpr()))
      B.store(addr, a);
    B.leave();
    return B.load(addr, "res.addr");
  }
  // The objects on the way belong to `self` or to an `edit` parameter,
  // which the caller holds: nothing needs keeping past the address.
  std::vector<Val> keep;
  const size_t mark = MemTemps.size();
  Val addr = emitInoutArg(place, keep);
  releaseAfterCall(keep);
  releaseMemTemps(mark);
  return addr;
}

Val ModuleLowering::emitCallAddress(ast::Expr *call) {
  Emitter.WantAddress = true;
  Val addr = Emitter.visit(call);
  Emitter.WantAddress = false;
  if (addr && addr.Ty != Type::Ptr) {
    reportInternalError("an 'edit' place is a call without an 'edit' result");
    return Val();
  }
  return addr;
}

Val ModuleLowering::loadInoutResult(const Val &addr, ast::Type *astTy) {
  // A value held in memory is used by its address, as a variable's is.
  if (ast::isMemType(astTy))
    return addr;
  ast::Type *ty = canonicalizeDeclType(astTy);
  Type t = toPIRType(ty);
  Val v = B.ptrLoad(addr, t, "res");
  if (t == Type::Box)
    emitRetain(v, /*lend=*/false, ty);
  return v;
}

Val ModuleLowering::takeInoutResult(const Val &addr, ast::Expr *call,
                                    bool wantAddress,
                                    const std::vector<Val> &keep, size_t mark,
                                    const InoutPlaces &places,
                                    const ExprValue &recv) {
  // The storage is the receiver's, or an `edit` argument's, or in an
  // object such storage holds (`b.k` of `b: edit B`): what holds the object
  // it is in (a field reached through objects, a held receiver) and what
  // those places hold now stay held while the address is used.
  if (wantAddress || ast::isMemType(call->getResolvedType())) {
    for (const Val &box : keep)
      MemTemps.emplace_back(box, nullptr);
    if (recv.isOwned())
      MemTemps.emplace_back(recv.V, nullptr);
    for (const auto &[at, ty] : places)
      holdObjectsIn(at, ty);
    return addr;
  }
  Val v = loadInoutResult(addr, call->getResolvedType());
  releaseAfterCall(keep);
  releaseMemTemps(mark);
  releaseIfOwned(recv);
  return v;
}

void ModuleLowering::holdObjectsIn(const Val &addr, ast::Type *ty) {
  if (!reachesObject(ty))
    return;
  if (!ast::isMemType(ty)) {
    Val box = B.ptrLoad(addr, Type::Box, "held.obj");
    emitRetain(box, /*lend=*/false, ty);
    MemTemps.emplace_back(box, nullptr);
    return;
  }
  MemLayout l = memLayout(ty);
  pir::LocalId tmp = B.addMemLocal("held", l.Size, l.Align);
  Val copy = B.localAddr(tmp, "held.addr");
  B.memCopy(copy, addr, Val::i64(l.Size));
  emitMemRetain(copy, ty);
  emitMemMovedOut(copy, ty); // a hold of what it holds, not a value
  MemTemps.emplace_back(copy, ty);
}

void ModuleLowering::releaseAfterCall(const std::vector<Val> &keep) {
  for (const Val &box : keep)
    emitRelease(box);
}

bool ModuleLowering::checkImportedSlot(ast::ClassType *ct, uint32_t slot,
                                       const pir::Signature &sig) {
  const std::string *origin = typeOrigin(ct->getName());
  auto mod = origin ? PL.ByName.find(*origin) : PL.ByName.end();
  const pir::Class *def =
      mod == PL.ByName.end() ? nullptr : mod->second->findClass(ct->getName());
  if (def && mod->second->defines(*def) && slot < def->VTable.size() &&
      def->VTable[slot].Sig == sig)
    return true;
  const std::string what = "a call of slot " + std::to_string(slot) + " of '" +
                           ct->getName() +
                           "' does not match the class's definition in its "
                           "module";
  // The types its interface gives disagree with its code in a way the
  // file's load did not see (docs/design/pkm.md §8.4): the file's fault.
  if (origin && PL.Resolver && PL.Resolver->isLoaded(*origin)) {
    Errs << "error: module '" << *origin << "' ("
         << PL.Resolver->displayPath(*origin)
         << ") has an IFACE section that does not match its CODE: " << what
         << ". Rebuild it from source.\n";
    HadInternalError = true;
    return false;
  }
  reportInternalError(what);
  return false;
}

// static
bool ModuleLowering::hasInoutArm(const ast::MatchStmt *node) {
  return std::any_of(node->getArms().begin(), node->getArms().end(),
                     [](const ast::MatchArm *arm) {
                       return arm->hasBinding() &&
                              arm->getMode() == ast::ParamMode::Inout;
                     });
}

std::optional<pir::LocalId> ModuleLowering::emitMatchPlace(ast::Expr *subject) {
  std::vector<Val> keep;
  const size_t mark = MemTemps.size();
  Val addr = emitInoutArg(subject, keep, /*keepObject=*/true);
  if (!addr)
    return std::nullopt;
  // Released when the match ends, after the write-back, which needs the
  // field's object.
  holdObjects("match.subj", std::move(keep), mark);
  pir::LocalId place = B.addLocal("match.place", Type::Ptr);
  B.store(place, addr);
  return place;
}

bool ModuleLowering::emitMemMatchSubject(ast::MatchStmt *node, const Val &dst,
                                         std::optional<pir::LocalId> &place) {
  if (!hasInoutArm(node)) {
    ast::Expr *subject = node->getSubject();
    if (!ast::holdsDeinit(subject->getResolvedType())) {
      emitMemInit(subject, dst);
      return true;
    }
    // The arms look at a value that runs a `__deinit__` where it is, and
    // nothing counts a value: what the subject's expression made on the way
    // to it (an object a call returned, the value a `view` result is in)
    // stays until the match ends, on every way out of it.
    const size_t mark = MemTemps.size();
    const pir::Block *outer = std::exchange(KeepMemTempsIn, B.block());
    emitMemInit(subject, dst);
    KeepMemTempsIn = outer;
    while (MemTemps.size() > mark) {
      auto [v, ty, len] = MemTemps.back();
      MemTemps.pop_back();
      CurrentScope->PendingMemTemps.emplace_back(v, ty, len);
    }
    return true;
  }
  place = emitMatchPlace(node->getSubject());
  if (!place)
    return false;
  ast::Type *ty = node->getSubject()->getResolvedType();
  B.memCopy(dst, B.load(*place, "subj.addr"), Val::i64(memLayout(ty).Size));
  emitMemRetain(dst, ty);
  // The value stays in its place; the copy is the arms' look at it.
  emitMemMovedOut(dst, ty);
  return true;
}

void ModuleLowering::bindInoutArm(const ast::MatchArm *arm,
                                  pir::LocalId binding, pir::LocalId place,
                                  bool reached, ast::Type *placeTy,
                                  ast::Type *bindTy, int64_t offset,
                                  const Val &header) {
  // A binding that is written back is the value while the arm uses it: a
  // struct with a `__deinit__` in it is the binding's then, as the place
  // has it (the bytes are the place's own, the references the binding
  // retained), and the place's again at the write-back.
  if (ast::isMemType(bindTy) && ast::holdsDeinit(bindTy) &&
      arm->bindingUses() > 0) {
    Val part = B.load(place, "subj.addr");
    if (offset != 0)
      part = B.ptrAdd(part, Val::i64(offset), "subj.part.addr");
    B.memCopy(B.localAddr(binding, "arm.addr"), part,
              Val::i64(memLayout(bindTy).Size));
    emitMemMovedOut(part, bindTy);
  }
  CurrentScope->WriteBacks.push_back(
      {arm, place, binding, placeTy, bindTy, offset, header, {}, reached});
}

void ModuleLowering::emitArmBody(const ast::MatchArm *arm) {
  const auto &stmts = arm->getBody()->getStatements();
  const auto viewEnds = sema::viewHoldEnds(stmts);
  for (size_t i = 0; i <= stmts.size(); ++i) {
    // n's last use is done: the subject is the arm's to use again (Sema),
    // so n goes back now, not when the arm ends (a never-used n holds what
    // the subject does).
    std::vector<Scope::WriteBack> &wbs = CurrentScope->WriteBacks;
    if (i == arm->bindingUses() && !wbs.empty() && wbs.back().Arm == arm) {
      if (i > 0 && !B.isTerminated())
        emitWriteBack(wbs.back());
      wbs.pop_back();
    }
    if (i < stmts.size()) {
      visit(stmts[i]);
      if (!B.isTerminated())
        for (const ast::VarDecl *vd : viewEnds[i])
          endViewHold(vd);
    }
  }
}

void ModuleLowering::emitWriteBack(const Scope::WriteBack &wb) {
  Val place = B.load(wb.Place, "subj.addr");
  // An optional primitive or enum, a value: the binding's present value,
  // or the whole optional where the binding holds it.
  if (ast::isValueOptional(wb.PlaceTy)) {
    Val v = B.load(wb.Binding, "arm.value");
    B.ptrStore(place, ast::isa<ast::OptionalType>(wb.BindTy)
                          ? v
                          : B.some(v, "arm.some"));
    return;
  }
  if (!ast::isMemType(wb.PlaceTy)) {
    // A reference: the binding's object replaces the one there (taken
    // before the old one goes, which may be the same).
    Val box = B.load(wb.Binding, "arm.box");
    emitRetain(box, /*lend=*/false, wb.BindTy);
    Val old = B.ptrLoad(place, Type::Box, "old.box");
    const bool after = releaseAfterStore(wb.PlaceTy, wb.Reached);
    if (!after)
      emitRelease(old);
    B.ptrStore(place, box);
    if (after)
      emitRelease(old);
    return;
  }
  // A value held in memory: the whole value is built around the binding,
  // as a variant or an optional is made, then assigned like any value.
  MemLayout l = memLayout(wb.PlaceTy);
  if (!ast::isMemType(wb.BindTy)) {
    // A scalar or a reference, a variant's one field (a result's, a set
    // value's): the place takes a reference of its own.
    pir::LocalId whole = B.addMemLocal("arm.value", l.Size, l.Align);
    Val value = B.localAddr(whole, "arm.value.addr");
    B.memZero(value, Val::i64(l.Size));
    B.ptrStore(value, wb.Header);
    Val at = B.ptrAdd(value, Val::i64(wb.Offset), "arm.part.addr");
    if (ast::isCountedRef(wb.BindTy)) {
      Val box = B.load(wb.Binding, "arm.box");
      emitRetain(box, /*lend=*/false, wb.BindTy);
      B.ptrStore(at, box);
    } else {
      B.ptrStore(at, B.load(wb.Binding, "arm.value"));
    }
    const Val old = emitMemSetAside(place, wb.PlaceTy, wb.Reached);
    B.memCopy(place, value, Val::i64(l.Size));
    if (old)
      emitMemRelease(old, wb.PlaceTy);
    return;
  }
  if (!wb.Tags.empty()) {
    // A tagged union of several of the place's cases: each of its cases
    // moved to the place's variant, the references retained first.
    ast::EnumType *bet = payloadEnum(wb.BindTy);
    ast::EnumType *pet = payloadEnum(wb.PlaceTy);
    pir::LocalId whole = B.addMemLocal("arm.value", l.Size, l.Align);
    Val value = B.localAddr(whole, "arm.value.addr");
    B.memZero(value, Val::i64(l.Size));
    Val bound = B.localAddr(wb.Binding, "arm.addr");
    emitMemRetain(bound, wb.BindTy);
    pir::Switch *s = B.openSwitch(B.ptrLoad(bound, Type::I64, "arm.tag"));
    for (auto [from, to] : wb.Tags) {
      B.enter(B.addCase(s, Val::i64(from)));
      B.ptrStore(value, Val::i64(to));
      if (ast::StructType *pl = bet->getPayload(static_cast<size_t>(from))) {
        const int64_t into = variantPayloadOffset(pet, static_cast<size_t>(to));
        const int64_t at = variantPayloadOffset(bet, static_cast<size_t>(from));
        B.memCopy(B.ptrAdd(value, Val::i64(into), "arm.part.addr"),
                  B.ptrAdd(bound, Val::i64(at), "arm.from.addr"),
                  Val::i64(memLayout(pl).Size));
      }
      B.leave();
    }
    const Val old = emitMemSetAside(place, wb.PlaceTy, wb.Reached);
    B.memCopy(place, value, Val::i64(l.Size));
    // The value is the place's again (as below).
    emitMemMovedOut(bound, wb.BindTy);
    if (old)
      emitMemRelease(old, wb.PlaceTy);
    return;
  }
  Val part = B.localAddr(wb.Binding, "arm.addr");
  Val value = part;
  if (wb.Header) {
    pir::LocalId whole = B.addMemLocal("arm.value", l.Size, l.Align);
    value = B.localAddr(whole, "arm.value.addr");
    B.memZero(value, Val::i64(l.Size));
    B.ptrStore(value, wb.Header);
    Val at = B.ptrAdd(value, Val::i64(wb.Offset), "arm.part.addr");
    B.memCopy(at, part, Val::i64(memLayout(wb.BindTy).Size));
    part = at;
  }
  emitMemRetain(part, wb.BindTy);
  const Val old = emitMemSetAside(place, wb.PlaceTy, wb.Reached);
  B.memCopy(place, value, Val::i64(l.Size));
  // The value is the place's again (bindInoutArm).
  emitMemMovedOut(B.localAddr(wb.Binding, "arm.addr"), wb.BindTy);
  if (old)
    emitMemRelease(old, wb.PlaceTy);
}

} // namespace paykan::lowering
