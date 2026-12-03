// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The frontend interface: source text -> AST + diagnostics.
//
// A frontend is a lexer and parser for the Paykan language.  Everything after
// the AST (Sema, lowering, the backends) is shared, so frontends differ only
// in how they parse.  Every frontend must produce exactly the same AST for
// the same input; docs/grammar.md is the grammar they implement.
//
// Frontends are plugins (see paykan/Registry.h): a frontend library
// implements Frontend and registers a factory with PAYKAN_REGISTER_FRONTEND.
// The driver selects one with --frontend=<name>; parser::ParserDriver
// (ParserDriver.h) is the facade the rest of the compiler uses.
//
// This header is standard C++ only and must stay that way: the core never
// includes a plugin header, and plugins never depend on each other.

#pragma once

#include "AST.h"
#include "ASTContext.h"
#include "DiagEngine.h"
#include "paykan/Keywords.h"
#include "paykan/Registry.h"

#include <cstddef>
#include <iosfwd>
#include <memory>
#include <string>
#include <string_view>

namespace paykan::frontend {

/// Deepest nesting a frontend accepts (docs/grammar.md section 9): of
/// blocks (a function's or a lambda's `=>` body is one), `elif`s (each the
/// `if` of an else branch), declaration
/// bodies, parentheses, brackets, arguments, prefix operators, conditional
/// expressions, type applications, tuple and function types (a function
/// type's result and a lambda's result type are a level), and type suffixes
/// (`[]`, `[N]`, `?`, each a level around the type it wraps).  Every
/// frontend rejects deeper input with `nesting too deep (more than
/// kMaxNesting levels)`, so that pathological input can overflow neither a
/// recursive-descent parser's native stack nor the recursive passes after
/// parsing (Sema, the AST printer); the AST interchange reader counts the
/// same levels (paykan/ast/Interchange.h).
inline constexpr unsigned kMaxNesting = 512;

/// Longest chain a frontend accepts (docs/grammar.md section 9): of binary
/// operators (`1 + 1 + ...`) and of postfix suffixes (calls, field and
/// method accesses, tuple indexes and subscripts: `s.trim().trim()...`),
/// each a link over its operands.  The links are counted along every path
/// down the AST, through nested expressions too, so that however chains
/// combine the AST is no deeper than kMaxChain links plus kMaxNesting
/// levels.  Every frontend rejects a longer one with `nesting too deep (more
/// than kMaxChain levels)`, and the AST interchange reader counts the same
/// links; the passes after parsing take a chain in a loop.
inline constexpr unsigned kMaxChain = 2048;

/// Largest source file the compiler reads (docs/grammar.md section 9),
/// 256 MiB: a larger regular file is refused before it is read, and a pipe
/// or a device (`/dev/stdin`, `<(...)`, `/dev/zero`) is read only up to it,
/// with `'<file>' is too large for a source file (more than 256 MiB)`.
inline constexpr size_t kMaxSourceBytes = size_t{256} << 20;

/// The diagnostics every frontend reports for type parameters of its own on
/// a function that cannot have them (docs/grammar.md section 4).  A method
/// of an `implement` block and a `static fn` can (#353); a class body's method
/// is virtual, a constructor takes its type's, a deinitializer runs where
/// its value is destroyed, by no call, and an `implement ... for` block's
/// methods are the trait's requirements, none of which is generic.  The
/// constructor's and the deinitializer's are said wherever they are
/// declared, in a class body too (an `implement` block takes them no more).
inline constexpr std::string_view kGenericMethod =
    "a class body's method cannot have type parameters of its own: its "
    "methods are virtual, and a generic method has no vtable slot; declare "
    "it in an 'implement' block, whose methods are called directly";
inline constexpr std::string_view kGenericInit =
    "'__init__' cannot have type parameters of its own: a type's "
    "constructor takes the type's";
inline constexpr std::string_view kGenericDeinit =
    "'__deinit__' cannot have type parameters of its own: it runs when its "
    "object or value is destroyed, and no call gives it type arguments";
inline constexpr std::string_view kGenericTraitImplMethod =
    "a method of an 'implement ... for' block cannot have type parameters of "
    "its "
    "own: a trait's requirements have none";

/// The diagnostic every frontend reports for a superclass with type
/// arguments, `class Full extends Half<int>` (docs/language/13-generics.md): no
/// class extends an instantiation of a generic class.
inline constexpr std::string_view kGenericSuperclass =
    "a superclass cannot be generic: a class, generic or not, extends a "
    "class that has no type parameters";

/// Per-parse options.  A frontend ignores the ones it does not support.
struct Options {
  /// Debug traces of the parser / scanner (--trace-parser,
  /// --trace-scanner), when the frontend has them.
  bool TraceParsing = false;
  bool TraceScanning = false;
};

/// Result of parsing one source file.
struct ParseResult {
  /// The translation unit, owned by the ASTContext the parse was given.
  /// Null when the frontend could not produce one; may be non-null with
  /// errors when the frontend recovered from them.
  ast::TranslationUnit *Root = nullptr;
  /// Number of syntax errors reported.  The parse succeeded iff this is 0
  /// and Root is non-null.
  unsigned ErrorCount = 0;
};

class Frontend {
public:
  virtual ~Frontend() = default;

  /// The name the frontend is registered under ("recursive-descent", ...).
  virtual std::string_view name() const = 0;

  /// Parse @p source, the full text of @p filename, into @p ctx.
  ///
  /// @p filename is used for locations and diagnostics only; the frontend
  /// does not read the file.  Every syntax error is reported through @p diag
  /// (already carrying the file's name and lines, so diagnostics come out in
  /// the clang-style snippet format) and counted in the result.  Nothing may
  /// escape this call: a frontend built with exceptions catches them all and
  /// turns them into diagnostics.
  virtual ParseResult parse(std::string_view filename, std::string_view source,
                            ast::ASTContext &ctx, sema::DiagEngine &diag,
                            const Options &opts) = 0;

  /// Write the token stream of @p source, the full text of @p filename, to
  /// @p os, one token per line (--dump-tokens).  Every lexical error is
  /// reported through @p diag, as in parse, and the listing goes on past it;
  /// the driver fails the dump when @p diag counted an error.  Returns false
  /// when the frontend does not support it; the default does not.
  virtual bool dumpTokens(std::string_view filename, std::string_view source,
                          std::ostream &os, sema::DiagEngine &diag) {
    (void)filename;
    (void)source;
    (void)os;
    (void)diag;
    return false;
  }
};

using Registry = plugin::Registry<Frontend>;

/// The frontend used when none is named: PAYKAN_DEFAULT_FRONTEND from the
/// build configuration.
std::string_view defaultFrontend();

} // namespace paykan::frontend

/// Registers a frontend plugin.  @p ID is an identifier unique within the
/// plugin library, @p NAME the name users select it by, @p FACTORY a
/// `std::unique_ptr<paykan::frontend::Frontend> (*)()`.  The registration
/// records PAYKAN_PLUGIN_BUILD_VERSION, the PaykanLang version of the headers
/// the plugin is compiled against, and the registry accepts the plugin only
/// if the running paykan lists that version as compatible (paykan/Registry.h).
#define PAYKAN_REGISTER_FRONTEND(ID, NAME, FACTORY)                            \
  static const ::paykan::plugin::Registration<::paykan::frontend::Frontend>    \
      paykanFrontendRegistration_##ID(                                         \
          ::paykan::plugin::PluginInfo<::paykan::frontend::Frontend>{          \
              NAME, FACTORY, PAYKAN_PLUGIN_BUILD_VERSION})
