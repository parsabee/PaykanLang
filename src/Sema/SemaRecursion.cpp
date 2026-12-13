// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Endless recursion (docs/language/03-functions.md, "Recursion"): a function
// whose every path reaches a call to itself, or to another function whose
// every path reaches a call back, never returns.  Nothing it is given can
// stop it: it recurses until the stack runs out, or, where the backend turns
// the call into a jump, runs forever.  Taken once every body and
// instantiation is checked, over the calls each body always makes.

#include "Sema.h"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace paykan {
namespace sema {

namespace {

/// A call a body always makes: the callee as a call names it, and where.
struct Always {
  std::string Name;
  ast::SourceLocation Loc;
};

/// The calls on every path from a body's entry.  The walk follows what runs
/// in order -- a statement after a statement, a call's arguments (evaluated
/// before the call), an operand -- and stops where the program may go
/// another way: an `if`, a `match`, a loop (whose body may run no time), a
/// `lock`, a `raise` or a `return` that leaves first.  It never enters a
/// lambda, whose body runs where the lambda is called, not here.  So every
/// call it collects is one the function makes whenever it is called, and a
/// call it misses is only a chance missed.
class AlwaysCalls {
public:
  explicit AlwaysCalls(std::vector<Always> &out) : Out(out) {}

  void block(const ast::CompoundStmt *body) {
    if (body)
      stmts(body->getStatements());
  }

private:
  /// @p ss in order, up to the first that may not reach the next.
  void stmts(const std::vector<ast::Stmt *> &ss) {
    for (const ast::Stmt *s : ss)
      if (!stmt(s))
        return;
  }

  /// Whether the statement after @p s is reached too.
  bool stmt(const ast::Stmt *s) {
    if (!s)
      return false;
    switch (s->getKind()) {
    case ast::ASTNode::NK_CompoundStmt:
      stmts(ast::cast<ast::CompoundStmt>(s)->getStatements());
      return true;
    case ast::ASTNode::NK_DeclStmt: {
      const auto *ds = ast::cast<ast::DeclStmt>(s);
      if (const auto *vd = ast::dyn_cast<ast::VarDecl>(ds->getDecl()))
        expr(vd->getInitExpr());
      return true;
    }
    case ast::ASTNode::NK_ExprStmt:
      expr(ast::cast<ast::ExprStmt>(s)->getExpr());
      return true;
    case ast::ASTNode::NK_AssignStmt:
      expr(ast::cast<ast::AssignStmt>(s)->getValue());
      return true;
    case ast::ASTNode::NK_MemberAssignStmt: {
      const auto *ms = ast::cast<ast::MemberAssignStmt>(s);
      expr(ms->getReceiver());
      expr(ms->getValue());
      return true;
    }
    case ast::ASTNode::NK_SubscriptAssignStmt: {
      const auto *ss = ast::cast<ast::SubscriptAssignStmt>(s);
      expr(ss->getArray());
      expr(ss->getIndex());
      expr(ss->getValue());
      return true;
    }
    case ast::ASTNode::NK_DestructureStmt:
      expr(ast::cast<ast::DestructureStmt>(s)->getValue());
      return true;
    // The last statement on its path: its own expression runs, nothing after
    // it does.
    case ast::ASTNode::NK_ReturnStmt:
      expr(ast::cast<ast::ReturnStmt>(s)->getReturnValue());
      return false;
    case ast::ASTNode::NK_RaiseStmt:
      expr(ast::cast<ast::RaiseStmt>(s)->getError());
      return false;
    // A branch: what it tests runs, what it chooses may not.
    case ast::ASTNode::NK_IfStmt:
      expr(ast::cast<ast::IfStmt>(s)->getCondition());
      return false;
    case ast::ASTNode::NK_WhileStmt:
      expr(ast::cast<ast::WhileStmt>(s)->getCondition());
      return false;
    case ast::ASTNode::NK_MatchStmt:
      expr(ast::cast<ast::MatchStmt>(s)->getSubject());
      return false;
    case ast::ASTNode::NK_ForStmt: {
      const auto *fs = ast::cast<ast::ForStmt>(s);
      expr(fs->getStart());
      expr(fs->getEnd());
      return false;
    }
    case ast::ASTNode::NK_LockStmt:
      expr(ast::cast<ast::LockStmt>(s)->getCell());
      return false;
    default: // break, continue, anything added later
      return false;
    }
  }

