// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0

#include "Parser.h"

#include "ASTClone.h"
#include "Names.h"
#include "paykan/Frontend.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <iostream>
#include <utility>

namespace paykan::frontend::recursive_descent {

using namespace paykan::ast;

namespace {

/// Why a lambda's parameter needs a type: an untyped parameter is a type
/// parameter of its own.
constexpr const char *kLambdaUntyped =
    "a lambda cannot have type parameters of its own";

// The nesting limit is frontend::kMaxNesting.  Recursive descent uses the
// native stack, so pathological inputs (a fuzzer's `((((((...`) are rejected
// with a diagnostic instead of overflowing it.  One level costs under 2 KiB of
// stack in an unoptimised build (a few frames per level), so 512 levels stay
// well inside the 8 MiB main-thread stack even with a sanitizer's larger
// frames.

/// `<T is Named & Into<int>, U>`, the type parameters @p params with their
/// @p bounds as they are written, or nothing when there are none: a
/// declaration's header in a message.
std::string typeParamsSpelling(const std::vector<const std::string *> &params,
                               const TypeParamBounds &bounds) {
  std::string out;
  for (size_t i = 0; i < params.size(); ++i) {
    (out += i ? ", " : "<") += *params[i];
    if (i < bounds.size())
      for (size_t j = 0; j < bounds[i].size(); ++j)
        (out += j ? " & " : " is ") += typeName(bounds[i][j]);
  }
  return params.empty() ? out : out + ">";
}

/// Build the ImportDecl for `import [::]a::b::name [as alias];`.  The path is
/// split at its last "::" into the base path ("a::b", empty when there is no
/// separator) and the module name ("name").
ImportDecl *makeSingleImport(ASTContext &C, SourceLocation loc,
                             const std::string &path, const std::string &alias,
                             bool isSystem) {
  auto sep = path.rfind("::");
  std::string base = (sep == std::string::npos) ? "" : path.substr(0, sep);
  std::string name = (sep == std::string::npos) ? path : path.substr(sep + 2);
  return C.make<ImportDecl>(
      loc, C.intern(base), isSystem,
      std::vector<ImportDecl::Module>{{&C.intern(name), &C.intern(alias)}});
}

/// Build the ImportDecl for `import [::]base::{a, b as c};` (base may be
/// empty for `import ::{...};`).
ImportDecl *
makeImportList(ASTContext &C, SourceLocation loc, const std::string &base,
               const std::vector<std::pair<std::string, std::string>> &mods,
               bool isSystem) {
  std::vector<ImportDecl::Module> ms;
  ms.reserve(mods.size());
  for (const auto &[name, alias] : mods)
    ms.push_back({&C.intern(name), &C.intern(alias)});
  return C.make<ImportDecl>(loc, C.intern(base), isSystem, std::move(ms));
}

/// The levels of nesting the type @p ty spans as its AST shows them
/// (docs/grammar.md section 9): one for a type application's arguments, a
/// tuple type's elements, a function type's parameters and its result, and
/// one for each type suffix around the type it wraps.  A qualifier, `atomic`
/// and a task's type are no level of their own: the levels are the type's
/// they qualify (`List<shared B<int>>` is two deep).  Recursion over a type
/// the parser built within the nesting limit.
unsigned typeLevels(const Type *ty) {
  auto deepest = [](const std::vector<Type *> &types) {
    unsigned d = 0;
    for (const Type *t : types)
      d = std::max(d, typeLevels(t));
    return d;
  };
  if (auto *a = dyn_cast<ArrayType>(ty))
    return 1 + typeLevels(a->getElementType());
  if (auto *a = dyn_cast<FixedArrayType>(ty))
    return 1 + typeLevels(a->getElementType());
  if (auto *o = dyn_cast<OptionalType>(ty))
    return 1 + typeLevels(o->getInnerType());
  if (auto *t = dyn_cast<TupleType>(ty))
    return 1 + deepest(t->getElementTypes());
  if (auto *g = dyn_cast<GenericType>(ty))
    return 1 + deepest(g->getArgs());
  if (auto *f = dyn_cast<FunctionType>(ty))
    return 1 + std::max(deepest(f->getParamTypes()),
                        typeLevels(f->getReturnType()));
  // A result is a level over its success and over each member.
  if (auto *f = dyn_cast<FallibleType>(ty))
    return 1 + std::max(typeLevels(f->getSuccessType()),
                        deepest(f->getErrorTypes()));
  if (auto *q = dyn_cast<QualifiedType>(ty))
    return q->getInnerType() ? typeLevels(q->getInnerType()) : 0;
  if (auto *a = dyn_cast<AtomicType>(ty))
    return typeLevels(a->getInnerType());
  if (auto *t = dyn_cast<TaskType>(ty))
    return t->getInnerType() ? typeLevels(t->getInnerType()) : 0;
  return 0;
}

bool isLiteralToken(Tok k) {
  return k == Tok::Int || k == Tok::Float || k == Tok::KwTrue ||
         k == Tok::KwFalse || k == Tok::Char || k == Tok::String ||
         k == Tok::KwNone;
}

} // namespace

// -- Construction

Parser::Parser(ASTContext &ctx, std::string_view source,
               sema::DiagEngine *diags)
    : Ctx(ctx), Diags(diags),
      TheLexer(source, [this](SourceLocation loc, const std::string &msg) {
        // Lexical errors are real whatever the parser is doing, including
        // while it scans ahead speculatively: report them unconditionally.
        // The token being lexed now (the next one in the buffer) is the
        // first one after the bad text, which is dropped (an out-of-range
        // integer is kept, as 0): a syntax error there is a follow-on.
        // The lexer runs ahead of the parser (lookahead, speculation), so
        // the error is held until the parser reaches that token, keeping
        // diagnostics in source order (flushLexErrors).
        LexErrorTokens.push_back(Buf.size());
        PendingLexErrors.push_back({Buf.size(), loc, msg});
      }) {}

void Parser::flushLexErrors(size_t upTo) {
  size_t n = 0;
  for (; n < PendingLexErrors.size() && PendingLexErrors[n].Token <= upTo; ++n)
    report(PendingLexErrors[n].Loc, PendingLexErrors[n].Msg);
  PendingLexErrors.erase(PendingLexErrors.begin(),
                         PendingLexErrors.begin() + static_cast<long>(n));
}

ParseOutput parseSource(ASTContext &ctx, std::string_view source,
                        sema::DiagEngine *diags) {
  Parser p(ctx, source, diags);
  ParseOutput out;
  out.Root = p.parseTranslationUnit();
  p.flushLexErrors(Parser::kNoToken); // whatever the parser did not reach
  out.ErrorCount = p.getErrorCount();
  return out;
}

unsigned dumpTokens(std::string_view source, std::ostream &os,
                    sema::DiagEngine *diags) {
  unsigned errors = 0;
  Lexer lexer(source, [&](SourceLocation loc, const std::string &msg) {
    ++errors;
    if (diags)
      diags->error(loc, msg);
    else
      std::cerr << "error @" << loc.getLineStart() << "."
                << loc.getColumnStart() << ": " << msg << "\n";
  });
  for (;;) {
    Token t = lexer.next();
    os << t.Loc.getLineStart() << ":" << t.Loc.getColumnStart() << "-"
       << t.Loc.getLineEnd() << ":" << t.Loc.getColumnEnd() << " "
       << tokenKindName(t.Kind);
    if (!t.Text.empty())
      os << " " << t.Text;
    os << "\n";
    if (t.Kind == Tok::Eof)
      return errors;
  }
}

// -- Token stream

const Token &Parser::peek(size_t k) {
  while (Pos + k >= Buf.size()) {
    if (!Buf.empty() && Buf.back().Kind == Tok::Eof)
      return Buf.back();
    Buf.push_back(TheLexer.next());
  }
  return Buf[Pos + k];
}

const Token &Parser::consume() {
  const Token &t = peek();
  if (t.Kind != Tok::Eof) {
    PrevEnd = t.Loc;
    ++Pos;
  }
  return t;
}

bool Parser::accept(Tok k) {
  if (!at(k))
    return false;
  consume();
  return true;
}

bool Parser::expect(Tok k, const char *context) {
  if (accept(k))
    return true;
  std::string msg = std::string("expected ") + describe(k);
  if (context)
    msg += std::string(" ") + context;
  errorAtCurrent(msg);
  return false;
}

bool Parser::expectCloseBrace(const char *context, SourceLocation open) {
  if (accept(Tok::RBrace))
    return true;
  if (errorAtCurrent(std::string("expected '}' ") + context) && Diags)
    Diags->note(open, "to match this '{'");
  return false;
}

bool Parser::expectCloseTypeArgs() {
  if (Speculating || !at(Tok::GreaterEq))
    return expect(Tok::Greater, "to close the type argument list");
  // Split the `>=` where it stands: the `>` is consumed, and the token
  // becomes the `=` after it, or `=>` with a `>` directly after that.
  Token &t = Buf[Pos];
  const SourceLocation loc = t.Loc;
  PrevEnd = SourceLocation(loc.getLineStart(), loc.getColumnStart(),
                           loc.getLineStart(), loc.getColumnStart() + 1);
  t.Loc = SourceLocation(loc.getLineStart(), loc.getColumnStart() + 1,
                         loc.getLineEnd(), loc.getColumnEnd());
  t.Text = t.Text.substr(1);
  ++t.Offset;
  t.Kind = Tok::Assign;
  const size_t eqOffset = t.Offset;
  const Token &after = peek(1); // may grow Buf: `t` is not used past here
  if (after.Kind == Tok::Greater && after.Offset == eqOffset + 1) {
    Token &eq = Buf[Pos];
    const Token &gt = Buf[Pos + 1];
    const SourceLocation end = gt.Loc;
    // Views into one source buffer: from the `=` through the `>`.
    const char *first = eq.Text.data();
    const char *last = gt.Text.data() + gt.Text.size();
    eq.Kind = Tok::FatArrow;
    eq.Text = std::string_view(first, static_cast<size_t>(last - first));
    eq.Loc = SourceLocation(eq.Loc.getLineStart(), eq.Loc.getColumnStart(),
                            end.getLineEnd(), end.getColumnEnd());
    Buf.erase(Buf.begin() + static_cast<std::ptrdiff_t>(Pos + 1));
    // A lexical error's token index past the erased one moves down with it.
    for (size_t &i : LexErrorTokens)
      if (i > Pos + 1)
        --i;
  }
  return true;
}

bool Parser::enterNesting() {
  if (++Depth > kMaxNesting) {
    error(cur().Loc, "nesting too deep (more than " +
                         std::to_string(kMaxNesting) + " levels)");
    --Depth;
    return false;
  }
  return true;
}

Parser::ChainScope::ChainScope(Parser &p)
    : P(p), Outer(std::exchange(p.ChainHeight, 0)) {}

Parser::ChainScope::~ChainScope() {
  P.ChainHeight = std::max(Outer, P.ChainHeight);
}

unsigned Parser::ChainScope::take() { return std::exchange(P.ChainHeight, 0); }

void Parser::ChainScope::finish(unsigned height) { P.ChainHeight = height; }

bool Parser::checkChain(unsigned height, SourceLocation at) {
  if (height <= kMaxChain)
    return true;
  error(at, "nesting too deep (more than " + std::to_string(kMaxChain) +
                " levels)");
  return false;
}

// -- Diagnostics

void Parser::error(SourceLocation loc, const std::string &msg) {
  if (Speculating)
    return;
  flushLexErrors(Pos); // the lexical errors before this point come first
  report(loc, msg);
}

void Parser::error(SourceLocation loc, const char *msg) {
  error(loc, std::string(msg));
}

void Parser::report(SourceLocation loc, const std::string &msg) {
  ++ErrorCount;
  if (Diags) {
    Diags->error(loc, msg);
  } else {
    std::cerr << "error @" << loc.getLineStart() << "." << loc.getColumnStart()
              << "-" << loc.getLineEnd() << "." << loc.getColumnEnd() << ": "
              << sema::DiagEngine::printed(msg) << "\n";
  }
}

bool Parser::errorAtCurrent(const char *expected) {
  return errorAtCurrent(std::string(expected));
}

bool Parser::errorAtCurrent(const std::string &expected) {
  if (Speculating)
    return false;
  // A `>` directly followed by `>` or `>=` reads as `>>` or `>>=`
  // (binaryOperatorAt).  Found before cur(): peek() may grow Buf.
  const Tok glued = nextIsGlued() ? kind(1) : Tok::Eof;
  const Token &t = cur();
  // Each error recovery resumes at a later token, so a second syntax error
  // at the same token (an unclosed block at end of file, reported once per
  // open block) and one right after a lexical error (where the dropped text
  // left a hole in the token stream) are follow-ons of the first.  The file
  // has failed already either way.
  if (Pos == LastSyntaxError ||
      std::find(LexErrorTokens.begin(), LexErrorTokens.end(), Pos) !=
          LexErrorTokens.end())
    return false;
  LastSyntaxError = Pos;
  std::string found = describe(t.Kind);
  if (t.Kind == Tok::Ident)
    found += " '" + std::string(t.Text) + "'";
  else if (t.Kind == Tok::Greater && glued == Tok::Greater)
    found = "'>>'";
  else if (t.Kind == Tok::Greater && glued == Tok::GreaterEq)
    found = "'>>='";
  std::string hint;
  if (t.Kind == Tok::KwView || t.Kind == Tok::KwInout)
    hint = " (" + found +
           " only marks the type of a parameter or a local: 'fn f(x: " +
           std::string(t.Text) + " int)', 'y: " + std::string(t.Text) +
           " = x;'" +
           (t.Kind == Tok::KwView
                ? "; or a method that does not change 'self': 'view fn len()'"
                : "") +
           ")";
  else if (t.Kind == Tok::KwLet)
    hint = " ('let' only starts a local declaration: 'let x = 1;')";
  else if (t.Kind == Tok::KwWeak)
    hint = " ('weak' qualifies the type of a weak reference, a local or a "
           "class field: 'y: weak Point? = x;')";
  error(t.Loc, "unexpected " + found + "; " + expected + hint);
  return true;
}

// -- Error recovery
//
// Each level skips to a token that can start its next construct, matching
// braces on the way so that a broken nested block does not swallow the rest
// of the enclosing one.

void Parser::skipToTopLevelBoundary(size_t start) {
  skipRestOf(start, Skip::Item);
}

bool Parser::atBodilessDeclStart() {
  return at(Tok::KwClass) || at(Tok::KwTrait) || atWordImpl(true);
}

// An expression reads a block's `impl` as a name, and reports the
// error at the type's name after it (`g(1,` left unclosed before
// `impl Tag for A;`): the skip then starts inside the declaration.
bool Parser::inBodilessDecl() {
  if (atBodilessDeclStart())
    return true;
  if (Pos == 0 || (!at(Tok::Ident) && !at(Tok::Not)))
    return false;
  const Token &prev = Buf[Pos - 1];
  return prev.Kind == Tok::Ident && prev.Text == "impl";
}

void Parser::skipToMemberBoundary(size_t start) {
  skipRestOf(start, Skip::Member);
}

void Parser::skipToStatementBoundary(size_t start) {
  skipRestOf(start, Skip::Statement);
}

namespace {

// The brackets a skip has seen open, innermost last.  A `}` closes its `{`
// and any `(` or `[` left open inside it; a `)` or `]` that matches nothing
// is passed over.
struct OpenBrackets {
  std::vector<Tok> Open;
  unsigned Braces = 0;

