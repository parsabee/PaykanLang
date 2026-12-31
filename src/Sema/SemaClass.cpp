// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Semantic analysis: class declarations and method bodies.

#include "ASTClone.h"
#include "Names.h"
#include "Sema.h"
#include "SemaInternal.h"

#include "StringMap.h"

#include <algorithm>
#include <functional>
#include <iterator>
#include <unordered_map>

namespace {

/// Definite-assignment bit set: one bit per own field of the class.
using BitSet = std::vector<bool>;

BitSet bitAnd(const BitSet &a, const BitSet &b) {
  BitSet out(a.size());
  for (size_t i = 0; i < a.size(); ++i)
    out[i] = a[i] && b[i];
  return out;
}

} // namespace

namespace paykan {
namespace sema {

// -- Phase helpers — class declaration checking

namespace {

/// The `__super__(args);` that is the first of @p stmts, or null.
const ast::CallExpr *frontSuperCall(const std::vector<ast::Stmt *> &stmts) {
  auto *es = stmts.empty() ? nullptr : ast::dyn_cast<ast::ExprStmt>(stmts[0]);
  if (!es)
    return nullptr;
  auto *call = ast::dyn_cast<ast::CallExpr>(es->getExpr());
  return call && call->getCalleeName() == names::kMethodSuper ? call : nullptr;
}

} // namespace

std::string Sema::signatureString(const ast::ClassType *owner,
                                  const std::string &methodName,
                                  ast::Type *retTy, ast::Qualifier retQual,
                                  const std::vector<ast::Type *> &paramTys,
                                  const std::vector<ast::Qualifier> &quals) {
  std::string s = owner->getName() + "." + methodName + "(";
  for (size_t i = 0; i < paramTys.size(); ++i) {
    if (i)
      s += ", ";
    s += qualifiedName(i < quals.size() ? quals[i] : ast::Qualifier{},
                       paramTys[i]);
  }
  s += ") -> " + qualifiedName(retQual, retTy);
  return s;
}

std::string Sema::signatureString(const ast::ClassType *owner,
                                  const ast::MethodDecl *method) {
  return signatureString(owner, method->getName(), method->getReturnType(),
                         method->getResultQual(), method->getParamTypes(),
                         method->getParamQuals());
}

// -- Definite-assignment analysis for __init__ (Check 1)

bool Sema::checkInitFieldsAssigned(
    const std::vector<std::pair<std::string, ast::Type *>> &fields,
    ast::CompoundStmt *body, ast::SourceLocation initLoc,
    const std::string &kind, const std::string &typeName) {
  // Own fields only — base fields are initialised by the required __super__.
  // Map each own field name to a bit index.
  StringMap<unsigned> fieldIndex;
  for (unsigned i = 0; i < fields.size(); ++i)
    fieldIndex[fields[i].first] = i;
  const unsigned n = static_cast<unsigned>(fields.size());
  const BitSet full(n, true);

  // Returns the bit index of `self.<field>` for a member assignment, or -1 if
  // the statement does not assign one of this class's own fields.
  auto selfFieldBit = [&](ast::MemberAssignStmt *ma) -> int {
    auto *recv = ast::dyn_cast<ast::Identifier>(ma->getReceiver());
    if (!recv || recv->getName() != names::kSelf)
      return -1;
    auto it = fieldIndex.find(ma->getFieldName());
    return it == fieldIndex.end() ? -1 : static_cast<int>(it->second);
  };
  auto isSelf = [](const ast::Expr *e) {
    const auto *id = ast::dyn_cast<ast::Identifier>(e);
    return id && id->getName() == names::kSelf;
  };

  // The set of fields left unassigned on a terminating path; bits are reported
  // once (a class-level error per field) to avoid duplicate diagnostics.
  BitSet reported(n, false);
  bool ok = true;

  auto reportMissing = [&](const BitSet &assigned, ast::SourceLocation loc) {
    for (unsigned i = 0; i < n; ++i) {
      if (!assigned[i] && !reported[i]) {
        reported[i] = true;
        std::string msg = "field '";
        msg += fields[i].first;
        msg += "' of ";
        msg += kind;
        msg += " '";
        msg += typeName;
        msg += "' is not assigned on every path through '";
        msg += names::kMethodInit;
        msg += "'";
        error(loc, msg);
        ok = false;
      }
    }
  };

  // Until every field is assigned (docs/language/05-classes.md, "Every field
  // before self"), `self` is only a place to assign fields and to read the
  // ones assigned on every path so far: a method of it could read one that
  // is not (an override in a subclass included), and so could whatever it
  // is passed to, stored in or captured by.  In `__super__(...)`'s
  // arguments no field is assigned yet, the superclass's neither.
  auto reportSelfUse = [&](ast::SourceLocation loc, const BitSet &assigned,
                           bool inSuper) {
    std::string why;
    if (inSuper) {
      why = "'" + std::string(names::kMethodSuper) + "' has not run yet";
    } else {
      for (unsigned i = 0; i < n && why.empty(); ++i)
        if (!assigned[i])
          why = "'" + fields[i].first + "' is not assigned yet";
    }
    error(loc, "'self' is used before every field is assigned: " + why);
    ok = false;
  };
  // `self.<name>` read as a field: a superclass's field has its value once
  // `__super__(...)` has run, an own one once it is assigned on every path.
  auto checkFieldRead = [&](const std::string &name, ast::SourceLocation loc,
                            const BitSet &assigned, bool inSuper) {
    auto it = fieldIndex.find(name);
    if (inSuper) {
      reportSelfUse(loc, assigned, inSuper);
    } else if (it != fieldIndex.end() && !assigned[it->second]) {
      error(loc, "field '" + name + "' is read before it is assigned");
      ok = false;
    }
  };
  std::function<void(const ast::Expr *, const BitSet &, bool)> checkUses =
      [&](const ast::Expr *e, const BitSet &assigned, bool inSuper) {
        if (!e || (!inSuper && assigned == full))
          return;
        auto each = [&](const std::vector<ast::Expr *> &es) {
          for (const ast::Expr *x : es)
            checkUses(x, assigned, inSuper);
        };
        switch (e->getKind()) {
        case ast::ASTNode::NK_Identifier:
          if (isSelf(e))
            reportSelfUse(e->getLocation(), assigned, inSuper);
          return;
        case ast::ASTNode::NK_MemberAccessExpr: {
          const auto *ma = ast::cast<ast::MemberAccessExpr>(e);
          if (isSelf(ma->getReceiver()))
            checkFieldRead(ma->getFieldName(), e->getLocation(), assigned,
                           inSuper);
          else
            checkUses(ma->getReceiver(), assigned, inSuper);
          return;
        }
        case ast::ASTNode::NK_MethodCallExpr: {
          // `self.f(1)` with `f` a field of function type reads `f` and
          // calls the value it holds; `self` is not given to anything.
          const auto *mc = ast::cast<ast::MethodCallExpr>(e);
          if (!isSelf(mc->getReceiver()))
            checkUses(mc->getReceiver(), assigned, inSuper);
          else if (mc->isFieldCall())
            checkFieldRead(mc->getMethodName(), e->getLocation(), assigned,
                           inSuper);
          else
            reportSelfUse(e->getLocation(), assigned, inSuper);
          each(mc->getArguments());
          return;
        }
        case ast::ASTNode::NK_LambdaExpr:
          // Its body is checked as its own function's; what it captures of
          // `self` is captured now.
          if (ast::cast<ast::LambdaExpr>(e)->capturesSelf())
            reportSelfUse(e->getLocation(), assigned, inSuper);
          return;
        case ast::ASTNode::NK_CallExpr:
          each(ast::cast<ast::CallExpr>(e)->getArguments());
          return;
        case ast::ASTNode::NK_CallValueExpr: {
          const auto *c = ast::cast<ast::CallValueExpr>(e);
          checkUses(c->getCallee(), assigned, inSuper);
          each(c->getArguments());
          return;
        }
        case ast::ASTNode::NK_UnaryExpr:
          checkUses(ast::cast<ast::UnaryExpr>(e)->getOperand(), assigned,
                    inSuper);
          return;
        case ast::ASTNode::NK_TryExpr:
          checkUses(ast::cast<ast::TryExpr>(e)->getOperand(), assigned,
                    inSuper);
          return;
        case ast::ASTNode::NK_BinaryExpr: {
          const auto *b = ast::cast<ast::BinaryExpr>(e);
          checkUses(b->getLHS(), assigned, inSuper);
          checkUses(b->getRHS(), assigned, inSuper);
          return;
        }
        case ast::ASTNode::NK_TernaryExpr: {
          const auto *t = ast::cast<ast::TernaryExpr>(e);
          checkUses(t->getCondition(), assigned, inSuper);
          checkUses(t->getTrueExpr(), assigned, inSuper);
          checkUses(t->getFalseExpr(), assigned, inSuper);
          return;
        }
        case ast::ASTNode::NK_ArrayLiteralExpr:
          each(ast::cast<ast::ArrayLiteralExpr>(e)->getElements());
          return;
        case ast::ASTNode::NK_SubscriptExpr: {
          const auto *se = ast::cast<ast::SubscriptExpr>(e);
          checkUses(se->getArray(), assigned, inSuper);
          checkUses(se->getIndex(), assigned, inSuper);
          return;
        }
        case ast::ASTNode::NK_TupleLiteralExpr:
          each(ast::cast<ast::TupleLiteralExpr>(e)->getElements());
          return;
        case ast::ASTNode::NK_TupleIndexExpr:
          checkUses(ast::cast<ast::TupleIndexExpr>(e)->getTuple(), assigned,
                    inSuper);
          return;
        default:
          return; // a literal or an enum value: no `self` in it
        }
      };
  // A write in place (`self.p.x = v` with `p` a struct, `self.a[i] = v` with
  // `a` a fixed-size array) goes into the storage of the field it starts
  // from, which it neither reads nor assigns: only the indexes on the way are
  // read.  A write through an object (`self.h.n = v`) reads the field that
  // holds the object.
  auto inPlace = [](const ast::Expr *e) {
    const ast::Type *t = e->getResolvedType(); // null-safe below
    return ast::dyn_cast<ast::StructType>(t) != nullptr ||
           ast::dyn_cast<ast::FixedArrayType>(t) != nullptr;
  };
  std::function<void(const ast::Expr *, const BitSet &)> checkWrittenIn =
      [&](const ast::Expr *place, const BitSet &assigned) {
        const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(place);
        const auto *se = ast::dyn_cast<ast::SubscriptExpr>(place);
        if (!inPlace(place) || (!ma && !se)) {
          checkUses(place, assigned, false);
        } else if (ma) {
          // Up to the field's own storage, `self.f`.
          if (!isSelf(ma->getReceiver()))
            checkWrittenIn(ma->getReceiver(), assigned);
        } else {
          checkWrittenIn(se->getArray(), assigned);
          checkUses(se->getIndex(), assigned, false);
        }
      };

  // Result of analysing a statement / block: the set of fields definitely
  // assigned along the fall-through path, and whether the path always exits via
  // return (so it never falls through).
  struct Flow {
    BitSet Assigned;
    bool AlwaysReturns = false;
  };

  std::function<Flow(ast::Stmt *, const BitSet &)> analyzeStmt;
  std::function<Flow(const std::vector<ast::Stmt *> &, const BitSet &)>
      analyzeBlock;

  analyzeBlock = [&](const std::vector<ast::Stmt *> &stmts,
                     const BitSet &in) -> Flow {
    Flow f{in, false};
    for (auto *s : stmts) {
      if (f.AlwaysReturns)
        break; // dead code after an unconditional return — ignore
      Flow sf = analyzeStmt(s, f.Assigned);
      f.Assigned = sf.Assigned;
      if (sf.AlwaysReturns) {
        f.AlwaysReturns = true;
        break;
      }
    }
    return f;
  };

  analyzeStmt = [&](ast::Stmt *s, const BitSet &in) -> Flow {
    if (auto *ma = ast::dyn_cast<ast::MemberAssignStmt>(s)) {
      // `self.f = v` assigns f; `self.p.x = v` writes in p's storage, which
      // leaves p as it was (checkWrittenIn).
      if (!isSelf(ma->getReceiver()))
        checkWrittenIn(ma->getReceiver(), in);
      checkUses(ma->getValue(), in, false);
      BitSet out = in;
      int bit = selfFieldBit(ma);
      if (bit >= 0)
        out[static_cast<unsigned>(bit)] = true;
      // A class's object becomes one of the class where its last field is
      // assigned (LoweringClass.cpp, emitInitBody).
      if (kind == "class" && in != full && out == full)
        ma->setCompletesInit(true);
      return {out, false};
    }
    if (auto *ret = ast::dyn_cast<ast::ReturnStmt>(s)) {
      checkUses(ret->getReturnValue(), in, false);
      // Every field must be assigned before any return.
      reportMissing(in, ret->getLocation());
      return {in, true};
    }
    // A `raise` leaves too (one in `__init__` is reported where it is).
    if (auto *rs = ast::dyn_cast<ast::RaiseStmt>(s)) {
      checkUses(rs->getError(), in, false);
      return {full, true};
    }
    if (auto *cs = ast::dyn_cast<ast::CompoundStmt>(s))
      return analyzeBlock(cs->getStatements(), in);
    if (auto *ifs = ast::dyn_cast<ast::IfStmt>(s)) {
      checkUses(ifs->getCondition(), in, false);
      Flow thenF = analyzeStmt(ifs->getThenBranch(), in);
      if (!ifs->getElseBranch()) {
        // No else: the condition may be false, so nothing the then-branch
        // assigns is guaranteed.  If the then-branch always returns, the only
        // surviving path is the (false) fall-through with the incoming set.
        return {in, false};
      }
      Flow elseF = analyzeStmt(ifs->getElseBranch(), in);
      // Fall-through reaches here from branches that do not always return.
      // A field is definitely assigned afterwards iff it is assigned on every
      // such surviving branch.
      if (thenF.AlwaysReturns && elseF.AlwaysReturns)
        return {full, true};
      if (thenF.AlwaysReturns)
        return {elseF.Assigned, false};
      if (elseF.AlwaysReturns)
        return {thenF.Assigned, false};
      BitSet out = bitAnd(thenF.Assigned, elseF.Assigned);
      return {out, false};
    }
    if (auto *ws = ast::dyn_cast<ast::WhileStmt>(s)) {
      // The body may execute zero times, so no assignment inside it is
      // guaranteed.  Still analyse it so returns within are validated.
      checkUses(ws->getCondition(), in, false);
      analyzeStmt(ws->getBody(), in);
      // `while True` with no `break` out of it is left only by a return.
      return {in, detail::stmtAlwaysReturns(ws)};
    }
    if (auto *ls = ast::dyn_cast<ast::LockStmt>(s)) {
      // A lock block runs once, to its end (it cannot return).
      checkUses(ls->getCell(), in, false);
      return {analyzeStmt(ls->getBody(), in).Assigned, false};
    }
    if (auto *fs = ast::dyn_cast<ast::ForStmt>(s)) {
      // As a while loop's: the range may be empty.
      checkUses(fs->getStart(), in, false);
      checkUses(fs->getEnd(), in, false);
      checkUses(fs->getStep(), in, false);
      analyzeStmt(fs->getBody(), in);
      return {in, false};
    }
    if (auto *ms = ast::dyn_cast<ast::MatchStmt>(s)) {
      // Analyse every arm (so returns within are validated), then apply
      // exhaustiveness: only an exhaustive match (wildcard arm, every enum
      // variant, both bool literals, the subject's class for a class
      // subject, or None + the wrapped type for an optional subject — see
      // detail::matchIsExhaustive) can guarantee assignments.
      checkUses(ms->getSubject(), in, false);
      BitSet out = full;
      bool anyFallThrough = false;
      for (ast::MatchArm *arm : ms->getArms()) {
        Flow af = analyzeBlock(arm->getBody()->getStatements(), in);
        if (!af.AlwaysReturns) {
          anyFallThrough = true;
          out = bitAnd(out, af.Assigned);
        }
      }
      if (!detail::matchIsExhaustive(ms))
        return {in, false}; // a non-matching path keeps only the incoming set
      if (!anyFallThrough)
        return {full, true}; // every arm returns
      return {out, false};
    }
    // Any other statement neither assigns a field nor returns: only what it
    // reads is checked.
    if (auto *es = ast::dyn_cast<ast::ExprStmt>(s)) {
      checkUses(es->getExpr(), in, false);
    } else if (auto *as = ast::dyn_cast<ast::AssignStmt>(s)) {
      checkUses(as->getValue(), in, false);
    } else if (auto *ds = ast::dyn_cast<ast::DeclStmt>(s)) {
      if (auto *vd = ast::dyn_cast<ast::VarDecl>(ds->getDecl()))
        checkUses(vd->getInitExpr(), in, false);
    } else if (auto *sa = ast::dyn_cast<ast::SubscriptAssignStmt>(s)) {
      checkWrittenIn(sa->getArray(), in);
      checkUses(sa->getIndex(), in, false);
      checkUses(sa->getValue(), in, false);
    } else if (auto *d = ast::dyn_cast<ast::DestructureStmt>(s)) {
      checkUses(d->getValue(), in, false);
    }
    return {in, false};
  };

  // An optional field (`next: Node?`) is implicitly `None` unless __init__
  // assigns it: the constructor zero-initialises every slot and a NULL box IS
  // None, so such fields start out definitely assigned.  This is what makes
  // linked structures ergonomic (see
  // docs/language/12-optionals.md).
  BitSet entry(n, false);
  for (unsigned i = 0; i < n; ++i)
    if (ast::isa<ast::OptionalType>(fields[i].second))
      entry[i] = true;
  // `__super__(...)` runs first: in its arguments nothing is assigned.
  std::vector<ast::Stmt *> stmts = body->getStatements();
  if (const ast::CallExpr *call = frontSuperCall(stmts)) {
    for (const ast::Expr *arg : call->getArguments())
      checkUses(arg, entry, true);
    stmts.erase(stmts.begin());
  }
  Flow result = analyzeBlock(stmts, entry);
  if (!result.AlwaysReturns)
    reportMissing(result.Assigned, initLoc);
  return ok;
}

bool Sema::isErroneousClass(const ast::ClassType *ct) const {
  for (; ct; ct = ct->getSuperClass())
    if (ErroneousClasses.count(ct->getName()))
      return true;
  return false;
}

bool Sema::declareClasses(const std::vector<ast::ClassDecl *> &classDecls) {
  bool ok = true;

  // A rejected class is not allowed to take the rest of the module down with
  // it: every phase below reports the bad class and carries on with the
  // others, so the classes that are fine are still declared and only the
  // real error is reported (see ErroneousNames / ErroneousClasses).

  // Phase 1: Check for duplicate class names (local, and against builtins,
  //          imports, and enums).  The class name doubles as its constructor
  //          function (phase 4b), so it must be free in the function table
  //          too — otherwise `class print {...}` would silently replace the
  //          builtin `print`.  A class whose name is taken is dropped; the
  //          name keeps resolving to whatever already owns it.
  StringSet seen;
  StringMap<ast::ClassDecl *> localClasses; // the accepted ones
  std::vector<ast::ClassDecl *> accepted;
  for (auto *cd : classDecls) {
    if (!seen.insert(cd->getName()).second) {
      error(cd->getLocation(), "redefinition of class '" + cd->getName() + "'");
      ok = false;
      continue;
    }
    if (!checkDeclNameAvailable(cd->getName(), cd->getLocation(),
                                DeclKind::Class)) {
      ok = false;
      ErroneousNames.insert(cd->getName());
      continue;
    }
    localClasses.try_emplace(cd->getName(), cd);
    accepted.push_back(cd);
  }

  // Phase 2: Topological sort (superclass before subclass) + cycle detection.
  //          A class whose superclass is undefined, was dropped in phase 1,
  //          or closes an inheritance cycle loses its superclass (it is
  //          registered on Obj in phase 3) and is marked erroneous.
  std::vector<ast::ClassDecl *> sorted;
  StringMap<uint8_t> color; // 0=white 1=gray(in-progress) 2=black(done)

  std::function<void(ast::ClassDecl *)> topoVisit = [&](ast::ClassDecl *cd) {
    if (color[cd->getName()] != 0)
      return; // done, or in progress further up (a cycle, reported below)
    color[cd->getName()] = 1; // gray — in progress
    if (cd->getSuperGeneric()) {
      // `extn Base<int>`: instantiated in phase 4, once the classes of this
      // module that its template's chain reaches are whole; a chain back to
      // this class was reported with the templates' (SuperclassLost).
      const TemplateAncestry up = templateAncestry(cd);
      if (up.Lost) {
        ok = false;
        SuperclassLost.insert(cd->getName());
        ErroneousClasses.insert(cd->getName());
      } else if (!up.ClassName.empty()) {
        if (auto it = localClasses.find(up.ClassName);
            it != localClasses.end()) {
          if (color[it->first] == 1) {
            error(cd->getLocation(),
                  "cyclic inheritance involving class '" + cd->getName() + "'");
            ok = false;
            SuperclassLost.insert(cd->getName());
            ErroneousClasses.insert(cd->getName());
          } else {
            topoVisit(it->second);
          }
        }
      }
    } else if (cd->hasSuperClass()) {
      const auto &superName = cd->getSuperClassName();
      auto it = localClasses.find(superName);
      bool broken = false;
      if (it != localClasses.end()) {
        if (color[superName] == 1) {
          // The superclass is still in progress: this edge closes a cycle.
          error(it->second->getLocation(),
                "cyclic inheritance involving class '" + superName + "'");
          broken = true;
        } else {
          topoVisit(it->second); // process superclass first
        }
      } else if (ErroneousNames.count(superName)) {
        broken = true; // the superclass was rejected (already reported)
      } else if (!Ctx.lookupClassType(superName)) {
        // Not declared in this module: the name must resolve through the
        // ASTContext registry — a built-in class type (Obj, Str) or an
        // imported class referenced by a registered alias (e.g.
        // "tmp_import::helper::Adder").
        reportUndefinedSuperclass(superName, cd->getName(), nullptr,
                                  cd->getLocation());
        broken = true;
      }
      if (broken) {
        ok = false;
        SuperclassLost.insert(cd->getName());
        ErroneousClasses.insert(cd->getName());
      }
    }
    color[cd->getName()] = 2; // black — done
    sorted.push_back(cd);
  };

  for (auto *cd : accepted)
    topoVisit(cd);

  // Phase 3: Pre-register ClassType stubs so forward field-type references
  //          within this module resolve correctly.
  for (auto *cd : sorted) {
    ast::ClassType *superClass = nullptr;
    if (cd->hasSuperClass() && !cd->getSuperGeneric() &&
        !SuperclassLost.count(cd->getName())) {
      superClass = Ctx.lookupClassType(cd->getSuperClassName());
      // A final class cannot be subclassed: `Str`, and a class declared
      // `final class`.
      if (superClass && superClass->isFinal()) {
        error(cd->getLocation(), "cannot inherit from '" +
                                     cd->getSuperClassName() +
                                     "': class is final");
        ok = false;
        ErroneousClasses.insert(cd->getName());
        superClass = nullptr; // fall back to Obj so analysis can continue
      }
    }
    if (!superClass)
      superClass = Ctx.getObjTy();
    Ctx.preRegisterClassType(cd->getName(), superClass)
        ->setFinal(cd->isFinal());
  }
  // A superclass entered first; the order of declaration is the source's
  // (the send check names the first declared class derived from what is
  // sent that cannot cross, #431).
  {
    std::vector<ast::ClassType *> inSource;
    inSource.reserve(accepted.size());
    for (auto *cd : accepted)
      inSource.push_back(Ctx.lookupClassType(cd->getName()));
    Ctx.orderClasses(inSource);
    for (auto *cd : accepted)
      Ctx.placeClass(Ctx.lookupClassType(cd->getName()), cd->getLocation());
  }
  // Their fields and signatures are laid out once what every type
  // implements is recorded (populateClasses), in this order.
  SortedClasses = std::move(sorted);
  return ok;
}

bool Sema::populateClasses() {
  bool ok = true;
  // Phase 4: Populate field types and method signatures for each class.  A
  //          member that fails to resolve is left out of the class.
  for (auto *cd : SortedClasses) {
    auto *ct = Ctx.lookupClassType(cd->getName());
    assert(ct && "ClassType stub must exist after pre-registration");
    // `extn Base<int>`: the instance is the superclass (each class the
    // template's chain reaches in this module is whole: phase 2).
    if (cd->getSuperGeneric() && !SuperclassLost.count(cd->getName()) &&
        !resolveGenericSuperclass(cd, ct, nullptr)) {
      ok = false;
      ErroneousClasses.insert(cd->getName());
    }
    if (!populateClassType(cd, ct)) {
      ok = false;
      ErroneousClasses.insert(cd->getName());
    }
  }

  // -- Phase 4b: Register constructor functions so method bodies can call them.
  for (auto *cd : SortedClasses)
    declareConstructor(cd, Ctx.lookupClassType(cd->getName()));

  // Method bodies (Phase 5) are checked later by checkClassBodies(), after free
  // functions are forward-declared — so a method may call any module function.
  return ok;
}

Sema::TemplateAncestry Sema::templateAncestry(const ast::ClassDecl *cd) const {
  TemplateAncestry up;
  StringSet seen;
  for (const ast::ClassDecl *at = cd; at && at->hasSuperClass();) {
    const std::string &name = at->getSuperClassName();
    if (!at->getSuperGeneric()) {
      up.ClassName = name;
      break;
    }
    auto t = ClassTemplates.find(name);
    if (t == ClassTemplates.end())
      break; // no generic class: reported where it is instantiated
    if (SuperclassLost.count(name) || !seen.insert(name).second) {
      up.Lost = true;
      break;
    }
    up.Templates.push_back(t->second);
    at = t->second;
  }
  return up;
}

bool Sema::derivesFrom(const ast::ClassDecl *tmpl,
                       const ast::ClassType *ct) const {
  const TemplateAncestry up = templateAncestry(tmpl);
  if (auto info = ClassInstantiationInfo.find(const_cast<ast::ClassType *>(ct));
      info != ClassInstantiationInfo.end())
    for (const ast::ClassDecl *t : up.Templates)
      if (info->second.Template == t)
        return true;
  const ast::ClassType *c =
      up.ClassName.empty() ? nullptr : Ctx.lookupClassType(up.ClassName);
  return c && c->isSubtypeOf(ct);
}

void Sema::checkTemplateSuperclassCycles(const ast::TranslationUnit *tu) {
  StringMap<const ast::ClassDecl *> classes;
  for (const ast::ClassDecl *cd : tu->getClassDecls())
    classes.try_emplace(cd->getName(), cd);
  for (const ast::ClassDecl *tmpl : tu->getGenericClassDecls()) {
    if (SuperclassLost.count(tmpl->getName()) ||
        ClassTemplates.find(tmpl->getName()) == ClassTemplates.end() ||
        ClassTemplates.find(tmpl->getName())->second != tmpl)
      continue;
    // Up the chain of superclasses by name, generic or not, in this
    // module: one that comes back to this template has no end.
    std::vector<const ast::ClassDecl *> path{tmpl};
    for (const ast::ClassDecl *at = tmpl; at->hasSuperClass();) {
      const std::string &name = at->getSuperClassName();
      const ast::ClassDecl *next = nullptr;
      if (at->getSuperGeneric()) {
        if (auto t = ClassTemplates.find(name); t != ClassTemplates.end())
          next = t->second;
      } else if (auto c = classes.find(name); c != classes.end()) {
        next = c->second;
      }
      if (next == tmpl) {
        error(tmpl->getLocation(),
              "cyclic inheritance involving class '" + tmpl->getName() + "'");
        for (const ast::ClassDecl *d : path)
          if (d->isGeneric())
            SuperclassLost.insert(d->getName());
        break;
      }
      if (!next || std::find(path.begin(), path.end(), next) != path.end())
        break;
      path.push_back(next);
      at = next;
    }
  }
}

bool Sema::resolveGenericSuperclass(ast::ClassDecl *cd, ast::ClassType *ct,
                                    const ast::ClassDecl *tmpl) {
  ast::GenericType *gt = cd->getSuperGeneric();
  const std::string &name = gt->getName();
  const std::string &shown = tmpl ? tmpl->getName() : cd->getName();
  const ast::SourceLocation loc =
      gt->getLocation().isValid() ? gt->getLocation() : cd->getLocation();
  if (hiddenFromTemplate(name) ||
      (!ClassTemplates.count(name) && !StructTemplates.count(name) &&
       !EnumTemplates.count(name))) {
    // `extn Animal<int>` of a class that is not generic; or no class.
    if (!hiddenFromTemplate(name) &&
        (Ctx.lookupClassType(name) || LocalClassNames.count(name)))
      reportNoClassTemplate(name, /*isClass=*/true, loc);
    else
      reportUndefinedSuperclass(name, shown, tmpl, loc);
    return false;
  }
  ast::Type *t =
      resolveType(gt, loc, TypeContext({"superclass of class '", shown, "'"}));
  if (!t)
    return false;
  auto *super = ast::dyn_cast<ast::ClassType>(t);
  if (!super) {
    error(loc, "superclass '" + typeName(t) + "' of class '" + shown + "' is " +
                   (ast::isa<ast::EnumType>(t) ? "an enum" : "a struct") +
                   ", not a class");
    return false;
  }
  if (super->isFinal()) {
    error(loc,
          "cannot inherit from '" + super->getName() + "': class is final");
    return false;
  }
  if (super == ct || super->isSubtypeOf(ct)) {
    error(loc, "cyclic inheritance involving class '" + shown + "'");
    return false;
  }
  Ctx.setClassSuper(ct, super);
  cd->setSuperClassName(super->getName());
  cd->setSuperGeneric(nullptr);
  return true;
}

bool Sema::populateClassType(ast::ClassDecl *cd, ast::ClassType *ct) {
  bool ok = true;

  // Re-inherit the parent vtable now that it is fully populated.
  if (auto *super = ct->getSuperClass())
    ct->reinheritVTable(super);

  // An instantiation's field names are its template's, checked there.
  const InstantiationInfo *info = instantiationInfo(ct);
  const ast::Decl *tmpl = localTemplate(info ? info->Template : nullptr);
  if (tmpl)
    checkTemplateFieldNames(tmpl);

  // -- fields --
  StringSet fieldNames;
  for (auto *field : cd->getFields()) {
    // What it writes with a type parameter (Sema::typeIsParam).
    noteFieldWritten(cd->getName(), field, info != nullptr);
    if (!fieldNames.insert(field->getName()).second) {
      error(field->getLocation(), "duplicate field '" + field->getName() +
                                      "' in class '" + cd->getName() + "'");
      ok = false;
      continue;
    }
    // Checked here, whether or not the class writes its `__init__`.
    if (tmpl && isTypeNameForVariable(field->getName())) {
      ++SuppressedFollowOns; // reported at the template
      ok = false;
      continue;
    }
    if (!tmpl &&
        (!checkBinderName(field->getName(), field->getLocation(),
                          /*binds=*/false, "a field name") ||
         !checkNotCompilerMember(field->getName(), field->getLocation(), ct))) {
      ok = false;
      continue;
    }
    if (tmpl && names::compilerMemberRole(field->getName())) {
      ++SuppressedFollowOns; // reported at the template
      ok = false;
      continue;
    }
    // Fields must not shadow superclass fields.
    for (auto *super = ct->getSuperClass(); super;
         super = super->getSuperClass()) {
      for (auto &[fn, _] : super->getFields()) {
        if (fn == field->getName()) {
          error(field->getLocation(), "field '" + field->getName() +
                                          "' in class '" + cd->getName() +
                                          "' shadows a field in superclass '" +
                                          super->getName() + "'");
          ok = false;
        }
      }
    }
    ResolvingWeakDecl = field->isWeak();
    const auto [fty, fieldQual] = // the prototype's
        resolveValueSlot(field->getType(), field->getLocation(),
                         TypeContext({"field '", field->getName(),
                                      "' in class '", cd->getName(), "'"}));
    ResolvingWeakDecl = false;
    if (!fty) {
      ok = false;
      continue;
    }
    field->setQualifier(fieldQual);
    field->setType(fty); // canonical write-back for the lowering
    if (field->isWeak() &&
        !checkWeakType(fty, field->getLocation(),
                       "field '" + field->getName() + "' of class '" +
                           cd->getName() + "'")) {
      ok = false;
      continue;
    }
    ct->addField(field->getName(), fty, field->isWeak(), fieldQual);
    // A public field of a public class cannot hand an importer a type it
    // could not name (an instantiation's fields are the template's).
    if (!names::isPrivateName(field->getName()) &&
        !isModuleOwnName(cd->getName()) &&
        cd->getName().find('<') == std::string::npos &&
        !checkPublicSurface("field '" + field->getName() + "' of '" +
                                cd->getName() + "' is public but it",
                            "field", fty, field->getLocation()))
      ok = false;
  }

  // -- methods --
  StringSet methodNames;
  for (auto *method : cd->getMethods()) {
    if (!methodNames.insert(method->getName()).second) {
      error(method->getLocation(), "duplicate method '" + method->getName() +
                                       "' in class '" + cd->getName() + "'");
      ok = false;
      continue;
    }
    // The compiler's members (`destroy`, `__walk`) are no override of
    // `Obj`'s, whatever the signature (#517).
    if (rejectReservedDestroy(method, ct)) {
      ok = false;
      continue;
    }
    // `__deinit__` is the class's own, like `__init__`: the generated
    // `destroy` runs it, then each superclass's.
    const bool deinit = method->getName() == names::kMethodDeinit;
    if (deinit && !checkDeinitDecl(method, ct)) {
      ok = false;
      continue;
    }
    // __init__ is a per-class constructor, not a virtual override.
    const ast::MethodDecl *overridden = nullptr;
    if (method->getName() != names::kMethodInit && !deinit &&
        ct->getSuperClass())
      overridden = ct->getSuperClass()->findMethod(method->getName());
    if (overridden && overridden->isImpl()) {
      error(method->getLocation(),
            "method '" + method->getName() + "' of '" +
                ct->implOwner(method->getName())->getName() +
                "' is declared in an 'impl' block and cannot be overridden");
      ok = false;
      continue;
    }
    // A generic method (#353) is an `impl` block's: its name is taken, in
    // the class and below it.
    if (std::string has; method->getName() != names::kMethodInit && !deinit &&
                         methodTemplateOwner(ct, method->getName(), has)) {
      error(method->getLocation(),
            has == ct->getName()
                ? "class '" + cd->getName() + "' already has a method '" +
                      method->getName() + "'"
                : "method '" + method->getName() + "' of '" + has +
                      "' is declared in an 'impl' block and cannot be "
                      "overridden");
      ok = false;
      continue;
    }
    // A method without a body is pure virtual: a vtable slot that a
    // subclass implements (no class body's method is native: every
    // frontend's grammar keeps `native fn` at the top level).  `__init__`
    // and `destroy` have no slot of their own; they are reported where they
    // are checked (rejectBodyInits, visitClassDecl).
    const bool pure = !method->getBody() && !deinit &&
                      method->getName() != names::kMethodInit &&
                      method->getName() != names::kMethodDestroy;
    if (pure && overridden && !overridden->isPure()) {
      // Named by the class that implements it, not the direct superclass,
      // which may inherit it.
      const ast::ClassType *implementer =
          declaringClass(ct->getSuperClass(), method->getName());
      error(method->getLocation(),
            "method '" + method->getName() + "' of class '" + cd->getName() +
                "' has no body, but its superclass '" +
                displayName(implementer->getName()) +
                "' implements it: an implemented method cannot become pure "
                "virtual again");
      ok = false;
      continue;
    }
    ClassBodyMethods.insert(method);
    if (auto *mdecl = declareMethod(
            method, ct, overridden,
            pure ? ast::MethodDecl::Pure : ast::MethodDecl::None, ok))
      ct->addMethod(mdecl);
    else
      ok = false;
  }
  if (!populateImplMethods(cd, ct))
    ok = false;
  if (!ct->findMethod(names::kMethodInit) && !declareDefaultInit(cd, ct))
    ok = false;
  // The vtable is complete: whether a slot is still pure.
  ct->updateAbstract();
  PopulatedClasses.insert(cd->getName());
  return ok;
}

std::string Sema::paramList(const ast::FuncDecl *fn) {
  std::string out;
  for (const auto &p : fn->getParams())
    out += (out.empty() ? "" : ", ") + p.getName() + ": " +
           ast::typeName(p.ParamType);
  return out;
}

bool Sema::doesNothing(const ast::ClassType *ct) const {
  if (DoNothingChanges != ast::typeChanges()) {
    DoNothing.clear();
    DoNothingChanges = ast::typeChanges();
  }
  // The classes from @p ct up to the one that says, whose answer this is.
  std::vector<const ast::ClassType *> path;
  bool nothing = true;
  for (; ct && ct != Ctx.getObjTy(); ct = ct->getSuperClass()) {
    if (auto it = DoNothing.find(ct); it != DoNothing.end()) {
      nothing = it->second;
      break;
    }
    path.push_back(ct);
    if (!DefaultInits.count(ct->getName()) || ct->getNumFields()) {
      nothing = false;
      break;
    }
  }
  for (const ast::ClassType *c : path)
    DoNothing[c] = nothing;
  return nothing;
}

void Sema::reportUndefinedSuperclass(const std::string &super,
                                     const std::string &cls,
                                     const ast::ClassDecl *tmpl,
                                     ast::SourceLocation loc) {
  if (reportPrivateImport(super, loc) || isFailedImportUse(super))
    return;
  const std::string head = "superclass '" + super + "' of class '" + cls + "' ";
  // (In another module's template, a name of this file's is none.)
  if (hiddenFromTemplate(super)) {
    error(loc, head + "is not defined");
    return;
  }
  if (Traits.count(super)) {
    // How a class takes a trait: `impl T for A`, `impl T for Box<T>`.
    std::string target = cls;
    if (tmpl) {
      target = tmpl->getName() + "<";
      for (size_t i = 0; i < tmpl->getTypeParams().size(); ++i)
        target += (i ? ", " : "") + *tmpl->getTypeParams()[i];
      target += ">";
    }
    error(loc, head +
                   "is a trait, not a class: a class implements a trait "
                   "with 'impl " +
                   super + " for " + target + " { ... }'");
    return;
  }
  if (auto t = ClassTemplates.find(super); t != ClassTemplates.end()) {
    std::string args;
    for (size_t i = 0; i < t->second->getTypeParams().size(); ++i)
      (args += i ? ", " : "") += *t->second->getTypeParams()[i];
    error(loc, head +
                   "is a generic class: write its type arguments, as in "
                   "'extn " +
                   super + "<" + args + ">'");
    return;
  }
  const char *what = nullptr;
  if (ast::BuiltinType::Kind builtin; ast::builtinKindOfName(super, builtin))
    what = "a builtin type";
  else if (tmpl &&
           std::any_of(tmpl->getTypeParams().begin(),
                       tmpl->getTypeParams().end(),
                       [&](const std::string *p) { return *p == super; }))
    what = "a type parameter";
  else if (Ctx.lookupStructType(super))
    what = "a struct";
  else if (Ctx.lookupEnumType(super))
    what = "an enum";
  else if (StructTemplates.count(super))
    what = "a generic struct";
  else if (EnumTemplates.count(super))
    what = "a generic enum";
  else if (FuncTemplates.count(super))
    what = "a generic function";
  else if (ModuleFunctionNames.count(super) || lookupFunction(super))
    what = "a function"; // the module's are not declared yet
  error(loc, head + (what ? "is " + std::string(what) + ", not a class"
                          : std::string("is not defined")));
}

ast::FuncDecl *Sema::defaultInit(ast::ClassType *ct, ast::SourceLocation loc) {
  StringSet used;
  for (auto &[name, _] : ct->getFields())
    used.insert(name);
  std::vector<ast::Param> params;
  std::vector<ast::Stmt *> body;

  // The superclass constructor's arguments, named as it names them where
  // that is free (a field of this class may take the name).  An imported
  // class's names are its modes', which it has only when one parameter is
  // `view` or `inout`; `argN` stands for a name it does not have.
  ast::ClassType *super = ct->getSuperClass();
  if (const ast::MethodDecl *superInit =
          super && super != Ctx.getObjTy()
              ? super->findMethod(names::kMethodInit)
              : nullptr) {
    const ast::ParamModes &modes = superInit->getParamModes();
    std::vector<ast::Expr *> args;
    for (size_t i = 0; i < superInit->getNumParams(); ++i) {
      std::string name = superInit->getParamName(i);
      if (name.empty())
        name = modes.name(i);
      if (name.empty())
        name = "arg" + std::to_string(i + 1);
      while (!used.insert(name).second)
        name += "_";
      const std::string &interned = Ctx.intern(name);
      params.push_back({&interned, superInit->getParamTypes()[i], modes.mode(i),
                        superInit->getParamQual(i), loc});
      // An argument is passed on by `move` (the copy rule; a Copyable one
      // moves too, as the parameter ends here).  Not decided by Copyable: a
      // struct may not have its fields yet.
      ast::Expr *arg = Ctx.make<ast::Identifier>(loc, interned);
      if (modes.mode(i) == ast::ParamMode::Value)
        arg = Ctx.make<ast::UnaryExpr>(loc, ast::UnaryOpcode::Move, arg);
      args.push_back(arg);
    }
    body.push_back(Ctx.make<ast::ExprStmt>(
        loc, Ctx.make<ast::CallExpr>(loc, Ctx.intern(names::kMethodSuper),
                                     std::move(args))));
  }
  for (auto &[name, type] : ct->getFields()) {
    const std::string &interned = Ctx.intern(name);
    // A `weak` field keeps no owner: its parameter borrows (#369).
    const bool weak = ct->isWeakField(name);
    params.push_back({&interned, type,
                      weak ? ast::ParamMode::View : ast::ParamMode::Value,
                      ct->findFieldQualifier(name), loc});
    // The field takes the parameter by `move` (the copy rule).  Not decided
    // by Copyable: a struct may not have its fields yet.
    ast::Expr *value = Ctx.make<ast::Identifier>(loc, interned);
    if (!weak)
      value = Ctx.make<ast::UnaryExpr>(loc, ast::UnaryOpcode::Move, value);
    body.push_back(Ctx.make<ast::MemberAssignStmt>(
        loc, Ctx.make<ast::Identifier>(loc, Ctx.intern(names::kSelf)), interned,
        value));
  }

  return Ctx.make<ast::FuncDecl>(
      loc, Ctx.intern(names::kMethodInit), std::move(params), nullptr,
      Ctx.make<ast::CompoundStmt>(loc, std::move(body)));
}

bool Sema::declareDefaultInit(ast::ClassDecl *cd, ast::ClassType *ct) {
  ast::FuncDecl *fn = defaultInit(ct, cd->getLocation());
  bool ok = true;
  DeclaringDefaultInit = true; // its parameters are the fields, checked
  auto *md = declareMethod(fn, ct, nullptr, ast::MethodDecl::None, ok);
  DeclaringDefaultInit = false;
  if (!md)
    return false;
  ct->addMethod(md);
  cd->addMethod(fn); // checked and lowered like a written one
  DefaultInits[cd->getName()] = fn;
  return ok;
}

/// Whether @p sub is the class @p super or one of its subclasses.
static bool isSubclassType(const ast::Type *sub, const ast::Type *super) {
  for (const auto *c = sub ? ast::dyn_cast<ast::ClassType>(sub) : nullptr; c;
       c = c->getSuperClass())
    if (c == super)
      return true;
  return false;
}

ast::MethodDecl *Sema::declareMethod(ast::FuncDecl *method, ast::Type *owner,
                                     const ast::MethodDecl *overridden,
                                     uint16_t flags, bool &ok) {
  ast::MethodDecl *md = resolveMethodDecl(method, owner, overridden, flags, ok);
  if (!md)
    RefusedMethods.insert({owner, method->getName()});
  return md;
}

ast::MethodDecl *Sema::resolveMethodDecl(ast::FuncDecl *method,
                                         ast::Type *owner,
                                         const ast::MethodDecl *overridden,
                                         uint16_t flags, bool &ok) {
  const std::string className = typeName(owner);
  struct SelfGuard {
    ast::Type *&Slot, *Saved;
    ~SelfGuard() { Slot = Saved; }
  } selfGuard{SelfType, SelfType};
  SelfType = owner;
  // A virtual method's result type is written, `fn get() -> int =>
  // self.n;`, as its slot's: one with an expression and none is reported
  // (a template's once, by rejectInferredMethods), as a result type that
  // does not resolve is.  An `impl` block's, called directly, is its
  // expression's, known once its body is checked (inferMethodResult): none
  // until then.
  const bool inferred = method->hasInferredResult() && !method->getReturnType();
  if (inferred && !(flags & ast::MethodDecl::Impl)) {
    if (className.find('<') == std::string::npos)
      reportInferredMethod(method);
    else
      ++SuppressedFollowOns;
    return nullptr;
  }
  // An initializer sets up `self`; constructing gives the object (or the
  // struct), so there is nothing for it to return.
  if (method->getName() == names::kMethodInit && method->getReturnType()) {
    error(method->getLocation(),
          std::string("'") +
              (method->isModulePrivateInit() ? names::kMethodInitModulePrivate
                                             : names::kMethodInit) +
              "' cannot have a result type: it sets up 'self' and returns "
              "nothing");
    return nullptr;
  }
  // Resolve return type (whether it is written with `!` noted first).
  noteWrittenResult(method);
  ast::Type *retTy =
      inferred ? static_cast<ast::Type *>(Ctx.getPoisonTy()) : Ctx.getVoidTy();
  if (method->getReturnType()) {
    TypeContext what({"method '", method->getName(), "' in '", className, "'"});
    what.setFunction(method);
    allowFuture();
    const SlotType ret =
        resolveSlot(method->getReturnType(), method->getLocation(), what);
    retTy = ret.Ty;
    if (!retTy)
      return nullptr;
    if (ast::Qualifier q = ret.Qual; !q.isUnique()) {
      if (!checkBorrowQualifier(q, method->getReturnType(),
                                method->getResultMode(),
                                "the result of '" + method->getName() + "'",
                                method->getLocation()))
        return nullptr;
      method->setResultQual(q);
    }
    if (!checkResultWellFormed(method, retTy, /*native=*/false))
      return nullptr;
    method->setReturnType(retTy);
  }
  // Resolve parameter types.
  if (!checkDistinctParams(method, "method '" + method->getName() + "' of '" +
                                       className + "'"))
    return nullptr;
  std::vector<ast::Type *> paramTys;
  for (auto &p : method->getMutableParams()) {
    // `self` is the implicit receiver of every method; a parameter of the
    // same name would silently shadow it in the body scope.
    if (p.getName() == names::kSelf) {
      error(p.Loc, "'" + std::string(names::kSelf) +
                       "' cannot be used as a parameter name of method '" +
                       method->getName() + "' in " + typeKindWord(owner) +
                       " '" + className + "'; it is the implicit receiver");
      return nullptr;
    }
    if (!checkBinderName(p.getName(), p.Loc, /*binds=*/!DeclaringDefaultInit,
                         "a parameter name"))
      return nullptr;
    SliceAllowed = p.Mode != ast::ParamMode::Value; // or a slice
    allowFuture(p.Mode);
    TypeContext what({"parameter '", p.getName(), "' of method '",
                      method->getName(), "' in '", className, "'"});
    what.setFunction(method);
    const auto [pty, q] = resolveValueSlot(p.ParamType, p.Loc, what);
    if (!pty)
      return nullptr;
    if (!q.isUnique()) {
      if (!checkBorrowQualifier(q, p.ParamType, p.Mode,
                                "parameter '" + p.getName() + "'", p.Loc))
        return nullptr;
      p.Qual = q;
    }
    p.ParamType = pty;
    paramTys.push_back(pty);
  }

  // A public method of a public type cannot hand an importer a type it
  // could not name (an instantiation's methods are the template's).
  if (!DeclaringDefaultInit && !names::isPrivateName(method->getName()) &&
      !isModuleOwnName(className) && className.find('<') == std::string::npos &&
      method->getName().find('<') == std::string::npos) {
    const std::string who = "method '" + method->getName() + "' of '" +
                            className + "' is public but ";
    bool pub = checkPublicSurface(who + "its result", "method", retTy,
                                  method->getLocation());
    for (size_t i = 0; i < paramTys.size(); ++i)
      pub = checkPublicSurface(who + "parameter '" +
                                   method->getParams()[i].getName() + "'",
                               "method", paramTys[i], method->getLocation()) &&
            pub;
    if (!pub)
      return nullptr;
  }

  // An async method's type is its task's; its colour is its slot's.
  if (method->isAsync()) {
    if (method->getName() == names::kMethodInit) {
      error(method->getLocation(), "'__init__' cannot be 'async': constructing "
                                   "gives the object at once");
      return nullptr;
    }
    // The compiler calls these itself, and has no task to wait for: the
    // ones it calls, by their parameters (a `hash(salt: int)` is the
    // program's own).
    for (const char *implicit : {names::kMethodClone, names::kMethodEquals,
                                 names::kMethodHash, names::kMethodToString})
      if (method->getName() == implicit &&
          method->getParams().size() ==
              (method->getName() == names::kMethodEquals ? 1u : 0u)) {
        error(method->getLocation(),
              "'" + method->getName() +
                  "' cannot be 'async': the compiler calls it, and waits for "
                  "no task");
        return nullptr;
      }
    if (!checkAsyncDecl(method, retTy))
      return nullptr;
    retTy = taskOf(retTy);
    flags |= ast::MethodDecl::Async;
  }
  if (overridden && overridden->isAsync() != method->isAsync()) {
    error(method->getLocation(),
          "override of '" + method->getName() + "' " +
              (overridden->isAsync()
                   ? "must be an 'async fn', like the method it overrides"
                   : "cannot be an 'async fn': the method it overrides is "
                     "not"));
    return nullptr;
  }

  // -- override signature check
  // An override must have an identical signature: same parameter types and
  // return type.  Strict equality is enforced (no covariance).
  if (overridden) {
    auto *ct = ast::cast<ast::ClassType>(owner); // only a class overrides
    if (!checkOverrideModes(method, overridden))
      ok = false;
    const auto &baseParams = overridden->getParamTypes();
    // `clone` alone returns its own class (#369): each class's clone
    // makes an object of that class.
    bool sigMatches = (typesEqual(overridden->getReturnType(), retTy) ||
                       (method->getName() == names::kMethodClone &&
                        isSubclassType(retTy, overridden->getReturnType()))) &&
                      baseParams.size() == paramTys.size();
    for (size_t i = 0; sigMatches && i < paramTys.size(); ++i)
      sigMatches = typesEqual(baseParams[i], paramTys[i]);
    // And in the forms a caller sees (#368), as a function type's: a call
    // through the base gives and takes what the override does, so an
    // override's `-> shared mutable Node` of a base's `-> Node` would be a
    // shared object handed out as a new unique one.
    // (formMeets: a plain `view` parameter takes what any `view` takes.)
    std::string forms; // the forms that differ, when the types do not
    // (A mode that differs is checkOverrideModes's error.)
    if (sigMatches &&
        overridden->getParamModes().Result == method->getResultMode() &&
        !formMeets(overridden->getResultQual(), method->getResultQual(),
                   method->getResultMode(), false))
      forms = "its result is '" +
              qualifiedName(method->getResultQual(), retTy) + "', not '" +
              qualifiedName(overridden->getResultQual(),
                            overridden->getReturnType()) +
              "'";
    for (size_t i = 0; sigMatches && forms.empty() && i < paramTys.size(); ++i)
      if (overridden->getParamModes().mode(i) == method->getParams()[i].Mode &&
          !formMeets(overridden->getParamQual(i), method->getParams()[i].Qual,
                     method->getParams()[i].Mode, true))
        forms = "its parameter '" + method->getParams()[i].getName() +
                "' is '" +
                qualifiedName(method->getParams()[i].Qual, paramTys[i]) +
                "', not '" +
                qualifiedName(overridden->getParamQual(i), baseParams[i]) + "'";
    if (!forms.empty()) {
      error(method->getLocation(),
            "override of '" + signatureString(ct->getSuperClass(), overridden) +
                "' takes and gives the forms it does: " + forms);
      ok = false;
    } else if (!sigMatches) {
      std::vector<ast::Qualifier> quals;
      for (const ast::Param &p : method->getParams())
        quals.push_back(p.Qual);
      error(method->getLocation(),
            "override of '" + signatureString(ct->getSuperClass(), overridden) +
                "' has incompatible signature '" +
                signatureString(ct, method->getName(), retTy,
                                method->getResultQual(), paramTys, quals) +
                "'");
      ok = false;
    }
  }

  // `view fn`: not on __init__, and kept by an override.
  if (!checkViewFnDecl(method, overridden))
    ok = false;
  if (!checkResultDecl(method, /*method=*/true))
    ok = false;

  if (method->isView())
    flags |= ast::MethodDecl::View;
  if (method->isShared())
    flags |= ast::MethodDecl::Shared;
  if (method->isAtomicMethod())
    flags |= ast::MethodDecl::Atomic;
  auto *mdecl =
      Ctx.make<ast::MethodDecl>(method->getLocation(), method->getName(), retTy,
                                std::move(paramTys), flags);
  ast::ParamModes modes = ast::paramModes(method->getParams());
  modes.Result = method->getResultMode();
  mdecl->setParamModes(std::move(modes));
  std::vector<const std::string *> names;
  for (const ast::Param &p : method->getParams())
    names.push_back(p.Name);
  mdecl->setParamNames(std::move(names));
  std::vector<ast::Qualifier> quals; // the prototype
  for (const ast::Param &p : method->getParams())
    quals.push_back(p.Qual);
  mdecl->setParamQuals(std::move(quals));
  mdecl->setResultQual(method->getResultQual());
  mdecl->setModulePrivateInit(method->isModulePrivateInit());
  mdecl->setResultWrittenPlain(
      ast::isa<ast::FallibleType>(ast::stripOptional(retTy)) &&
      PlainWrittenResults.count(method));
  if (inferred)
    InferredMethods[mdecl] = {method, Inference::Pending, nullptr, mdecl,
                              owner};
  return mdecl;
}

void Sema::declareConstructor(ast::ClassDecl *cd, ast::ClassType *ct,
                              [[maybe_unused]] bool again) {
  auto *initDecl = ct->findMethod(names::kMethodInit);
  std::vector<ast::Type *> ctorParams;
  if (initDecl)
    ctorParams = initDecl->getParamTypes();
  // The class name was checked to be free of any function (builtin or
  // otherwise), so this registration never overwrites an existing entry
  // but the class's own constructor, declared again.
  assert((again || !lookupFunction(cd->getName())) &&
         "constructor would overwrite a registered function");
  declareFunction(cd->getName(), ct, ctorParams);
  if (initDecl) {
    FunctionTable[cd->getName()].Modes = initDecl->getParamModes();
    FunctionTable[cd->getName()].ParamQuals = initDecl->getParamQuals();
  }
}

void Sema::reportAbstractConstruction(const ast::ClassType *ct,
                                      ast::SourceLocation loc) {
  // Each slot by the class that declares it pure.
  std::vector<std::string> missing;
  for (const ast::MethodDecl *m : ct->pureSlots())
    missing.push_back("'" +
                      displayName(ct->pureSlotOwner(m->getName())->getName()) +
                      "." + m->getName() + "'");
  std::string msg = "cannot instantiate abstract class '" +
                    displayName(ct->getName()) + "': ";
  for (size_t i = 0; i < missing.size(); ++i) {
    if (i)
      msg += i + 1 == missing.size() ? " and " : ", ";
    msg += missing[i];
  }
  msg += missing.size() == 1 ? " has no implementation"
                             : " have no implementation";
  error(loc, msg);
}

// -- `impl` blocks
//
// An `impl` block's methods join its class: checked like the class body's,
// but called directly instead of through the vtable, so a subclass cannot
// override one, and none may take a name the class or a superclass already
// has.  Its `static fn`s become the module's functions `Type::name`.

/// The class, from @p ct up, that introduces method @p name.
static const ast::ClassType *methodOwner(const ast::ClassType *ct,
                                         const std::string &name) {
  while (ct->getSuperClass() && ct->getSuperClass()->findMethod(name))
    ct = ct->getSuperClass();
  return ct;
}

bool Sema::populateImplMethods(ast::ClassDecl *cd, ast::ClassType *ct,
                               const ast::ImplDecl *only) {
  static const std::vector<ast::ImplDecl *> kNone;
  auto it = ImplsByClass.find(cd->getName());
  bool ok = true;
  // By index: a method's signature may ask for an instance, whose blocks
  // are added to the table this vector is in.
  const std::vector<ast::ImplDecl *> impls =
      it == ImplsByClass.end() ? kNone : it->second;
  for (auto *im : impls) {
    if (only && im != only)
      continue;
    // An instance's copy of a block leaves the block's generic methods
    // (#353) out: they join the instance as templates, by name.
    if (auto of = ImplCopyOf.find(im);
        of != ImplCopyOf.end() && !joinGenericMembers(ct, of->second))
      ok = false;
    // A `Cloneable` block's `clone` is virtual, not final like the other
    // methods of an `impl` block: each class clones as its own type, so a
    // subclass's overrides its superclass's (#369).
    const bool cloneable = isCloneableBlock(im);
    const ast::MethodDecl *superClone =
        cloneable && ct->getSuperClass()
            ? ct->getSuperClass()->findMethod(names::kMethodClone)
            : nullptr;
    bool hasClone = false;
    for (auto *fn : im->getMethods()) {
      if (fn->isStatic())
        continue;
      if (rejectReservedDestroy(fn, ct)) {
        ok = false;
        continue;
      }
      const std::string &name = fn->getName();
      if (name == names::kMethodDeinit && !checkDeinitDecl(fn, ct)) {
        ok = false;
        continue;
      }
      // A generic method (#353) is a template of the class: declared by
      // its instantiations, where it is called.
      if (!fn->getTypeParams().empty()) {
        std::string has;
        if (ct->findMethod(name))
          has = methodOwner(ct, name)->getName();
        if (!has.empty() || methodTemplateOwner(ct, name, has)) {
          error(fn->getLocation(),
                "class '" + cd->getName() + "' already has a method '" + name +
                    "'" +
                    (has == ct->getName() ? "" : " (from '" + has + "')"));
          ok = false;
        } else if (!checkMethodTemplate(cd->getName(), fn, im)) {
          ok = false;
        } else {
          noteMethodTemplate(fn, im, nullptr);
          MethodTemplates[ct->getName()][name] = MethodTemplate{fn, im};
        }
        continue;
      }
      // __init__ is the same here as in the class body: the class's own,
      // never inherited or called through the vtable.  So is __deinit__.
      const bool init =
          name == names::kMethodInit || name == names::kMethodDeinit;
      const bool clone = cloneable && name == names::kMethodClone;
      hasClone = hasClone || clone;
      // `equals` and `toString` are each class's own through its vtable
      // (Obj's slots): a block may write the class's, which overrides its
      // superclass's as one in the class body does.
      const ast::MethodDecl *objSlot =
          (name == names::kMethodEquals || name == names::kMethodToString) &&
                  ct->getSuperClass() && declaringClass(ct, name) != ct
              ? ct->getSuperClass()->findMethod(name)
              : nullptr;
      if (ct->findMethod(name) && !objSlot &&
          !(clone && superClone && declaringClass(ct, name) != ct)) {
        const ast::ClassType *owner = init ? ct : methodOwner(ct, name);
        error(fn->getLocation(),
              "class '" + cd->getName() + "' already has a method '" + name +
                  "'" +
                  (owner == ct ? "" : " (from '" + owner->getName() + "')"));
        ok = false;
        continue;
      }
      if (std::string has; methodTemplateOwner(ct, name, has)) {
        error(fn->getLocation(),
              "class '" + cd->getName() + "' already has a method '" + name +
                  "'" + (has == ct->getName() ? "" : " (from '" + has + "')"));
        ok = false;
        continue;
      }
      std::optional<TypeParamScope> params;
      implTypeParamScope(params, fn);
      if (auto *md =
              declareMethod(fn, ct,
                            clone     ? superClone
                            : objSlot ? objSlot
                                      : nullptr,
                            init || clone || objSlot ? ast::MethodDecl::None
                                                     : ast::MethodDecl::Impl,
                            ok)) {
        ct->addMethod(md);
        cd->addMethod(fn); // checked and lowered with the class body
      } else {
        ok = false;
      }
    }
    // An `impl Cloneable for C;` derives `clone`: the lowering
    // builds a new object from the class's fields (a unique one cloned, a
    // Copyable, `shared` or `weak` one the same).
    if (cloneable && !hasClone) {
      // One the class has already, in its body or another block, a generic
      // one too, is a second `clone`: whichever block comes first, and when
      // the block joins an instance late (#417).  (One it inherits, the
      // derived one overrides: #369.)
      if (std::string has; (ct->findMethod(names::kMethodClone) &&
                            declaringClass(ct, names::kMethodClone) == ct) ||
                           methodTemplateOwner(ct, names::kMethodClone, has)) {
        error(im->getLocation(), "class '" + cd->getName() +
                                     "' already has a method 'clone'" +
                                     (has.empty() || has == ct->getName()
                                          ? ""
                                          : " (from '" + has + "')"));
        RefusedImpls.insert(im);
        ok = false;
        continue;
      }
      // Whether every field has a clone is known once each field's type is
      // whole: until then the check waits (checkPendingCloneDerives).
      bool whole = true;
      for (const ast::ClassType *c = ct; c && whole; c = c->getSuperClass())
        for (const auto &[fname, fty] : c->getFields())
          whole = whole && isWhole(fty);
      // Reported, the method is still declared: its uses are not errors too.
      if (!whole)
        PendingCloneDerives.push_back({cd->getName(), ct, im->getLocation(),
                                       im->isListEntry(), CurrentOrigin,
                                       InstantiationStack});
      else if (!checkCloneDerive(cd->getName(), ct, im->getLocation(),
                                 im->isListEntry()))
        ok = false;
      auto *fn = Ctx.make<ast::FuncDecl>(
          im->getLocation(), Ctx.intern(names::kMethodClone),
          std::vector<ast::Param>{}, ct, nullptr);
      fn->setView(true);
      fn->setDerivedClone(true);
      if (auto *md =
              declareMethod(fn, ct, superClone, ast::MethodDecl::None, ok)) {
        ct->addMethod(md);
        cd->addMethod(fn);
      } else {
        ok = false;
      }
    }
  }
  if (!checkOwnClone(cd, ct))
    ok = false;
  return ok;
}

bool Sema::checkOwnClone(const ast::ClassDecl *cd, ast::ClassType *ct) {
  // A class that inherits `Cloneable` clones as its own type: a
  // superclass's `clone` would make only that superclass's object.
  // (One that opts out has it reported by checkOptOut.)
  ast::ClassType *from = declaringClass(ct, names::kMethodClone);
  if (!from || from == ct || !ct->getSuperClass() ||
      !hasBuiltinTraitImpl(ct->getSuperClass(), names::kTraitCloneable) ||
      optOutOf(ct, names::kTraitCloneable))
    return true;
  // An instance's own may be in a block that waits (joinLateImpls).
  for (const LateImpl &l : LateImpls)
    if (!l.Done && l.Inst == ct->getName() && isCloneableBlock(l.Impl))
      return true;
  std::string msg = "class '" + cd->getName() +
                    "' inherits 'Cloneable' from '" + from->getName() +
                    "', whose 'clone' makes a '" + from->getName() + "': ";
  std::string fix = isListFix(cd->getName(), names::kTraitCloneable);
  if (std::string field = underivableField(ct); !field.empty())
    msg += "write a 'clone' of its own (it cannot derive one: " + field + ")";
  else
    msg += (fix.empty() ? "list 'Cloneable' in its declaration" : fix) +
           " to derive its own, or write a 'clone' of its own";
  error(cd->getLocation(), msg);
  return false;
}

void Sema::reportReservedSuper(const ast::FuncDecl *fn, std::string_view kind,
                               const std::string &owner) {
  error(fn->getLocation(), "'__super__' is reserved for the call of the "
                           "superclass's constructor and cannot be declared "
                           "in " +
                               std::string(kind) + " '" + owner + "'");
}

bool Sema::rejectReservedDestroy(const ast::FuncDecl *fn, ast::Type *owner) {
  // `__deinit__` is the object's own: no `static fn` has the name.
  if (fn->getName() == names::kMethodDeinit && fn->isStatic())
    return !checkDeinitDecl(fn, owner);
  // `__super__(...)` in an `__init__` is the call of the superclass's
  // constructor, which a member of the name would never be.  A generic
  // type's was reported once, of its template (registerGenericTemplates):
  // an instance keeps it, so that its uses are no follow-ons.
  if (fn->getName() == names::kMethodSuper) {
    const std::string name = typeName(owner);
    if (name.find('<') != std::string::npos)
      return false;
    reportReservedSuper(fn, typeKindWord(owner), name);
    return true;
  }
  // Every class's `destroy` (releasing the fields and freeing the object),
  // `__walk` (freezing an `atomic` object's references) and `__parent` (its
  // superclass's vtable, which a class arm of a `match` follows) are the
  // compiler's, in any type.
  return !checkNotCompilerMember(fn->getName(), fn->getLocation(), owner);
}

bool Sema::checkNotCompilerMember(const std::string &name,
                                  ast::SourceLocation loc,
                                  const ast::Type *owner) {
  const char *role = names::compilerMemberRole(name);
  if (!role)
    return true;
  std::string msg = "'";
  msg += name;
  msg += "' is reserved for the compiler-generated ";
  msg += role;
  msg += " and cannot be declared in ";
  auto *ty = const_cast<ast::Type *>(owner);
  if (const auto *st = ast::dyn_cast<ast::StructType>(ty))
    msg += describeStruct(st);
  else {
    msg += typeKindWord(ty);
    msg += " '";
    msg += typeName(ty);
    msg += "'";
  }
  // A struct, a value, is never destroyed.
  if (name == names::kMethodDestroy && ast::isa<ast::StructType>(owner) &&
      !ast::dyn_cast<ast::StructType>(owner)->getVariantEnum())
    msg += " (a struct has none)";
  error(loc, msg);
  return false;
}

void Sema::checkTemplateFieldNames(const ast::Decl *tmpl) {
  if (!TemplateFieldsChecked.insert(tmpl).second)
    return;
  // Not under an instantiation (its notes would name one of many): the
  // template's fields are checked as a struct's are, its own type
  // parameters being type names there (not a generic body's that uses it).
  std::vector<InstantiationFrame> frames =
      std::exchange(InstantiationStack, {});
  auto check = [&](const std::vector<const std::string *> &typeParams,
                   const std::vector<ast::VarDecl *> &fields,
                   const std::string &owner) {
    TypeParamScope params(*this, typeParams);
    for (const ast::VarDecl *field : fields)
      if (checkBinderName(field->getName(), field->getLocation(),
                          /*binds=*/false, "a field name"))
        if (const char *role = names::compilerMemberRole(field->getName()))
          error(field->getLocation(),
                "'" + field->getName() +
                    "' is reserved for the compiler-generated " + role +
                    " and cannot be declared in " + owner);
  };
  if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl))
    check(cd->getTypeParams(), cd->getFields(),
          "class '" + shortTypeName(cd->getName()) + "'");
  else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl))
    check(sd->getTypeParams(), sd->getFields(),
          "struct '" + shortTypeName(sd->getName()) + "'");
  else if (const auto *ed = ast::dyn_cast<ast::EnumDecl>(tmpl))
    for (size_t v = 0; v < ed->getNumVariants(); ++v)
      check(ed->getTypeParams(), ed->getPayload(v),
            "variant '" + *ed->getVariants()[v] + "' of enum '" +
                shortTypeName(ed->getName()) + "'");
  InstantiationStack = std::move(frames);
}