  void expr(const ast::Expr *e) {
    if (!e)
      return;
    switch (e->getKind()) {
    case ast::ASTNode::NK_CallExpr: {
      const auto *ce = ast::cast<ast::CallExpr>(e);
      exprs(ce->getArguments());
      // A variant made with its fields and a call through a function value
      // call no function of a name.
      if (!ce->getVariantEnum() && !ce->calleeIsValue())
        Out.push_back({ce->getCalleeName(), ce->getLocation()});
      return;
    }
    case ast::ASTNode::NK_MethodCallExpr: {
      const auto *mc = ast::cast<ast::MethodCallExpr>(e);
      expr(mc->getReceiver());
      exprs(mc->getArguments());
      return; // the method itself: a call of one may be overridden
    }
    case ast::ASTNode::NK_CallValueExpr: {
      const auto *cv = ast::cast<ast::CallValueExpr>(e);
      expr(cv->getCallee());
      exprs(cv->getArguments());
      return;
    }
    case ast::ASTNode::NK_BinaryExpr: {
      const auto *be = ast::cast<ast::BinaryExpr>(e);
      expr(be->getLHS());
      // `and` and `or` run their right side only for some left value.
      if (be->getOpcode() != ast::BinaryOpcode::And &&
          be->getOpcode() != ast::BinaryOpcode::Or)
        expr(be->getRHS());
      return;
    }
    case ast::ASTNode::NK_UnaryExpr:
      expr(ast::cast<ast::UnaryExpr>(e)->getOperand());
      return;
    case ast::ASTNode::NK_TernaryExpr:
      // `if c then a else b`: one side runs, and which is the value's.
      expr(ast::cast<ast::TernaryExpr>(e)->getCondition());
      return;
    case ast::ASTNode::NK_MemberAccessExpr:
      expr(ast::cast<ast::MemberAccessExpr>(e)->getReceiver());
      return;
    case ast::ASTNode::NK_SubscriptExpr: {
      const auto *se = ast::cast<ast::SubscriptExpr>(e);
      expr(se->getArray());
      expr(se->getIndex());
      return;
    }
    case ast::ASTNode::NK_TupleIndexExpr:
      expr(ast::cast<ast::TupleIndexExpr>(e)->getTuple());
      return;
    case ast::ASTNode::NK_TupleLiteralExpr:
      exprs(ast::cast<ast::TupleLiteralExpr>(e)->getElements());
      return;
    case ast::ASTNode::NK_ArrayLiteralExpr: {
      // `[v; n]` holds the one element `v`, with `n` at least one, so it
      // is evaluated either way.
      exprs(ast::cast<ast::ArrayLiteralExpr>(e)->getElements());
      return;
    }
    case ast::ASTNode::NK_EnumValueExpr:
      return;
    case ast::ASTNode::NK_TryExpr:
      expr(ast::cast<ast::TryExpr>(e)->getOperand());
      return;
    default: // the literals, an identifier, a lambda
      return;
    }
  }

  void exprs(const std::vector<ast::Expr *> &es) {
    for (const ast::Expr *e : es)
      expr(e);
  }