  void push(Tok t) {
    Open.push_back(t);
    if (t == Tok::LBrace)
      ++Braces;
  }
  void close(Tok opener) {
    if (!Open.empty() && Open.back() == opener)
      Open.pop_back();
  }
  // At a `}`: false if it closes no `{` seen here (the enclosing one).
  bool closeBrace() {
    if (Braces == 0)
      return false;
    while (Open.back() != Tok::LBrace)
      Open.pop_back();
    Open.pop_back();
    --Braces;
    return true;
  }
  // Whether a `;` here ends the construct: in no block, and not in the
  // brackets of `[v; n]`.  One in `( )` does, so an unclosed `(` does not
  // swallow the statements after it.
  bool semiEnds() const {
    return Braces == 0 && (Open.empty() || Open.back() != Tok::LBracket);
  }
};

} // namespace

void Parser::skipRestOf(size_t start, Skip what) {
  // What the failed parse took: the brackets it left open, and whether it
  // already took the construct's last token (a check after the end failed).
  OpenBrackets b;
  bool ended = false, endedBlock = false;
  for (size_t i = start; i < Pos; ++i) {
    ended = endedBlock = false;
    switch (Buf[i].Kind) {
    case Tok::LParen:
    case Tok::LBracket:
    case Tok::LBrace:
      b.push(Buf[i].Kind);
      break;
    case Tok::RParen:
      b.close(Tok::LParen);
      break;
    case Tok::RBracket:
      b.close(Tok::LBracket);
      break;
    case Tok::RBrace:
      ended = endedBlock = b.closeBrace() && b.Open.empty();
      break;
    case Tok::Semi:
      ended = b.Open.empty();
      break;
    default:
      break;
    }
  }
  if (ended) {
    if (endedBlock && what == Skip::Statement)
      skipElseTail();
    return;
  }

  // Inside a body, a declaration that may end in `;` (a body left unclosed
  // before it) is skipped whole; at the top level it starts the next item.
  const bool inBody = what != Skip::Item;
  bool decl = inBody && inBodilessDecl();
  bool declBody = false; // in the braces of such a declaration
  for (;;) {
    if (inBody && b.Braces == 0 && atBodilessDeclStart())
      decl = true;
    switch (kind()) {
    case Tok::Eof:
      return;
    case Tok::KwView:
    case Tok::KwShared:
    case Tok::KwAtomic:
      if (what != Skip::Statement && b.Braces == 0 && atMethodStart())
        return;
      break;
    case Tok::KwFn:
      // Not at a lambda's or a function type's `fn(`.
      if (what != Skip::Statement && b.Braces == 0 && kind(1) != Tok::LParen)
        return;
      break;
    case Tok::KwStatic:
      if (what == Skip::Member && b.Braces == 0)
        return;
      break;
    case Tok::KwNative:
    case Tok::KwClass:
    case Tok::KwFinal:
    case Tok::KwStruct:
    case Tok::KwEnum:
    case Tok::KwTrait:
    case Tok::KwImport:
      if (what == Skip::Item && b.Braces == 0)
        return;
      break;
    case Tok::Ident:
      // `impl X`: a block.
      if (what == Skip::Item && b.Braces == 0 && atWordImpl(true))
        return;
      break;
    case Tok::Semi:
      if (b.semiEnds()) {
        consume();
        b.Open.clear();
        if (!decl)
          return;
        decl = false;
        continue;
      }
      break;
    case Tok::LParen:
    case Tok::LBracket:
      b.push(kind());
      break;
    case Tok::LBrace:
      if (b.Braces == 0) {
        declBody = decl; // its body: the braces delimit it
        decl = false;
      }
      b.push(Tok::LBrace);
      break;
    case Tok::RParen:
      b.close(Tok::LParen);
      break;
    case Tok::RBracket:
      b.close(Tok::LBracket);
      break;
    case Tok::RBrace:
      if (!b.closeBrace()) {
        if (inBody)
          return; // the enclosing block's
        break;    // a stray one: there is no enclosing block
      }
      if (b.Braces == 0 && declBody) {
        declBody = false; // on to the `;` or `}` after the declaration
        break;
      }
      if (b.Open.empty()) {
        consume();
        if (what == Skip::Statement)
          skipElseTail(); // a `;` after it is an empty statement
        else
          accept(Tok::Semi); // `fn f(x: ) => fn() { ... };`
        return;
      }
      break;
    default:
      break;
    }
    consume();
  }
}

void Parser::skipPastMatchingBrace() {
  for (unsigned depth = 1; depth > 0 && !at(Tok::Eof); consume()) {
    if (at(Tok::LBrace))
      ++depth;
    else if (at(Tok::RBrace))
      --depth;
  }
}

void Parser::skipToMatchingCloser() {
  for (unsigned depth = 0; !at(Tok::Eof); consume()) {
    switch (kind()) {
    case Tok::LParen:
    case Tok::LBracket:
    case Tok::LBrace:
      ++depth;
      break;
    case Tok::RParen:
    case Tok::RBracket:
    case Tok::RBrace:
      if (depth == 0)
        return;
      --depth;
      break;
    default:
      break;
    }
  }
}

void Parser::skipElseTail() {
  while (at(Tok::KwElif) || at(Tok::KwElse)) {
    const bool last = at(Tok::KwElse);
    consume();
    for (unsigned depth = 0; depth > 0 || !at(Tok::LBrace); consume()) {
      switch (kind()) {
      case Tok::Eof:
        return;
      case Tok::LParen:
      case Tok::LBracket:
        ++depth;
        break;
      case Tok::RParen:
      case Tok::RBracket:
        if (depth > 0)
          --depth;
        break;
      case Tok::Semi:
      case Tok::RBrace:
        if (depth == 0)
          return; // no block: the statement's recovery goes on from here
        break;
      default:
        break;
      }
    }
    consume(); // the block's '{'
    skipPastMatchingBrace();
    if (last)
      return;
  }
}

// -- Translation unit

TranslationUnit *Parser::parseTranslationUnit() {
  std::vector<ImportDecl *> imports;
  std::vector<ClassDecl *> classes, genericClasses;
  std::vector<FuncDecl *> funcs, genericFuncs;
  std::vector<EnumDecl *> enums, genericEnums;
  std::vector<ImplDecl *> impls;
  std::vector<TraitDecl *> traits;
  std::vector<StructDecl *> structs, genericStructs;
  // The unit's location starts at 1:1 and ends with its last declaration;
  // an empty unit is <1:1-1:1>.
  SourceLocation loc(1, 1, 1, 1);

  while (!at(Tok::Eof)) {
    bool ok = true;
    size_t before = Pos;
    switch (kind()) {
    case Tok::KwImport:
      if (auto *d = parseImportDecl())
        imports.push_back(d);
      else
        ok = false;
      break;
    case Tok::KwClass:
      if (auto *d = parseClassDecl())
        (d->isGeneric() ? genericClasses : classes).push_back(d);
      else
        ok = false;
      break;
    case Tok::KwFinal:
      // `final class Name { ... }`: a class no class extends.
      if (kind(1) != Tok::KwClass) {
        errorAtCurrent("expected 'class' after 'final': only a class can be "
                       "'final' (one no class extends)");
        consume();
        ok = false;
        break;
      }
      if (auto *d = parseClassDecl())
        (d->isGeneric() ? genericClasses : classes).push_back(d);
      else
        ok = false;
      break;
    case Tok::KwStruct:
      if (auto *d = parseStructDecl())
        (d->isGeneric() ? genericStructs : structs).push_back(d);
      else
        ok = false;
      break;
    case Tok::KwShared:
    case Tok::KwView:
    case Tok::KwAtomic:
      if (!atMethodStart()) {
        errorAtCurrent("expected 'import', 'class', 'struct', 'enum', 'trait', "
                       "'impl' or 'fn' at top level");
        ok = false;
        break;
      }
      [[fallthrough]]; // `view fn`, `shared fn`: Sema says only a method can
                       // be one
    case Tok::KwAsync:
      if (kind() == Tok::KwAsync && kind(1) != Tok::KwFn) {
        errorAtCurrent("expected 'fn' after 'async'");
        ok = false;
        break;
      }
      [[fallthrough]]; // `async fn`: a task (the concurrency prototype)
    case Tok::KwFn:
      if (auto *d = parseFuncDecl())
        (d->isGeneric() ? genericFuncs : funcs).push_back(d);
      else
        ok = false;
      break;
    case Tok::KwNative:
      if (auto *d = parseFuncDecl(FuncKind::Native))
        (d->isGeneric() ? genericFuncs : funcs).push_back(d);
      else
        ok = false;
      break;
    case Tok::KwEnum:
      if (auto *d = parseEnumDecl())
        (d->isGeneric() ? genericEnums : enums).push_back(d);
      else
        ok = false;
      break;
    case Tok::KwTrait:
      if (auto *d = parseTraitDecl())
        traits.push_back(d);
      else
        ok = false;
      break;
    case Tok::KwStatic:
      errorAtCurrent("a 'static fn' goes in an 'impl' block: 'impl Name { "
                     "static fn ... }'");
      ok = false;
      break;
    default:
      // `impl X { ... }`: `impl` is a word where a declaration
      // starts, and nothing else starts with it there.
      if (atWordImpl()) {
        if (auto *d = parseImplDecl())
          impls.push_back(d);
        else
          ok = false;
        break;
      }
      errorAtCurrent("expected 'import', 'class', 'struct', 'enum', 'trait', "
                     "'impl', 'fn' or 'native' at top level");
      ok = false;
      break;
    }
    if (!ok) {
      if (Pos == before)
        consume(); // guarantee progress
      skipToTopLevelBoundary(before);
    } else {
      loc = span(loc);
    }
  }

  return Ctx.make<TranslationUnit>(
      loc, std::move(imports), std::move(classes), std::move(funcs),
      std::move(enums), std::move(genericClasses), std::move(genericFuncs),
      std::move(impls), std::move(traits), std::move(structs),
      std::move(genericStructs), std::move(genericEnums));
}

// -- Imports
//
// importDecl ::= "import" "::"? modulePath ( "as" IDENT | "::" "{" list "}" )?
// ";"
//              | "import" "::" "{" list "}" ";"

bool Parser::parseModulePath(std::string &out) {
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a module name");
    return false;
  }
  out = std::string(consume().Text);
  while (at(Tok::ColonColon) && kind(1) == Tok::Ident) {
    consume();
    out += "::";
    out += std::string(consume().Text);
  }
  return true;
}

bool Parser::parseImportedModuleList(
    std::vector<std::pair<std::string, std::string>> &out) {
  do {
    if (!at(Tok::Ident)) {
      errorAtCurrent("expected an imported module name");
      return false;
    }
    std::string name(consume().Text);
    std::string alias;
    if (accept(Tok::KwAs)) {
      if (!at(Tok::Ident)) {
        errorAtCurrent("expected an alias after 'as'");
        return false;
      }
      alias = std::string(consume().Text);
    }
    out.emplace_back(std::move(name), std::move(alias));
  } while (accept(Tok::Comma));
  return true;
}

ImportDecl *Parser::parseImportDecl() {
  SourceLocation start = consume().Loc; // "import"
  bool isSystem = accept(Tok::ColonColon);

  if (isSystem && at(Tok::LBrace)) {
    consume();
    std::vector<std::pair<std::string, std::string>> mods;
    if (!parseImportedModuleList(mods) || !expect(Tok::RBrace) ||
        !expect(Tok::Semi, "after import"))
      return nullptr;
    return makeImportList(Ctx, span(start), "", mods, true);
  }

  std::string path;
  if (!parseModulePath(path))
    return nullptr;

  if (accept(Tok::KwAs)) {
    if (!at(Tok::Ident)) {
      errorAtCurrent("expected an alias after 'as'");
      return nullptr;
    }
    std::string alias(consume().Text);
    if (!expect(Tok::Semi, "after import"))
      return nullptr;
    return makeSingleImport(Ctx, span(start), path, alias, isSystem);
  }

  if (at(Tok::ColonColon) && kind(1) == Tok::LBrace) {
    consume();
    consume();
    std::vector<std::pair<std::string, std::string>> mods;
    if (!parseImportedModuleList(mods) || !expect(Tok::RBrace) ||
        !expect(Tok::Semi, "after import"))
      return nullptr;
    return makeImportList(Ctx, span(start), path, mods, isSystem);
  }

  if (!expect(Tok::Semi, "after import"))
    return nullptr;
  return makeSingleImport(Ctx, span(start), path, "", isSystem);
}

// -- Classes and enums
//
// classDecl ::= "final"? "class" IDENT ( "<" typeParamList ">" )?
//               ( "extn" modulePath )? traitList?
//               ( "{" classMember+ "}" | ";" )
// classMember ::= varDecl ";" | funcDecl
//
// A class with no fields and no methods is written with `;` in place of its
// body: an empty body, `{}` or one of comments only, is an error.
//
// `extn` is a word of one place only, as `is` is: a class's header,
// between its name and type parameters and its `is` list, `{` or `;`, where
// it names the superclass.  It is an identifier everywhere else.
// typeParamList ::= typeParam ( "," typeParam )*
// typeParam ::= IDENT ( "is" typeAnnotation ( "&" typeAnnotation )* )?
//
// `is` after a type parameter's name starts its bounds, as it starts a type
// declaration's list after its header: a word of these two places only.

bool Parser::parseTypeParamList(std::vector<const std::string *> &out,
                                TypeParamBounds *bounds) {
  bool anyBound = false;
  do {
    if (!at(Tok::Ident)) {
      errorAtCurrent("expected a type parameter name");
      return false;
    }
    out.push_back(&intern(consume().Text));
    std::vector<Type *> traits;
    if (atWordIs()) {
      if (!bounds) {
        errorAtCurrent("a trait's type parameters cannot have bounds");
        return false;
      }
      consume();
      do {
        // A bound asks for a trait; a type opts out of one in its own
        // declaration.
        if (at(Tok::Not)) {
          errorAtCurrent("a bound names the traits a type argument has: "
                         "'!' opts a type out of a trait in its own 'is' "
                         "list or an 'impl !Trait for' block");
          return false;
        }
        Type *t = parsePlainAnnotation();
        if (!t)
          return false;
        traits.push_back(t);
      } while (accept(Tok::Amp));
      anyBound = true;
      // What may follow a bound, as after an `is` list's entry.
      if (!at(Tok::Comma) && !at(Tok::Greater)) {
        errorAtCurrent("expected '>' to close the type parameter list, ',' "
                       "before another type parameter, or '&' before another "
                       "trait");
        return false;
      }
    }
    if (bounds)
      bounds->push_back(std::move(traits));
  } while (accept(Tok::Comma));
  if (bounds && !anyBound)
    bounds->clear();
  return true;
}

VarDecl *Parser::parseVarDecl(const char *notWeak) {
  SourceLocation start = cur().Loc;
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a name");
    return nullptr;
  }
  const std::string &name = intern(consume().Text);
  if (!expect(Tok::Colon, "after the name (a declaration needs a type)"))
    return nullptr;
  if (at(Tok::KwWeak)) {
    if (notWeak) {
      errorAtCurrent(notWeak);
      return nullptr;
    }
    Type *ty = nullptr;
    if (!parseWeakAnnotation(ty))
      return nullptr;
    auto *vd = Ctx.make<VarDecl>(span(start), name, ty, nullptr);
    vd->setWeak(true);
    return vd;
  }
  Type *ty = parseTypeAnnotation();
  if (!ty)
    return nullptr;
  return Ctx.make<VarDecl>(span(start), name, ty, nullptr);
}

// `weak T` is a `shared` reference that owns nothing: it names a `shared`
// object, and reads it; `weak mutable T` names a `shared mutable` object, and
// may change it.  Its type is the `shared` (`shared mutable`) form, marked weak
// on the declaration.  The type is inferred when an initializer follows (a
// local's).
bool Parser::parseWeakAnnotation(Type *&ty) {
  SourceLocation start = consume().Loc; // "weak"
  const bool isMutable = accept(Tok::KwMutable);
  if (at(Tok::KwMutable) || at(Tok::KwShared) || at(Tok::KwMutex) ||
      at(Tok::KwAtomic) || at(Tok::KwWeak)) {
    error(cur().Loc,
          "'weak' takes 'mutable' or nothing: 'weak Node?' names a "
          "'shared' object, 'weak mutable Node?' a 'shared mutable' one");
    return false;
  }
  Type *inner = nullptr;
  if (!at(Tok::Assign) && !at(Tok::Semi) && !at(Tok::Comma) &&
      !at(Tok::RParen)) {
    inner = parsePlainAnnotation();
    if (!inner)
      return false;
  }
  ty = Ctx.make<QualifiedType>(span(start),
                               Qualifier{QualForm::Shared, isMutable}, inner);
  return true;
}

std::string Parser::sourceText(size_t from, size_t to) {
  const Token &a = peek(from);
  const Token &b = peek(to);
  // The tokens are views into one source buffer: the text from the first's
  // start to the last's end.
  const char *first = a.Text.data();
  const char *last = b.Text.data() + b.Text.size();
  return std::string(first, last);
}

void Parser::weakPrefixError() {
  // `weak NAME: TYPE` or `weak NAME = e`: `NAME: weak TYPE`, `weak mutable`
  // for a `shared mutable` type.
  const std::string name(peek(1).Text);
  std::string fix = name + ": weak";
  if (kind(2) == Tok::Colon) {
    size_t k = 3;
    while (kind(k) != Tok::Assign && kind(k) != Tok::Semi &&
           kind(k) != Tok::Eof && kind(k) != Tok::RBrace)
      ++k;
    if (k > 3) {
      std::string type = sourceText(3, k - 1);
      constexpr std::string_view kSharedMutable = "shared mutable ";
      constexpr std::string_view kShared = "shared ";
      if (type.rfind(kSharedMutable, 0) == 0)
        fix += " mutable " + type.substr(kSharedMutable.size());
      else if (type.rfind(kShared, 0) == 0)
        fix += " " + type.substr(kShared.size());
      else
        fix += " " + type;
    }
  } else if (kind(2) == Tok::Assign) {
    fix += " = ...";
  }
  error(cur().Loc, "'weak' goes after the colon, before the type: write '" +
                       fix +
                       "' (a weak reference names a 'shared' object, 'weak "
                       "mutable' a 'shared mutable' one)");
}

ClassDecl *Parser::parseClassDecl() {
  SourceLocation start = cur().Loc;
  const bool final = accept(Tok::KwFinal); // `final class`
  consume();                               // "class"
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a class name after 'class'");
    return nullptr;
  }
  const std::string &name = intern(consume().Text);

  std::vector<const std::string *> typeParams;
  TypeParamBounds bounds;
  if (accept(Tok::Less)) {
    if (!parseTypeParamList(typeParams, &bounds) ||
        !expect(Tok::Greater, "to close the type parameter list"))
      return nullptr;
  }

  std::string superName;
  GenericType *superGeneric = nullptr;
  bool ok = true;
  if (atWordExtends()) {
    SourceLocation superStart = peek(1).Loc;
    if (!parseSuperclass(superName))
      return nullptr;
    // `class Full extn Half<int>`, `class W<T> extn Half<T>`: an instance
    // of a generic class, which Sema instantiates.
    if (at(Tok::Less)) {
      consume();
      if (!enterNesting())
        return nullptr;
      std::vector<Type *> args;
      const bool argsOk = parseTypeArgList(args);
      leaveNesting();
      if (!argsOk || !expectCloseTypeArgs())
        return nullptr;
      superGeneric = Ctx.make<GenericType>(span(superStart), intern(superName),
                                           std::move(args));
    }
  }

  std::vector<Type *> traits;
  std::vector<bool> negatedTraits;
  if (atWordIs() && !parseTraitList(traits, negatedTraits))
    return nullptr;
  // `class B is Named extn A`: the superclass is read, and reported.
  if (!traits.empty() && superName.empty() && atWordExtends()) {
    SourceLocation word = cur().Loc;
    if (!parseSuperclass(superName))
      return nullptr;
    std::string written = superName;
    if (at(Tok::Less)) {
      consume();
      if (!enterNesting())
        return nullptr;
      std::vector<Type *> args;
      const bool argsOk = parseTypeArgList(args);
      leaveNesting();
      if (!argsOk || !expectCloseTypeArgs())
        return nullptr;
      written += "<";
      for (size_t i = 0; i < args.size(); ++i)
        (written += i ? ", " : "") += typeName(args[i]);
      written += ">";
    }
    error(word, "a class names its superclass before its 'is' list: write "
                "'extn " +
                    written + "' before 'is'");
    ok = false;
  }
  // `class B extn A;`: a class with no fields and no methods, which is
  // written without a body (an empty one, `{}`, is an error below).
  if (at(Tok::Semi)) {
    consume();
    if (!ok)
      return nullptr;
    auto *cd = Ctx.make<ClassDecl>(
        span(start), name, intern(superName), std::vector<VarDecl *>{},
        std::vector<FuncDecl *>{}, std::move(typeParams));
    cd->setTypeParamBounds(std::move(bounds));
    cd->setFinal(final);
    cd->setSuperGeneric(superGeneric);
    cd->setTraits(std::move(traits));
    cd->setNegatedTraits(std::move(negatedTraits));
    return cd;
  }

  SourceLocation open = cur().Loc;
  if (!expect(Tok::LBrace, traits.empty()
                               ? "to open the class body, or ';' for a class "
                                 "without one"
                               : "to open the class body, '&' before another "
                                 "trait, or ';' for a class without a body"))
    return nullptr;
  // `class B extn A {}`, or a body of comments only: a class with
  // nothing in it is written `class B extn A;`, its header as written.
  if (at(Tok::RBrace)) {
    consume();
    if (!ok)
      return nullptr; // reported
    std::string header = final ? "final class " : "class ";
    header += name + typeParamsSpelling(typeParams, bounds);
    if (!superName.empty())
      header += " extn " + superName;
    for (size_t i = 0; i < traits.size(); ++i)
      (header += i ? " & " : " is ") += typeName(traits[i]);
    error(open, "class '" + std::string(name) +
                    "' has no fields or methods: write '" + header +
                    ";' without a body");
    return nullptr;
  }
  if (!enterNesting())
    return nullptr;

  ClassBody body;
  while (!at(Tok::RBrace) && !at(Tok::Eof)) {
    size_t before = Pos;
    if (atMethodStart()) {
      if (auto *m = parseFuncDecl(FuncKind::ClassMethod)) {
        body.Methods.push_back(m);
        continue;
      }
    } else if ((at(Tok::Ident) && !atWordImpl(true)) ||
               (at(Tok::KwWeak) && kind(1) == Tok::Ident)) {
      // `next: weak Node?;`: a field holding a weak reference.  The old
      // spelling, `weak next: Node?;`, is an error, and parsed on.  A
      // block's `impl` (after a body left unclosed) is no field.
      bool oldWeak = false;
      if (at(Tok::KwWeak)) {
        weakPrefixError();
        consume();
        oldWeak = true;
      }
      if (auto *f = parseVarDecl()) {
        if (oldWeak)
          f->setWeak(true);
        if (f->isWeak() && !f->getType()) {
          error(f->getLocation(), "a 'weak' field names its class: '" +
                                      f->getName() + ": weak " +
                                      std::string(name) + "?;'");
          oldWeak = true; // reported: the class is in error
        }
        if (expect(Tok::Semi, "after the field declaration")) {
          body.Fields.push_back(f);
          ok = ok && !oldWeak;
          continue;
        }
      }
    } else if (at(Tok::KwWeak)) {
      errorAtCurrent("'weak' qualifies a field's type: 'next: weak " +
                     std::string(name) + "?;'");
    } else if (at(Tok::KwStatic)) {
      errorAtCurrent("a 'static fn' goes in an 'impl' block, not the class "
                     "body: 'impl " +
                     std::string(name) + " { static fn ... }'");
    } else {
      errorAtCurrent("expected a field ('name: Type;') or a method ('fn') in "
                     "the class body");
    }
    ok = false;
    if (Pos == before && !atBodilessDeclStart())
      consume(); // guarantee progress
    skipToMemberBoundary(before);
  }
  leaveNesting();
  if (!expectCloseBrace("to close the class body", open) || !ok)
    return nullptr;
  auto *cd = Ctx.make<ClassDecl>(
      span(start), name, intern(superName), std::move(body.Fields),
      std::move(body.Methods), std::move(typeParams));
  cd->setTypeParamBounds(std::move(bounds));
  cd->setFinal(final);
  cd->setSuperGeneric(superGeneric);
  cd->setTraits(std::move(traits));
  cd->setNegatedTraits(std::move(negatedTraits));
  return cd;
}