bool Sema::rejectBodyInits(ast::TranslationUnit *tu) {
  bool ok = true;
  for (auto *cds : {&tu->getClassDecls(), &tu->getGenericClassDecls()})
    for (auto *cd : *cds)
      for (auto *m : cd->getMethods()) {
        if (m->getName() != names::kMethodInit)
          continue;
        std::string impl = cd->getName();
        const auto &params = cd->getTypeParams();
        for (size_t i = 0; i < params.size(); ++i)
          (impl += i ? ", " : "<") += *params[i];
        if (!params.empty())
          impl += ">";
        std::string msg = "'";
        msg += names::kMethodInit;
        msg += "' goes in an 'impl' block, not the class body: write 'impl ";
        msg += impl;
        msg += " { fn ";
        msg += names::kMethodInit;
        msg += "(...) { ... } }'";
        error(m->getLocation(), msg);
        ok = false;
      }
  return ok;
}

bool Sema::checkImplDecls(ast::TranslationUnit *tu) {
  StringSet plainStatics; // `Type::name` of each `static fn` not generic
  StringSet localTypes;
  for (auto *cd : tu->getClassDecls())
    localTypes.insert(cd->getName());
  for (auto *sd : tu->getStructDecls())
    localTypes.insert(sd->getName());
  for (auto *ed : tu->getEnumDecls())
    localTypes.insert(ed->getName());
  bool ok = true;
  for (auto *im : tu->getImplDecls()) {
    const std::string &name = im->getTypeName();
    // A generic class's or struct's, checked in registerGenericTemplates.
    if (auto t = ClassTemplates.find(name);
        t != ClassTemplates.end() && !foreignOrigin(t->second))
      continue;
    if (auto t = StructTemplates.find(name);
        t != StructTemplates.end() && !foreignOrigin(t->second))
      continue;
    if (auto t = EnumTemplates.find(name);
        t != EnumTemplates.end() && !foreignOrigin(t->second))
      continue;
    if (ErroneousNames.count(name)) {
      ok = false; // a dropped class was reported with its declaration
      continue;
    }
    auto *ct = Ctx.lookupClassType(name);
    auto *st = Ctx.lookupStructType(name);
    auto *et = Ctx.lookupEnumType(name);
    ast::Type *target = ct   ? static_cast<ast::Type *>(ct)
                        : st ? static_cast<ast::Type *>(st)
                             : static_cast<ast::Type *>(et);
    ast::Type *named = Ctx.lookupType(name);
    std::string why;
    if ((ct && ct->isBuiltin()) || (named && ast::isa<ast::BuiltinType>(named)))
      why = "'" + name +
            "' is a built-in type; an 'impl' block cannot add "
            "methods to it";
    else if ((target && !localTypes.count(name)) ||
             ClassTemplates.count(name) || StructTemplates.count(name) ||
             EnumTemplates.count(name))
      why = std::string("an 'impl' block for a") +
            (st || StructTemplates.count(name) ? " struct"
             : et || EnumTemplates.count(name) ? "n enum"
                                               : " class") +
            " of another module is not supported yet";
    else if (target && !im->getTypeParams().empty()) {
      why = "'" + name + "' is not a generic " + typeKindWord(target) +
            ": write 'impl ";
      why += name + "'";
    } else if (!target && !isFailedImportUse(name) &&
               // An `is` entry's type was declared: what kept it from being
               // registered was reported there.
               !im->isListEntry())
      why = "'impl' for undefined class '" + name + "'";
    if (!why.empty())
      error(im->getLocation(), why);
    if (!target || !why.empty()) {
      ok = false;
      continue;
    }
    if (im->getTrait()) {
      // What a value holds is known once the blocks that may join its
      // parts are decided (joinLateImpls).
      if (!isWhole(target))
        PendingTraitImpls.push_back({im, target, InstantiationStack, nullptr});
      else if (!checkTraitImpl(im, target))
        ok = false;
      continue;
    }
    for (auto *fn : im->getMethods()) {
      if (!fn->isStatic())
        continue;
      // A `static fn` is the function `Type::name`, which on an enum is
      // how a variant is written: the two cannot share a name (#578).
      if (auto *et = ast::dyn_cast<ast::EnumType>(target);
          et && et->findVariant(fn->getName()) >= 0) {
        errorStaticNamedLikeVariant(fn, name);
        ok = false;
        continue;
      }
      if (rejectReservedDestroy(fn, target)) {
        // Its calls are follow-ons.
        ErroneousNames.insert(name + names::kQualSep + fn->getName());
        ok = false;
        continue;
      }
      if (std::string has; methodOf(target, fn->getName()) ||
                           methodTemplateOwner(target, fn->getName(), has)) {
        error(fn->getLocation(), std::string(typeKindWord(target)) + " '" +
                                     name + "' already has a method '" +
                                     fn->getName() + "'");
        ok = false;
        continue;
      }
      // A generic one (#353) is a template of the type: the function
      // `Type::name<args>` of each of its instantiations.
      if (!fn->getTypeParams().empty()) {
        // (A `static fn` of the name that is not generic is a function
        // already, which no method table has.)
        if (plainStatics.count(name + names::kQualSep + fn->getName())) {
          error(fn->getLocation(), std::string(typeKindWord(target)) + " '" +
                                       name + "' already has a method '" +
                                       fn->getName() + "'");
          ok = false;
        } else if (!checkMethodTemplate(name, fn, im)) {
          ok = false;
        } else {
          noteMethodTemplate(fn, im, nullptr);
          MethodTemplates[typeName(target)][fn->getName()] =
              MethodTemplate{fn, im};
        }
        continue;
      }
      fn->setName(Ctx.intern(name + names::kQualSep + fn->getName()));
      plainStatics.insert(fn->getName());
      tu->addFuncDecl(fn);
    }
  }
  ImplsChecked = true;
  if (!checkPendingTraitImpls(false))
    ok = false;
  // What implements a trait is known: the bounded blocks of the instances
  // made so far join the ones that meet their bounds, and then the blocks
  // of the types whose parts they joined are checked, and a derived
  // `clone` can be told of its fields.
  ConformancesKnown = true;
  if (!joinLateImpls())
    ok = false;
  if (!checkPendingTraitImpls(true))
    ok = false;
  if (!checkPendingCloneDerives())
    ok = false;
  // And the claims of the `is` lists, and the enums' lists, that waited.
  if (!checkPendingClaims())
    ok = false;
  if (!checkEnumTraitLists())
    ok = false;
  if (!checkPendingHashables())
    ok = false;
  return ok;
}