  std::vector<Always> &Out;
};

} // namespace

bool Sema::checkEndlessRecursion(ast::TranslationUnit *tu) {
  // The module's own functions with a body, by the key a call names them
  // with: its instantiations are among them (injectInstantiations), so a
  // generic that recurses at one type argument is one of these.  An `async
  // fn` is left out: a call of one starts a task and returns.
  struct Node {
    const ast::FuncDecl *Fn;
    std::vector<Always> Calls;
  };
  std::vector<Node> nodes;
  std::unordered_map<std::string, size_t> byName;
  for (const ast::FuncDecl *fn : tu->getFuncDecls()) {
    if (fn->isNative() || fn->isAsync() || !fn->getBody())
      continue;
    const std::string key = functionKey(fn->getName());
    if (const FunctionSig *sig = lookupFunction(key);
        sig && (sig->Imported || sig->Async))
      continue;
    if (byName.try_emplace(key, nodes.size()).second)
      nodes.push_back({fn, {}});
  }
  for (Node &n : nodes)
    AlwaysCalls(n.Calls).block(n.Fn->getBody());

  // A cycle in those calls: every step is a call its function makes whenever
  // it runs, so none of them returns.  Depth first from each function in
  // declaration order, which is the order the errors come in; a worklist,
  // not recursion, so that a long chain of calls is no deeper here than a
  // short one.
  enum class Mark : uint8_t { New, OnPath, Done };
  std::vector<Mark> mark(nodes.size(), Mark::New);
  /// The calls from the function entered at each level, and how many of them
  /// are taken.
  struct Frame {
    size_t Fn;
    size_t Next = 0;
    const Always *Call = nullptr; ///< the call that entered Fn
  };
  std::vector<Frame> path;
  std::unordered_set<const void *> reported; // one error per call site
  bool ok = true;

  // An instantiation by its own name (`loop<int>`), which is the function
  // that recurses.
  auto shown = [&](size_t i) { return displayName(nodes[i].Fn->getName()); };
  // The cycle the call at the top of the path closes, back to @p at: "'a'
  // never returns: it always calls 'b', which always calls 'a'".
  auto report = [&](size_t at, const Always &closing) {
    size_t from = path.size();
    while (from > 0 && path[from - 1].Fn != at)
      --from;
    if (from == 0)
      return; // not on the path: nothing closes
    --from;   // path[from] is the function the cycle is reported for
    if (!reported.insert(&closing).second)
      return;
    const size_t links = path.size() - from;
    std::string text = "'" + shown(at) + "' never returns: it always calls ";
    if (links == 1) {
      text += "itself (give it a path that returns without the call)";
    } else {
      for (size_t k = from + 1; k < path.size(); ++k)
        text += (k == from + 1 ? "'" : "', which always calls '") +
                shown(path[k].Fn);
      text += "', which always calls '" + shown(at) +
              "' (give one of them a path that returns without the call)";
    }
    // At the call the cycle's own function makes, with the rest noted.
    error(links == 1 ? closing.Loc : path[from + 1].Call->Loc, text);
    for (size_t k = from + 2; k < path.size(); ++k)
      note(path[k].Call->Loc, "'" + shown(path[k - 1].Fn) + "' always calls '" +
                                  shown(path[k].Fn) + "' here");
    if (links > 1)
      note(closing.Loc, "'" + shown(path.back().Fn) + "' always calls '" +
                            shown(at) + "' here");
    ok = false;
  };

  for (size_t root = 0; root < nodes.size(); ++root) {
    if (mark[root] != Mark::New)
      continue;
    mark[root] = Mark::OnPath;
    path.push_back({root});
    while (!path.empty()) {
      Frame &f = path.back();
      const std::vector<Always> &calls = nodes[f.Fn].Calls;
      if (f.Next == calls.size()) {
        mark[f.Fn] = Mark::Done;
        path.pop_back();
        continue;
      }
      const Always &call = calls[f.Next++];
      auto it = byName.find(functionKey(call.Name));
      if (it == byName.end())
        continue;
      const size_t next = it->second;
      if (mark[next] == Mark::OnPath) {
        report(next, call);
      } else if (mark[next] == Mark::New) {
        mark[next] = Mark::OnPath;
        path.push_back({next, 0, &call});
      }
    }
  }
  return ok;
}

} // namespace sema
} // namespace paykan
