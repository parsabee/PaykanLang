// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Semantic analysis: import resolution, module exports and their
// reconstruction in the importer.  A module is identified by its canonical
// name (ModuleName.h); with a resolver (paykan/modules/ModuleResolver.h) its
// exports may come from a .pkm file instead of its source.

#include "ASTClone.h"
#include "ModuleName.h"
#include "ModuleUtils.h"
#include "Names.h"
#include "ParserDriver.h"
#include "Sema.h"
#include "SemaInternal.h"
#include "paykan/ast/Interchange.h"
#include "paykan/modules/ModuleResolver.h"
#include "paykan/pkm/Format.h"
#include "paykan/pkm/Templates.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace paykan {
namespace sema {

// -- Static helpers (file-scope, not part of the Sema class)

// Types are serialised by name via the shared ast::typeName (ASTContext.cpp).
// A name it cannot express ("unknown", never registered) fails
// resolveExportedType below and is diagnosed by the caller as an unknown type
// — export reconstruction never silently substitutes Obj or void.

/// Parse one serialised type starting at @p pos in @p text, advancing @p pos
/// past it.  Grammar (the output language of ast::typeName):
///
///   type  := qual? base suffix*
///   qual  := 'mutable ' | 'shared ' | 'shared mutable ' | 'atomic '
///          | 'mutex '                         -- a part's form (#368)
///   base  := '(' type (', ' type)+ ')'        -- tuple (arity >= 2)
///          | 'atomic ' name ('[' INT ']')?    -- a cell, or one of an array
///          | name                             -- builtin / class / enum
///   suffix := '[]'                            -- slice of the type so far
///           | '[' INT ']'+                    -- fixed-size array of it
///           | '?'                             -- optional of the type so far
///   result := type ' ! ' errs | '! ' errs     -- a result (`! E`: no value)
///           | type (' | ' name)+              -- an error set's value
///   errs   := name (' | ' name)*              -- its errors
///
/// (docs/language/20-errors.md.)  A result or a set value is parenthesised
/// where a suffix follows it, `(int ! A)?`, as a function type is; its
/// members are names, in any order (the set is made canonical again).
///
/// Suffixes apply left to right, mirroring how ast::typeName spells nesting:
/// "Str?[]" is a slice of optional strings, "int[2]?" would be an optional
/// array, and "(Node?, int)[3]" an array of tuples.  A cell (`atomic int`,
/// docs/language/19-concurrency.md) holds what Sema::resolveAtomicAnnotation
/// lets it: a number, a `bool`, a `char` or an enum without payloads, or a
/// fixed array of them, whose
/// one length is the cell's own (`atomic int[4]` is one cell of four
/// elements, as the source grammar reads it).  The only suffix a cell takes
/// is '?', the optional handle a template's `T?` makes of it: Sema has no
/// array and no slice of handles.  The optional takes the suffixes of any
/// type (`atomic int?[2]`, a template's `T?[2]`).  A name runs up to the
/// next ',' or ')' at this nesting level or the next suffix.  A generic
/// instantiation's name carries its type arguments (`Pair<Str, int>`,
/// `Box<Node?>`): everything between its '<' and the matching '>' is part of
/// the name, which is registered under exactly that spelling.  Returns nullptr
/// (leaving @p pos wherever it stopped) if the text is malformed or a base
/// name is unknown in @p ctx.
/// What the name of a cell's type starts with (`atomic int`, `atomic
/// int[4]`): the word, then what it holds, a builtin type or an enum without
/// payloads.  `atomic Node` is the qualifier of a frozen object instead, and
/// `atomic atomic int[2]` is that qualifier over a cell.
static constexpr std::string_view kExportedCell = "atomic ";

/// Where the plain type name at @p pos in @p text ends: at the next ',' or
/// ')' at this nesting level, the next suffix or space, or the end; a
/// generic instantiation's type arguments (`Pair<Str, int>`) are part of
/// it.  npos when its '<' and '>' do not match.
static size_t exportedNameEnd(const std::string &text, size_t pos) {
  while (pos < text.size() && text[pos] != ',' && text[pos] != ')' &&
         text[pos] != '[' && text[pos] != '?' && text[pos] != '>' &&
         text[pos] != ' ') {
    if (text[pos] == '<') {
      // Instantiation name: skip to the matching '>' (the '>' of a function
      // type's '->' among the arguments is not one).
      int depth = 0;
      do {
        if (text[pos] == '<')
          ++depth;
        else if (text[pos] == '-' && pos + 1 < text.size() &&
                 text[pos + 1] == '>')
          ++pos;
        else if (text[pos] == '>')
          --depth;
        ++pos;
      } while (pos < text.size() && depth > 0);
      if (depth != 0)
        return std::string::npos;
      continue;
    }
    ++pos;
  }
  return pos;
}

/// Whether a cell's type is spelled at @p pos in @p text: after `atomic `,
/// a builtin type's name, or, given @p ctx, an enum's without payloads
/// (`atomic $m::Tag`); `atomic Node` is the qualifier of a frozen object.
/// @p name is set to the name of what the cell holds and @p end past it.
/// (`void` is a builtin, and no cell holds it: it is read here and refused
/// as the cell it spells.)
static bool atExportedCell(ast::ASTContext *ctx, const std::string &text,
                           size_t pos, std::string *name = nullptr,
                           size_t *end = nullptr) {
  if (text.compare(pos, kExportedCell.size(), kExportedCell) != 0)
    return false;
  const size_t start = pos + kExportedCell.size();
  const size_t stop = exportedNameEnd(text, start);
  if (stop == std::string::npos || stop == start)
    return false;
  const std::string held = text.substr(start, stop - start);
  ast::BuiltinType::Kind kind;
  const ast::Type *found = ctx ? ctx->lookupType(held) : nullptr;
  const auto *et = found ? ast::dyn_cast<ast::EnumType>(found) : nullptr;
  if (!ast::builtinKindOfName(held, kind) && !(et && !et->hasPayloads()))
    return false;
  if (name)
    *name = held;
  if (end)
    *end = stop;
  return true;
}

/// The qualifier spelled at @p pos in @p text (`shared mutable `, ...), moving
/// @p pos past it; the bare form, and @p pos unmoved, when none is.  Without
/// @p ctx, `atomic` before an enum's name reads as the qualifier (a name
/// for a message, splitExportedQualifier).
static ast::Qualifier readExportedQualifier(const std::string &text,
                                            size_t &pos,
                                            ast::ASTContext *ctx = nullptr) {
  // `@shared Node`: the qualifier a template's type argument gave a member
  // of an instance (ast::Qualifier::FromArgument, #368).
  const bool fromArgument = pos < text.size() && text[pos] == '@';
  if (fromArgument)
    ++pos;
  if (atExportedCell(ctx, text, pos)) {
    // `atomic int`: a cell, not the qualifier of a frozen object, as the
    // source reads `atomic` over a value (resolveQualifiedAnnotation).
    if (fromArgument)
      --pos;
    return {};
  }
  struct Spelled {
    const char *Prefix;
    ast::Qualifier Q;
  };
  static const Spelled kQualifiers[] = {
      {"atomic ", {ast::QualForm::Atomic, false}},
      {"shared mutable ", {ast::QualForm::Shared, true}},
      {"mutex ", {ast::QualForm::Mutex, true}},
      {"shared ", {ast::QualForm::Shared, false}},
  };
  for (const Spelled &sp : kQualifiers) {
    const std::string_view prefix(sp.Prefix);
    // A type follows the qualifier, and no type's name is empty or starts
    // with a space: `atomic ` alone, or `atomic  int`, is one name, and an
    // unknown one, reported whole.
    if (text.compare(pos, prefix.size(), prefix) == 0 &&
        pos + prefix.size() < text.size() && text[pos + prefix.size()] != ' ') {
      pos += prefix.size();
      ast::Qualifier q = sp.Q;
      q.FromArgument = fromArgument;
      return q;
    }
  }
  if (fromArgument)
    --pos; // no qualifier follows: not one
  return {};
}

/// Whether a length, `[4]`, is spelled at @p pos in @p text.
static bool atExportedLength(const std::string &text, size_t pos) {
  return pos + 1 < text.size() && text[pos] == '[' &&
         std::isdigit(static_cast<unsigned char>(text[pos + 1]));
}

/// The length spelled at @p pos in @p text (atExportedLength), moving
/// @p pos past it; 0, which no array has, when it is not one: it has no
/// `]`, a character that is no digit, or more digits than an int64_t
/// holds.
static int64_t readExportedLength(const std::string &text, size_t &pos) {
  const size_t close = text.find(']', pos);
  if (close == std::string::npos)
    return 0;
  int64_t n = 0;
  for (size_t i = pos + 1; i < close; ++i) {
    if (!std::isdigit(static_cast<unsigned char>(text[i])) ||
        n > (INT64_MAX - 9) / 10)
      return 0;
    n = n * 10 + (text[i] - '0');
  }
  pos = close + 1;
  return n;
}

/// As above, a type spelled with the qualifier written before it (#368):
/// the qualifier is the elements' of the first array suffix when it is
/// `shared` or `shared mutable` (`shared Node[4]`, four shared references, as
/// the source grammar reads it), else it is left in @p qual for the slot
/// the type fills (a tuple's element, a function type's parameter or
/// result, a type argument, or the declaration itself).
static ast::Type *parseExportedType(ast::ASTContext &ctx,
                                    const std::string &text, size_t &pos,
                                    ast::Qualifier &qual);
static ast::Type *parseExportedPlainType(ast::ASTContext &ctx,
                                         const std::string &text, size_t &pos,
                                         ast::Qualifier &qual);

/// The name of one error at @p pos in @p text, moving @p pos past it: up to
/// the next ' ', ',', ')' or '>' outside a generic instance's arguments.
static ast::Type *parseExportedMember(ast::ASTContext &ctx,
                                      const std::string &text, size_t &pos) {
  const size_t start = pos;
  int depth = 0;
  while (pos < text.size()) {
    const char c = text[pos];
    if (c == '<') {
      ++depth;
    } else if (c == '-' && pos + 1 < text.size() && text[pos + 1] == '>') {
      ++pos; // a function type's '->' closes nothing
    } else if (c == '>') {
      if (depth == 0)
        break;
      --depth;
    } else if (depth == 0 && (c == ' ' || c == ',' || c == ')')) {
      break;
    }
    ++pos;
  }
  if (pos == start || depth != 0)
    return nullptr;
  return ctx.lookupType(text.substr(start, pos - start));
}

/// The errors of a result or a set value from @p pos, after its ' ! ' or
/// its first member's ' | ', appended to @p members.
static bool parseExportedMembers(ast::ASTContext &ctx, const std::string &text,
                                 size_t &pos,
                                 std::vector<ast::Type *> &members) {
  for (;;) {
    ast::Type *m = parseExportedMember(ctx, text, pos);
    if (!m)
      return false;
    members.push_back(m);
    if (text.compare(pos, 3, " | ") != 0)
      return true;
    pos += 3;
  }
}

/// The levels parseExportedType is in on this thread, and how many it may
/// be in: a module file's names are read first with pkm::kMaxTypeNesting
/// (checkInterfaceTypes), so a name nested deeper is an unknown type, not a
/// stack that overflows.  The names of a module built from source in this
/// run are the compiler's own, as deep as its instances are: no limit.
thread_local unsigned exportedTypeDepth = 0;
thread_local unsigned exportedTypeLimit = UINT_MAX;

/// A type, then a result's or a set value's tail when one follows.
static ast::Type *parseExportedType(ast::ASTContext &ctx,
                                    const std::string &text, size_t &pos,
                                    ast::Qualifier &qual) {
  struct Level {
    Level() { ++exportedTypeDepth; }
    ~Level() { --exportedTypeDepth; }
    Level(const Level &) = delete;
    Level &operator=(const Level &) = delete;
  } level;
  if (exportedTypeDepth > exportedTypeLimit)
    return nullptr;
  // `! A | B`: a result with no value.
  if (text.compare(pos, 2, "! ") == 0) {
    pos += 2;
    qual = {};
    std::vector<ast::Type *> members;
    if (!parseExportedMembers(ctx, text, pos, members))
      return nullptr;
    return ctx.getFallibleType(ctx.getVoidTy(), std::move(members));
  }
  ast::Type *ty = parseExportedPlainType(ctx, text, pos, qual);
  if (!ty)
    return nullptr;
  if (text.compare(pos, 3, " ! ") == 0) {
    // The qualifier written before the success (`shared C ! E`) stays in
    // @p qual: the slot keeps it, over a result of the plain type, as
    // Sema::resolveFallibleAnnotation makes a written one.
    pos += 3;
    std::vector<ast::Type *> members;
    if (!parseExportedMembers(ctx, text, pos, members))
      return nullptr;
    return ctx.getFallibleType(ty, std::move(members));
  }
  if (text.compare(pos, 3, " | ") == 0 && qual.isUnique()) {
    pos += 3;
    std::vector<ast::Type *> members{ty};
    if (!parseExportedMembers(ctx, text, pos, members))
      return nullptr;
    return ctx.getErrorSetType(std::move(members));
  }
  return ty;
}

/// A type with no result tail (parseExportedType).
static ast::Type *parseExportedPlainType(ast::ASTContext &ctx,
                                         const std::string &text, size_t &pos,
                                         ast::Qualifier &qual) {
  qual = readExportedQualifier(text, pos, &ctx);
  ast::Type *ty = nullptr;
  static constexpr std::string_view kTask = "future ";
  if (text.compare(pos, kTask.size(), kTask) == 0) {
    // A future, as exportedTypeName spells one: what an `async fn` returns.
    // It covers the whole type after it, as in a program.
    pos += kTask.size();
    ast::Qualifier resultQual;
    ast::Type *result = parseExportedType(ctx, text, pos, resultQual);
    // A future owns its value: no future is of a future, or of a form.
    if (!result || ast::isa<ast::TaskType>(result) || !resultQual.isUnique())
      return nullptr;
    ty = ctx.getTaskType(result);
  } else if (std::string name; atExportedCell(&ctx, text, pos, &name, &pos)) {
    // A cell, as typeName spells one: what it holds by name, a builtin or
    // an enum without payloads, then the length of a cell of an array.
    ast::BuiltinType::Kind kind;
    ast::Type *held = nullptr;
    if (ast::builtinKindOfName(name, kind)) {
      if (kind == ast::BuiltinType::Void)
        return nullptr;
      held = ctx.getBuiltinType(kind);
    } else {
      held = ctx.lookupType(name);
    }
    if (atExportedLength(text, pos)) {
      const int64_t length = readExportedLength(text, pos);
      if (length < 1)
        return nullptr;
      held = ctx.getFixedArrayType(held, length);
    }
    ty = ctx.getAtomicType(held);
    // A handle takes no suffix but `?` (the caller finds another left); the
    // optional handle takes those of any type, below.
    if (pos >= text.size() || text[pos] != '?')
      return ty;
    ++pos;
    ty = ctx.getOptionalType(ty);
  } else if (pos < text.size() && text[pos] == '(') {
    // `(T1, T2)`, a tuple type, or `(view T1, T2) -> R`, a function type
    // (`() -> R` takes no parameter), as typeName spells them; a function
    // type in parentheses takes a suffix, `((int) -> int)?`.
    ++pos;
    std::vector<ast::Type *> elems;
    std::vector<ast::ParamMode> modes;
    std::vector<ast::Qualifier> quals;
    bool anyMode = false;
    if (pos < text.size() && text[pos] == ')') {
      ++pos;
    } else {
      for (;;) {
        ast::ParamMode mode = ast::ParamMode::Value;
        if (text.compare(pos, 5, "view ") == 0) {
          mode = ast::ParamMode::View;
          pos += 5;
        } else if (text.compare(pos, 6, "inout ") == 0) {
          mode = ast::ParamMode::Inout;
          pos += 6;
        }
        anyMode |= mode != ast::ParamMode::Value;
        ast::Qualifier q;
        ast::Type *elem = parseExportedType(ctx, text, pos, q);
        if (!elem)
          return nullptr;
        elems.push_back(elem);
        modes.push_back(mode);
        quals.push_back(q);
        if (text.compare(pos, 2, ", ") == 0) {
          pos += 2;
          continue;
        }
        if (pos < text.size() && text[pos] == ')') {
          ++pos;
          break;
        }
        return nullptr;
      }
    }
    if (text.compare(pos, 4, " -> ") == 0) {
      pos += 4;
      ast::Qualifier retQual;
      ast::Type *ret = parseExportedType(ctx, text, pos, retQual);
      if (!ret)
        return nullptr;
      ty = ctx.getFunctionType(std::move(elems), std::move(modes), ret,
                               std::move(quals), retQual);
      return ty; // a suffix needs the parentheses below
    }
    if (anyMode)
      return nullptr;
    // A result in parentheses keeps its qualifier there, the elements' of
    // the array suffix after it: `(shared Node ! E)[]` (#519).
    if (elems.size() == 1 &&
        (ast::isa<ast::FunctionType>(elems[0]) ||
         ast::isa<ast::FallibleType>(elems[0]) ||
         ast::isa<ast::ErrorSetType>(elems[0])) &&
        (quals[0].isUnique() || qual.isUnique())) {
      ty = elems[0];
      if (!quals[0].isUnique())
        qual = quals[0];
    } else if (elems.size() < 2) {
      return nullptr;
    } else {
      ty = ctx.getTupleType(std::move(elems), std::move(quals));
    }
  } else {
    const size_t start = pos;
    pos = exportedNameEnd(text, start);
    if (pos == std::string::npos) {
      pos = text.size(); // unmatched brackets run to the end
      return nullptr;
    }
    if (pos == start)
      return nullptr;
    ty = ctx.lookupType(text.substr(start, pos - start));
    if (!ty)
      return nullptr;
  }
  // The qualifier the first array suffix takes for its elements.
  auto elements = [&]() {
    if (qual.Form != ast::QualForm::Shared)
      return ast::Qualifier{};
    return std::exchange(qual, ast::Qualifier{});
  };
  for (;;) {
    // As the source: `void` takes no suffix.
    if (ty == ctx.getVoidTy() && pos < text.size() &&
        (text[pos] == '[' || text[pos] == '?'))
      return nullptr;
    if (text.compare(pos, 2, "[]") == 0) {
      pos += 2;
      ty = ctx.getSliceType(ty, elements());
    } else if (atExportedLength(text, pos)) {
      // A run of lengths, first index first, as typeName writes it: two
      // `int[3]`s are `int[2][3]`.
      std::vector<int64_t> lengths;
      while (atExportedLength(text, pos)) {
        const int64_t n = readExportedLength(text, pos);
        if (n < 1)
          return nullptr;
        lengths.push_back(n);
      }
      const ast::Qualifier elemQual = elements();
      for (auto it = lengths.rbegin(); it != lengths.rend(); ++it)
        ty = ctx.getFixedArrayType(
            ty, *it, it == lengths.rbegin() ? elemQual : ast::Qualifier{});
    } else if (pos < text.size() && text[pos] == '?') {
      // As the source: no optional of an optional.
      if (ast::isa<ast::OptionalType>(ty))
        return nullptr;
      ++pos;
      ty = ctx.getOptionalType(ty);
    } else {
      break;
    }
  }
  return ty;
}

/// Resolve a serialised type name — a builtin/class/enum name, optionally
/// wrapped in "[]" array / "?" optional markers and/or "(T1, T2)" tuple
/// parentheses, nested arbitrarily — to the canonical Type* in @p ctx.
/// Returns nullptr if any base name is unknown or the text is malformed.
/// The qualifier written before it goes in @p qual, a declaration's; with
/// none given, it is kept on the type as a template's type argument is (a
/// canonical QualifiedType, #368).
static ast::Type *resolveExportedType(ast::ASTContext &ctx,
                                      const std::string &name,
                                      ast::Qualifier *qual = nullptr) {
  size_t pos = 0;
  ast::Qualifier q;
  ast::Type *ty = parseExportedType(ctx, name, pos, q);
  if (!ty || pos != name.size())
    return nullptr;
  if (qual) {
    *qual = q;
    return ty;
  }
  return ctx.getQualifiedType(q, ty);
}

/// The name a declaration's type is exported under: its qualifier's
/// spelling, then the type's (`mutable Node?`, `shared mutable Node`), or the
/// type's alone for the bare form.  The qualifier is part of the type of a
/// parameter, a field or a result (docs/language/19-concurrency.md), so an
/// importer reads it back (splitExportedQualifier).
/// ast::typeName of @p ty, with a future spelled `future T` in the value's
/// exported spelling wherever it is: a call's result, a parameter's, a
/// function type's (`(int) -> future int`) and an optional function type's
/// too.
static std::string exportedSpelling(ast::Type *ty) {
  if (auto *tt = ast::dyn_cast<ast::TaskType>(ty))
    return "future " + exportedSpelling(tt->getInnerType());
  if (auto *fnt = ast::dyn_cast<ast::FunctionType>(ty)) {
    // typeName ends with the result's.
    const std::string whole = ast::typeName(ty);
    const std::string result = ast::typeName(fnt->getReturnType());
    return whole.substr(0, whole.size() - result.size()) +
           exportedSpelling(fnt->getReturnType());
  }
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty);
      ot && ast::isa<ast::FunctionType>(ot->getInnerType()))
    return "(" + exportedSpelling(ot->getInnerType()) + ")?";
  return ast::typeName(ty);
}