bool Sema::checkCloneDerive(const std::string &name, const ast::ClassType *ct,
                            ast::SourceLocation loc, bool listed) {
  // Every field, the superclasses' too, has a clone, or is the same object
  // (`shared`, `weak`) or a value (an `atomic` field gets a cell of its
  // own).
  for (const ast::ClassType *c = ct; c; c = c->getSuperClass())
    for (const auto &[fname, fty] : c->getFields())
      if (!ct->isWeakField(fname) && !ast::isa<ast::AtomicType>(fty) &&
          !isCloneablePart(fty, ct->findFieldQualifier(fname)) &&
          // An archetype stands for any type: whether a `T` has a `clone`
          // is each instance's question (#368), in a part too.
          !(Archetypes &&
            typeName(fty).find(names::kArchetypePrefix) != std::string::npos)) {
        std::string inner;
        isCloneable(fty, &inner);
        // An `is` entry's block is not one the program wrote, and an
        // instance's is its template's.
        std::string msg = listed ? "class '" + name + "' cannot derive 'clone'"
                                 : "'impl Cloneable for " + blockType(name) +
                                       ";' cannot derive 'clone'" +
                                       (name.find('<') == std::string::npos
                                            ? ""
                                            : " for '" + name + "'");
        msg += ": its field '";
        msg += fname;
        msg += "' ('";
        msg += qualifiedName(ct->findFieldQualifier(fname), fty);
        msg += "') has no clone";
        if (!inner.empty()) {
          msg += ": ";
          msg += inner;
        }
        msg += "; write the 'clone' instead";
        error(loc, msg);
        return false;
      }
  return true;
}

std::string Sema::underivableField(const ast::ClassType *ct) {
  // Undecided while a field's type is not whole (checkCloneDerive waits).
  for (const ast::ClassType *c = ct; c; c = c->getSuperClass())
    for (const auto &field : c->getFields())
      if (!isWhole(field.second))
        return "";
  // As checkCloneDerive asks, with the class itself Cloneable.
  const ast::ClassType *saved = std::exchange(AssumedCloneable, ct);
  auto *found = std::exchange(CloneableFound, nullptr);
  std::string why;
  for (const ast::ClassType *c = ct; c && why.empty(); c = c->getSuperClass())
    for (const auto &[fname, fty] : c->getFields()) {
      const ast::Qualifier q = ct->findFieldQualifier(fname);
      if (!ct->isWeakField(fname) && !ast::isa<ast::AtomicType>(fty) &&
          !isCloneablePart(fty, q) &&
          !(Archetypes &&
            typeName(fty).find(names::kArchetypePrefix) != std::string::npos)) {
        why = "its field '" + fname + "' ('" + qualifiedName(q, fty) +
              "') has no clone";
        break;
      }
    }
  AssumedCloneable = saved;
  CloneableFound = found;
  return why;
}

bool Sema::checkPendingCloneDerives() {
  bool ok = true;
  std::vector<PendingCloneDerive> pending =
      std::exchange(PendingCloneDerives, {});
  for (PendingCloneDerive &p : pending) {
    std::vector<InstantiationFrame> saved =
        std::exchange(InstantiationStack, std::move(p.Frames));
    {
      OriginSource inOrigin(*this, p.Origin);
      if (!checkCloneDerive(p.Name, p.Class, p.Loc, p.Listed))
        ok = false;
    }
    InstantiationStack = std::move(saved);
  }
  return ok;
}

bool Sema::checkPendingTraitImpls(bool all) {
  bool ok = true;
  std::vector<PendingTraitImpl> pending = std::exchange(PendingTraitImpls, {});
  std::unordered_set<const ast::Type *> failed;
  for (PendingTraitImpl &p : pending) {
    if (!all && !isWhole(p.Type)) {
      PendingTraitImpls.push_back(std::move(p));
      continue;
    }
    // A type one block of which failed has no more errors to give: an
    // instance made now would not have been made.
    if (failed.count(p.Type))
      continue;
    // Under the instantiations the instance was made in, which its errors
    // note, as deep as an instance made now is checked: an instance a
    // field makes is as deep as one a body makes.
    std::vector<InstantiationFrame> saved =
        std::exchange(InstantiationStack, std::move(p.Frames));
    const size_t savedDepth = std::exchange(CurrentInstantiationDepth, p.Depth);
    {
      OriginSource inOrigin(*this, p.Origin);
      if (!checkTraitImpl(p.Impl, p.Type)) {
        ok = false;
        failed.insert(p.Type);
        dropInstance(p.Type);
      }
    }
    CurrentInstantiationDepth = savedDepth;
    InstantiationStack = std::move(saved);
  }
  return ok;
}

bool Sema::refreshSubclasses(ast::ClassType *ct,
                             const std::vector<ast::MethodDecl *> &before,
                             bool init) {
  // An instance may be a superclass (`class Sub extn Box<S>`, #472), laid
  // out before a block joined it: each class below it takes the slots it
  // has now, and the `__init__` it passes its arguments on to, a superclass
  // before its subclasses.
  std::vector<ast::ClassType *> derived = Ctx.getDerivedClasses(ct);
  const auto depth = [](const ast::ClassType *c) {
    size_t n = 0;
    for (; c; c = c->getSuperClass())
      ++n;
    return n;
  };
  // By depth, never by address; stable, so a depth keeps the classes'
  // order of declaration (getDerivedClasses).
  // NOLINTNEXTLINE(bugprone-nondeterministic-pointer-iteration-order)
  std::stable_sort(derived.begin(), derived.end(),
                   [&](const ast::ClassType *a, const ast::ClassType *b) {
                     return depth(a) < depth(b);
                   });
  std::unordered_map<const ast::ClassType *, std::vector<ast::MethodDecl *>>
      old{{ct, before}};
  for (ast::ClassType *d : derived)
    old[d] = d->getVTable();
  bool ok = true;
  for (ast::ClassType *d : derived) {
    d->refreshVTable(old.at(d->getSuperClass()));
    ast::ClassDecl *cd = classDeclOf(d);
    if (!cd)
      continue;
    // A default one takes its superclass's arguments: made again, and the
    // constructor with it.  No body is checked yet, so none has called it.
    if (auto by = init ? DefaultInits.find(d->getName()) : DefaultInits.end();
        by != DefaultInits.end()) {
      d->dropInitMethod();
      cd->dropMethod(by->second);
      DefaultInits.erase(by);
      if (!declareDefaultInit(cd, d))
        ok = false;
      declareConstructor(cd, d, /*again=*/true);
    }
    // One that inherits a `clone` it did not have clones as its own type.
    if (!checkOwnClone(cd, d))
      ok = false;
  }
  return ok;
}

ast::ClassDecl *Sema::classDeclOf(const ast::ClassType *ct) const {
  for (const auto *list : {&Unit->getClassDecls(), &InstantiatedClassDecls,
                           &ForeignInstantiatedClassDecls})
    for (ast::ClassDecl *cd : *list)
      if (cd->getName() == ct->getName())
        return cd;
  return nullptr;
}

void Sema::dropInstance(const ast::Type *ty) {
  auto *t = const_cast<ast::Type *>(ty);
  std::string name;
  if (auto *ct = ast::dyn_cast<ast::ClassType>(t);
      ct && ClassInstantiationInfo.count(ct))
    ClassInstantiations[name = ct->getName()] = nullptr;
  else if (auto *st = ast::dyn_cast<ast::StructType>(t);
           st && StructInstantiationInfos.count(st))
    StructInstantiations[name = st->getName()] = nullptr;
  else if (auto *et = ast::dyn_cast<ast::EnumType>(t);
           et && EnumInstantiationInfos.count(et))
    EnumInstantiations[name = et->getName()] = nullptr;
  else
    return;
  DroppedInstances.insert(name);
}

bool Sema::isWhole(const ast::Type *ty, const ast::Type *made) const {
  // By a list of its own: a struct may hold a chain of structs as long as
  // the program writes it (populateStructs), and an instance itself.
  std::vector<const ast::Type *> work{ty};
  std::unordered_set<const ast::Type *> seen;
  while (!work.empty()) {
    const ast::Type *t = work.back();
    work.pop_back();
    if (!t || !seen.insert(t).second)
      continue;
    if (const auto *qt = ast::dyn_cast<ast::QualifiedType>(t)) {
      work.push_back(qt->getInnerType());
      continue;
    }
    if (const auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
      work.push_back(ot->getInnerType());
      continue;
    }
    if (const auto *tk = ast::dyn_cast<ast::TaskType>(t)) {
      work.push_back(tk->getInnerType());
      continue;
    }
    if (const auto *fa = ast::dyn_cast<ast::FixedArrayType>(t)) {
      work.push_back(fa->getElementType());
      continue;
    }
    if (const auto *ft = ast::dyn_cast<ast::FallibleType>(t)) {
      work.push_back(ft->getSuccessType());
      work.insert(work.end(), ft->getErrorTypes().begin(),
                  ft->getErrorTypes().end());
      continue;
    }
    const std::string *name = nullptr;
    const std::vector<ast::Type *> *args = nullptr;
    const auto *ct = ast::dyn_cast<ast::ClassType>(t);
    const auto *st = ast::dyn_cast<ast::StructType>(t);
    const auto *et = ast::dyn_cast<ast::EnumType>(t);
    if (ct) {
      if (ct->isBuiltin() || (Archetypes && Archetypes->Classes.count(ct)))
        continue;
      name = &ct->getName();
      if (auto it =
              ClassInstantiationInfo.find(const_cast<ast::ClassType *>(ct));
          it != ClassInstantiationInfo.end())
        args = &it->second.Args;
    } else if (st) {
      name = &st->getName();
      if (auto it =
              StructInstantiationInfos.find(const_cast<ast::StructType *>(st));
          it != StructInstantiationInfos.end())
        args = &it->second.Args;
    } else if (et) {
      name = &et->getName();
      if (auto it =
              EnumInstantiationInfos.find(const_cast<ast::EnumType *>(et));
          it != EnumInstantiationInfos.end())
        args = &it->second.Args;
    } else if (const auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
      // (A struct is a tuple with a name: asked by its name, above.)
      work.insert(work.end(), tt->getElementTypes().begin(),
                  tt->getElementTypes().end());
      continue;
    }
    if (!name)
      continue; // a number, a function value: nothing waits
    // Until the module's `impl` blocks are recorded, a type of the module
    // may get a conformance yet, and so may any instance.
    if (!ConformancesRecorded) {
      if (args || !ImportedTypeOrigins.count(*name))
        return false;
      continue;
    }
    if (args) {
      if (t != made && HalfMade.count(t))
        return false;
      for (const LateImpl &l : LateImpls)
        if (!l.Done && l.Inst == *name)
          return false;
      work.insert(work.end(), args->begin(), args->end());
    }
    // A class is what it says it is, and what its superclass is; a value is
    // what its fields are.
    if (ct) {
      work.push_back(ct->getSuperClass());
    } else if (st) {
      if (UnlaidStructs.count(st))
        return false;
      work.insert(work.end(), st->getElementTypes().begin(),
                  st->getElementTypes().end());
    } else {
      for (size_t v = 0; v < et->getNumVariants(); ++v)
        work.push_back(et->getPayload(v));
    }
  }
  return true;
}

bool Sema::checkDeinitDecl(const ast::FuncDecl *fn, const ast::Type *owner) {
  std::string why;
  const bool object = ast::isa<ast::ClassType>(owner);
  if (!object && !ast::isa<ast::StructType>(owner))
    why = "is a class's or a struct's: " + typeKindPhrase(owner) + " has none";
  else if (fn->isStatic() || fn->isView() || fn->isShared())
    why = "is a plain 'fn', not a 'static', 'view' or 'shared' one";
  else if (fn->isAsync())
    why = object ? "cannot be 'async': an object is destroyed where its last "
                   "reference goes, which waits for no task"
                 : "cannot be 'async': a value is destroyed where its storage "
                   "ends, which waits for no task";
  else if (!fn->getParams().empty())
    why = "takes no parameters";
  else if (fn->getReturnType() || fn->hasInferredResult())
    why = "returns nothing";
  else if (!fn->getBody())
    why = "needs a body";
  if (why.empty())
    return true;
  error(fn->getLocation(), std::string("'") + names::kMethodDeinit + "' " +
                               why + " ('fn __deinit__() { ... }' runs when " +
                               (object ? "the object" : "the value") +
                               " is destroyed)");
  return false;
}

bool Sema::joinsLater(const ast::ImplDecl *im,
                      const std::vector<ast::Type *> &args) const {
  // The archetype check asks of its own stand-ins.
  if (Archetypes)
    return false;
  bool bounded = false;
  bool sends = false;
  for (const auto &bs : im->getTypeParamBounds())
    for (const ast::Type *b : bs) {
      bounded = true;
      // What may cross is told by every class it may hold, and every
      // subclass of those (uncrossable).
      sends = sends || (namesBuiltinTrait(b) &&
                        traitAnnotationName(b) == names::kTraitSendable);
    }
  if (!bounded)
    return false;
  return (sends && !ConformancesKnown) ||
         !std::all_of(args.begin(), args.end(),
                      [&](const ast::Type *a) { return isWhole(a); });
}

bool Sema::isCloneableBlock(const ast::ImplDecl *im) const {
  // (`impl !Cloneable for C;` gives no `clone`.)
  return im->getTrait() && !im->isNegative() &&
         namesBuiltinTrait(im->getTrait()) &&
         traitAnnotationName(im->getTrait()) == names::kTraitCloneable;
}

ast::ImplDecl *
Sema::cloneImplFor(ast::ImplDecl *im, const std::string &instName,
                   const std::vector<ast::Type *> &args,
                   const std::vector<const std::string *> &typeParams,
                   bool foreign) {
  // By the block's own names for the type parameters.
  ast::ASTCloner c =
      instanceCloner(im->getTypeParams(), args, instName, foreign);
  c.writeParamsAs(im->getTypeParams(), typeParams);
  ast::ImplDecl *copy = c.cloneImplDecl(im, instName);
  ImplCopyOf[copy] = im;
  ImplsByClass[instName].push_back(copy);
  noteImplTypeParams(im, copy);
  return copy;
}

void Sema::instancesMade() {
  if (JoiningLateImpls || !ConformancesKnown)
    return;
  joinLateImpls();
  checkPendingTraitImpls(true);
  checkPendingCloneDerives();
  checkPendingClaims();
  checkEnumTraitLists();
  if (TraitImplsKnown) {
    checkPendingBounds();
    checkPendingAsyncResults();
  }
}

