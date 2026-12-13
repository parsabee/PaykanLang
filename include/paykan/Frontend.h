// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// What the frontend shares with the rest of the compiler: the limits it holds
// input to, and the diagnostics it words the same way wherever it reports them.
//
// The frontend is the lexer and parser for the Paykan language
// (src/Frontends/RecursiveDescent); docs/grammar.md is the grammar it
// implements.  Everything after the AST (Sema, lowering, the backends) works
// on the AST alone.  parser::ParserDriver (ParserDriver.h) is the facade the
// rest of the compiler parses through.

#pragma once

#include "AST.h"
#include "paykan/Keywords.h"

#include <cstddef>
#include <string_view>

namespace paykan::frontend {

/// Deepest nesting the parser accepts (docs/grammar.md section 9): of
/// blocks (a function's or a lambda's `=>` body is one), `elif`s (each the
/// `if` of an else branch), declaration
/// bodies, parentheses, brackets, arguments, prefix operators, conditional
/// expressions, type applications, tuple and function types (a function
/// type's result and a lambda's result type are a level), and type suffixes
/// (`[]`, `[N]`, `?`, each a level around the type it wraps).  Deeper input
/// is rejected with `nesting too deep (more than kMaxNesting levels)`, so
/// that pathological input can overflow neither the parser's native stack
/// nor the recursive passes after parsing (Sema, the AST printer); the AST
/// interchange reader counts the same levels (paykan/ast/Interchange.h).
inline constexpr unsigned kMaxNesting = 512;

/// Longest chain the parser accepts (docs/grammar.md section 9): of binary
/// operators (`1 + 1 + ...`) and of postfix suffixes (calls, field and
/// method accesses, tuple indexes and subscripts: `s.trim().trim()...`),
/// each a link over its operands.  The links are counted along every path
/// down the AST, through nested expressions too, so that however chains
/// combine the AST is no deeper than kMaxChain links plus kMaxNesting
/// levels.  A longer one is rejected with `nesting too deep (more than
/// kMaxChain levels)`, and the AST interchange reader counts the same
/// links; the passes after parsing take a chain in a loop.
inline constexpr unsigned kMaxChain = 2048;

/// Largest source file the compiler reads (docs/grammar.md section 9),
/// 256 MiB: a larger regular file is refused before it is read, and a pipe
/// or a device (`/dev/stdin`, `<(...)`, `/dev/zero`) is read only up to it,
/// with `'<file>' is too large for a source file (more than 256 MiB)`.
inline constexpr size_t kMaxSourceBytes = size_t{256} << 20;

/// The diagnostics for type parameters of its own on a function that cannot
/// have them (docs/grammar.md section 4).  A method
/// of an `impl` block and a `static fn` can (#353); a class body's method
/// is virtual, a constructor takes its type's, a deinitializer runs where
/// its value is destroyed, by no call, and an `impl ... for` block's
/// methods are the trait's requirements, none of which is generic.  The
/// constructor's and the deinitializer's are said wherever they are
/// declared, in a class body too (an `impl` block takes them no more).
inline constexpr std::string_view kGenericMethod =
    "a class body's method cannot have type parameters of its own: its "
    "methods are virtual, and a generic method has no vtable slot; declare "
    "it in an 'impl' block, whose methods are called directly";
inline constexpr std::string_view kGenericInit =
    "'__init__' cannot have type parameters of its own: a type's "
    "constructor takes the type's";
inline constexpr std::string_view kGenericDeinit =
    "'__deinit__' cannot have type parameters of its own: it runs when its "
    "object or value is destroyed, and no call gives it type arguments";
inline constexpr std::string_view kGenericTraitImplMethod =
    "a method of an 'impl ... for' block cannot have type parameters of its "
    "own: a trait's requirements have none";

/// The diagnostic for a superclass with type arguments,
/// `class Full extn Half<int>` (docs/language/13-generics.md): no
/// class extends an instantiation of a generic class.
inline constexpr std::string_view kGenericSuperclass =
    "a superclass cannot be generic: a class, generic or not, extends a "
    "class that has no type parameters";

} // namespace paykan::frontend
