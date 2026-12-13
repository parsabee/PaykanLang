// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Private helpers shared across Sema translation units.
// Not part of the public API — do not include from outside src/Sema/.

#pragma once

#include "AST.h"
#include "StringMap.h"

#include <cassert>
#include <string>
#include <vector>

/// Marks a point that must never be reached (an exhaustive switch over an
/// enum has run out of cases).  Asserts in debug builds; in release builds
/// the compiler may assume the point is unreachable.
#define PAYKAN_UNREACHABLE(msg)                                                \
  do {                                                                         \
    assert(false && (msg));                                                    \
    __builtin_unreachable();                                                   \
  } while (0)

namespace paykan {
namespace sema {
namespace detail {

/// Returns true if `stmt` always terminates with a return on every path (a
/// `while True` with no `break` out of it is left only by a return).
bool stmtAlwaysReturns(ast::Stmt *s);

/// Returns true if every path through the list of statements ends in a return.
bool blockAlwaysReturns(const std::vector<ast::Stmt *> &stmts);

/// Returns true if the arms of `ms` cover every value of its subject: a
/// wildcard arm; every variant of an enum subject; both `True` and `False`
/// for a bool subject; or, for an optional `T?` subject, a `None` arm together
/// with a type arm naming `T` itself.  Requires the subject's resolved type
/// and the arms' resolved types (i.e. the match has passed Sema), so each
/// variant arm names a distinct, valid variant and counting them suffices.
bool matchIsExhaustive(ast::MatchStmt *ms);

/// The `move`s in @p e (itself one too), in the order they are written;
/// not those in the body of a lambda in it, which moves its own variables.
std::vector<const ast::UnaryExpr *> movesIn(const ast::Expr *e);

/// Whether @p s uses the variable @p name (SemaBorrows.cpp's walk).
bool stmtMentions(const ast::Stmt *s, const std::string &name);

/// Whether @p e is a call or an `await`: what a `try` unwraps inside its
/// operand (docs/language/20-errors.md).
bool isCallish(const ast::Expr *e);

/// `a 'X'` or `an 'X'`, by the spelling's first letter.
std::string article(const std::string &spelling);

/// Whether the type annotation @p ann names one of @p params, where an
/// instance's copy puts its type arguments (ASTCloner::cloneType): a struct
/// is named, and not made of its fields.
bool namesParam(const ast::Type *ann, const StringSet &params);

} // namespace detail
} // namespace sema
} // namespace paykan