bool Sema::joinLateImpls() {
  if (JoiningLateImpls)
    return true;
  JoiningLateImpls = true;
  bool ok = true;
  // The instance a waiting block is for, and the context it was asked in.
  struct Target {
    ast::ClassType *Class = nullptr;
    ast::StructType *Struct = nullptr;
    ast::EnumType *Enum = nullptr;
    ast::Type *type() const {
      return Class  ? static_cast<ast::Type *>(Class)
             : Enum ? static_cast<ast::Type *>(Enum)
                    : static_cast<ast::Type *>(Struct);
    }
  };
  const auto targetOf = [&](const LateImpl &l) {
    Target t;
    if (!l.Base) // the instance was not made
      return t;
    if (l.Base->Class) {
      auto it = ClassInstantiations.find(l.Inst);
      t.Class = it == ClassInstantiations.end() ? nullptr : it->second;
    } else if (l.Base->Enum) {
      auto it = EnumInstantiations.find(l.Inst);
      t.Enum = it == EnumInstantiations.end() ? nullptr : it->second;
    } else {
      auto it = StructInstantiations.find(l.Inst);
      t.Struct = it == StructInstantiations.end() ? nullptr : it->second;
    }
    return t;
  };
  // Whether the bounds of LateImpls[i] hold, asked as where its instance
  // was made.
  // (A copy of what it needs: the question may make an instance, whose
  // blocks join the list.)
  const auto holds = [&](size_t i) {
    const LateImpl &l = LateImpls[i];
    const ast::Decl *tmpl = l.Template;
    const ast::ImplDecl *im = l.Impl;
    const std::vector<ast::Type *> args = l.Args;
    const ModuleTemplates *origin = l.Origin;
    std::vector<InstantiationFrame> savedStack =
        std::exchange(InstantiationStack, l.Frames);
    std::vector<InstantiatingTemplate> savedTemplates =
        std::exchange(InstantiatingTemplates, l.Base->Templates);
    bool yes;
    {
      OriginSource inOrigin(*this, origin);
      MakingInstance making(*this, tmpl, args);
      yes = implBoundsHold(im, args);
    }
    InstantiatingTemplates = std::move(savedTemplates);
    InstantiationStack = std::move(savedStack);
    return yes;
  };
  // Joins LateImpls[i] to its instance @p t.
  const auto join = [&](size_t i, const Target &t) {
    LateImpl l = std::move(LateImpls[i]);
    if (DroppedInstances.count(l.Inst))
      return; // another of its blocks failed
    ast::ClassType *ct = t.Class;
    ast::StructType *st = t.Struct;
    ast::EnumType *et = t.Enum;
    ast::Type *type = t.type();
    // As where the instance was made: in its module's file, under the
    // instantiations in progress there.
    std::vector<InstantiationFrame> savedStack =
        std::exchange(InstantiationStack, std::move(l.Frames));
    std::vector<InstantiatingTemplate> savedTemplates =
        std::exchange(InstantiatingTemplates, l.Base->Templates);
    ast::ImplDecl *copy = nullptr;
    std::vector<ast::MethodDecl *> slots; // the class's, before the block
    if (ct)
      slots = ct->getVTable();
    bool init = false;
    {
      OriginSource inOrigin(*this, l.Origin);
      MakingInstance making(*this, l.Template, l.Args);
      const std::vector<const std::string *> &typeParams =
          ct   ? ast::cast<ast::ClassDecl>(l.Template)->getTypeParams()
          : et ? ast::cast<ast::EnumDecl>(l.Template)->getTypeParams()
               : ast::cast<ast::StructDecl>(l.Template)->getTypeParams();
      copy =
          cloneImplFor(l.Impl, l.Inst, l.Args, typeParams, l.Origin != nullptr);
      TypeParamScope params(*this, typeParams);
      // The block's `__init__` replaces the default one the instance was
      // made with, and so the constructor.  No body is checked while an
      // instance is made, so none has called it yet.
      init = std::any_of(copy->getMethods().begin(), copy->getMethods().end(),
                         [](const ast::FuncDecl *fn) {
                           return fn->getName() == names::kMethodInit &&
                                  !fn->isStatic();
                         });
      auto byDefault = init ? DefaultInits.find(l.Inst) : DefaultInits.end();
      if (byDefault != DefaultInits.end()) {
        if (ct) {
          ct->dropInitMethod();
          l.Base->Class->dropMethod(byDefault->second);
        } else {
          st->dropInitMethod();
          l.Base->Struct->dropMethod(byDefault->second);
        }
        DefaultInits.erase(byDefault);
      }
      // One whose block fails is wrong, as it would be made now.
      if (!(ct   ? populateImplMethods(l.Base->Class, ct, copy)
            : et ? populateImplMethods(l.Base->Enum, et, copy)
                 : populateImplMethods(l.Base->Struct, st, copy))) {
        ok = false;
        dropInstance(type);
      } else {
        if (init) {
          if (ct)
            declareConstructor(l.Base->Class, ct, /*again=*/true);
          else
            declareConstructor(l.Base->Struct, st, /*again=*/true);
        }
        // A class's `clone` takes a slot, or fills its superclass's.
        if (ct && isCloneableBlock(copy))
          ct->updateAbstract();
        if (copy->getTrait() && !checkTraitImpl(copy, type)) {
          ok = false;
          dropInstance(type);
        }
      }
    }
    InstantiatingTemplates = std::move(savedTemplates);
    InstantiationStack.pop_back(); // the instance's own request
    declareInstantiationStatics(l.Inst, type, *l.Base, copy);
    InstantiationStack = std::move(savedStack);
    if (ct && (init || ct->getVTable() != slots) &&
        !refreshSubclasses(ct, slots, init))
      ok = false;
  };
  // Without its block, a class instance clones as its superclass.
  const auto refuse = [&](size_t i, const Target &t) {
    if (t.Class && isCloneableBlock(LateImpls[i].Impl) &&
        !checkOwnClone(LateImpls[i].Base->Class, t.Class))
      ok = false;
  };
  // Each block is decided once what its bounds ask is known: when its
  // arguments are whole, which a block decided before it may make them.  A
  // block that joins may ask for an instance, whose own blocks wait in turn.
  for (;;) {
    size_t next = LateImpls.size();
    std::vector<size_t> rest;
    for (size_t i = 0; i < LateImpls.size(); ++i) {
      LateImpl &l = LateImpls[i];
      if (l.Done)
        continue;
      if (!targetOf(l).type()) {
        l.Done = true;
        continue;
      }
      if (std::all_of(l.Args.begin(), l.Args.end(),
                      [&](const ast::Type *a) { return isWhole(a); })) {
        next = i;
        break;
      }
      rest.push_back(i);
    }
    if (next < LateImpls.size()) {
      const Target t = targetOf(LateImpls[next]);
      LateImpls[next].Done = true;
      if (holds(next))
        join(next, t);
      else
        refuse(next, t);
      continue;
    }
    if (rest.empty())
      break;
    // What is left waits on each other: an instance whose arguments hold
    // instances of their own, a struct that holds itself through the very
    // instance whose block is decided.  Such blocks join together when
    // their bounds hold with all of them joined: the most that can, as
    // each of them would if every type were declared first.
    std::vector<std::pair<const ast::Type *, TraitRef>> assumed;
    const auto assume = [&](size_t i) {
      const ast::Type *ty = targetOf(LateImpls[i]).type();
      if (std::optional<TraitRef> tr = saidTrait(LateImpls[i].Impl, ty)) {
        assumed.emplace_back(ty, *tr);
        TraitImpls[ty].push_back(*tr);
      }
    };
    const auto retract = [&] {
      for (const auto &[ty, tr] : assumed) {
        std::vector<TraitRef> &impls = TraitImpls[ty];
        if (auto it = std::find_if(
                impls.begin(), impls.end(),
                [&](const TraitRef &t) { return sameTraitRef(t, tr); });
            it != impls.end())
          impls.erase(it);
      }
      assumed.clear();
    };
    // Decides the blocks @p which: those of @p joins join.
    const auto decide = [&](const std::vector<size_t> &which,
                            const std::vector<size_t> &joins) {
      std::vector<Target> targets;
      for (size_t i : which) {
        targets.push_back(targetOf(LateImpls[i]));
        LateImpls[i].Done = true;
      }
      for (size_t k = 0; k < which.size(); ++k)
        if (std::find(joins.begin(), joins.end(), which[k]) != joins.end())
          join(which[k], targets[k]);
        else
          refuse(which[k], targets[k]);
    };
    // A block that opts out (`impl !Sendable for Bx<T is Cloneable>;`)
    // takes a trait away, which a bound of another may ask: it is decided
    // first, with the most of the others that can join assumed, and they
    // are decided again once it has joined.
    std::vector<size_t> optOuts;
    std::vector<size_t> together;
    for (size_t i : rest)
      (LateImpls[i].Impl->isNegative() ? optOuts : together).push_back(i);
    for (bool changed = true; changed;) {
      for (size_t i : together)
        assume(i);
      const size_t before = together.size();
      together.erase(std::remove_if(together.begin(), together.end(),
                                    [&](size_t i) { return !holds(i); }),
                     together.end());
      retract();
      changed = together.size() != before;
    }
    if (optOuts.empty()) {
      decide(rest, together);
      continue;
    }
    for (size_t i : together)
      assume(i);
    std::vector<size_t> hold;
    for (size_t i : optOuts)
      if (holds(i))
        hold.push_back(i);
    retract();
    decide(optOuts, hold);
  }
  LateImpls.clear();
  JoiningLateImpls = false;
  return ok;
}

bool Sema::checkClassBodies() {
  // Phase 5: Type-check method bodies (class types, fields, method signatures,
  // constructors, and all free functions are registered by now).
  bool ok = true;
  for (auto *cd : SortedClasses) {
    // An erroneous class is incomplete (members that failed to resolve are
    // missing), so its bodies would only produce follow-on errors.
    if (ErroneousClasses.count(cd->getName()))
      continue;
    if (!visitClassDecl(cd))
      ok = false;
  }
  return ok;
}

// -- visitMethodDecl / visitClassDecl

bool Sema::visitMethodDecl(ast::MethodDecl *) {
  // MethodDecl nodes are not produced by the parser; nothing to do.
  return true;
}

bool Sema::visitClassDecl(ast::ClassDecl *node) {
  // By the time we reach here (Phase 5), all ClassType stubs are already
  // populated with field types and method signatures.  We only type-check
  // the method bodies.
  auto *ct = Ctx.lookupClassType(node->getName());
  assert(ct && "ClassType must exist before visitClassDecl body-check");
  bool ok = true;
  for (auto *method : node->getMethods()) {
    // A pure virtual method has no body to check (a bodiless `__init__`
    // was reported by rejectBodyInits).
    if (method->getBody() && !checkMethodBodyOnce(method, ct))
      ok = false;
  }
  return ok;
}

bool Sema::checkMethodBodyOnce(ast::FuncDecl *method, ast::Type *owner) {
  auto it = InferredMethods.find(methodOf(owner, method->getName()));
  if (it == InferredMethods.end() || it->second.Decl != method)
    return checkMethodBody(method, owner);
  // One whose result is inferred was checked where it was first called
  // (inferMethodResult), or is now.
  InferredFunction &fn = it->second;
  if (fn.State == Inference::Pending) {
    fn.State = Inference::InProgress;
    fn.State =
        checkMethodBody(method, owner) ? Inference::Done : Inference::Failed;
  }
  return fn.State == Inference::Done;
}

bool Sema::checkMethodBody(ast::FuncDecl *method, ast::Type *owner) {
  auto *ct = ast::dyn_cast<ast::ClassType>(owner);
  ClassContext ctx;
  ctx.ClassType = ct;
  ctx.Struct = ast::dyn_cast<ast::StructType>(owner);
  ctx.Enum = ast::dyn_cast<ast::EnumType>(owner);
  const std::string &name = ct           ? ct->getName()
                            : ctx.Struct ? ctx.Struct->getName()
                                         : ctx.Enum->getName();
  ctx.MethodName = method->getName();
  ctx.ViewMethod = method->isView();
  ctx.SharedMethod = method->isShared();
  // A derived `__init__` calls `__super__(...)` first whenever its
  // superclass (other than the implicit Obj root) declares an `__init__`
  // at all, even a zero-parameter one, so the base initializer always runs.
  const bool init = method->getName() == names::kMethodInit;
  ctx.FrontSuperCall =
      init ? frontSuperCall(method->getBody()->getStatements()) : nullptr;
  if (init && ct && ct->getSuperClass() &&
      ct->getSuperClass() != Ctx.getObjTy() &&
      ct->getSuperClass()->findMethod(names::kMethodInit) &&
      !doesNothing(ct->getSuperClass()))
    ctx.SuperInitRequired = true;
  std::optional<TypeParamScope> params;
  implTypeParamScope(params, method);

  // The signature was resolved when the method joined its type
  // (declareMethod); resolveSlot is idempotent.  One written `=> expression`
  // with no result type is checked against none, and takes its expression's
  // (#480).
  const bool inferring =
      method->hasInferredResult() && !method->getReturnType();
  ast::Type *retTy = inferring ? nullptr : Ctx.getVoidTy();
  // The result's qualifier (`-> shared N`) is what its `return`s flow into.
  ast::Qualifier resultQual = method->getResultQual();
  if (method->getReturnType()) {
    allowFuture();
    const SlotType ret =
        resolveSlot(method->getReturnType(), method->getLocation(),
                    "method '" + method->getName() + "'");
    retTy = ret.Ty;
    if (resultQual.isUnique())
      resultQual = ret.Qual;
  }
  std::vector<ast::Type *> paramTys;
  for (auto &p : method->getParams()) {
    // (The parameter's form is recorded on it, p.Qual.)  Poisoned if it
    // does not resolve: a type with an erroneous signature has its bodies
    // skipped.
    auto *pty = resolveSlot(p.ParamType, method->getLocation(),
                            "parameter '" + p.getName() + "'")
                    .Ty;
    paramTys.push_back(pty ? pty : Ctx.getPoisonTy());
  }
  ClassContext *savedCtx = std::exchange(CurrentClassCtx, &ctx);
  ast::Type *savedRetTy = std::exchange(CurrentReturnType, retTy);
  const ResultContext savedResult = CurrentResult;
  const ast::Qualifier savedResultQual =
      std::exchange(CurrentResultQual, resultQual);
  bool ok = true;
  {
    ScopeGuard guard(*this);
    // A class's `self` is written in every method but a `view fn`
    // (`__init__` builds it); a `shared fn`'s is shared, a Copyable
    // reference it may hand on; an `atomic fn`'s is an `atomic`, which is
    // what the method promises: its object's `atomic` fields are written
    // and the rest of it is read.  A value's `self` is the receiver's
    // storage: read-only in a `view fn` (frozenPlace), the caller's
    // variable, field or element to change in any other method, as an
    // `inout` parameter is.
    CurrentScope->declare(
        names::kSelf, owner,
        !ct ? ast::Qualifier{}
        : method->isAtomicMethod()
            ? ast::Qualifier{ast::QualForm::Atomic, /*Mutable=*/false}
            : ast::Qualifier{method->isShared() ? ast::QualForm::Shared
                                                : ast::QualForm::Unique,
                             !method->isView()});
    declareParams(method, paramTys);

    // What the body does to `self`, for warnMissingViewFns.
    if (!init) {
      CurrentMethodUse = &MethodUses.emplace_back();
      CurrentMethodUse->Class = ct;
      CurrentMethodUse->Struct = ctx.Struct;
      CurrentMethodUse->Enum = ctx.Enum;
      CurrentMethodUse->Decl = method;
    }
    // The method's moves, futures and loop depths are its own (the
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
    ok = visitBody(method->getBody()->getStatements());
    if (ok && !FlowEnded)
      checkTasksAwaited(CurrentScope, nullptr, method->getLocation());
    LoopDepth = savedLoopDepth;
    DeclLoopDepth = std::move(savedDeclDepths);
    FlowEnded = savedFlowEnded;
    LoopMoveStack = std::move(savedLoopMoves);
    MovedVars = std::move(savedMoves);
    FunctionScope = savedFunctionScope;
    TaskLocals = std::move(savedTasks);
    CurrentMethodUse = nullptr;
    if (ok && inferring)
      retTy = inferredMethodResult(method, owner);
  }
  const bool bodyOk = ok && retTy;
  ok = bodyOk;
  if (bodyOk && !returnsNoValue(retTy) &&
      !detail::blockAlwaysReturns(method->getBody()->getStatements())) {
    error(method->getLocation(), "non-void method '" + method->getName() +
                                     "' in " + typeKindWord(owner) + " '" +
                                     name + "' does not always return a value");
    ok = false;
  }
  // A `__super__(...)` anywhere but first was reported at the call, so a
  // body that checked calls it first or not at all.
  if (bodyOk && ctx.SuperInitRequired && !ctx.FrontSuperCall) {
    const std::string &super = ct->getSuperClass()->getName();
    std::string msg = "'";
    msg += names::kMethodInit;
    msg += "' in class '" + name + "' must call '";
    msg += names::kMethodSuper;
    msg += "' as its first statement because its superclass '";
    msg += super + "' ";
    if (auto d = DefaultInits.find(super); d != DefaultInits.end()) {
      msg += "has fields to initialize (its default '";
      msg += names::kMethodInit;
      msg += "' takes " + paramList(d->second) + ")";
    } else {
      msg += "has an '";
      msg += names::kMethodInit;
      msg += "'";
    }
    error(method->getLocation(), msg);
    ok = false;
  }
  // Definite assignment: every own field is set on every path out of
  // `__init__` (an enum has neither).  Run after the body checks, so the
  // subjects' types (match exhaustiveness) are resolved.
  if (bodyOk && init && !ctx.Enum) {
    std::vector<std::pair<std::string, ast::Type *>> own;
    if (!ct)
      for (size_t i = 0; i < ctx.Struct->getNumFields(); ++i)
        own.emplace_back(ctx.Struct->getFieldName(i),
                         ctx.Struct->getElementType(i));
    if (!checkInitFieldsAssigned(ct ? ct->getFields() : own, method->getBody(),
                                 method->getLocation(), typeKindWord(owner),
                                 name))
      ok = false;
  }
  CurrentReturnType = savedRetTy;
  CurrentResult = savedResult;
  CurrentResultQual = savedResultQual;
  CurrentClassCtx = savedCtx;
  return ok;
}

ast::Type *Sema::inferredMethodResult(ast::FuncDecl *method, ast::Type *owner) {
  const std::string &name = method->getName();
  ast::Type *ty =
      returnedType(method->getBody(), "the result of '" + name + "'",
                   "fn " + name + "(...) { ...; }");
  if (!ty)
    return nullptr;
  // What declareMethod checks of a written result, and
  // checkTemplateSurfaces of a template's.
  const std::string className = typeName(owner);
  const std::string what = "method '" + name + "' of '" +
                           detail::writtenName(className) +
                           "' is public but its result";
  if (!names::isPrivateName(name) && !isModuleOwnName(className) &&
      (className.find('<') == std::string::npos &&
               name.find('<') == std::string::npos
           ? !checkPublicSurface(what, "method", ty, method->getLocation())
           : !checkInferredSurface(className + names::kQualSep + name, what,
                                   "method", ty, method->getLocation())))
    return nullptr;
  // Written back, with the form its `return` gave it (visitReturnStmt).
  ast::MethodDecl *md = methodOf(owner, name);
  method->setReturnType(ty);
  md->setReturnType(ty);
  if (!CurrentResultQual.isUnique()) {
    method->setResultQual(CurrentResultQual);
    md->setResultQual(CurrentResultQual);
  }
  return ty;
}

// -- Generics: templates, instantiation, type-argument inference
//
// See the comment block in Sema.h ("Generics") and
// docs/language/13-generics.md for the design.  In short: a generic declaration
// is a template that is registered by name and never checked itself; each use
// with a distinct tuple of canonical type arguments clones the declaration with
// the type parameters substituted (ast::ASTCloner), registers the clone under
// its canonical name (`Box<int>`) exactly like a hand-written class/function,
// and queues its bodies for checking.  Instantiations are ordinary ClassTypes /
// functions afterwards, so the lowering and the module exporter need no
// generics-specific paths.

bool Sema::registerGenericTemplates(ast::TranslationUnit *tu) {
  bool ok = true;
  LocalClassNames.clear();
  // By its canonical name and as the module writes it (`Node`), before the
  // classes are registered (qualifyOwnTypes).
  for (auto *cd : tu->getClassDecls()) {
    LocalClassNames.insert(cd->getName());
    LocalClassNames.insert(shortTypeName(cd->getName()));
  }
  // Every template's name, whatever the declaration order: a template is
  // a type a parameter must not shadow, before and after its registration.
  StringSet templateNames;
  for (auto *cd : tu->getGenericClassDecls())
    templateNames.insert(cd->getName());
  for (auto *sd : tu->getGenericStructDecls())
    templateNames.insert(sd->getName());
  for (auto *ed : tu->getGenericEnumDecls())
    templateNames.insert(ed->getName());

  // A type parameter list must not repeat a name, and a parameter must not
  // shadow a type: inside the template `T` would silently mean the type
  // argument instead of the class, or -- since the parser resolves known
  // names at parse time -- the class instead of the type argument.
  auto checkTypeParams = [&](const std::vector<const std::string *> &params,
                             const std::string &what, const std::string &name,
                             ast::SourceLocation loc) -> bool {
    bool pok = true;
    StringSet seen;
    for (auto *p : params) {
      if (!seen.insert(*p).second) {
        std::string msg = "duplicate type parameter '";
        msg += *p;
        msg += "' in ";
        msg += what;
        msg += " '";
        msg += name;
        msg += "'";
        error(loc, msg);
        pok = false;
        continue;
      }
      if (Ctx.lookupType(*p) || LocalClassNames.count(*p) ||
          ClassTemplates.count(*p) || StructTemplates.count(*p) ||
          EnumTemplates.count(*p) || templateNames.count(*p)) {
        std::string msg = "type parameter '";
        msg += *p;
        msg += "' of ";
        msg += what;
        msg += " '";
        msg += name;
        msg += "' shadows a type of the same name";
        error(loc, msg);
        pok = false;
      }
    }
    return pok;
  };

  for (auto *cd : tu->getGenericClassDecls()) {
    if (ClassTemplates.count(cd->getName())) {
      error(cd->getLocation(),
            "redefinition of generic class '" + cd->getName() + "'");
      ok = false;
      continue;
    }
    if (!checkDeclNameAvailable(cd->getName(), cd->getLocation(),
                                DeclKind::Class)) {
      ok = false;
      continue;
    }
    if (!checkTypeParams(cd->getTypeParams(), "generic class", cd->getName(),
                         cd->getLocation())) {
      ErroneousNames.insert(cd->getName()); // its uses are follow-ons
      ok = false;
      continue;
    }
    ClassTemplates[cd->getName()] = cd;
    // A member named `__super__`: once, of the template (each instance
    // drops it without a word, rejectReservedDestroy).
    for (const ast::FuncDecl *fn : cd->getMethods())
      if (fn->getName() == names::kMethodSuper) {
        reportReservedSuper(fn, "class", cd->getName());
        ok = false;
      }
  }

  checkTemplateSuperclassCycles(tu);

  for (auto *sd : tu->getGenericStructDecls()) {
    if (StructTemplates.count(sd->getName())) {
      error(sd->getLocation(),
            "redefinition of generic struct '" + sd->getName() + "'");
      ok = false;
      continue;
    }
    if (!checkDeclNameAvailable(sd->getName(), sd->getLocation(),
                                DeclKind::Struct)) {
      ok = false;
      continue;
    }
    if (!checkTypeParams(sd->getTypeParams(), "generic struct", sd->getName(),
                         sd->getLocation())) {
      ErroneousNames.insert(sd->getName()); // its uses are follow-ons
      ok = false;
      continue;
    }
    StructTemplates[sd->getName()] = sd;
  }

  for (auto *ed : tu->getGenericEnumDecls()) {
    if (EnumTemplates.count(ed->getName())) {
      error(ed->getLocation(),
            "redefinition of generic enum '" + ed->getName() + "'");
      ok = false;
      continue;
    }
    if (!checkDeclNameAvailable(ed->getName(), ed->getLocation(),
                                DeclKind::Enum)) {
      ok = false;
      continue;
    }
    if (!checkTypeParams(ed->getTypeParams(), "generic enum", ed->getName(),
                         ed->getLocation())) {
      ErroneousNames.insert(ed->getName()); // its uses are follow-ons
      ok = false;
      continue;
    }
    // Its variants are its instantiations': checked once, here (a repeated
    // one is left out of them, as visitEnumDecl leaves it out of an enum).
    StringSet seen;
    for (auto *v : ed->getVariants())
      if (!seen.insert(*v).second) {
        error(ed->getLocation(),
              "duplicate variant '" + *v + "' in enum '" + ed->getName() + "'");
        ok = false;
      }
    EnumTemplates[ed->getName()] = ed;
  }
  // What a generic enum's `is` list names is the same for every instance:
  // said once, here, as a generic class's entries are (checkImplTrait).
  // (Its traits are known: declareTraits ran.)
  for (auto *ed : tu->getGenericEnumDecls())
    if (EnumTemplates.count(ed->getName()) && !checkEnumTraitNames(ed))
      ok = false;

  for (auto *fn : tu->getGenericFuncDecls()) {
    if (FuncTemplates.count(fn->getName())) {
      error(fn->getLocation(),
            "redefinition of generic function '" + fn->getName() + "'");
      ok = false;
      continue;
    }
    if (!checkDeclNameAvailable(fn->getName(), fn->getLocation(),
                                DeclKind::Function)) {
      ok = false;
      continue;
    }
    if (!checkTypeParams(fn->getTypeParams(), "generic function", fn->getName(),
                         fn->getLocation())) {
      ErroneousNames.insert(fn->getName()); // its calls are follow-ons
      ok = false;
      continue;
    }
    if (!checkDistinctParams(fn, "function '" + fn->getName() + "'")) {
      ErroneousNames.insert(fn->getName()); // calls are follow-ons
      ok = false;
      continue;
    }
    if (fn->isNative()) {
      std::vector<ast::Type *> annotations;
      for (const ast::Param &p : fn->getParams())
        annotations.push_back(p.ParamType);
      if (!checkNativeParamModes(fn, annotations)) {
        ErroneousNames.insert(fn->getName()); // calls are follow-ons
        ok = false;
        continue;
      }
    }
    FuncTemplates[fn->getName()] = fn;
  }

  // The `impl` blocks of the generic classes, structs and enums: each
  // instantiation gets a copy (instantiateClass, instantiateStruct,
  // instantiateEnum).  One of another module's is checkImplDecls's to
  // reject.
  std::vector<std::pair<const ast::Decl *, const ast::ImplDecl *>> blocks;
  for (auto *im : tu->getImplDecls()) {
    const std::string &name = im->getTypeName();
    const ast::Decl *tmpl = nullptr;
    const std::vector<const std::string *> *want = nullptr;
    const char *kind = "class";
    if (auto t = ClassTemplates.find(name); t != ClassTemplates.end()) {
      tmpl = t->second;
      want = &t->second->getTypeParams();
    } else if (auto s = StructTemplates.find(name);
               s != StructTemplates.end()) {
      tmpl = s->second;
      want = &s->second->getTypeParams();
      kind = "struct";
    } else if (auto e = EnumTemplates.find(name); e != EnumTemplates.end()) {
      tmpl = e->second;
      want = &e->second->getTypeParams();
      kind = "enum";
    }
    if (!tmpl || foreignOrigin(tmpl))
      continue;
    blocks.emplace_back(tmpl, im);
    const auto &params = im->getTypeParams();
    ast::SourceLocation loc = im->getLocation();
    std::string why;
    if (params.empty()) {
      why = "'";
      why += name;
      why += "' is a generic ";
      why += kind;
      why += ": write 'impl ";
      why += name;
      for (size_t i = 0; i < want->size(); ++i)
        (why += i ? ", " : "<") += *(*want)[i];
      why += ">'";
    } else if (params.size() != want->size()) {
      why = "'impl ";
      why += name;
      why += "' names " + std::to_string(params.size());
      why += " type parameter(s); generic ";
      why += kind;
      why += " '";
      why += name;
      why += "' has " + std::to_string(want->size());
    }
    if (!why.empty())
      error(loc, why);
    if (!why.empty() ||
        !checkTypeParams(params, "'impl' block for", name, im->getLocation())) {
      ok = false;
      continue;
    }
    // A member named `__super__`, as of the template's body, above.
    for (const ast::FuncDecl *fn : im->getMethods())
      if (fn->getName() == names::kMethodSuper) {
        reportReservedSuper(fn, kind, name);
        ok = false;
      }
    // What no instance changes is said once, of the template.  (An `is`
    // entry's claim is each instance's: checkListClaim.)
    if (im->getTrait() && !im->isListEntry()) {
      std::string what = std::string(kind) + " '" + name;
      for (size_t i = 0; i < params.size(); ++i)
        (what += i ? ", " : "<") += *params[i];
      what += ">'";
      if (!checkImplForm(im, traitAnnotationName(im->getTrait()),
                         namesBuiltinTrait(im->getTrait()), what)) {
        ok = false;
        continue;
      }
    } else if (im->getTrait() && im->isListEntry() &&
               ast::isa<ast::ClassDecl>(tmpl) &&
               namesBuiltinTrait(im->getTrait()) &&
               (traitAnnotationName(im->getTrait()) == names::kTraitCopyable ||
                traitAnnotationName(im->getTrait()) ==
                    names::kTraitValueType)) {
      // No class is Copyable or a ValueType, whatever its type arguments:
      // a claim said once, of the template, and of no instance.
      std::string what = std::string(kind) + " '" + name;
      for (size_t i = 0; i < params.size(); ++i)
        (what += i ? ", " : "<") += *params[i];
      what += ">'";
      const bool copyable =
          traitAnnotationName(im->getTrait()) == names::kTraitCopyable;
      error(loc,
            what + " is not '" + traitAnnotationName(im->getTrait()) + "': " +
                (copyable
                     ? "a unique reference is not Copyable"
                     : "a class is shared by reference, not held in place"));
      FalseTemplateClaims.insert(im);
      ok = false;
    }
    // And what its trait names (`impl Conv<int> for Box<T>`): here, and not
    // each time an instance resolves it (checkTraitImpl); so is what its
    // bounds name (`impl List<T is Cloneable>`), not each time an instance
    // asks whether it meets them (implBoundsHold).  Both are said: a block
    // with a bad trait may have bad bounds too.
    const bool traitNames = !im->getTrait() || checkImplTrait(im);
    if (!checkImplBounds(im) || !traitNames) {
      ok = false;
      continue;
    }
    // Every instance is destroyed one way: whether a value has a
    // `__deinit__` is its layout's, and a block that only some instances
    // have is decided after the first of them are laid out (#378).
    {
      const ast::FuncDecl *deinit = nullptr;
      if (std::string why = conditionalDeinitError(im, deinit); !why.empty()) {
        error(deinit->getLocation(), why);
        ok = false;
        continue;
      }
    }
    // A `static fn` of an enum is the function `E::name`, which a variant
    // is written like: said of the template, once, as the instances share
    // its variants (#578).
    if (const auto *ed = ast::dyn_cast<ast::EnumDecl>(tmpl)) {
      bool clash = false;
      for (const ast::FuncDecl *fn : im->getMethods()) {
        if (!fn->isStatic())
          continue;
        for (const std::string *v : ed->getVariants())
          if (*v == fn->getName()) {
            errorStaticNamedLikeVariant(fn, name);
            clash = true;
            break;
          }
      }
      if (clash) {
        ok = false;
        continue;
      }
    }
    TemplateImpls[tmpl].push_back(im);
    // Its generic methods are the template's (#353): one template for
    // every instance.
    const ast::TypeParamBounds *ownerBounds = nullptr;
    if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl))
      ownerBounds = &cd->getTypeParamBounds();
    else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl))
      ownerBounds = &sd->getTypeParamBounds();
    else if (const auto *ed = ast::dyn_cast<ast::EnumDecl>(tmpl))
      ownerBounds = &ed->getTypeParamBounds();
    // (Which of them an instance has, and under which names, is settled
    // where the block joins it: joinGenericMembers.)
    for (ast::FuncDecl *fn : im->getMethods()) {
      if (fn->getTypeParams().empty())
        continue;
      if (!checkMethodTemplate(name, fn, im)) {
        ok = false;
        continue;
      }
      noteMethodTemplate(fn, im, ownerBounds);
      TemplateMethodTemplates[tmpl].push_back({fn, im});
    }
  }
  // A block refused above is named where what it has is asked for
  // (unmetBlockOf, refusedBlockReason).
  for (const auto &[tmpl, im] : blocks)
    if (const auto &kept = TemplateImpls[tmpl];
        std::find(kept.begin(), kept.end(), im) == kept.end())
      RejectedBlocks[tmpl].push_back(im);
  return ok;
}

// -- Generic methods (#353)

std::string Sema::FoundMethodTemplate::ownerName() const {
  return Class    ? Class->getName()
         : Struct ? Struct->getName()
                  : Enum->getName();
}

ast::Type *Sema::FoundMethodTemplate::value() const {
  return Struct ? static_cast<ast::Type *>(Struct)
                : static_cast<ast::Type *>(Enum);
}

void Sema::noteMethodTemplate(ast::FuncDecl *fn, const ast::ImplDecl *im,
                              const ast::TypeParamBounds *ownerBounds) {
  // The names its code sees: the block's, then its own.
  MethodTemplateNames names;
  const ast::TypeParamBounds &blockBounds = im->getTypeParamBounds();
  for (size_t i = 0; i < im->getTypeParams().size(); ++i) {
    names.Params.push_back(im->getTypeParams()[i]);
    std::vector<ast::Type *> bs;
    if (i < blockBounds.size())
      bs = blockBounds[i];
    if (ownerBounds && i < ownerBounds->size())
      bs.insert(bs.end(), (*ownerBounds)[i].begin(), (*ownerBounds)[i].end());
    names.Bounds.push_back(std::move(bs));
    names.Own.emplace_back();
  }
  const ast::TypeParamBounds &own = fn->getTypeParamBounds();
  for (size_t i = 0; i < fn->getTypeParams().size(); ++i) {
    names.Params.push_back(fn->getTypeParams()[i]);
    names.Bounds.push_back(i < own.size() ? own[i]
                                          : std::vector<ast::Type *>{});
    names.Own.push_back(names.Bounds.back());
  }
  MethodTemplateParams[fn] = std::move(names);
}

