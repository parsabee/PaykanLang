// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The grammar's keywords and identifiers (docs/grammar.md section 1): what
// every frontend lexes as a keyword (paykan/Frontend.h), what the AST
// interchange reader holds a plugin's names to, and what each part of a
// module name is (ModuleName.h), so that an import can name every module.
//
// This header is standard C++ only and must stay that way, as
// paykan/Frontend.h, which includes it.

#pragma once

#include "Names.h"

#include <string_view>

namespace paykan::frontend {

/// The grammar's keywords (docs/grammar.md section 1), which no identifier
/// spells: an identifier, IDENT, is a letter or `_` followed by letters,
/// digits and `_`, and is none of these.  The AST interchange reader holds a
/// plugin's names to it (isIdentifier).
inline constexpr std::string_view kKeywords[] = {
    names::kKwImport, names::kKwAs, names::kKwClass, names::kKwStruct,
    names::kKwEnum, names::kKwMatch, names::kKwFn, names::kKwNative,
    names::kKwReturn, names::kKwIf, names::kKwThen, names::kKwElse,
    names::kKwElif, names::kKwWhile, names::kKwFor, names::kKwBreak,
    names::kKwContinue, names::kKwTrue, names::kKwFalse, names::kKwNone,
    names::kKwUnderscore, names::kKwView, names::kKwInout, names::kKwLet,
    names::kKwWeak, names::kKwStatic, names::kKwTrait, names::kKwFinal,
    // Logical operators (docs/grammar.md section 3).
    names::kKwAnd, names::kKwOr, names::kKwNot,
    // Concurrency (docs/language/19-concurrency.md).
    names::kKwMove, names::kKwAsync, names::kKwAwait, names::kKwParallel,
    names::kKwAtomic, names::kKwShared, names::kKwMutex, names::kKwLock,
    names::kKwMutable, names::kKwFuture,
    // Error results (docs/language/20-errors.md).
    names::kKwRaise, names::kKwTry};

/// Whether @p s is one of the grammar's keywords (kKeywords).
inline bool isKeyword(std::string_view s) {
  for (std::string_view k : kKeywords)
    if (s == k)
      return true;
  return false;
}

/// Whether @p s is an identifier, the grammar's IDENT (kKeywords).
inline bool isIdentifier(std::string_view s) {
  auto letter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
  };
  if (s.empty() || !letter(s[0]))
    return false;
  for (char c : s)
    if (!letter(c) && !(c >= '0' && c <= '9'))
      return false;
  return !isKeyword(s);
}

} // namespace paykan::frontend
