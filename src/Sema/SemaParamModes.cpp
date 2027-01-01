// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The rules of `view` and `edit` parameters, of any type
// (docs/language/03-functions.md, "Parameter modes"): overrides,
// and the arguments an `edit` parameter takes, none of them overlapping
// anything else the call borrows, nor what it borrows written by a call in
// a later argument (Exclusivity); and of local borrows
// (docs/language/02-basics.md, "Local borrows").  Assignments to a
// `view` parameter or local are checked with `let` locals'
// (Sema::checkReassignable).

#include "Names.h"
#include "Sema.h"
#include "SemaInternal.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace paykan {
namespace sema {

std::vector<const ast::UnaryExpr *> detail::movesIn(const ast::Expr *e) {
  std::vector<const ast::UnaryExpr *> found;
  const std::function<void(const ast::Expr *)> walk = [&](const ast::Expr *x) {
    if (!x || ast::isa<ast::LambdaExpr>(x))
      return;
    if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(x)) {
      if (u->getOpcode() == ast::UnaryOpcode::Move)
        found.push_back(u);
      walk(u->getOperand());
    } else if (const auto *te = ast::dyn_cast<ast::TryExpr>(x)) {
      walk(te->getOperand());
    } else if (const auto *b = ast::dyn_cast<ast::BinaryExpr>(x)) {
      walk(b->getLHS());
      walk(b->getRHS());
    } else if (const auto *t = ast::dyn_cast<ast::TernaryExpr>(x)) {
      walk(t->getCondition());
      walk(t->getTrueExpr());
      walk(t->getFalseExpr());
    } else if (const auto *c = ast::dyn_cast<ast::CallExpr>(x)) {
      for (const ast::Expr *a : c->getArguments())
        walk(a);
    } else if (const auto *m = ast::dyn_cast<ast::MethodCallExpr>(x)) {
      walk(m->getReceiver());
      for (const ast::Expr *a : m->getArguments())
        walk(a);
    } else if (const auto *v = ast::dyn_cast<ast::CallValueExpr>(x)) {
      walk(v->getCallee());
      for (const ast::Expr *a : v->getArguments())
        walk(a);
    } else if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(x)) {
      walk(ma->getReceiver());
    } else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(x)) {
      walk(se->getArray());
      walk(se->getIndex());
    } else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(x)) {
      walk(ti->getTuple());
    } else if (const auto *al = ast::dyn_cast<ast::ArrayLiteralExpr>(x)) {
      for (const ast::Expr *a : al->getElements())
        walk(a);
    } else if (const auto *tl = ast::dyn_cast<ast::TupleLiteralExpr>(x)) {
      for (const ast::Expr *a : tl->getElements())
        walk(a);
    }
  };
  walk(e);
  return found;
}

namespace {

/// The storage @p e names when it is a variable or a chain of fields, tuple
/// elements and array elements on one (`k`, `self.n`, `a.b.n`, `t.0`,
/// `xs[1].n`, a fixed-size array's or a slice's); "" for anything else.  An
/// element whose index is not a literal is any of them: its path is the whole
/// array's, and @p whole is set, since a part of it is in any element
/// (`xs[i].n` is `xs`).
std::string placePath(const ast::Expr *e, bool &whole) {
  if (const auto *id = ast::dyn_cast<ast::Identifier>(e))
    return id->getName();
  if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    std::string base = placePath(se->getArray(), whole);
    const auto *lit = ast::dyn_cast<ast::IntegerLiteral>(se->getIndex());
    const ast::Type *arrTy = se->getArray()->getResolvedType();
    if (base.empty() || whole || !lit ||
        !(ast::isa<ast::FixedArrayType>(arrTy) ||
          ast::isa<ast::SliceType>(arrTy))) {
      whole = true;
      return base;
    }
    return base + "[" + std::to_string(lit->getValue()) + "]";
  }
  // A tuple's element, `t.0`: a part of the tuple, as a field is.
  if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
    std::string base = placePath(ti->getTuple(), whole);
    return base.empty() || whole ? base
                                 : base + "." + std::to_string(ti->getIndex());
  }
  const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e);
  if (!ma)
    return "";
  std::string base = placePath(ma->getReceiver(), whole);
  return base.empty() || whole ? base : base + "." + ma->getFieldName();
}

std::string placePath(const ast::Expr *e) {
  bool whole = false;
  return placePath(e, whole);
}

/// Whether places @p a and @p b share storage: the same, or one a field or
/// element chain on the other (`b` and `b.n`, `xs` and `xs[1].n`, not `b.c`
/// and `b.n`, nor `xs[0]` and `xs[1]`).
bool overlaps(const std::string &a, const std::string &b) {
  const std::string &shorter = a.size() < b.size() ? a : b;
  const std::string &longer = a.size() < b.size() ? b : a;
  return longer.compare(0, shorter.size(), shorter) == 0 &&
         (longer.size() == shorter.size() || longer[shorter.size()] == '.' ||
          longer[shorter.size()] == '[');
}

/// Whether the elements of @p arg are held as a slice @p param's are (by
/// value, `view` or `edit`); true when @p param is no slice.
bool sameElementMode(const ast::Type *arg, const ast::Type *param) {
  const auto *ps = ast::dyn_cast<ast::SliceType>(param);
  if (!ps)
    return true;
  if (const auto *af = ast::dyn_cast<ast::FixedArrayType>(arg))
    return af->getElemMode() == ps->getElemMode();
  const auto *as = ast::dyn_cast<ast::SliceType>(arg);
  return !as || as->getElemMode() == ps->getElemMode();
}