// traitList ::= "is" typeAnnotation ( "&" typeAnnotation )*
//
// `is` is a word of two places only: a type declaration's header, between
// its name, type parameters and superclass and its `{` (or a class's `;`),
// where it starts the list of the traits the type declares, and a type
// parameter after its name, where it starts the parameter's bounds.  It is
// an identifier everywhere else.
bool Parser::atWordIs() { return at(Tok::Ident) && cur().Text == "is"; }

bool Parser::atWordExtends() { return at(Tok::Ident) && cur().Text == "extn"; }

bool Parser::atWordImpl(bool strict) {
  return at(Tok::Ident) && cur().Text == "impl" &&
         (!strict || kind(1) == Tok::Ident || kind(1) == Tok::Not);
}

bool Parser::parseSuperclass(std::string &out) {
  consume(); // "extn"
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a superclass name after 'extn'");
    return false;
  }
  return parseModulePath(out);
}

bool Parser::parseTraitList(std::vector<Type *> &out,
                            std::vector<bool> &negated) {
  consume(); // "is"
  do {
    // `!Copyable`: the type opts out of a trait its structure gives it.
    const bool no = accept(Tok::Not);
    if (!at(Tok::Ident)) {
      errorAtCurrent(no ? "expected a trait's name after '!' in the 'is' list"
                        : "expected a trait's name in the 'is' list");
      return false;
    }
    SourceLocation start = cur().Loc;
    Type *t = parsePlainAnnotation();
    if (!t)
      return false;
    // An entry is where it is written: a name that is a type of the
    // compiler's own (`is int`, which Sema says is no trait) is a node of
    // its own, not the canonical type, which has no position.
    if (!t->getLocation().isValid())
      t = Ctx.make<ClassType>(span(start), intern(ast::typeName(t)), nullptr);
    out.push_back(t);
    negated.push_back(no);
  } while (accept(Tok::Amp));
  return true;
}

// structDecl ::= "struct" IDENT typeParams? traitList? "{" ( varDecl ";" )+
//                "}"
//
// A struct body holds fields only: a method goes in an `impl` block, and a
// struct has no superclass.  Both are reported where they are written.
StructDecl *Parser::parseStructDecl() {
  SourceLocation start = consume().Loc; // "struct"
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a struct name after 'struct'");
    return nullptr;
  }
  const std::string &name = intern(consume().Text);

  std::vector<const std::string *> typeParams;
  TypeParamBounds bounds;
  if (accept(Tok::Less)) {
    if (!parseTypeParamList(typeParams, &bounds) ||
        !expect(Tok::Greater, "to close the type parameter list"))
      return nullptr;
  }
  if (atWordExtends()) {
    error(cur().Loc, "a struct has no superclass: 'struct " +
                         std::string(name) +
                         " { ... }' (a struct is a value, "
                         "not an object; use a class to inherit)");
    return nullptr;
  }

  std::vector<Type *> traits;
  std::vector<bool> negatedTraits;
  if (atWordIs() && !parseTraitList(traits, negatedTraits))
    return nullptr;
  // `struct S;`: a class may be bodiless, a struct has a field.
  if (at(Tok::Semi)) {
    error(span(start), "struct '" + std::string(name) +
                           "' has no fields: a struct has at least one, in "
                           "its body ('{ ... }'); only a class can be "
                           "declared without one");
    consume();
    return nullptr;
  }

  SourceLocation open = cur().Loc;
  if (!expect(Tok::LBrace, traits.empty() ? "to open the struct body"
                                          : "to open the struct body, or "
                                            "'&' before another trait"))
    return nullptr;
  if (!enterNesting())
    return nullptr;

  std::vector<VarDecl *> fields;
  bool ok = true;
  while (!at(Tok::RBrace) && !at(Tok::Eof)) {
    size_t before = Pos;
    if (at(Tok::Ident) && !atWordImpl(true)) {
      if (auto *f = parseVarDecl(
              "a struct field cannot be 'weak': a weak reference is a field "
              "of a class or a local (a struct is a value, copied with its "
              "fields)")) {
        if (expect(Tok::Semi, "after the field declaration")) {
          fields.push_back(f);
          continue;
        }
      }
    } else if (at(Tok::KwWeak)) {
      errorAtCurrent("a struct field cannot be 'weak': a weak reference is a "
                     "field of a class or a local (a struct is a value, "
                     "copied with its fields)");
    } else if (at(Tok::KwStatic) || atMethodStart()) {
      errorAtCurrent("a struct body holds fields only ('name: Type;'); a "
                     "method goes in an 'impl' block: 'impl " +
                     std::string(name) + " { fn ... }'");
    } else {
      errorAtCurrent("expected a field ('name: Type;') in the struct body");
    }
    ok = false;
    if (Pos == before && !atBodilessDeclStart())
      consume(); // guarantee progress
    skipToMemberBoundary(before);
  }
  leaveNesting();
  if (!expectCloseBrace("to close the struct body", open) || !ok)
    return nullptr;
  if (fields.empty()) {
    error(span(start), "struct '" + std::string(name) +
                           "' has no fields: a struct has at least one");
    return nullptr;
  }
  auto *sd = Ctx.make<StructDecl>(span(start), name, std::move(fields),
                                  std::move(typeParams));
  sd->setTypeParamBounds(std::move(bounds));
  sd->setTraits(std::move(traits));
  sd->setNegatedTraits(std::move(negatedTraits));
  return sd;
}

// enumDecl ::= "enum" IDENT typeParams? traitList?
//              "{" variant ( "," variant )* ","? "}"
// variant  ::= IDENT ( "(" variantField ( "," variantField )* ")" )?
// variantField ::= IDENT ":" typeAnnotation
EnumDecl *Parser::parseEnumDecl() {
  SourceLocation start = consume().Loc; // "enum"
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected an enum name after 'enum'");
    return nullptr;
  }
  const std::string &name = intern(consume().Text);
  // A generic enum's type parameters, `enum Option<T> { ... }`.
  std::vector<const std::string *> typeParams;
  TypeParamBounds bounds;
  if (accept(Tok::Less)) {
    if (!parseTypeParamList(typeParams, &bounds) ||
        !expect(Tok::Greater, "to close the type parameter list"))
      return nullptr;
  }
  std::vector<Type *> traits;
  std::vector<bool> negatedTraits;
  if (atWordIs() && !parseTraitList(traits, negatedTraits))
    return nullptr;
  if (!expect(Tok::LBrace, traits.empty() ? "to open the enum body"
                                          : "to open the enum body, or '&' "
                                            "before another trait"))
    return nullptr;

  std::vector<const std::string *> variants;
  std::vector<std::vector<VarDecl *>> payloads;
  // A variant, with its fields (its payload) when it has any.
  auto variant = [&]() {
    const std::string &vname = intern(consume().Text);
    std::vector<VarDecl *> fields;
    if (accept(Tok::LParen)) {
      if (at(Tok::RParen)) {
        errorAtCurrent("a variant without fields is written without "
                       "parentheses: '" +
                       vname + "'");
        return false;
      }
      do {
        SourceLocation fstart = cur().Loc;
        if (!at(Tok::Ident)) {
          errorAtCurrent("expected a field name ('name: Type') in variant '" +
                         vname + "'");
          return false;
        }
        const std::string &fname = intern(consume().Text);
        if (!expect(Tok::Colon, "after the field name (a variant's field "
                                "needs a type)"))
          return false;
        if (at(Tok::KwView) || at(Tok::KwInout)) {
          errorAtCurrent("a variant's field is a value: write '" + fname +
                         ": T'");
          return false;
        }
        Type *ty = parseTypeAnnotation();
        if (!ty)
          return false;
        fields.push_back(Ctx.make<VarDecl>(span(fstart), fname, ty, nullptr));
      } while (accept(Tok::Comma));
      if (!expect(Tok::RParen, "to close the variant's fields"))
        return false;
    }
    variants.push_back(&vname);
    payloads.push_back(std::move(fields));
    return true;
  };
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a variant name (an enum needs at least one)");
    return nullptr;
  }
  if (!variant())
    return nullptr;
  while (accept(Tok::Comma)) {
    if (!at(Tok::Ident))
      break; // trailing comma
    if (!variant())
      return nullptr;
  }
  if (!expect(Tok::RBrace, "to close the enum body"))
    return nullptr;
  auto *ed = Ctx.make<EnumDecl>(span(start), name, std::move(variants),
                                std::move(payloads), std::move(typeParams));
  ed->setTypeParamBounds(std::move(bounds));
  ed->setTraits(std::move(traits));
  ed->setNegatedTraits(std::move(negatedTraits));
  return ed;
}

// implDecl ::= "impl" ( "!"? typeAnnotation "for" )? modulePath
//              ( "{" implMember+ "}" | ";" )
//
// `;` in place of the block is a block of a trait that adds no methods,
// `impl Cloneable for Box<T>;`.  An empty block is an error:
// `impl T for X {}` is written with `;`, and `impl X {}` (or `impl X;`)
// adds nothing.
//
// implMember ::= ( "shared"? "view"? | "static" ) "fn" ...
//                ( block | "=>" expr ";" )
ImplDecl *Parser::parseImplDecl() {
  SourceLocation start = consume().Loc; // "impl"
  // `impl !Sendable for A;` (#378): the type does not implement the
  // trait.
  const bool negative = accept(Tok::Not);
  if (!at(Tok::Ident)) {
    errorAtCurrent(negative ? "expected a trait's name after 'impl !' ('impl "
                              "!Sendable for T;')"
                            : "expected a type name after 'impl'");
    return nullptr;
  }
  // `impl List<T is Cloneable>`: a generic type whose parameters carry
  // bounds (a name and `is` inside its angle brackets), read as a type
  // parameter list.  The block is part of the instances whose arguments meet
  // them (#369).
  auto boundedTarget = [&] {
    if (!at(Tok::Ident) || kind(1) != Tok::Less)
      return false;
    int depth = 1;
    for (size_t k = 2;; ++k) {
      const Tok t = kind(k);
      if (t == Tok::Eof || t == Tok::LBrace || t == Tok::Semi)
        return false;
      if (t == Tok::Less)
        ++depth;
      else if (t == Tok::Greater && --depth == 0)
        return false;
      else if (depth == 1 && t == Tok::Ident && peek(k).Text == "is" &&
               kind(k - 1) == Tok::Ident)
        return true;
    }
  };
  std::string typeName;
  std::vector<const std::string *> typeParams;
  TypeParamBounds bounds;
  auto parseBounded = [&] {
    typeName = consume().Text;
    consume(); // "<"
    return parseTypeParamList(typeParams, &bounds) &&
           expect(Tok::Greater, "to close the type parameter list");
  };
  // `impl Showable for A`: the trait (`Into<int>`, `fmt::Showable`) comes
  // first.
  Type *trait = nullptr;
  Type *target = nullptr;
  const char *after = "after 'impl'";
  if (negative && boundedTarget()) {
    errorAtCurrent("expected a trait's name after 'impl !' ('impl !Sendable "
                   "for T;')");
    return nullptr;
  }
  if (boundedTarget()) {
    if (!parseBounded())
      return nullptr;
    if (at(Tok::KwFor)) {
      errorAtCurrent("the bounds go on the type after 'for' ('impl Trait "
                     "for " +
                     typeName + "<T is Bound>')");
      return nullptr;
    }
  } else {
    target = parsePlainAnnotation();
    if (!target)
      return nullptr;
    if (negative && !at(Tok::KwFor)) {
      errorAtCurrent("expected 'for' after the trait of 'impl !' ('impl "
                     "!Sendable for T;')");
      return nullptr;
    }
    if (accept(Tok::KwFor)) {
      trait = target;
      target = nullptr;
      after = "after 'for'";
      if (!at(Tok::Ident)) {
        errorAtCurrent("expected a type name after 'for'");
        return nullptr;
      }
      if (boundedTarget()) {
        if (!parseBounded())
          return nullptr;
      } else {
        target = parsePlainAnnotation();
        if (!target)
          return nullptr;
      }
    }
  }
  // The type by its name; a generic one (`Box<T>`) names its parameters.
  // A built-in type is Sema's to reject.
  if (!target) {
    // Read above, with its bounds.
  } else if (auto *named = dyn_cast<ClassType>(target)) {
    typeName = named->getName();
  } else if (isa<BuiltinType>(target)) {
    typeName = ast::typeName(target);
  } else if (auto *generic = dyn_cast<GenericType>(target)) {
    typeName = generic->getName();
    const std::vector<Type *> &args = generic->getArgs();
    for (size_t i = 0; i < args.size(); ++i) {
      Type *arg = args[i];
      auto *param = dyn_cast<ClassType>(arg);
      if (!param || Ctx.lookupType(param->getName()) ||
          param->getName().find("::") != std::string::npos) {
        // A builtin type (`impl Box<int>`) is shared and has no location:
        // the argument's first token is where it is written.
        SourceLocation at = arg->getLocation().isValid() ? arg->getLocation()
                                                         : LastTypeArgStarts[i];
        error(at, "expected a type parameter name in 'impl " + typeName +
                      "<...>', not the type '" + ast::typeName(arg) + "'");
        return nullptr;
      }
      typeParams.push_back(&intern(param->getName()));
    }
  } else {
    error(target->getLocation(), std::string("expected a type name ") + after);
    return nullptr;
  }

  // `impl Cloneable for Box<T>;`: a trait's block that adds no methods.  An
  // empty block is written so; an empty inherent block adds nothing at all.
  if (at(Tok::Semi) || (at(Tok::LBrace) && kind(1) == Tok::RBrace)) {
    const bool semi = at(Tok::Semi);
    SourceLocation where = consume().Loc;
    if (!semi)
      consume(); // "}"
    // The block as its header is written: `impl !Sendable for Box<T>`.
    std::string spelled = "impl ";
    if (trait)
      spelled += (negative ? "!" : "") + ast::typeName(trait) + " for ";
    spelled += target ? ast::typeName(target)
                      : typeName + typeParamsSpelling(typeParams, bounds);
    if (!trait) {
      error(where, "'" + spelled + "' adds nothing: remove it");
      return nullptr;
    }
    if (!semi) {
      error(where, "'" + spelled + "' adds no methods: write '" + spelled +
                       ";' without a body");
      return nullptr;
    }
    auto *im = Ctx.make<ImplDecl>(span(start), intern(typeName),
                                  std::vector<FuncDecl *>{}, trait,
                                  std::move(typeParams));
    im->setTypeParamBounds(std::move(bounds));
    im->setNegative(negative);
    return im;
  }
  SourceLocation open = cur().Loc;
  if (!expect(Tok::LBrace, trait ? "to open the 'impl' block, or ';' for one "
                                   "that adds no methods"
                                 : "to open the 'impl' block"))
    return nullptr;
  if (!enterNesting())
    return nullptr;

  std::vector<FuncDecl *> methods;
  bool ok = true;
  while (!at(Tok::RBrace) && !at(Tok::Eof)) {
    size_t before = Pos;
    bool isStatic = accept(Tok::KwStatic);
    if (isStatic && !at(Tok::KwFn) &&
        !(at(Tok::KwAsync) && kind(1) == Tok::KwFn)) {
      errorAtCurrent("expected 'fn' after 'static' (a 'static fn' has no "
                     "'self', so it is never a 'view fn')");
    } else if (atMethodStart()) {
      if (auto *m = parseFuncDecl(isStatic ? FuncKind::StaticFn
                                  : trait  ? FuncKind::TraitImplMethod
                                           : FuncKind::ImplMethod)) {
        m->setStatic(isStatic);
        methods.push_back(m);
        continue;
      }
    } else if (!isStatic && at(Tok::KwAsync) && kind(1) == Tok::KwStatic) {
      errorAtCurrent("expected 'static async fn': 'static' comes first");
    } else {
      errorAtCurrent("expected a method ('fn', 'view fn' or 'static fn') in "
                     "the 'impl' block; fields go in the type's declaration");
    }
    ok = false;
    if (Pos == before && !atBodilessDeclStart())
      consume(); // guarantee progress
    skipToMemberBoundary(before);
  }
  leaveNesting();
  if (!expectCloseBrace("to close the 'impl' block", open) || !ok)
    return nullptr;
  auto *im =
      Ctx.make<ImplDecl>(span(start), intern(typeName), std::move(methods),
                         trait, std::move(typeParams));
  im->setTypeParamBounds(std::move(bounds));
  im->setNegative(negative);
  return im;
}

// traitDecl ::= "trait" IDENT ( "<" typeParamList ">" )?
//               ( "{" traitMember+ "}" | ";" )
//
// A trait with no methods (a marker) is written `trait Tag;`; an empty body
// is an error.
// traitMember ::= "shared"? "view"? "fn" IDENT "(" paramList ")"
//                 ( "->" ( "view" | "inout" )? typeAnnotation )? ";"
TraitDecl *Parser::parseTraitDecl() {
  SourceLocation start = consume().Loc; // "trait"
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a trait name after 'trait'");
    return nullptr;
  }
  const std::string &name = intern(consume().Text);
  std::vector<const std::string *> typeParams;
  if (accept(Tok::Less)) {
    if (!parseTypeParamList(typeParams, nullptr) ||
        !expect(Tok::Greater, "to close the type parameter list"))
      return nullptr;
  }

  // `trait Tag;`: a trait with no methods, a marker.
  if (accept(Tok::Semi))
    return Ctx.make<TraitDecl>(span(start), name, std::move(typeParams),
                               std::vector<FuncDecl *>{});
  SourceLocation open = cur().Loc;
  if (!expect(Tok::LBrace,
              "to open the trait body, or ';' for a trait without methods"))
    return nullptr;
  // `trait Tag {}`, or a body of comments only: written `trait Tag;`.
  if (at(Tok::RBrace)) {
    consume();
    error(open, "trait '" + std::string(name) + "' has no methods: write '" +
                    "trait " + name +
                    typeParamsSpelling(typeParams, TypeParamBounds{}) +
                    ";' without a body");
    return nullptr;
  }
  if (!enterNesting())
    return nullptr;

  std::vector<FuncDecl *> methods;
  bool ok = true;
  while (!at(Tok::RBrace) && !at(Tok::Eof)) {
    size_t before = Pos;
    if (atMethodStart()) {
      if (auto *m = parseFuncDecl(FuncKind::Requirement)) {
        methods.push_back(m);
        continue;
      }
    } else {
      errorAtCurrent(
          "expected a method signature ('fn' or 'view fn') in the trait");
    }
    ok = false;
    if (Pos == before && !atBodilessDeclStart())
      consume(); // guarantee progress
    skipToMemberBoundary(before);
  }
  leaveNesting();
  if (!expectCloseBrace("to close the trait body", open) || !ok)
    return nullptr;
  return Ctx.make<TraitDecl>(span(start), name, std::move(typeParams),
                             std::move(methods));
}

// -- Functions
//
// funcDecl ::= "shared"? "view"? "fn" IDENT ( "<" typeParamList ">" )? "("
// paramList ")"
//              ( "->" ( "view" | "inout" )? typeAnnotation )? block
//              -- or ";" in a class body: a pure virtual method
// paramList ::= ( param ( "," param )* )?
// param ::= IDENT ":" ( "view" | "inout" )? typeAnnotation | IDENT
//           -- IDENT alone: a named function's, see parseFuncDecl

