// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Recursive-descent parser (precedence climbing for expressions) for the
// Paykan language.  Implements docs/grammar.md; any other frontend must
// build the same AST, node for node and location for location.

#pragma once

#include "AST.h"
#include "ASTContext.h"
#include "DiagEngine.h"
#include "Lexer.h"
#include "paykan/frontends/RecursiveDescent.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace paykan::frontend::recursive_descent {

class Parser {
public:
  /// @p source must outlive the parser (tokens view into it).  Diagnostics
  /// go through @p diags when given, otherwise to stderr.
  Parser(ast::ASTContext &ctx, std::string_view source,
         sema::DiagEngine *diags);

  /// Parse a whole translation unit.  Always returns a TranslationUnit (a
  /// partial one after errors); check getErrorCount() for success.
  ast::TranslationUnit *parseTranslationUnit();

  unsigned getErrorCount() const { return ErrorCount; }

  static constexpr size_t kNoToken = static_cast<size_t>(-1);
  /// Report the held-back lexical errors up to token index @p upTo
  /// (kNoToken: all of them).
  void flushLexErrors(size_t upTo);

private:
  ast::ASTContext &Ctx;
  sema::DiagEngine *Diags;
  Lexer TheLexer;
  unsigned ErrorCount = 0;

  // -- Token stream with unbounded lookahead and backtracking
  std::vector<Token> Buf; // tokens scanned so far
  size_t Pos = 0;         // index of the current token in Buf
  // End location of the most recently consumed token; the end of every
  // composite node (see docs/grammar.md, "Source locations").
  ast::SourceLocation PrevEnd;

  const Token &peek(size_t k = 0);
  const Token &cur() { return peek(0); }
  Tok kind(size_t k = 0) { return peek(k).Kind; }
  /// At a method: `fn`, `view fn`, `shared fn`, `shared view fn` or
  /// `atomic fn`.  (`atomic` starts a type qualifier everywhere else, so
  /// only `fn` after it makes this a method; a field's `atomic` follows its
  /// name and a colon, never starting a declaration.)
  bool atMethodStart() {
    size_t k = kind() == Tok::KwAsync ? 1 : 0;
    if (kind(k) == Tok::KwShared)
      ++k;
    if (kind(k) == Tok::KwAtomic)
      ++k;
    if (kind(k) == Tok::KwView)
      ++k;
    return kind(k) == Tok::KwFn;
  }
  bool at(Tok k) { return kind() == k; }
  /// The current token, consumed: a reference into Buf, which holds until
  /// the next token is lexed (copy it to keep it past a peek()).
  const Token &consume();
  bool accept(Tok k);
  /// Consume @p k or report "expected X" (unless speculating) and return false.
  bool expect(Tok k, const char *context = nullptr);
  /// expect(Tok::RBrace) for a brace opened at @p open; a reported error
  /// gets a note pointing at the unclosed `{`.
  bool expectCloseBrace(const char *context, ast::SourceLocation open);
  /// expect(Tok::Greater) at the end of a type argument list.  A `>`
  /// directly followed by `=` is lexed as `>=` (and `>=>` as `>=` and `>`):
  /// the list takes the `>` and leaves `=` (or `=>`) for what follows, so
  /// `b: Box<int>= v;` is a declaration.  Never while speculating, since the
  /// split stays in the token buffer after a rewind.
  bool expectCloseTypeArgs();

  // -- Speculative parsing
  // While Speculating > 0 no diagnostic is emitted; a failed attempt rewinds
  // Pos.  Used for the one decision that needs unbounded lookahead:
  // `name < ... > (` (generic call) versus `name < expr` (comparison).
  unsigned Speculating = 0;
  unsigned Depth = 0; // nesting depth guard (see enterNesting)
  bool enterNesting();
  void leaveNesting() { --Depth; }
  /// Puts Depth back when it ends: for levels entered one by one in a loop
  /// and all left at its end.
  class SavedDepth {
  public:
    explicit SavedDepth(Parser &p) : P(p), Outer(p.Depth) {}
    ~SavedDepth() { P.Depth = Outer; }
    SavedDepth(const SavedDepth &) = delete;
    SavedDepth &operator=(const SavedDepth &) = delete;