/// One place a call borrows: an argument's, or the receiver's.
struct CallUse {
  std::string Path;
  std::string What;  // "passed to 'edit' parameter 'm'", ...
  std::string Param; // the parameter's name; "" for the receiver
  bool Writes = false;
  bool EditParam = false; // passed to an `edit` parameter
};

/// Why @p use cannot share storage with @p earlier in one call; "" if it can.
std::string callConflict(const CallUse &earlier, const CallUse &use) {
  if ((!earlier.Writes && !use.Writes) || !overlaps(earlier.Path, use.Path))
    return "";
  if (earlier.Path == use.Path) {
    if (earlier.EditParam && use.EditParam)
      return "'" + use.Path + "' is passed to two 'edit' parameters ('" +
             earlier.Param + "' and '" + use.Param + "')";
    return "'" + use.Path + "' is " + earlier.What + "; it cannot also be " +
           use.What;
  }
  return "'" + use.Path + "' " +
         (use.Path.size() > earlier.Path.size() ? "is part of '"
                                                : "contains '") +
         earlier.Path + "', " + earlier.What + "; it cannot also be " +
         use.What;
}

/// The places a call's receiver and earlier arguments borrow, in the order
/// they came, by the variable each starts at: only places that start at the
/// same variable can overlap (`b` and `b.n`, `xs` and `xs[1].n`), so an
/// argument is compared with those alone, and a call of n arguments costs
/// no n^2 comparisons (#515).
class CallUses {
  std::deque<CallUse> Uses;
  std::unordered_map<std::string_view, std::vector<const CallUse *>> ByRoot;

  /// The variable @p path starts at.
  static std::string_view root(const std::string &path) {
    return std::string_view(path).substr(0, path.find_first_of(".["));
  }

public:
  /// The first reason any of @p mine, one argument's places, cannot share
  /// storage with the places added before.
  std::string conflictWith(const std::vector<CallUse> &mine) const {
    for (const CallUse &use : mine)
      if (auto it = ByRoot.find(root(use.Path)); it != ByRoot.end())
        for (const CallUse *e : it->second)
          if (std::string why = callConflict(*e, use); !why.empty())
            return why;
    return "";
  }
  /// Adds @p mine, one argument's (or the receiver's) places.
  void add(std::vector<CallUse> mine) {
    for (CallUse &use : mine) {
      const CallUse &kept = Uses.emplace_back(std::move(use));
      ByRoot[root(kept.Path)].push_back(&kept);
    }
  }
};

/// A place a call borrows until it runs: what it passes as argument @c Arg
/// to a `view` parameter, or (no @c Arg) its receiver, a struct, for a
/// `view fn`.  No call in an argument after it may write it.
struct Lent {
  std::string Path;
  std::optional<size_t> Arg;
};

/// Why @p path, which a call of @p writer in a later argument writes (passed
/// to its `edit` parameter @p param, or, with no @p param, the receiver of
/// @p writer, a method that may change it), cannot share storage with
/// @p lent, borrowed by a call of @p callee with @p modes; "" if it can.
std::string nestedConflict(const Lent &lent, const ast::ParamModes &modes,
                           const std::string &callee, const std::string &path,
                           const std::string &writer,
                           const std::optional<std::string> &param) {
  if (!overlaps(lent.Path, path))
    return "";
  std::string why = "'" + path + "' ";
  if (path == lent.Path)
    why += "is ";
  else
    why += (path.size() > lent.Path.size() ? "is part of '" : "contains '") +
           lent.Path + "', ";
  if (lent.Arg)
    why += "passed to 'view' parameter '" + modes.name(*lent.Arg) + "' of '" +
           callee + "'; a later argument";
  else
    why += "the receiver of 'view fn " + callee + "'; an argument";
  why += " of '" + callee + "' cannot ";
  if (param)
    why += "pass it to 'edit' parameter '" + *param + "' of '" + writer + "'";
  else
    why += "call '" + writer + "' on it (not a 'view fn')";
  return why;
}

/// The calls evaluating @p e makes, @p e among them, in the order they run:
/// not those in a lambda's body, which runs only when the lambda is called.
void callsIn(const ast::Expr *e, std::vector<const ast::Expr *> &out) {
  if (!e)
    return;
  auto all = [&](const std::vector<ast::Expr *> &es) {
    for (const ast::Expr *x : es)
      callsIn(x, out);
  };
  switch (e->getKind()) {
  case ast::ASTNode::NK_UnaryExpr:
    callsIn(ast::cast<ast::UnaryExpr>(e)->getOperand(), out);
    break;
  case ast::ASTNode::NK_TryExpr:
    callsIn(ast::cast<ast::TryExpr>(e)->getOperand(), out);
    break;
  case ast::ASTNode::NK_BinaryExpr:
    callsIn(ast::cast<ast::BinaryExpr>(e)->getLHS(), out);
    callsIn(ast::cast<ast::BinaryExpr>(e)->getRHS(), out);
    break;
  case ast::ASTNode::NK_CallExpr:
    all(ast::cast<ast::CallExpr>(e)->getArguments());
    out.push_back(e);
    break;
  case ast::ASTNode::NK_CallValueExpr:
    callsIn(ast::cast<ast::CallValueExpr>(e)->getCallee(), out);
    all(ast::cast<ast::CallValueExpr>(e)->getArguments());
    out.push_back(e);
    break;
  case ast::ASTNode::NK_MethodCallExpr:
    callsIn(ast::cast<ast::MethodCallExpr>(e)->getReceiver(), out);
    all(ast::cast<ast::MethodCallExpr>(e)->getArguments());
    out.push_back(e);
    break;
  case ast::ASTNode::NK_TernaryExpr: {
    const auto *t = ast::cast<ast::TernaryExpr>(e);
    callsIn(t->getCondition(), out);
    callsIn(t->getTrueExpr(), out);
    callsIn(t->getFalseExpr(), out);
    break;
  }
  case ast::ASTNode::NK_MemberAccessExpr:
    callsIn(ast::cast<ast::MemberAccessExpr>(e)->getReceiver(), out);
    break;
  case ast::ASTNode::NK_ArrayLiteralExpr:
    all(ast::cast<ast::ArrayLiteralExpr>(e)->getElements());
    break;
  case ast::ASTNode::NK_SubscriptExpr:
    callsIn(ast::cast<ast::SubscriptExpr>(e)->getArray(), out);
    callsIn(ast::cast<ast::SubscriptExpr>(e)->getIndex(), out);
    break;
  case ast::ASTNode::NK_TupleLiteralExpr:
    all(ast::cast<ast::TupleLiteralExpr>(e)->getElements());
    break;
  case ast::ASTNode::NK_TupleIndexExpr:
    callsIn(ast::cast<ast::TupleIndexExpr>(e)->getTuple(), out);
    break;
  default: // a name, a literal, a lambda
    break;
  }
}

} // namespace