bool Sema::checkMethodTemplate(const std::string &ownerName,
                               const ast::FuncDecl *fn,
                               const ast::ImplDecl *im) {
  const std::string &name = fn->getName();
  std::string what = fn->isStatic() ? "generic function '" : "generic method '";
  if (fn->isStatic())
    what += ownerName + names::kQualSep;
  what += name + "'";
  bool ok = true;
  // Its own type parameters: no name twice, none a type's, none the
  // block's (inside the method `T` would mean one or the other).
  StringSet seen;
  for (const std::string *p : fn->getTypeParams()) {
    std::string msg;
    if (!seen.insert(*p).second) {
      msg = "duplicate type parameter '" + *p + "' in " + what;
    } else if (std::any_of(im->getTypeParams().begin(),
                           im->getTypeParams().end(),
                           [&](const std::string *b) { return *b == *p; })) {
      msg = "type parameter '" + *p + "' of " + what +
            " shadows type parameter '" + *p + "' of the 'impl' block for '" +
            im->getTypeName() + "'";
    } else if (Ctx.lookupType(*p) || LocalClassNames.count(*p) ||
               ClassTemplates.count(*p) || StructTemplates.count(*p) ||
               EnumTemplates.count(*p)) {
      msg = "type parameter '" + *p + "' of " + what +
            " shadows a type of the same name";
    }
    if (!msg.empty()) {
      error(fn->getLocation(), msg);
      ok = false;
    }
  }
  // A public member of a public type cannot hand an importer a type it
  // could not name: by its written signature, once, here (the type
  // arguments of an instantiation are whoever's make it).
  if (!names::isPrivateName(name) && !isModuleOwnName(ownerName)) {
    std::string who =
        fn->isStatic() ? "function '" + ownerName + names::kQualSep + name + "'"
                       : "method '" + name + "' of '" + ownerName + "'";
    who += " is public but ";
    const char *fix = fn->isStatic() ? "function" : "method";
    auto written = [&](ast::Type *ty, const std::string &part) {
      const std::string priv = privateTypeIn(ty);
      // (A type parameter is no type of the module's, whatever its name.)
      if (priv.empty() || seen.count(priv) ||
          std::any_of(im->getTypeParams().begin(), im->getTypeParams().end(),
                      [&](const std::string *b) { return *b == priv; }))
        return;
      error(fn->getLocation(), who + part + " names the private type '" + priv +
                                   "'; make the " + fix +
                                   " private or the type public");
      ok = false;
    };
    written(fn->getReturnType(), "its result");
    for (const ast::Param &p : fn->getParams())
      written(p.ParamType, "parameter '" + p.getName() + "'");
  }
  if (!ok)
    RefusedMemberTemplates.insert({ownerName, name});
  return ok;
}

bool Sema::isRefusedMemberTemplate(const std::string &owner,
                                   const std::string &member) const {
  if (RefusedMemberTemplates.count({owner, member}))
    return true;
  auto site = InstantiationSites.find(owner);
  if (site == InstantiationSites.end() || !site->second.Template)
    return false;
  return RefusedMemberTemplates.count(
             {detail::templateDeclName(site->second.Template), member}) != 0;
}

bool Sema::joinGenericMembers(ast::Type *type, const ast::ImplDecl *block) {
  bool ok = true;
  const std::string owner = typeName(type);
  auto *ct = ast::dyn_cast<ast::ClassType>(type);
  for (ast::FuncDecl *fn : block->getMethods()) {
    // (One rejected where it is declared was not recorded.)
    if (!MethodTemplateParams.count(fn))
      continue;
    const std::string &name = fn->getName();
    // A name the compiler keeps (`destroy`, `__walk`) is refused as the
    // block's other members are, in the instance.
    if (rejectReservedDestroy(fn, type)) {
      if (fn->isStatic()) { // its calls are follow-ons
        std::string call = owner;
        call += names::kQualSep;
        call += name;
        RefusedGenericStatics.insert(call);
        ErroneousNames.insert(std::move(call));
      }
      ok = false;
      continue;
    }
    // The name is the instance's to give once: to a method, its own or an
    // inherited one, or to one generic member.
    std::string has;
    if (ct && ct->findMethod(name))
      has = methodOwner(ct, name)->getName();
    else if (!ct && ((name == names::kMethodToString && !fn->isStatic()) ||
                     methodOf(type, name)))
      has = owner;
    const bool taken = !has.empty();
    if (taken || methodTemplateOwner(type, name, has)) {
      // The archetype check's instance meets every bound, so it gets one
      // name from each of two bounded blocks: the first stands, and each
      // member is still checked on its own (checkArchetypes).
      if (Archetypes && !taken && has == owner)
        continue;
      std::string msg = typeKindWord(type);
      msg += " '";
      msg += owner;
      msg += "' already has a method '";
      msg += name;
      msg += "'";
      if (has != owner) {
        msg += " (from '";
        msg += has;
        msg += "')";
      }
      error(fn->getLocation(), msg);
      ok = false;
      continue;
    }
    MethodTemplates[owner][name] = MethodTemplate{fn, block};
  }
  return ok;
}

const StringMap<Sema::MethodTemplate> *
Sema::methodTemplatesOf(ast::ClassType *ct, ast::Type *value,
                        std::vector<ast::Type *> &ownerArgs,
                        ast::SourceLocation loc) {
  ownerArgs.clear();
  auto *st = value ? ast::dyn_cast<ast::StructType>(value) : nullptr;
  auto *et = value ? ast::dyn_cast<ast::EnumType>(value) : nullptr;
  assert((st || et || ct) && "a generic member's owner is a class, a struct "
                             "or an enum");
  const std::string &name = st   ? st->getName()
                            : et ? et->getName()
                                 : ct->getName();
  // Another module's type: its generic members are in that module's
  // templates, which this module may not have asked for yet (a type an
  // import's interface gives, of a module it does not import itself).
  if (auto origin = ImportedTypeOrigins.find(name);
      origin != ImportedTypeOrigins.end())
    seeTemplatesOf(origin->second, loc);
  const ast::Decl *tmpl = nullptr;
  const ast::Type *type = value ? static_cast<const ast::Type *>(value) : ct;
  if (st) {
    if (const StructInstantiationInfo *info = structInstantiationInfo(st)) {
      tmpl = info->Template;
      ownerArgs = info->Args;
    }
  } else if (et) {
    if (const EnumInstantiationInfo *info = enumInstantiationInfo(et)) {
      tmpl = info->Template;
      ownerArgs = info->Args;
    }
  } else if (const InstantiationInfo *info = instantiationInfo(ct)) {
    tmpl = info->Template;
    ownerArgs = info->Args;
  }
  // An instance another module made had no block join it here: it has the
  // generic members of the blocks whose bounds its arguments meet, which
  // that module checked.
  if (tmpl && !InstancesMadeHere.count(type) &&
      ImportedInstancesJoined.insert(name).second)
    if (auto of = TemplateMethodTemplates.find(tmpl);
        of != TemplateMethodTemplates.end())
      for (const MethodTemplate &mt : of->second)
        if (implBoundsHold(mt.Impl, ownerArgs))
          MethodTemplates[name].try_emplace(mt.Fn->getName(), mt);
  auto t = MethodTemplates.find(name);
  return t == MethodTemplates.end() ? nullptr : &t->second;
}

bool Sema::findMethodTemplate(ast::ClassType *ct, ast::Type *value,
                              const std::string &name, FoundMethodTemplate &out,
                              bool statics, ast::SourceLocation loc) {
  // The declaring class is the owner: a subclass inherits the method, and
  // its `self` there is the class that declares it.
  for (ast::ClassType *c = ct; c || value; c = c->getSuperClass()) {
    std::vector<ast::Type *> ownerArgs;
    if (const auto *of = methodTemplatesOf(c, value, ownerArgs, loc))
      if (auto it = of->find(name);
          it != of->end() && it->second.Fn->isStatic() == statics) {
        out.T = it->second;
        out.Class = c;
        out.Struct = value ? ast::dyn_cast<ast::StructType>(value) : nullptr;
        out.Enum = value ? ast::dyn_cast<ast::EnumType>(value) : nullptr;
        out.OwnerArgs = std::move(ownerArgs);
        return true;
      }
    if (value || statics)
      break; // a `static fn` is its type's own
  }
  return false;
}

bool Sema::methodTemplateOwner(ast::Type *ty, const std::string &name,
                               std::string &owner) {
  auto *ct = ty ? ast::dyn_cast<ast::ClassType>(ty) : nullptr;
  ast::Type *value = asValueType(ty);
  if (!ct && !value)
    return false;
  FoundMethodTemplate found;
  if (!findMethodTemplate(ct, value, name, found) &&
      !findMethodTemplate(ct, value, name, found, /*statics=*/true))
    return false;
  owner = found.ownerName();
  return true;
}

bool Sema::enumTemplateStatic(const std::string &owner,
                              const std::string &member) {
  auto e = EnumTemplates.find(owner);
  if (e == EnumTemplates.end())
    return false;
  auto it = TemplateImpls.find(e->second);
  if (it == TemplateImpls.end())
    return false;
  for (const ast::ImplDecl *im : it->second)
    for (const ast::FuncDecl *fn : im->getMethods())
      if (fn->isStatic() && fn->getName() == member)
        return true;
  return false;
}

const ast::FuncDecl *Sema::genericStaticNamed(const std::string &callee) {
  const size_t sep = callee.rfind(names::kQualSep);
  if (sep == std::string::npos)
    return nullptr;
  const std::string owner = callee.substr(0, sep);
  const std::string member = callee.substr(sep + 2);
  const ast::Decl *tmpl = nullptr;
  if (auto c = ClassTemplates.find(owner); c != ClassTemplates.end())
    tmpl = c->second;
  else if (auto s = StructTemplates.find(owner); s != StructTemplates.end())
    tmpl = s->second;
  else if (auto e = EnumTemplates.find(owner); e != EnumTemplates.end())
    tmpl = e->second;
  if (tmpl) {
    // Of a template: whichever block declares it (an instance has the one
    // whose bounds it meets).
    if (auto t = TemplateMethodTemplates.find(tmpl);
        t != TemplateMethodTemplates.end())
      for (const MethodTemplate &mt : t->second)
        if (mt.Fn->isStatic() && mt.Fn->getName() == member)
          return mt.Fn;
    return nullptr;
  }
  if (isOthersPrivateType(owner))
    return nullptr;
  ast::ClassType *ct = Ctx.lookupClassType(owner);
  ast::Type *value = ct ? nullptr : asValueType(Ctx.lookupType(owner));
  FoundMethodTemplate found;
  return (ct || value) &&
                 findMethodTemplate(ct, value, member, found, /*statics=*/true)
             ? found.T.Fn
             : nullptr;
}

const Sema::MemberInstance *
Sema::instantiateMember(const FoundMethodTemplate &found,
                        const std::vector<ast::Type *> &args,
                        ast::SourceLocation loc, const ast::ASTNode *written) {
  ast::FuncDecl *tmpl = found.T.Fn;
  const bool isStatic = tmpl->isStatic();
  const std::string owner = found.ownerName();
  // Named as the member of its owner the program sees: `Box<int>.map`,
  // `Point::make`.
  std::string shown = owner;
  shown += isStatic ? names::kQualSep : names::kNameSep;
  shown += tmpl->getName();
  if (!checkTypeArgs(shown, args, loc))
    return nullptr;
  if (args.size() != tmpl->getTypeParams().size()) {
    error(loc,
          std::string(isStatic ? "generic function '" : "generic method '") +
              shown + "' expects " +
              std::to_string(tmpl->getTypeParams().size()) +
              " type argument(s), got " + std::to_string(args.size()));
    return nullptr;
  }
  // Its own bounds, which may name its block's parameters (`U is Keyed<T>`):
  // resolved with both lists.  (The owner's held where the owner was made,
  // and its block's where the block joined.)
  const MethodTemplateNames &names = MethodTemplateParams.at(tmpl);
  std::vector<ast::Type *> allArgs = found.OwnerArgs;
  allArgs.insert(allArgs.end(), args.begin(), args.end());
  if (!checkBounds(tmpl, shown, names.Params, names.Own, allArgs, loc))
    return nullptr;

  // The instantiation's name is its owner's and its own: one per program,
  // whichever module asks for it.
  const std::string memberName = instantiationName(tmpl->getName(), args);
  std::string instName = owner;
  instName += isStatic ? names::kQualSep : names::kNameSep;
  instName += memberName;
  noteInstantiationRequest(instName);
  if (auto it = MemberInstantiations.find(instName);
      it != MemberInstantiations.end()) {
    if (it->second.Fn)
      return &it->second;
    ++SuppressedFollowOns; // reported at its first request
    return nullptr;
  }
  auto failed = [&] {
    MemberInstantiations[instName] = MemberInstance{};
    return nullptr;
  };
  ast::Type *ownerTy =
      found.Class ? static_cast<ast::Type *>(found.Class) : found.value();
  const std::vector<uint64_t> *argParams = writtenArgParams(written);
  bool grows = false;
  if (!mayInstantiate(tmpl, instName, argParams, loc, grows, failed))
    return nullptr;

  // One copy, with the owner's arguments (by the block's names for them)
  // and the member's own put in together.  (Its written type arguments are
  // followed by its own parameters, which are what its name is measured
  // by: argumentNestings.)
  const ModuleTemplates *origin = foreignOrigin(tmpl);
  ast::FuncDecl *clone =
      instanceCloner(names.Params, allArgs, instName, origin != nullptr,
                     &tmpl->getTypeParams())
          .cloneFuncDecl(tmpl, isStatic ? instName : memberName);
  MemberInstanceOf[clone] = found.T;

  InstantiationStack.push_back(frameAt(instName, loc));
  InstantiatingTemplates.push_back({tmpl, &Ctx.intern(instName), argParams});
  bool ok = true;
  ast::MethodDecl *md = nullptr;
  {
    OriginSource inOrigin(*this, origin);
    TypeParamScope scope(*this, names.Params);
    MakingInstance making(*this, tmpl, allArgs);
    if (isStatic)
      ok = declareFunctionSignature(clone);
    else
      md = declareMethod(clone, ownerTy, nullptr, ast::MethodDecl::Impl, ok);
  }
  PendingInstantiation pending =
      pendingInstance(instName, loc, origin, names.Params, allArgs, grows);
  InstantiatingTemplates.pop_back();
  InstantiationStack.pop_back();
  if (!ok || (!isStatic && !md))
    return failed();

  if (isStatic) {
    // Another module's template's: the instantiation's, not this module's
    // to export (declareInstantiationStatics).
    if (origin)
      ImportedTypeOrigins[clone->getName()] = origin->Module;
    pending.Func = clone;
    (origin ? ForeignInstantiatedFuncDecls : InstantiatedFuncDecls)
        .push_back(clone);
  } else {
    if (found.Class)
      found.Class->addMethod(md);
    else if (found.Struct)
      found.Struct->addMethod(md);
    else
      found.Enum->addMethod(md);
    // Its body is checked as a method of its owner: a declaration of the
    // owner holding this method alone, which is never the one a walk of
    // the owner's methods is in.
    if (found.Class) {
      pending.Class = Ctx.make<ast::ClassDecl>(
          clone->getLocation(), Ctx.intern(owner), Ctx.intern(""),
          std::vector<ast::VarDecl *>{}, std::vector<ast::FuncDecl *>{clone});
    } else if (found.Struct) {
      pending.Struct =
          Ctx.make<ast::StructDecl>(clone->getLocation(), Ctx.intern(owner),
                                    std::vector<ast::VarDecl *>{});
      pending.Struct->addMethod(clone);
    } else {
      // A declaration of the enum's name holding this method alone, as a
      // struct's is: its variants are the enum type's (#578).
      pending.Enum =
          Ctx.make<ast::EnumDecl>(clone->getLocation(), Ctx.intern(owner),
                                  std::vector<const std::string *>{},
                                  std::vector<std::vector<ast::VarDecl *>>{});
      pending.Enum->addMethod(clone);
    }
    pending.Member = clone;
    InstantiatedMethods.push_back({owner, clone, md, ownerTy});
  }
  if (origin)
    noteForeignSource(clone, *origin);
  queueInstantiation(std::move(pending));
  return &(MemberInstantiations[instName] = MemberInstance{clone, md});
}

bool Sema::inferMemberTypeArgs(const FoundMethodTemplate &found,
                               const std::vector<ast::Expr *> &argExprs,
                               std::vector<ast::Type *> &argTypes,
                               ast::Type *expected, ast::SourceLocation loc,
                               std::vector<ast::Type *> &out) {
  // The member's own parameters, from the arguments, the result and the
  // type the call flows into; the owner's are the receiver's, or written.
  ast::FuncDecl *tmpl = found.T.Fn;
  const bool isStatic = tmpl->isStatic();
  std::string shown = found.ownerName();
  shown += isStatic ? names::kQualSep : names::kNameSep;
  shown += tmpl->getName();
  std::unordered_map<std::string, ast::Type *> ownerSubst;
  const auto &blockParams = found.T.Impl->getTypeParams();
  for (size_t i = 0; i < blockParams.size() && i < found.OwnerArgs.size(); ++i)
    ownerSubst[*blockParams[i]] = found.OwnerArgs[i];
  ast::ASTCloner inOwner(Ctx, std::move(ownerSubst), nullptr,
                         foreignOrigin(tmpl) != nullptr);
  std::vector<ast::Type *> paramTypes;
  for (const ast::Param &p : tmpl->getParams())
    paramTypes.push_back(inOwner.cloneType(p.ParamType));
  ast::Type *result = tmpl->getReturnType()
                          ? inOwner.cloneType(tmpl->getReturnType())
                          : nullptr;
  const auto forms = inferenceForms(argExprs, [&](size_t i) {
    return i < tmpl->getParams().size() ? tmpl->getParams()[i].Mode
                                        : ast::ParamMode::Value;
  });
  return inferTypeArgs(shown, tmpl->getTypeParams(), paramTypes, argTypes, loc,
                       out, isStatic ? "" : tmpl->getName() + "<...>(...)",
                       result, expected, forms, &argExprs);
}

bool Sema::resolveGenericStatic(ast::CallExpr *node,
                                const FoundMethodTemplate &found,
                                std::vector<ast::Type *> typeArgs,
                                std::vector<ast::Type *> &argTypes,
                                ast::Type *expected) {
  const ast::SourceLocation loc = node->getLocation();
  if (typeArgs.empty() &&
      !inferMemberTypeArgs(found, node->getArguments(), argTypes, expected, loc,
                           typeArgs))
    return false;
  const MemberInstance *made = instantiateMember(
      found, typeArgs, loc, node->hasTypeArgs() ? node : nullptr);
  if (!made)
    return false;
  node->setCalleeName(made->Fn->getName()); // interned by the ASTContext
  return true;
}

Sema::OwnerInference Sema::inferStaticOwnerArgs(
    ast::CallExpr *node, const ast::Decl *tmpl, const std::string &owner,
    const std::string &member, const std::vector<ast::Type *> &typeArgs,
    std::vector<ast::Type *> &argTypes, ast::Type *expected,
    std::vector<ast::Type *> &ownerArgs) {
  const ast::SourceLocation loc = node->getLocation();
  const auto declares = [&](const ast::ImplDecl *im) {
    return std::any_of(im->getMethods().begin(), im->getMethods().end(),
                       [&](const ast::FuncDecl *fn) {
                         return fn->isStatic() && fn->getName() == member;
                       });
  };
  // (One refused where it is declared, or in a block that was, was
  // reported there.)
  const bool refusedHere = RefusedMemberTemplates.count(
                               {detail::templateDeclName(tmpl), member}) != 0;
  auto blocks = TemplateImpls.find(tmpl);
  if (refusedHere || blocks == TemplateImpls.end() ||
      std::none_of(blocks->second.begin(), blocks->second.end(), declares)) {
    if (auto refused = RejectedBlocks.find(tmpl);
        refusedHere ||
        (refused != RejectedBlocks.end() &&
         std::any_of(refused->second.begin(), refused->second.end(), declares)))
      ++SuppressedFollowOns;
    else
      error(loc, "'" + displayName(owner) + "' has no static function '" +
                     member + "'");
    return OwnerInference::Reported;
  }
  const bool foreign = foreignOrigin(tmpl) != nullptr;
  const auto &args = node->getArguments();
  const std::string shown = owner + names::kQualSep + member;
  const std::string spelling =
      adviceName(owner) + "<...>" + names::kQualSep + member + "(...)";
  // One block's `static fn`, by the block's names for the type's parameters:
  // its own, unless written (substituted then), are inferred with them, and
  // set aside.
  struct Candidate {
    const ast::ImplDecl *Block;
    const ast::FuncDecl *Fn;
  };
  std::vector<Candidate> candidates;
  for (const ast::ImplDecl *im : blocks->second)
    for (const ast::FuncDecl *fn : im->getMethods())
      if (fn->isStatic() && fn->getName() == member &&
          (typeArgs.empty() || typeArgs.size() == fn->getTypeParams().size()))
        candidates.push_back({im, fn});
  const auto infer = [&](const Candidate &c, std::vector<ast::Type *> &tys,
                         std::vector<ast::Type *> &out) {
    Subst written;
    std::vector<const std::string *> params = c.Block->getTypeParams();
    for (size_t i = 0; i < c.Fn->getTypeParams().size(); ++i) {
      if (typeArgs.empty())
        params.push_back(c.Fn->getTypeParams()[i]);
      else
        written[*c.Fn->getTypeParams()[i]] = typeArgs[i];
    }
    ast::ASTCloner cloner(Ctx, std::move(written), nullptr, foreign);
    std::vector<ast::Type *> paramTypes;
    for (const auto &p : c.Fn->getParams())
      paramTypes.push_back(cloner.cloneType(p.ParamType));
    ast::Type *result = c.Fn->getReturnType()
                            ? cloner.cloneType(c.Fn->getReturnType())
                            : nullptr;
    const auto forms = inferenceForms(args, [&](size_t i) {
      return i < c.Fn->getParams().size() ? c.Fn->getParams()[i].Mode
                                          : ast::ParamMode::Value;
    });
    if (!inferTypeArgs(shown, params, paramTypes, tys, loc, out, spelling,
                       result, expected, forms, &args))
      return false;
    out.resize(c.Block->getTypeParams().size());
    return true;
  };
  // Each tried on its own, muted: the one the call is of is the one they
  // agree on.
  std::vector<ast::Type *> agreed;
  const Candidate *winner = nullptr;
  bool disagree = false;
  {
    const bool muted = Diags.isMuted();
    const DiagEngine::Mark mark = muted ? DiagEngine::Mark{} : Diags.mute();
    for (const Candidate &c : candidates) {
      std::vector<ast::Type *> tys = argTypes;
      std::vector<ast::Type *> out;
      if (!infer(c, tys, out))
        continue;
      if (!winner) {
        winner = &c;
        agreed = std::move(out);
      } else if (out != agreed) {
        disagree = true;
      }
    }
    if (!muted)
      Diags.unmute(mark);
  }
  if (winner && !disagree) {
    // Again as the call: its literals are typed by the one it is of.
    std::vector<ast::Type *> out;
    if (!infer(*winner, argTypes, out))
      return OwnerInference::Reported;
    ownerArgs = std::move(out);
    return OwnerInference::Inferred;
  }
  // One that takes arguments, which do not give its owner's: why not.
  if (!disagree && candidates.size() == 1 &&
      !candidates.front().Fn->getParams().empty()) {
    std::vector<ast::Type *> out;
    infer(candidates.front(), argTypes, out);
    return OwnerInference::Reported;
  }
  return OwnerInference::Open;
}

ast::MethodDecl *Sema::resolveGenericMethodCall(
    ast::MethodCallExpr *node, ast::ClassType *ct, ast::Type *value,
    std::vector<ast::Type *> &argTypes, ast::Type *expected, bool &failed) {
  failed = false;
  FoundMethodTemplate found;
  if (!findMethodTemplate(ct, value, node->getMethodName(), found))
    return nullptr;
  failed = true;
  const ast::SourceLocation loc = node->getLocation();
  std::vector<ast::Type *> typeArgs;
  for (size_t i = 0; i < node->getTypeArgs().size(); ++i) {
    TypeContext what("type argument " + std::to_string(i + 1) + " of '" +
                     found.ownerName() + names::kNameSep +
                     found.T.Fn->getName() + "'");
    what.setFunction(enclosingFunction());
    ast::Type *t = resolveTypeArgument(node->getTypeArgs()[i], loc, what);
    if (!t)
      return nullptr;
    typeArgs.push_back(t);
  }
  if (typeArgs.empty() &&
      !inferMemberTypeArgs(found, node->getArguments(), argTypes, expected, loc,
                           typeArgs))
    return nullptr;
  const MemberInstance *made = instantiateMember(
      found, typeArgs, loc, node->hasTypeArgs() ? node : nullptr);
  if (!made)
    return nullptr;
  node->setMethodName(made->Method->getName());
  failed = false;
  return made->Method;
}

// static
std::string Sema::instantiationName(const std::string &templateName,
                                    const std::vector<ast::Type *> &args) {
  // `Box<int>`, `Pair<Str, int>`, `Box<Str?>`, `Box<Box<int>>` -- the same
  // spelling ast::typeName produces for the instantiation afterwards, so the
  // name round-trips through module export/import and reads naturally in
  // diagnostics.  The arguments are canonical, so equal spellings mean equal
  // types and the name is a valid cache key.  LLVM symbol names may contain
  // any character (they are quoted in textual IR), so `Box<int>_vtable` is a
  // legal global.
  std::string s = templateName + "<";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i)
      s += ", ";
    s += ast::typeName(args[i]);
  }
  return s + ">";
}

std::string Sema::templateKey(const ast::Decl *tmpl) const {
  const std::string &declared = detail::templateDeclName(tmpl);
  if (const ModuleTemplates *origin = foreignOrigin(tmpl))
    return hiddenQualifier(origin->Module) + names::kQualSep + declared;
  return canonicalTypeName(declared);
}

std::string Sema::typeInstanceName(const ast::Decl *tmpl,
                                   const std::vector<ast::Type *> &args) const {
  return instantiationName(templateKey(tmpl), args);
}

template <typename T>
std::optional<T *>
Sema::knownInstance(const ast::Decl *tmpl, const std::string &instName,
                    const std::vector<ast::Type *> &args, StringMap<T *> &made,
                    ast::SourceLocation loc) {
  noteInstantiationRequest(instName);
  if (auto it = made.find(instName); it != made.end()) {
    if (!it->second)
      ++SuppressedFollowOns; // reported at its first request
    return it->second;
  }
  ast::Type *known = Ctx.lookupType(instName);
  if (!known)
    return std::nullopt;
  // The name is the template's and the arguments' (typeInstanceName), so a
  // type of it is the one an imported module made, and the module's own
  // interface said so (ModuleResolver::checkImportedTypes).
  auto *existing = ast::dyn_cast<T>(known);
  const ModuleTemplates *origin = foreignOrigin(tmpl);
  auto o = ImportedTypeOrigins.find(instName);
  if (!existing || !origin || o == ImportedTypeOrigins.end() ||
      o->second != origin->Module) {
    error(loc, "internal compiler error: '" + displayName(instName) +
                   "' is not the instance its imports give");
    made[instName] = nullptr;
    return nullptr;
  }
  made[instName] = existing;
  if constexpr (std::is_same_v<T, ast::EnumType>) {
    EnumInstantiationInfos[existing] = {ast::cast<ast::EnumDecl>(tmpl), args};
  } else {
    // Its constructor goes by its name, an import's entry: Paykan code,
    // whose by-value parameters own what they are given.
    if (!lookupFunction(instName)) {
      auto *init = existing->findMethod(names::kMethodInit);
      declareFunction(instName, existing,
                      init ? init->getParamTypes() : std::vector<ast::Type *>{},
                      /*isBuiltin=*/true);
      FunctionSig &sig = FunctionTable[instName];
      sig.Imported = true;
      if (init) {
        sig.Modes = init->getParamModes();
        sig.ParamQuals = init->getParamQuals();
      }
    }
    if constexpr (std::is_same_v<T, ast::ClassType>)
      ClassInstantiationInfo[existing] = {ast::cast<ast::ClassDecl>(tmpl),
                                          args};
    else
      StructInstantiationInfos[existing] = {ast::cast<ast::StructDecl>(tmpl),
                                            args};
    // Its methods are compiled there; what they do is read from a copy.
    copyImportedInstance(existing, loc);
  }
  declareImportedStatics(tmpl, instName, args, existing, loc);
  return existing;
}

template std::optional<ast::ClassType *>
Sema::knownInstance(const ast::Decl *, const std::string &,
                    const std::vector<ast::Type *> &,
                    StringMap<ast::ClassType *> &, ast::SourceLocation);
template std::optional<ast::StructType *>
Sema::knownInstance(const ast::Decl *, const std::string &,
                    const std::vector<ast::Type *> &,
                    StringMap<ast::StructType *> &, ast::SourceLocation);
template std::optional<ast::EnumType *>
Sema::knownInstance(const ast::Decl *, const std::string &,
                    const std::vector<ast::Type *> &,
                    StringMap<ast::EnumType *> &, ast::SourceLocation);

void Sema::declareImportedStatics(const ast::Decl *tmpl,
                                  const std::string &instName,
                                  const std::vector<ast::Type *> &args,
                                  ast::Type *type, ast::SourceLocation loc) {
  // A `static fn` of the template's blocks is a function of every instance,
  // whichever module made it (#528): a module that calls one makes it, as
  // for an instance of its own (its name is the instance's).
  auto blocks = TemplateImpls.find(tmpl);
  if (blocks == TemplateImpls.end() || ImplsByClass.count(instName))
    return;
  const std::vector<const std::string *> &params = *detail::typeParamsOf(tmpl);
  const ModuleTemplates *origin = foreignOrigin(tmpl);
  // (A block's statics the module that made it declared came with it.)
  const auto statics = [&](const ast::ImplDecl *im, bool imported) {
    return std::any_of(
        im->getMethods().begin(), im->getMethods().end(),
        [&](const ast::FuncDecl *fn) {
          return fn->isStatic() &&
                 (!imported ||
                  lookupFunction(instName + names::kQualSep + fn->getName()));
        });
  };
  for (ast::ImplDecl *im : blocks->second)
    if (!im->getTrait() && statics(im, false) && !statics(im, true) &&
        implBoundsHold(im, args))
      cloneImplFor(im, instName, args, params, origin != nullptr);
  if (!ImplsByClass.count(instName))
    return;
  InstantiationStack.push_back(frameAt(instName, loc));
  InstantiatingTemplates.push_back({tmpl, &Ctx.intern(instName), nullptr});
  const PendingInstantiation base =
      pendingInstance(instName, loc, origin, params, args, /*grows=*/false);
  InstantiatingTemplates.pop_back();
  InstantiationStack.pop_back();
  declareInstantiationStatics(instName, type, base);
}

const Sema::ModuleTemplates *Sema::foreignOrigin(const ast::Decl *tmpl) const {
  auto it = ForeignTemplates.find(tmpl);
  return it == ForeignTemplates.end() ? nullptr : it->second;
}

void Sema::noteForeignSource(const ast::Decl *d,
                             const ModuleTemplates &origin) {
  ForeignInstantiationSources[d] = {origin.File, origin.Lines, origin.Owner,
                                    origin.Module};
}

Sema::TypeParamScope::TypeParamScope(
    Sema &s, const std::vector<const std::string *> &params)
    : S(s), Saved(s.CurrentTypeParams),
      SavedMethod(std::exchange(s.ImplScopeMethod, nullptr)) {
  for (const std::string *p : params)
    Params.insert(*p);
  S.CurrentTypeParams = &Params;
}

void Sema::noteImplTypeParams(const ast::ImplDecl *im,
                              const ast::ImplDecl *copy) {
  for (const ast::FuncDecl *fn : copy->getMethods()) {
    ImplMethodTypeParams[fn] = &im->getTypeParams();
    ImplMethodBlocks[fn] = im;
  }
}

void Sema::implTypeParamScope(std::optional<TypeParamScope> &scope,
                              const ast::FuncDecl *fn) {
  if (auto it = ImplMethodTypeParams.find(fn);
      it != ImplMethodTypeParams.end()) {
    scope.emplace(*this, *it->second);
    ImplScopeMethod = fn; // restored with the scope
  }
}