  private:
    Parser &P;
    unsigned Outer;
  };
  /// The chain links (frontend::kMaxChain) on the deepest path down what
  /// was parsed since the innermost ChainScope began: each binary operator
  /// and postfix suffix is a link over the deepest of its operands (an
  /// `elif` is a level of nesting, enterNesting).
  unsigned ChainHeight = 0;
  /// Measures the chain links of what is parsed while it lives, in parts
  /// (take()); when it ends, its height counts in the enclosing scope's.
  class ChainScope {
  public:
    explicit ChainScope(Parser &p);
    ~ChainScope();
    ChainScope(const ChainScope &) = delete;
    ChainScope &operator=(const ChainScope &) = delete;
    /// The height of what was parsed since the last take() (or the start).
    unsigned take();
    /// End with @p height, the height of what this scope parsed.
    void finish(unsigned height);

  private:
    Parser &P;
    unsigned Outer;
  };
  /// Whether a link at @p at, @p height links high, is within kMaxChain
  /// (else reported).
  bool checkChain(unsigned height, ast::SourceLocation at);

  // -- Diagnostics
  void error(ast::SourceLocation loc, const std::string &msg);
  /// error() with a message that is a literal: the string is made here, not
  /// in the caller's frame, which a recursion of the parser may hold 512
  /// times over (docs/grammar.md section 9).
  void error(ast::SourceLocation loc, const char *msg);
  /// Count and emit one error (error() minus the speculation check and the
  /// flush of pending lexical errors).
  void report(ast::SourceLocation loc, const std::string &msg);
  /// Report "unexpected <current token>; <expected>".  Returns false, and
  /// reports nothing, when the error would only be a follow-on: the current
  /// token is the one right after a lexical error (the lexer reported the
  /// real problem there), or a syntax error was already reported at it.
  bool errorAtCurrent(const std::string &expected);
  /// errorAtCurrent() with a literal, made into a string here (as error()'s).
  bool errorAtCurrent(const char *expected);
  /// Buf indices lexed right after a lexical error, in order.
  std::vector<size_t> LexErrorTokens;
  /// Lexical errors not reported yet, in source order: each is reported when
  /// the parser reaches its token (Token) or reports an error there or
  /// later, and every one by the end of the parse.
  struct PendingLexError {
    size_t Token;
    ast::SourceLocation Loc;
    std::string Msg;
  };
  std::vector<PendingLexError> PendingLexErrors;
  size_t LastSyntaxError = kNoToken; // Buf index of the last syntax error
  ast::SourceLocation span(ast::SourceLocation from) const {
    return ast::SourceLocation(from.getLineStart(), from.getColumnStart(),
                               PrevEnd.getLineEnd(), PrevEnd.getColumnEnd());
  }
  const std::string &intern(std::string_view s) {
    return Ctx.intern(std::string(s));
  }

  // -- Error recovery
  // Each skips the rest of a top-level item, a member or a statement whose
  // parse began at Buf[start] and failed: through the `;` that ends it, or
  // the `}` of a block it opened at its own level (a statement's
  // `elif`/`else` blocks with it), and no further.  `( )` and `[ ]` nest
  // like `{ }`, so the `;` in `[v; n]` ends nothing.  An item's skip also
  // stops at the next top-level declaration, a member's at the next member.
  //
  // A member's or a statement's skip steps over a declaration that may end
  // in `;` in place of its body (atBodilessDeclStart) whole, so that a body
  // left unclosed before `class B extn A;` reports one error, as it does
  // before `class B extn A { ... }`.  The loop that calls it then leaves
  // such a declaration's first token for the skip to consume.
  enum class Skip { Item, Member, Statement };
  void skipToTopLevelBoundary(size_t start);
  void skipToMemberBoundary(size_t start);
  void skipToStatementBoundary(size_t start);
  void skipRestOf(size_t start, Skip what);
  /// At `class`, `trait` or a block's `impl`: a declaration that may
  /// end in `;` in place of its body.
  bool atBodilessDeclStart();
  /// At the start of such a declaration, or just after its `impl`.
  bool inBodilessDecl();
  /// Inside a block whose '{' was consumed: skip through its matching '}'.
  void skipPastMatchingBrace();
  /// After an if-statement's block: skip the `elif` and `else` branches
  /// after it, each condition (balancing `()` and `[]`) and its block.
  void skipElseTail();
  /// Inside brackets whose opener was consumed: skip to the matching closer,
  /// balancing `()`, `[]` and `{}` on the way.  The closer (or an unmatched
  /// one, or the end of the file) is left as the current token.
  void skipToMatchingCloser();