bool Sema::checkNoInoutCell(ast::ParamMode mode, ast::Type *ty,
                            const std::string &what, ast::SourceLocation loc) {
  if (mode != ast::ParamMode::Inout || !ty ||
      !ast::isa<ast::AtomicType>(ast::stripOptional(ty)))
    return true;
  error(loc, what + " is 'edit': an 'atomic' cell is never lent by address; "
                    "borrow it with 'view', which its operations go through");
  return false;
}

void Sema::declareParams(const ast::FuncDecl *fn,
                         const std::vector<ast::Type *> &types) {
  for (size_t i = 0; i < fn->getParams().size(); ++i) {
    const ast::Param &p = fn->getParams()[i];
    CurrentScope->declare(p.getName(), types[i], p.Qual);
    declareParamWritten(p);
  }
  CurrentResult = {fn->getResultMode(), fn, CurrentScope};
  for (const ast::Param &p : fn->getParams())
    checkNoInoutCell(p.Mode, p.ParamType, "parameter '" + p.getName() + "'",
                     fn->getLocation());
  for (const ast::Param &p : fn->getParams())
    if (p.Mode != ast::ParamMode::Value)
      CurrentScope->Kinds[p.getName()] =
          p.Mode == ast::ParamMode::View ? VarKind::View : VarKind::Inout;
}