bool Parser::parseParamList(std::vector<Param> &out, const char *untyped) {
  if (at(Tok::RParen))
    return true;
  do {
    if (at(Tok::KwView) || at(Tok::KwInout)) {
      prefixModeError();
      return false;
    }
    if (!at(Tok::Ident) && !at(Tok::Underscore)) {
      errorAtCurrent("expected a parameter name or '_'");
      return false;
    }
    // `_: int` takes an argument and names nothing: no expression can name
    // `_`, so the body cannot reach it, and a signature may have several.
    Token nameTok = consume();
    const std::string &name = intern(nameTok.Text);
    if (nameTok.Kind == Tok::Underscore &&
        (at(Tok::Comma) || at(Tok::RParen))) {
      // An untyped parameter's type is named after it (`typeof(x)`), which
      // `_` gives nothing to.
      error(nameTok.Loc, "parameter '_' needs a type ('_: int'): it names no "
                         "value to take the type of");
      return false;
    }
    if (at(Tok::Comma) || at(Tok::RParen)) {
      // No type: the parameter's type is a type parameter of its own,
      // `typeof(x)` (a name no program can write, so it shadows nothing).
      if (untyped) {
        error(nameTok.Loc, "parameter '" + name + "' needs a type ('" + name +
                               ": int'): " + untyped);
        return false;
      }
      out.push_back(Param{
          &name,
          Ctx.make<ClassType>(span(nameTok.Loc),
                              intern(names::untypedParamType(name)), nullptr),
          ParamMode::Value, Qualifier{}, nameTok.Loc});
      continue;
    }
    if (!expect(Tok::Colon, "after the parameter name"))
      return false;
    ParamMode mode = ParamMode::Value;
    if (accept(Tok::KwView))
      mode = ParamMode::View;
    else if (accept(Tok::KwInout))
      mode = ParamMode::Inout;
    Type *ty = parseTypeAnnotation();
    if (!ty)
      return false;
    out.push_back(Param{&name, ty, mode, Qualifier{}, span(nameTok.Loc)});
  } while (accept(Tok::Comma));
  return true;
}

// `inout n: int`, with the mode before the name: say where it goes.  Reads
// the rest of the parameter when it can, to show the whole fix.
void Parser::prefixModeError() {
  Token modeTok = consume();
  std::string mode(modeTok.Text);
  std::string fix = "x: " + mode + " int";
  if (at(Tok::Ident) && kind(1) == Tok::Colon) {
    std::string name(consume().Text);
    consume(); // ":"
    if (at(Tok::Underscore)) {
      // `view e: _`: the wildcard arm's binding, which takes a mode too.
      consume();
      fix = name + ": " + mode + " _";
    } else {
      ++Speculating; // a bad type is not reported on its own
      Type *ty = parseTypeAnnotation();
      --Speculating;
      fix = name + ": " + mode + " " + (ty ? typeName(ty) : "T");
    }
  }
  error(modeTok.Loc, "'" + mode +
                         "' goes after the colon, before the type: write '" +
                         fix + "'");
}

FuncDecl *Parser::parseFuncDecl(FuncKind kind) {
  const bool native = kind == FuncKind::Native;
  const bool requirement = kind == FuncKind::Requirement;
  // (An `impl ... for` block's method is an `impl` block's in all but its
  // type parameters.)
  const bool implMethod =
      kind == FuncKind::ImplMethod || kind == FuncKind::TraitImplMethod;
  SourceLocation start = cur().Loc;
  // The declaration's first token, its `static` included (the caller's).
  const size_t declFrom = kind == FuncKind::StaticFn && Pos > 0 ? Pos - 1 : Pos;
  // `async fn` (the concurrency prototype): a call of it starts a task.
  const bool async = !native && accept(Tok::KwAsync);
  // `shared fn`, `shared view fn` (a method whose `self` is shared; Sema).
  const bool shared = !native && accept(Tok::KwShared);
  // `atomic fn`: a method that writes its object's `atomic` fields and
  // nothing else of it.  `atomic view fn` parses; that the two are never
  // both is Sema's to say, as a free `view fn` is.
  const bool atomicMethod = !native && accept(Tok::KwAtomic);
  bool view = !native && accept(Tok::KwView); // `view fn` (a method; see Sema)
  consume();                                  // "fn", or "native" before it
  if (native && !expect(Tok::KwFn, "after 'native'"))
    return nullptr;
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a function name after 'fn'");
    return nullptr;
  }
  // `___init__` is the initializer `__init__`, private to its module
  // (Names.h): recorded as the initializer, with the mark.
  const std::string_view spelled = consume().Text; // into the source
  const bool modulePrivateInit = spelled == names::kMethodInitModulePrivate;
  const std::string &name = intern(
      modulePrivateInit ? std::string_view(names::kMethodInit) : spelled);

  const bool member = kind != FuncKind::Free && kind != FuncKind::Native;
  std::vector<const std::string *> typeParams;
  TypeParamBounds bounds;
  SourceLocation less = cur().Loc;
  if (accept(Tok::Less)) {
    if (!parseTypeParamList(typeParams, &bounds) ||
        !expect(Tok::Greater, "to close the type parameter list"))
      return nullptr;
    // A free function, a method of an `impl` block and a `static fn` are
    // generic (#353).  A class body's method is virtual, a constructor
    // takes its type's parameters, a deinitializer runs where its value is
    // destroyed, by no call, and an `impl ... for` block's methods are its
    // trait's requirements: an error at the `<`.  The constructor and the
    // deinitializer are told by name first: in a class body too, where
    // the advice to move the method to an `impl` block would not do.  (A
    // trait's requirement of either name is told it cannot be generic,
    // below, as the AST reader tells it.)
    std::string_view why;
    if (member && !requirement && name == names::kMethodInit)
      why = kGenericInit;
    else if (member && !requirement && name == names::kMethodDeinit)
      why = kGenericDeinit;
    else if (kind == FuncKind::ClassMethod)
      why = kGenericMethod;
    else if (kind == FuncKind::TraitImplMethod)
      why = kGenericTraitImplMethod;
    if (!why.empty()) {
      error(less, std::string(why));
      return nullptr;
    }
  }

  if (!expect(Tok::LParen, "after the function name"))
    return nullptr;
  std::vector<Param> params;
  // Why every parameter needs a type, if one does: an untyped parameter is a
  // type parameter of its own, which only a function that may have them
  // takes (a free function, an `impl` block's method and a `static fn`).
  const char *untyped = nullptr;
  if (native)
    untyped = "a native function's parameters have types";
  else if (member && !requirement && name == names::kMethodInit)
    untyped = "'__init__' cannot have type parameters of its own";
  else if (member && !requirement && name == names::kMethodDeinit)
    untyped = "'__deinit__' cannot have type parameters of its own";
  else if (kind == FuncKind::ClassMethod)
    untyped = "a class body's method cannot have type parameters of its own";
  else if (kind == FuncKind::TraitImplMethod)
    untyped = "a method of an 'impl ... for' block cannot have type "
              "parameters of its own";
  else if (requirement)
    untyped = "a trait's method cannot have type parameters of its own";
  if (!parseParamList(params, untyped) ||
      !expect(Tok::RParen, "to close the parameter list"))
    return nullptr;
  // `fn double(x) = x * 2;` is `fn double<T>(x: T) = x * 2;`: each untyped
  // parameter adds a type parameter after the written ones.
  for (const Param &p : params) {
    const auto *ct = dyn_cast<ClassType>(p.ParamType);
    // A repeated name adds one type parameter (and is reported by Sema).
    if (!ct || ct->getName() != names::untypedParamType(p.getName()) ||
        std::any_of(typeParams.begin(), typeParams.end(),
                    [&](const std::string *t) { return *t == ct->getName(); }))
      continue;
    if (!bounds.empty())
      bounds.emplace_back();
    typeParams.push_back(&ct->getName());
  }

  Type *retTy = nullptr;
  ParamMode resultMode = ParamMode::Value;
  if (accept(Tok::Arrow)) {
    // `-> view T`: a borrowed result (whether it may be one is Sema's).
    if (at(Tok::KwView) || at(Tok::KwInout))
      resultMode =
          consume().Kind == Tok::KwView ? ParamMode::View : ParamMode::Inout;
    retTy = parseTypeAnnotation();
    if (!retTy)
      return nullptr;
  }

  // nativeFuncDecl ::= "native" "fn" IDENT ( "<" typeParamList ">" )?
  //                    "(" params? ")" ( "->" type )? "=" stringLiteral ";"
  //                    -- the C symbol instead of a body
  if (native) {
    if (!expect(Tok::Assign, "after a native function's signature"))
      return nullptr;
    if (!at(Tok::String)) {
      errorAtCurrent("expected the C symbol as a string literal");
      return nullptr;
    }
    SourceLocation symbolLoc = cur().Loc;
    std::string pieces = consume().StrValue;
    while (at(Tok::String))
      pieces += consume().StrValue;
    if (std::string_view why = names::cSymbolProblem(pieces); !why.empty())
      // (The string is the program's: printed as it is.)
      error(symbolLoc, "the C symbol '" + sema::DiagEngine::verbatim(pieces) +
                           "' of native function '" + name + "' " +
                           std::string(why));
    const std::string &symbol = intern(pieces);
    if (!expect(Tok::Semi, "after a native function"))
      return nullptr;
    auto *fn = Ctx.make<FuncDecl>(span(start), name, std::move(params), retTy,
                                  nullptr, std::move(typeParams));
    fn->setNativeSymbol(symbol);
    fn->setResultMode(resultMode);
    fn->setModulePrivateInit(modulePrivateInit);
    return fn;
  }

  // traitMember: the signature, then ";" instead of a body.
  if (requirement) {
    if (!typeParams.empty()) {
      error(start, "a trait method cannot be generic");
      return nullptr;
    }
    if (at(Tok::LBrace) || at(Tok::FatArrow) || at(Tok::Assign)) {
      errorAtCurrent("a trait method has no body: end its signature with ';'");
      return nullptr;
    }
    if (!expect(Tok::Semi, "after a trait method's signature"))
      return nullptr;
    auto *fn = Ctx.make<FuncDecl>(span(start), name, std::move(params), retTy,
                                  nullptr);
    fn->setView(view);
    fn->setShared(shared);
    fn->setAtomicMethod(atomicMethod);
    fn->setAsync(async);
    fn->setResultMode(resultMode);
    fn->setModulePrivateInit(modulePrivateInit);
    return fn;
  }

  // `fn double(x: int) -> int => x * 2;` is the function whose body is
  // `{ return x * 2; }`; without the result type, `fn double(x: int) => x *
  // 2;`, the result type is the expression's (Sema infers it).  `=` is a
  // native function's (its C symbol), so after another it says so.
  if (at(Tok::Assign)) {
    errorAtCurrent("an expression body starts with '=>', not '=': 'fn " + name +
                   "(...) => ...;'");
    return nullptr;
  }
  // A class body's method whose signature ends with `;` is pure virtual: a
  // vtable slot with no definition (docs/language/05-classes.md); no other
  // function may leave out its body.  (An initializer is named as written,
  // `___init__` too, and `destroy` is reserved for the compiler-generated
  // destructor, as Sema says of one with a body.)
  if (at(Tok::Semi)) {
    if (kind != FuncKind::ClassMethod) {
      // `destroy` is reserved whatever its body: reported at the function,
      // as Sema reports one with a body (which names its type).
      if ((implMethod || kind == FuncKind::StaticFn) &&
          name == names::kMethodDestroy) {
        error(span(start), "'destroy' is reserved for the compiler-generated "
                           "destructor and cannot be declared");
        return nullptr;
      }
      std::string why;
      if (kind == FuncKind::StaticFn)
        why = "'" + name + "' has no body: a 'static fn' needs one";
      else if (implMethod && name == names::kMethodInit)
        why = "'" + std::string(spelled) +
              "' has no body: an initializer needs one";
      else if (implMethod)
        why = "'" + name +
              "' in an 'impl' block has no body: an 'impl' block's methods "
              "are called directly, so only a method in a class body can "
              "end its signature with ';' (a pure virtual method)";
      else
        why = "function '" + name +
              "' has no body: only a method in a class body can end its "
              "signature with ';' (a pure virtual method)";
      error(cur().Loc, why);
      return nullptr;
    }
    consume();
    auto *fn = Ctx.make<FuncDecl>(span(start), name, std::move(params), retTy,
                                  nullptr, std::move(typeParams));
    fn->setView(view);
    fn->setShared(shared);
    fn->setAtomicMethod(atomicMethod);
    fn->setAsync(async);
    fn->setResultMode(resultMode);
    fn->setModulePrivateInit(modulePrivateInit);
    fn->setTypeParamBounds(std::move(bounds));
    return fn;
  }
  CompoundStmt *body = nullptr;
  const bool expressionBody = at(Tok::FatArrow);
  if (expressionBody) {
    const size_t arrow = Pos;
    consume();
    SourceLocation from = cur().Loc;
    // A level of nesting, as the block `{ return ...; }` it stands for is.
    if (!enterNesting())
      return nullptr;
    if (at(Tok::KwRaise)) {
      // `fn f() -> ! E => raise E();`: `raise` is a statement, which the
      // body in braces holds.  Without a result type, no set is inferred:
      // the advice names none.
      const SourceLocation raiseLoc = consume().Loc;
      const size_t operandFrom = Pos;
      Expr *raised = parseExpression();
      leaveNesting();
      if (!raised)
        return nullptr;
      const char *what = kind == FuncKind::Free || kind == FuncKind::Native
                             ? "function"
                             : "method";
      std::string msg = std::string("'raise' is a statement: write the ") +
                        what + " with a block";
      if (retTy) {
        // The declaration as written up to `=>`, and the operand.
        auto text = [&](size_t a, size_t b) {
          // Views into one source buffer, as sourceText's.
          const char *first = Buf[a].Text.data();
          const char *last = Buf[b].Text.data() + Buf[b].Text.size();
          return std::string(first, last);
        };
        msg += ", '" + text(declFrom, arrow - 1) + " { raise " +
               text(operandFrom, Pos - 1) + "; }'";
      } else {
        msg += " and its result type";
      }
      error(raiseLoc, msg);
      return nullptr;
    }
    Expr *value = parseExpression();
    leaveNesting();
    if (!value)
      return nullptr;
    std::vector<Stmt *> ret{Ctx.make<ReturnStmt>(span(from), value)};
    body = Ctx.make<CompoundStmt>(span(from), std::move(ret));
    if (!expect(Tok::Semi, "after the function's expression"))
      return nullptr;
  } else {
    if (!at(Tok::LBrace)) {
      errorAtCurrent(kind == FuncKind::ClassMethod
                         ? "expected '{' or '=>' to start the method's body, "
                           "or ';' to end a pure virtual method's signature"
                         : "expected '{' or '=>' to start the function's body");
      return nullptr;
    }
    body = parseBlock();
    if (!body)
      return nullptr;
  }
  auto *fn = Ctx.make<FuncDecl>(span(start), name, std::move(params), retTy,
                                body, std::move(typeParams));
  fn->setInferredResult(expressionBody && !retTy);
  fn->setView(view);
  fn->setShared(shared);
  fn->setAtomicMethod(atomicMethod);
  fn->setAsync(async);
  fn->setResultMode(resultMode);
  fn->setModulePrivateInit(modulePrivateInit);
  fn->setTypeParamBounds(std::move(bounds));
  return fn;
}

// -- Blocks and statements

// The CompoundStmt's location is the empty range right after its `{`
// (docs/grammar.md); it is not widened by the statements added to it.
CompoundStmt *Parser::parseBlock() {
  if (!at(Tok::LBrace)) {
    errorAtCurrent("expected '{'");
    return nullptr;
  }
  const SourceLocation lbrace = consume().Loc;
  SourceLocation after(lbrace.getLineEnd(), lbrace.getColumnEnd(),
                       lbrace.getLineEnd(), lbrace.getColumnEnd());
  auto *block = Ctx.make<CompoundStmt>(after);
  if (!enterNesting()) {
    // The rest of this block is not parsed.  Skip it whole, through its
    // matching '}', and hand back an empty block: the enclosing block then
    // resumes after it, so the limit is the only error (#132).
    skipPastMatchingBrace();
    return block;
  }
  parseStatementsUntilBrace(block);
  leaveNesting();
  if (!expectCloseBrace("to close the block", lbrace))
    return nullptr;
  return block;
}

void Parser::parseStatementsUntilBrace(CompoundStmt *into) {
  while (!at(Tok::RBrace) && !at(Tok::Eof)) {
    Stmt *s = nullptr;
    size_t before = Pos;
    if (parseStatement(s)) {
      if (s)
        into->addStatement(s);
      continue;
    }
    if (Pos == before && !atBodilessDeclStart())
      consume(); // guarantee progress
    skipToStatementBoundary(before);
  }
}

// statement ::= ";" | expression ";" | expression "=" expression ";"
//             | varDecl "=" expression ";" | letDecl | destructure
//             | "return" expr? ";" | block | ifStmt | whileStmt | "break" ";"
//             | "continue" ";" | matchStmt | discardStmt
bool Parser::parseStatement(Stmt *&out) {
  out = nullptr;
  SourceLocation start = cur().Loc;
  switch (kind()) {
  case Tok::Semi:
    consume();
    return true;

  case Tok::KwReturn:
    return parseReturnStmt(out);

  case Tok::KwRaise:
    return parseRaiseStmt(out);

  case Tok::KwBreak:
    consume();
    if (!expect(Tok::Semi, "after 'break'"))
      return false;
    out = Ctx.make<BreakStmt>(span(start));
    return true;

  case Tok::KwContinue:
    consume();
    if (!expect(Tok::Semi, "after 'continue'"))
      return false;
    out = Ctx.make<ContinueStmt>(span(start));
    return true;

  case Tok::LBrace:
    out = parseBlock();
    return out != nullptr;

  case Tok::KwIf:
    if (ifStartsStatement()) {
      out = parseIfStmt();
      return out != nullptr;
    }
    return parseExprOrAssignStatement(out);

  case Tok::KwWhile:
    out = parseWhileStmt();
    return out != nullptr;

  case Tok::KwFor:
    out = parseForStmt();
    return out != nullptr;

  case Tok::KwLock:
    out = parseLockStmt();
    return out != nullptr;

  case Tok::KwParallel:
    // `parallel for` (the concurrency prototype).
    consume();
    if (!at(Tok::KwFor)) {
      errorAtCurrent("expected 'for' after 'parallel'");
      return false;
    }
    out = parseForStmt();
    if (!out)
      return false;
    cast<ForStmt>(out)->setParallel(true);
    return true;

  case Tok::KwElif:
    errorAtCurrent("an 'elif' follows the block of an 'if' or another "
                   "'elif'");
    return false;

  case Tok::KwMatch:
    out = parseMatchStmt();
    return out != nullptr;

  case Tok::Underscore:
    // `_ = e;` discards one value; `_, x = e;` destructures a tuple.
    if (kind(1) == Tok::Assign) {
      consume(); // `_`
      return parseDiscardStatement(start, out);
    }
    if (kind(1) != Tok::Comma) {
      consume(); // `_`
      errorAtCurrent("expected '=' (a discard, '_ = f();') or ',' (a "
                     "destructuring, '_, b = t;')");
      return false;
    }
    return parseDestructureStatement(start, {}, out);

  case Tok::KwLet:
    return parseLetDecl(out);

  case Tok::KwWeak:
    return parseWeakDecl(out);

  case Tok::KwView:
  case Tok::KwInout:
    // `view x = e;`, with the mode before the name.
    if (kind(1) == Tok::Ident &&
        (kind(2) == Tok::Assign || kind(2) == Tok::Colon)) {
      prefixBorrowError();
      return false;
    }
    return parseExprOrAssignStatement(out);

  case Tok::Ident: {
    // After a leading name the next token decides: `,` starts a
    // destructuring statement, `:` a typed declaration (which may itself be
    // the first destructuring target) or, with `view` / `inout` after it, a
    // local borrow, anything else an expression.  A block's `impl`
    // (after a body left unclosed) is a declaration, as `class` is.
    if (atWordImpl(true)) {
      errorAtCurrent("expected an expression");
      return false;
    }
    if (kind(1) == Tok::Comma)
      return parseDestructureStatement(start, {}, out);
    if (kind(1) == Tok::Colon &&
        (kind(2) == Tok::KwView || kind(2) == Tok::KwInout))
      return parseBorrowDecl(out);
    if (kind(1) == Tok::Colon)
      return parseTypedDecl(out);
    return parseExprOrAssignStatement(out);
  }

  default:
    return parseExprOrAssignStatement(out);
  }
}