static std::string exportedTypeName(ast::Qualifier q, ast::Type *ty) {
  std::string name = exportedSpelling(ty);
  if (q.isUnique())
    return name;
  // One a type argument gave is marked, so the importer's reads it as such
  // (readExportedQualifier).
  return std::string(q.FromArgument ? "@" : "") + q.spelling() + " " + name;
}

/// The qualifier an exported type name starts with (exportedTypeName), and
/// the name of the type after it in @p rest; the bare form when it has
/// none.
static ast::Qualifier splitExportedQualifier(const std::string &name,
                                             std::string &rest) {
  size_t pos = 0;
  const ast::Qualifier q = readExportedQualifier(name, pos);
  rest = name.substr(pos);
  return q;
}

/// True for the class names every ASTContext registers at construction (Obj,
/// Str, Array, File, ...).  They are never exported: each context bootstraps
/// its own copy, so they are always present on the importing side.
static bool isBootstrapClassName(const std::string &name) {
  static const ast::ASTContext Probe;
  return Probe.lookupClassType(name) != nullptr;
}

/// The order exportModuleInfo and fromInterface hand declarations out in:
/// the module's own types first, then by name (classes: in the order of
/// declaration, which exportModuleInfo gathers them in), so reconstruction
/// (and any diagnostics it emits) is deterministic and the same for a
/// module built in process and one loaded from a file.
static void sortModuleInfo(Sema::ModuleInfo &info) {
  auto byLocalThenName = [](const auto &a, const auto &b) {
    if (a.IsLocal != b.IsLocal)
      return a.IsLocal;
    return a.Name < b.Name;
  };
  std::stable_sort(
      info.ExportedClasses.begin(), info.ExportedClasses.end(),
      [](const auto &a, const auto &b) { return a.IsLocal && !b.IsLocal; });
  std::sort(info.ExportedStructs.begin(), info.ExportedStructs.end(),
            byLocalThenName);
  std::sort(info.ExportedEnums.begin(), info.ExportedEnums.end(),
            byLocalThenName);
  std::sort(info.ExportedFunctions.begin(), info.ExportedFunctions.end(),
            [](const auto &a, const auto &b) { return a.Name < b.Name; });
  // The traits come from the Traits map, whose order is the string map's.
  std::sort(info.ExportedTraits.begin(), info.ExportedTraits.end(),
            [](const auto &a, const auto &b) { return a.Name < b.Name; });
  // The conformances come from TraitImpls, keyed by pointer: sorted, their
  // order is deterministic.
  std::sort(info.ExportedImpls.begin(), info.ExportedImpls.end(),
            [](const auto &a, const auto &b) {
              return std::tie(a.TypeName, a.Trait) <
                     std::tie(b.TypeName, b.Trait);
            });
}

// -- Failed imports and diagnostics

bool Sema::isFailedImportUse(std::string_view name) {
  // (Another module's template uses none of this file's imports.)
  if (FailedImportQualifiers.empty() || CurrentOrigin)
    return false;
  // The qualifier is everything before the last "::" of the name proper (a
  // type argument list may hold qualified names of its own).
  std::string_view base = name.substr(0, name.find('<'));
  size_t sep = base.rfind(names::kQualSep);
  if (sep == std::string_view::npos ||
      !FailedImportQualifiers.count(base.substr(0, sep)))
    return false;
  ++SuppressedFollowOns;
  return true;
}

std::string Sema::displayPath(const std::filesystem::path &path) const {
  return module_utils::displayPath(ProjectRoot, path);
}

// -- resolveModulePath

std::string Sema::resolveModulePath(const std::string &modulePath,
                                    bool isSystem, ast::SourceLocation loc) {
  std::filesystem::path file =
      module_utils::moduleFile(ProjectRoot, isSystem, modulePath);
  return checkModuleFile(file, displayPath(file),
                         module_name::canonicalImportName(modulePath, isSystem),
                         isSystem ? "system module" : "module", loc);
}

std::string Sema::checkModuleFile(const std::filesystem::path &file,
                                  const std::string &shown,
                                  const std::string &module, const char *kind,
                                  ast::SourceLocation loc) {
  std::string resolved = module_utils::realPath(file);
  if (resolved.empty()) {
    error(loc, std::string(kind) + " '" + module + "' not found (tried " +
                   DiagEngine::verbatim(shown) + ")");
    return "";
  }
  // `lib/m.pkn/` -- a directory where the module's file should be (#120).
  // (The path as it is: one may read like a name, `$x::y/m.pkn`.)
  std::error_code ec;
  if (!std::filesystem::is_regular_file(resolved, ec)) {
    error(loc, std::string(kind) + " '" + module + "': '" +
                   DiagEngine::verbatim(shown) + "' is " +
                   (std::filesystem::is_directory(resolved, ec)
                        ? "a directory"
                        : "not a regular file") +
                   ", not a source file");
    return "";
  }
  return resolved;
}

// -- Exports and their .pkm form

Sema::ModuleInfo Sema::exportModuleInfo(ast::TranslationUnit *tu,
                                        const std::string &moduleName) const {
  // The module's type registry holds (a) the classes/enums it declares,
  // (b) the ones it reached through its own imports, and (c) compiler
  // builtins.  (a) is exported
  // under the importer's qualifier.  (b) is exported WITHOUT a qualifier —
  // it must exist in the importing context so the module's signatures that
  // mention it resolve (with type identity preserved), but names are never
  // re-exported: to spell such a type the importer imports its defining
  // module.  (c) is never exported.
  ModuleInfo info;
  // Defining module of a type the module itself reached through an import
  // ("" when unknown).
  auto lookupOrigin = [&](const std::string &name) {
    auto it = ImportedTypeOrigins.find(name);
    return it == ImportedTypeOrigins.end() ? std::string() : it->second;
  };
  // What the archetype check made (an archetype `%T`, `Box<%T>`, or a
  // `List<int>` only its stand-ins asked for) is not the module's.
  auto isArchetypeName = [&](const std::string &name) {
    return ArchetypeMade.count(name) != 0 ||
           name.find(names::kArchetypePrefix) != std::string::npos;
  };
  StringSet localClasses, localEnums, localStructs;
  for (auto *cd : tu->getClassDecls())
    localClasses.insert(cd->getName());
  for (auto *ed : tu->getEnumDecls())
    localEnums.insert(ed->getName());
  for (auto *sd : tu->getStructDecls())
    localStructs.insert(sd->getName());
  auto methodInfo = [](const ast::MethodDecl *m) {
    ModuleInfo::ClassInfo::MethodInfo mi;
    // A module-private initializer is recorded as spelled, `___init__`.
    mi.Name = m->isModulePrivateInit()
                  ? std::string(names::kMethodInitModulePrivate)
                  : m->getName();
    mi.ReturnTypeName =
        exportedTypeName(m->getResultQual(), m->getReturnType());
    for (size_t i = 0; i < m->getParamTypes().size(); ++i)
      mi.ParamTypeNames.push_back(
          exportedTypeName(m->getParamQual(i), m->getParamTypes()[i]));
    mi.Flags = static_cast<uint16_t>(
        (m->isPrivate() ? ast::MethodDecl::Private : 0) |
        (m->isAtomicMethod() ? ast::MethodDecl::Atomic : 0) |
        (m->isView() ? ast::MethodDecl::View : 0) |
        (m->isImpl() ? ast::MethodDecl::Impl : 0) |
        (m->isShared() ? ast::MethodDecl::Shared : 0) |
        (m->isPure() ? ast::MethodDecl::Pure : 0) |
        (m->isParSafe() ? ast::MethodDecl::ParSafe : 0) |
        (m->isAsync() ? ast::MethodDecl::Async : 0) |
        (m->waits() ? ast::MethodDecl::Waits : 0));
    mi.Modes = m->getParamModes();
    return mi;
  };
  // The conformances of @p ty, which the CLASS, STRUCT or ENUM record @p
  // name describes, to the built-in traits an `impl` block gives.  Called from
  // the record loops, so an IMPL record always names a record of its blob,
  // and never for a builtin type (registerBuiltinTraits gave those theirs).
  auto exportImpls = [&](const ast::Type *ty, const std::string &name) {
    auto it = TraitImpls.find(ty);
    if (it == TraitImpls.end())
      return;
    for (const TraitRef &tr : it->second) {
      if (!tr.Trait->Decl)
        continue;
      const std::string &trait = tr.Trait->Decl->getName();
      if (tr.Trait->IsBuiltin) {
        // No built-in trait takes type arguments.
        if (tr.Args.empty() && names::isImplBuiltinTrait(trait))
          info.ExportedImpls.push_back({name, trait});
        continue;
      }
      // A conformance to one of the module's own traits, which travels with
      // its templates: named by the hidden qualifier the importer registers
      // the trait under (injectTemplates), the one a bound also spells.
      // Another module's trait is not the module's to export a conformance
      // to (the orphan rule), and is registered under its own qualifier.
      if (!OwnTypeQualifier.empty() && Traits.count(trait)) {
        const std::string qualified =
            OwnTypeQualifier + names::kQualSep + trait;
        // A generic trait with its arguments, spelled as an instantiation
        // (`$lib::Conv<int>`), which the importer reads back with
        // parseInstantiationName.
        info.ExportedImpls.push_back(
            {name, tr.Args.empty() ? qualified
                                   : instantiationName(qualified, tr.Args)});
      }
    }
  };
  // A class the module's code sends to another thread (CrossedClasses, its
  // own and its imports'): an importer's class derived from it is sent as
  // one, so the importer's send check is of that class too.
  auto exportCrossing = [&](const ast::ClassType *ct, const std::string &name) {
    if (CrossedClasses.count(ct))
      info.ExportedImpls.push_back({name, names::kImplCrosses});
  };
  // Its opt-outs, `!Copyable`, which an importer's checks read: in one
  // order, so an interface is the same bytes each time.
  auto exportOptOut = [&](const ast::Type *ty, const std::string &name) {
    auto it = OptOuts.find(ty);
    if (it == OptOuts.end())
      return;
    for (const char *trait :
         {names::kTraitSendable, names::kTraitCopyable, names::kTraitCloneable,
          names::kTraitEquatable, names::kTraitShowable})
      if (it->second.count(trait))
        info.ExportedImpls.push_back({name, std::string("!") + trait});
  };

  // In the order of declaration, which an importer keeps (#431).
  for (ast::ClassType *ct : Ctx.getClassesInOrder()) {
    // The registry holds each class under its canonical name and again
    // under any qualified import aliases; serialise only the class its
    // canonical name holds, so a class reached through several import
    // paths keeps one identity.
    const std::string &name = ct->getName();
    if (Ctx.lookupClassType(name) != ct)
      continue;
    if (isBootstrapClassName(name) || isArchetypeName(name))
      continue;
    ModuleInfo::ClassInfo ci;
    ci.Name = name;
    ci.IsLocal = localClasses.count(name) != 0;
    ci.Final = ct->isFinal();
    ci.OriginModule = ci.IsLocal ? moduleName : lookupOrigin(name);
    if (ct->getSuperClass()) {
      ci.SuperClassName = ct->getSuperClass()->getName();
      if (ci.SuperClassName == names::kObj)
        ci.SuperClassName = "";
    }
    for (auto &[fname, fty] : ct->getFields())
      ci.Fields.push_back({fname,
                           exportedTypeName(ct->findFieldQualifier(fname), fty),
                           ct->isWeakField(fname)});
    // __init__ and the `impl` methods have no vtable slot but are part of
    // the class's interface: a subclass in the importing module must call
    // __init__ through `__super__` with the right arguments, and importers
    // call the `impl` methods directly (addMethod files both back).
    std::vector<ast::MethodDecl *> methods = ct->getVTable();
    if (auto *init = ct->findMethod(names::kMethodInit))
      methods.push_back(init);
    // So is `__deinit__`: a subclass's `destroy` in the importing module
    // calls it.
    if (auto *deinit = ct->getDeinitMethod())
      methods.push_back(deinit);
    // (Not the instantiations of its generic methods, #353: an importer
    // makes its own from the template.)
    for (auto *m : ct->getImplMethods())
      if (m->getName().find('<') == std::string::npos)
        methods.push_back(m);
    for (auto *m : methods)
      ci.Methods.push_back(methodInfo(m));
    info.ExportedClasses.push_back(std::move(ci));
    exportImpls(ct, name);
    exportCrossing(ct, name);
    exportOptOut(ct, name);
  }

  // Struct types: fields in declaration order, then `__init__` and the
  // `impl` methods, which importers call directly (canonical entries only,
  // as for classes).
  for (auto &[name, st] : Ctx.getStructTypes()) {
    if (name != st->getName() || isArchetypeName(name))
      continue; // alias key, or the archetype check's — skip
    ModuleInfo::StructInfo si;
    si.Name = name;
    // A variant's fields are its enum's.
    const ast::EnumType *variantOf = st->getVariantEnum();
    si.IsLocal = variantOf ? localEnums.count(variantOf->getName()) != 0
                           : localStructs.count(name) != 0;
    si.OriginModule = si.IsLocal ? moduleName : lookupOrigin(name);
    for (size_t i = 0; i < st->getNumFields(); ++i)
      si.Fields.push_back(
          {st->getFieldName(i),
           exportedTypeName(st->findFieldQualifier(st->getFieldName(i)),
                            st->getElementType(i))});
    if (auto *init = st->findMethod(names::kMethodInit))
      si.Methods.push_back(methodInfo(init));
    // Its `__deinit__` is its layout's too: a value has a byte more.
    if (auto *deinit = st->getDeinitMethod())
      si.Methods.push_back(methodInfo(deinit));
    for (auto *m : st->getImplMethods())
      if (m->getName().find('<') == std::string::npos)
        si.Methods.push_back(methodInfo(m));
    info.ExportedStructs.push_back(std::move(si));
    exportImpls(st, name);
    exportOptOut(st, name);
  }

  // Enum types: name + variants in declaration order, and those with fields
  // (canonical entries only, as for classes).
  for (auto &[name, et] : Ctx.getEnumTypes()) {
    if (name != et->getName() || isArchetypeName(name))
      continue; // alias key, or the archetype check's — skip
    ModuleInfo::EnumInfo ei;
    ei.Name = name;
    ei.IsLocal = localEnums.count(name) != 0;
    ei.OriginModule = ei.IsLocal ? moduleName : lookupOrigin(name);
    for (size_t i = 0; i < et->getNumVariants(); ++i) {
      ei.Variants.push_back(*et->getVariants()[i]);
      if (et->getPayload(i))
        ei.PayloadVariants.push_back(*et->getVariants()[i]);
    }
    // Its `impl` methods (#578), as a struct's (a generic one is a
    // template, carried in the templates section).
    for (auto *m : et->getImplMethods())
      if (m->getName().find('<') == std::string::npos)
        ei.Methods.push_back(methodInfo(m));
    exportImpls(et, name);
    exportOptOut(et, name);
    info.ExportedEnums.push_back(std::move(ei));
  }

  // The traits the module declares (docs/language/15-modules.md): an
  // importer names them and may bound a template by one.  A requirement's
  // annotations are spelled as written, with `Self` and the trait's type
  // parameters by position (`#1`, `#2`, ... as ast::traitSpelling writes
  // them): nothing resolves them here, since what a requirement means is
  // each implementation's (checkTraitImpl), and the declaration an importer
  // resolves against travels whole, in the module's templates.
  for (const auto &[name, trait] : Traits) {
    // A built-in (every module has those), one whose requirements did not
    // check, or another module's, registered under its qualified name.
    if (trait.IsBuiltin || trait.Erroneous || !trait.Decl ||
        name != trait.Decl->getName())
      continue;
    std::vector<const std::string *> spelled{&Ctx.intern(names::kSelfType)};
    const auto &params = trait.Decl->getTypeParams();
    spelled.insert(spelled.end(), params.begin(), params.end());
    auto spell = [&](ast::Type *t) {
      return t ? ast::traitSpelling(Ctx, t, spelled)
               : std::string(names::kTypeVoid);
    };
    ModuleInfo::TraitInfo ti;
    // By the hidden qualifier, as the blob's classes and its conformances
    // to the trait name it: one trait program-wide, whatever a module that
    // imports it calls the qualifier.
    ti.Name = OwnTypeQualifier.empty()
                  ? name
                  : OwnTypeQualifier + names::kQualSep + name;
    for (const ast::FuncDecl *fn : trait.Decl->getMethods()) {
      ModuleInfo::ClassInfo::MethodInfo mi;
      mi.Name = fn->getName();
      mi.ReturnTypeName = spell(fn->getReturnType());
      for (const auto &p : fn->getParams())
        mi.ParamTypeNames.push_back(spell(p.ParamType));
      mi.Flags = static_cast<uint16_t>(
          (fn->isView() ? ast::MethodDecl::View : 0) |
          (fn->isAtomicMethod() ? ast::MethodDecl::Atomic : 0) |
          (fn->isShared() ? ast::MethodDecl::Shared : 0) |
          (fn->isAsync() ? ast::MethodDecl::Async : 0));
      mi.Modes = ast::paramModes(fn->getParams());
      mi.Modes.Result = fn->getResultMode();
      ti.Methods.push_back(std::move(mi));
    }
    info.ExportedTraits.push_back(std::move(ti));
  }

  // Free functions and constructors declared by the module.  Functions the
  // module itself imported were injected as builtins and are not
  // re-exported.
  for (auto &[name, sig] : FunctionTable) {
    // The constructor and `static fn`s of a type of the module's own, which
    // the module names by the type's canonical name, are its importers' by
    // the name the module writes (`Node`, `Node::make`), which they qualify
    // (`tree::Node`).
    const bool ownType = !OwnTypeQualifier.empty() &&
                         name.starts_with(OwnTypeQualifier + names::kQualSep);
    // Instantiations of other modules' templates (and their constructors)
    // are those modules'.
    if (sig.IsBuiltin ||
        (!ownType && name.starts_with(names::kHiddenQualPrefix)) ||
        ImportedTypeOrigins.count(name) || isArchetypeName(name))
      continue;
    // Nor is an instance of the module's own generic native function
    // (`copyOf<int>`) an importer's to call: the module's own calls go to C
    // directly, so its code keeps none, and every importer makes its own,
    // which crosses into C by the template's rules (instantiateFunction).
    if (sig.Native && FuncInstantiations.count(name))
      continue;
    ModuleInfo::FunctionInfo fi;
    fi.Name = ownType ? shortTypeName(name) : std::string(name);
    fi.ReturnTypeName = exportedTypeName(sig.ResultQual, sig.ReturnType);
    for (size_t i = 0; i < sig.ParamTypes.size(); ++i)
      fi.ParamTypeNames.push_back(exportedTypeName(
          i < sig.ParamQuals.size() ? sig.ParamQuals[i] : ast::Qualifier{},
          sig.ParamTypes[i]));
    fi.Modes = sig.Modes;
    fi.Native = sig.Native;
    fi.ParSafe = sig.ParSafe;
    fi.Async = sig.Async;
    fi.Waits = sig.Waits;
    info.ExportedFunctions.push_back(std::move(fi));
  }
  sortModuleInfo(info);
  return info;
}