Sema::OriginSource::OriginSource(Sema &s, const ModuleTemplates *origin)
    : S(s), SavedOrigin(s.CurrentOrigin), SavedName(s.Diags.getSourceName()),
      SavedLines(s.Diags.getSourceLines()), Active(origin != nullptr) {
  S.CurrentOrigin = origin;
  if (Active)
    S.Diags.setSourceInfo(origin->File, origin->Lines);
}

Sema::OriginSource::~OriginSource() {
  S.CurrentOrigin = SavedOrigin;
  if (Active)
    S.Diags.setSourceInfo(SavedName, SavedLines);
}

Sema::InstantiationFrame Sema::frameAt(const std::string &name,
                                       ast::SourceLocation loc) {
  return {name, loc, Diags.getSourceName(), Diags.getSourceLines()};
}

void Sema::recordInstantiationSite(const ast::Decl *tmpl,
                                   const InstantiationFrame &request) {
  InstantiationSites.try_emplace(
      request.Name, InstantiationSite{tmpl, request, InstantiationStack});
}

std::string Sema::instanceNameOf(const ast::Decl *tmpl, const std::string &name,
                                 const std::vector<ast::Type *> &args) {
  const auto *fn = ast::dyn_cast<ast::FuncDecl>(tmpl);
  if (!fn)
    return typeInstanceName(tmpl, args);
  // As instantiateFunction names it: per module.
  const ModuleTemplates *origin = foreignOrigin(tmpl);
  return origin ? hiddenQualifier(origin->Module) + names::kQualSep +
                      instantiationName(fn->getName(), args)
                : instantiationName(name, args);
}

const std::vector<uint64_t> *
Sema::writtenArgParams(const ast::ASTNode *written) const {
  auto it = written ? WrittenTypeArgs.find(written) : WrittenTypeArgs.end();
  if (it == WrittenTypeArgs.end())
    return nullptr;
  const ast::WrittenTypeArgs &w = it->second;
  const std::vector<uint64_t> &params =
      written == OwnerListOf ? w.OwnerParams : w.Params;
  // Written with no type parameter (`L0<int>`), it names the same types
  // wherever it is; with one, the parameters are its copy's, which must be
  // the instantiation it is requested in.
  if (std::all_of(params.begin(), params.end(),
                  [](uint64_t p) { return p == 0; }) ||
      (!InstantiatingTemplates.empty() &&
       InstantiatingTemplates.back().Name == w.Copy))
    return &params;
  return nullptr;
}

// static
std::vector<size_t> Sema::argumentNestings(const std::string &name) {
  std::vector<size_t> nestings;
  // A generic method's or `static fn`'s instantiation (#353) is measured by
  // its own arguments, after its owner's name (`Box<int>.map<Str>`).
  const size_t owner = names::ownerTypeName(name).size();
  const size_t args = name.find('<', owner < name.size() ? owner : 0);
  if (args == std::string::npos)
    return nestings;
  size_t open = 0;
  size_t most = 0;
  // Up to the `>` that closes the arguments, the name's last character.
  for (size_t i = args + 1; i + 1 < name.size(); ++i) {
    const char c = name[i];
    if (c == '(' || c == '<') {
      most = std::max(most, ++open);
    } else if (c == ')' || (c == '>' && name[i - 1] != '-')) {
      --open; // a function type's `->` closes nothing
    } else if (c == ',' && open == 0) {
      nestings.push_back(most);
      most = 0;
    }
  }
  nestings.push_back(most);
  return nestings;
}

bool Sema::argumentsGrow(size_t anchor, const std::string &instName,
                         const std::vector<uint64_t> *argParams) const {
  const std::vector<size_t> was =
      argumentNestings(*InstantiatingTemplates[anchor].Name);
  const std::vector<size_t> now = argumentNestings(instName);
  const size_t n = now.size();
  const size_t deepest =
      was.empty() ? 0 : *std::max_element(was.begin(), was.end());
  if (was.size() != n || n > 64)
    return std::any_of(now.begin(), now.end(),
                       [&](size_t d) { return d > deepest; });
  // Which of the anchor's arguments each argument of the instantiations
  // after it, and then of this one, holds: Known, through arguments
  // written with the type parameters of the one before; Unknown, through
  // one that was not (inferred, say), which may hold any of them.
  struct Held {
    uint64_t Known;
    uint64_t Unknown;
  };
  const uint64_t all = n == 64 ? ~uint64_t{0} : (uint64_t{1} << n) - 1;
  std::vector<Held> held(n);
  for (size_t p = 0; p < n; ++p)
    held[p] = {uint64_t{1} << p, 0};
  auto pass = [&](const std::vector<uint64_t> *params, size_t count) {
    std::vector<Held> next(count, Held{0, all});
    if (params && params->size() == count)
      for (size_t i = 0; i < count; ++i) {
        next[i] = {0, 0};
        for (size_t p = 0; p < held.size() && p < 64; ++p)
          if ((*params)[i] >> p & 1) {
            next[i].Known |= held[p].Known;
            next[i].Unknown |= held[p].Unknown;
          }
      }
    held = std::move(next);
  };
  for (size_t k = anchor + 1; k < InstantiatingTemplates.size(); ++k)
    pass(InstantiatingTemplates[k].ArgParams,
         detail::typeParamsOf(InstantiatingTemplates[k].Template)->size());
  pass(argParams, n);
  // Argument p of the anchor goes into argument i of this one, and grew on
  // the way when i is nested more deeply: than p, when i holds p as
  // written, which puts p inside it; than every argument, when it may.
  std::vector<uint64_t> into(n, 0);
  std::vector<uint64_t> grew(n, 0);
  for (size_t i = 0; i < n; ++i)
    for (size_t p = 0; p < n; ++p) {
      const bool known = held[i].Known >> p & 1;
      const bool unknown = held[i].Unknown >> p & 1;
      if (!known && !unknown)
        continue;
      into[p] |= uint64_t{1} << i;
      if ((known && now[i] > was[p]) || (unknown && now[i] > deepest))
        grew[p] |= uint64_t{1} << i;
    }
  // It grows ever when what grew goes back to where it came from: `C<(T,
  // T)>` in `C<T>`, or `P<B, (A, A)>` in `P<A, B>`, but not `P<A, (A, A)>`,
  // whose own is itself.  reach[i]: the arguments i goes into, at once or
  // through others.
  std::vector<uint64_t> reach = into;
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t i = 0; i < n; ++i) {
      uint64_t r = reach[i];
      for (size_t j = 0; j < n; ++j)
        if (reach[i] >> j & 1)
          r |= reach[j];
      changed |= r != reach[i];
      reach[i] = r;
    }
  }
  for (size_t p = 0; p < n; ++p)
    for (size_t i = 0; i < n; ++i)
      if ((grew[p] >> i & 1) && (i == p || (reach[i] >> p & 1)))
        return true;
  return false;
}

bool Sema::checkGrowingInstantiation(const ast::Decl *tmpl,
                                     const std::string &instName,
                                     const std::vector<uint64_t> *argParams,
                                     ast::SourceLocation loc, bool &grows) {
  auto inner = std::find_if(
      InstantiatingTemplates.rbegin(), InstantiatingTemplates.rend(),
      [&](const InstantiatingTemplate &t) { return t.Template == tmpl; });
  // Not inside one of its own, or not growing from it: its arguments
  // rearranged (`Pair<B, A>` inside `Pair<A, B>`, whose own `Pair<B, A>`
  // is the first again), or made of none of its (an `X<…>` reached from
  // `X<int>` through `L0<int>`).
  grows = inner != InstantiatingTemplates.rend() &&
          argumentsGrow(InstantiatingTemplates.rend() - inner - 1, instName,
                        argParams);
  if (!grows || instName.size() <= kMaxGrowingInstantiationName)
    return true;
  const std::string shown = displayName(instName);
  if (shown.size() <= kMaxGrowingInstantiationName)
    return true; // only its hidden qualifier is long
  // Shown cut short, at a character's first byte.
  size_t cut = 60;
  while ((static_cast<unsigned char>(shown[cut]) & 0xC0) == 0x80)
    --cut;
  const auto *fn = ast::dyn_cast<ast::FuncDecl>(tmpl);
  error(loc, "instantiating '" + shown.substr(0, cut) +
                 "...' inside an instantiation of '" +
                 (fn ? fn->getName() : detail::templateDeclName(tmpl)) +
                 "' exceeds the maximum instantiation name length (" +
                 std::to_string(kMaxGrowingInstantiationName) +
                 " characters; this one has " + std::to_string(shown.size()) +
                 "); a generic " + templateKind(tmpl) +
                 " may not instantiate itself with an ever-growing type "
                 "argument");
  return false;
}

const char *Sema::templateKind(const ast::Decl *tmpl) const {
  if (const auto *fn = ast::dyn_cast<ast::FuncDecl>(tmpl))
    return !fn->isStatic() && MethodTemplateParams.count(fn) ? "method"
                                                             : "function";
  return ast::isa<ast::ClassDecl>(tmpl)    ? "class"
         : ast::isa<ast::StructDecl>(tmpl) ? "struct"
                                           : "enum";
}

bool Sema::mayInstantiate(const ast::Decl *tmpl, const std::string &instName,
                          const std::vector<uint64_t> *argParams,
                          ast::SourceLocation loc, bool &grows,
                          const std::function<void()> &refused) {
  const InstantiationFrame *first =
      InstantiationStack.empty() ? nullptr : &InstantiationStack.front();
  if (auto it = StoppedTemplates.find(tmpl);
      first && it != StoppedTemplates.end())
    for (const InstantiationFrame &f : it->second)
      if (f.Name == first->Name && f.RequestLoc == first->RequestLoc &&
          f.File == first->File) {
        ++SuppressedFollowOns;
        return false;
      }
  if (instantiationDepth() >= kMaxInstantiationDepth) {
    // A type's template instantiated inside an instance of its own grows; a
    // chain of distinct templates is as deep as it is written.
    std::string advice;
    if (!ast::isa<ast::FuncDecl>(tmpl) &&
        std::any_of(
            InstantiatingTemplates.begin(), InstantiatingTemplates.end(),
            [&](const InstantiatingTemplate &t) { return t.Template == tmpl; }))
      advice = std::string("; a generic ") + templateKind(tmpl) +
               " may not instantiate itself with an ever-growing type "
               "argument";
    error(loc, "instantiating '" + instName +
                   "' exceeds the maximum instantiation depth (" +
                   std::to_string(kMaxInstantiationDepth) + ")" + advice);
  } else if (checkGrowingInstantiation(tmpl, instName, argParams, loc, grows)) {
    return true;
  }
  if (first)
    StoppedTemplates[tmpl].push_back(*first);
  refused();
  return false;
}

void Sema::reportNoClassTemplate(const std::string &name, bool isClass,
                                 ast::SourceLocation loc) {
  if (ErroneousNames.count(name) || isFailedImportUse(name))
    ++SuppressedFollowOns; // reported with its declaration or its import
  else if (isClass)
    error(loc, "'" + name +
                   "' is not a generic class and takes no type "
                   "arguments");
  else if (Ctx.lookupEnumType(name))
    error(loc, "'" + name +
                   "' is not a generic enum and takes no type "
                   "arguments");
  else if (Ctx.lookupStructType(name))
    error(loc, "'" + name +
                   "' is not a generic struct and takes no type "
                   "arguments");
  else if (FuncTemplates.count(name))
    error(loc, "'" + name + "' is a generic function, not a generic class");
  else if (Traits.count(name))
    error(loc, "'" + name + "' is a trait, not a type");
  else if (!reportPrivateImport(name, loc))
    error(loc, "unknown generic class '" + name + "'");
}

ast::ClassType *Sema::instantiateClass(const std::string &name,
                                       const std::vector<ast::Type *> &args,
                                       ast::SourceLocation loc,
                                       const ast::ASTNode *written) {
  auto tIt = ClassTemplates.find(name);
  if (tIt == ClassTemplates.end()) {
    reportNoClassTemplate(name, Ctx.lookupClassType(name) != nullptr, loc);
    return nullptr;
  }
  ast::ClassDecl *tmpl = tIt->second;
  if (!checkTypeArgs(name, args, loc))
    return nullptr;
  if (args.size() != tmpl->getTypeParams().size()) {
    error(loc, "generic class '" + name + "' expects " +
                   std::to_string(tmpl->getTypeParams().size()) +
                   " type argument(s), got " + std::to_string(args.size()));
    return nullptr;
  }
  if (!checkBounds(tmpl, name, tmpl->getTypeParams(),
                   tmpl->getTypeParamBounds(), args, loc))
    return nullptr;

  // Named by its template and the arguments, however it was spelled here:
  // one class in every module that uses it.
  const ModuleTemplates *origin = foreignOrigin(tmpl);
  const std::string instName = typeInstanceName(tmpl, args);
  if (std::optional<ast::ClassType *> known =
          knownInstance(tmpl, instName, args, ClassInstantiations, loc))
    return *known;
  const std::vector<uint64_t> *argParams = writtenArgParams(written);
  bool grows = false;
  if (!mayInstantiate(tmpl, instName, argParams, loc, grows,
                      [&] { ClassInstantiations[instName] = nullptr; }))
    return nullptr;

  // Clone the template with the type parameters substituted, and its
  // `impl` blocks.
  ast::ClassDecl *clone =
      instanceCloner(tmpl->getTypeParams(), args, instName, origin != nullptr)
          .cloneClassDecl(tmpl, instName);
  const InstantiationFrame request = frameAt(instName, loc);
  const size_t late = joinTemplateImpls(tmpl, tmpl->getTypeParams(), instName,
                                        args, origin, request);

  recordInstantiationSite(tmpl, request);
  InstantiationStack.push_back(request);
  InstantiatingTemplates.push_back({tmpl, &clone->getName(), argParams});
  std::optional<MakingInstance> making(std::in_place, *this, tmpl, args);
  OriginSource inOrigin(*this, origin);
  bool ok = true;

  // Superclass (phases 2-3 of declareClasses, for this one class).  One
  // with type arguments, `extn Base<T>`, is instantiated once this class is
  // registered (below): its fields may name this one.
  ast::ClassType *superClass = nullptr;
  if (clone->hasSuperClass() && !clone->getSuperGeneric()) {
    const auto &superName = clone->getSuperClassName();
    superClass = hiddenFromTemplate(superName) ? nullptr
                                               : Ctx.lookupClassType(superName);
    if (!superClass) {
      reportUndefinedSuperclass(superName, instName, tmpl,
                                clone->getLocation());
      ok = false;
    } else if (superClass->isFinal()) {
      error(clone->getLocation(),
            "cannot inherit from '" + superName + "': class is final");
      ok = false;
      superClass = nullptr;
    } else if (LocalClassNames.count(superName) &&
               !PopulatedClasses.count(superName)) {
      // The instantiation would copy an incomplete vtable.
      error(loc, "cannot instantiate '" + instName +
                     "' here: its superclass '" + superName +
                     "' is declared later in this module and is not complete "
                     "yet; use the instantiation after the declaration of '" +
                     superName + "' or move '" + superName + "' up");
      ok = false;
    }
  }
  if (!superClass)
    superClass = Ctx.getObjTy();

  ast::ClassType *ct = Ctx.preRegisterClassType(instName, superClass);
  ct->setFinal(tmpl->isFinal());
  // It is declared, in the order of declaration, where the module first
  // names it: the outermost request in its own source (#431).
  // (InstantiationStack ends with this request.)
  for (const InstantiationFrame &outer : InstantiationStack)
    if (outer.Lines == OwnSourceLines && outer.File == OwnSourceName &&
        outer.RequestLoc.isValid()) {
      Ctx.placeClass(ct, outer.RequestLoc);
      break;
    }
  // Cache before populating: a self-referential field (`next: Node<T>`)
  // resolves to this very type instead of recursing.
  ClassInstantiations[instName] = ct;
  ClassInstantiationInfo[ct] = InstantiationInfo{tmpl, args};
  InstancesMadeHere.insert(ct);
  HalfMade.insert(ct);
  // Another module's template makes a class of that module: so its
  // importers see it, wherever it was instantiated.
  if (origin)
    ImportedTypeOrigins[instName] = origin->Module;

  // `class W<T> extn Base<T>`: `Base<int>` is `W<int>`'s superclass.  A
  // template whose chain comes back to it was reported (SuperclassLost).
  if (clone->getSuperGeneric()) {
    if (SuperclassLost.count(tmpl->getName())) {
      ++SuppressedFollowOns;
      ok = false;
    } else if (!resolveGenericSuperclass(clone, ct, tmpl)) {
      ok = false;
    }
  }

  {
    TypeParamScope params(*this, tmpl->getTypeParams());
    if (!populateClassType(clone, ct))
      ok = false;
    if (ok)
      declareConstructor(clone, ct);
  }
  ok = ok && checkInstanceTraitImpls(instName, ct, origin);

  PendingInstantiation pending = pendingInstance(
      instName, loc, origin, tmpl->getTypeParams(), args, grows);
  pending.Class = clone;
  if (ok)
    adoptLateImpls(late, pending);
  HalfMade.erase(ct);
  making.reset();
  InstantiatingTemplates.pop_back();
  InstantiationStack.pop_back();

  if (!ok) {
    ClassInstantiations[instName] = nullptr;
    return nullptr;
  }

  queueInstantiation(pending);
  (origin ? ForeignInstantiatedClassDecls : InstantiatedClassDecls)
      .push_back(clone);
  if (origin)
    noteForeignSource(clone, *origin);
  declareInstantiationStatics(instName, ct, pending);
  return ct;
}

void Sema::declareInstantiationStatics(const std::string &instName,
                                       ast::Type *type,
                                       const PendingInstantiation &base,
                                       const ast::ImplDecl *only) {
  auto found = ImplsByClass.find(instName);
  if (found == ImplsByClass.end())
    return;
  // A copy: a signature may ask for an instance, whose blocks join the
  // table this list is in.
  const std::vector<ast::ImplDecl *> impls = found->second;
  // Declared in the template's module, as the bodies are checked.
  InstantiationStack.push_back(
      {base.Name, base.RequestLoc, base.RequestFile, base.RequestLines});
  std::vector<InstantiatingTemplate> savedTemplates =
      std::exchange(InstantiatingTemplates, base.Templates);
  OriginSource inOrigin(*this, base.Origin);
  std::optional<MakingInstance> making;
  if (!base.Templates.empty())
    making.emplace(*this, base.Templates.back().Template, base.Args);
  for (auto *im : impls) {
    if (im->getTrait() || (only && im != only))
      continue;
    for (auto *fn : im->getMethods()) {
      if (!fn->isStatic())
        continue;
      const std::string name = instName + names::kQualSep + fn->getName();
      // A variant is written the way a `static fn` is called (#578).
      if (auto *et = ast::dyn_cast<ast::EnumType>(type);
          et && et->findVariant(fn->getName()) >= 0) {
        errorStaticNamedLikeVariant(fn, instName);
        ErroneousNames.insert(name); // its calls are follow-ons
        continue;
      }
      if (rejectReservedDestroy(fn, type)) {
        ErroneousNames.insert(name); // its calls are follow-ons
        continue;
      }
      if (std::string has; methodOf(type, fn->getName()) ||
                           methodTemplateOwner(type, fn->getName(), has)) {
        error(fn->getLocation(), std::string(typeKindWord(type)) + " '" +
                                     instName + "' already has a method '" +
                                     fn->getName() + "'");
        ErroneousNames.insert(name); // its calls are follow-ons
        continue;
      }
      fn->setName(Ctx.intern(name));
      std::optional<TypeParamScope> params;
      implTypeParamScope(params, fn);
      if (!declareFunctionSignature(fn))
        continue; // ErroneousNames has it
      // Another module's template's: the instantiation's, not this
      // module's to export (the first module to need it emits it).
      if (base.Origin)
        ImportedTypeOrigins[fn->getName()] = base.Origin->Module;
      PendingInstantiation p = base;
      p.Class = nullptr;
      p.Struct = nullptr;
      p.Enum = nullptr;
      p.Func = fn;
      if (params)
        p.TypeParams = *CurrentTypeParams; // its body sees the block's names
      queueInstantiation(std::move(p));
      (base.Origin ? ForeignInstantiatedFuncDecls : InstantiatedFuncDecls)
          .push_back(fn);
      if (base.Origin)
        noteForeignSource(fn, *base.Origin);
    }
  }
  InstantiatingTemplates = std::move(savedTemplates);
  InstantiationStack.pop_back();
}

std::string Sema::instantiateFunction(const std::string &name,
                                      const std::vector<ast::Type *> &args,
                                      ast::SourceLocation loc,
                                      const ast::ASTNode *written) {
  auto tIt = FuncTemplates.find(name);
  if (tIt == FuncTemplates.end()) {
    if (ErroneousNames.count(name) || isFailedImportUse(name))
      ++SuppressedFollowOns; // reported with its declaration or its import
    else if (lookupFunction(name))
      error(loc, "'" + name +
                     "' is not a generic function and takes no type "
                     "arguments");
    else
      error(loc, "unknown generic function '" + name + "'");
    return "";
  }
  ast::FuncDecl *tmpl = tIt->second;
  if (!checkTypeArgs(name, args, loc))
    return "";
  if (args.size() != tmpl->getTypeParams().size()) {
    error(loc, "generic function '" + name + "' expects " +
                   std::to_string(tmpl->getTypeParams().size()) +
                   " type argument(s), got " + std::to_string(args.size()));
    return "";
  }
  if (!checkBounds(tmpl, name, tmpl->getTypeParams(),
                   tmpl->getTypeParamBounds(), args, loc))
    return "";

  // Function names are per module: another module's template is
  // instantiated under that module's hidden qualifier.
  const ModuleTemplates *origin = foreignOrigin(tmpl);
  std::string instName = origin ? hiddenQualifier(origin->Module) +
                                      names::kQualSep +
                                      instantiationName(tmpl->getName(), args)
                                : instantiationName(name, args);
  // The archetype check's instance of one of the module's own templates
  // goes by a name of its own when it holds an archetype (`Buffer<%T>`, as
  // another template's `mem::Buffer<T>` is there too) or a type has its
  // name (`Buffer<int>`, a stand-in's, beside the program's
  // `mem::Buffer<int>`): no instance of the program need be both, and the
  // second would fail, leaving its template unchecked.  The check's type
  // instances give way likewise (typeInstanceName).
  if (Archetypes && !origin &&
      (instName.find(names::kArchetypePrefix) != std::string::npos ||
       Ctx.lookupType(instName)))
    instName.insert(0, names::kArchetypePrefix);
  noteInstantiationRequest(instName);
  if (auto fIt = FuncInstantiations.find(instName);
      fIt != FuncInstantiations.end()) {
    if (fIt->second)
      return instName;
    ++SuppressedFollowOns; // reported at its first request
    return "";
  }

  if (!origin && lookupFunction(instName)) {
    error(loc, "instantiation '" + instName +
                   "' conflicts with an imported function of the same name");
    FuncInstantiations[instName] = false;
    return "";
  }
  // The template's module instantiated it with these arguments itself, and
  // exported the instantiation (an imported function under the module's
  // hidden qualifier): that one is called, as an imported concrete
  // instantiation of a struct is used (instantiateStruct).  A native one is
  // made here, as it crosses into C by its template's rules: no module
  // exports one (exportModuleInfo), so every module makes its own.
  if (const FunctionSig *sig = origin ? lookupFunction(instName) : nullptr;
      sig && sig->IsBuiltin && !tmpl->isNative()) {
    FuncInstantiations[instName] = true;
    return instName;
  }
  const std::vector<uint64_t> *argParams = writtenArgParams(written);
  bool grows = false;
  if (!mayInstantiate(tmpl, instName, argParams, loc, grows,
                      [&] { FuncInstantiations[instName] = false; }))
    return "";

  ast::FuncDecl *clone =
      instanceCloner(tmpl->getTypeParams(), args, instName, origin != nullptr)
          .cloneFuncDecl(tmpl, instName);
  clone->setTypeArgs(args);
  if (tmpl->isNative()) {
    // What the template typed by a bare type parameter crosses by address.
    auto bare = [&](ast::Type *t) {
      auto *named = t ? ast::dyn_cast<ast::ClassType>(t) : nullptr;
      for (auto *p : tmpl->getTypeParams())
        if (named && *p == named->getName())
          return true;
      return false;
    };
    std::vector<bool> params;
    for (const ast::Param &p : tmpl->getParams())
      params.push_back(bare(p.ParamType));
    clone->setByAddress(std::move(params), bare(tmpl->getReturnType()));
  }

  InstantiationStack.push_back(frameAt(instName, loc));
  InstantiatingTemplates.push_back({tmpl, &clone->getName(), argParams});
  bool ok;
  {
    OriginSource inOrigin(*this, origin);
    TypeParamScope params(*this, tmpl->getTypeParams());
    MakingInstance making(*this, tmpl, args);
    ok = declareFunctionSignature(clone);
  }
  PendingInstantiation pending = pendingInstance(
      instName, loc, origin, tmpl->getTypeParams(), args, grows);
  pending.Func = clone;
  InstantiatingTemplates.pop_back();
  InstantiationStack.pop_back();
  FuncInstantiations[instName] = ok;
  if (!ok)
    return "";
  queueInstantiation(std::move(pending));
  (origin ? ForeignInstantiatedFuncDecls : InstantiatedFuncDecls)
      .push_back(clone);
  if (origin)
    noteForeignSource(clone, *origin);
  return instName;
}

void Sema::queueInstantiation(PendingInstantiation p) {
  if (p.Func && p.Func->hasInferredResult())
    if (auto it = InferredFunctions.find(p.Func->getName());
        it != InferredFunctions.end())
      it->second.Instance = std::make_shared<PendingInstantiation>(p);
  if (p.Grows && PendingNext && PendingNext <= PendingInstantiations.size())
    PendingInstantiations.insert(PendingInstantiations.begin() +
                                     static_cast<std::ptrdiff_t>(PendingNext++),
                                 std::move(p));
  else
    PendingInstantiations.push_back(std::move(p));
}

ast::ASTCloner
Sema::instanceCloner(const std::vector<const std::string *> &params,
                     const std::vector<ast::Type *> &args,
                     const std::string &instName, bool foreign,
                     const std::vector<const std::string *> *written) {
  Subst subst;
  for (size_t i = 0; i < params.size() && i < args.size(); ++i)
    subst[*params[i]] = args[i];
  ast::ASTCloner cloner(Ctx, std::move(subst), nullptr, foreign);
  cloner.recordTypeArgs(WrittenTypeArgs, written ? *written : params, instName);
  cloner.recordWrittenDecls(WrittenDecls);
  return cloner;
}

size_t Sema::joinTemplateImpls(
    const ast::Decl *tmpl, const std::vector<const std::string *> &typeParams,
    const std::string &instName, const std::vector<ast::Type *> &args,
    const ModuleTemplates *origin, const InstantiationFrame &request) {
  const size_t late = LateImpls.size();
  auto it = TemplateImpls.find(tmpl);
  if (it == TemplateImpls.end())
    return late;
  for (ast::ImplDecl *im : it->second) {
    const bool later = joinsLater(im, args);
    if (!later && implBoundsHold(im, args)) {
      cloneImplFor(im, instName, args, typeParams, origin != nullptr);
    } else if (later) {
      LateImpls.push_back(
          {tmpl, im, instName, args, origin, InstantiationStack, {}});
      LateImpls.back().Frames.push_back(request);
    }
  }
  return late;
}

bool Sema::checkInstanceTraitImpls(const std::string &instName, ast::Type *ty,
                                   const ModuleTemplates *origin) {
  // A copy: checking one may ask for an instance, whose blocks join the
  // table this list is in.
  const std::vector<ast::ImplDecl *> impls = ImplsByClass[instName];
  bool ok = true;
  for (ast::ImplDecl *im : impls) {
    if (!ok || !im->getTrait())
      continue;
    // What it says the instance implements is recorded now, and checked with
    // the module's blocks, or once a block that may join a part of it is
    // decided.  (Its fields are all there.)
    if (!ImplsChecked || !isWhole(ty, ty)) {
      recordAhead(im, ty);
      PendingTraitImpls.push_back(
          {im, ty, InstantiationStack, origin, CurrentInstantiationDepth});
    } else
      ok = checkTraitImpl(im, ty);
  }
  return ok;
}

Sema::PendingInstantiation
Sema::pendingInstance(const std::string &name, ast::SourceLocation loc,
                      const ModuleTemplates *origin,
                      const std::vector<const std::string *> &typeParams,
                      std::vector<ast::Type *> args, bool grows) {
  PendingInstantiation p;
  p.Name = name;
  p.Depth = instantiationDepth(); // its request's counted
  p.RequestLoc = loc;
  p.Origin = origin;
  p.RequestFile = InstantiationStack.back().File;
  p.RequestLines = InstantiationStack.back().Lines;
  for (const std::string *t : typeParams)
    p.TypeParams.insert(*t);
  p.Args = std::move(args);
  p.Templates = InstantiatingTemplates;
  p.Frames.assign(InstantiationStack.begin(), InstantiationStack.end() - 1);
  p.Grows = grows;
  return p;
}

void Sema::adoptLateImpls(size_t late, const PendingInstantiation &base) {
  for (size_t i = late; i < LateImpls.size(); ++i)
    if (LateImpls[i].Inst == base.Name)
      LateImpls[i].Base = base;
}

ast::Type *Sema::cellPattern(ast::Type *p) {
  std::vector<int64_t> lengths;
  ast::Type *elem = p;
  ast::Qualifier held;
  while (auto *f = elem ? ast::dyn_cast<ast::FixedArrayType>(elem) : nullptr) {
    lengths.push_back(f->getLength());
    held = f->getElemQual();
    elem = f->getElementType();
  }
  if (lengths.empty())
    return p;
  // The element's `atomic`, written (`[atomic T; 2]`) or resolved.
  if (auto *q = ast::dyn_cast<ast::QualifiedType>(elem);
      held.isUnique() && q && q->getQualifier().Form == ast::QualForm::Atomic) {
    held = q->getQualifier();
    elem = q->getInnerType();
  }
  if (held.Form != ast::QualForm::Atomic || !elem)
    return p;
  for (auto it = lengths.rbegin(); it != lengths.rend(); ++it)
    elem = Ctx.getFixedArrayType(elem, *it);
  return Ctx.getQualifiedType(held, elem);
}