// "return" expression? ";" (parseStatement).
bool Parser::parseReturnStmt(Stmt *&out) {
  SourceLocation start = consume().Loc; // "return"
  Expr *value = nullptr;
  if (!at(Tok::Semi)) {
    value = parseExpression();
    if (!value)
      return false;
  }
  if (!expect(Tok::Semi, "after the return statement"))
    return false;
  out = Ctx.make<ReturnStmt>(span(start), value);
  return true;
}

// "raise" expression ";" (parseStatement): the function leaves with the
// error, as a `return` leaves with a value.
bool Parser::parseRaiseStmt(Stmt *&out) {
  SourceLocation start = consume().Loc; // "raise"
  if (at(Tok::Semi) || at(Tok::RBrace) || at(Tok::Eof)) {
    errorAtCurrent("expected an expression after 'raise' (the error it "
                   "leaves with)");
    return false;
  }
  Expr *error = parseExpression();
  if (!error)
    return false;
  if (!expect(Tok::Semi, "after the raise statement"))
    return false;
  out = Ctx.make<RaiseStmt>(span(start), error);
  return true;
}

// varDecl "=" expression ";", or the first target of a destructuring
// (parseStatement).
bool Parser::parseTypedDecl(Stmt *&out) {
  SourceLocation start = cur().Loc;
  VarDecl *decl = parseVarDecl();
  if (!decl)
    return false;
  if (decl->isWeak() && !at(Tok::Comma)) {
    // `y: weak T? = x;`, `y: weak = x;`, or `y: weak T?;` (None).
    Expr *init = nullptr;
    if (accept(Tok::Assign)) {
      init = parseExpression();
      if (!init)
        return false;
    }
    const auto *qt =
        decl->getType() ? dyn_cast<QualifiedType>(decl->getType()) : nullptr;
    if (!init && (!decl->getType() || (qt && !qt->getInnerType()))) {
      error(start, "a 'weak' declaration needs a type or an initial value: "
                   "'" +
                       decl->getName() + ": weak Point? = x;'");
      return false;
    }
    auto *vd =
        Ctx.make<VarDecl>(span(start), decl->getName(), decl->getType(), init);
    vd->setWeak(true);
    auto *ds = Ctx.make<DeclStmt>(span(start), vd);
    if (!expect(Tok::Semi, "after the declaration"))
      return false;
    out = ds;
    return true;
  }
  if (at(Tok::Comma)) {
    std::vector<DestructureStmt::Target> targets;
    targets.push_back(DestructureStmt::Target{&decl->getName(), decl->getType(),
                                              decl->getLocation(),
                                              decl->isWeak()});
    return parseDestructureStatement(start, std::move(targets), out);
  }
  if (!expect(Tok::Assign, "(a variable declaration needs an initial "
                           "value)"))
    return false;
  Expr *init = parseExpression();
  if (!init)
    return false;
  // The declaration spans name through initializer; the `;` is only part of
  // the statement.
  auto *vd =
      Ctx.make<VarDecl>(span(start), decl->getName(), decl->getType(), init);
  auto *ds = Ctx.make<DeclStmt>(span(start), vd);
  if (!expect(Tok::Semi, "after the declaration"))
    return false;
  out = ds;
  return true;
}

// borrowDecl ::= IDENT ":" ( "view" | "inout" ) typeAnnotation? "="
//                expression ";"
bool Parser::parseBorrowDecl(Stmt *&out) {
  SourceLocation start = cur().Loc;
  const std::string &name = intern(consume().Text);
  consume(); // ":"
  ParamMode mode =
      consume().Kind == Tok::KwView ? ParamMode::View : ParamMode::Inout;
  Type *ty = nullptr;
  if (!at(Tok::Assign) && !at(Tok::Semi)) {
    ty = parseTypeAnnotation();
    if (!ty)
      return false;
  }
  if (at(Tok::Comma)) {
    error(cur().Loc, std::string("a destructuring target cannot be '") +
                         paramModeName(mode) + "'");
    return false;
  }
  const std::string needsInit = std::string("(a '") + paramModeName(mode) +
                                "' local needs an initial value)";
  if (!expect(Tok::Assign, needsInit.c_str()))
    return false;
  Expr *init = parseExpression();
  if (!init)
    return false;
  auto *vd = Ctx.make<VarDecl>(span(start), name, ty, init);
  vd->setMode(mode);
  auto *ds = Ctx.make<DeclStmt>(span(start), vd);
  if (!expect(Tok::Semi, "after the declaration"))
    return false;
  out = ds;
  return true;
}

// `view x = e;` or `inout x: int = e;`, with the mode before the name: say
// where it goes.
void Parser::prefixBorrowError() {
  Token modeTok = consume();
  std::string mode(modeTok.Text);
  std::string name(consume().Text);
  std::string fix = name + ": " + mode;
  if (accept(Tok::Colon)) {
    ++Speculating; // a bad type is not reported on its own
    Type *ty = parseTypeAnnotation();
    --Speculating;
    fix += " " + (ty ? typeName(ty) : std::string("T"));
  }
  error(modeTok.Loc, "'" + mode +
                         "' goes after the colon, before the type: write '" +
                         fix + " = ...'");
}

// letDecl ::= "let" IDENT ( ":" typeAnnotation )? "=" expression ";"
//           | "let" "_" "=" expression ";"   -- parseDiscardStatement
bool Parser::parseLetDecl(Stmt *&out) {
  SourceLocation start = consume().Loc; // "let"
  // `let _ = e;` discards the value, as `_ = e;` does.
  if (at(Tok::Underscore)) {
    if (kind(1) == Tok::Assign) {
      consume(); // `_`
      return parseDiscardStatement(start, out);
    }
    consume(); // `_`
    if (at(Tok::Comma))
      error(cur().Loc, "'let' declares one variable; destructuring with "
                       "'let' is not supported yet");
    else
      errorAtCurrent("expected '=' after 'let _' (a discard, 'let _ = f();')");
    return false;
  }
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a variable name after 'let'");
    return false;
  }
  const std::string &name = intern(consume().Text);
  Type *ty = nullptr;
  if (accept(Tok::Colon)) {
    if (at(Tok::KwWeak)) {
      error(cur().Loc, "a 'weak' local cannot be 'let': it reads None once "
                       "its object is gone, and is assigned as it walks; "
                       "write '" +
                           std::string(name) + ": weak = ...'");
      return false;
    }
    if (at(Tok::KwView) || at(Tok::KwInout)) {
      error(cur().Loc, "a local borrow cannot be 'let': a '" +
                           std::string(cur().Text) +
                           "' local always names what it was given");
      return false;
    }
    ty = parseTypeAnnotation();
    if (!ty)
      return false;
  }
  if (at(Tok::Comma)) {
    error(cur().Loc, "'let' declares one variable; destructuring with 'let' "
                     "is not supported yet");
    return false;
  }
  if (!expect(Tok::Assign, "(a 'let' declaration needs an initial value)"))
    return false;
  Expr *init = parseExpression();
  if (!init)
    return false;
  // Like a typed declaration, the VarDecl ends with its initializer and the
  // `;` is only part of the statement; both start at `let`.
  auto *vd = Ctx.make<VarDecl>(span(start), name, ty, init);
  vd->setLet(true);
  auto *ds = Ctx.make<DeclStmt>(span(start), vd);
  if (!expect(Tok::Semi, "after the declaration"))
    return false;
  out = ds;
  return true;
}

// `_ = expression ;` and `let _ = expression ;`: the value is evaluated for
// its effect and discarded.  It is an expression statement, so the same rules
// hold (visitExprStmt): a task must still be awaited and a result still
// handled.  @p start is the `_` (or the `let`); the caller has consumed up to
// and including the `_`, and seen that the `=` is next.
bool Parser::parseDiscardStatement(SourceLocation start, Stmt *&out) {
  consume(); // `=`
  Expr *value = parseExpression();
  if (!value)
    return false;
  if (!expect(Tok::Semi, "after the discard"))
    return false;
  out = Ctx.make<ExprStmt>(span(start), value);
  return true;
}

// weakDecl ::= "weak" IDENT ( ":" typeAnnotation )? ( "=" expression )? ";"
//
// A weak reference (docs/language/16-memory.md): the type is `T?` of a
// class `T` (Sema checks), given or inferred from the initializer; without
// an initializer the local starts as None.
bool Parser::parseWeakDecl(Stmt *&out) {
  // `weak y: T? = x;`, the spelling before `y: weak T? = x;`: an error,
  // parsed on so that `y`'s uses are checked.
  if (kind(1) == Tok::Ident)
    weakPrefixError();
  SourceLocation start = consume().Loc; // "weak"
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a variable name after 'weak'");
    return false;
  }
  const std::string &name = intern(consume().Text);
  Type *ty = nullptr;
  if (accept(Tok::Colon)) {
    if (at(Tok::KwView) || at(Tok::KwInout)) {
      error(cur().Loc, "a 'weak' local is not a borrow: it holds a weak "
                       "reference of its own, so it cannot be '" +
                           std::string(cur().Text) + "'");
      return false;
    }
    ty = parseTypeAnnotation();
    if (!ty)
      return false;
  }
  if (at(Tok::Comma)) {
    error(cur().Loc, "'weak' declares one variable; destructuring with "
                     "'weak' is not supported");
    return false;
  }
  Expr *init = nullptr;
  if (accept(Tok::Assign)) {
    init = parseExpression();
    if (!init)
      return false;
  }
  if (!ty && !init) {
    error(start, "a 'weak' declaration needs a type or an initial value: "
                 "'" +
                     std::string(name) + ": weak Point? = x;'");
    return false;
  }
  auto *vd = Ctx.make<VarDecl>(span(start), name, ty, init);
  vd->setWeak(true);
  auto *ds = Ctx.make<DeclStmt>(span(start), vd);
  if (!expect(Tok::Semi, "after the declaration"))
    return false;
  out = ds;
  return true;
}

namespace {

/// The operator of the compound assignment token @p k (`+=` is Add); `>>=`
/// is two tokens (parseExprOrAssignStatement).
std::optional<BinaryOpcode> compoundOpcode(Tok k) {
  switch (k) {
  case Tok::PlusAssign:
    return BinaryOpcode::Add;
  case Tok::MinusAssign:
    return BinaryOpcode::Sub;
  case Tok::StarAssign:
    return BinaryOpcode::Mul;
  case Tok::SlashAssign:
    return BinaryOpcode::Div;
  case Tok::PercentAssign:
    return BinaryOpcode::Mod;
  case Tok::AmpAssign:
    return BinaryOpcode::BitAnd;
  case Tok::PipeAssign:
    return BinaryOpcode::BitOr;
  case Tok::CaretAssign:
    return BinaryOpcode::BitXor;
  case Tok::LessLessAssign:
    return BinaryOpcode::Shl;
  default:
    return std::nullopt;
  }
}

} // namespace

// A compound assignment `target op= value` is `target = target op value`
// (docs/grammar.md): the parser builds the assignment, reading the target
// with a copy of its expression, and marks a field's or an element's
// compound, so that the target's parts are evaluated once.  `>>=` is a `>`
// directly followed by a `>=`, where the expression ended
// (binaryOperatorAt).
bool Parser::parseExprOrAssignStatement(Stmt *&out) {
  SourceLocation start = cur().Loc;
  ChainScope chain(*this);
  Expr *lhs = parseExpression();
  if (!lhs)
    return false;
  unsigned height = chain.take();

  const bool shiftAssign = binaryOperatorAt().EndsExpression;
  const std::optional<BinaryOpcode> compound =
      shiftAssign ? BinaryOpcode::Shr : compoundOpcode(kind());
  if (!compound && !at(Tok::Assign)) {
    chain.finish(height);
    if (!expect(Tok::Semi, "after the expression"))
      return false;
    out = Ctx.make<ExprStmt>(span(start), lhs);
    return true;
  }
  const SourceLocation opLoc = cur().Loc;
  std::string opText(consume().Text);
  if (shiftAssign)
    opText += consume().Text; // the `>=` of `>>=`

  // Check the target before the value so that recovery resumes at this
  // statement's `;` rather than the next one's.
  if (!isa<Identifier>(lhs) && !isa<MemberAccessExpr>(lhs) &&
      !isa<SubscriptExpr>(lhs) && !isa<TupleIndexExpr>(lhs)) {
    error(start, "left-hand side of '" + opText +
                     "' must be an identifier, field access, or subscript");
    return false;
  }
  Expr *value = parseExpression();
  if (!value)
    return false;
  height = std::max(height, chain.take());
  // `x += e` is `x = x + e`: its `+` is a link over both.
  if (compound && !checkChain(++height, opLoc))
    return false;
  chain.finish(height);
  if (compound)
    value =
        Ctx.make<BinaryExpr>(span(start), *compound, cloneTarget(lhs), value);
  if (!expect(Tok::Semi, "after the assignment"))
    return false;
  out = assignment(span(start), lhs, value);
  if (compound) {
    if (auto *m = dyn_cast<MemberAssignStmt>(out))
      m->setCompound(true);
    else if (auto *a = dyn_cast<SubscriptAssignStmt>(out))
      a->setCompound(true);
  }
  return true;
}

// A copy of the target @p lhs of a compound assignment, which reads it
// (parseExprOrAssignStatement).
Expr *Parser::cloneTarget(Expr *lhs) {
  return ast::ASTCloner(Ctx, {}).cloneExpr(lhs);
}

// The statement `lhs = value` at @p loc (parseExprOrAssignStatement).
Stmt *Parser::assignment(SourceLocation loc, Expr *lhs, Expr *value) {
  Stmt *out = nullptr;
  if (auto *id = dyn_cast<Identifier>(lhs)) {
    out = Ctx.make<AssignStmt>(loc, id, value);
  } else if (auto *ma = dyn_cast<MemberAccessExpr>(lhs)) {
    out = Ctx.make<MemberAssignStmt>(loc, ma->getReceiver(), ma->getFieldName(),
                                     value);
  } else if (auto *se = dyn_cast<SubscriptExpr>(lhs)) {
    out = Ctx.make<SubscriptAssignStmt>(loc, se->getArray(), se->getIndex(),
                                        value);
  } else {
    // `t.0 = v` is well-formed syntax but tuples are immutable: hand it to
    // Sema as a member assignment whose "field" is the index so the
    // rejection is a typed diagnostic rather than a parse error.
    auto *ti = cast<TupleIndexExpr>(lhs);
    out = Ctx.make<MemberAssignStmt>(
        loc, ti->getTuple(), Ctx.intern(std::to_string(ti->getIndex())), value);
  }
  return out;
}

// destructureTarget ::= IDENT | IDENT ":" typeAnnotation | "_"
bool Parser::parseDestructureTarget(DestructureStmt::Target &out) {
  SourceLocation start = cur().Loc;
  if (accept(Tok::Underscore)) {
    out = DestructureStmt::Target{&intern(""), nullptr, start};
    return true;
  }
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a destructuring target (a name or '_')");
    return false;
  }
  const std::string &name = intern(consume().Text);
  Type *ty = nullptr;
  bool weak = false;
  if (accept(Tok::Colon)) {
    // `w: weak Node?` (or `w: weak`, its type the element's).
    weak = at(Tok::KwWeak);
    if (weak) {
      if (!parseWeakAnnotation(ty))
        return false;
    } else {
      ty = parseTypeAnnotation();
      if (!ty)
        return false;
    }
  }
  out = DestructureStmt::Target{&name, ty, span(start), weak};
  return true;
}

// destructure ::= target ( "," target )+ "=" expression ";"
// @p targets holds the targets already parsed by the caller (at most one).
bool Parser::parseDestructureStatement(
    SourceLocation start, std::vector<DestructureStmt::Target> targets,
    Stmt *&out) {
  if (targets.empty()) {
    DestructureStmt::Target t;
    if (!parseDestructureTarget(t))
      return false;
    targets.push_back(t);
  }
  if (!expect(Tok::Comma, "(destructuring needs at least two targets)"))
    return false;
  do {
    DestructureStmt::Target t;
    if (!parseDestructureTarget(t))
      return false;
    targets.push_back(t);
  } while (accept(Tok::Comma));

  if (!expect(Tok::Assign, "after the destructuring targets"))
    return false;
  Expr *value = parseExpression();
  if (!value)
    return false;
  if (!expect(Tok::Semi, "after the destructuring statement"))
    return false;
  out = Ctx.make<DestructureStmt>(span(start), std::move(targets), value);
  return true;
}

// A statement starting with `if` is an if-statement when its condition is
// followed by `{`, and an expression statement whose expression is a ternary
// (`if c then a else b;`) when it is followed by `then`.  The first of the two
// that is outside any brackets and not a nested ternary's decides; scanning
// the token buffer costs nothing and avoids speculative parsing.
bool Parser::ifStartsStatement() {
  unsigned depth = 0;   // open ( [ {
  unsigned ternary = 0; // nested `if`s still waiting for their `then`
  for (size_t i = 1;; ++i) {
    switch (kind(i)) {
    case Tok::Eof:
      return true; // unbalanced: report it as a broken if-statement
    case Tok::LParen:
    case Tok::LBracket:
      ++depth;
      break;
    case Tok::RParen:
    case Tok::RBracket:
    case Tok::RBrace:
      if (depth == 0)
        return true; // reported as a missing block
      --depth;
      break;
    case Tok::LBrace:
      if (depth == 0)
        return true;
      ++depth;
      break;
    case Tok::Semi:
      if (depth == 0)
        return true; // reported as a missing block
      break;
    case Tok::KwIf:
      if (depth == 0)
        ++ternary;
      break;
    case Tok::KwThen:
      if (depth == 0 && ternary-- == 0)
        return false;
      break;
    default:
      break;
    }
  }
}