// The IFACE records' method flags (pkm::kMethod*) are ast::MethodDecl's.
static_assert(ast::MethodDecl::Private == pkm::kMethodPrivate &&
                  ast::MethodDecl::View == pkm::kMethodView &&
                  ast::MethodDecl::Impl == pkm::kMethodImpl &&
                  ast::MethodDecl::Shared == pkm::kMethodShared &&
                  ast::MethodDecl::Pure == pkm::kMethodPure &&
                  ast::MethodDecl::ParSafe == pkm::kMethodParSafe &&
                  ast::MethodDecl::Async == pkm::kMethodAsync &&
                  ast::MethodDecl::Waits == pkm::kMethodWaits &&
                  ast::MethodDecl::Atomic == pkm::kMethodAtomic,
              "the IFACE method flag bits are ast::MethodDecl's");

// The IFACE records' parameter modes (pkm::kMode*, a byte per parameter,
// with the names) are ast::ParamMode's values.
static_assert(static_cast<uint8_t>(ast::ParamMode::Value) == pkm::kModeValue &&
                  static_cast<uint8_t>(ast::ParamMode::View) ==
                      pkm::kModeView &&
                  static_cast<uint8_t>(ast::ParamMode::Inout) ==
                      pkm::kModeInout,
              "the IFACE parameter mode bytes are ast::ParamMode's values");

static pkm::ModeRecs toModeRecs(const ast::ParamModes &modes) {
  pkm::ModeRecs out;
  for (ast::ParamMode m : modes.Modes)
    out.Modes.push_back(static_cast<uint8_t>(m));
  out.Names = modes.Names;
  out.Result = static_cast<uint8_t>(modes.Result);
  return out;
}

static ast::ParamModes fromModeRecs(const pkm::ModeRecs &recs) {
  ast::ParamModes out;
  for (uint8_t m : recs.Modes)
    out.Modes.push_back(static_cast<ast::ParamMode>(m));
  out.Names = recs.Names;
  out.Result = static_cast<ast::ParamMode>(recs.Result);
  return out;
}

pkm::Interface Sema::toInterface(const ModuleInfo &info) {
  pkm::Interface iface;
  for (auto &fi : info.ExportedFunctions)
    iface.Functions.push_back({fi.Name, fi.ReturnTypeName, fi.ParamTypeNames,
                               toModeRecs(fi.Modes), fi.Native, fi.ParSafe,
                               fi.Async, fi.Waits});
  for (auto &ci : info.ExportedClasses) {
    pkm::ClassRec cr;
    cr.Name = ci.Name;
    cr.SuperClassName = ci.SuperClassName;
    cr.IsLocal = ci.IsLocal;
    cr.Final = ci.Final;
    cr.OriginModule = ci.OriginModule;
    for (auto &f : ci.Fields)
      cr.Fields.push_back({f.FieldName, f.TypeName, f.Weak});
    for (auto &m : ci.Methods)
      cr.Methods.push_back({m.Name, m.ReturnTypeName, m.ParamTypeNames, m.Flags,
                            toModeRecs(m.Modes)});
    iface.Classes.push_back(std::move(cr));
  }
  for (auto &si : info.ExportedStructs) {
    pkm::StructRec sr;
    sr.Name = si.Name;
    sr.IsLocal = si.IsLocal;
    sr.OriginModule = si.OriginModule;
    for (auto &f : si.Fields)
      sr.Fields.push_back({f.FieldName, f.TypeName});
    for (auto &m : si.Methods)
      sr.Methods.push_back({m.Name, m.ReturnTypeName, m.ParamTypeNames, m.Flags,
                            toModeRecs(m.Modes)});
    iface.Structs.push_back(std::move(sr));
  }
  for (auto &ei : info.ExportedEnums) {
    pkm::EnumRec er;
    er.Name = ei.Name;
    er.Variants = ei.Variants;
    er.IsLocal = ei.IsLocal;
    er.OriginModule = ei.OriginModule;
    er.PayloadVariants = ei.PayloadVariants;
    for (auto &m : ei.Methods)
      er.Methods.push_back({m.Name, m.ReturnTypeName, m.ParamTypeNames, m.Flags,
                            toModeRecs(m.Modes)});
    iface.Enums.push_back(std::move(er));
  }
  for (auto &ti : info.ExportedTraits) {
    pkm::TraitRec tr;
    tr.Name = ti.Name;
    for (auto &m : ti.Methods)
      tr.Methods.push_back({m.Name, m.ReturnTypeName, m.ParamTypeNames, m.Flags,
                            toModeRecs(m.Modes)});
    iface.Traits.push_back(std::move(tr));
  }
  for (auto &ii : info.ExportedImpls)
    iface.Impls.push_back({ii.TypeName, ii.Trait});
  return iface;
}

Sema::ModuleInfo Sema::fromInterface(const pkm::Interface &iface) {
  ModuleInfo info;
  for (auto &fr : iface.Functions)
    info.ExportedFunctions.push_back(
        {fr.Name, fr.ReturnTypeName, fr.ParamTypeNames, fromModeRecs(fr.Modes),
         fr.Native, fr.ParSafe, fr.Async, fr.Waits});
  for (auto &cr : iface.Classes) {
    ModuleInfo::ClassInfo ci;
    ci.Name = cr.Name;
    ci.SuperClassName = cr.SuperClassName;
    ci.IsLocal = cr.IsLocal;
    ci.Final = cr.Final;
    ci.OriginModule = cr.OriginModule;
    for (auto &f : cr.Fields)
      ci.Fields.push_back({f.FieldName, f.TypeName, f.Weak});
    for (auto &m : cr.Methods)
      ci.Methods.push_back({m.Name, m.ReturnTypeName, m.ParamTypeNames, m.Flags,
                            fromModeRecs(m.Modes)});
    info.ExportedClasses.push_back(std::move(ci));
  }
  for (auto &sr : iface.Structs) {
    ModuleInfo::StructInfo si;
    si.Name = sr.Name;
    si.IsLocal = sr.IsLocal;
    si.OriginModule = sr.OriginModule;
    for (auto &f : sr.Fields)
      si.Fields.push_back({f.FieldName, f.TypeName});
    for (auto &m : sr.Methods)
      si.Methods.push_back({m.Name, m.ReturnTypeName, m.ParamTypeNames, m.Flags,
                            fromModeRecs(m.Modes)});
    info.ExportedStructs.push_back(std::move(si));
  }
  for (auto &er : iface.Enums) {
    ModuleInfo::EnumInfo ei;
    ei.Name = er.Name;
    ei.Variants = er.Variants;
    ei.IsLocal = er.IsLocal;
    ei.OriginModule = er.OriginModule;
    ei.PayloadVariants = er.PayloadVariants;
    for (auto &m : er.Methods)
      ei.Methods.push_back({m.Name, m.ReturnTypeName, m.ParamTypeNames, m.Flags,
                            fromModeRecs(m.Modes)});
    info.ExportedEnums.push_back(std::move(ei));
  }
  for (auto &tr : iface.Traits) {
    ModuleInfo::TraitInfo ti;
    ti.Name = tr.Name;
    for (auto &m : tr.Methods)
      ti.Methods.push_back({m.Name, m.ReturnTypeName, m.ParamTypeNames, m.Flags,
                            fromModeRecs(m.Modes)});
    info.ExportedTraits.push_back(std::move(ti));
  }
  for (auto &ir : iface.Impls)
    info.ExportedImpls.push_back({ir.TypeName, ir.Trait});
  sortModuleInfo(info);
  return info;
}

Status Sema::checkInterfaceTypes(const pkm::Interface &iface) {
  const unsigned outerLimit =
      std::exchange(exportedTypeLimit, pkm::kMaxTypeNesting);
  struct Restore {
    unsigned Limit;
    ~Restore() { exportedTypeLimit = Limit; }
  } restore{outerLimit};
  // The types an importer reconstructs, by name, before it resolves a
  // signature (injectModule): every type an export names is a builtin or
  // one the interface describes.  A builtin's name or a record's (an
  // instantiation's too) is looked up as it is; only a type built of others
  // (`T[]`, `T?`, a tuple, a function type, a cell) is parsed, each once, in
  // a context that knows the interface's types, made for the first one (most
  // interfaces have none).  A module's interface spells its imports' types
  // again and again, and a diagnostic's text is made only for the one that
  // does not resolve.
  std::vector<std::string_view> described;
  described.reserve(iface.Classes.size() + iface.Structs.size() +
                    iface.Enums.size());
  for (const pkm::ClassRec &c : iface.Classes)
    described.push_back(c.Name);
  for (const pkm::StructRec &st : iface.Structs)
    described.push_back(st.Name);
  for (const pkm::EnumRec &e : iface.Enums)
    described.push_back(e.Name);
  std::sort(described.begin(), described.end());
  std::optional<ast::ASTContext> types;
  auto context = [&]() -> ast::ASTContext & {
    if (types)
      return *types;
    ast::ASTContext &ctx = types.emplace();
    for (const pkm::EnumRec &e : iface.Enums)
      ctx.registerEnumType(e.Name, ast::SourceLocation());
    for (const pkm::StructRec &st : iface.Structs)
      ctx.registerStructType(st.Name, ast::SourceLocation());
    // A tagged union's variants with fields, so `atomic Shape` reads as
    // the qualifier it is, not a cell (atExportedCell).
    for (const pkm::EnumRec &e : iface.Enums) {
      ast::EnumType *et = ctx.lookupEnumType(e.Name);
      if (!et || e.PayloadVariants.empty())
        continue;
      for (const std::string &v : e.Variants)
        et->addVariant(ctx.intern(v));
      for (const std::string &v : e.PayloadVariants)
        if (const int64_t i = et->findVariant(v); i >= 0)
          if (ast::StructType *st =
                  ctx.lookupStructType(names::variantStructName(e.Name, v)))
            et->setPayload(static_cast<size_t>(i), st);
    }
    // Superclass first (modules::checkInterface found each one described,
    // its ancestors ending at the root).
    std::vector<const pkm::ClassRec *> pending;
    pending.reserve(iface.Classes.size());
    for (const pkm::ClassRec &c : iface.Classes)
      pending.push_back(&c);
    for (bool progress = true; progress && !pending.empty();) {
      progress = false;
      for (auto it = pending.begin(); it != pending.end();) {
        ast::ClassType *super =
            (*it)->SuperClassName.empty()
                ? ctx.getObjTy()
                : ctx.lookupClassType((*it)->SuperClassName);
        if (!super) {
          ++it;
          continue;
        }
        ctx.preRegisterClassType((*it)->Name, super)->setFinal((*it)->Final);
        it = pending.erase(it);
        progress = true;
      }
    }
    return ctx;
  };
  // The composite types already resolved.  It owns its names: the name
  // checked is the record's with its qualifier taken off, a local.
  std::unordered_set<std::string> composite;
  auto unknown = [&](const std::string &qualified) {
    std::string type;
    splitExportedQualifier(qualified, type);
    ast::BuiltinType::Kind kind;
    if (std::binary_search(described.begin(), described.end(),
                           std::string_view(type)) ||
        ast::builtinKindOfName(type, kind) || type == names::kObj ||
        type == names::kString)
      return false;
    if (type.find_first_of("[?(!|") == std::string::npos &&
        type.rfind("future ", 0) != 0 && !type.starts_with(kExportedCell))
      return true;
    if (composite.count(type))
      return false;
    if (!resolveExportedType(context(), type))
      return true;
    composite.insert(std::move(type));
    return false;
  };
  // Why qualifier @p q may not be written on @p ty, a part of @p kind, or
  // on one of its own parts; empty when the source writes them so.  A type
  // argument's qualifier (`@shared Node`) is one a type argument may take.
  auto misqualified = [](auto &self, ast::Qualifier q, ast::Type *ty,
                         PartKind kind) -> std::string {
    std::string why = partQualifierRefusal(q, kind);
    if (why.empty() && q.FromArgument)
      why = partQualifierRefusal(q, PartKind::TypeArgument);
    if (!why.empty())
      return why;
    if (auto *tt = ast::dyn_cast<ast::TaskType>(ty)) {
      // A future owns its value: no form is written over it.
      if (!q.isUnique())
        return qualifierRefusal(q, tt);
      if (why = futureValueRefusal({}, tt->getInnerType()); !why.empty())
        return why;
      return self(self, ast::Qualifier{}, tt->getInnerType(), PartKind::Whole);
    }
    if (why = qualifierRefusal(q, ty); !why.empty())
      return why;
    if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
      return self(self, {}, ot->getInnerType(), PartKind::Whole);
    if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty))
      return self(self, {}, ft->getSuccessType(), PartKind::Whole);
    if (auto *st = ast::dyn_cast<ast::SliceType>(ty))
      return self(self, st->getElemQual(), st->getElementType(),
                  PartKind::ArrayElement);
    if (auto *at = ast::dyn_cast<ast::FixedArrayType>(ty))
      return self(self, at->getElemQual(), at->getElementType(),
                  PartKind::ArrayElement);
    if (auto *fnt = ast::dyn_cast<ast::FunctionType>(ty)) {
      for (size_t i = 0; i < fnt->getNumParams(); ++i)
        if (why = self(self, fnt->getParamQual(i), fnt->getParamType(i),
                       PartKind::FunctionPart);
            !why.empty())
          return why;
      return self(self, fnt->getResultQual(), fnt->getReturnType(),
                  PartKind::FunctionPart);
    }
    if (auto *tt = ast::dyn_cast<ast::TupleType>(ty);
        tt && !ast::isa<ast::StructType>(ty))
      for (size_t i = 0; i < tt->getArity(); ++i)
        if (why = self(self, tt->getElemQual(i), tt->getElementType(i),
                       PartKind::TupleElement);
            !why.empty())
          return why;
    return why;
  };
  // The qualified names already found written as the source writes them.
  std::unordered_set<std::string> qualified;
  // What is wrong with the type named @p name, for a message after what
  // has it: it is unknown, or a qualifier is where the source takes none
  // (#419); empty when nothing is.
  auto fault = [&](const std::string &name) -> std::string {
    std::string unknownType = "has unknown type '" + name + "'";
    static constexpr std::string_view kFuture = "future ";
    if (name.starts_with(kFuture)) {
      // A future's value is written unique: the reader keeps no form over
      // it, so a form written there is refused here, as the source refuses
      // it.
      ast::Qualifier q;
      if (ast::Type *ty =
              resolveExportedType(context(), name.substr(kFuture.size()), &q);
          ty && !q.isUnique()) {
        std::string why = misqualified(misqualified, q, ty, PartKind::Whole);
        if (why.empty())
          why = futureValueRefusal(q, ty);
        return "is '" + name + "': " + why;
      }
    }
    if (unknown(name))
      return unknownType;
    if (name.find('@') == std::string::npos &&
        name.find("shared ") == std::string::npos &&
        name.find("mutex ") == std::string::npos &&
        name.find("atomic ") == std::string::npos)
      return {};
    if (qualified.count(name))
      return {};
    ast::Qualifier q;
    ast::Type *ty = resolveExportedType(context(), name, &q);
    if (!ty)
      return unknownType;
    if (std::string why = misqualified(misqualified, q, ty, PartKind::Whole);
        !why.empty())
      return "is '" + name + "': " + why;
    qualified.insert(name);
    return {};
  };
  auto signature = [&](const auto &decl, const std::string &ret,
                       const std::vector<std::string> &params) {
    if (std::string why = fault(ret); !why.empty())
      return Status::error("return type of " + decl() + " " + why);
    for (size_t i = 0; i < params.size(); ++i) {
      const std::string why =
          params[i] == names::kTypeVoid ? "is void" : fault(params[i]);
      if (!why.empty()) {
        std::string what = "parameter " + std::to_string(i + 1) + " of ";
        what += decl();
        what += " " + why;
        return Status::error(what);
      }
    }
    return Status::ok();
  };
  auto members = [&](const char *kind, const std::string &owner,
                     const std::vector<pkm::ClassRec::Field> &fields,
                     const std::vector<pkm::ClassRec::Method> &methods) {
    for (const pkm::ClassRec::Field &f : fields)
      if (std::string why = fault(f.TypeName); !why.empty()) {
        std::string what = "field '" + f.FieldName + "' of ";
        what += kind;
        what += " '" + owner + "' ";
        what += why;
        return Status::error(what);
      }
    for (const pkm::ClassRec::Method &m : methods)
      if (Status s =
              signature([&] { return "method '" + owner + "." + m.Name + "'"; },
                        m.ReturnTypeName, m.ParamTypeNames);
          !s)
        return s;
    return Status::ok();
  };
  // A record of another module's type is that module's record
  // (ModuleResolver::checkImportedTypes), whose types were checked with it;
  // but for an instantiation that module may not describe.
  auto checked = [](const auto &record) {
    return !record.IsLocal && !record.OriginModule.empty() &&
           record.Name.find('<') == std::string::npos;
  };
  for (const pkm::ClassRec &c : iface.Classes)
    if (Status s = checked(c) ? Status::ok()
                              : members("class", c.Name, c.Fields, c.Methods);
        !s)
      return s;
  for (const pkm::StructRec &st : iface.Structs)
    if (Status s = checked(st)
                       ? Status::ok()
                       : members("struct", st.Name, st.Fields, st.Methods);
        !s)
      return s;
  for (const pkm::FuncRec &f : iface.Functions)
    if (Status s = signature([&] { return "function '" + f.Name + "'"; },
                             f.ReturnTypeName, f.ParamTypeNames);
        !s)
      return s;
  return Status::ok();
}

