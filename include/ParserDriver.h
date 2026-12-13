// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parses one source file.

#pragma once

#include "AST.h"
#include "ASTContext.h"
#include "DiagEngine.h"

#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

namespace paykan::parser {

/// The facade through which the driver, Sema (for imports) and the tests
/// parse a file.  It owns the AST arena, reads the file, wires the
/// diagnostics, and hands the text to the frontend
/// (paykan/frontends/RecursiveDescent.h).
class ParserDriver {
public:
  ParserDriver();
  ~ParserDriver();

  // Non-copyable, non-movable (owns the AST arena).
  ParserDriver(const ParserDriver &) = delete;
  ParserDriver &operator=(const ParserDriver &) = delete;

  /// Parse a source file.  Returns 0 on success, non-zero on failure.
  int parseFile(const std::string &filename);

  /// Root of the parsed AST (owned by the internal ASTContext).
  ast::TranslationUnit *getRoot();

  /// The ASTContext that owns all AST nodes.
  ast::ASTContext &getASTContext();

  /// Number of syntax errors encountered during the last parse.
  unsigned getErrorCount() const;

  /// Absolute/relative filename of the last parsed source.
  const std::string &getCurrentFile() const;

  /// Source split by lines for diagnostics/snippets.
  const std::vector<std::string> &getSourceLines() const;

  /// Attach a DiagEngine so parser syntax errors are routed through it.
  /// Must be called before parseFile(); nullptr falls back to stderr.
  void setDiagEngine(sema::DiagEngine *diag);

  /// Write the token stream of @p filename to @p os (--dump-tokens).  Returns
  /// 0 on success, non-zero when the file cannot be read or the source has a
  /// lexical error (each reported through the diagnostics like parseFile, and
  /// counted in getErrorCount).
  int dumpTokens(const std::string &filename, std::ostream &os);

private:
  struct Impl;
  std::unique_ptr<Impl> PImpl;

  struct Prepared;
  bool prepare(const std::string &filename, sema::DiagEngine &diag,
               Prepared &out);
};

} // namespace paykan::parser