// ifStmt   ::= "if" expression block elseTail?
// elseTail ::= "elif" expression block elseTail? | "else" block
// An `elif` is an IfStmt nested as the else branch, as `else if` was, and so
// a level of nesting, as that `if` in an `else` block would be: the passes
// after parsing, down to the MLIR backend's regions, nest each one in the
// one before.  The chain is parsed in a loop, its levels all left at its end.
Stmt *Parser::parseIfStmt() {
  struct Branch {
    SourceLocation Start; // of the `if` or the `elif`
    Expr *Cond;
    CompoundStmt *Then;
  };
  std::vector<Branch> branches;
  SavedDepth savedDepth(*this);
  Stmt *elseBranch = nullptr;
  for (;;) {
    if (!branches.empty() && !enterNesting())
      return nullptr;
    SourceLocation start = consume().Loc; // "if" or "elif"
    Expr *cond = parseExpression();
    if (!cond)
      return nullptr;
    if (!at(Tok::LBrace)) {
      errorAtCurrent("expected '{' after the 'if' condition");
      return nullptr;
    }
    // A block one level too deep is skipped, the limit its error
    // (parseBlock), and every branch after it is as deep or deeper: skip
    // them whole too, so the limit is the chain's only error.
    const bool tooDeep = Depth >= kMaxNesting;
    CompoundStmt *thenBlock = parseBlock();
    if (!thenBlock)
      return nullptr;
    branches.push_back({start, cond, thenBlock});
    if (tooDeep) {
      skipElseTail();
      break;
    }
    if (at(Tok::KwElif))
      continue;
    if (accept(Tok::KwElse)) {
      if (at(Tok::KwIf)) {
        errorAtCurrent("an if-statement spells 'else if' as 'elif'");
        return nullptr;
      }
      elseBranch = parseBlock();
      if (!elseBranch)
        return nullptr;
    }
    break;
  }
  // Innermost first: each `elif` is the else branch of the branch before.
  for (auto it = branches.rbegin(); it != branches.rend(); ++it)
    elseBranch =
        Ctx.make<IfStmt>(span(it->Start), it->Cond, it->Then, elseBranch);
  return elseBranch;
}

// whileStmt ::= "while" expression block
Stmt *Parser::parseWhileStmt() {
  SourceLocation start = consume().Loc; // "while"
  Expr *cond = parseExpression();
  if (!cond)
    return nullptr;
  if (!at(Tok::LBrace)) {
    errorAtCurrent("expected '{' after the 'while' condition");
    return nullptr;
  }
  CompoundStmt *body = parseBlock();
  if (!body)
    return nullptr;
  return Ctx.make<WhileStmt>(span(start), cond, body);
}

// forStmt ::= "for" IDENT ( ":" typeAnnotation )? "in" expression
//             ( ".." | "..=" ) expression ( "step" expression )? block
//
// `in` and `step` are not keywords: an identifier there (after the
// variable, after the range's end) can only be them, so a variable or a
// field may still be named `in` or `step`.
Stmt *Parser::parseForStmt() {
  SourceLocation start = consume().Loc; // "for"
  if (!at(Tok::Ident) && !at(Tok::Underscore)) {
    errorAtCurrent("expected the loop variable's name or '_' after 'for'");
    return nullptr;
  }
  // `_` binds no name: the VarDecl's name is empty.
  Token name = consume();
  Type *ty = nullptr;
  if (accept(Tok::Colon)) {
    ty = parseTypeAnnotation();
    if (!ty)
      return nullptr;
  }
  // The VarDecl spans the name and its annotation.
  auto *var = Ctx.make<VarDecl>(
      span(name.Loc), intern(name.Kind == Tok::Underscore ? "" : name.Text), ty,
      nullptr);
  if (!at(Tok::Ident) || cur().Text != "in") {
    errorAtCurrent("expected 'in' after the 'for' loop's variable");
    return nullptr;
  }
  consume();
  Expr *first = parseExpression();
  if (!first)
    return nullptr;
  if (!at(Tok::DotDot) && !at(Tok::DotDotEq)) {
    errorAtCurrent("expected '..' or '..=' in the 'for' loop's range "
                   "('start..end')");
    return nullptr;
  }
  const bool inclusive = consume().Kind == Tok::DotDotEq;
  Expr *last = parseExpression();
  if (!last)
    return nullptr;
  Expr *step = nullptr;
  if (at(Tok::Ident) && cur().Text == "step") {
    consume();
    step = parseExpression();
    if (!step)
      return nullptr;
  }
  if (!at(Tok::LBrace)) {
    errorAtCurrent(step ? "expected '{' after the 'for' loop's step"
                        : "expected 'step' or '{' after the 'for' loop's "
                          "range");
    return nullptr;
  }
  CompoundStmt *body = parseBlock();
  if (!body)
    return nullptr;
  return Ctx.make<ForStmt>(span(start), var, first, last, step, inclusive,
                           body);
}

// lockStmt ::= "lock" expression "as" IDENT ":" ( "view" | "inout" ) block
// (the concurrency prototype)
Stmt *Parser::parseLockStmt() {
  SourceLocation start = consume().Loc; // "lock"
  Expr *cell = parseExpression();
  if (!cell)
    return nullptr;
  if (!expect(Tok::KwAs, "after the 'lock' statement's cell"))
    return nullptr;
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a name for the cell's contents after 'as'");
    return nullptr;
  }
  Token name = consume();
  if (!expect(Tok::Colon, "after the name"))
    return nullptr;
  ParamMode mode = ParamMode::View;
  if (accept(Tok::KwInout)) {
    mode = ParamMode::Inout;
  } else if (!accept(Tok::KwView)) {
    errorAtCurrent("expected 'view' or 'inout': how the block reaches the "
                   "cell's contents");
    return nullptr;
  }
  if (!at(Tok::LBrace)) {
    errorAtCurrent("expected '{' to open the 'lock' block");
    return nullptr;
  }
  CompoundStmt *body = parseBlock();
  if (!body)
    return nullptr;
  auto *binding =
      Ctx.make<VarDecl>(span(name.Loc), intern(name.Text), nullptr, nullptr);
  binding->setMode(mode);
  return Ctx.make<LockStmt>(span(start), cell, binding, body);
}

// matchStmt ::= "match" expression ( "{" matchArm+ "}" | "as" matchArm )
Stmt *Parser::parseMatchStmt() {
  SourceLocation start = consume().Loc; // "match"
  Expr *subject = parseExpression();
  if (!subject)
    return nullptr;
  if (accept(Tok::KwAs)) {
    // `match s as str: view Str { }`: one arm, written after `as` as it
    // would be written in the braces, and named there as a `lock`
    // statement names its cell's contents.  Anything else the subject may
    // be is passed over, so the arms for it are not written; a subject
    // whose every case must be taken, a result, still needs them all.
    MatchArm *arm = parseMatchArm();
    if (!arm)
      return nullptr;
    return Ctx.make<MatchStmt>(span(start), subject,
                               std::vector<MatchArm *>{arm});
  }
  SourceLocation open = cur().Loc;
  if (!expect(Tok::LBrace, "after the match subject, or 'as' for one arm"))
    return nullptr;
  if (!enterNesting())
    return nullptr;
  std::vector<MatchArm *> arms;
  bool ok = true;
  if (at(Tok::RBrace)) {
    errorAtCurrent("expected a match arm (a match needs at least one)");
    ok = false;
  }
  while (!at(Tok::RBrace) && !at(Tok::Eof)) {
    size_t before = Pos;
    if (MatchArm *arm = parseMatchArm()) {
      arms.push_back(arm);
      continue;
    }
    ok = false;
    if (Pos == before && !atBodilessDeclStart())
      consume();
    skipToMemberBoundary(before); // to the next arm
  }
  leaveNesting();
  if (!expectCloseBrace("to close the match", open) || !ok)
    return nullptr;
  return Ctx.make<MatchStmt>(span(start), subject, std::move(arms));
}

// matchArm ::= "!"? typeArm
//            | IDENT ":" "_" "{" stmts "}"     -- binds what the arms above
//                                                  leave (20-errors.md)
//            | literal "{" stmts "}" | "-" ( INT | FLOAT ) "{" stmts "}"
//            | "_" "{" stmts "}"
// typeArm  ::= typeAnnotation "{" stmts "}"
//            | IDENT ":" ( "view" | "inout" )? typeAnnotation "{" stmts "}"
// The `!` marks an error arm (20-errors.md, "Matching a result").
MatchArm *Parser::parseMatchArm() {
  SourceLocation start = cur().Loc;
  const std::string *binding = &intern("");
  Type *armType = nullptr;
  Expr *pattern = nullptr;
  ParamMode mode = ParamMode::Value;

  // `! e: NotFound { }`: an error arm.  The mark goes on a type arm only:
  // `_` and `e: _` take what the arms above leave, a literal a value.  An
  // error is reported once and the arm read as if unmarked.
  bool marked = false;
  if (at(Tok::Not)) {
    const Token bang = consume();
    marked = true;
    if (at(Tok::Not)) {
      error(cur().Loc, "an error arm takes one '!': drop the second '!'");
      while (accept(Tok::Not)) {
      }
    }
    if ((at(Tok::Underscore) && kind(1) != Tok::Colon) ||
        (at(Tok::Ident) && kind(1) == Tok::Colon &&
         kind(2) == Tok::Underscore)) {
      const std::string arm = at(Tok::Underscore)
                                  ? std::string("_")
                                  : std::string(cur().Text) + ": _";
      error(bang.Loc, "'" + arm +
                          "' takes what the arms above leave, error or not: "
                          "drop the '!'");
      marked = false;
    } else if (isLiteralToken(kind()) ||
               (at(Tok::Minus) &&
                (kind(1) == Tok::Int || kind(1) == Tok::Float))) {
      // A `-` before anything but a number is reported below, once.
      error(bang.Loc, "'!' marks an arm that names an error type, not a "
                      "literal pattern: drop the '!'");
      marked = false;
    }
  }

  if (at(Tok::Underscore) && kind(1) == Tok::Colon) {
    // `_: NotFound { }`: an arm that binds nothing names its type alone.
    const Token underscore = consume();
    consume();     // ':'
    ++Speculating; // a bad type is not reported on its own
    Type *ty = parseTypeAnnotation();
    --Speculating;
    error(underscore.Loc,
          "an arm without a binding names its type alone: write the arm as '" +
              std::string(marked ? "! " : "") +
              (ty ? typeName(ty) : std::string("T")) + "'");
    return nullptr;
  }
  if (atWordImpl(true)) {
    // A block's `impl` (after a match left unclosed) is a
    // declaration, as `class` is, and no arm's type.
    errorAtCurrent("expected a type");
    return nullptr;
  }
  if (accept(Tok::Underscore)) {
    // wildcard
  } else if (isLiteralToken(kind())) {
    pattern = parseLiteral();
  } else if (at(Tok::Minus) && (kind(1) == Tok::Int || kind(1) == Tok::Float)) {
    // `-1`, `-2.5`: a negative number, one literal of the negated value
    // spanning the `-` (as the AST interchange format's `(int -1)` is).
    // `-9223372036854775808` is INT64_MIN; a larger magnitude is out of
    // range.
    consume(); // '-'
    Token t = consume();
    if (t.Kind == Tok::Int) {
      if (t.IntValue > static_cast<uint64_t>(INT64_MAX) + 1) {
        error(span(start), "integer is out of range: -" + std::string(t.Text));
        return nullptr;
      }
      pattern = Ctx.make<IntegerLiteral>(span(start),
                                         static_cast<int64_t>(0 - t.IntValue));
    } else
      pattern = Ctx.make<FloatLiteral>(span(start), -t.FloatValue);
  } else if (at(Tok::Minus)) {
    // A `-` starts no other pattern (and no type): what follows it is wrong.
    consume(); // '-'
    errorAtCurrent("expected a number after '-' in a match pattern");
    return nullptr;
  } else {
    if ((at(Tok::KwView) || at(Tok::KwInout)) && kind(1) == Tok::Ident &&
        kind(2) == Tok::Colon) {
      prefixModeError(); // `view n: T`
      return nullptr;
    }
    if (at(Tok::Ident) && kind(1) == Tok::Colon) {
      binding = &intern(consume().Text);
      consume(); // ':'
      if (at(Tok::KwView) || at(Tok::KwInout))
        mode =
            consume().Kind == Tok::KwView ? ParamMode::View : ParamMode::Inout;
    }
    // `e: _ { }`: the wildcard arm, binding what the arms above leave.  It
    // says how it binds them as a named type's arm does: `e: view _`.
    if (!binding->empty() && accept(Tok::Underscore)) {
      CompoundStmt *body = parseBlock();
      if (!body)
        return nullptr;
      auto *wild = Ctx.make<MatchArm>(span(start), *binding,
                                      static_cast<Type *>(nullptr), body);
      wild->setMode(mode);
      return wild;
    }
    armType = parseTypeAnnotation();
    if (!armType)
      return nullptr;
  }

  CompoundStmt *body = parseBlock();
  if (!body)
    return nullptr;
  if (pattern)
    return Ctx.make<MatchArm>(span(start), *binding, pattern, body);
  auto *arm = Ctx.make<MatchArm>(span(start), *binding, armType, body);
  arm->setMode(mode);
  arm->setErrorMark(marked && armType);
  return arm;
}

// -- Types
//
// typeAnnotation ::= primaryType ( "[" "]" | "?" )*
// primaryType ::= IDENT | modulePath "::" IDENT
//               | IDENT "<" typeArgList ">" | modulePath "::" IDENT "<"
//               typeArgList ">" | "(" typeAnnotation ( "," typeAnnotation )+
//               ")"

bool Parser::parseTypeArgList(std::vector<Type *> &out,
                              std::vector<SourceLocation> *starts) {
  do {
    if (starts)
      starts->push_back(cur().Loc);
    Type *t = parseTypeAnnotation();
    if (!t)
      return false;
    out.push_back(t);
  } while (accept(Tok::Comma));
  return true;
}

Type *Parser::parsePrimaryType() {
  SourceLocation start = cur().Loc;

  if (accept(Tok::LParen)) {
    if (!enterNesting())
      return nullptr;
    // `(T1, T2)` is a tuple type and `(T1, T2) -> R` a function type: the
    // `->` after the `)` decides, so the elements are parsed alike, a
    // parameter's mode kept until it is known which it is.
    std::vector<Type *> elems;
    std::vector<ParamMode> modes;
    SourceLocation firstModeLoc;
    bool anyMode = false;
    if (!at(Tok::RParen)) {
      do {
        ParamMode mode = ParamMode::Value;
        if (at(Tok::KwView) || at(Tok::KwInout)) {
          if (!anyMode)
            firstModeLoc = cur().Loc;
          anyMode = true;
          mode = consume().Kind == Tok::KwView ? ParamMode::View
                                               : ParamMode::Inout;
        }
        Type *t = parseTypeAnnotation();
        if (!t) {
          leaveNesting();
          return nullptr;
        }
        elems.push_back(t);
        modes.push_back(mode);
      } while (accept(Tok::Comma));
    }
    leaveNesting();
    const bool functionType = at(Tok::RParen) && kind(1) == Tok::Arrow;
    if (!functionType) {
      if (elems.empty()) {
        errorAtCurrent("expected a type");
        return nullptr;
      }
      if (anyMode) {
        error(firstModeLoc, "a tuple element has no mode: 'view' and 'inout' "
                            "go on a function type's parameters ('(view Str) "
                            "-> int')");
        return nullptr;
      }
      // `((int) -> int)[3]`: a function type takes a suffix in parentheses,
      // and so does a result: `(int ! E)?`, `(int ! A) ! B`.
      if (elems.size() == 1 && !isa<FunctionType>(elems[0]) &&
          !isa<FallibleType>(elems[0]) &&
          !expect(Tok::Comma,
                  "(a tuple type needs at least two element types; there "
                  "are no parenthesised types)"))
        return nullptr;
      if (!expect(Tok::RParen, "to close the tuple type"))
        return nullptr;
      if (elems.size() == 1)
        return elems[0];
      return Ctx.make<TupleType>(span(start), std::move(elems));
    }
    consume(); // ')'
    consume(); // '->'
    if (at(Tok::KwView) || at(Tok::KwInout)) {
      error(cur().Loc, "a function type's result is a copy: '-> " +
                           std::string(cur().Text) +
                           " T' is not supported in a function type");
      return nullptr;
    }
    // The result is a level of nesting, as the parameters are: `() -> ()
    // -> ...` nests one level per arrow.
    if (!enterNesting())
      return nullptr;
    Type *ret = parseTypeAnnotation();
    leaveNesting();
    if (!ret)
      return nullptr;
    return Ctx.make<FunctionType>(span(start), std::move(elems),
                                  std::move(modes), ret);
  }

  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a type");
    return nullptr;
  }
  std::string name(consume().Text);
  bool qualified = false;
  while (at(Tok::ColonColon) && kind(1) == Tok::Ident) {
    consume();
    name += "::";
    name += std::string(consume().Text);
    qualified = true;
  }

  if (accept(Tok::Less)) {
    if (!enterNesting())
      return nullptr;
    std::vector<Type *> args;
    std::vector<SourceLocation> starts;
    bool ok = parseTypeArgList(args, &starts);
    leaveNesting();
    if (!ok || !expectCloseTypeArgs())
      return nullptr;
    LastTypeArgStarts = std::move(starts);
    return Ctx.make<GenericType>(span(start), intern(name), std::move(args));
  }

  if (qualified) {
    // module::Type: registered under that exact qualified name by SemaImport;
    // Sema resolves it through lookupType.
    return Ctx.make<ClassType>(span(start), intern(name), nullptr);
  }
  if (Type *ty = Ctx.lookupType(name))
    return ty; // builtin (int, ...) or bootstrap class (Str, Obj, ...)
  // Unknown at parse time: a user class, possibly declared later.  Sema's
  // resolveType validates it.
  return Ctx.make<ClassType>(span(start), intern(name), nullptr);
}

// typeAnnotation ::= plainAnnotation ( "!" errorSet )?
//                  | "!" errorSet                    -- no value: `! E`
// errorSet       ::= errorType ( "|" errorType )*
// errorType      ::= IDENT | modulePath "::" IDENT
//                  | IDENT "<" typeArgList ">" | modulePath "::" IDENT "<"
//                  typeArgList ">"
//
// A result (docs/language/20-errors.md).  `!` binds loosest: the suffixes
// and a qualifier are the success's (`int? ! E`, `mutable C ! E`), and a
// result is made optional, an array or another result's success in
// parentheses (`(int ! E)?`, `(int ! A) ! B`).  `|` separates the members
// only here, after a type's `!`.
Type *Parser::parseTypeAnnotation() {
  SourceLocation start = cur().Loc;
  // `future T`: a task's handle, its `T` reached by `await`.  It covers the
  // whole type after it, a result's errors included (`future int ! E` is a
  // task of an `int ! E`); alone, in a declaration, the `T` is inferred.
  if (accept(Tok::KwFuture)) {
    if (at(Tok::Assign) || at(Tok::Semi) || at(Tok::Comma) || at(Tok::RParen) ||
        at(Tok::LBrace))
      return Ctx.make<TaskType>(span(start), nullptr);
    SavedDepth savedDepth(*this);
    if (!enterNesting())
      return nullptr;
    Type *inner = parseTypeAnnotation();
    if (!inner)
      return nullptr;
    return Ctx.make<TaskType>(span(start), inner);
  }
  if (at(Tok::Not))
    return parseErrorSet(start, nullptr);
  Type *ty = parsePlainAnnotation();
  if (!ty || !at(Tok::Not))
    return ty;
  return parseErrorSet(start, ty);
}

std::string Parser::errorMemberText() {
  // Up to a `|` or a token that ends a type where one is written (`{ => ;
  // , ) > = in`), with `()` and `[]` balanced.
  size_t k = 0;
  unsigned depth = 0;
  for (;; ++k) {
    const Tok t = kind(k);
    if (t == Tok::Eof)
      break;
    if (t == Tok::LParen || t == Tok::LBracket) {
      ++depth;
      continue;
    }
    if (t == Tok::RParen || t == Tok::RBracket) {
      if (depth == 0)
        break;
      --depth;
      continue;
    }
    if (depth > 0)
      continue;
    if (t == Tok::Pipe || t == Tok::LBrace || t == Tok::FatArrow ||
        t == Tok::Semi || t == Tok::Comma || t == Tok::Greater ||
        t == Tok::Assign || (t == Tok::Ident && peek(k).Text == "in"))
      break;
  }
  return k == 0 ? std::string(cur().Text) : sourceText(0, k - 1);
}