std::string Sema::inoutPlaceError(const ast::Expr *place,
                                  const std::string &use, bool letRootOk) {
  // A `view` element, or a part of one, only reads what it names
  // (docs/language/09-arrays.md, "Borrowed elements").
  if (const ast::Expr *el = borrowedElementOf(place, ast::ParamMode::View))
    return "'" + placeText(el) + "' is a 'view' element; it cannot be " + use;
  // An `edit` element names a place of its own, which it writes unless it
  // is reached through something read-only (a `view` of it).  That a tuple
  // holds it is no matter: the place is not the tuple's.
  if (const ast::Expr *holder = editElementHolder(place)) {
    std::string why = frozenPlace(holder);
    if (!why.empty())
      why += "; its 'edit' elements cannot be " + use;
    return why;
  }
  // A cell is reached by its operations, never by address.
  if (ast::isa<ast::Identifier>(place) ||
      ast::isa<ast::MemberAccessExpr>(place) ||
      ast::isa<ast::SubscriptExpr>(place))
    if (isAtomicPlace(place))
      return "'" + placeText(place) +
             "' is 'atomic': it has no address and "
             "cannot be " +
             use;
  // A struct's field is in the struct's own bytes: it is a place where the
  // struct is one (a variable, a field of an object or of another struct,
  // an element of a fixed-size array, an `edit` result), not in a
  // temporary, which dies with the statement.
  const ast::Expr *root = place; // the variable (or field) holding it
  for (const ast::Expr *e = place;;) {
    const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e);
    if (!ma || !ast::isa<ast::StructType>(ma->getReceiver()->getResolvedType()))
      break;
    const ast::Expr *recv = ma->getReceiver();
    if (ast::isa<ast::SubscriptExpr>(recv) ||
        isEditElement(ast::dyn_cast<ast::TupleIndexExpr>(recv)))
      return inoutPlaceError(recv, use, letRootOk);
    if (ast::isa<ast::TupleIndexExpr>(recv))
      return "a field of a struct held in a tuple cannot be " + use +
             ": tuples are immutable";
    if (!ast::isa<ast::Identifier>(recv) &&
        !ast::isa<ast::MemberAccessExpr>(recv) && !isInoutResult(recv))
      return "a field of a struct that is not a variable or a field (a "
             "temporary, which dies with the statement) cannot be " +
             use;
    e = root = recv;
  }
  // A tuple's element is no place either, tuples being immutable.  Only an
  // `edit` result gets here with one: the other uses take a variable, a
  // field or an element.
  if (ast::isa<ast::TupleIndexExpr>(place))
    return "an element of a tuple cannot be " + use + ": tuples are immutable";
  // A fixed-size array's element is in the array's own bytes, as a struct's
  // field is in the struct's: a place where the array is one.  A slice's
  // are in the array its caller lends for the call, a place where the slice
  // is an `edit` one.
  if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(place)) {
    const ast::Expr *arr = se->getArray();
    const ast::Type *arrTy = arr->getResolvedType();
    const auto *slice = ast::dyn_cast<ast::SliceType>(arrTy);
    const auto *fixed = ast::dyn_cast<ast::FixedArrayType>(arrTy);
    if (!slice && !fixed)
      return "a character of a string cannot be " + use;
    if (!ast::isa<ast::Identifier>(arr) &&
        !ast::isa<ast::MemberAccessExpr>(arr) &&
        !ast::isa<ast::SubscriptExpr>(arr) &&
        !ast::isa<ast::TupleIndexExpr>(arr) && !isInoutResult(arr))
      return "an element of an array that is not a variable or a field (a "
             "temporary, which dies with the statement) cannot be " +
             use;
    // An element declared `shared` (#368) is its object's form: an
    // immutable one is never changed, nor a frozen one.  A result's form is
    // its success's: an arm binding one of its errors changes that error,
    // which takes no qualifier.
    if (const ast::Qualifier q =
            slice ? slice->getElemQual() : fixed->getElemQual();
        !q.isUnique() && !(q.Form == ast::QualForm::Shared && q.Mutable) &&
        !InoutArmBindsError)
      return "element '" + placeText(place) + "' is a '" +
             qualifiedName(q, se->getResolvedType()) +
             "', which nothing changes, so it cannot be " + use;
    return inoutPlaceError(arr, use, letRootOk);
  }
  const auto *id = ast::dyn_cast<ast::Identifier>(root);
  // A value type's method has the receiver's storage for `self`, which an
  // `edit` may name (unless it is read-only, which frozenPlace reports
  // below); a class method's is its object.
  if (id && id->getName() == names::kSelf &&
      !(CurrentClassCtx && CurrentClassCtx->value()))
    return "'self' cannot be " + use +
           ": the method would no longer know its object";
  if (id && varKind(id->getName()) == VarKind::Let && !letRootOk)
    // It could be reassigned through the other name, unless that name is
    // read-only as well (letRootOk).
    return "'" + id->getName() + "' is declared with 'let' and cannot be " +
           use;
  if (id && varKind(id->getName()) == VarKind::ForVar)
    return "'" + id->getName() +
           "' is the variable of a 'for' loop and "
           "cannot be " +
           use;
  // A capture, a weak one too, is the lambda's read-only copy: said first.
  if (id && (varKind(id->getName()) == VarKind::Captured ||
             varKind(id->getName()) == VarKind::CapturedWeak))
    return "'" + id->getName() +
           "' is captured by copy by the function, and the copy is read-only; "
           "it cannot be " +
           use;
  // A weak reference is not a place a strong reference could be written to.
  if (id && (varKind(id->getName()) == VarKind::Weak ||
             varKind(id->getName()) == VarKind::WeakView))
    return "'" + id->getName() + "' is a 'weak' reference and cannot be " + use;
  if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(place))
    if (const auto *ct =
            ast::dyn_cast<ast::ClassType>(ma->getReceiver()->getResolvedType());
        ct && ct->isWeakField(ma->getFieldName()))
      return "field '" + ma->getFieldName() + "' of class '" + ct->getName() +
             "' is a 'weak' reference and cannot be " + use;
  // Replacing what an object's field holds changes the object, as an
  // assignment to the field does: its holder is written, whatever the
  // field's own form (a `shared` field of an immutable object, #368).
  // (A unique field is immutable under an immutable holder already.)
  if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(place);
      ma && qualifierOf(ma).Form != ast::QualForm::Unique &&
      ast::isa<ast::ClassType>(ast::stripOptional(
          const_cast<ast::Expr *>(ma->getReceiver())->getResolvedType())))
    if (std::string why = frozenPlace(ma->getReceiver()); !why.empty())
      return why + "; its field '" + ma->getFieldName() + "' cannot be " + use;
  std::string why = frozenPlace(place);
  if (!why.empty())
    why += "; it cannot be " + use;
  return why;
}

bool Sema::checkLocalBorrow(const ast::VarDecl *node) {
  const std::string &name = node->getName();
  switch (node->getMode()) {
  case ast::ParamMode::Value:
    return true;
  case ast::ParamMode::View:
    // A `view` local reads its initializer, which may be any expression: a
    // copy of a value type, the same object, string or array otherwise.
    CurrentScope->Kinds[name] = VarKind::ViewLocal;
    return true;
  case ast::ParamMode::Inout:
    break;
  }
  // An `edit` local is another name for a variable or a field, of exactly
  // its type: an assignment to it writes there.
  const ast::Expr *place = node->getInitExpr();
  const std::string local = "'edit' local '" + name + "'";
  ast::Type *placeTy = place ? place->getResolvedType() : nullptr;
  std::string msg;
  if (!placeTy || !node->getType())
    return false; // the initializer's error was reported
  if (!ast::isa<ast::Identifier>(place) &&
      !ast::isa<ast::MemberAccessExpr>(place) &&
      !ast::isa<ast::SubscriptExpr>(place) && !isInoutResult(place) &&
      !editElementHolder(place))
    msg = local + " must name a variable or a field";
  else if (!typesEqual(placeTy, node->getType()))
    msg = local + " has type '" + typeName(node->getType()) +
          "', but what it names has type '" + typeName(placeTy) + "'";
  else
    msg = inoutPlaceError(place, "named by " + local);
  CurrentScope->Kinds[name] = VarKind::Inout;
  if (msg.empty())
    return true;
  error(place->getLocation(), msg);
  return false;
}