StatusOr<std::shared_ptr<void>>
Sema::readImport(const pkm::Interface &iface,
                 std::span<const uint8_t> templates,
                 const std::string &canonical) {
  if (Status s = checkInterfaceTypes(iface); !s)
    return Status::error("has a bad IFACE section: " +
                         names::withoutHiddenPrefixes(s.message()));
  if (templates.empty())
    return std::shared_ptr<void>();
  auto decoded = decodeTemplates(templates, canonical);
  if (!decoded)
    return Status::error("has a bad TMPL section: " +
                         decoded.status().message());
  return std::shared_ptr<void>(std::move(*decoded));
}

std::string Sema::instanceWithoutTemplate(const pkm::Interface &iface,
                                          const ModuleInfo &info,
                                          const std::string &canonical,
                                          ast::SourceLocation loc) {
  // The templates of each module a record is of: this one's, or those of
  // one resolved before it (ModuleResolver::checkImportedTypes found each
  // a dependency).
  std::unordered_map<std::string, const ModuleTemplates *> loaded;
  auto templatesOf = [&](const std::string &origin) -> const ModuleTemplates * {
    if (origin == canonical)
      return info.Templates.get();
    auto [it, fresh] = loaded.try_emplace(origin, nullptr);
    if (!fresh)
      return it->second;
    const bool system = origin.starts_with(names::kQualSep);
    LocatedModule located;
    if (const ModuleInfo *used =
            locateModule(origin, system, system ? origin.substr(2) : origin,
                         loc, located)
                ? loadModule(origin, located, loc, /*importedHere=*/false)
                : nullptr)
      it->second = used->Templates.get();
    return it->second;
  };
  auto check = [&](const char *kind, const auto &records,
                   auto declsOf) -> std::string {
    for (const auto &r : records) {
      // (A variant's struct of an instance enum is its enum's.)
      const std::vector<std::string_view> args = names::instanceArgs(r.Name);
      if (args.empty())
        continue;
      // Named under its module's qualifier (modules::checkInterface).
      const std::string &origin =
          r.IsLocal || r.OriginModule.empty() ? canonical : r.OriginModule;
      const std::string head = hiddenQualifier(origin) + names::kQualSep;
      const std::string_view name =
          r.Name.starts_with(head)
              ? std::string_view(r.Name).substr(head.size(),
                                                r.Name.find('<') - head.size())
              : std::string_view();
      const ModuleTemplates *mt = name.empty() ? nullptr : templatesOf(origin);
      if (mt && std::any_of(declsOf(*mt).begin(), declsOf(*mt).end(),
                            [&](const auto *d) {
                              return d->getName() == name &&
                                     d->getTypeParams().size() == args.size();
                            }))
        continue;
      return "has an IFACE section that does not match module '" + origin +
             "': its " + kind + " '" + names::withoutHiddenPrefixes(r.Name) +
             "' is no instance of that module's templates";
    }
    return "";
  };
  std::string why = check(
      "class", iface.Classes,
      [](const ModuleTemplates &mt) -> const auto & { return mt.Classes; });
  if (why.empty())
    why = check(
        "struct", iface.Structs,
        [](const ModuleTemplates &mt) -> const auto & { return mt.Structs; });
  if (why.empty())
    why = check(
        "enum", iface.Enums,
        [](const ModuleTemplates &mt) -> const auto & { return mt.Enums; });
  return why;
}

// -- Locating and loading a module

bool Sema::importTooDeep(const std::string &canonical,
                         ast::SourceLocation loc) {
  if (!ImportDepth || *ImportDepth <= kMaxImportDepth)
    return false;
  error(loc, "imports nested too deep (more than " +
                 std::to_string(kMaxImportDepth) + " modules): '" + canonical +
                 "' is imported " + std::to_string(*ImportDepth) +
                 " modules deep");
  return true;
}

bool Sema::locateModule(const std::string &canonical, bool isSystem,
                        const std::string &modulePath, ast::SourceLocation loc,
                        LocatedModule &out) {
  const char *kind = isSystem ? "system module" : "module";
  if (!Resolver) {
    out.Path = resolveModulePath(modulePath, isSystem, loc);
    return !out.Path.empty();
  }
  for (;;) {
    modules::Resolution r = Resolver->resolve(canonical);
    using K = modules::Resolution::Kind;
    switch (r.Outcome) {
    case K::NeedDependency: {
      // A cache entry of this module is checked against the current
      // interface of each dependency: load (or build) the dependency first,
      // then ask again.  A dependency that fails is reported here; the
      // entry is then unusable and the module's own import of it adds the
      // note.
      const std::string &dep = r.Dependency;
      if (FailedModules && FailedModules->count(dep)) {
        Resolver->failed(dep);
        continue;
      }
      // The dependency is imported one level deeper than this module.  A
      // cache entry whose imports nest too deep is built from its source
      // instead, whose import that is too deep is reported where it is.
      ImportLevel level(ImportDepth);
      if (ImportDepth && *ImportDepth > kMaxImportDepth &&
          Resolver->buildFromSource(
              canonical, "imports module '" + dep + "' more than " +
                             std::to_string(kMaxImportDepth) + " modules deep"))
        continue;
      if (importTooDeep(dep, loc)) {
        if (FailedModules)
          FailedModules->insert(dep);
        Resolver->failed(dep);
        continue;
      }
      bool depSystem = dep.starts_with(names::kQualSep);
      LocatedModule depLocated;
      if (locateModule(dep, depSystem, depSystem ? dep.substr(2) : dep, loc,
                       depLocated))
        loadModule(dep, depLocated, loc, /*importedHere=*/false);
      continue;
    }
    case K::Source: {
      // The resolver only checks that something is there; a directory or
      // a special file is diagnosed as before.  A module that failed
      // before has no path: the file its import would be.
      std::filesystem::path file =
          r.Path.empty()
              ? module_utils::moduleFile(ProjectRoot, isSystem, modulePath)
              : std::filesystem::path(r.Path);
      out.Path = checkModuleFile(file, displayPath(file), canonical, kind, loc);
      if (out.Path.empty())
        Resolver->failed(canonical);
      return !out.Path.empty();
    }
    case K::Loaded:
      out.Path = module_utils::realPath(r.Path);
      out.Iface = r.Iface;
      return true;
    case K::NotFound:
    case K::Rejected:
      // (The resolver's words, with the paths it tried.)
      error(loc, (r.Outcome == K::NotFound
                      ? std::string(kind) + " '" + canonical + "' "
                      : std::string()) +
                     DiagEngine::verbatim(r.Message));
      // Reported once, here: a later import of the module adds a note.
      if (FailedModules)
        FailedModules->insert(canonical);
      return false;
    }
  }
}

const Sema::ModuleInfo *Sema::loadModule(const std::string &canonical,
                                         const LocatedModule &located,
                                         ast::SourceLocation loc,
                                         bool importedHere) {
  // Already built or loaded in this process.  The cache outlives a
  // compilation, so it is keyed by the file (a source or a .pkm), never by
  // the name alone: another compilation's module of the same name is
  // another module.
  const std::string &path = located.Path;
  if (auto it = ModuleCache.find(path); it != ModuleCache.end()) {
    if (auto ctx = ModuleContextCache.find(path);
        ctx != ModuleContextCache.end())
      AccumulatedImportContexts.try_emplace(canonical, ctx->second);
    return &it->second;
  }
  if (located.Iface) {
    ModuleInfo info = fromInterface(*located.Iface);
    std::span<const uint8_t> tmpl =
        Resolver ? Resolver->templates(canonical) : std::span<const uint8_t>();
    if (!tmpl.empty()) {
      // Decoded when the file was loaded (readImport), unless the resolver
      // had no ReadFrontend.
      StatusOr<std::shared_ptr<ModuleTemplates>> templates =
          std::static_pointer_cast<ModuleTemplates>(
              Resolver->takeFrontendData(canonical));
      if (!*templates)
        templates = decodeTemplates(tmpl, canonical);
      if (!templates) {
        error(loc,
              "module '" + canonical + "' (" +
                  DiagEngine::verbatim(displayPath(path)) +
                  ") has a bad TMPL section: " + templates.status().message());
        if (FailedModules)
          FailedModules->insert(canonical);
        return nullptr;
      }
      // A cache entry's bodies are in the source it was checked against,
      // named as every diagnostic names a file; a prebuilt file's are
      // where it records them.
      if (std::string source = Resolver->cacheSource(canonical);
          !source.empty())
        (*templates)->File = std::move(source);
      // The other modules the bodies name are dependencies of this one,
      // resolved before it: the files they are cached under.
      for (size_t i = 1; i < (*templates)->Uses.size(); ++i) {
        auto &[used, file] = (*templates)->Uses[i];
        const bool usedSystem = used.starts_with(names::kQualSep);
        LocatedModule usedLocated;
        if (!locateModule(used, usedSystem, usedSystem ? used.substr(2) : used,
                          loc, usedLocated) ||
            !loadModule(used, usedLocated, loc))
          return nullptr;
        file = usedLocated.Path;
      }
      info.Templates = std::move(*templates);
    }
    if (std::string why =
            instanceWithoutTemplate(*located.Iface, info, canonical, loc);
        !why.empty()) {
      // A cache entry is built from its source instead, as one the resolver
      // finds unusable is; a prebuilt file is refused, as it refuses one.
      const bool system = canonical.starts_with(names::kQualSep);
      LocatedModule source;
      if (Resolver && Resolver->buildFromSource(canonical, why))
        return locateModule(canonical, system,
                            system ? canonical.substr(2) : canonical, loc,
                            source)
                   ? loadModule(canonical, source, loc, importedHere)
                   : nullptr;
      error(loc, "module '" + canonical + "' (" +
                     DiagEngine::verbatim(displayPath(path) + ") " + why +
                                          ". Rebuild it from source."));
      if (FailedModules)
        FailedModules->insert(canonical);
      return nullptr;
    }
    return &(ModuleCache[path] = std::move(info));
  }

  // Cycle detection.
  if (ImportStack && ImportStack->count(canonical)) {
    error(loc, "circular import of module '" + canonical + "'");
    return nullptr;
  }

  // Parse the imported file, with the parser wired to a DiagEngine that
  // carries the imported file's name and source lines — so a syntax error
  // inside a module prints the same rich source-located format
  // (file:line:col + snippet + caret) as main-file parse errors, instead of
  // a bare one-line fallback.  Mirrors the wiring in src/Driver/main.cpp:
  // SourceLines lives in the driver and is filled by parseFile before the
  // parser runs, so handing its address over now is safe.
  // The standard library is written in Paykan: a system module is parsed
  // by the default frontend, whichever one the program's files use
  // (`--frontend=ast-text` reads the program's AST, not the library's).
  const bool system = canonical.starts_with(names::kQualSep);
  const std::string moduleFrontend = system ? std::string() : FrontendName;
  auto importDriverPtr = std::make_shared<parser::ParserDriver>(moduleFrontend);
  // Diagnostics name the module's file by its path from the source root.
  DiagEngine importDiag(Diags.getOS());
  importDiag.shareErrorLimit(Diags); // one compilation's errors
  importDiag.setSourceInfo(displayPath(path),
                           &importDriverPtr->getSourceLines());
  importDriverPtr->setDiagEngine(&importDiag);
  // An imported module's own errors are reported through importDiag, with
  // its file name and source lines; the import site adds no error of its
  // own (it would only repeat them, once per importing module on the way
  // up), just a note pointing at the import that led there.  They still
  // fail this module (ImportedModuleErrors).
  // The module is recorded as failed (see FailedModules): a later import
  // of it, on any path, adds no second report.
  auto failedModule = [&](unsigned moduleErrors,
                          bool importsFailedModule) -> const ModuleInfo * {
    if (FailedModules)
      FailedModules->insert(canonical);
    if (Resolver)
      Resolver->failed(canonical);
    if (moduleErrors == 0) {
      if (importsFailedModule) {
        // It failed only by importing a module whose failure was reported
        // already: that report covers it too.
        ++RepeatedImportFailures;
        if (importedHere)
          Diags.note(loc, "in module '" + canonical + "' imported here");
        return nullptr;
      }
      // Nothing was reported (should not happen): keep the failure visible.
      error(loc, "errors in imported module '" + canonical + "'");
      return nullptr;
    }
    ImportedModuleErrors += moduleErrors;
    if (importedHere)
      Diags.note(loc, "in module '" + canonical + "' imported here");
    return nullptr;
  };
  if (importDriverPtr->parseFile(path) != 0) {
    importDriverPtr->setDiagEngine(nullptr);
    return failedModule(importDiag.getErrorCount(), false);
  }
  // importDiag dies with this call frame but the driver (kept alive in the
  // returned SemaContext) does not — detach it now that parsing is done.
  importDriverPtr->setDiagEngine(nullptr);

  // Run Sema on the imported module, reusing the same engine.
  // On the heap: a chain of imports nests one of these per module, so the
  // native stack holds only the calls (kMaxImportDepth).
  auto importSemaPtr =
      std::make_unique<Sema>(importDriverPtr->getASTContext(), importDiag,
                             ProjectRoot, moduleFrontend);
  Sema &importSema = *importSemaPtr;
  if (ImportStack)
    ImportStack->insert(canonical);
  importSema.ImportStack = ImportStack;
  importSema.FailedModules = FailedModules;
  importSema.ImportDepth = ImportDepth;
  importSema.Resolver = Resolver;
  importSema.setOpenWorld(true);
  importSema.setModuleName(canonical);

  auto *importRoot = importDriverPtr->getRoot();
  auto childCtx = importSema.run(importRoot);
  bool importOk = (bool)childCtx;
  if (ImportStack)
    ImportStack->erase(canonical);
  if (!importOk)
    return failedModule(childCtx.ErrorCount, childCtx.ImportsFailedModule);

  ModuleInfo &info = ModuleCache[path] =
      importSema.exportModuleInfo(importRoot, canonical);
  if (auto templates = importSema.exportTemplates(importRoot, canonical)) {
    templates->Uses.front().second = path;
    templates->File = displayPath(path);
    templates->Lines = &importDriverPtr->getSourceLines();
    templates->Owner = importDriverPtr;
    info.Templates = std::move(templates);
  }
  if (Resolver) {
    std::vector<std::string> deps;
    for (auto *imp : importRoot->getImports())
      for (auto &m : imp->getModules())
        deps.push_back(module_name::canonicalImportName(imp->modulePath(m),
                                                        imp->isSystem()));
    // Its templates go in its TMPL section; their hash is what importers
    // holding copies of their instantiations are checked against.
    std::vector<uint8_t> tmpl;
    if (info.Templates) {
      std::string why;
      tmpl =
          encodeTemplates(*info.Templates,
                          module_utils::relativeToRoot(ProjectRoot, path), why);
      if (tmpl.empty()) {
        error(loc, "internal compiler error: the templates of module '" +
                       canonical + "' cannot be written: " + why);
        if (FailedModules)
          FailedModules->insert(canonical);
        Resolver->failed(canonical);
        return nullptr;
      }
    }
    Resolver->built(canonical, toInterface(info), std::move(deps),
                    std::move(tmpl));
  }

  childCtx.OwnedDriver = importDriverPtr;
  childCtx.Root = importRoot;
  auto ctx = std::make_shared<SemaContext>(std::move(childCtx));
  ModuleContextCache[path] = ctx;
  AccumulatedImportContexts[canonical] = std::move(ctx);
  return &info;
}

// -- Reconstruction in the importer