Type *Parser::parseErrorMember(const char *after) {
  // A name: an error type.
  if (at(Tok::Ident) && cur().Text != names::kTypeVoid)
    return parsePrimaryType();
  // What else starts a type is a type that cannot be a member.
  if (at(Tok::Ident) || at(Tok::LParen) || at(Tok::KwMutable) ||
      at(Tok::KwShared) || at(Tok::KwMutex) || at(Tok::KwAtomic) ||
      at(Tok::KwView) || at(Tok::KwInout)) {
    error(cur().Loc, "an error set's member is the name of an error type, "
                     "not '" +
                         errorMemberText() + "'");
    return nullptr;
  }
  errorAtCurrent(std::string("expected an error type after ") + after);
  return nullptr;
}

bool Parser::parseErrorMembers(std::vector<Type *> &out) {
  const char *after = "'!'";
  for (;;) {
    Type *member = parseErrorMember(after);
    if (!member)
      return false;
    out.push_back(member);
    const bool doublePipe = at(Tok::Pipe) && kind(1) == Tok::Pipe;
    if (doublePipe || at(Tok::PipeAssign)) {
      // `A || B`, `A |= B`: the separator is `|`.  The bad separator is two
      // tokens for `||` (a `|` then a `|`) and one for `|=`.
      const size_t sep = doublePipe ? 2 : 1;
      const SourceLocation loc = cur().Loc;
      std::string set;
      for (const Type *t : out)
        set += typeName(const_cast<Type *>(t)) + " | ";
      Type *next = nullptr;
      if (kind(sep) == Tok::Ident) {
        const size_t saved = Pos;
        const SourceLocation savedEnd = PrevEnd;
        for (size_t i = 0; i < sep; ++i)
          consume();
        ++Speculating;
        next = parseErrorMember(after);
        --Speculating;
        Pos = saved;
        PrevEnd = savedEnd;
      }
      if (next)
        error(loc, "an error set separates its types with '|': '" + set +
                       typeName(next) + "'");
      else
        error(loc, "an error set separates its types with '|'");
      return false;
    }
    if (!accept(Tok::Pipe))
      return true;
    after = "'|'";
  }
}

Type *Parser::parseErrorSet(SourceLocation start, Type *success) {
  const bool written = success != nullptr;
  if (!written)
    success = Ctx.getVoidTy();
  if (auto *bt = dyn_cast<BuiltinType>(success);
      written && bt && bt->getTypeKind() == BuiltinType::Void) {
    error(start, "a result without a value is written '! E', not 'void ! E'");
    return nullptr;
  }
  // A level over the success (with the levels inside it), as a suffix is;
  // the members are one level in.
  const unsigned outer = Depth;
  SavedDepth savedDepth(*this);
  Depth += typeLevels(success);
  if (!enterNesting())
    return nullptr;
  Depth = outer + 1;
  consume(); // '!'
  std::vector<Type *> errors;
  if (!parseErrorMembers(errors))
    return nullptr;
  auto *result = Ctx.make<FallibleType>(span(start), success, errors);
  // `int ! E?`, `int ! E[3]`: a suffix after the set.
  if (at(Tok::Question) || at(Tok::LBracket)) {
    const SourceLocation where = cur().Loc;
    const std::string spelled = typeName(result);
    if (kind() == Tok::Question) {
      std::string msg = "an error set takes no suffix: write '(" + spelled +
                        ")?' for an optional result";
      if (written && !isa<OptionalType>(success)) {
        std::string members;
        for (size_t i = 0; i < errors.size(); ++i)
          members += (i ? " | " : "") + typeName(errors[i]);
        msg += ", or '" + typeName(Ctx.make<OptionalType>(where, success)) +
               " ! " + members + "' for a result whose value is optional";
      }
      error(where, msg);
      return nullptr;
    }
    // The suffix as written: `[3]`, `[]`, `[2][3]` (its closed brackets).
    size_t end = 0; // one past the last `]`
    for (size_t k = 0; kind(k) == Tok::LBracket;) {
      ++k;
      while (kind(k) != Tok::RBracket && kind(k) != Tok::Eof &&
             kind(k) != Tok::Semi && kind(k) != Tok::LBrace)
        ++k;
      if (kind(k) != Tok::RBracket)
        break;
      end = ++k;
    }
    const std::string suffix = end ? sourceText(0, end - 1) : std::string("[]");
    error(where, "an error set takes no suffix: write '(" + spelled + ")" +
                     suffix + "' for an array of results");
    return nullptr;
  }
  // `int ! A ! B`: one set, or a result whose value is a result.
  if (at(Tok::Not)) {
    const SourceLocation where = cur().Loc;
    const size_t saved = Pos;
    const SourceLocation savedEnd = PrevEnd;
    consume(); // '!'
    std::vector<Type *> more;
    ++Speculating;
    const bool ok = parseErrorMembers(more);
    --Speculating;
    Pos = saved;
    PrevEnd = savedEnd;
    if (!ok) {
      error(where, "a type has one error set");
      return nullptr;
    }
    std::vector<Type *> all = errors;
    all.insert(all.end(), more.begin(), more.end());
    error(where, "a type has one error set: write '" +
                     typeName(Ctx.make<FallibleType>(where, success, all)) +
                     "', or '" +
                     typeName(Ctx.make<FallibleType>(where, result, more)) +
                     "' for a result whose value is a result");
    return nullptr;
  }
  return result;
}

// plainAnnotation ::= qualifier? primaryType suffixes
// qualifier      ::= "shared" "mutable"?
//                  | "atomic"                    -- or a cell of a number
//                  | "mutex"
//
// The bare type is the cheapest form (docs/design/concurrency.md): one
// owner, which writes through it, since nobody else sees the write.  Each
// word buys one thing at one cost: `shared`, several owners, read-only
// through them until `mutable` buys the writes; `atomic`, an object every
// thread holds, counted atomically, whose `atomic` fields are its cells;
// `mutex`, an object written under a lock, which is mutable already.
// `atomic` takes no `mutable` (its cells are what it writes), `mutable`
// alone names no form of its own, and `mutex mutable` and `mutable mutex`
// are errors naming the forms that exist.
//
// A qualifier covers the whole type.  In a declaration it may stand alone,
// with the type inferred (`x: shared = e;`).  A type takes one qualifier.
Type *Parser::parsePlainAnnotation() {
  SourceLocation start = cur().Loc;
  Qualifier qual;
  bool qualified = true;
  auto mutexIsMutable = [&](const char *spelled) {
    error(cur().Loc, std::string("'") + spelled +
                         "' is spelled 'mutex': a mutex is mutable already");
    return nullptr;
  };
  if (accept(Tok::KwMutable)) {
    if (at(Tok::KwMutex))
      return mutexIsMutable("mutable mutex");
    if (at(Tok::KwShared)) {
      const std::string form(cur().Text);
      error(cur().Loc, "'mutable " + form + "' is spelled '" + form +
                           " mutable': the form first, then the writes");
      return nullptr;
    }
    // `mutable` is what `shared` takes to buy the writes, never a form of
    // its own: a reference with one owner writes through it, since no other
    // name of the object sees the write.
    error(start, "'mutable' is what 'shared' takes to buy the writes ('shared "
                 "mutable T'): a reference with one owner is written through "
                 "it");
    return nullptr;
  } else if (accept(Tok::KwShared)) {
    qual.Form = QualForm::Shared;
    qual.Mutable = accept(Tok::KwMutable);
  } else if (accept(Tok::KwMutex)) {
    if (at(Tok::KwMutable))
      return mutexIsMutable("mutex mutable");
    qual.Form = QualForm::Mutex;
    qual.Mutable = true;
  } else if (accept(Tok::KwAtomic)) {
    // `atomic T`: a cell holding a number, or an object every thread holds,
    // whose ordinary fields are read and whose `atomic` fields are cells.
    // Which of the two it is, the type decides, in Sema
    // (resolveQualifiedAnnotation).  A trailing `mutable` is two qualifiers,
    // reported below.
    qual.Form = QualForm::Atomic;
    qual.Mutable = false; // its cells are what it writes
  } else {
    qualified = false;
  }
  if (qualified) {
    // A future is its one owner's, which awaits it.
    if (at(Tok::KwFuture)) {
      error(start, std::string("a future takes no qualifier: '") +
                       qual.spelling() +
                       " future' is not a form, as a future has one owner, "
                       "which awaits it");
      return nullptr;
    }
    if (at(Tok::KwMutable) || at(Tok::KwShared) || at(Tok::KwMutex) ||
        at(Tok::KwAtomic)) {
      error(cur().Loc, std::string("a type takes one qualifier: '") +
                           qual.spelling() + " " + std::string(cur().Text) +
                           "' is two");
      return nullptr;
    }
    // The qualifier alone, in a declaration: the type is inferred.
    if (at(Tok::Assign) || at(Tok::Semi) || at(Tok::Comma) || at(Tok::RParen))
      return Ctx.make<QualifiedType>(span(start), qual, nullptr);
    Type *inner = parsePlainAnnotation();
    if (!inner)
      return nullptr;
    return Ctx.make<QualifiedType>(span(start), qual, inner);
  }
  Type *ty = parsePrimaryType();
  if (!ty)
    return nullptr;
  if (!at(Tok::LBracket) && !at(Tok::Question))
    return ty;
  // Each suffix is a level of nesting around the type it wraps, the levels
  // inside that type included (typeLevels): `B<int>[][]` nests three deep,
  // as its AST does.  They are all left at the end of the annotation.
  SavedDepth savedDepth(*this);
  Depth += typeLevels(ty);
  for (;;) {
    if (at(Tok::LBracket)) {
      if (!enterNesting())
        return nullptr;
      // A `[` after a type can only open the `[]` or `[n]` suffix: report
      // the missing `]` where it is missing.
      consume();
      auto isLength = [](Tok k) {
        return k == Tok::Int || k == Tok::Underscore;
      };
      if (isLength(cur().Kind)) {
        // A run of lengths, `[2][3]`, is one array of arrays whose first
        // length is its first index's: two `int[3]`s.  `_` is a length a
        // variable declaration infers from its initializer.
        std::vector<int64_t> lengths;
        for (;;) {
          Token n = consume();
          if (n.Kind == Tok::Int && n.IntValue == 0) {
            error(n.Loc, "a fixed-size array has at least one element: its "
                         "length must be 1 or more");
            return nullptr;
          }
          if (n.Kind == Tok::Int &&
              n.IntValue > static_cast<uint64_t>(INT64_MAX)) {
            error(n.Loc, "integer is out of range: " + std::string(n.Text));
            return nullptr;
          }
          if (!expect(Tok::RBracket, "to close the array type"))
            return nullptr;
          lengths.push_back(n.Kind == Tok::Int
                                ? static_cast<int64_t>(n.IntValue)
                                : FixedArrayType::kInferredLength);
          if (!(at(Tok::LBracket) && isLength(peek(1).Kind)))
            break;
          if (!enterNesting()) // each length is an array of its own
            return nullptr;
          consume();
        }
        for (auto it = lengths.rbegin(); it != lengths.rend(); ++it)
          ty = Ctx.make<FixedArrayType>(span(start), ty, *it);
        continue;
      }
      if (!expect(Tok::RBracket, "to close the array type"))
        return nullptr;
      ty = Ctx.make<ArrayType>(span(start), ty);
    } else if (at(Tok::Question)) {
      if (!enterNesting())
        return nullptr;
      Token q = consume();
      // `void` has no value to make optional; the other builtin value types
      // (`int?`, ...) box through the runtime's boxed classes (an enum
      // spelled `Color?` is only known to Sema, which rejects it there).
      auto *bt = dyn_cast<BuiltinType>(ty);
      if (bt && bt->getTypeKind() == BuiltinType::Void) {
        error(q.Loc, "optional type 'void?' is not supported");
        return nullptr;
      }
      if (isa<OptionalType>(ty)) {
        error(q.Loc,
              "nested optional type '" + typeName(ty) + "?' is not supported");
        return nullptr;
      }
      ty = Ctx.make<OptionalType>(span(start), ty);
    } else {
      return ty;
    }
  }
}

// -- Expressions

Expr *Parser::parseExpression() { return parseTernary(); }

// ternary ::= "if" binary "then" expression "else" ternary | binary
Expr *Parser::parseTernary() {
  if (!at(Tok::KwIf))
    return parseBinary(1);
  if (!enterNesting())
    return nullptr;
  SourceLocation start = consume().Loc; // "if"
  Expr *cond = parseBinary(1);
  Expr *t = nullptr;
  Expr *f = nullptr;
  if (cond && expect(Tok::KwThen, "after the condition"))
    t = parseExpression();
  if (t && at(Tok::KwElif))
    errorAtCurrent("a conditional expression spells 'elif' as 'else if'");
  else if (t && expect(Tok::KwElse, "after the 'then' branch"))
    f = parseTernary();
  leaveNesting();
  if (!f)
    return nullptr;
  return Ctx.make<TernaryExpr>(span(start), cond, t, f);
}

bool Parser::nextIsGlued() {
  const size_t next = peek(1).Offset; // peek() may grow Buf: before cur()
  const Token &t = cur();
  return next == t.Offset + t.Text.size();
}

// The precedence table of docs/grammar.md section 7, Swift's: 1 `||`, 2 `&&`,
// 3 the comparisons, 4 `+ - | ^`, 5 `* / % &`, 6 the shifts.  `>>` and `>>=`
// are no tokens (the lexer keeps a type argument list's `>` single): a `>`
// directly followed by `>` is the shift, and by `>=` the compound assignment
// of a statement, where an expression ends.
Parser::OpInfo Parser::binaryOperatorAt() {
  auto op = [](int prec, BinaryOpcode code) {
    return OpInfo{.Prec = prec,
                  .Op = code,
                  .Tokens = 1,
                  .Relational = prec == 3,
                  .Shift = prec == 6,
                  .EndsExpression = false};
  };
  switch (kind()) {
  case Tok::KwOr:
    return op(1, BinaryOpcode::Or);
  case Tok::KwAnd:
    return op(2, BinaryOpcode::And);
  case Tok::Less:
    return op(3, BinaryOpcode::Lt);
  case Tok::Greater:
    if (kind(1) == Tok::Greater && nextIsGlued()) {
      OpInfo shr = op(6, BinaryOpcode::Shr);
      shr.Tokens = 2;
      return shr;
    }
    if (kind(1) == Tok::GreaterEq && nextIsGlued()) {
      OpInfo end = op(0, BinaryOpcode::Shr);
      end.EndsExpression = true;
      return end;
    }
    return op(3, BinaryOpcode::Gt);
  case Tok::LessEq:
    return op(3, BinaryOpcode::Le);
  case Tok::GreaterEq:
    return op(3, BinaryOpcode::Ge);
  case Tok::EqEq:
    return op(3, BinaryOpcode::Eq);
  case Tok::NotEq:
    return op(3, BinaryOpcode::Ne);
  case Tok::Plus:
    return op(4, BinaryOpcode::Add);
  case Tok::Minus:
    return op(4, BinaryOpcode::Sub);
  case Tok::Pipe:
    return op(4, BinaryOpcode::BitOr);
  case Tok::Caret:
    return op(4, BinaryOpcode::BitXor);
  case Tok::Star:
    return op(5, BinaryOpcode::Mul);
  case Tok::Slash:
    return op(5, BinaryOpcode::Div);
  case Tok::Percent:
    return op(5, BinaryOpcode::Mod);
  case Tok::Amp:
    return op(5, BinaryOpcode::BitAnd);
  case Tok::LessLess:
    return op(6, BinaryOpcode::Shl);
  default:
    return op(0, BinaryOpcode::Count); // no binary operator
  }
}

// Precedence climbing over the table of binaryOperatorAt().  Neither the
// comparisons nor the shifts chain: `a < b < c` and `a << b << c` are
// syntax errors.
//
// Each operator is a link of a chain (frontend::kMaxChain) over the deeper of
// its operands, so `1 + 1 + ...` is rejected at its 2049th operator; the
// limit is checked before the right operand too, so that a long chain is
// rejected where it becomes one.
Expr *Parser::parseBinary(int minPrec) {
  SourceLocation start = cur().Loc;
  ChainScope chain(*this);
  Expr *lhs = parseUnary();
  if (!lhs)
    return nullptr;
  unsigned height = chain.take();
  // Whether lhs is a comparison or a shift, which the next operator may
  // not be.
  bool relational = false;
  bool shift = false;
  for (;;) {
    const OpInfo op = binaryOperatorAt();
    if (relational && op.Relational) {
      errorAtCurrent("relational operators cannot be chained; parenthesise "
                     "the comparison");
      return nullptr;
    }
    if (shift && op.Shift) {
      errorAtCurrent("shift operators cannot be chained; parenthesise the "
                     "shift");
      return nullptr;
    }
    if (op.Prec == 0 || op.Prec < minPrec) {
      chain.finish(height);
      return lhs;
    }
    const SourceLocation opLoc = cur().Loc;
    for (unsigned i = 0; i < op.Tokens; ++i)
      consume();
    if (!checkChain(height + 1, opLoc))
      return nullptr;
    Expr *rhs = parseBinary(op.Prec + 1);
    if (!rhs)
      return nullptr;
    height = std::max(height, chain.take()) + 1;
    if (!checkChain(height, opLoc))
      return nullptr;
    lhs = Ctx.make<BinaryExpr>(span(start), op.Op, lhs, rhs);
    relational = op.Relational;
    shift = op.Shift;
  }
}

// unary ::= ( "not" | "-" | "~" | "move" | "await" | "try" ) unary | postfix
//
// `try` (docs/language/20-errors.md) is a prefix operator as `await` is:
// it extends over its operand's postfix suffixes and no further, so `try
// a() + b()` is `(try a()) + b()`.
Expr *Parser::parseUnary() {
  if (at(Tok::KwTry)) {
    if (!enterNesting())
      return nullptr;
    const SourceLocation tryLoc = consume().Loc;
    Expr *operand = parseUnary();
    leaveNesting();
    if (!operand)
      return operand;
    return Ctx.make<TryExpr>(span(tryLoc), operand);
  }
  if (at(Tok::KwNot) || at(Tok::Minus) || at(Tok::Tilde) || at(Tok::KwMove) ||
      at(Tok::KwAwait)) {
    if (!enterNesting())
      return nullptr;
    const Tok op = kind();
    const SourceLocation opLoc = consume().Loc;
    Expr *operand = parseUnary();
    leaveNesting();
    if (!operand)
      return operand;
    UnaryOpcode code = UnaryOpcode::Neg;
    if (op == Tok::KwNot)
      code = UnaryOpcode::Not;
    else if (op == Tok::Tilde)
      code = UnaryOpcode::BitNot;
    else if (op == Tok::KwMove)
      code = UnaryOpcode::Move;
    else if (op == Tok::KwAwait)
      code = UnaryOpcode::Await;
    return Ctx.make<UnaryExpr>(span(opLoc), code, operand);
  }
  return parsePostfix();
}

// postfix ::= primary ( "." IDENT ( "(" args ")" )? | "." INT | "[" expr "]" )*
//
// Each suffix is a link of a chain (frontend::kMaxChain), as each binary
// operator is, over the deeper of the expression before it and its own
// arguments or index; it is checked at the suffix's first token, before its
// arguments and after them.
Expr *Parser::parsePostfix() {
  SourceLocation start = cur().Loc;
  ChainScope chain(*this);
  Expr *e = parsePrimary();
  if (!e)
    return nullptr;
  unsigned height = chain.take();
  for (;;) {
    const SourceLocation suffix = cur().Loc;
    if (!at(Tok::LParen) && !at(Tok::Dot) && !at(Tok::LBracket)) {
      chain.finish(height);
      return e;
    }
    if (!checkChain(height + 1, suffix))
      return nullptr;
    if (at(Tok::LParen)) {
      // `xs[0](1)`, `t.0(x)`, `make()(2)`: a call of a function value that
      // is not named (a named one is a CallExpr or a MethodCallExpr).
      consume();
      e = parseCallSuffix(e, start, /*method=*/nullptr);
    } else if (at(Tok::Dot)) {
      e = parseDotSuffix(e, start);
    } else {
      if (!enterNesting()) {
        // As in an argument list: the subscript is skipped whole.
        consume();
        skipToMatchingCloser();
        if (!expect(Tok::RBracket, "to close the subscript"))
          return nullptr;
        continue;
      }
      consume();
      Expr *index = parseExpression();
      leaveNesting();
      if (!index || !expect(Tok::RBracket, "to close the subscript"))
        return nullptr;
      e = Ctx.make<SubscriptExpr>(span(start), e, index);
    }
    if (!e)
      return nullptr;
    height = std::max(height, chain.take()) + 1;
    if (!checkChain(height, suffix))
      return nullptr;
  }
}