  // -- Declarations
  ast::ImportDecl *parseImportDecl();
  bool parseImportedModuleList(
      std::vector<std::pair<std::string, std::string>> &out);
  bool parseModulePath(std::string &out);
  ast::ClassDecl *parseClassDecl();
  ast::StructDecl *parseStructDecl();
  ast::EnumDecl *parseEnumDecl();
  ast::ImplDecl *parseImplDecl();
  ast::TraitDecl *parseTraitDecl();
  /// At the word `is`: in a type declaration's header it starts the list
  /// of the traits the type declares (`class B extn A is Named { ... }`),
  /// and after a type parameter's name its bounds (`<T is Named>`).  It is
  /// an identifier everywhere else.
  bool atWordIs();
  /// `is Trait & Trait<Arg>...` into @p out (at `is`).
  bool parseTraitList(std::vector<ast::Type *> &out,
                      std::vector<bool> &negated);
  /// At the word `extn`: in a class's header, after its name and type
  /// parameters, it names the superclass (`class B extn A { ... }`).  It
  /// is an identifier everywhere else.
  bool atWordExtends();
  /// `extn lib::A`: the superclass's name, module path and all, into
  /// @p out (at `extn`).
  bool parseSuperclass(std::string &out);
  /// At the word `impl`, where a declaration starts: it starts a block
  /// that adds methods or a trait to a type (`impl Dog { ... }`,
  /// `impl Named for Dog { ... }`).  It is an identifier everywhere
  /// else.  With @p strict, only when a type's name or `!` follows, as
  /// error recovery wants it: a broken declaration's parameter or field
  /// named `impl` is no block.
  bool atWordImpl(bool strict = false);
  /// Where a function is declared, which decides what follows its signature.
  enum class FuncKind {
    Free,        ///< a top-level `fn`: a body
    Native,      ///< `native fn`: `=` and its C symbol
    Requirement, ///< a trait's method: `;` instead of a body
    ClassMethod, ///< a class body's: a body, or `;` for a pure virtual one
    ImplMethod,  ///< an `impl` block's method: a body
    /// A method of an `impl Trait for` block: as ImplMethod, with no type
    /// parameters of its own.
    TraitImplMethod,
    StaticFn, ///< an `impl` block's `static fn`: a body
  };
  ast::FuncDecl *parseFuncDecl(FuncKind kind = FuncKind::Free);
  /// Type parameters and, given @p bounds, their bounds (`T is Showable
  /// & Eq`).
  bool parseTypeParamList(std::vector<const std::string *> &out,
                          ast::TypeParamBounds *bounds);
  /// @p untyped: null when a parameter may leave out its type (a named
  /// function's), else why it may not, for the error.
  bool parseParamList(std::vector<ast::Param> &out, const char *untyped);
  void prefixModeError();
  void prefixBorrowError();
  bool parseBorrowDecl(ast::Stmt *&out);
  /// `name: Type`, or `name: weak T` / `name: weak mutable T` (a weak
  /// reference, marked on the VarDecl, the type `shared mutable T` for `weak
  /// mutable`) where
  /// @p notWeak is null; else `weak` is that error.
  ast::VarDecl *parseVarDecl(const char *notWeak = nullptr);
  /// After the colon, at `weak`: the type of a weak reference into @p ty
  /// (null when it is inferred); false after an error.
  bool parseWeakAnnotation(ast::Type *&ty);
  /// At `weak NAME` (the spelling before #369's weak qualifier): the error
  /// naming the declaration as it is written now.
  void weakPrefixError();
  /// The source text of the tokens @p from to @p to (inclusive) ahead.
  std::string sourceText(size_t from, size_t to);

  // -- Statements
  ast::CompoundStmt *parseBlock();
  void parseStatementsUntilBrace(ast::CompoundStmt *into);
  /// Returns false on error.  @p out is null for an empty statement `;`.
  bool parseStatement(ast::Stmt *&out);
  bool parseExprOrAssignStatement(ast::Stmt *&out);
  ast::Expr *cloneTarget(ast::Expr *lhs);
  ast::Stmt *assignment(ast::SourceLocation loc, ast::Expr *lhs,
                        ast::Expr *value);
  bool parseReturnStmt(ast::Stmt *&out);
  bool parseRaiseStmt(ast::Stmt *&out);
  /// At `raise` where an expression is expected: the error saying it is a
  /// statement (null).
  ast::Expr *raiseIsAStatement();
  bool parseTypedDecl(ast::Stmt *&out);
  bool parseLetDecl(ast::Stmt *&out);
  bool parseDiscardStatement(ast::SourceLocation start, ast::Stmt *&out);
  bool parseWeakDecl(ast::Stmt *&out);
  bool
  parseDestructureStatement(ast::SourceLocation start,
                            std::vector<ast::DestructureStmt::Target> targets,
                            ast::Stmt *&out);
  bool parseDestructureTarget(ast::DestructureStmt::Target &out);
  ast::Stmt *parseIfStmt();
  ast::Stmt *parseWhileStmt();
  ast::Stmt *parseForStmt();
  ast::Stmt *parseLockStmt();
  ast::Stmt *parseMatchStmt();
  ast::MatchArm *parseMatchArm();
  bool ifStartsStatement();