bool Sema::injectModule(const ModuleInfo &info, const std::string &qualifier,
                        const std::string &fullModulePath,
                        const std::string &moduleName, ast::SourceLocation loc,
                        bool aliased) {
  // Every type name an export mentions must resolve here: the exporting
  // module type-checked, so each such type is either a builtin, declared by
  // the module, or reached through the module's own imports — and all of
  // those are serialised alongside the export.  A name that still fails to
  // resolve is a compiler bug or a corrupt cache entry, and is reported
  // against the import site rather than degraded to Obj/void, which would
  // only surface later as a baffling type mismatch at a call site.
  const std::string diagPrefix = "import of module '" + moduleName + "': ";
  // Under its hidden qualifier a module's private names are injected too
  // (its exported templates use them); under a written qualifier they are
  // the module's own and left out, so that `m::__f` resolves to nothing.
  const bool hiddenInject = qualifier == hiddenQualifier(moduleName);

  auto resolveOrReport = [&](const std::string &qualifiedName,
                             const std::string &what,
                             ast::Qualifier *qual = nullptr) -> ast::Type * {
    // The type as named in the messages, its qualifier aside; the
    // qualifier read with it, so `shared Node[4]` is an array of shared
    // references (#368).
    std::string tyName;
    splitExportedQualifier(qualifiedName, tyName);
    ast::Qualifier q;
    ast::Type *resolved = resolveExportedType(Ctx, qualifiedName, &q);
    if (qual)
      *qual = q;
    if (resolved)
      return resolved;
    error(loc, diagPrefix + what + " has unknown type '" + tyName + "'");
    return nullptr;
  };

  // A type is named by its module (canonicalTypeName): the interface gives
  // each by its canonical name, the name it has in every module, so a type
  // reached through several imports keeps one identity, and two modules'
  // types of one short name are two types.
  auto recordOrigin = [&](const std::string &name,
                          const std::string &originModule) {
    if (originModule.empty())
      return;
    ImportedTypeOrigins.try_emplace(name, originModule);
  };
  // The name the module writes for its own type @p name, which the
  // qualifiers of this import qualify (`tree::Node`).
  const std::string ownHead = hiddenQualifier(moduleName) + names::kQualSep;
  auto shortOf = [&](const std::string &name) {
    return name.starts_with(ownHead) ? name.substr(ownHead.size()) : name;
  };

  auto addClassAliases = [&](ast::ClassType *ct, const std::string &name) {
    const std::string shortName = shortOf(name);
    if (!hiddenInject && names::isModulePrivateName(shortName))
      return;
    Ctx.addClassTypeAlias(qualifier + names::kQualSep + shortName, ct);
    if (qualifier != fullModulePath)
      Ctx.addClassTypeAlias(fullModulePath + names::kQualSep + shortName, ct);
  };
  auto addEnumAliases = [&](ast::EnumType *et, const std::string &name) {
    const std::string shortName = shortOf(name);
    if (!hiddenInject && names::isModulePrivateName(shortName))
      return;
    Ctx.addEnumTypeAlias(qualifier + names::kQualSep + shortName, et);
    if (qualifier != fullModulePath)
      Ctx.addEnumTypeAlias(fullModulePath + names::kQualSep + shortName, et);
  };
  auto addStructAliases = [&](ast::StructType *st, const std::string &name) {
    std::string shortName = shortOf(name);
    // A variant's struct, `$m::E.V` (names::variantStructName), as the
    // module writes it: `E::V`.
    if (st->getVariantEnum() && shortName != name)
      if (const size_t dot = shortName.find(names::kNameSep);
          dot != std::string::npos)
        shortName.replace(dot, std::string_view(names::kNameSep).size(),
                          names::kQualSep);
    if (!hiddenInject && names::isModulePrivateName(shortName))
      return;
    Ctx.addStructTypeAlias(qualifier + names::kQualSep + shortName, st);
    if (qualifier != fullModulePath)
      Ctx.addStructTypeAlias(fullModulePath + names::kQualSep + shortName, st);
  };
  /// A method of an imported class or struct, as a MethodDecl; nullptr
  /// after reporting a type that does not resolve.
  auto importedMethod = [&](const ModuleInfo::ClassInfo::MethodInfo &m,
                            const std::string &owner) -> ast::MethodDecl * {
    const std::string decl = "method '" + owner + "." + m.Name + "'";
    ast::Qualifier resultQual;
    auto *retTy = resolveOrReport(m.ReturnTypeName, "return type of " + decl,
                                  &resultQual);
    bool sigOk = retTy != nullptr;
    std::vector<ast::Type *> params;
    std::vector<ast::Qualifier> quals(m.ParamTypeNames.size());
    for (size_t i = 0; i < m.ParamTypeNames.size(); ++i) {
      auto *pty = resolveOrReport(
          m.ParamTypeNames[i],
          "parameter " + std::to_string(i + 1) + " of " + decl, &quals[i]);
      if (pty)
        params.push_back(pty);
      else
        sigOk = false;
    }
    if (!sigOk)
      return nullptr;
    // `___init__` is the initializer `__init__`, private to its module.
    const bool modulePrivateInit = m.Name == names::kMethodInitModulePrivate;
    auto *md = Ctx.make<ast::MethodDecl>(
        ast::SourceLocation(),
        Ctx.intern(modulePrivateInit ? std::string(names::kMethodInit)
                                     : m.Name),
        retTy, std::move(params), m.Flags);
    md->setParamModes(m.Modes);
    md->setResultQual(resultQual);
    md->setParamQuals(std::move(quals));
    md->setModulePrivateInit(modulePrivateInit);
    return md;
  };

  // Reconstruct every exported enum and class.  Returns false (with
  // diagnostics emitted) if anything failed to resolve.
  auto registerExportedTypes = [&]() -> bool {
    bool ok = true;

    // Enums first: class fields and method signatures may be enum-typed.
    // Their methods come with the structs', once every type exists.
    std::vector<const ModuleInfo::EnumInfo *> createdEnums;
    for (auto &ei : info.ExportedEnums) {
      recordOrigin(ei.Name, ei.OriginModule);
      auto *et = Ctx.lookupEnumType(ei.Name);
      if (!et) {
        if (Ctx.lookupClassType(ei.Name)) {
          error(loc, diagPrefix + "enum '" + ei.Name +
                         "' conflicts with a class of the same name "
                         "already in scope");
          ok = false;
          continue;
        }
        et = Ctx.registerEnumType(ei.Name, loc);
        for (auto &v : ei.Variants)
          et->addVariant(Ctx.intern(v));
        createdEnums.push_back(&ei);
      } // else: already present — pointer identity preserved
      if (ei.IsLocal)
        addEnumAliases(et, ei.Name);
    }

    // Struct stubs next: a class field or a method signature may name a
    // struct, and a struct field a class, so every type exists before any
    // field is resolved.  Their fields and methods come after the classes.
    std::vector<const ModuleInfo::StructInfo *> createdStructs;
    // Their aliases once the variants' structs know their enums, below.
    std::vector<std::pair<ast::StructType *, const std::string *>> local;
    for (auto &si : info.ExportedStructs) {
      recordOrigin(si.Name, si.OriginModule);
      auto *st = Ctx.lookupStructType(si.Name);
      if (!st) {
        if (Ctx.lookupClassType(si.Name) || Ctx.lookupEnumType(si.Name)) {
          error(loc, diagPrefix + "struct '" + si.Name + "' conflicts with a " +
                         (Ctx.lookupClassType(si.Name) ? "class" : "an enum") +
                         " of the same name already in scope");
          ok = false;
          continue;
        }
        st = Ctx.registerStructType(si.Name, loc);
        createdStructs.push_back(&si);
      } // else: already present — pointer identity preserved
      if (si.IsLocal)
        local.emplace_back(st, &si.Name);
    }

    // A tagged union's variants: each one's fields, the struct
    // `Enum::variant` (an enum already present has them).
    for (auto &ei : info.ExportedEnums) {
      auto *et = Ctx.lookupEnumType(ei.Name);
      if (!et || ei.PayloadVariants.empty() || et->hasPayloads())
        continue;
      for (const std::string &v : ei.PayloadVariants) {
        int64_t idx = et->findVariant(v);
        auto *st = Ctx.lookupStructType(names::variantStructName(ei.Name, v));
        if (idx < 0 || !st) {
          std::string msg = diagPrefix;
          msg += "the fields of variant '";
          msg += v;
          msg += "' of enum '";
          msg += ei.Name;
          msg += "' are missing";
          error(loc, msg);
          ok = false;
          continue;
        }
        et->setPayload(static_cast<size_t>(idx), st);
        st->setVariantOf(et, static_cast<size_t>(idx));
      }
    }
    for (const auto &[st, name] : local)
      addStructAliases(st, *name);

    // Classes, phase 1: pre-register a stub for every class not already
    // present, superclass before subclass.  All stubs exist before any
    // signature is resolved, so a method or field may name any class of the
    // module regardless of the (unordered) serialisation order — this is
    // the same two-phase scheme declareClasses uses for a single file.
    std::vector<const ModuleInfo::ClassInfo *> pending, created;
    for (auto &ci : info.ExportedClasses) {
      recordOrigin(ci.Name, ci.OriginModule);
      if (auto *ct = Ctx.lookupClassType(ci.Name)) {
        // Already present — pointer identity preserved.
        if (ci.IsLocal)
          addClassAliases(ct, ci.Name);
        continue;
      }
      if (Ctx.lookupEnumType(ci.Name) || Ctx.lookupStructType(ci.Name)) {
        error(loc, diagPrefix + "class '" + ci.Name + "' conflicts with " +
                       (Ctx.lookupEnumType(ci.Name) ? "an enum" : "a struct") +
                       " of the same name already in scope");
        ok = false;
        continue;
      }
      pending.push_back(&ci);
    }
    for (bool progress = true; progress && !pending.empty();) {
      progress = false;
      for (auto it = pending.begin(); it != pending.end();) {
        const auto &ci = **it;
        ast::ClassType *super = ci.SuperClassName.empty()
                                    ? Ctx.getObjTy()
                                    : Ctx.lookupClassType(ci.SuperClassName);
        if (!super) {
          ++it; // superclass not registered yet — retry next round
          continue;
        }
        Ctx.preRegisterClassType(ci.Name, super)->setFinal(ci.Final);
        created.push_back(&ci);
        it = pending.erase(it);
        progress = true;
      }
    }
    for (auto *ci : pending) {
      error(loc, diagPrefix + "superclass '" + ci->SuperClassName +
                     "' of class '" + ci->Name + "' is unknown");
      ok = false;
    }
    // A superclass entered first; the order of declaration is the
    // module's, which ExportedClasses keeps (#431).
    {
      const std::unordered_set<const ModuleInfo::ClassInfo *> made(
          created.begin(), created.end());
      std::vector<ast::ClassType *> declared;
      declared.reserve(created.size());
      for (const auto &ci : info.ExportedClasses)
        if (made.count(&ci))
          declared.push_back(Ctx.lookupClassType(ci.Name));
      Ctx.orderClasses(declared);
    }

    // Classes, phase 2: populate fields and method signatures in creation
    // order (a superclass is always created — hence populated — before its
    // subclasses, so the inherited vtable prefix is complete).
    for (auto *ci : created) {
      auto *ct = Ctx.lookupClassType(ci->Name);
      ct->reinheritVTable(ct->getSuperClass());
      ast::ASTContext::ClassTypeBuilder builder(Ctx, ct);
      for (auto &f : ci->Fields) {
        ast::Qualifier fieldQual;
        auto *fty = resolveOrReport(f.TypeName,
                                    "field '" + f.FieldName + "' of class '" +
                                        ci->Name + "'",
                                    &fieldQual);
        if (!fty) {
          ok = false;
          continue;
        }
        builder.field(f.FieldName, fty, f.Weak, fieldQual);
      }
      for (auto &m : ci->Methods) {
        const std::string decl = "method '" + ci->Name + "." + m.Name + "'";
        ast::Qualifier resultQual;
        auto *retTy = resolveOrReport(m.ReturnTypeName,
                                      "return type of " + decl, &resultQual);
        bool sigOk = retTy != nullptr;
        std::vector<ast::Type *> params;
        std::vector<ast::Qualifier> quals(m.ParamTypeNames.size());
        for (size_t i = 0; i < m.ParamTypeNames.size(); ++i) {
          auto *pty = resolveOrReport(
              m.ParamTypeNames[i],
              "parameter " + std::to_string(i + 1) + " of " + decl, &quals[i]);
          if (pty)
            params.push_back(pty);
          else
            sigOk = false;
        }
        if (!sigOk) {
          ok = false;
          continue;
        }
        // `___init__` is the initializer `__init__`, private to its module.
        const bool modulePrivateInit =
            m.Name == names::kMethodInitModulePrivate;
        const std::string name =
            modulePrivateInit ? std::string(names::kMethodInit) : m.Name;
        builder.method(name, retTy, std::move(params), m.Flags, m.Modes);
        ast::MethodDecl *md = ct->findMethod(name);
        md->setResultQual(resultQual);
        md->setParamQuals(std::move(quals));
        if (modulePrivateInit)
          md->setModulePrivateInit(true);
      }
      builder.build();
      // Abstractness is not exported: it follows from the pure slots.
      ct->updateAbstract();
      if (ci->IsLocal)
        addClassAliases(ct, ci->Name);
    }

    // Structs, phase 2: their fields (in the exporter's order, which holds
    // every struct before the structs that hold it) and methods.
    for (auto *si : createdStructs) {
      auto *st = Ctx.lookupStructType(si->Name);
      for (auto &f : si->Fields) {
        ast::Qualifier fieldQual;
        auto *fty = resolveOrReport(f.TypeName,
                                    "field '" + f.FieldName + "' of struct '" +
                                        si->Name + "'",
                                    &fieldQual);
        if (!fty) {
          ok = false;
          continue;
        }
        st->addField(f.FieldName, fty, fieldQual);
      }
      for (auto &m : si->Methods) {
        if (auto *md = importedMethod(m, si->Name))
          st->addMethod(md);
        else
          ok = false;
      }
    }

    // An enum's methods (#578), the same way.
    for (auto *ei : createdEnums) {
      auto *et = Ctx.lookupEnumType(ei->Name);
      for (auto &m : ei->Methods) {
        if (auto *md = importedMethod(m, ei->Name))
          et->addMethod(md);
        else
          ok = false;
      }
    }
    return ok;
  };

  // Record the module's conformances to the built-in traits, once every
  // type and method of it exists.  The file's reader checked the trait and
  // the type's record; a seeded ModuleCache entry bypasses it, so both are
  // checked again, and so is that the type has the trait's methods.  Keyed
  // by type, a conformance is the same under any qualifier.
  auto registerExportedImpls = [&]() -> bool {
    bool ok = true;
    for (const auto &ii : info.ExportedImpls) {
      const std::string says = diagPrefix + "the interface says '" +
                               ii.TypeName + "' implements '" + ii.Trait + "'";
      ast::Type *ty = Ctx.lookupStructType(ii.TypeName);
      if (!ty)
        ty = Ctx.lookupClassType(ii.TypeName);
      if (!ty)
        ty = Ctx.lookupEnumType(ii.TypeName);
      // A generic trait is named with its arguments (`$lib::Conv<int>`).
      std::string traitName = ii.Trait;
      std::vector<ast::Type *> traitArgs;
      if (std::string base; parseInstantiationName(ii.Trait, base, traitArgs)) {
        if (std::find(traitArgs.begin(), traitArgs.end(), nullptr) !=
            traitArgs.end()) {
          error(loc, says + ", whose type arguments do not resolve");
          ok = false;
          continue;
        }
        traitName = std::move(base);
      }
      auto t = Traits.find(traitName);
      if (!ty) {
        error(loc, says + ", but it describes no class, struct or enum '" +
                       ii.TypeName + "'");
        ok = false;
        continue;
      }
      // No conformance: the module sends objects of the class to another
      // thread, so what this module derives from it crosses too
      // (checkCrossedClasses).
      if (ii.Trait == names::kImplCrosses) {
        if (const auto *ct = ast::dyn_cast<ast::ClassType>(ty))
          CrossedClasses.insert(ct);
        continue;
      }
      // `impl !Copyable for T;`: no conformance, an opt-out.
      if (names::isImplOptOut(ii.Trait)) {
        recordOptOut(ty, ii.Trait.substr(1));
        continue;
      }
      // A built-in trait an `impl` block gives, or one of the module's own,
      // which its templates carry and injectTemplates registered under the
      // qualifier the record names it by.
      const bool own = t != Traits.end() && !t->second.IsBuiltin &&
                       !names::isBuiltinTrait(traitName);
      if (!own && (t == Traits.end() || !t->second.IsBuiltin ||
                   !names::isImplBuiltinTrait(ii.Trait))) {
        error(loc, says + ", which is neither a built-in trait an 'impl' block "
                          "implements nor a trait the module declares");
        ok = false;
        continue;
      }
      const TraitRef tr{&t->second, std::move(traitArgs)};
      // The same conformance reached again (another import path, the hidden
      // qualifier, a superclass's): one fact.
      if (traitImplOwner(ty, tr))
        continue;
      if (std::string why = unmetRequirement(ty, tr); !why.empty()) {
        std::string msg = says;
        msg += ", but ";
        msg += why;
        error(loc, msg);
        ok = false;
        continue;
      }
      TraitImpls[ty].push_back(tr);
    }
    return ok;
  };

  auto injectFnAs = [&](const ModuleInfo::FunctionInfo &fi,
                        const std::string &name, bool viaPath) -> bool {
    // `lib::Node::mk` may be module `lib`'s type's `static fn` and, under
    // its full path, module `lib::Node`'s function (#529).  An aliased
    // import's full path yields; two that do not are ambiguous.
    const bool yields = viaPath && aliased;
    if (auto b = ImportedFnBindings.find(name);
        !hiddenInject && b != ImportedFnBindings.end() &&
        b->second.Module != moduleName) {
      if (yields && !b->second.Yields)
        return true;
      if (!b->second.Yields || yields) {
        // The one under a full path is the module to give an alias.
        const ImportedFnBinding here{moduleName, fi.Name, viaPath, yields};
        const ImportedFnBinding &path = b->second.ViaPath ? b->second : here;
        const ImportedFnBinding &other = b->second.ViaPath ? here : b->second;
        std::string msg = "'";
        msg += displayName(name);
        msg += "' is ambiguous: it names '";
        msg += other.Name;
        msg += "' of module '";
        msg += other.Module;
        msg += "' and '";
        msg += path.Name;
        msg += "' of module '";
        msg += path.Module;
        msg += "'; import '";
        msg += path.Module;
        msg += "' with an alias ('import ";
        msg += path.Module;
        msg += " as ...;') to tell them apart";
        AmbiguousImportedFns.try_emplace(name, std::move(msg));
        return true;
      }
      // The one there yields to this one.
      FunctionTable.erase(name);
      ImportedNatives.erase(name);
      ImportedFnBindings.erase(b);
    } else if (lookupFunction(name)) {
      return true; // same module already imported under this qualifier
    }
    if (!hiddenInject)
      ImportedFnBindings.try_emplace(
          name, ImportedFnBinding{moduleName, fi.Name, viaPath, yields});
    const std::string decl = "function '" + fi.Name + "'";
    ast::Qualifier resultQual;
    auto *retTy = resolveOrReport(fi.ReturnTypeName, "return type of " + decl,
                                  &resultQual);
    bool sigOk = retTy != nullptr;
    std::vector<ast::Type *> params;
    std::vector<ast::Qualifier> quals(fi.ParamTypeNames.size());
    for (size_t i = 0; i < fi.ParamTypeNames.size(); ++i) {
      auto *pty = resolveOrReport(
          fi.ParamTypeNames[i],
          "parameter " + std::to_string(i + 1) + " of " + decl, &quals[i]);
      if (pty)
        params.push_back(pty);
      else
        sigOk = false;
    }
    if (!sigOk)
      return false;
    declareFunction(name, retTy, std::move(params), /*isBuiltin=*/true);
    FunctionSig &sig = FunctionTable[name];
    sig.Modes = fi.Modes;
    sig.ResultQual = resultQual;
    sig.ParamQuals = std::move(quals);
    sig.Native = fi.Native;
    sig.ParSafe = fi.ParSafe;
    sig.Async = fi.Async;
    sig.Waits = fi.Waits;
    sig.Imported = true;
    if (fi.Native)
      ImportedNatives.insert(name);
    return true;
  };

  // The module's own traits, which travel with its templates: registered
  // before the conformances, which name them, and before any bound of a
  // template resolves one.  A private trait is the module's own alone, so
  // only the hidden qualifier reaches it.
  auto registerExportedTraits = [&]() {
    if (!info.Templates)
      return;
    for (const std::string &q :
         {qualifier, fullModulePath, hiddenQualifier(info.Templates->Module)}) {
      const bool hidden = q == hiddenQualifier(info.Templates->Module);
      for (auto *td : info.Templates->Traits)
        if (hidden || !names::isModulePrivateName(td->getName()))
          Traits[q + names::kQualSep + td->getName()].Decl = td;
    }
  };

  // Types first (function signatures name them) with the traits they may
  // implement and their conformances, then functions as qualifier::name and
  // fullModulePath::name, then templates.
  bool ok = registerExportedTypes();
  registerExportedTraits();
  if (ok && !registerExportedImpls())
    ok = false;
  for (auto &fi : info.ExportedFunctions) {
    if (!hiddenInject && isModuleOwnName(fi.Name))
      continue; // the module's own: a private function or type's constructor
    // A signature that does not resolve is reported once, under the first
    // name.
    if (!injectFnAs(fi, qualifier + names::kQualSep + fi.Name,
                    /*viaPath=*/false) ||
        (qualifier != fullModulePath &&
         !injectFnAs(fi, fullModulePath + names::kQualSep + fi.Name,
                     /*viaPath=*/true)))
      ok = false;
  }
  if (ok && info.Templates &&
      !injectTemplates(info, qualifier, fullModulePath, loc))
    ok = false;
  return ok;
}