// The arguments and `)` of a call of the function value @p e, or of its
// method @p method, after the `(` (parsePostfix).
Expr *Parser::parseCallSuffix(Expr *e, SourceLocation start,
                              const std::string *method,
                              std::vector<Type *> typeArgs) {
  std::vector<Expr *> args;
  if (!parseArgumentList(Tok::RParen, args) ||
      !expect(Tok::RParen, "to close the argument list"))
    return nullptr;
  if (method)
    return Ctx.make<MethodCallExpr>(span(start), e, *method, std::move(args),
                                    std::move(typeArgs));
  return Ctx.make<CallValueExpr>(span(start), e, std::move(args));
}

// `.N`, `.f` or `.m(...)` after @p e (parsePostfix).
Expr *Parser::parseDotSuffix(Expr *e, SourceLocation start) {
  const SourceLocation dot = cur().Loc;
  const size_t dotOffset = consume().Offset;
  if (at(Tok::Int) && cur().Offset == dotOffset + 1) {
    // Tuple index `t.0`: the digits glued to the dot.  Leading zeros are
    // rejected so every index has exactly one spelling.
    const Token &idx = consume();
    std::string digits(idx.Text);
    // Located at the whole `.N`, as if it were one token.
    SourceLocation at(dot.getLineStart(), dot.getColumnStart(),
                      idx.Loc.getLineEnd(), idx.Loc.getColumnEnd());
    if (digits.size() > 1 && digits[0] == '0') {
      error(at, "tuple index must not have leading zeros: ." + digits);
      return nullptr;
    }
    errno = 0;
    long long n = std::strtoll(digits.c_str(), nullptr, 10);
    if (errno == ERANGE) {
      error(at, "tuple index is out of range: ." + digits);
      return nullptr;
    }
    return Ctx.make<TupleIndexExpr>(span(start), e, static_cast<size_t>(n));
  }
  if (!at(Tok::Ident)) {
    errorAtCurrent("expected a field or method name after '.'");
    return nullptr;
  }
  const std::string &name = intern(consume().Text);
  // `b.map<float>(f)`: a generic method's type arguments (#353).
  std::vector<Type *> typeArgs;
  if (at(Tok::Less) && tryMethodTypeArgs(typeArgs)) {
    consume(); // '('
    return parseCallSuffix(e, start, &name, std::move(typeArgs));
  }
  if (accept(Tok::LParen))
    return parseCallSuffix(e, start, &name);
  return Ctx.make<MemberAccessExpr>(span(start), e, name);
}

bool Parser::speculatedTypeArgs(const std::vector<Type *> &args) const {
  // A result without a value is a type argument in an expression only as
  // the last one (`pair<int, ! E>(x)`): in `g(a < b, !c, d > (e))` the `<`
  // compares, and the `!` is then a syntax error (docs/grammar.md).
  for (size_t i = 0; i + 1 < args.size(); ++i)
    if (const auto *ft = dyn_cast<FallibleType>(args[i]);
        ft && ft->getSuccessType() == Ctx.getVoidTy())
      return false;
  return true;
}

bool Parser::tryMethodTypeArgs(std::vector<Type *> &out) {
  size_t saved = Pos;
  SourceLocation savedEnd = PrevEnd;
  ++Speculating;
  consume(); // '<'
  bool ok = enterNesting();
  if (ok) {
    ok = parseTypeArgList(out) && speculatedTypeArgs(out) &&
         accept(Tok::Greater) && at(Tok::LParen);
    leaveNesting();
  }
  --Speculating;
  if (!ok) {
    Pos = saved;
    PrevEnd = savedEnd;
    out.clear();
  }
  return ok;
}

// argumentList ::= ( expression ( "," expression )* )?
bool Parser::parseArgumentList(Tok closer, std::vector<Expr *> &out) {
  if (at(closer))
    return true;
  if (!enterNesting()) {
    // As in a block (#132): the rest of the list is not parsed.  Skip it
    // whole, up to its closer, and hand back no elements: the enclosing
    // expression then resumes after it, so the limit is the only error.  The
    // statement's own recovery would stop at the first `;` in it, the count
    // of an array `[v; n]`, and report each enclosing level's rest (#58).
    skipToMatchingCloser();
    return true;
  }
  bool ok = true;
  do {
    Expr *arg = parseExpression();
    if (!arg) {
      ok = false;
      break;
    }
    out.push_back(arg);
  } while (accept(Tok::Comma));
  leaveNesting();
  return ok;
}

Expr *Parser::parseLiteral() {
  Token t = consume();
  switch (t.Kind) {
  case Tok::Int:
    // A literal above INT64_MAX keeps its bits and is flagged: Sema checks
    // it against the type its context gives it (docs/design/bitwise.md).
    return Ctx.make<IntegerLiteral>(t.Loc, static_cast<int64_t>(t.IntValue),
                                    t.IntValue >
                                        static_cast<uint64_t>(INT64_MAX));
  case Tok::Float:
    return Ctx.make<FloatLiteral>(t.Loc, t.FloatValue);
  case Tok::KwTrue:
    return Ctx.make<BoolLiteral>(t.Loc, true);
  case Tok::KwFalse:
    return Ctx.make<BoolLiteral>(t.Loc, false);
  case Tok::Char:
    return Ctx.make<CharLiteral>(t.Loc, t.CharValue);
  case Tok::String: {
    // stringLiteral ::= STRING+: adjacent pieces are one literal, joined at
    // compile time, and spanning every piece (`"ab" "c"` is `"abc"`).
    std::string value = t.StrValue;
    while (at(Tok::String))
      value += consume().StrValue;
    return Ctx.make<StringLiteral>(span(t.Loc), value);
  }
  default:
    return Ctx.make<NoneLiteral>(t.Loc);
  }
}

// `name <` in expression position is a generic call only when a type
// argument list followed by `> (` fits, or by `> :: IDENT (` (a function of
// the instantiation, `Box<int>::of(1)`, or a generic enum's variant with
// fields, `Option<int>::Some(1)`); followed by `> :: IDENT` alone it is a
// generic enum's variant, `Option<int>::Nothing` (@p member set, no `(`
// next); `a < b` is otherwise a comparison.
bool Parser::tryGenericCallArgs(std::vector<Type *> &out, std::string &member,
                                std::vector<Type *> &memberArgs) {
  size_t saved = Pos;
  SourceLocation savedEnd = PrevEnd;
  ++Speculating;
  consume(); // '<'
  bool ok = enterNesting();
  if (ok) {
    ok = parseTypeArgList(out) && speculatedTypeArgs(out) &&
         accept(Tok::Greater);
    if (ok && at(Tok::ColonColon) && kind(1) == Tok::Ident) {
      consume(); // '::'
      member = std::string(consume().Text);
      // `Box<int>::withTag<Str>(...)`: the function's own type arguments
      // (#353), when a list followed by `> (` fits; `Box<int>::N < x` is
      // otherwise a comparison.
      if (at(Tok::Less)) {
        const size_t before = Pos;
        const SourceLocation beforeEnd = PrevEnd;
        consume(); // '<'
        if (!(parseTypeArgList(memberArgs) && speculatedTypeArgs(memberArgs) &&
              accept(Tok::Greater) && at(Tok::LParen))) {
          Pos = before;
          PrevEnd = beforeEnd;
          memberArgs.clear();
        }
      }
    }
    ok = ok && (at(Tok::LParen) || !member.empty());
    leaveNesting();
  }
  --Speculating;
  if (!ok) {
    Pos = saved;
    PrevEnd = savedEnd;
    out.clear();
    member.clear();
    memberArgs.clear();
  }
  return ok;
}

// primary ::= literal | IDENT | IDENT "(" args ")" | IDENT "<" types ">" "("
// args ")"
//           | IDENT "<" types ">" "::" IDENT ( "(" args ")" )?
//           | modulePath "::" IDENT ( "(" args ")" | "<" types ">" "(" args ")"
//           | "<" types ">" "::" IDENT ( "(" args ")" )? )?
//           | "(" expression ")" | "(" expression ( "," expression )+ ")" |
//           "[" args "]"
Expr *Parser::parsePrimary() {
  if (isLiteralToken(kind()))
    return parseLiteral();
  // Each kind in a function of its own, so that the frame a nested
  // expression recurses through holds only its kind's locals.
  switch (kind()) {
  case Tok::Ident:
    return parseNamePrimary();
  case Tok::LParen:
    return parseParenPrimary();
  case Tok::KwFn:
    return parseLambda();
  case Tok::LBracket:
    return parseArrayLiteral();
  case Tok::KwRaise:
    return raiseIsAStatement();
  default:
    return expressionExpected();
  }
}

// `raise` where an expression is expected (parsePrimary): a raise leaves the
// function, and has no value.
Expr *Parser::raiseIsAStatement() {
  const SourceLocation loc = cur().Loc;
  const size_t saved = Pos;
  const SourceLocation savedEnd = PrevEnd;
  consume(); // "raise"
  const size_t from = Pos;
  ++Speculating;
  Expr *operand = at(Tok::Semi) || at(Tok::RBrace) || at(Tok::Eof)
                      ? nullptr
                      : parseExpression();
  --Speculating;
  const size_t to = Pos;
  std::string text;
  if (operand && to > from) {
    Pos = from;
    text = sourceText(0, to - from - 1);
  }
  Pos = saved;
  PrevEnd = savedEnd;
  error(loc, text.empty() ? std::string("'raise' is a statement")
                          : "'raise' is a statement: write it on its own, "
                            "'raise " +
                                text + ";'");
  return nullptr;
}

// The error of a token that cannot start an expression (parsePrimary), in a
// function of its own, as each kind's.  At a `>` or `>=` after a `>` it
// says how `>>` and `>>=` are written, or that there is no `>>>`
// (docs/grammar.md section 9).
Expr *Parser::expressionExpected() {
  auto gluedAt = [this](size_t i) {
    return Buf[i - 1].Offset + Buf[i - 1].Text.size() == Buf[i].Offset;
  };
  const char *hint = "";
  if (Pos > 0 && (at(Tok::Greater) || at(Tok::GreaterEq)) &&
      Buf[Pos - 1].Kind == Tok::Greater) {
    if (!gluedAt(Pos))
      hint = at(Tok::Greater) ? " ('>>' is written without a space)"
                              : " ('>>=' is written without a space)";
    else if (at(Tok::Greater) && Pos >= 2 &&
             Buf[Pos - 2].Kind == Tok::Greater && gluedAt(Pos - 1))
      hint = " (there is no '>>>': '>>' of an unsigned value shifts in zeros)";
  }
  errorAtCurrent(std::string("expected an expression") + hint);
  return nullptr;
}

// A name: a variable, an enum's value, or a call of a function, a generic
// one or a module's (parsePrimary).
Expr *Parser::parseNamePrimary() {
  SourceLocation start = cur().Loc;
  std::string name(consume().Text);
  std::string path; // everything before the last `::`
  while (at(Tok::ColonColon) && kind(1) == Tok::Ident) {
    consume();
    if (!path.empty())
      path += "::";
    path += name;
    name = std::string(consume().Text);
  }
  std::string full = path.empty() ? name : path + "::" + name;

  std::vector<Type *> typeArgs;
  std::string member; // `Box<int>::of(...)`: the instantiation's function
  std::vector<Type *> memberArgs; // `Box<int>::withTag<Str>(...)`: its own
  bool generic =
      at(Tok::Less) && tryGenericCallArgs(typeArgs, member, memberArgs);
  // `Option<int>::Nothing`: a generic enum's variant without fields.
  if (generic && !member.empty() && !at(Tok::LParen))
    return Ctx.make<EnumValueExpr>(span(start), intern(full), intern(member),
                                   std::move(typeArgs));
  // The arguments written after an owner type are the owner's, and those
  // after the function's name the function's (#353).
  std::vector<Type *> ownerArgs;
  if (!member.empty()) {
    full += "::" + member;
    ownerArgs = std::move(typeArgs);
    typeArgs = std::move(memberArgs);
  }
  if (generic || at(Tok::LParen)) {
    consume(); // '('
    std::vector<Expr *> args;
    if (!parseArgumentList(Tok::RParen, args) ||
        !expect(Tok::RParen, "to close the argument list"))
      return nullptr;
    return Ctx.make<CallExpr>(span(start), intern(full), std::move(args),
                              std::move(typeArgs), std::move(ownerArgs));
  }
  if (!path.empty())
    return Ctx.make<EnumValueExpr>(span(start), intern(path), intern(name));
  return Ctx.make<Identifier>(start, intern(name));
}

// "(" expression ")" or a tuple literal (parsePrimary).
Expr *Parser::parseParenPrimary() {
  SourceLocation start = cur().Loc;
  consume();
  if (!enterNesting()) {
    // As in an argument list: skip to the `)`, and a `None` stands for
    // the expression (the parse has failed: nothing reads it).
    skipToMatchingCloser();
    if (!expect(Tok::RParen, "to close the parenthesised expression"))
      return nullptr;
    return Ctx.make<NoneLiteral>(span(start));
  }
  Expr *first = parseExpression();
  if (!first) {
    leaveNesting();
    return nullptr;
  }
  if (!at(Tok::Comma)) {
    leaveNesting();
    if (!expect(Tok::RParen, "to close the parenthesised expression"))
      return nullptr;
    return first; // a parenthesised expression is just that expression
  }
  // Tuple literal (e1, e2, ...): no 1-tuples.
  std::vector<Expr *> elems{first};
  while (accept(Tok::Comma)) {
    Expr *e = parseExpression();
    if (!e) {
      leaveNesting();
      return nullptr;
    }
    elems.push_back(e);
  }
  leaveNesting();
  if (!expect(Tok::RParen, "to close the tuple literal"))
    return nullptr;
  return Ctx.make<TupleLiteralExpr>(span(start), std::move(elems));
}

// A lambda: a function without a name, in expression position
// (parsePrimary).
Expr *Parser::parseLambda() {
  SourceLocation start = cur().Loc;
  const size_t lambdaStart = Pos;
  consume();
  if (!expect(Tok::LParen, "after 'fn' (a lambda has no name: 'fn(x: int) "
                           "-> int { ... }')"))
    return nullptr;
  std::vector<Param> params;
  if (!parseParamList(params, kLambdaUntyped) ||
      !expect(Tok::RParen, "to close the parameter list"))
    return nullptr;
  Type *retTy = nullptr;
  if (accept(Tok::Arrow)) {
    if (at(Tok::KwView) || at(Tok::KwInout)) {
      error(cur().Loc, "a lambda's result is a copy: '-> " +
                           std::string(cur().Text) + " T' is not supported");
      return nullptr;
    }
    // A level of nesting, as a function type's result is.
    if (!enterNesting())
      return nullptr;
    retTy = parseTypeAnnotation();
    leaveNesting();
    if (!retTy)
      return nullptr;
  }
  // `fn(x: int) -> int => x * 2` is `fn(x: int) -> int { return x * 2; }`,
  // and without the result type, `fn(x: int) => x * 2`, the result type
  // is the expression's (Sema infers it).
  if (at(Tok::Assign)) {
    errorAtCurrent("a lambda's expression body starts with '=>', not '=': "
                   "'fn(...) => ...'");
    return nullptr;
  }
  if (at(Tok::FatArrow)) {
    const size_t arrow = Pos;
    consume();
    SourceLocation from = cur().Loc;
    // A level of nesting, as the block it stands for is.
    if (!enterNesting())
      return nullptr;
    if (at(Tok::KwRaise)) {
      // `fn(x: int) => raise E()`: `raise` is a statement.  Without a
      // result type the lambda is kept, its body the raise, for Sema to say
      // so: the advice names the result type, which only its context gives
      // (docs/language/20-errors.md).
      const SourceLocation raiseLoc = consume().Loc;
      const size_t operandFrom = Pos;
      Expr *raised = parseExpression();
      leaveNesting();
      if (!raised)
        return nullptr;
      if (retTy) {
        // The lambda as written up to `=>`, and the operand.
        auto text = [&](size_t a, size_t b) {
          // Views into one source buffer, as sourceText's.
          const char *first = Buf[a].Text.data();
          const char *last = Buf[b].Text.data() + Buf[b].Text.size();
          return std::string(first, last);
        };
        error(raiseLoc, "'raise' is a statement: write the lambda with a "
                        "block, '" +
                            text(lambdaStart, arrow - 1) + " { raise " +
                            text(operandFrom, Pos - 1) + "; }'");
        return nullptr;
      }
      std::vector<Stmt *> raise{Ctx.make<RaiseStmt>(span(from), raised)};
      auto *body = Ctx.make<CompoundStmt>(span(from), std::move(raise));
      auto *lambda =
          Ctx.make<LambdaExpr>(span(start), std::move(params), retTy, body);
      lambda->setInferredResult(true);
      return lambda;
    }
    Expr *value = parseExpression();
    leaveNesting();
    if (!value)
      return nullptr;
    std::vector<Stmt *> ret{Ctx.make<ReturnStmt>(span(from), value)};
    auto *body = Ctx.make<CompoundStmt>(span(from), std::move(ret));
    auto *lambda =
        Ctx.make<LambdaExpr>(span(start), std::move(params), retTy, body);
    lambda->setInferredResult(retTy == nullptr);
    return lambda;
  }
  if (!at(Tok::LBrace)) {
    errorAtCurrent("expected '{' or '=>' to start the lambda's body");
    return nullptr;
  }
  CompoundStmt *body = parseBlock();
  if (!body)
    return nullptr;
  return Ctx.make<LambdaExpr>(span(start), std::move(params), retTy, body);
}

// "[" args "]" or "[" expression ";" INT "]" (parsePrimary).
Expr *Parser::parseArrayLiteral() {
  SourceLocation start = cur().Loc;
  consume();
  std::vector<Expr *> elems;
  if (!parseArgumentList(Tok::RBracket, elems))
    return nullptr;
  // `[v; n]`: n copies of v.
  if (elems.size() == 1 && accept(Tok::Semi)) {
    if (!at(Tok::Int)) {
      errorAtCurrent("expected the number of copies, an integer literal");
      return nullptr;
    }
    Token n = consume();
    if (n.IntValue == 0) {
      error(n.Loc, "an array has at least one element: the count must be 1 "
                   "or more");
      return nullptr;
    }
    if (n.IntValue > static_cast<uint64_t>(INT64_MAX)) {
      error(n.Loc, "integer is out of range: " + std::string(n.Text));
      return nullptr;
    }
    if (!expect(Tok::RBracket, "to close the array literal"))
      return nullptr;
    return Ctx.make<ArrayLiteralExpr>(span(start), std::move(elems),
                                      static_cast<int64_t>(n.IntValue));
  }
  if (!expect(Tok::RBracket, "to close the array literal"))
    return nullptr;
  return Ctx.make<ArrayLiteralExpr>(span(start), std::move(elems));
}

} // namespace paykan::frontend::recursive_descent