  // -- Types
  /// A type, with an error set after its `!` (`int ! E`, `! E`): every
  /// place a type is written takes one.
  ast::Type *parseTypeAnnotation();
  /// A type without an error set: a qualifier's and `atomic`'s inner type,
  /// a trait and an `impl` block's type.
  ast::Type *parsePlainAnnotation();
  ast::Type *parsePrimaryType();
  /// After the success @p success of a result (null for `! E`, whose
  /// success is `void`), written from @p start, at its `!`: the error set,
  /// and the result.
  ast::Type *parseErrorSet(ast::SourceLocation start, ast::Type *success);
  /// The members of an error set, after its `!`, at least one, separated
  /// by `|`, into @p out.
  bool parseErrorMembers(std::vector<ast::Type *> &out);
  /// One member of an error set, after @p after: a name, qualified or with
  /// type arguments.
  ast::Type *parseErrorMember(const char *after);
  /// The source text from the current token up to the next `|` or the end
  /// of the type, brackets balanced: what a bad member wrote.
  std::string errorMemberText();
  bool parseTypeArgList(std::vector<ast::Type *> &out,
                        std::vector<ast::SourceLocation> *starts = nullptr);
  /// The first token of each type argument of the generic type parsed last
  /// (the outermost, which is finished last): where parseImplDecl reports a
  /// builtin one, whose type node is shared and has no location.
  std::vector<ast::SourceLocation> LastTypeArgStarts;

  // -- Expressions
  ast::Expr *parseExpression();
  ast::Expr *parseTernary();
  /// The binary operator at the current token (binaryOperatorAt).
  struct OpInfo {
    int Prec;             ///< 1 (`||`) to 6 (shifts); 0: no operator here
    ast::BinaryOpcode Op; ///< meaningful when Prec is not 0
    unsigned Tokens;      ///< `>>` is two `>` tokens
    bool Relational;      ///< `<`, `>`, `<=`, `>=`, `==`, `!=`: no chains
    bool Shift;           ///< `<<`, `>>`: no chains
    bool EndsExpression;  ///< `>>=`, a statement's compound assignment
  };
  /// Classifies the operator at the current token, which may span two (a
  /// `>` directly followed by `>` is `>>`; by `>=`, `>>=`).
  OpInfo binaryOperatorAt();
  /// Whether the token after the current one starts where it ends, with
  /// nothing between them.
  bool nextIsGlued();
  ast::Expr *parseBinary(int minPrec);
  ast::Expr *parseUnary();
  ast::Expr *parsePostfix();
  ast::Expr *parseCallSuffix(ast::Expr *e, ast::SourceLocation start,
                             const std::string *method,
                             std::vector<ast::Type *> typeArgs = {});
  ast::Expr *parseDotSuffix(ast::Expr *e, ast::SourceLocation start);
  ast::Expr *parsePrimary();
  ast::Expr *expressionExpected();
  ast::Expr *parseNamePrimary();
  ast::Expr *parseParenPrimary();
  ast::Expr *parseLambda();
  ast::Expr *parseArrayLiteral();
  ast::Expr *parseLiteral();
  bool parseArgumentList(Tok closer, std::vector<ast::Expr *> &out);
  /// `< typeArgList > (`, or `< typeArgList > :: IDENT (` (a function of
  /// the instantiation, `Box<int>::of(1)`, its name in @p member): on
  /// success the type arguments are in @p out and the current token is the
  /// `(`; otherwise the position is rewound.
  bool tryGenericCallArgs(std::vector<ast::Type *> &out, std::string &member,
                          std::vector<ast::Type *> &memberArgs);
  /// `.name <` opens a generic method's type arguments only when a type
  /// argument list followed by `> (` fits (#353), as `name <` does for a
  /// call; `a.b < c` is otherwise a comparison.
  bool tryMethodTypeArgs(std::vector<ast::Type *> &out);
  /// Whether a speculated type argument list @p args may be one: a result
  /// without a value (`! c`) only as its last argument.
  bool speculatedTypeArgs(const std::vector<ast::Type *> &args) const;
};

} // namespace paykan::frontend::recursive_descent