bool Sema::checkEditElement(ast::Expr *elem, ast::Type *elemTy, size_t index,
                            const ast::Type *whole) {
  ast::Type *ty = elem->getResolvedType();
  if (!ty || !elemTy)
    return false; // the element's own error was reported
  // Another name for a variable or a field, of exactly its type, as an
  // `edit` local is (docs/language/09-arrays.md, "Borrowed elements").
  const std::string what =
      "'edit' element " + std::to_string(index) +
      (whole ? " of '" + typeName(const_cast<ast::Type *>(whole)) + "'" : "");
  std::string msg;
  if (!ast::isa<ast::Identifier>(elem) &&
      !ast::isa<ast::MemberAccessExpr>(elem) &&
      !ast::isa<ast::SubscriptExpr>(elem) && !isInoutResult(elem) &&
      !editElementHolder(elem))
    msg = what + " must name a variable or a field";
  else if (!typesEqual(ty, elemTy))
    msg = what + " has type '" + typeName(elemTy) +
          "', but what it names has type '" + typeName(ty) + "'";
  else
    msg = inoutPlaceError(elem, "named by an 'edit' element");
  if (msg.empty())
    if (std::string why = wholeSelfLent(elem); !why.empty())
      msg = "'self' cannot be named by an 'edit' element: " + why;
  if (!msg.empty()) {
    error(elem->getLocation(), msg);
    return false;
  }
  // A borrow of a cell would reach its contents with no lock.
  if (!checkNotMutex(elem, elem->getLocation()) ||
      !checkParallelWrite(elem, nullptr, "named by an 'edit' element",
                          elem->getLocation()))
    return false;
  elem->setChangedByCall(true);
  return true;
}

void Sema::elementPlaces(const ast::Expr *elem, const ast::Type *elemTy,
                         ast::ParamMode mode, const std::string &at,
                         std::vector<ElementPlace> &out) {
  if (!elem)
    return;
  std::vector<std::string> paths;
  if (mode != ast::ParamMode::Value) {
    borrowedPaths(elem, paths);
    for (std::string &path : paths)
      out.push_back({std::move(path), mode == ast::ParamMode::Inout, mode, at,
                     elem->getLocation()});
    return;
  }
  if (!elemTy || !ast::holdsBorrow(elemTy))
    return;
  if (ast::isa<ast::ArrayLiteralExpr>(elem) ||
      ast::isa<ast::TupleLiteralExpr>(elem)) {
    literalPlaces(elem, at, out);
    return;
  }
  // One passed on names what its own elements do, under its own name; an
  // owned array viewed in place (`[Str; 2]` into `[view Str; 2]`) is read.
  const ast::Type *own = elem->getResolvedType();
  borrowedPaths(elem, paths);
  for (std::string &path : paths)
    out.push_back({std::move(path), own && ast::holdsEditElement(own), mode, at,
                   elem->getLocation()});
}

void Sema::literalPlaces(const ast::Expr *literal, const std::string &at,
                         std::vector<ElementPlace> &out) {
  const ast::Type *ty = literal->getResolvedType();
  auto index = [&](size_t i) {
    return at.empty() ? std::to_string(i) : at + "." + std::to_string(i);
  };
  if (const auto *al = ast::dyn_cast<ast::ArrayLiteralExpr>(literal)) {
    const auto *ft = ty ? ast::dyn_cast<ast::FixedArrayType>(ty) : nullptr;
    for (size_t i = 0; ft && i < al->getNumElements(); ++i)
      elementPlaces(al->getElements()[i], ft->getElementType(),
                    ft->getElemMode(), index(i), out);
  } else if (const auto *tl = ast::dyn_cast<ast::TupleLiteralExpr>(literal)) {
    const auto *tt = ty ? ast::dyn_cast<ast::TupleType>(ty) : nullptr;
    for (size_t i = 0;
         tt && tt->getArity() == tl->getNumElements() && i < tt->getArity();
         ++i)
      elementPlaces(tl->getElements()[i], tt->getElementType(i),
                    tt->getElemMode(i), index(i), out);
  }
}

namespace {

/// How a place the element at index path @p at, in mode @p mode, names is
/// named, for a conflict's message.
std::string namedBy(ast::ParamMode mode, const std::string &at,
                    const std::string &of = "") {
  const std::string element =
      mode == ast::ParamMode::Value
          ? "the borrowed elements of element " + at
          : "'" + std::string(ast::paramModeName(mode)) + "' element " + at;
  return "named by " + element + of;
}

} // namespace

bool Sema::checkElementsNameOnce(const ast::Expr *literal) {
  // Each element's places against those of the elements before it: a
  // literal in it compared its own already, so each pair is compared at
  // the innermost literal that holds both.
  std::vector<std::vector<ElementPlace>> each;
  {
    std::vector<ElementPlace> all;
    literalPlaces(literal, "", all);
    for (ElementPlace &p : all) {
      const size_t i = std::stoul(p.At.substr(0, p.At.find('.')));
      if (each.size() <= i)
        each.resize(i + 1);
      each[i].push_back(std::move(p));
    }
  }
  CallUses uses;
  for (std::vector<ElementPlace> &places : each) {
    std::vector<CallUse> mine;
    mine.reserve(places.size());
    for (const ElementPlace &p : places)
      mine.push_back({p.Path, namedBy(p.Mode, p.At), "", p.Writes});
    if (std::string msg = uses.conflictWith(mine); !msg.empty()) {
      error(places.front().Loc, msg + "; an 'edit' element is the one name of "
                                      "its place while it is borrowed");
      return false;
    }
    uses.add(std::move(mine));
  }
  return true;
}