bool Sema::unifyTypes(ast::Type *pattern, ast::Type *actual,
                      const StringSet &typeParams,
                      StringMap<ast::Type *> &bindings,
                      InferenceConflict &conflict) {
  if (!pattern || !actual)
    return true;
  pattern = cellPattern(pattern);
  // A `None` argument says nothing about a type parameter (#394): it is the
  // absent value of whatever optional the parameter turns out to be.  One
  // left open by it must be written (`first<int>(None)`).
  if (auto *aq = ast::dyn_cast<ast::QualifiedType>(actual);
      actual == Ctx.getNoneTy() ||
      (aq && aq->getInnerType() == Ctx.getNoneTy()))
    return true;
  // `shared T` & co. (the prototype): the form is the slot's, the type
  // parameter is the plain type.
  // Against a part of the same form (`(shared T) -> int` against a
  // `(shared Node) -> int`, #368), T is the plain type, as the form is the
  // pattern's.
  if (auto *qt = ast::dyn_cast<ast::QualifiedType>(pattern)) {
    // `atomic T`, and `[atomic T; 2]` as cellPattern writes it, are the
    // cell where T is a number (resolveQualifiedAnnotation): given a cell,
    // a place's or an `atomic` result, T binds to what it holds, as
    // `first<int>(a)` writes it (#435).
    if (auto *at = ast::dyn_cast<ast::AtomicType>(actual);
        at && qt->getQualifier().Form == ast::QualForm::Atomic) {
      ast::Type *inner = qt->getInnerType();
      auto *pa = inner ? ast::dyn_cast<ast::FixedArrayType>(inner) : nullptr;
      auto *aa = ast::dyn_cast<ast::FixedArrayType>(at->getInnerType());
      if (pa || aa) {
        // Another length is the argument check's; an array against a value
        // binds nothing.
        if (!pa || !aa)
          return true;
        return unifyTypes(pa->getElementType(), aa->getElementType(),
                          typeParams, bindings, conflict);
      }
      return unifyTypes(inner, at->getInnerType(), typeParams, bindings,
                        conflict);
    }
    // Given a value, of which the parameter makes a new cell: an array's
    // elements bind T, a number nothing, a literal saying less of a cell
    // than another argument does (`k(5, 2.5)` with `fn k<T>(c: atomic T,
    // t: T)` is `k<float>`).
    if (qt->getQualifier().Form == ast::QualForm::Atomic) {
      ast::Type *inner = qt->getInnerType();
      if (!inner || !ast::isa<ast::FixedArrayType>(inner) ||
          !ast::isa<ast::FixedArrayType>(actual))
        return true;
      return unifyTypes(inner, actual, typeParams, bindings, conflict);
    }
    if (auto *aq = ast::dyn_cast<ast::QualifiedType>(actual);
        aq && aq->getQualifier() == qt->getQualifier())
      actual = aq->getInnerType();
    return unifyTypes(qt->getInnerType(), actual, typeParams, bindings,
                      conflict);
  }

  // `T ! S` against a result `U ! S'` binds T to U (a nested result's
  // success is the inner result), and against a value U (it converts into
  // the result as its success) binds T to U; the argument check then widens
  // the set, or refuses a borrow (docs/language/20-errors.md).
  if (auto *pf = ast::dyn_cast<ast::FallibleType>(pattern)) {
    if (auto *af = ast::dyn_cast<ast::FallibleType>(actual)) {
      if (!unifyTypes(pf->getSuccessType(), af->getSuccessType(), typeParams,
                      bindings, conflict))
        return false;
      // The set binds a parameter it names (`int ! E` against an `int !
      // Bad` binds E to Bad): the members the pattern writes are struck
      // off, and what is left over goes to the one member that names a
      // parameter.  Two left over would need a set, which is no type
      // argument, and are left to the argument check (the one it names must
      // then be written).
      std::vector<ast::Type *> open;
      std::vector<ast::Type *> rest(af->getErrorTypes().begin(),
                                    af->getErrorTypes().end());
      for (ast::Type *m : pf->getErrorTypes()) {
        if (detail::namesParam(m, typeParams)) {
          open.push_back(m);
          continue;
        }
        auto it = std::find_if(rest.begin(), rest.end(), [&](ast::Type *had) {
          return typesEqual(m, had) || typeName(m) == typeName(had);
        });
        if (it != rest.end())
          rest.erase(it);
      }
      if (open.size() != 1 || rest.size() != 1)
        return true;
      return unifyTypes(open.front(), rest.front(), typeParams, bindings,
                        conflict);
    }
    if (ast::isa<ast::ErrorSetType>(actual))
      return true; // no value: left to the argument check
    return unifyTypes(pf->getSuccessType(), actual, typeParams, bindings,
                      conflict);
  }

  if (auto *ct = ast::dyn_cast<ast::ClassType>(pattern)) {
    // A type parameter binds to the argument type; a second occurrence must
    // agree exactly (no promotion, no subtyping: `pick(1, 2.0)` against
    // `pick<T>(a: T, b: T)` is a conflict, not float).
    if (!typeParams.count(ct->getName()))
      return true; // concrete class: left to the argument check
    auto it = bindings.find(ct->getName());
    if (it == bindings.end()) {
      bindings[ct->getName()] = actual;
      return true;
    }
    if (typesEqual(it->second, actual))
      return true;
    // A unique argument joins a `shared` one's form (#368): it converts
    // into it (`pick(s, Node(2))` is `pick<shared Node>`).
    auto bare = [](ast::Type *t) {
      auto *q = ast::dyn_cast<ast::QualifiedType>(t);
      return q && q->getQualifier().isSharedForm() ? q->getInnerType()
                                                   : nullptr;
    };
    if (bare(it->second) && typesEqual(bare(it->second), actual))
      return true;
    if (bare(actual) && typesEqual(bare(actual), it->second)) {
      it->second = actual;
      return true;
    }
    // A value whose unique parts another argument holds `shared` joins its
    // parts' forms (`replace(t, (0, Node(7)))` with t: `(int, shared mutable
    // Node)`): its unique references convert into them.
    if (ast::Type *joined = joinPartForms(it->second, actual)) {
      it->second = joined;
      return true;
    }
    conflict = {ct->getName(), it->second, actual};
    return false;
  }
  // A qualified argument (#368) against anything but a type parameter: a
  // `T?` binds T to the value, qualified as the optional is; any other
  // pattern is unified with the type itself.
  if (auto *aq = ast::dyn_cast<ast::QualifiedType>(actual)) {
    ast::Type *inner = aq->getInnerType();
    if (auto *ot = ast::dyn_cast<ast::OptionalType>(pattern)) {
      if (auto *aot = ast::dyn_cast<ast::OptionalType>(inner))
        inner = aot->getInnerType();
      return unifyTypes(ot->getInnerType(),
                        Ctx.getQualifiedType(aq->getQualifier(), inner),
                        typeParams, bindings, conflict);
    }
    return unifyTypes(pattern, inner, typeParams, bindings, conflict);
  }

  if (auto *at = ast::dyn_cast<ast::ArrayType>(pattern)) {
    // A fixed-size array or a slice passed for a slice (`view [T]`) gives
    // its element type.
    // Its elements' form is the element's (#368): `view [T]` against a
    // `[shared Node; 2]` binds T to `shared Node`.
    if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(actual))
      return unifyTypes(
          at->getElementType(),
          Ctx.getQualifiedType(ft->getElemQual(), ft->getElementType()),
          typeParams, bindings, conflict);
    if (auto *st = ast::dyn_cast<ast::SliceType>(actual))
      return unifyTypes(
          at->getElementType(),
          Ctx.getQualifiedType(st->getElemQual(), st->getElementType()),
          typeParams, bindings, conflict);
    return true;
  }

  if (auto *pf = ast::dyn_cast<ast::FixedArrayType>(pattern)) {
    // `[T; 2]` (`view [T; 2]`) against a fixed-size array gives its element
    // type, in its form, as a slice pattern does (#435).  Another length is
    // the argument check's.
    if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(actual))
      return unifyTypes(
          pf->getElementType(),
          Ctx.getQualifiedType(ft->getElemQual(), ft->getElementType()),
          typeParams, bindings, conflict);
    return true;
  }

  if (auto *tt = ast::dyn_cast<ast::TupleType>(pattern)) {
    // `(T, int)` against a tuple of the same arity: unify element-wise.  A
    // mismatched arity is left to the argument check.
    auto *att = ast::dyn_cast<ast::TupleType>(actual);
    if (!att || att->getArity() != tt->getArity())
      return true;
    for (size_t i = 0; i < tt->getArity(); ++i)
      if (!unifyTypes(
              tt->getElementType(i),
              Ctx.getQualifiedType(att->getElemQual(i), att->getElementType(i)),
              typeParams, bindings, conflict))
        return false;
    return true;
  }

  if (auto *ot = ast::dyn_cast<ast::OptionalType>(pattern)) {
    // `T?` against `U?` or a plain `U` (a `U` widens to `U?`) binds T to U.
    if (auto *aot = ast::dyn_cast<ast::OptionalType>(actual))
      return unifyTypes(ot->getInnerType(), aot->getInnerType(), typeParams,
                        bindings, conflict);
    return unifyTypes(ot->getInnerType(), actual, typeParams, bindings,
                      conflict);
  }

  if (auto *ft = ast::dyn_cast<ast::FunctionType>(pattern)) {
    // `(view T) -> U` against a function type of the same arity and modes:
    // unify the parameters and the result pairwise (a lambda argument's
    // result type gives U).  A mismatch is left to the argument check.
    auto *aft = ast::dyn_cast<ast::FunctionType>(actual);
    if (!aft || aft->getNumParams() != ft->getNumParams())
      return true;
    for (size_t i = 0; i < ft->getNumParams(); ++i) {
      if (aft->getMode(i) != ft->getMode(i))
        return true;
      if (!unifyTypes(
              ft->getParamType(i),
              Ctx.getQualifiedType(aft->getParamQual(i), aft->getParamType(i)),
              typeParams, bindings, conflict))
        return false;
    }
    return unifyTypes(
        ft->getReturnType(),
        Ctx.getQualifiedType(aft->getResultQual(), aft->getReturnType()),
        typeParams, bindings, conflict);
  }

  if (auto *gt = ast::dyn_cast<ast::GenericType>(pattern)) {
    // `Pair<T>` against a struct: an instantiation of the same template
    // unifies argument-wise (a struct has no ancestors).
    if (auto stmpl = StructTemplates.find(gt->getName());
        stmpl != StructTemplates.end()) {
      auto *st = ast::dyn_cast<ast::StructType>(actual);
      const StructInstantiationInfo *info =
          st ? structInstantiationInfo(st) : nullptr;
      if (!info || info->Template != stmpl->second ||
          info->Args.size() != gt->getNumArgs())
        return true;
      for (size_t i = 0; i < gt->getNumArgs(); ++i)
        if (!unifyTypes(gt->getArgs()[i], info->Args[i], typeParams, bindings,
                        conflict))
          return false;
      return true;
    }
    // `Maybe<T>` against an enum: an instantiation of the same template
    // unifies argument-wise.
    if (auto etmpl = EnumTemplates.find(gt->getName());
        etmpl != EnumTemplates.end()) {
      auto *et = ast::dyn_cast<ast::EnumType>(actual);
      const EnumInstantiationInfo *info =
          et ? enumInstantiationInfo(et) : nullptr;
      if (!info || info->Template != etmpl->second ||
          info->Args.size() != gt->getNumArgs())
        return true;
      for (size_t i = 0; i < gt->getNumArgs(); ++i)
        if (!unifyTypes(gt->getArgs()[i], info->Args[i], typeParams, bindings,
                        conflict))
          return false;
      return true;
    }
    // `Box<T>` against a class: find an instantiation of the same template
    // (however either spells it) in the argument's class or one of its
    // ancestors and unify argument-wise.
    auto tmpl = ClassTemplates.find(gt->getName());
    if (tmpl == ClassTemplates.end())
      return true;
    for (auto *c = ast::dyn_cast<ast::ClassType>(actual); c;
         c = c->getSuperClass()) {
      const InstantiationInfo *info = instantiationInfo(c);
      if (!info || info->Template != tmpl->second ||
          info->Args.size() != gt->getNumArgs())
        continue;
      for (size_t i = 0; i < gt->getNumArgs(); ++i)
        if (!unifyTypes(gt->getArgs()[i], info->Args[i], typeParams, bindings,
                        conflict))
          return false;
      return true;
    }
    return true;
  }

  return true; // builtin / enum: nothing to bind
}

ast::Type *Sema::joinPartForms(ast::Type *a, ast::Type *b, bool values) {
  if (a == b)
    return a;
  if (values) {
    // A class and a subclass of an ancestor of it join to that ancestor.
    if (auto *ca = ast::dyn_cast<ast::ClassType>(a))
      if (auto *cb = ast::dyn_cast<ast::ClassType>(b))
        return findLowestCommonAncestor(ca, cb);
    // A None beside a `T` is a `T?`, and a `T?` beside a `U` the optional of
    // their join.
    if (a == Ctx.getNoneTy() || b == Ctx.getNoneTy()) {
      ast::Type *v = a == Ctx.getNoneTy() ? b : a;
      return ast::isa<ast::OptionalType>(v) ? v
             : makesOptional(v)             ? Ctx.getOptionalType(v)
                                            : nullptr;
    }
    if (ast::isa<ast::OptionalType>(a) != ast::isa<ast::OptionalType>(b)) {
      ast::Type *inner =
          joinPartForms(ast::stripOptional(a), ast::stripOptional(b), values);
      return inner && makesOptional(inner) ? Ctx.getOptionalType(inner)
                                           : nullptr;
    }
  }
  // The stronger of two parts' forms: one, or a unique one and another (a
  // unique reference converts into any form); any other pair joins to none.
  auto join = [](ast::Qualifier x, ast::Qualifier y, ast::Qualifier &out) {
    if (x == y || y.isUnique())
      out = x;
    else if (x.isUnique())
      out = y;
    else
      return false;
    return true;
  };
  if (auto *oa = ast::dyn_cast<ast::OptionalType>(a))
    if (auto *ob = ast::dyn_cast<ast::OptionalType>(b)) {
      ast::Type *inner =
          joinPartForms(oa->getInnerType(), ob->getInnerType(), values);
      return inner ? Ctx.getOptionalType(inner) : nullptr;
    }
  if (auto *fa = ast::dyn_cast<ast::FixedArrayType>(a))
    if (auto *fb = ast::dyn_cast<ast::FixedArrayType>(b);
        fb && fa->getLength() == fb->getLength()) {
      ast::Type *elem =
          joinPartForms(fa->getElementType(), fb->getElementType(), values);
      ast::Qualifier q;
      if (!elem || !join(fa->getElemQual(), fb->getElemQual(), q))
        return nullptr;
      return Ctx.getFixedArrayType(elem, fa->getLength(), q);
    }
  auto *ta = ast::dyn_cast<ast::TupleType>(a);
  auto *tb = ast::dyn_cast<ast::TupleType>(b);
  if (!ta || !tb || ast::isa<ast::StructType>(ta) ||
      ast::isa<ast::StructType>(tb) || ta->getArity() != tb->getArity())
    return nullptr;
  std::vector<ast::Type *> elems;
  std::vector<ast::Qualifier> quals;
  for (size_t i = 0; i < ta->getArity(); ++i) {
    ast::Type *e =
        joinPartForms(ta->getElementType(i), tb->getElementType(i), values);
    ast::Qualifier q;
    if (!e || !join(ta->getElemQual(i), tb->getElemQual(i), q))
      return nullptr;
    elems.push_back(e);
    quals.push_back(q);
  }
  return Ctx.getTupleType(std::move(elems), std::move(quals));
}

bool Sema::isLiteralOfNumbers(const ast::Expr *e) {
  bool number = false;
  std::vector<const ast::Expr *> work{e};
  while (!work.empty()) {
    const ast::Expr *x = work.back();
    work.pop_back();
    if (ExprChecker::isNumericLiteral(x))
      number = true;
    else if (const auto *tl = ast::dyn_cast<ast::TupleLiteralExpr>(x))
      work.insert(work.end(), tl->getElements().begin(),
                  tl->getElements().end());
    else if (const auto *al = ast::dyn_cast<ast::ArrayLiteralExpr>(x))
      work.insert(work.end(), al->getElements().begin(),
                  al->getElements().end());
    else if (!ast::isa<ast::StringLiteral>(x) &&
             !ast::isa<ast::BoolLiteral>(x) && !ast::isa<ast::CharLiteral>(x))
      return false;
  }
  return number;
}

bool Sema::holdsLiteralOfNumbers(const ast::Expr *e) {
  if (isLiteralOfNumbers(e))
    return true;
  auto holds = [](const ast::Expr *x) { return holdsLiteralOfNumbers(x); };
  if (const auto *tl = ast::dyn_cast<ast::TupleLiteralExpr>(e))
    return std::any_of(tl->getElements().begin(), tl->getElements().end(),
                       holds);
  // An array literal's elements that hold none give the others their type
  // (visitArrayLiteralExpr).
  const auto *al = ast::dyn_cast<ast::ArrayLiteralExpr>(e);
  return al &&
         std::all_of(al->getElements().begin(), al->getElements().end(), holds);
}

namespace {

/// What a literal flowing into @p want is typed as: what a cell holds, of
/// either spelling (`atomic T` written, `atomic int` resolved).
ast::Type *literalSlot(ast::Type *want) {
  if (!want)
    return want;
  if (auto *q = ast::dyn_cast<ast::QualifiedType>(want);
      q && q->getQualifier().Form == ast::QualForm::Atomic)
    return q->getInnerType();
  // (A cell's optional, as Sema::cellContents.)
  ast::Type *slot = want;
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(want))
    slot = ot->getInnerType();
  auto *at = ast::dyn_cast<ast::AtomicType>(slot);
  return at ? at->getInnerType() : want;
}

/// @p e's tuple type, when @p e is a tuple literal of its arity: what
/// typeLiteralParts and literalPartsRetyped go into.
ast::TupleType *tupleOfLiteral(const ast::TupleLiteralExpr *lit,
                               ast::Type *ty) {
  auto *tt = ty ? ast::dyn_cast<ast::TupleType>(ty) : nullptr;
  if (!lit || !tt || ast::isa<ast::StructType>(tt) ||
      tt->getArity() != lit->getNumElements())
    return nullptr;
  return tt;
}

} // namespace

ast::Type *Sema::literalPartsRetyped(ast::Expr *e) {
  // An array literal is of the type its elements now agree on; where they
  // do not (an `int` promoted, an optional's None), of the one it was.
  if (auto *al = ast::dyn_cast<ast::ArrayLiteralExpr>(e)) {
    ast::Type *had = e->getResolvedType();
    auto *ft = had ? ast::dyn_cast<ast::FixedArrayType>(had) : nullptr;
    if (!ft)
      return e->getResolvedType();
    ast::Type *common = nullptr;
    bool changed = false;
    for (ast::Expr *x : al->getElements()) {
      ast::Type *t = holdsLiteralOfNumbers(x) ? literalPartsRetyped(x)
                                              : x->getResolvedType();
      changed = changed || t != ft->getElementType();
      if (!t || (common && !typesEqual(common, t)))
        return ft;
      common = t;
    }
    if (!changed)
      return ft;
    ast::FixedArrayType *retyped =
        Ctx.getFixedArrayType(common, ft->getLength(), ft->getElemQual());
    e->setResolvedType(retyped);
    return retyped;
  }
  auto *lit = ast::dyn_cast<ast::TupleLiteralExpr>(e);
  ast::TupleType *tt = tupleOfLiteral(lit, e->getResolvedType());
  if (!tt)
    return e->getResolvedType();
  // Only the parts typed since change: an element of another kind keeps the
  // type the tuple took it as (a place's cell, `(move c, 5)`).
  std::vector<ast::Type *> elems = tt->getElementTypes();
  for (size_t j = 0; j < elems.size(); ++j)
    if (ast::Expr *x = lit->getElements()[j]; holdsLiteralOfNumbers(x))
      if (ast::Type *t = literalPartsRetyped(x))
        elems[j] = t;
  if (elems == tt->getElementTypes())
    return tt;
  ast::TupleType *retyped =
      Ctx.getTupleType(std::move(elems), tt->getElemQuals());
  e->setResolvedType(retyped);
  return retyped;
}

ast::Type *Sema::typeLiteralParts(ast::Expr *e, ast::Type *want) {
  want = literalSlot(want);
  // A tuple or an array literal, of literals alone too, goes by its parts:
  // @p want may be as written (`[u8]` of `fn put<U>(xs: view [u8], u: U)`),
  // which the literal's own check does not take for a slice.
  auto *al = ast::dyn_cast<ast::ArrayLiteralExpr>(e);
  auto *lit = ast::dyn_cast<ast::TupleLiteralExpr>(e);
  if (!al && !lit) // (anything else that holds one is a literal)
    return resolveExprType(e, want);
  // An array literal's elements are of the type of an element of @p want.
  if (al) {
    ast::Type *slot = want ? ast::stripOptional(want) : nullptr;
    ast::Type *elem = nullptr;
    // (A slice is as written here, `[T]`: a resolved one is no array's
    // element, and no parameter's pattern.)
    if (auto *ft = slot ? ast::dyn_cast<ast::FixedArrayType>(slot) : nullptr)
      elem = ft->getElementType();
    else if (auto *at = slot ? ast::dyn_cast<ast::ArrayType>(slot) : nullptr)
      elem = at->getElementType();
    if (!elem)
      return e->getResolvedType();
    for (ast::Expr *x : al->getElements())
      if (holdsLiteralOfNumbers(x) && !typeLiteralParts(x, elem))
        return nullptr;
    return literalPartsRetyped(e);
  }
  ast::TupleType *wt =
      tupleOfLiteral(lit, want ? ast::stripOptional(want) : nullptr);
  if (!wt)
    return e->getResolvedType();
  for (size_t j = 0; j < lit->getNumElements(); ++j)
    if (ast::Expr *x = lit->getElements()[j];
        holdsLiteralOfNumbers(x) && !typeLiteralParts(x, wt->getElementType(j)))
      return nullptr;
  return literalPartsRetyped(e);
}

bool Sema::inferTypeArgs(const std::string &templateName,
                         const std::vector<const std::string *> &typeParams,
                         const std::vector<ast::Type *> &paramTypes,
                         std::vector<ast::Type *> &argTypes,
                         ast::SourceLocation loc, std::vector<ast::Type *> &out,
                         const std::string &spelling, ast::Type *resultPattern,
                         ast::Type *expected,
                         const std::vector<ast::Qualifier> &argForms,
                         const std::vector<ast::Expr *> *argExprs) {
  // Named as the program spells it, not by another module's hidden
  // qualifier (the name of a call in its template).
  const std::string shown = displayName(templateName);
  const std::string hint =
      "specify the type arguments explicitly: '" +
      (spelling.empty() ? adviceName(templateName) + "<...>(...)" : spelling) +
      "'";
  if (paramTypes.size() != argTypes.size()) {
    error(loc, "cannot infer the type arguments of '" + shown +
                   "': it expects " + std::to_string(paramTypes.size()) +
                   " argument(s), got " + std::to_string(argTypes.size()));
    return false;
  }
  StringSet params;
  for (auto *p : typeParams)
    params.insert(*p);
  // A cell a place names, given to a bare `T`, binds T only where nothing
  // else does (#435): then T is what the cell holds, which the call reads,
  // and where the slot or another argument makes T the cell's type, the
  // instance takes the cell.
  // (`move c` hands the cell over: T is the cell's type.)
  std::vector<std::pair<size_t, ast::Expr *>> cellArgs;
  auto bare = [&](size_t i) {
    const auto *ct = ast::dyn_cast<ast::ClassType>(paramTypes[i]);
    return ct && params.count(ct->getName());
  };
  auto deferred = [&](size_t i) {
    return bare(i) && argExprs && i < argExprs->size() &&
           ast::isa<ast::AtomicType>(argTypes[i]) &&
           isPlaceChain((*argExprs)[i]) && !movesPlace((*argExprs)[i]);
  };
  // A cell of an array, typed as its handle for this (it is never read
  // whole), goes to a parameter that is a cell, which takes the handle as
  // it does once the instance is known (an `[atomic T; 2]` takes T from it,
  // unifyTypes); any other parameter would read it, which is refused before
  // anything is made.  (A bare `T` is either, as above.)
  bool cellsOk = true;
  for (size_t i = 0; argExprs && i < argTypes.size() && i < argExprs->size();
       ++i)
    if (ast::AtomicArrayType *cell = arrayCellArg((*argExprs)[i], argTypes[i]);
        cell && !bare(i))
      cellsOk =
          checkArrayCellArg((*argExprs)[i], cell, paramTypes[i]) && cellsOk;
  if (!cellsOk)
    return false;

  StringMap<ast::Type *> bindings;
  InferenceConflict conflict;
  auto conflicts = [&] {
    error(loc, "cannot infer type parameter '" + conflict.Param + "' of '" +
                   shown + "': deduced as both '" + typeName(conflict.First) +
                   "' and '" + typeName(conflict.Second) + "'");
    note(loc, hint);
    return false;
  };
  // The argument that bound each parameter first, so that a conflict names
  // its two types in the order the arguments are written.
  StringMap<size_t> boundBy;
  auto bind = [&](ast::Type *pattern, ast::Type *actual, size_t i) {
    if (!unifyTypes(pattern, actual, params, bindings, conflict))
      return false;
    for (const auto &binding : bindings)
      boundBy.emplace(binding.first, i);
    return true;
  };
  // The literals of numbers among the arguments, typed after the rest: an
  // argument that is one, and one in a tuple literal (`(x, 5)`), the part of
  // the parameter's pattern it stands at with it.
  struct LiteralPart {
    size_t Arg;
    ast::Type *Pattern;
    ast::Expr *Expr;
  };
  std::vector<LiteralPart> literalParts;
  // A tuple literal holding one goes along a tuple pattern: its other parts
  // bind now, as arguments do (`both((y, 9))` with `fn both<T>(p: (T, T))`
  // binds T to y's type), and one the pattern names whole (`keep(p, (x,
  // 5))` with `fn keep<T>(a: T, b: T)`) is typed whole after.  So does one
  // of literals alone: `first((7, 9))` with `fn first<U>(p: (u8, U))` is
  // `(u8, int)`.
  std::function<bool(size_t, ast::Type *, ast::Expr *, ast::Type *)> split =
      [&](size_t i, ast::Type *pattern, ast::Expr *e, ast::Type *ty) {
        if (!holdsLiteralOfNumbers(e))
          return bind(pattern, ty, i);
        ast::Type *shape = pattern;
        if (auto *ot =
                shape ? ast::dyn_cast<ast::OptionalType>(shape) : nullptr)
          shape = ot->getInnerType();
        auto *lit = ast::dyn_cast<ast::TupleLiteralExpr>(e);
        ast::TupleType *pt = tupleOfLiteral(lit, shape);
        ast::TupleType *at = tupleOfLiteral(lit, ty);
        if (!pt || !at) {
          literalParts.push_back({i, pattern, e});
          return true;
        }
        for (size_t j = 0; j < pt->getArity(); ++j)
          if (!split(i, pt->getElementType(j), lit->getElements()[j],
                     Ctx.getQualifiedType(at->getElemQual(j),
                                          at->getElementType(j))))
            return false;
        return true;
      };
  for (size_t i = 0; i < paramTypes.size(); ++i) {
    if (argExprs && deferred(i)) {
      cellArgs.emplace_back(i, (*argExprs)[i]);
      continue;
    }
    // (A literal, or a tuple or an array literal: a new value, of no form.)
    if (argExprs && i < argExprs->size() &&
        holdsLiteralOfNumbers((*argExprs)[i])) {
      if (!split(i, paramTypes[i], (*argExprs)[i], argTypes[i]))
        return conflicts();
      continue;
    }
    // A by-value or `inout` `T` (or `T?`) parameter given a `shared`
    // reference binds T to its form (#368): `twice(s)` with `s: shared Node`
    // is `twice<shared Node>`, and `mem::replace(m, n)` with `m: shared mutable
    // Node` gives back a `shared mutable Node`, never the object as a unique
    // one.  A `view` binds the plain type.
    ast::Type *actual = argTypes[i];
    if (i < argForms.size() && !argForms[i].isUnique() && actual) {
      // Through a written qualifier too (`x: shared T` given a `shared
      // Node` binds T to it, which `shared` joins); one of the argument's
      // own form takes the plain type (unifyTypes).
      ast::Type *p = paramTypes[i];
      if (auto *qt = p ? ast::dyn_cast<ast::QualifiedType>(p) : nullptr;
          qt && qt->getInnerType())
        p = qt->getInnerType();
      // A result's form is its value's (#546): a `T ! E` given a `shared
      // Node ! E` binds T to `shared Node`, as a `T` given a `shared Node`.
      auto *pf = p ? ast::dyn_cast<ast::FallibleType>(p) : nullptr;
      auto *af = pf ? ast::dyn_cast<ast::FallibleType>(actual) : nullptr;
      if (af)
        p = pf->getSuccessType();
      if (auto *ot = p ? ast::dyn_cast<ast::OptionalType>(p) : nullptr)
        p = ot->getInnerType();
      if (const auto *ct = p ? ast::dyn_cast<ast::ClassType>(p) : nullptr;
          ct && params.count(ct->getName()))
        actual =
            af ? Ctx.getFallibleType(
                     Ctx.getQualifiedType(argForms[i], af->getSuccessType()),
                     af->getErrorTypes())
               : Ctx.getQualifiedType(argForms[i], actual);
    }
    if (!bind(paramTypes[i], actual, i))
      return conflicts();
  }
  // A literal of numbers takes the type the rest give its part of the
  // parameter, as an operator's literal operand takes the other operand's:
  // typed again against it, which it can be, as it reads and moves nothing
  // (`mem::replace(xs[0], 5)` with `xs: [u8; 2]` is `mem::replace<u8>`), and
  // taken into it as into any slot (its elements into a tuple's cells); a
  // tuple literal holding one is then of the type its elements have.  Its
  // own type binds what the rest leave open, before the slot does (an
  // argument's binding stays its own), and one that does not go into its
  // part is a conflict; so is one literal against another (`keep(5, 2.5)`,
  // either way round).  A tuple or an array literal holding one among parts
  // of other kinds, which the pattern names whole, goes before them, and
  // binds what is left open as an argument does (`keep((x, 5), (1, 2))` is
  // `keep<(i32, int)>`).
  std::vector<bool> retyped(argTypes.size(), false);
  for (const bool pure : {false, true}) {
    StringSet fromOthers;
    for (const auto &binding : bindings)
      fromOthers.insert(binding.first);
    for (const LiteralPart &part : literalParts) {
      if (isLiteralOfNumbers(part.Expr) != pure)
        continue;
      const size_t i = part.Arg;
      StringSet named;
      inferableNames(part.Pattern, named);
      Subst bound;
      bool open = false;
      for (const std::string &name : named) {
        if (!params.count(name))
          continue;
        if (!fromOthers.count(name)) {
          open = true;
          break;
        }
        bound[name] = bindings.find(name)->second;
      }
      ast::Type *own = argExprs && part.Expr == (*argExprs)[i]
                           ? argTypes[i]
                           : part.Expr->getResolvedType();
      // (One for a part that names no type parameter, `b: u8` of `fn k<T>(a:
      // T, b: u8)`, takes that type, as any call's argument does.)
      if (!open) {
        // A literal for a cell (`atomic T`) is what the cell holds.
        ast::Type *want =
            literalSlot(ast::ASTCloner(Ctx, std::move(bound), nullptr, false)
                            .cloneType(part.Pattern));
        ast::Type *typed = typeLiteralParts(part.Expr, want);
        if (!typed)
          return false;
        retyped[i] = true;
        own = typed;
        if (typed == want || checkAssignable(want, typed, part.Expr))
          continue;
      }
      if (!bind(part.Pattern, own, i)) {
        if (auto it = boundBy.find(conflict.Param);
            it != boundBy.end() && it->second > i)
          std::swap(conflict.First, conflict.Second);
        return conflicts();
      }
    }
  }
  for (size_t i = 0; argExprs && i < retyped.size(); ++i)
    if (retyped[i])
      argTypes[i] = literalPartsRetyped((*argExprs)[i]);
  // The ones the arguments leave open, from the type the result flows into
  // (never against the arguments: a conflict there is the argument check's).
  if (resultPattern && expected) {
    // A declared cell's initializer flows into what the cell holds
    // (`s: atomic float = mkS()`), which gives T as the cell would; a
    // number an argument gives binds nothing (unifyTypes).
    ast::Type *pattern = resultPattern;
    if (auto *q = ast::dyn_cast<ast::QualifiedType>(pattern);
        q && q->getQualifier().Form == ast::QualForm::Atomic &&
        !ast::isa<ast::AtomicType>(expected))
      pattern = q->getInnerType();
    StringMap<ast::Type *> fromResult;
    InferenceConflict ignored;
    if (unifyTypes(pattern, expected, params, fromResult, ignored))
      for (auto &[name, ty] : fromResult) {
        auto [it, fresh] = bindings.try_emplace(name, ty);
        // An argument's plain type takes the form the slot gives it
        // (#368): `wrap(n)` into a `Maybe<mutable Node>`, `Box(Node(1))`
        // into a `Box<shared Node>`; the argument flows into that form.
        if (fresh)
          continue;
        const auto *q = ast::dyn_cast<ast::QualifiedType>(ty);
        if ((q && q->getInnerType() == it->second) ||
            joinPartForms(it->second, ty) == ty)
          it->second = ty;
      }
  }
  for (const auto &[i, arg] : cellArgs) {
    auto *cell = ast::cast<ast::AtomicType>(argTypes[i]);
    const auto *t = ast::cast<ast::ClassType>(paramTypes[i]);
    auto it = bindings.find(t->getName());
    if (it != bindings.end() && it->second == cell)
      continue;
    // Read, which a cell of an array never is whole.
    if (!checkAtomicReadable(cell, placeText(arg), arg->getLocation()))
      return false;
    if (!unifyTypes(paramTypes[i], cell->getInnerType(), params, bindings,
                    conflict))
      return conflicts();
  }
  out.clear();
  // A None among the arguments (#394) types nothing: a parameter it leaves
  // open, or one bound to a literal that holds it (`(None, 1)` for a `T`),
  // is not inferred.
  const bool noneArgument =
      std::any_of(argTypes.begin(), argTypes.end(),
                  [&](ast::Type *t) { return holdsUntypedNone(t); });
  for (auto *p : typeParams) {
    auto it = bindings.find(*p);
    if (it == bindings.end() || holdsUntypedNone(it->second)) {
      error(loc, "cannot infer type parameter '" + *p + "' of '" + shown +
                     "' from the call arguments" +
                     (noneArgument ? ": None is the absent value of an "
                                     "optional, and says nothing of its type"
                                   : ""));
      note(loc, hint);
      return false;
    }
    out.push_back(it->second);
  }
  return true;
}