// -- Templates of other modules (docs/design/pkm.md §4)

std::string Sema::hiddenQualifier(const std::string &canonical) {
  return names::kHiddenQualPrefix + canonical;
}

namespace {

/// What withoutHiddenQualifiers shows for a qualified name it found: given
/// the name after the `$` (`lib::tree::Node::Leaf`), and whether type
/// arguments follow it, the text to show for the part of it that is a
/// type's canonical name, whose length it sets; nothing when no part is.
using TypeShown =
    std::function<std::optional<std::string>(std::string_view, size_t &, bool)>;

/// @p text with each hidden qualifier taken off (Sema::displayName), and,
/// for @p code, the `::` that starts a system module's path after one
/// (Sema::adviceName).  A type's canonical name is shown as @p type says,
/// when given.
std::string withoutHiddenQualifiers(std::string_view text, bool code,
                                    const TypeShown &type = {}) {
  // Every hidden qualifier in it, not only its first: one in a type
  // argument (`Conv<$::collections::List<$lib::gen::Node>>`), or anywhere in
  // a message.  A qualifier starts a name (it is not in one, as in `f$task`)
  // and qualifies one (`$` alone, or `$rt`, is no qualifier); what a message
  // quotes verbatim is as it is.
  const std::string_view prefix(names::kHiddenQualPrefix);
  auto nameChar = [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
  };
  std::string shown;
  shown.reserve(text.size());
  bool verbatim = false;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == DiagEngine::kVerbatimOpen || c == DiagEngine::kVerbatimClose) {
      verbatim = c == DiagEngine::kVerbatimOpen;
    } else if (!verbatim && (i == 0 || !nameChar(text[i - 1])) &&
               text.substr(i).starts_with(prefix)) {
      size_t end = i + prefix.size();
      // (With @p type, a variant's struct is a name too: `$m::E.V`,
      // names::variantStructName.)
      while (end < text.size() &&
             (nameChar(text[end]) || text[end] == ':' ||
              (type && text[end] == '.' && end + 1 < text.size() &&
               nameChar(text[end + 1]))))
        ++end;
      const std::string_view qualified =
          text.substr(i + prefix.size(), end - i - prefix.size());
      if (qualified.find(names::kQualSep) != std::string_view::npos) {
        size_t used = 0;
        const bool args = end < text.size() && text[end] == '<';
        if (std::optional<std::string> t =
                type ? type(qualified, used, args) : std::nullopt) {
          shown += *t;
          i += prefix.size() + used - 1;
          continue;
        }
        size_t skip = prefix.size();
        if (code && qualified.starts_with(names::kQualSep))
          skip += std::string_view(names::kQualSep).size();
        i += skip - 1;
        continue;
      }
    }
    shown += c;
  }
  return shown;
}

} // namespace

std::string Sema::plainDisplayName(const std::string &name) {
  return withoutHiddenQualifiers(name, /*code=*/false);
}

std::string Sema::plainAdviceName(const std::string &name) {
  return withoutHiddenQualifiers(name, /*code=*/true);
}

const ast::Decl *Sema::typeTemplate(std::string_view key) const {
  // Another module's template is registered under its key; the module's own
  // under the name it is declared by.
  auto find = [&](const std::string &name) -> const ast::Decl * {
    if (auto c = ClassTemplates.find(name); c != ClassTemplates.end())
      return c->second;
    if (auto s = StructTemplates.find(name); s != StructTemplates.end())
      return s->second;
    if (auto e = EnumTemplates.find(name); e != EnumTemplates.end())
      return e->second;
    return nullptr;
  };
  const ast::Decl *tmpl = find(std::string(key));
  if (!tmpl && !OwnTypeQualifier.empty() && key.starts_with(OwnTypeQualifier) &&
      key.substr(OwnTypeQualifier.size()).starts_with(names::kQualSep))
    tmpl = find(std::string(key.substr(
        OwnTypeQualifier.size() + std::string_view(names::kQualSep).size())));
  return tmpl && templateKey(tmpl) == key ? tmpl : nullptr;
}

std::string Sema::canonicalTypeName(const std::string &name) const {
  return OwnTypeQualifier.empty() ? name
                                  : OwnTypeQualifier + names::kQualSep + name;
}

bool Sema::isOwnTypeName(std::string_view name) const {
  if (OwnTypeQualifier.empty() || !name.starts_with(OwnTypeQualifier) ||
      !name.substr(OwnTypeQualifier.size()).starts_with(names::kQualSep))
    return false;
  // A submodule's type is under the qualifier too (`$a::b::Node` of
  // `a::b` in `a`): the longest part of the name, up to a `::`, that an
  // import brought in says whose it is.
  for (size_t end = name.size();
       end != std::string_view::npos && end > OwnTypeQualifier.size();
       end = name.rfind(names::kQualSep, end - 1))
    if (auto it = ImportedTypeOrigins.find(std::string(name.substr(0, end)));
        it != ImportedTypeOrigins.end())
      return hiddenQualifier(it->second) == OwnTypeQualifier;
  return true;
}

std::string Sema::functionKey(std::string_view name) const {
  if (OwnTypeQualifier.empty() || name.empty() ||
      name.starts_with(names::kHiddenQualPrefix) || FunctionTable.count(name))
    return std::string(name);
  std::string own = canonicalTypeName(std::string(name));
  // A function the table has (FunctionTable), or one of a type of the
  // module's own that it does not: a rejected one's name is still that.
  const size_t sep = name.find(names::kQualSep);
  if (FunctionTable.count(own) ||
      OwnTypeNames.count(std::string(name.substr(0, sep))))
    return own;
  return std::string(name);
}

std::string Sema::shortTypeName(const std::string &name) const {
  if (name.empty() || name.front() != '$')
    return name;
  auto strip = [&](const std::string &qualifier) -> std::optional<std::string> {
    const std::string head = qualifier + names::kQualSep;
    if (qualifier.empty() || !name.starts_with(head))
      return std::nullopt;
    return name.substr(head.size());
  };
  if (isOwnTypeName(name))
    if (auto own = strip(OwnTypeQualifier))
      return *own;
  // Another module's: its origin is recorded under its canonical name (a
  // variant's struct, `$m::E::v`, under its enum's).
  for (size_t end = name.size(); end != std::string::npos && end > 1;
       end = name.rfind(names::kQualSep, end - 1)) {
    auto it = ImportedTypeOrigins.find(name.substr(0, end));
    if (it == ImportedTypeOrigins.end())
      continue;
    if (auto other = strip(hiddenQualifier(it->second)))
      return *other;
    break;
  }
  return name;
}

std::string Sema::importList(const std::vector<std::string> &imports) {
  std::string text;
  for (size_t i = 0; i < imports.size(); ++i) {
    if (i)
      text += i + 1 == imports.size() ? " and " : ", ";
    text += "'" + imports[i] + "'";
  }
  return text;
}

std::string Sema::importsFirst(const std::vector<std::string> &imports) {
  if (imports.empty())
    return {};
  return "import " + importList(imports) +
         (imports.size() > 1 ? ", and " : " and ");
}

std::string Sema::shownText(const std::string &msg, bool code,
                            std::vector<std::string> *unimported) const {
  if (msg.find(names::kHiddenQualPrefix) == std::string::npos)
    return msg;
  // How many of the types this module knows each short name names: a type
  // is shown by its short name unless another shares it.
  std::optional<std::unordered_map<std::string, unsigned>> shortNames;
  auto countShort = [&](const std::string &shortName) {
    if (!shortNames) {
      shortNames.emplace();
      auto add = [&](const auto &registry) {
        for (const auto &[key, ty] : registry)
          if (key == ty->getName())
            ++(*shortNames)[shortTypeName(key)];
      };
      add(Ctx.getClassTypes());
      add(Ctx.getStructTypes());
      add(Ctx.getEnumTypes());
      // And the templates this module can name, each once, whatever names
      // its imports give it.
      std::unordered_set<const ast::Decl *> seen;
      auto addTemplates = [&](const auto &templates) {
        for (const auto &[key, tmpl] : templates)
          if (!key.starts_with(names::kHiddenQualPrefix) &&
              seen.insert(tmpl).second)
            ++(*shortNames)[detail::templateDeclName(tmpl)];
      };
      addTemplates(ClassTemplates);
      addTemplates(StructTemplates);
      addTemplates(EnumTemplates);
    }
    auto it = shortNames->find(shortName);
    return it == shortNames->end() ? 0u : it->second;
  };
  // How the type, or the function of one, @p canonical is shown, when it is
  // a type's canonical name or starts with one; with the length of the part
  // of it after the `$` that the text shows (@p used).
  auto shownType = [&](std::string_view qualified, size_t &used,
                       bool args) -> std::optional<std::string> {
    // The module's own, whether or not its type is registered yet (a type
    // reported before or in place of its registration): as written.
    if (isOwnTypeName(names::kHiddenQualPrefix + std::string(qualified))) {
      used = qualified.size();
      return std::string(
          qualified.substr(OwnTypeQualifier.size() -
                           std::string_view(names::kHiddenQualPrefix).size() +
                           std::string_view(names::kQualSep).size()));
    }
    // The longest part of it, up to a `::`, that is a type's canonical
    // name: `$m::E` of `$m::E::Leaf`.
    for (size_t end = qualified.size(); end != std::string_view::npos && end;
         end = qualified.rfind(names::kQualSep, end - 1)) {
      const std::string canonical =
          names::kHiddenQualPrefix + std::string(qualified.substr(0, end));
      // Or the template that an instance's name starts with
      // (typeInstanceName), shown as the instance's type is.
      std::string shortName;
      const ast::Decl *tmpl =
          args && end == qualified.size() ? typeTemplate(canonical) : nullptr;
      if (ast::Type *ty = Ctx.lookupType(canonical);
          ty && ast::typeName(ty) == canonical)
        shortName = shortTypeName(canonical);
      else if (tmpl)
        shortName = detail::templateDeclName(tmpl);
      else
        continue;
      if (shortName == canonical)
        return std::nullopt;
      used = end;
      // Code is written in a module, which names another module's type by
      // its path (adviceName); a message names it short where that says
      // which type it is.
      if (!code && countShort(shortName) <= 1)
        return shortName;
      // Through the qualifier this file's imports give its module, the
      // shortest when there are two (`tree::Node` after `import lib::tree;`,
      // `io::Mode`), or, when none does (a type reached through another
      // module), by the module's path (`lib::tree::Node`).
      const std::string module = canonical.substr(
          std::string_view(names::kHiddenQualPrefix).size(),
          canonical.size() - std::string_view(names::kHiddenQualPrefix).size() -
              std::string_view(names::kQualSep).size() - shortName.size());
      const std::string *qualifier = nullptr;
      for (const auto &[q, imp] : ImportQualifiers)
        if (imp.Module == module &&
            (!qualifier || q.size() < qualifier->size() ||
             (q.size() == qualifier->size() && q < *qualifier)))
          qualifier = &q;
      if (qualifier)
        return *qualifier + names::kQualSep + shortName;
      // Code names it so once the file imports the module.
      if (code && unimported &&
          std::find(unimported->begin(), unimported->end(), module) ==
              unimported->end())
        unimported->push_back(module);
      std::string path = canonical.substr(1);
      if (code && path.starts_with(names::kQualSep))
        path.erase(0, std::string_view(names::kQualSep).size());
      return path;
    }
    return std::nullopt;
  };
  const TypeShown type = [&](std::string_view qualified, size_t &used,
                             bool args) -> std::optional<std::string> {
    const size_t dot = qualified.find(names::kNameSep);
    const std::string_view head = qualified.substr(0, dot);
    // The struct of a variant of a module's enum, `$m::E.V`
    // (names::variantStructName), as a program's is shown: `E::V`.
    if (dot != std::string_view::npos) {
      const std::string canonical =
          names::kHiddenQualPrefix + std::string(qualified);
      const ast::StructType *st = Ctx.lookupStructType(canonical);
      size_t enumUsed = 0;
      if (st && st->getVariantEnum() && st->getName() == canonical)
        if (std::optional<std::string> e = shownType(head, enumUsed, false);
            e && enumUsed == head.size()) {
          used = qualified.size();
          return *e + names::kQualSep +
                 std::string(qualified.substr(
                     dot + std::string_view(names::kNameSep).size()));
        }
    }
    return shownType(head, used, args && dot == std::string_view::npos);
  };
  if (!code || !CurrentOrigin)
    return withoutHiddenQualifiers(msg, code, type);
  // Code in another module's template is that module's code: it names the
  // module's own declarations bare, and another module's through the
  // shortest qualifier the module's file imports it by.  (One the file
  // imports by none, as code anywhere names one.)
  const ModuleTemplates &origin = *CurrentOrigin;
  const TypeShown asWritten = [&](std::string_view qualified, size_t &used,
                                  bool args) -> std::optional<std::string> {
    const std::string *module = nullptr;
    for (const auto &[m, path] : origin.Uses)
      if (qualified.starts_with(m) &&
          qualified.substr(m.size()).starts_with(names::kQualSep) &&
          (!module || m.size() > module->size()))
        module = &m;
    const std::string *qualifier = nullptr;
    if (module && *module != origin.Module)
      for (const auto &[q, m] : origin.Qualifiers)
        if (m == *module && (!qualifier || q.size() < qualifier->size()))
          qualifier = &q;
    if (!module || (*module != origin.Module && !qualifier))
      return type(qualified, used, args);
    std::string spelled =
        qualifier ? *qualifier + names::kQualSep : std::string();
    used = module->size() + std::string_view(names::kQualSep).size();
    // The struct of a variant, `$m::E.V`: `E::V`.
    const std::string_view rest = qualified.substr(used);
    if (const size_t dot = rest.find(names::kNameSep);
        dot != std::string_view::npos)
      if (const ast::StructType *st = Ctx.lookupStructType(
              names::kHiddenQualPrefix + std::string(qualified));
          st && st->getVariantEnum()) {
        used = qualified.size();
        return spelled + std::string(rest.substr(0, dot)) + names::kQualSep +
               std::string(
                   rest.substr(dot + std::string_view(names::kNameSep).size()));
      }
    return spelled;
  };
  return withoutHiddenQualifiers(msg, code, asWritten);
}

bool Sema::parseInstantiationName(const std::string &name, std::string &base,
                                  std::vector<ast::Type *> &args) {
  const std::vector<std::string_view> spelled = names::instanceArgs(name);
  if (spelled.empty())
    return false;
  base = name.substr(0, name.find('<'));
  args.clear();
  for (std::string_view arg : spelled) {
    args.push_back(resolveExportedType(Ctx, std::string(arg)));
    if (!args.back())
      return false;
  }
  return true;
}

template <typename Info, typename Ty, typename Decl>
const Info *Sema::importedInstanceInfo(Ty *ty,
                                       std::unordered_map<Ty *, Info> &infos,
                                       const StringMap<Decl *> &templates) {
  if (auto it = infos.find(ty); it != infos.end())
    return &it->second;
  // `$m::Tmpl<args>` from an import: an instance of the template of module
  // `m` that its name gives, when that module's templates are here.
  const std::string &name = ty->getName();
  auto origin = ImportedTypeOrigins.find(name);
  std::string key;
  std::vector<ast::Type *> args;
  if (origin == ImportedTypeOrigins.end() ||
      !parseInstantiationName(name, key, args))
    return nullptr;
  auto tmpl = templates.find(key);
  // An instance has an argument for each of its template's parameters,
  // whatever a module file names (an instance is read by them).
  if (tmpl == templates.end() || !foreignOrigin(tmpl->second) ||
      foreignOrigin(tmpl->second)->Module != origin->second ||
      tmpl->second->getTypeParams().size() != args.size())
    return nullptr;
  return &(infos[ty] = Info{tmpl->second, std::move(args)});
}

const Sema::InstantiationInfo *Sema::instantiationInfo(ast::ClassType *ct) {
  return importedInstanceInfo(ct, ClassInstantiationInfo, ClassTemplates);
}

const Sema::StructInstantiationInfo *
Sema::structInstantiationInfo(ast::StructType *st) {
  return importedInstanceInfo(st, StructInstantiationInfos, StructTemplates);
}

const Sema::EnumInstantiationInfo *
Sema::enumInstantiationInfo(ast::EnumType *et) {
  return importedInstanceInfo(et, EnumInstantiationInfos, EnumTemplates);
}