bool Sema::checkOverrideModes(const ast::FuncDecl *method,
                              const ast::MethodDecl *base) {
  // The mode decides how the argument is passed (`edit`: by address) and
  // what a caller may pass, through the base or the subclass alike.
  bool ok = true;
  const auto &params = method->getParams();
  for (size_t i = 0; i < params.size() && i < base->getNumParams(); ++i) {
    ast::ParamMode want = base->getParamModes().mode(i);
    if (params[i].Mode == want)
      continue;
    std::string msg = "override of '" + method->getName() + "' must ";
    msg += want == ast::ParamMode::Value
               ? std::string("not add '") + ast::paramModeName(params[i].Mode) +
                     "' to"
               : std::string("keep '") + ast::paramModeName(want) + "' on";
    error(method->getLocation(),
          msg + " parameter '" + params[i].getName() + "'");
    ok = false;
  }
  // So is how the result is returned (a borrow is not a copy).
  ast::ParamMode want = base->getParamModes().Result;
  if (method->getResultMode() != want) {
    error(method->getLocation(),
          want == ast::ParamMode::Value
              ? "override of '" + method->getName() +
                    "' cannot return a borrow: the method it overrides "
                    "returns a copy"
              : "override of '" + method->getName() + "' must return '" +
                    ast::paramModeName(want) +
                    "', like the method it overrides");
    ok = false;
  }
  return ok;
}

void Sema::borrowedPaths(const ast::Expr *e, std::vector<std::string> &out) {
  if (const auto *te = ast::dyn_cast<ast::TernaryExpr>(e)) {
    borrowedPaths(te->getTrueExpr(), out);
    borrowedPaths(te->getFalseExpr(), out);
  } else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    // An array's element (a fixed-size array's or a slice's), or the whole
    // of what holds it (a string's, or an `edit` result's).
    // (An array that was not typed is an error reported already.)
    ast::Type *arrayTy = se->getArray()->getResolvedType();
    std::string path = arrayTy && (ast::isa<ast::FixedArrayType>(arrayTy) ||
                                   ast::isa<ast::SliceType>(arrayTy))
                           ? placePath(e)
                           : std::string();
    if (!path.empty())
      out.push_back(std::move(path));
    else
      borrowedPaths(se->getArray(), out);
  } else if (const BorrowResult *r = borrowResultOf(e)) {
    for (const ast::Expr *from : r->From)
      borrowedPaths(from, out);
  } else if (std::string path = placePath(e); !path.empty()) {
    out.push_back(std::move(path));
  }
}