std::vector<ast::Qualifier>
Sema::inferenceForms(const std::vector<ast::Expr *> &args,
                     const std::function<ast::ParamMode(size_t)> &modeOf) {
  std::vector<ast::Qualifier> forms(args.size());
  for (size_t i = 0; i < args.size(); ++i) {
    const ast::Qualifier q = qualifierOf(args[i]);
    if (!q.isSharedForm())
      continue;
    // A `view` binds the plain type, but in a template's code a type
    // argument's form, which the template passes on as its `T`.
    if (modeOf(i) == ast::ParamMode::View &&
        !(inInstanceCode() && q.FromArgument))
      continue;
    forms[i] = q.form();
  }
  return forms;
}

std::pair<const ast::FuncDecl *, const std::vector<const std::string *> *>
Sema::templateInit(const ast::ClassDecl *tmpl) const {
  const ast::FuncDecl *init = nullptr;
  const std::vector<const std::string *> *params = &tmpl->getTypeParams();
  for (auto *m : tmpl->getMethods())
    if (m->getName() == names::kMethodInit)
      init = m;
  if (auto impls = TemplateImpls.find(tmpl);
      !init && impls != TemplateImpls.end())
    for (auto *im : impls->second)
      for (auto *m : im->getMethods())
        if (!im->getTrait() && m->getName() == names::kMethodInit) {
          init = m;
          params = &im->getTypeParams();
        }
  return {init, params};
}

void Sema::defaultInitParams(const ast::ClassDecl *tmpl,
                             std::vector<ast::Type *> &out, unsigned depth) {
  // Another module's template's types, as this context spells them.
  auto here = [&](const ast::Decl *of, ast::Type *ty) {
    if (!foreignOrigin(of))
      return ty;
    return ast::ASTCloner(Ctx, {}, nullptr, /*foreign=*/true).cloneType(ty);
  };
  // The superclass constructor's parameters first.
  if (const ast::GenericType *gt = tmpl->getSuperGeneric()) {
    // `extn Base<T>`: Base's, by its own names for its type parameters,
    // with this class's arguments put in.
    auto st = ClassTemplates.find(gt->getName());
    if (st != ClassTemplates.end() && depth < kMaxInstantiationDepth &&
        !SuperclassLost.count(gt->getName())) {
      const ast::ClassDecl *super = st->second;
      const auto [init, names] = templateInit(super);
      std::vector<ast::Type *> params;
      if (init)
        for (const auto &p : init->getParams())
          params.push_back(here(super, p.ParamType));
      else
        defaultInitParams(super, params, depth + 1);
      std::unordered_map<std::string, ast::Type *> subst;
      for (size_t i = 0; i < names->size() && i < gt->getNumArgs(); ++i)
        subst[*(*names)[i]] = gt->getArgs()[i];
      ast::ASTCloner cloner(Ctx, std::move(subst), nullptr);
      for (ast::Type *p : params)
        out.push_back(here(tmpl, cloner.cloneType(p)));
    }
  } else if (auto *super = tmpl->hasSuperClass()
                               ? Ctx.lookupClassType(tmpl->getSuperClassName())
                               : nullptr) {
    if (auto *superInit = super->findMethod(names::kMethodInit))
      out.insert(out.end(), superInit->getParamTypes().begin(),
                 superInit->getParamTypes().end());
  }
  // Then the fields.
  for (auto *f : tmpl->getFields())
    out.push_back(here(tmpl, f->getType()));
}

bool Sema::resolveGenericCall(ast::CallExpr *node,
                              std::vector<ast::Type *> &argTypes,
                              ast::Type *expected) {
  const std::string &callee = node->getCalleeName();
  const ast::SourceLocation loc = node->getLocation();

  // Explicit type arguments (`first<int>(xs)`) resolve like any annotation,
  // written in the function the call is in.
  const ast::ASTNode *written = node->hasTypeArgs() ? node : nullptr;
  std::vector<ast::Type *> typeArgs;
  for (size_t i = 0; i < node->getTypeArgs().size(); ++i) {
    TypeContext what("type argument " + std::to_string(i + 1) + " of '" +
                     displayName(callee) + "'");
    what.setFunction(enclosingFunction());
    auto *t = resolveTypeArgument(node->getTypeArgs()[i], loc, what);
    if (!t)
      return false;
    typeArgs.push_back(t);
  }
  // And the ones written after the owner type (`Box<int>::of(1)`, #353),
  // which are the owner's.
  std::vector<ast::Type *> ownerArgs;
  const size_t ownerSep = callee.rfind(names::kQualSep);
  for (size_t i = 0; i < node->getOwnerTypeArgs().size(); ++i) {
    TypeContext what("type argument " + std::to_string(i + 1) + " of '" +
                     displayName(callee.substr(0, ownerSep)) + "'");
    what.setFunction(enclosingFunction());
    auto *t = resolveTypeArgument(node->getOwnerTypeArgs()[i], loc, what);
    if (!t)
      return false;
    ownerArgs.push_back(t);
  }

  // A parameter type of another module's template, as this context spells
  // it (inference compares it with this context's types).
  auto here = [&](const ast::Decl *tmpl, ast::Type *ty) {
    if (!foreignOrigin(tmpl))
      return ty;
    return ast::ASTCloner(Ctx, {}, nullptr, /*foreign=*/true).cloneType(ty);
  };

  if (auto it = ClassTemplates.find(callee); it != ClassTemplates.end()) {
    ast::ClassDecl *tmpl = it->second;
    if (typeArgs.empty()) {
      // Constructor-argument inference: `Box(3)` unifies __init__'s
      // parameter types with the argument types, by the type parameters'
      // names in the class body or the `impl` block it is in.
      const auto [init, params] = templateInit(tmpl);
      std::vector<ast::Type *> paramTypes;
      std::vector<ast::ParamMode> modes;
      if (init) {
        for (auto &p : init->getParams()) {
          paramTypes.push_back(here(tmpl, p.ParamType));
          modes.push_back(p.Mode);
        }
      } else {
        defaultInitParams(tmpl, paramTypes);
      }
      const auto forms = inferenceForms(node->getArguments(), [&](size_t i) {
        return i < modes.size() ? modes[i] : ast::ParamMode::Value;
      });
      // The slot's type gives what the arguments leave open, and the forms
      // they take (`h: H<shared Node> = H(Node(2))`, #368).
      std::vector<ast::Type *> named;
      for (const std::string *p : *params)
        named.push_back(Ctx.make<ast::ClassType>(loc, *p));
      ast::Type *pattern =
          Ctx.make<ast::GenericType>(loc, Ctx.intern(callee), std::move(named));
      if (!inferTypeArgs(callee, *params, paramTypes, argTypes, loc, typeArgs,
                         "", pattern, expected, forms, &node->getArguments()))
        return false;
    }
    auto *ct = instantiateClass(callee, typeArgs, loc, written);
    if (!ct)
      return false;
    node->setCalleeName(ct->getName()); // interned by the ASTContext
    return true;
  }

  if (auto it = StructTemplates.find(callee); it != StructTemplates.end()) {
    ast::StructDecl *tmpl = it->second;
    if (typeArgs.empty()) {
      // Constructor-argument inference: `Pair(1, "a")` unifies the
      // parameters of the `__init__` of an `impl` block (by that block's
      // names for the type parameters), or the fields of the default one,
      // with the argument types.
      const ast::FuncDecl *init = nullptr;
      const std::vector<const std::string *> *params = &tmpl->getTypeParams();
      if (auto impls = TemplateImpls.find(tmpl); impls != TemplateImpls.end())
        for (auto *im : impls->second)
          for (auto *m : im->getMethods())
            if (!im->getTrait() && m->getName() == names::kMethodInit) {
              init = m;
              params = &im->getTypeParams();
            }
      std::vector<ast::Type *> paramTypes;
      std::vector<ast::ParamMode> modes;
      if (init)
        for (auto &p : init->getParams()) {
          paramTypes.push_back(here(tmpl, p.ParamType));
          modes.push_back(p.Mode);
        }
      else
        for (auto *f : tmpl->getFields())
          paramTypes.push_back(here(tmpl, f->getType()));
      const auto forms = inferenceForms(node->getArguments(), [&](size_t i) {
        return i < modes.size() ? modes[i] : ast::ParamMode::Value;
      });
      // The slot's type gives what the arguments leave open, and the forms
      // they take (`h: H<shared Node> = H(Node(2))`, #368).
      std::vector<ast::Type *> named;
      for (const std::string *p : *params)
        named.push_back(Ctx.make<ast::ClassType>(loc, *p));
      ast::Type *pattern =
          Ctx.make<ast::GenericType>(loc, Ctx.intern(callee), std::move(named));
      if (!inferTypeArgs(callee, *params, paramTypes, argTypes, loc, typeArgs,
                         "", pattern, expected, forms, &node->getArguments()))
        return false;
    }
    auto *st = instantiateStruct(callee, typeArgs, loc, written);
    if (!st)
      return false;
    node->setCalleeName(st->getName()); // interned by the ASTContext
    return true;
  }

  if (auto it = FuncTemplates.find(callee); it != FuncTemplates.end()) {
    ast::FuncDecl *tmpl = it->second;
    if (typeArgs.empty()) {
      std::vector<ast::Type *> paramTypes;
      for (auto &p : tmpl->getParams())
        paramTypes.push_back(here(tmpl, p.ParamType));
      ast::Type *result = tmpl->getReturnType();
      const auto forms = inferenceForms(node->getArguments(), [&](size_t i) {
        return i < tmpl->getParams().size() ? tmpl->getParams()[i].Mode
                                            : ast::ParamMode::Value;
      });
      if (!inferTypeArgs(callee, tmpl->getTypeParams(), paramTypes, argTypes,
                         loc, typeArgs, "",
                         result ? here(tmpl, result) : nullptr, expected, forms,
                         &node->getArguments()))
        return false;
    }
    std::string inst = instantiateFunction(callee, typeArgs, loc, written);
    if (inst.empty())
      return false;
    node->setCalleeName(Ctx.intern(inst));
    return true;
  }

  // `Box<int>::of(1)`: a `static fn` of the `impl` block of a class or
  // struct template is the function `Box<int>::of` of the instantiation
  // (declareInstantiationStatics).
  if (const size_t sep = callee.rfind(names::kQualSep);
      sep != std::string::npos && isTemplateStatic(callee)) {
    const std::string owner = callee.substr(0, sep);
    const std::string member = callee.substr(sep + 2);
    const bool isClass = ClassTemplates.count(owner) != 0;
    const bool isEnum = EnumTemplates.count(owner) != 0;
    // The owner's arguments are written after the owner (`Box<int>::of(1)`),
    // not after the function, where its own go; or inferred, as a
    // constructor's are (`Box::of(1)`).
    const ast::ASTNode *ownerWritten =
        node->hasOwnerTypeArgs() ? node : nullptr;
    if (ownerArgs.empty()) {
      const ast::Decl *tmpl =
          isClass  ? static_cast<const ast::Decl *>(ClassTemplates[owner])
          : isEnum ? static_cast<const ast::Decl *>(EnumTemplates[owner])
                   : static_cast<const ast::Decl *>(StructTemplates[owner]);
      switch (inferStaticOwnerArgs(node, tmpl, owner, member, typeArgs,
                                   argTypes, expected, ownerArgs)) {
      case OwnerInference::Inferred:
        break;
      case OwnerInference::Reported:
        return false;
      case OwnerInference::Open:
        error(loc,
              "'" + displayName(callee) + "' is a function of the generic " +
                  (isClass  ? "class"
                   : isEnum ? "enum"
                            : "struct") +
                  " '" + displayName(owner) + "': write '" + adviceName(owner) +
                  "<...>::" + member + "(...)' with its type arguments");
        return false;
      }
    }
    std::string instName;
    ast::ClassType *ownerClass = nullptr;
    ast::Type *ownerValue = nullptr;
    {
      const ast::ASTNode *outer = std::exchange(OwnerListOf, ownerWritten);
      if (isClass) {
        ownerClass = instantiateClass(owner, ownerArgs, loc, ownerWritten);
        instName = ownerClass ? ownerClass->getName() : std::string();
      } else if (isEnum) {
        ownerValue = instantiateEnum(owner, ownerArgs, loc, ownerWritten);
        instName = ownerValue ? typeName(ownerValue) : std::string();
      } else {
        ownerValue = instantiateStruct(owner, ownerArgs, loc, ownerWritten);
        instName = ownerValue ? typeName(ownerValue) : std::string();
      }
      OwnerListOf = outer;
      if (instName.empty())
        return false;
    }
    // A private one is its type's own, as a method is.
    if (names::isPrivateName(member) &&
        !checkMemberAccess(ownerClass ? static_cast<ast::Type *>(ownerClass)
                                      : ownerValue,
                           member, loc))
      return false;
    // A generic `static fn` (#353): the function's own arguments, written
    // after its name or inferred.
    if (FoundMethodTemplate found; findMethodTemplate(
            ownerClass, ownerValue, member, found, /*statics=*/true))
      return resolveGenericStatic(node, found, std::move(typeArgs), argTypes,
                                  expected);
    // Declared with the instantiation here, or imported with the one an
    // imported module made (`m::Box<int>::of`, qualified as its functions
    // are).
    std::string fn = instName + names::kQualSep + member;
    bool declared = lookupFunction(fn) != nullptr;
    if (!declared) {
      const size_t q = owner.rfind(names::kQualSep);
      const std::string imported =
          q == std::string::npos ? "" : owner.substr(0, q + 2) + fn;
      if (!imported.empty() && lookupFunction(imported)) {
        fn = imported;
        declared = true;
      }
    }
    // One the instance has (or had: rejected with its declaration) is not
    // generic.  A generic one refused for its name (RefusedGenericStatics)
    // was, and its calls are follow-ons below, as without type arguments.
    if (!typeArgs.empty() && (declared || (ErroneousNames.count(fn) &&
                                           !RefusedGenericStatics.count(fn)))) {
      error(loc, "'" + displayName(instName) + names::kQualSep + member +
                     "' is not generic and takes no type arguments");
      return false;
    }
    // (A generic one in a block whose bound the instance does not meet is
    // no function of the instance: the error says so.)
    if (!declared) {
      if (ErroneousNames.count(fn) || isRefusedMemberTemplate(instName, member))
        ++SuppressedFollowOns; // rejected with its declaration
      else
        error(loc, "'" + instName + "' has no static function '" + member +
                       "'" + unmetBlockOf(instName, member, /*statics=*/true));
      return false;
    }
    node->setCalleeName(Ctx.intern(fn));
    return true;
  }

  // `Point::make<int>(1)`: a generic `static fn` of a class or struct that
  // is not generic (#353).
  if (ownerSep != std::string::npos) {
    const std::string owner = callee.substr(0, ownerSep);
    const bool others = isOthersPrivateType(owner);
    ast::ClassType *ct = others ? nullptr : Ctx.lookupClassType(owner);
    ast::Type *value =
        ct || others ? nullptr : asValueType(Ctx.lookupType(owner));
    if (FoundMethodTemplate found;
        (ct || value) &&
        findMethodTemplate(ct, value, callee.substr(ownerSep + 2), found,
                           /*statics=*/true)) {
      if (!ownerArgs.empty()) {
        error(loc, "'" + displayName(owner) + "' is not a generic " +
                       (ct ? "class" : typeKindWord(value)) +
                       " and takes no type arguments");
        return false;
      }
      return resolveGenericStatic(node, found, std::move(typeArgs), argTypes,
                                  expected);
    }
  }

  // Explicit type arguments on something that is not a template.
  if (lookupFunction(callee) || Ctx.lookupClassType(callee) ||
      Ctx.lookupStructType(callee))
    error(loc, "'" + callee + "' is not generic and takes no type arguments");
  else if (ErroneousNames.count(callee))
    ++SuppressedFollowOns; // a template rejected at its declaration
  else {
    // `q::G<int>::V(...)` names a member of `q::G`, whose import may have
    // failed or which may be private to its module.
    const size_t sep = callee.rfind(names::kQualSep);
    const std::string owner =
        sep == std::string::npos ? std::string() : callee.substr(0, sep);
    if (!isFailedImportUse(callee) &&
        (owner.empty() || !isFailedImportUse(owner)) &&
        !reportPrivateImport(callee, loc) &&
        (owner.empty() || !reportPrivateImport(owner, loc)) &&
        !reportNoStatic(callee, loc))
      error(loc,
            "call to undeclared generic function or class '" + callee + "'");
  }
  return false;
}

bool Sema::reportNoStatic(const std::string &callee, ast::SourceLocation loc) {
  const size_t sep = callee.rfind(names::kQualSep);
  if (sep == std::string::npos)
    return false;
  const std::string owner = callee.substr(0, sep);
  const std::string member = callee.substr(sep + 2);
  if (!Ctx.lookupClassType(owner) && !Ctx.lookupStructType(owner) &&
      !Ctx.lookupEnumType(owner))
    return false;
  if (isRefusedMemberTemplate(owner, member))
    ++SuppressedFollowOns; // refused where it is declared
  else
    error(loc, "'" + displayName(owner) + "' has no static function '" +
                   member + "'");
  return true;
}

bool Sema::checkBufferElements() {
  bool ok = true;
  std::vector<BufferElementCheck> checks =
      std::exchange(BufferElementChecks, {});
  for (BufferElementCheck &c : checks) {
    if (!ast::holdsDeinit(c.Elem))
      continue;
    // Reported where the buffer was asked for, in that file, under the
    // instantiations that asked.
    const InstantiationFrame own = std::move(c.Frames.back());
    c.Frames.pop_back();
    std::vector<InstantiationFrame> saved =
        std::exchange(InstantiationStack, std::move(c.Frames));
    const std::string savedName = Diags.getSourceName();
    const std::vector<std::string> *savedLines = Diags.getSourceLines();
    if (!own.File.empty())
      Diags.setSourceInfo(own.File, own.Lines);
    const ModuleTemplates *savedOrigin = std::exchange(CurrentOrigin, c.Origin);
    error(own.RequestLoc,
          "a buffer cannot hold a '" + typeName(c.Elem) +
              "' yet: its elements run no '__deinit__' when the buffer lets "
              "them go; hold each in a 'mem::Box<" +
              adviceName(typeName(c.Elem)) + ">'");
    CurrentOrigin = savedOrigin;
    if (!own.File.empty())
      Diags.setSourceInfo(savedName, savedLines);
    InstantiationStack = std::move(saved);
    ok = false;
  }
  return ok;
}

bool Sema::checkPendingInstantiations() {
  bool ok = true;
  // Made only for those whose bounds failed: a check made at the request
  // would not have made it either (KF-6).  Held until every body has been
  // checked, as one may still ask for it (`Inner<Foo>` in the body of a
  // `use<int>` queued after it), and then checked with them.
  std::vector<PendingInstantiation> held;
  for (;;) {
    if (!checkPendingInstantiationBodies(held))
      ok = false;
    auto freed = std::stable_partition(held.begin(), held.end(),
                                       [&](const PendingInstantiation &p) {
                                         return madeOnlyForFailedBounds(p.Name);
                                       });
    if (freed == held.end())
      break;
    PendingInstantiations.assign(std::make_move_iterator(freed),
                                 std::make_move_iterator(held.end()));
    held.erase(freed, held.end());
  }
  SuppressedFollowOns += held.size();
  return ok;
}

bool Sema::checkPendingInstantiationBodies(
    std::vector<PendingInstantiation> &held) {
  bool ok = true;
  // A body may request further instantiations, which append to the list, so
  // index (not iterate) and copy the entry (the vector may reallocate).
  for (size_t i = 0; i < PendingInstantiations.size(); ++i) {
    // What a trait requires of a method of the instances made so far whose
    // result is inferred, before their bodies are (#480).
    if (!checkPendingInferredChecks(false))
      ok = false;
    PendingInstantiation p = PendingInstantiations[i];
    // Its bounds or a block failed (reported): its bodies would only repeat
    // that.
    if (FailedBoundInstances.count(p.Name) || DroppedInstances.count(p.Name))
      continue;
    if (madeOnlyForFailedBounds(p.Name)) {
      held.push_back(std::move(p));
      continue;
    }
    if (p.Func && p.Func->hasInferredResult()) {
      // Checked where it was first used (inferResultOf), under that use's
      // frames, which its errors note (InstanceFrames), or now.
      const size_t savedNext = std::exchange(PendingNext, i + 1);
      if (!inferResultOf(p.Func->getName(), p.RequestLoc) ||
          InferredFunctions[p.Func->getName()].State != Inference::Done)
        ok = false;
      PendingNext = savedNext;
      continue;
    }
    const size_t outer = enterPendingBody(p);
    if (const ast::Decl *d = p.Class    ? static_cast<ast::Decl *>(p.Class)
                             : p.Struct ? static_cast<ast::Decl *>(p.Struct)
                             : p.Enum   ? static_cast<ast::Decl *>(p.Enum)
                                        : static_cast<ast::Decl *>(p.Func))
      InstanceFrames[d] = InstantiationStack;
    if (p.Member)
      InstanceFrames[p.Member] = InstantiationStack;
    const StringSet *savedParams = CurrentTypeParams;
    CurrentTypeParams = &p.TypeParams;
    const size_t savedDepth = CurrentInstantiationDepth;
    CurrentInstantiationDepth = p.Depth;
    std::vector<InstantiatingTemplate> savedTemplates =
        std::exchange(InstantiatingTemplates, p.Templates);
    const size_t savedNext = std::exchange(PendingNext, i + 1);
    bool r;
    {
      OriginSource inOrigin(*this, p.Origin);
      InstanceCode instance(*this, &p.Args);
      r = p.Class    ? visitClassDecl(p.Class)
          : p.Struct ? visitStructDecl(p.Struct)
          : p.Enum   ? checkEnumMethodBodies(p.Enum)
                     : visitFuncDecl(p.Func);
    }
    PendingNext = savedNext;
    CurrentInstantiationDepth = savedDepth;
    CurrentTypeParams = savedParams;
    InstantiatingTemplates = std::move(savedTemplates);
    InstantiationStack.resize(outer);
    if (!r)
      ok = false;
  }
  PendingInstantiations.clear();
  return ok;
}

size_t Sema::enterPendingBody(const PendingInstantiation &p) {
  const size_t outer = InstantiationStack.size();
  // The frames it was requested in, and its own request, for the notes
  // alone: its Depth counts them.  Where an inferred result's instance is used
  // away from its request (one made for a field before the bodies are checked,
  // called in a body), they go above the use's frames, which the stack holds; a
  // frame both hold is there once.
  // (A method of an instance whose bodies are being checked is inferred
  // under its own request, which the stack holds too.)
  auto push = [&](const InstantiationFrame &f) {
    if (std::any_of(InstantiationStack.begin(), InstantiationStack.end(),
                    [&](const InstantiationFrame &held) {
                      return held.Name == f.Name &&
                             held.RequestLoc == f.RequestLoc &&
                             held.File == f.File;
                    }))
      return;
    InstantiationStack.push_back(f);
    InstantiationStack.back().NotesOnly = true;
  };
  for (const InstantiationFrame &f : p.Frames)
    push(f);
  push({p.Name, p.RequestLoc, p.RequestFile, p.RequestLines});
  return outer;
}

void Sema::injectInstantiations(ast::TranslationUnit *tu) {
  // A generic method's instantiations are methods of their owners, lowered
  // with them (#353): added here, once no walk of an owner's methods is in
  // progress.
  for (const MadeMethod &m : InstantiatedMethods) {
    auto named = [&](const auto &decls) {
      for (auto *d : decls)
        if (d->getName() == m.Owner) {
          d->addMethod(m.Fn);
          return true;
        }
      return false;
    };
    if (named(tu->getClassDecls()) || named(InstantiatedClassDecls) ||
        named(ForeignInstantiatedClassDecls) || named(tu->getStructDecls()) ||
        named(InstantiatedStructDecls) ||
        named(ForeignInstantiatedStructDecls) || named(tu->getEnumDecls()) ||
        named(InstantiatedEnumDecls) || named(ForeignInstantiatedEnumDecls))
      continue;
    // Its owner is another module's to emit: the method is this module's,
    // in a declaration of its own by the owner's name.
    if (named(ForeignMethodClassDecls) || named(ForeignMethodStructDecls) ||
        named(ForeignMethodEnumDecls))
      continue;
    if (ast::isa<ast::ClassType>(m.Type)) {
      ForeignMethodClassDecls.push_back(Ctx.make<ast::ClassDecl>(
          m.Fn->getLocation(), Ctx.intern(m.Owner), Ctx.intern(""),
          std::vector<ast::VarDecl *>{}, std::vector<ast::FuncDecl *>{m.Fn}));
    } else if (ast::isa<ast::EnumType>(m.Type)) {
      ForeignMethodEnumDecls.push_back(
          Ctx.make<ast::EnumDecl>(m.Fn->getLocation(), Ctx.intern(m.Owner),
                                  std::vector<const std::string *>{},
                                  std::vector<std::vector<ast::VarDecl *>>{}));
      ForeignMethodEnumDecls.back()->addMethod(m.Fn);
    } else {
      ForeignMethodStructDecls.push_back(
          Ctx.make<ast::StructDecl>(m.Fn->getLocation(), Ctx.intern(m.Owner),
                                    std::vector<ast::VarDecl *>{}));
      ForeignMethodStructDecls.back()->addMethod(m.Fn);
    }
  }
  InstantiatedMethods.clear();
  // A struct's functions are all declared before any body is emitted, and
  // a struct holds another only after it: creation order is fine.
  for (auto *sd : InstantiatedStructDecls)
    tu->addStructDecl(sd);
  InstantiatedStructDecls.clear();
  // An enum's instantiations are the module's enums (its interface exports
  // them); they have no code.
  for (auto *ed : InstantiatedEnumDecls)
    tu->addEnumDecl(ed);
  InstantiatedEnumDecls.clear();
  if (InstantiatedClassDecls.empty() && InstantiatedFuncDecls.empty())
    return;

  // The lowering emits classes in list order and resolves the functions a class
  // needs by name at the point of use: a constructor (`B()` in a method of A)
  // and a superclass's `__init__` / vtable slots (`__super__(...)`, inherited
  // methods) must already exist when the class that uses them is emitted.
  // Hand-written classes come in source order and rely on that order; the
  // instantiations have no source position, so merge them in by a post-order
  // walk over "superclass first" and "constructed class first" edges (the
  // latter recorded by Sema::visitCallExpr).  Cycles are cut arbitrarily.
  // The walk starts from the hand-written classes in source order, so a
  // program without generics keeps its list untouched (this function returns
  // early in that case) and one with generics keeps the source order except
  // where an edge requires otherwise.
  std::vector<ast::ClassDecl *> all = tu->getClassDecls();
  all.insert(all.end(), InstantiatedClassDecls.begin(),
             InstantiatedClassDecls.end());
  StringMap<ast::ClassDecl *> byName;
  for (auto *cd : all)
    byName[cd->getName()] = cd;

  std::vector<ast::ClassDecl *> ordered;
  StringSet done, visiting;
  std::function<void(ast::ClassDecl *)> place = [&](ast::ClassDecl *cd) {
    if (done.count(cd->getName()) || !visiting.insert(cd->getName()).second)
      return;
    if (cd->hasSuperClass())
      if (auto s = byName.find(cd->getSuperClassName()); s != byName.end())
        place(s->second);
    if (auto e = ConstructsEdges.find(cd->getName());
        e != ConstructsEdges.end())
      for (const auto &dep : e->second) {
        // As the call spelled it: a type of the module's own by its
        // canonical name.
        const ast::ClassType *ct = Ctx.lookupClassType(dep);
        if (auto d = byName.find(ct ? ct->getName() : dep); d != byName.end())
          place(d->second);
      }
    done.insert(cd->getName());
    ordered.push_back(cd);
  };
  for (auto *cd : all)
    place(cd);

  tu->setClassDecls(std::move(ordered));
  for (auto *fn : InstantiatedFuncDecls)
    tu->addFuncDecl(fn);
  InstantiatedClassDecls.clear();
  InstantiatedFuncDecls.clear();
}

} // namespace sema
} // namespace paykan