std::shared_ptr<Sema::ModuleTemplates>
Sema::exportTemplates(ast::TranslationUnit *tu, const std::string &canonical) {
  // The `impl` blocks of its types that are not generic, each with its
  // generic methods and generic `static fn`s (#353).
  std::vector<std::pair<ast::ImplDecl *, std::vector<ast::FuncDecl *>>> members;
  for (ast::ImplDecl *im : tu->getImplDecls()) {
    auto of = MethodTemplates.find(im->getTypeName());
    if (of == MethodTemplates.end() || im->getTrait() ||
        !im->getTypeParams().empty())
      continue;
    std::vector<ast::FuncDecl *> fns;
    for (ast::FuncDecl *fn : im->getMethods())
      if (auto m = of->second.find(fn->getName());
          m != of->second.end() && m->second.Fn == fn)
        fns.push_back(fn);
    if (!fns.empty())
      members.emplace_back(im, std::move(fns));
  }
  if (tu->getGenericClassDecls().empty() && tu->getGenericFuncDecls().empty() &&
      tu->getGenericStructDecls().empty() &&
      tu->getGenericEnumDecls().empty() && tu->getTraitDecls().empty() &&
      members.empty())
    return nullptr;
  // What the module declares, by the names its bodies use for them.
  // (A type of its own has its canonical name, its hidden qualifier's:
  // the bodies write it bare.)
  StringSet types, enums, generics, callees;
  for (auto *cd : tu->getClassDecls()) {
    types.insert(shortTypeName(cd->getName()));
    callees.insert(shortTypeName(cd->getName())); // its constructor
  }
  for (auto *sd : tu->getStructDecls()) {
    types.insert(shortTypeName(sd->getName()));
    callees.insert(shortTypeName(sd->getName())); // its constructor
  }
  for (auto *ed : tu->getEnumDecls()) {
    types.insert(shortTypeName(ed->getName()));
    enums.insert(shortTypeName(ed->getName()));
  }
  for (auto *cd : tu->getGenericClassDecls()) {
    generics.insert(cd->getName());
    callees.insert(cd->getName());
  }
  for (auto *sd : tu->getGenericStructDecls()) {
    generics.insert(sd->getName());
    callees.insert(sd->getName());
  }
  // A generic enum is named as a type (`Maybe::Nothing`) or a template
  // (`Maybe<int>`).
  for (auto *ed : tu->getGenericEnumDecls()) {
    generics.insert(ed->getName());
    types.insert(ed->getName());
  }
  for (auto *fn : tu->getFuncDecls())
    callees.insert(fn->getName());
  for (auto *fn : tu->getGenericFuncDecls())
    callees.insert(fn->getName());
  // A trait is named where a type is, in a bound or an `is` list, so its
  // name is spelled like a type's: an importer resolves `$<module>::Greet`
  // to the trait this module declared, never to one of its own.  One with
  // type parameters (`Conv<int>`) is written like a generic's, so it is
  // spelled through that hook instead.
  for (auto *td : tu->getTraitDecls()) {
    types.insert(td->getName());
    generics.insert(td->getName());
  }

  auto mt = std::make_shared<ModuleTemplates>();
  mt->Module = canonical;
  mt->Uses.emplace_back(canonical, "");
  // A body names the module's own declarations bare and an import's as
  // `q::name`: both become `$<module>::name` (docs/design/pkm.md §4.2).
  class Names : public ast::ASTCloner::Renamer {
    Sema &S;
    ModuleTemplates &MT;
    const StringSet &Types, &Enums, &Generics, &Callees;
    mutable StringSet Used;

    std::string imported(const std::string &name) const {
      size_t sep = name.rfind(names::kQualSep);
      if (sep == std::string::npos)
        return "";
      auto it = S.ImportQualifiers.find(name.substr(0, sep));
      if (it == S.ImportQualifiers.end())
        return "";
      const std::string &module = it->second.Module;
      if (Used.insert(module).second) {
        auto path = S.ModulePaths.find(module);
        MT.Uses.emplace_back(
            module, path == S.ModulePaths.end() ? std::string() : path->second);
      }
      // A name private to the other module is none the module may use: as
      // written, which an importer resolves to nothing, and reports as the
      // module would (reportPrivateImport).
      const std::string member =
          name.substr(sep + std::string_view(names::kQualSep).size());
      if (names::isModulePrivateName(member))
        return "";
      return hiddenQualifier(module) + names::kQualSep + member;
    }
    std::string spell(const std::string &name, const StringSet &own) const {
      if (std::string q = imported(name); !q.empty())
        return q;
      return own.count(name)
                 ? hiddenQualifier(MT.Module) + names::kQualSep + name
                 : name;
    }

  public:
    Names(Sema &s, ModuleTemplates &mt, const StringSet &types,
          const StringSet &enums, const StringSet &generics,
          const StringSet &callees)
        : S(s), MT(mt), Types(types), Enums(enums), Generics(generics),
          Callees(callees), Used{mt.Module} {}
    std::string type(const std::string &name) const override {
      if (std::string q = spell(name, Types); q != name)
        return q;
      // A variant's fields, `E::V` of the module's own enum or `q::E::V` of
      // an import's: the struct names::variantStructName names, so that the
      // importer does not read the spelling as its own type's.
      const size_t sep = name.rfind(names::kQualSep);
      if (sep == std::string::npos)
        return name;
      const std::string owner = name.substr(0, sep);
      std::string enumName;
      if (Enums.count(owner))
        enumName = hiddenQualifier(MT.Module) + names::kQualSep + owner;
      else if (std::string q = imported(owner);
               !q.empty() && S.Ctx.lookupEnumType(q))
        enumName = std::move(q);
      if (enumName.empty())
        return name;
      return names::variantStructName(
          enumName,
          name.substr(sep + std::string_view(names::kQualSep).size()));
    }
    std::string generic(const std::string &name) const override {
      return spell(name, Generics);
    }
    std::string callee(const std::string &name) const override {
      if (std::string q = spell(name, Callees); q != name)
        return q;
      // `X::member`: a variant of the enum X, or a static function of the
      // class or struct X, named as X is.
      const size_t sep = name.rfind(names::kQualSep);
      if (sep == std::string::npos)
        return name;
      const std::string owner = name.substr(0, sep);
      std::string spelled = spell(owner, Types);
      if (spelled == owner)
        spelled = spell(owner, Generics);
      return spelled + name.substr(sep);
    }
  };
  Names names(*this, *mt, types, enums, generics, callees);
  ast::ASTCloner cloner(Ctx, {}, &names);
  for (auto *cd : tu->getGenericClassDecls()) {
    if (!ClassTemplates.count(cd->getName())) // rejected
      continue;
    mt->Classes.push_back(cloner.cloneTemplate(cd));
    if (auto it = TemplateImpls.find(cd); it != TemplateImpls.end())
      for (auto *im : it->second)
        mt->Impls[mt->Classes.back()].push_back(cloner.cloneTemplate(im));
  }
  for (auto *fn : tu->getGenericFuncDecls())
    if (FuncTemplates.count(fn->getName()))
      mt->Functions.push_back(cloner.cloneTemplate(fn));
  for (auto *sd : tu->getGenericStructDecls()) {
    if (!StructTemplates.count(sd->getName())) // rejected
      continue;
    mt->Structs.push_back(cloner.cloneTemplate(sd));
    if (auto it = TemplateImpls.find(sd); it != TemplateImpls.end())
      for (auto *im : it->second)
        mt->Impls[mt->Structs.back()].push_back(cloner.cloneTemplate(im));
  }
  for (auto *ed : tu->getGenericEnumDecls()) {
    if (!EnumTemplates.count(ed->getName())) // rejected
      continue;
    mt->Enums.push_back(cloner.cloneTemplate(ed));
    if (auto it = TemplateImpls.find(ed); it != TemplateImpls.end())
      for (auto *im : it->second)
        mt->Impls[mt->Enums.back()].push_back(cloner.cloneTemplate(im));
  }
  for (auto *td : tu->getTraitDecls())
    if (auto it = Traits.find(td->getName());
        it != Traits.end() && it->second.Decl == td && !it->second.Erroneous)
      mt->Traits.push_back(cloner.cloneTemplate(td));
  for (const auto &[im, fns] : members) {
    std::vector<ast::FuncDecl *> copies;
    for (ast::FuncDecl *fn : fns)
      copies.push_back(cloner.cloneTemplate(fn));
    // By the type's own name: it is one type program-wide.
    mt->MemberImpls.push_back(Ctx.make<ast::ImplDecl>(
        im->getLocation(), Ctx.intern(im->getTypeName()), std::move(copies),
        nullptr));
  }
  for (const auto &[q, imp] : ImportQualifiers)
    if (std::any_of(mt->Uses.begin() + 1, mt->Uses.end(),
                    [&](const auto &use) { return use.first == imp.Module; }))
      mt->Qualifiers.emplace(q, imp.Module);
  return mt;
}

std::vector<uint8_t> Sema::encodeTemplates(const ModuleTemplates &mt,
                                           const std::string &file,
                                           std::string &error) {
  pkm::Templates t;
  t.File = file;
  for (size_t i = 1; i < mt.Uses.size(); ++i)
    t.Uses.push_back(mt.Uses[i].first);
  t.Qualifiers.assign(mt.Qualifiers.begin(), mt.Qualifiers.end());
  // The `impl` blocks after the templates, each with the index of its own.
  std::vector<ast::ImplDecl *> impls;
  auto implsOf = [&](const ast::Decl *d, pkm::Templates::OwnerKind kind,
                     uint32_t index) {
    if (auto it = mt.Impls.find(d); it != mt.Impls.end())
      for (auto *im : it->second) {
        // A block an `is` entry stands for is its template's list, which
        // the file keeps (decodeTemplates makes the block again).
        if (im->isListEntry())
          continue;
        impls.push_back(im);
        t.Impls.push_back({kind, index});
      }
  };
  for (uint32_t i = 0; i < mt.Classes.size(); ++i)
    implsOf(mt.Classes[i], pkm::Templates::OwnerKind::Class, i);
  for (uint32_t i = 0; i < mt.Structs.size(); ++i)
    implsOf(mt.Structs[i], pkm::Templates::OwnerKind::Struct, i);
  for (uint32_t i = 0; i < mt.Enums.size(); ++i)
    implsOf(mt.Enums[i], pkm::Templates::OwnerKind::Enum, i);
  for (ast::ImplDecl *im : mt.MemberImpls) {
    impls.push_back(im);
    t.Impls.push_back({pkm::Templates::OwnerKind::Type, 0});
  }
  ast::TranslationUnit unit(ast::SourceLocation(), {}, {}, {}, {}, mt.Classes,
                            mt.Functions, std::move(impls), mt.Traits, {},
                            mt.Structs, mt.Enums);
  std::ostringstream os;
  if (!ast::interchange::write(unit, os, error))
    return {};
  t.Ast = os.str();
  return pkm::writeTemplates(t);
}

Status Sema::checkFileBlock(const ast::ImplDecl &im, const char *kind,
                            const std::string &name,
                            const ModuleTemplates &mt) {
  // What the module's own compilation refuses of a block whatever its
  // instances are (registerGenericTemplates).  A trait it names, as the
  // block's trait or a bound, is a built-in one, or the module's own with as
  // many type arguments as it takes (by its hidden qualifier, as the bodies
  // name it), or a trait of a module the bodies use.
  const std::string own =
      hiddenQualifier(mt.Module) + std::string(names::kQualSep);
  const auto known = [&](const ast::Type *ref) {
    const std::string trait = traitAnnotationName(ref);
    const auto *g = ast::dyn_cast<ast::GenericType>(ref);
    const size_t args = g ? g->getNumArgs() : 0;
    if (names::isBuiltinTrait(trait))
      return args == 0;
    if (trait.starts_with(own)) {
      const std::string bare = trait.substr(own.size());
      return std::any_of(
          mt.Traits.begin(), mt.Traits.end(), [&](const ast::TraitDecl *td) {
            return td->getName() == bare && td->getTypeParams().size() == args;
          });
    }
    return std::any_of(mt.Uses.begin() + 1, mt.Uses.end(),
                       [&](const auto &use) {
                         return trait.starts_with(hiddenQualifier(use.first) +
                                                  names::kQualSep);
                       });
  };
  for (const auto &bs : im.getTypeParamBounds())
    for (ast::Type *b : bs)
      if (!known(b))
        return Status::error("TMPL: a bound of the 'impl' block for '" + name +
                             "' names '" +
                             names::withoutHiddenPrefixes(ast::typeName(b)) +
                             "', which is no trait the module has");
  if (const ast::FuncDecl *at = nullptr;
      !conditionalDeinitError(&im, at).empty())
    return Status::error("TMPL: " + conditionalDeinitError(&im, at));
  ast::Type *ref = im.getTrait();
  if (!ref)
    return Status::ok();
  const std::string trait = traitAnnotationName(ref);
  const bool builtin = names::isBuiltinTrait(trait);
  if (!known(ref))
    return Status::error("TMPL: 'impl' block for '" + name + "' implements '" +
                         names::withoutHiddenPrefixes(ast::typeName(ref)) +
                         "', which is no trait the module has");
  std::string what = std::string(kind) + " '" + name;
  for (size_t i = 0; i < im.getTypeParams().size(); ++i)
    (what += i ? ", " : "<") += *im.getTypeParams()[i];
  what += ">'";
  ast::SourceLocation at;
  if (std::string why = implFormError(&im, names::withoutHiddenPrefixes(trait),
                                      builtin, what, at);
      !why.empty())
    return Status::error("TMPL: " + why);
  return Status::ok();
}

StatusOr<std::shared_ptr<Sema::ModuleTemplates>>
Sema::decodeTemplates(std::span<const uint8_t> bytes,
                      const std::string &canonical) {
  StatusOr<pkm::Templates> read = pkm::readTemplates(bytes);
  if (!read)
    return read.status();
  pkm::Templates *t = &*read;
  auto ctx = std::make_shared<ast::ASTContext>();
  ast::interchange::ReadError err;
  ast::TranslationUnit *tu = ast::interchange::read(
      t->Ast, *ctx, err, ast::interchange::Origin::Templates);
  if (!tu)
    return Status::error("TMPL: the bodies do not read: " + err.str());
  if (!tu->getImports().empty() || !tu->getClassDecls().empty() ||
      !tu->getFuncDecls().empty() || !tu->getEnumDecls().empty() ||
      !tu->getStructDecls().empty())
    return Status::error("TMPL: the bodies hold more than templates");
  auto mt = std::make_shared<ModuleTemplates>();
  mt->Module = canonical;
  mt->Uses.emplace_back(canonical, "");
  // The modules the bodies use besides this one, each once (as
  // encodeTemplates lists them): no compilation writes the module among
  // them, nor one twice.
  for (std::string &u : t->Uses) {
    if (std::any_of(mt->Uses.begin(), mt->Uses.end(),
                    [&](const auto &use) { return use.first == u; }))
      return Status::error(
          "TMPL: module '" + u + "' is " +
          (u == canonical ? "the module itself" : "named twice") +
          " among the modules its bodies use");
    mt->Uses.emplace_back(std::move(u), "");
  }
  // Each qualifier once, of one of those modules.
  for (auto &[q, module] : t->Qualifiers) {
    if (!mt->Qualifiers.emplace(q, module).second)
      return Status::error("TMPL: qualifier '" + q + "' is named twice");
    if (module == canonical ||
        std::none_of(mt->Uses.begin(), mt->Uses.end(),
                     [&](const auto &use) { return use.first == module; })) {
      std::string msg = "TMPL: qualifier '" + q + "' names module '";
      msg += module;
      msg += "', which is no module its bodies use";
      return Status::error(msg);
    }
  }
  mt->Classes = tu->getGenericClassDecls();
  mt->Functions = tu->getGenericFuncDecls();
  mt->Structs = tu->getGenericStructDecls();
  mt->Enums = tu->getGenericEnumDecls();
  // The module's own traits, which its bounds and `is` lists name.
  mt->Traits = tu->getTraitDecls();
  // A template's type parameters, and a block's, are as its module's
  // source has them (registerGenericTemplates): none named twice, and a
  // block names as many as its template has.  An instance reads its
  // arguments by them.
  auto twice = [](const std::vector<const std::string *> &params)
      -> const std::string * {
    for (size_t i = 0; i < params.size(); ++i)
      for (size_t j = 0; j < i; ++j)
        if (*params[i] == *params[j])
          return params[i];
    return nullptr;
  };
  auto checkTemplate = [&](const char *kind, const std::string &name,
                           const std::vector<const std::string *> &params) {
    if (params.empty())
      return Status::error("TMPL: generic " + std::string(kind) + " '" + name +
                           "' has no type parameter");
    if (const std::string *p = twice(params))
      return Status::error("TMPL: duplicate type parameter '" + *p +
                           "' in generic " + kind + " '" + name + "'");
    return Status::ok();
  };
  for (const ast::ClassDecl *cd : mt->Classes)
    if (Status s = checkTemplate("class", cd->getName(), cd->getTypeParams());
        !s)
      return s;
  for (const ast::StructDecl *sd : mt->Structs)
    if (Status s = checkTemplate("struct", sd->getName(), sd->getTypeParams());
        !s)
      return s;
  for (const ast::EnumDecl *ed : mt->Enums)
    if (Status s = checkTemplate("enum", ed->getName(), ed->getTypeParams());
        !s)
      return s;
  for (const ast::FuncDecl *fd : mt->Functions)
    if (Status s =
            checkTemplate("function", fd->getName(), fd->getTypeParams());
        !s)
      return s;
  const auto &impls = tu->getImplDecls();
  if (impls.size() != t->Impls.size())
    return Status::error("TMPL: " + std::to_string(impls.size()) +
                         " 'impl' blocks for " +
                         std::to_string(t->Impls.size()) + " owners");
  for (size_t i = 0; i < impls.size(); ++i) {
    const pkm::Templates::Impl &owner = t->Impls[i];
    if (owner.Kind == pkm::Templates::OwnerKind::Type) {
      // A block of a type that is not generic holds only what is.
      if (!impls[i]->getTypeParams().empty() || impls[i]->getTrait() ||
          std::any_of(impls[i]->getMethods().begin(),
                      impls[i]->getMethods().end(),
                      [](const ast::FuncDecl *fn) {
                        return fn->getTypeParams().empty();
                      }))
        return Status::error("TMPL: 'impl' block " + std::to_string(i) +
                             " of a type holds more than its generic methods");
      mt->MemberImpls.push_back(impls[i]);
      continue;
    }
    const bool isClass = owner.Kind == pkm::Templates::OwnerKind::Class;
    const bool isEnum = owner.Kind == pkm::Templates::OwnerKind::Enum;
    const size_t n = isClass  ? mt->Classes.size()
                     : isEnum ? mt->Enums.size()
                              : mt->Structs.size();
    if (owner.Owner >= n)
      return Status::error("TMPL: 'impl' block " + std::to_string(i) +
                           " names template " + std::to_string(owner.Owner) +
                           " of " + std::to_string(n));
    const ast::Decl *d =
        isClass  ? static_cast<const ast::Decl *>(mt->Classes[owner.Owner])
        : isEnum ? static_cast<const ast::Decl *>(mt->Enums[owner.Owner])
                 : mt->Structs[owner.Owner];
    const std::vector<const std::string *> &want =
        isClass  ? mt->Classes[owner.Owner]->getTypeParams()
        : isEnum ? mt->Enums[owner.Owner]->getTypeParams()
                 : mt->Structs[owner.Owner]->getTypeParams();
    const std::string &name = isClass  ? mt->Classes[owner.Owner]->getName()
                              : isEnum ? mt->Enums[owner.Owner]->getName()
                                       : mt->Structs[owner.Owner]->getName();
    const char *kind = isClass ? "class" : isEnum ? "enum" : "struct";
    const auto &params = impls[i]->getTypeParams();
    if (params.size() != want.size()) {
      std::string msg = "TMPL: 'impl " + name;
      msg += "' names ";
      msg += std::to_string(params.size());
      msg += " type parameter(s); generic ";
      msg += kind;
      msg += " '";
      msg += name;
      msg += "' has ";
      msg += std::to_string(want.size());
      return Status::error(msg);
    }
    if (const std::string *p = twice(params))
      return Status::error("TMPL: duplicate type parameter '" + *p +
                           "' in 'impl' block for '" + name + "'");
    if (Status s = checkFileBlock(*impls[i], kind, name, *mt); !s)
      return s;
    mt->Impls[d].push_back(impls[i]);
  }
  // The blocks the templates' `is` lists stand for, where the module had
  // them (encodeTemplates left them out).
  auto remake = [&](const ast::Decl *d) {
    if (!ast::traitListOf(d).empty())
      mt->Impls[d] = ast::listImpls(*ctx, mt->Impls[d], {d});
  };
  for (const ast::ClassDecl *cd : mt->Classes)
    remake(cd);
  for (const ast::StructDecl *sd : mt->Structs)
    remake(sd);
  for (const ast::EnumDecl *ed : mt->Enums)
    remake(ed);
  mt->File = std::move(t->File);
  mt->Owner = std::move(ctx);
  return mt;
}