bool Sema::checkInoutArgs(const ast::Expr *call, const ast::ParamModes &modes,
                          const std::vector<ast::Type *> &paramTys,
                          const std::vector<ast::Expr *> &args,
                          const std::string &callee, const ast::Expr *receiver,
                          const ast::MethodDecl *method) {
  bool ok = true;
  // Exclusivity: what each `edit` argument names may not share storage
  // with anything else the call borrows, the receiver included: another
  // `edit` argument, a `view` one, or the receiver of a method that may
  // change it, or of a `view fn`.  Places are compared as written, so
  // different chains that might reach the same object at run time (`a.n`
  // and `b.n`) are not checked, and a plain parameter is a copy.
  CallUses uses;
  // What the call writes, for the calls it is an argument of; what it
  // borrows until it runs, which no call in a later argument may write; and
  // the arguments whose own conflict or type error was reported.
  std::vector<CallWrite> writes;
  std::vector<Lent> lent;
  std::vector<size_t> reported;
  // A struct's method that may change `self` changes the receiver's
  // storage, which the lowering must know of (ast::Expr::isChangedByCall).
  if (receiver && method && !method->isView() &&
      ast::dyn_cast<ast::StructType>(receiver->getResolvedType())) {
    const_cast<ast::Expr *>(receiver)->setChangedByCall(true);
    // A buffer has rules of its own (checkParallelBufferCall).
    if (!bufferElementType(receiver->getResolvedType()) &&
        !checkParallelWrite(receiver, nullptr,
                            "changed by '" + method->getName() + "'",
                            receiver->getLocation()))
      ok = false;
  }
  // A method that changes an object may replace a value a `match` binding
  // looks at in it (#378): the receiver, or what holds it.
  if (receiver && method && !method->isView() &&
      !ast::dyn_cast<ast::StructType>(receiver->getResolvedType()) &&
      !checkNotLookedAt(receiver, "changed by '" + method->getName() + "'",
                        receiver->getLocation()))
    ok = false;
  if (receiver && method) {
    std::vector<std::string> paths;
    borrowedPaths(receiver, paths);
    // A struct's `view fn` reads its receiver's storage where it is.
    const bool lends = method->isView() &&
                       ast::isa<ast::StructType>(receiver->getResolvedType());
    const std::string what =
        method->isView() ? "the receiver of 'view fn " + callee + "'"
                         : "the receiver of '" + callee + "' (not a 'view fn')";
    std::vector<CallUse> recv;
    recv.reserve(paths.size());
    for (std::string &path : paths) {
      if (!method->isView())
        writes.push_back({path, callee, std::nullopt, receiver, false});
      if (lends && !args.empty())
        lent.push_back({path, std::nullopt});
      recv.push_back({std::move(path), what, "", !method->isView()});
    }
    uses.add(std::move(recv));
  }
  for (size_t i = 0; i < args.size() && i < paramTys.size(); ++i) {
    ast::Expr *arg = args[i];
    ast::Type *argTy = arg->getResolvedType();
    // An argument of the wrong type was reported by the call's own check.
    if (!argTy || !isAssignable(paramTys[i], argTy)) {
      reported.push_back(i);
      continue;
    }
    // `move x` (the prototype) writes x: it may not share storage with
    // what the call borrows, before or after it.
    if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(arg);
        u && u->getOpcode() == ast::UnaryOpcode::Move &&
        modes.mode(i) == ast::ParamMode::Value) {
      std::vector<std::string> paths;
      borrowedPaths(u->getOperand(), paths);
      std::vector<CallUse> mine;
      mine.reserve(paths.size());
      // A callee whose declaration gives no names (a method's modes) has
      // its parameters numbered.
      const std::string pname = modes.name(i).empty()
                                    ? std::to_string(i + 1)
                                    : "'" + modes.name(i) + "'";
      for (std::string &path : paths)
        mine.push_back({std::move(path), "moved into parameter " + pname,
                        modes.name(i), true});
      std::string msg = uses.conflictWith(mine);
      uses.add(std::move(mine));
      if (!msg.empty()) {
        error(arg->getLocation(), msg);
        reported.push_back(i);
        ok = false;
      }
      continue;
    }
    // A `move` inside an argument (`s.eat(id(move s))`) writes it all the
    // same.  The moves of one argument are checked against the other
    // arguments, not each other: a second move of one variable is a use
    // after its move, reported where it is.
    if (std::vector<const ast::UnaryExpr *> nested = detail::movesIn(arg);
        !nested.empty()) {
      std::vector<CallUse> mine;
      for (const ast::UnaryExpr *m : nested) {
        // A move that was refused has an operand without a type.
        if (!m->getOperand()->getResolvedType())
          continue;
        std::vector<std::string> paths;
        borrowedPaths(m->getOperand(), paths);
        for (std::string &path : paths)
          mine.push_back({std::move(path),
                          "moved in argument " + std::to_string(i + 1),
                          modes.name(i), true});
      }
      std::string msg = uses.conflictWith(mine);
      uses.add(std::move(mine));
      if (!msg.empty()) {
        error(arg->getLocation(), msg);
        reported.push_back(i);
        ok = false;
        continue;
      }
    }
    // Borrowed elements (docs/language/09-arrays.md, "Borrowed elements"):
    // a literal's name their places (which its elements compared with each
    // other), and an array or a tuple passed on names what its elements
    // do, by its own name.  An `edit` element writes its place.
    const bool literal = ast::isa<ast::ArrayLiteralExpr>(arg) ||
                         ast::isa<ast::TupleLiteralExpr>(arg);
    if (ast::holdsBorrow(paramTys[i]) &&
        (literal || modes.mode(i) == ast::ParamMode::Value)) {
      const std::string pname = modes.name(i).empty()
                                    ? std::to_string(i + 1)
                                    : "'" + modes.name(i) + "'";
      std::vector<ElementPlace> places;
      if (literal) {
        literalPlaces(arg, "", places);
      } else {
        std::vector<std::string> paths;
        borrowedPaths(arg, paths);
        for (std::string &path : paths)
          places.push_back({std::move(path), ast::holdsEditElement(argTy),
                            ast::ParamMode::Value, "", arg->getLocation()});
      }
      std::vector<CallUse> mine;
      mine.reserve(places.size());
      for (const ElementPlace &p : places)
        mine.push_back({p.Path,
                        literal
                            ? namedBy(p.Mode, p.At,
                                      " of argument " + std::to_string(i + 1))
                            : "passed to parameter " + pname,
                        "", p.Writes});
      std::string msg = uses.conflictWith(mine);
      if (msg.empty())
        for (const CallUse &use : mine)
          if (use.Writes)
            writes.push_back({use.Path, callee, modes.name(i), arg, false});
      uses.add(std::move(mine));
      if (!msg.empty()) {
        error(arg->getLocation(), msg);
        reported.push_back(i);
        ok = false;
      }
      continue;
    }
    if (modes.mode(i) == ast::ParamMode::View && argTy &&
        (ast::isa<ast::FallibleType>(paramTys[i]) ||
         ast::isa<ast::ErrorSetType>(paramTys[i])) &&
        !typesEqual(argTy, paramTys[i])) {
      // A borrow of a result or a set value names storage of its own
      // layout: no widening on the way (docs/language/20-errors.md).
      error(arg->getLocation(),
            "argument " + std::to_string(i + 1) + " of '" + callee +
                "' has type '" + typeName(argTy) + "', but 'view' parameter '" +
                modes.name(i) + "' has type '" + typeName(paramTys[i]) + "'");
      reported.push_back(i);
      ok = false;
      continue;
    }
    if (modes.mode(i) == ast::ParamMode::View) {
      // A `view` of a cell is lent where it stands, and its operations
      // write it: a `view fn` lends none of its own object's, which it
      // writes nothing of.  (An argument that gets here has the
      // parameter's type: a number made into a new cell left the loop at
      // the type test above.)
      if (holdsCellInline(paramTys[i]) && isViewFnSelfPart(arg)) {
        const bool one = ast::isa<ast::AtomicType>(ast::stripOptional(argTy));
        error(arg->getLocation(),
              "'" + placeText(arg) + "' " +
                  (one ? "is a cell" : "holds cells") +
                  " of a 'view fn''s object, and a 'view fn' writes nothing "
                  "of it: 'view' parameter " +
                  (modes.name(i).empty() ? std::to_string(i + 1)
                                         : "'" + modes.name(i) + "'") +
                  " of '" + callee + "' can write " + (one ? "it" : "them") +
                  "; declare an 'atomic fn' to lend " + (one ? "it" : "them"));
        reported.push_back(i);
        ok = false;
        continue;
      }
      // The lowering keeps what the argument is part of alive for the call
      // (ast::Expr::isViewedByCall).
      arg->setViewedByCall(true);
      std::vector<std::string> paths;
      borrowedPaths(arg, paths);
      std::vector<CallUse> mine;
      mine.reserve(paths.size());
      for (std::string &path : paths) {
        if (i + 1 < args.size())
          lent.push_back({path, i});
        mine.push_back({std::move(path),
                        "passed to 'view' parameter '" + modes.name(i) + "'",
                        modes.name(i), false});
      }
      std::string msg = uses.conflictWith(mine);
      uses.add(std::move(mine));
      if (!msg.empty()) {
        error(arg->getLocation(), msg);
        reported.push_back(i);
        ok = false;
      }
      continue;
    }
    if (modes.mode(i) != ast::ParamMode::Inout)
      continue;
    const std::string param = "'edit' parameter '" + modes.name(i) + "'";
    const std::string argN =
        "argument " + std::to_string(i + 1) + " of '" + callee + "'";
    std::string msg;
    // An element's place is said first: a string's character is none.
    if (std::string why = ast::isa<ast::SubscriptExpr>(arg)
                              ? inoutPlaceError(arg, "passed to " + param)
                              : std::string();
        !why.empty()) {
      msg = std::move(why);
    } else if (!ast::isa<ast::Identifier>(arg) &&
               !ast::isa<ast::MemberAccessExpr>(arg) &&
               !ast::isa<ast::SubscriptExpr>(arg) && !isInoutResult(arg) &&
               !editElementHolder(arg)) {
      msg = argN + " must be a variable or a field: parameter '" +
            modes.name(i) + "' is 'edit'";
    } else if ((!typesEqual(argTy, paramTys[i]) &&
                !ast::dyn_cast<ast::SliceType>(paramTys[i])) ||
               !sameElementMode(argTy, paramTys[i])) {
      // The callee reads and writes the storage as the parameter's type, so
      // no conversion can happen on the way: not int -> float, and not a
      // subclass to its base (the callee could store another subclass).  A
      // slice takes a fixed-size array of exactly its element type, held
      // as it is held (not a `view` element as an owned one it writes).
      msg = argN + " has type '" + typeName(argTy) + "', but ";
      msg += param + " has type '" + typeName(paramTys[i]) + "'";
    } else if (std::string why = inoutPlaceError(arg, "passed to " + param);
               !why.empty()) {
      msg = std::move(why);
    } else if (std::string why = wholeSelfLent(arg); !why.empty()) {
      msg = "'self' cannot be passed to ";
      msg += param;
      msg += ": ";
      msg += why;
    } else {
      arg->setChangedByCall(true);
      if (!checkParallelWrite(arg, nullptr, "passed 'edit'",
                              arg->getLocation()))
        ok = false;
      // An `edit` result passes on what its call borrowed.
      std::vector<std::string> paths;
      borrowedPaths(arg, paths);
      std::vector<CallUse> mine;
      mine.reserve(paths.size());
      for (std::string &path : paths)
        mine.push_back(
            {std::move(path), "passed to " + param, modes.name(i), true, true});
      msg = uses.conflictWith(mine);
      // A write for the calls it is nested in to check, unless its conflict
      // is reported here, or it is an `edit` result's, which the call
      // returning it writes already: through an `edit` parameter, or as
      // the receiver of a method that is not a `view fn`.
      if (msg.empty() && !borrowResultOf(arg))
        for (const CallUse &use : mine)
          writes.push_back({use.Path, callee, modes.name(i), arg, false});
      uses.add(std::move(mine));
    }
    if (!msg.empty()) {
      error(arg->getLocation(), msg);
      reported.push_back(i);
      ok = false;
    }
  }
  // A borrow lasts until the call runs, which reads it where it is, so a
  // call in a later argument cannot write it either: pass it (or what holds
  // it, or a part of it) to an `edit` parameter, or call a method that may
  // change it.  A call writing it through an object, or through a function
  // value, is not seen here, and the caller copies what such a call may
  // write (SnapshotReads in the lowering).  A lambda's body runs later.
  std::vector<const ast::Expr *> calls;
  for (size_t j = 0; j < args.size() && !lent.empty(); ++j) {
    if (std::find(reported.begin(), reported.end(), j) != reported.end())
      continue;
    calls.clear();
    callsIn(args[j], calls);
    for (const ast::Expr *c : calls) {
      auto it = CallWrites.find(c);
      if (it == CallWrites.end())
        continue;
      for (CallWrite &w : it->second)
        for (const Lent &l : lent) {
          if (w.Reported || (l.Arg && *l.Arg >= j))
            continue;
          if (std::string why =
                  nestedConflict(l, modes, callee, w.Path, w.Callee, w.Param);
              !why.empty()) {
            error(w.At->getLocation(), why);
            w.Reported = true;
            ok = false;
          }
        }
    }
  }
  if (!writes.empty())
    CallWrites[call] = std::move(writes);
  return ok;
}

} // namespace sema
} // namespace paykan