bool Sema::injectHidden(const ModuleInfo &info, const std::string &canonical,
                        ast::SourceLocation loc) {
  if (!HiddenModules.insert(canonical).second)
    return true;
  const std::string q = hiddenQualifier(canonical);
  return injectModule(info, q, q, canonical, loc);
}

bool Sema::injectTemplates(const ModuleInfo &info, const std::string &qualifier,
                           const std::string &fullModulePath,
                           ast::SourceLocation loc) {
  const ModuleTemplates &mt = *info.Templates;
  bool ok = true;
  // The bodies name what the module and its imports declare by their
  // hidden qualifiers.
  for (const auto &[canonical, path] : mt.Uses) {
    const ModuleInfo *used = &info;
    if (canonical != mt.Module) {
      auto it = ModuleCache.find(path);
      if (it == ModuleCache.end()) {
        error(loc, "internal compiler error: module '" + canonical +
                       "', which the templates of module '" + mt.Module +
                       "' use, was not loaded");
        ok = false;
        continue;
      }
      used = &it->second;
    }
    if (!injectHidden(*used, canonical, loc))
      ok = false;
  }
  for (const std::string &q :
       {qualifier, fullModulePath, hiddenQualifier(mt.Module)}) {
    // A private template is reachable under the hidden qualifier only.
    const bool hidden = q == hiddenQualifier(mt.Module);
    for (auto *cd : mt.Classes)
      if (hidden || !names::isModulePrivateName(cd->getName()))
        ClassTemplates[q + names::kQualSep + cd->getName()] = cd;
    for (auto *fn : mt.Functions)
      if (hidden || !names::isModulePrivateName(fn->getName()))
        FuncTemplates[q + names::kQualSep + fn->getName()] = fn;
    for (auto *sd : mt.Structs)
      if (hidden || !names::isModulePrivateName(sd->getName()))
        StructTemplates[q + names::kQualSep + sd->getName()] = sd;
    for (auto *ed : mt.Enums)
      if (hidden || !names::isModulePrivateName(ed->getName()))
        EnumTemplates[q + names::kQualSep + ed->getName()] = ed;
  }
  for (auto *cd : mt.Classes)
    ForeignTemplates[cd] = &mt;
  for (auto *sd : mt.Structs)
    ForeignTemplates[sd] = &mt;
  for (auto *ed : mt.Enums)
    ForeignTemplates[ed] = &mt;
  for (const auto &[cd, impls] : mt.Impls) {
    TemplateImpls[cd] = impls;
    // Their generic methods and generic `static fn`s (#353): templates of
    // the type's template, as in the module that declares them.
    const ast::TypeParamBounds *ownerBounds = nullptr;
    if (const auto *c = ast::dyn_cast<ast::ClassDecl>(cd))
      ownerBounds = &c->getTypeParamBounds();
    else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(cd))
      ownerBounds = &sd->getTypeParamBounds();
    else if (const auto *ed = ast::dyn_cast<ast::EnumDecl>(cd))
      ownerBounds = &ed->getTypeParamBounds();
    for (ast::ImplDecl *im : impls)
      for (ast::FuncDecl *fn : im->getMethods())
        if (!fn->getTypeParams().empty() && !MethodTemplateParams.count(fn)) {
          noteMethodTemplate(fn, im, ownerBounds);
          TemplateMethodTemplates[cd].push_back({fn, im});
          ForeignTemplates[fn] = &mt;
        }
  }
  for (auto *fn : mt.Functions)
    ForeignTemplates[fn] = &mt;
  // And those of its types that are not generic, by the type's name.
  for (ast::ImplDecl *im : mt.MemberImpls)
    for (ast::FuncDecl *fn : im->getMethods()) {
      noteMethodTemplate(fn, im, nullptr);
      MethodTemplates[im->getTypeName()][fn->getName()] =
          MethodTemplate{fn, im};
      ForeignTemplates[fn] = &mt;
    }
  return ok;
}

// -- Copies of the instantiations imported modules export
//
// A module's interface gives the instantiations of templates it names (the
// `List<Str>` `collections::split` returns), and an importer uses that
// module's copy, which the program links, rather than making its own.  Its
// methods are compiled there, but each is its template's body with the
// instantiation's type arguments: an importer that sees the template (in
// that module's TMPL) checks a copy where its own code would have made its
// own instantiation, for the lowering to read what the methods do
// (LoweringHolds.cpp), the same for the module's copy as for its own.
// Nothing of the copy is lowered or exported.

void Sema::copyImportedInstance(ast::Type *type, ast::SourceLocation loc) {
  auto *st = ast::dyn_cast<ast::StructType>(type);
  auto *ct = ast::dyn_cast<ast::ClassType>(type);
  if (!st && !ct)
    return;
  const std::string &name = st ? st->getName() : ct->getName();
  if (name.find('<') == std::string::npos || !ImportedTypeOrigins.count(name) ||
      !CopiedInstances.insert(name).second)
    return;
  // This module's own instantiation of another module's template is its
  // copy, lowered here.
  auto named = [&](const auto *decl) { return decl->getName() == name; };
  if (std::any_of(ForeignInstantiatedStructDecls.begin(),
                  ForeignInstantiatedStructDecls.end(), named) ||
      std::any_of(ForeignInstantiatedClassDecls.begin(),
                  ForeignInstantiatedClassDecls.end(), named))
    return;
  seeTemplatesOf(ImportedTypeOrigins.at(name), loc);
  const ast::StructDecl *structTmpl = nullptr;
  const ast::ClassDecl *classTmpl = nullptr;
  std::vector<ast::Type *> args;
  if (const StructInstantiationInfo *info =
          st ? structInstantiationInfo(st) : nullptr) {
    structTmpl = info->Template;
    args = info->Args;
  } else if (const InstantiationInfo *info =
                 ct ? instantiationInfo(ct) : nullptr) {
    classTmpl = info->Template;
    args = info->Args;
  }
  const ast::Decl *tmpl =
      structTmpl ? static_cast<const ast::Decl *>(structTmpl) : classTmpl;
  const ModuleTemplates *origin = tmpl ? foreignOrigin(tmpl) : nullptr;
  if (!origin)
    return;
  const std::vector<const std::string *> &params =
      structTmpl ? structTmpl->getTypeParams() : classTmpl->getTypeParams();
  Subst subst;
  for (size_t i = 0; i < args.size(); ++i)
    subst[*params[i]] = args[i];
  ast::ASTCloner cloner(Ctx, std::move(subst), nullptr, /*foreign=*/true);
  cloner.recordWrittenDecls(WrittenDecls);
  PendingInstantiation pending;
  if (structTmpl)
    pending.Struct =
        cloner.cloneStructDecl(const_cast<ast::StructDecl *>(structTmpl), name);
  else
    pending.Class =
        cloner.cloneClassDecl(const_cast<ast::ClassDecl *>(classTmpl), name);
  // What its fields write, as populateClassType and populateStructType note
  // it for an instance of this module's own (Sema::typeIsParam): the type
  // comes from the module's interface, and neither runs for the copy.
  for (const ast::VarDecl *field :
       structTmpl ? pending.Struct->getFields() : pending.Class->getFields())
    noteFieldWritten(name, field, /*instance=*/true);
  std::vector<ast::FuncDecl *> methods =
      structTmpl ? pending.Struct->getMethods() : pending.Class->getMethods();
  const size_t cloned = methods.size();
  const InstantiationFrame request = frameAt(name, loc);
  InstantiationStack.push_back(request);
  const InstantiatingTemplate self{
      tmpl, structTmpl ? &pending.Struct->getName() : &pending.Class->getName(),
      nullptr};
  InstantiatingTemplates.push_back(self);
  bool ok;
  {
    OriginSource inOrigin(*this, origin);
    InstanceCode instance(*this, &args);
    ok = copiedMethods(tmpl, args, type, methods);
  }
  InstantiatingTemplates.pop_back();
  InstantiationStack.pop_back();
  if (!ok)
    return;
  for (size_t i = cloned; i < methods.size(); ++i) {
    if (pending.Struct)
      pending.Struct->addMethod(methods[i]);
    else
      pending.Class->addMethod(methods[i]);
  }
  if (pending.Struct)
    ImportedInstanceStructDecls.push_back(pending.Struct);
  else
    ImportedInstanceClassDecls.push_back(pending.Class);
  pending.Name = name;
  pending.Depth = instantiationDepth() + 1;
  pending.RequestLoc = loc;
  pending.Origin = origin;
  pending.RequestFile = request.File;
  pending.RequestLines = request.Lines;
  for (const std::string *p : params)
    pending.TypeParams.insert(*p);
  pending.Args = args;
  pending.Templates = InstantiatingTemplates;
  pending.Templates.push_back(self);
  pending.Frames = InstantiationStack;
  PendingInstantiations.push_back(std::move(pending));
  // What letting go of one lets go of is read from what its fields hold.
  if (st)
    for (size_t i = 0; i < st->getNumFields(); ++i)
      copyImportedParts(st->getElementType(i), loc);
  for (ast::ClassType *c = ct; c && !c->isBuiltin(); c = c->getSuperClass())
    for (const auto &[field, fieldTy] : c->getFields())
      copyImportedParts(fieldTy, loc);
}

// The module of an instantiation's template may be one this module neither
// imports nor sees through an import's templates: an import's interface
// gives an instantiation of a template of a module that import imports
// (`fn make() -> cells::Cell<Str>`).  That module is a dependency of the
// import, which the import's own resolution located and loaded already,
// and the import's interface records the hashes of its interface and its
// templates (docs/design/pkm.md §2.3): seeing its templates here looks up
// no module the program does not link, and this module's cache entry
// tracks them through the import's.
void Sema::seeTemplatesOf(const std::string &canonical,
                          ast::SourceLocation loc) {
  if (HiddenModules.count(canonical) ||
      (FailedModules && FailedModules->count(canonical)))
    return;
  const bool system = canonical.starts_with(names::kQualSep);
  LocatedModule located;
  if (!locateModule(canonical, system, system ? canonical.substr(2) : canonical,
                    loc, located))
    return;
  if (const ModuleInfo *info = loadModule(canonical, located, loc))
    injectHidden(*info, canonical, loc);
}

void Sema::copyImportedParts(ast::Type *type, ast::SourceLocation loc) {
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(type))
    return copyImportedParts(ot->getInnerType(), loc);
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(type))
    return copyImportedParts(ft->getElementType(), loc);
  if (auto *et = ast::dyn_cast<ast::EnumType>(type)) {
    for (size_t i = 0; i < et->getNumVariants(); ++i)
      if (ast::StructType *p = et->getPayload(i))
        for (size_t j = 0; j < p->getNumFields(); ++j)
          copyImportedParts(p->getElementType(j), loc);
    return;
  }
  if (ast::isa<ast::StructType>(type) || ast::isa<ast::ClassType>(type))
    return copyImportedInstance(type, loc);
  if (auto *tt = ast::dyn_cast<ast::TupleType>(type))
    for (ast::Type *e : tt->getElementTypes())
      copyImportedParts(e, loc);
}

bool Sema::copiedMethods(const ast::Decl *tmpl,
                         const std::vector<ast::Type *> &args, ast::Type *type,
                         std::vector<ast::FuncDecl *> &methods) {
  if (auto it = TemplateImpls.find(tmpl); it != TemplateImpls.end())
    for (ast::ImplDecl *im : it->second) {
      Subst subst;
      for (size_t i = 0; i < args.size(); ++i)
        subst[*im->getTypeParams()[i]] = args[i];
      ast::ASTCloner cloner(Ctx, std::move(subst), nullptr, /*foreign=*/true);
      cloner.recordWrittenDecls(WrittenDecls);
      if (const auto *cd = ast::dyn_cast<ast::ClassDecl>(tmpl))
        cloner.writeParamsAs(im->getTypeParams(), cd->getTypeParams());
      else if (const auto *sd = ast::dyn_cast<ast::StructDecl>(tmpl))
        cloner.writeParamsAs(im->getTypeParams(), sd->getTypeParams());
      for (ast::FuncDecl *fn :
           cloner.cloneImplDecl(im, typeName(type))->getMethods())
        if (!fn->isStatic()) // the module's function `Type::name`
          methods.push_back(fn);
    }
  const bool written =
      std::any_of(methods.begin(), methods.end(), [](const ast::FuncDecl *fn) {
        return fn->getName() == names::kMethodInit;
      });
  if (!written) {
    auto *ct = ast::dyn_cast<ast::ClassType>(type);
    methods.push_back(ct ? defaultInit(ct, tmpl->getLocation())
                         : defaultInit(ast::cast<ast::StructType>(type),
                                       tmpl->getLocation()));
  }
  bool ok = true;
  for (ast::FuncDecl *fn : methods) {
    if (!methodOf(type, fn->getName()))
      return false;
    DeclaringDefaultInit = !written && fn == methods.back();
    const bool declared =
        declareMethod(fn, type, nullptr, ast::MethodDecl::None, ok) != nullptr;
    DeclaringDefaultInit = false;
    if (!declared)
      return false;
  }
  return ok;
}

bool Sema::checkUnambiguousImport(const std::string &name,
                                  ast::SourceLocation loc) {
  auto it = AmbiguousImportedFns.find(name);
  if (it == AmbiguousImportedFns.end())
    return true;
  error(loc, it->second);
  return false;
}

bool Sema::checkVariantNotAFunction(const std::string &owner,
                                    const std::string &variant,
                                    ast::SourceLocation loc) {
  // `lib::Node::A`: a variant of module `lib`'s enum, and under the full
  // path of module `lib::Node` (not given an alias) its function.
  const std::string name = owner + names::kQualSep + variant;
  auto b = ImportedFnBindings.find(name);
  if (b == ImportedFnBindings.end() || !b->second.ViaPath || b->second.Yields)
    return true;
  const ast::EnumType *et = Ctx.lookupEnumType(owner);
  if (!et || et->findVariant(variant) < 0)
    return true;
  const std::string &module = b->second.Module;
  error(loc, "'" + displayName(name) + "' is ambiguous: it names variant '" +
                 variant + "' of enum '" + displayName(owner) + "' and '" +
                 b->second.Name + "' of module '" + module + "'; import '" +
                 module + "' with an alias ('import " + module +
                 " as ...;') to tell them apart");
  return false;
}

// -- processImport

void Sema::claimImportQualifiers(
    const std::vector<ast::ImportDecl *> &imports) {
  for (const ast::ImportDecl *imp : imports)
    for (const auto &m : imp->getModules()) {
      const std::string path = imp->modulePath(m);
      const std::string canonical =
          module_name::canonicalImportName(path, imp->isSystem());
      ClaimedImportQualifiers.try_emplace(m.qualifier(), canonical);
      if (!imp->isSystem())
        ClaimedImportQualifiers.try_emplace(path, canonical);
    }
}

bool Sema::processImport(ast::ImportDecl *node) {
  const bool isSystem = node->isSystem();
  bool ok = true;
  for (auto &m : node->getModules()) {
    const std::string fullPath = node->modulePath(m);
    const std::string &qualifier = m.qualifier();
    const std::string canonical =
        module_name::canonicalImportName(fullPath, isSystem);
    // The full path qualifies the module too, but a system import's yields
    // to an import that claims it for another module (OD-8): with
    // `import ::math as cmath;`, `import math as mine;` binds `math`.
    auto claim = ClaimedImportQualifiers.find(fullPath);
    const bool pathYields = isSystem &&
                            claim != ClaimedImportQualifiers.end() &&
                            claim->second != canonical;
    const std::string &pathQualifier = pathYields ? qualifier : fullPath;
    // The names a failed import binds are poisoned: their uses were reported
    // with the import (#119).
    // (A name that already names another module keeps it.)
    auto poison = [&] {
      for (const std::string *name : {&qualifier, &pathQualifier}) {
        auto it = ImportQualifiers.find(*name);
        if (it == ImportQualifiers.end() || it->second.Module == canonical)
          FailedImportQualifiers.insert(*name);
      }
      ok = false;
    };
    // A module that already failed in this compilation was reported where
    // it failed; this import adds a note, not the same errors again (#132).
    if (FailedModules && FailedModules->count(canonical)) {
      Diags.note(node->getLocation(),
                 "module '" + canonical +
                     "' failed to load; its errors are reported above");
      ++RepeatedImportFailures;
      poison();
      continue;
    }
    // The module is located and loaded one import deeper than this one.
    ImportLevel level(ImportDepth);
    if (importTooDeep(canonical, node->getLocation())) {
      if (FailedModules)
        FailedModules->insert(canonical);
      poison();
      continue;
    }
    LocatedModule located;
    if (!locateModule(canonical, isSystem, fullPath, node->getLocation(),
                      located)) {
      if (FailedModules)
        FailedModules->insert(canonical);
      poison();
      continue;
    }
    ModulePaths[canonical] = located.Path;
    // The names this import binds must not already name another module.
    bool clash = false;
    for (const std::string *name : {&qualifier, &pathQualifier}) {
      auto [it, fresh] =
          ImportQualifiers.try_emplace(*name, ImportQualifier{canonical});
      if (fresh || it->second.Module == canonical)
        continue;
      // Each module by its canonical name: `::io` for a system module.
      error(node->getLocation(),
            "import of module '" + canonical + "': qualifier '" + *name +
                "' already names module '" + it->second.Module +
                "' (give one of them an alias with 'as')");
      clash = true;
      break;
    }
    if (clash) {
      poison();
      continue;
    }
    const ModuleInfo *info =
        loadModule(canonical, located, node->getLocation());
    if (!info || !injectModule(*info, qualifier, pathQualifier, canonical,
                               node->getLocation(),
                               /*aliased=*/!isSystem && !m.Alias->empty()))
      poison();
  }
  return ok;
}

} // namespace sema
} // namespace paykan
