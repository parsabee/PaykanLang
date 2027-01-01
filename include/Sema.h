// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Semantic analysis pass for the Paykan language

#pragma once

#include "ASTClone.h"
#include "ASTContext.h"
#include "ASTVisitor.h"
#include "DiagEngine.h"

#include "StringMap.h"
#include "paykan/Status.h"
#include "paykan/pir/PIR.h"
#include "paykan/pkm/Interface.h"

#include <array>
#include <cassert>
#include <deque>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace paykan {
namespace parser {
class ParserDriver;
}
namespace modules {
class ModuleResolver;
}
namespace sema {

/// One specialization of a builtin conversion target (Sema.cpp).
struct ConversionPair;

/// The display name of a type in diagnostics (ASTContext.cpp).
using ast::typeName;

/// Result object returned by Sema::run(). Carries the populated ASTContext
/// and (for imported modules) the owning ParserDriver plus pre-computed child
/// SemaContexts so the lowering can consume them without re-running Sema.
/// For each statement of a block, the `view` and `edit` locals of the
/// block whose borrow ends with it and that a later statement of the block
/// could run past: the lowering lets go of their holds there, as the borrow is
/// over (SemaBorrows.cpp, "live ... to the last statement of its block that
/// uses it").
std::vector<std::vector<const ast::VarDecl *>>
viewHoldEnds(const std::vector<ast::Stmt *> &stmts);

/// Whether a `native fn` bound to the C function @p symbol may be called in
/// a `parallel for` body: `::math`, and the Str, Buffer and cell runtime
/// (docs/design/concurrency.md, "Calls, control and nesting").
bool isParSafeNative(const std::string &symbol);
/// Whether the C function @p symbol blocks until there is input: a `lock`
/// block does not call it.
bool isInputNative(const std::string &symbol);

struct SemaContext {
  /// For imported modules: owns the ParserDriver (and thus its ASTContext).
  /// nullptr for top-level contexts where the caller owns the driver.
  std::shared_ptr<parser::ParserDriver> OwnedDriver;
  /// Non-owning pointer into the relevant ASTContext.
  ast::ASTContext *ASTCtx = nullptr;
  /// Root TU node — set when OwnedDriver is non-null.
  ast::TranslationUnit *Root = nullptr;
  bool Ok = false;
  unsigned ErrorCount = 0;
  /// True when the module failed (also) because it imports a module whose
  /// failure was already reported elsewhere in this compilation (#132): such
  /// a module can fail with no error of its own.
  bool ImportsFailedModule = false;
  std::vector<Diagnostic> Diagnostics;
  /// Pre-computed SemaContexts for the modules this Sema built from source,
  /// keyed by canonical module name (ModuleName.h). Populated by Sema::run()
  /// so the lowering can reuse them without re-running the Sema pass.
  StringMap<std::shared_ptr<SemaContext>> ImportedContexts;
  /// The module's instantiations of other modules' templates, checked here
  /// but not part of the module: the lowering emits each once per program
  /// (docs/design/pkm.md §4.5).
  std::vector<ast::ClassDecl *> ForeignClasses;
  std::vector<ast::FuncDecl *> ForeignFunctions;
  std::vector<ast::StructDecl *> ForeignStructs;
  std::vector<ast::EnumDecl *> ForeignEnums;
  /// A file an AST's source locations point into: its name as diagnostics
  /// show it, and its lines (null when its source is not at hand, as for
  /// the templates of a module file), which Owner keeps alive.  For an
  /// instantiation of another module's template, Module is that module's
  /// canonical name, which qualifies its functions where the bodies call
  /// them (`lib::m::f`, written `f` in the file); empty for the module's
  /// own file.
  struct SourceFile {
    std::string Name;
    const std::vector<std::string> *Lines = nullptr;
    std::shared_ptr<void> Owner;
    std::string Module;
  };
  /// The file each of ForeignClasses, ForeignFunctions, ForeignStructs and
  /// ForeignEnums points into: its template's module's, whose locations a
  /// clone keeps.
  std::unordered_map<const ast::Decl *, SourceFile> ForeignSources;
  /// The resolver Sema made when its caller set none (one without a
  /// cache), which the lowering then reads the modules loaded from `.pkm`
  /// files through; null when the caller's was used.
  std::shared_ptr<modules::ModuleResolver> Resolver;
  /// The names the module calls other modules' native functions by
  /// (`lib::f`, and the hidden qualifier's for what their templates call),
  /// as their interfaces say (FunctionSig::Native): what such a call does
  /// is known though another module compiles it.
  StringSet ImportedNatives;
  /// Copies of the instantiations of other modules' templates that the
  /// modules this one imports export and its code uses (the `List<Str>` of
  /// `collections::split`): checked here from their templates, though the
  /// program links the exporting module's, so that the lowering reads what
  /// their methods do as it reads its own copies' (docs/design/pkm.md
  /// §4.8).  Nothing of them is lowered.
  std::vector<ast::ClassDecl *> ImportedInstanceClasses;
  std::vector<ast::StructDecl *> ImportedInstanceStructs;
  /// The module's own file, which its other declarations' locations point
  /// into (the lowering's warnings name it).
  SourceFile Source;
  /// The instantiations of generic methods (#353) whose owner another
  /// module defines (an imported class, struct or enum, or an
  /// instantiation an import exports): each a declaration by the owner's
  /// name holding those methods alone.  The lowering emits them as shared
  /// copies, one per program, and takes the owner and its other methods
  /// from its module.
  std::vector<ast::ClassDecl *> ForeignMethodClasses;
  std::vector<ast::StructDecl *> ForeignMethodStructs;
  std::vector<ast::EnumDecl *> ForeignMethodEnums;
  /// The structs with generic methods (#353), by name: code of the struct
  /// that a module may never make an instantiation of, though another
  /// does.  What the lowering derives from "every method of the struct is
  /// here" does not hold for them.
  StringSet GenericMemberTypes;
  /// The structs that are the standard library's `mem::Buffer<T>` and the
  /// classes that are its `mem::Box<T>`, by name (Sema::bufferElementType,
  /// Sema::isMemoryBox).  The lowering reads a buffer's numbers in place,
  /// through the field of a box too, and has from here which types those
  /// are: `::memory` declares them, which Sema knows, and a type of the
  /// name and the shape that another module declares is not one.
  StringSet BufferTypes;
  StringSet BoxTypes;

  explicit operator bool() const { return Ok; }
};

// Semantic analysis: one walk over a parsed translation unit that resolves
// and checks every name, type, call, class and import, instantiates the
// generics it uses, and records on the AST (resolved types, rewritten callee
// names, canonical annotations) what the lowering needs.  Statement and
// declaration visitors return true on success; every error goes through
// the DiagEngine.
//
//   DiagEngine diag(std::cerr);
//   diag.setSourceInfo("foo.pkn", &lines);
//   Sema S(ctx, diag);
//   bool ok = S.run(translationUnit);
class Sema : public ast::ASTVisitor<Sema, bool> {
  DiagEngine &Diags;
  ast::ASTContext &Ctx;

  // -- Scoped symbol table

  /// What restricts a variable beyond its type: nothing, `let` (it cannot be
  /// reassigned), or a parameter mode: `view` (it cannot be changed) or
  /// `edit` (it is the caller's storage).
  /// View is a `view` parameter, ViewLocal a `view` local, ViewBinding a
  /// `match` arm's name for (part of) a `view`.
  enum class VarKind : uint8_t {
    Plain,
    Let,
    View,
    ViewLocal,
    ViewBinding,
    Inout,
    /// A variable of an enclosing function, captured by copy by a lambda
    /// (docs/language/14-function-types.md): read-only inside it.
    Captured,
    /// A `weak` variable of an enclosing function, captured weakly by a
    /// lambda: read-only inside it, as Captured is, and captured weakly by a
    /// lambda inside it, as Weak is.
    CapturedWeak,
    /// A `weak` local (docs/language/16-memory.md): it holds a weak
    /// reference, so no `edit` may name it.
    Weak,
    /// A `weak` local first read from a `view` (a cursor over `self`'s nodes
    /// in a `view fn`): as Weak, and each read of it is a `view` as well, so
    /// nothing changes through it and nothing read from it is stored or
    /// returned except as a `view`.  It may be assigned other `view`s.
    WeakView,
    /// The variable of a `for` loop (docs/language/02-basics.md, "for"):
    /// read-only, as a `let` is, so the loop's values are the range's.
    ForVar
  };

  /// A single lexical scope. Each scope has its own local bindings and a
  /// pointer to its enclosing (parent) scope.
  struct Scope {
    Scope *Parent = nullptr;
    StringMap<ast::Type *> Locals;
    /// The kind of each variable bound here that is not Plain.
    StringMap<VarKind> Kinds;
    /// The subject a ViewBinding names a `view` of: a `view` result may be
    /// part of it.
    StringMap<const ast::Expr *> ViewSubjects;
    /// For an arm that binds a `let` subject: the `let` variable it is part
    /// of.  The binding is a Let of its own, so what the subject holds in its
    /// own value stays frozen; this is the name to blame for it, the binding
    /// being no `let` anyone wrote.
    StringMap<std::string> LetSubjects;
    /// The scope's number, unique in the program (ScopeGuard): with a name,
    /// the key of a variable's state (varKey).
    unsigned Id = 0;

    explicit Scope(Scope *parent = nullptr);

    /// Look up a name, walking the scope chain.
    ast::Type *lookup(std::string_view name) const;

    /// Declare a name in *this* scope (does not check parent scopes), with
    /// its type and the form its place holds it in (#368; unique for a
    /// value).  Returns false if the name already exists in this scope.
    bool declare(std::string_view name, ast::Type *ty, ast::Qualifier q);

    /// Bind @p name in this scope, anew or again, to @p ty in form @p q.
    void set(std::string_view name, ast::Type *ty, ast::Qualifier q);

    /// Give @p name, bound in this scope, the type @p ty; its form stays.
    void retype(std::string_view name, ast::Type *ty);

    /// The form @p name is bound in here; nullptr when it is not bound here.
    const ast::Qualifier *formHere(std::string_view name) const;

    /// Returns true if the name exists in *this* scope (not parents).
    bool contains(std::string_view name) const;

    /// Find the innermost scope that contains this name, or nullptr.
    Scope *findOwner(std::string_view name);

  private:
    /// The form of each name bound here that is not unique: set with its
    /// type, so no binding has one without the other.
    StringMap<ast::Qualifier> Quals;
  };

  Scope *CurrentScope = nullptr;
  /// The number the next scope takes (Scope::Id).
  unsigned NextScopeId = 1;

  // -- Lambdas (SemaLambda.cpp, docs/language/14-function-types.md)

  struct ClassContext;
  struct FunctionSig;
  struct MethodUse;
  /// How a `move` ended a variable: where, and whether on some paths only
  /// (then By names the branch or loop whose paths joined).  Predicted: a
  /// `move` of an operand that runs first but is typed second, made while
  /// the other is typed (MovesInRunOrder).
  struct MovedState {
    ast::SourceLocation At;
    bool Maybe = false;
    std::string By;
    bool Predicted = false;
  };
  using MovedMap = std::unordered_map<std::string, MovedState>;
  struct Borrow;
  /// A lambda whose body is being checked: its node, the scope its
  /// parameters live in (the names used inside that resolve outside it are
  /// captured, and declared there as Captured copies), and the method
  /// context it was written in (whose `self` it may capture).
  struct LambdaContext {
    ast::LambdaExpr *Node;
    Scope *Boundary;
    const ClassContext *Outer;
    /// The enclosing method's use of `self`: capturing `self` counts as
    /// changing it (the closure may, later).
    MethodUse *OuterUse;
    /// The local borrows live where the lambda is written: capturing a
    /// variable uses it, and copies a reference it holds.
    std::vector<Borrow> OuterBorrows;
    /// The function it is written in (null in another lambda's body).
    const ast::FuncDecl *OuterFn = nullptr;
    /// The moves made in the body the lambda is written in, as they stand
    /// where it is written, and that body's scope: a capture is a use of
    /// the variable there, so it is no use after a move of it.
    const MovedMap *OuterMoves = nullptr;
    Scope *OuterFunctionScope = nullptr;
  };
  std::vector<LambdaContext> LambdaStack;
  /// Check a lambda: its signature, its body as a function's, and the
  /// variables it captures.  Its function type, or nullptr after an error.
  ast::Type *checkLambda(ast::LambdaExpr *node);
  /// The result type of the checked lambda @p node written
  /// `fn(...) => expression`: its expression's type, written back as its
  /// result type; nullptr (after an error) when the expression has none.
  ast::Type *inferredResult(ast::LambdaExpr *node);
  /// Record that the enclosing lambdas capture the variable @p name (of type
  /// @p ty, bound in @p owner) when it is bound outside them; false (after
  /// reporting it) when it cannot be captured.
  bool captureVariable(const std::string &name, ast::Type *ty, Scope *owner,
                       ast::SourceLocation loc);
  /// The function type a function value of signature @p sig has.
  ast::FunctionType *functionTypeOf(const FunctionSig &sig);
  /// Whether the function @p name may be a value (`f = square;`): a
  /// function of the program with a signature a function type can spell;
  /// reports why not otherwise.
  bool checkFunctionValue(const std::string &name, const FunctionSig &sig,
                          ast::SourceLocation loc);
  /// Reports, at @p loc, that the generic function @p name (`g`, `io::println`)
  /// cannot be a function value, and returns false.
  bool errorGenericFunctionValue(const std::string &name,
                                 ast::SourceLocation loc);
  /// Check @p call, a call of the function value of type @p fnt (`f(args)`,
  /// a call through a variable or a field) named @p what in diagnostics:
  /// the arguments' types and modes.  The result type, or nullptr.
  ast::Type *checkFunctionValueCall(ast::FunctionType *fnt,
                                    const std::vector<ast::Expr *> &args,
                                    const std::string &what,
                                    const ast::Expr *call);

  /// The kind of variable @p name where it is bound (innermost first).
  VarKind varKind(std::string_view name) const;

  /// The `let` variable @p name binds part of (Scope::LetSubjects), or ""
  /// when @p name is not such a binding.
  std::string letSubject(std::string_view name) const;
  /// Error at @p loc (and false) unless variable @p name may be assigned.
  bool checkReassignable(const std::string &name, ast::SourceLocation loc);

  /// The expected return type of the current function (nullptr = top-level /
  /// void).
  ast::Type *CurrentReturnType = nullptr;
  /// How the current function returns its result, and the function and the
  /// scope of its parameters (and `self`), which a borrowed result must come
  /// from.
  struct ResultContext {
    ast::ParamMode Mode = ast::ParamMode::Value;
    const ast::FuncDecl *Fn = nullptr;
    const Scope *Params = nullptr;
  };
  ResultContext CurrentResult;

  /// Loop nesting depth (0 = not inside a loop).
  unsigned LoopDepth = 0;

  // -- The concurrency prototype (docs/design/concurrency.md,
  // SemaConcurrency.cpp)

  /// Whether the function being checked is an `async fn`.
  bool InAsyncFn = false;
  /// An annotation of a whole place resolved: its type, and the form
  /// written on it (#368), which the place's declaration records with it.
  /// A form a template's type argument gave is marked so
  /// (ast::Qualifier::FromArgument).
  struct SlotType {
    ast::Type *Ty = nullptr;
    ast::Qualifier Qual;
  };
  /// The forms of the whole places whose annotations are being resolved,
  /// innermost last (resolveSlot).  A deque: resolveType holds a reference
  /// to the innermost while it resolves parts of its own.
  std::deque<ast::Qualifier> SlotForms;
  /// Where the form of an annotation resolved for no place goes (a cast's,
  /// an error member's): nowhere anyone reads.
  ast::Qualifier UnclaimedForm;
  /// The result qualifier of the function being checked.
  ast::Qualifier CurrentResultQual;
  /// The result's qualifier of each call through a function value whose
  /// type gives one (#368): qualifierOf's, as a FunctionSig's ResultQual is
  /// for a call of a named function.
  std::unordered_map<const ast::Expr *, ast::Qualifier> ValueCallResultQuals;
  /// Set while a `lock` statement's operand is checked, where a `mutex`
  /// place may be named.
  const ast::Expr *LockOperand = nullptr;
  /// The `lock` blocks being checked, innermost last (no `await`, `return`,
  /// nested `lock` or `parallel for` inside one).
  unsigned LockDepth = 0;
  /// The qualifier of variable @p name (unique when it has none).
  ast::Qualifier qualifierOfVar(std::string_view name) const;
  /// The qualifier of the reference @p e reads: its place's (a variable's,
  /// a field's, through an immutable receiver), a call's result's; unique for
  /// a temporary.
  ast::Qualifier qualifierOf(const ast::Expr *e);
  /// Whether @p q may qualify a value of type @p inner (an error names why
  /// not).  @p isValue says @p inner is a value whatever it holds, which
  /// ast::isRefType cannot tell of a type not resolved yet: the optional of
  /// an instance of a generic struct or enum in a bound's type argument or
  /// a requirement (checkBoundArgument).
  bool checkQualifierApplies(ast::Qualifier q, ast::Type *inner,
                             ast::SourceLocation loc, bool isValue = false);
  /// Why @p q may not qualify a value of type @p inner (checkQualifierApplies,
  /// and an imported module's types); empty when it may.  @p weakDecl says
  /// a weak declaration's `shared` is read, which checkWeakType judges.  Its
  /// advice is code as @p code spells it (adviceName), or as code that has
  /// no Sema does (plainAdviceName).
  static std::string qualifierRefusal(ast::Qualifier q, ast::Type *inner,
                                      bool isValue = false,
                                      bool weakDecl = false,
                                      const Sema *code = nullptr);
  /// A reference @p src stored into an owning slot of qualifier @p dst (a
  /// variable, field, element, by-value parameter or result): the
  /// conversion rules, what a unique value becomes there (Materialize),
  /// and the copy rule (a move-only value moves only by `move`).
  /// @p implicitMove: @p src,
  /// an owned local or by-value parameter, leaves as by `move` (a `return`,
  /// always its last use).
  /// @p stored: the slot is storage the string stays in, which a change in
  /// place is made through: a variable, a field, an element, a payload,
  /// what an `edit` binding names, or a native function's parameter (#363,
  /// Expr::isUnshared).  A reference on its way elsewhere is no such place:
  /// a by-value parameter is the callee's to make its own (the lowering's
  /// declareParam, since not every caller sees the parameter's qualifier),
  /// and a result is owned where its caller stores it.
  bool checkQualifiedFlow(ast::Qualifier dst, ast::Expr *src,
                          const std::string &what, ast::SourceLocation loc,
                          bool implicitMove = false, bool materialize = true,
                          bool stored = false);
  /// Marks the `Str` @p e, a method's receiver that the method changes in
  /// place, as not a literal's shared object where it is a temporary, in
  /// each branch of a conditional (#363, Expr::isUnshared).
  void unshareTemporary(ast::Expr *e);
  /// The branches of @p e, through nested conditionals, in order; @p e
  /// alone when it is no conditional.
  static std::vector<ast::Expr *> conditionalBranches(const ast::Expr *e);
  /// While a conditional's branches are checked against one slot's
  /// location, the errors reported: another branch's identical one (in the
  /// same file, under the same instantiations) is not reported again
  /// (Sema::error).  So are a use's bounds, made at its location for its
  /// arguments (checkBounds), and the bound checks that waited for the
  /// `impl` blocks (checkPendingBounds).
  std::unordered_set<std::string> *BranchErrors = nullptr;
  /// While alive, BranchErrors is set (the outermost conditional's).
  class BranchWalk {
    Sema &S;
    std::unordered_set<std::string> Own;
    bool Active;

  public:
    explicit BranchWalk(Sema &s) : S(s), Active(!s.BranchErrors) {
      if (Active)
        S.BranchErrors = &Own;
    }
    ~BranchWalk() {
      if (Active)
        S.BranchErrors = nullptr;
    }
    BranchWalk(const BranchWalk &) = delete;
    BranchWalk &operator=(const BranchWalk &) = delete;
  };
  /// The copy rule alone, for @p src flowing into an owning slot that takes
  /// any form (a literal's element, a destructuring's value): a move-only
  /// value read from a place moves only by `move`.
  bool checkCopyRule(ast::Expr *src, ast::SourceLocation loc,
                     bool implicitMove = false);
  /// An array or a tuple with borrowed elements (@p src) passed on into a
  /// slot that holds them too (a parameter, a local, an element): copied,
  /// its borrows and what it owns alike, so what it owns is Copyable when
  /// it is read from a place (a temporary moves in).
  bool checkPassedOn(ast::Expr *src);
  /// The part of @p ty, an array or a tuple with borrowed elements, that it
  /// owns and that is not Copyable ("element '.1' ('Str')"); "" when none.
  std::string movesWithBorrows(ast::Type *ty);
  /// What a unique @p src becomes in a slot of form @p dst: a cell or a
  /// frozen object, after the send check of what it holds.
  bool materializeFlow(ast::Qualifier dst, ast::Expr *src,
                       ast::SourceLocation loc);
  /// Whether @p e names storage the copy rule guards: a variable (not a
  /// named function), or a part of one (not of a temporary).
  bool isCopyPlace(const ast::Expr *e);
  /// Whether @p e names an owned local or by-value parameter of this
  /// function, the binders `move` takes whole.
  bool isOwnedBinder(const ast::Expr *e);
  /// Why the place @p e cannot change through an immutable reference or field
  /// on its way; "" when it can.
  std::string constPlace(const ast::Expr *e);
  /// Whether the objects a value at @p e holds may be written: the value's
  /// variable is not `let` (nor a borrow, a loop's copy or a capture), or
  /// the object it is part of is writable.
  bool valueRootWritable(const ast::Expr *e);
  /// Whether a value of @p ty read from a place is copied (the design's
  /// Copyable): a number, bool, char, an enum of Copyable payloads, a
  /// tuple, struct, fixed array or optional of Copyable parts, an `atomic`
  /// handle.  A reference, `Str`, a function value and a task are not.
  /// When not, @p why (if given) names the move-only part.
  bool isCopyable(ast::Type *ty, std::string *why = nullptr);
  /// isCopyable of a part held with qualifier @p q: a `shared` reference
  /// or a handle copies, a unique one does not.
  bool isCopyablePart(ast::Type *ty, ast::Qualifier q,
                      std::string *why = nullptr);
  /// Whether a value of @p ty has a `clone()` (the built-in `Cloneable`,
  /// #369): every Copyable type, `Str`, a class with an `impl Cloneable
  /// for` block (its own or a superclass's), a struct or an enum with
  /// one, a struct, tuple, fixed array, optional or enum of Cloneable
  /// parts, and a result or a set value whose every case is.  When not,
  /// @p why (if given) names the part that is not.
  bool isCloneable(ast::Type *ty, std::string *why = nullptr);
  /// isCloneable's walk of @p ty's parts, each part asked of isCloneable.
  bool isCloneableWalk(ast::Type *ty, std::string *why);
  /// The types the isCloneable question being answered found Cloneable:
  /// each is walked once, however many paths reach it.
  std::unordered_set<const ast::Type *> *CloneableFound = nullptr;
  /// The class whose `clone` underivableField asks about, Cloneable while it
  /// asks: a field that holds the class itself has the clone being derived.
  const ast::ClassType *AssumedCloneable = nullptr;
  /// Why @p ct could not derive its `clone` if it were declared Cloneable:
  /// "its field 'n' ('Node') has no clone"; empty when it could, or when a
  /// field's type is not whole yet.  What decides whether listing
  /// `Cloneable` is advice that compiles.
  std::string underivableField(const ast::ClassType *ct);
  /// isCloneable of a part held with qualifier @p q: a `shared` reference
  /// or a handle is the same object in the clone.
  bool isCloneablePart(ast::Type *ty, ast::Qualifier q,
                       std::string *why = nullptr);
  /// isCloneable of a result whose value is held with qualifier @p q (an
  /// error is unique), or of a set value: it clones its value or its error
  /// (docs/language/20-errors.md), so it is Cloneable when every case is.
  bool isResultCloneable(ast::Type *ty, ast::Qualifier q, std::string *why);
  /// Whether an `impl` block of @p ty, or of a superclass of a class @p ty,
  /// implements the built-in trait named @p trait.
  bool hasBuiltinTraitImpl(const ast::Type *ty, const char *trait);
  /// Why a value of @p ty, held with qualifier @p q, cannot cross to
  /// another thread (the design's send check): a `shared` or `weak` part, a
  /// function value, an `Obj`; "" when it can.  @p path names the part
  /// looked at ("" for the value itself), and @p held says that what is
  /// looked at is held by it: an array's or a buffer's elements, a task's
  /// result.
  std::string uncrossable(ast::Type *ty, ast::Qualifier q,
                          const std::string &path, bool held = false);
  /// uncrossable of a value that is sent at @p loc: in the archetype check,
  /// one that does not cross because of a type parameter that is not
  /// bounded `Sendable` is recorded as the missing bound, "... " + @p what
  /// (noteArchetypeSend).
  /// The classes it walks are recorded as sent (CrossedClasses) unless
  /// @p sent is false: a bound asked about sends nothing.
  std::string unsent(ast::Type *ty, ast::Qualifier q, ast::SourceLocation loc,
                     const std::string &what, bool sent = true);
  /// Whether uncrossable records the classes it walks in CrossedClasses.
  bool RecordCrossings = false;
  /// Whether @p ty implements the built-in trait `Sendable` (#378): the
  /// send check finds nothing against it.
  bool isSendable(ast::Type *ty);
  /// While the claims that waited are checked (checkPendingClaims): the
  /// types isSendable found Sendable, which uncrossable does not walk
  /// again.  Each claim walks its whole type, and a chain of instances
  /// claims at each link.
  std::unordered_set<const ast::Type *> *SendableTypes = nullptr;
  /// Why @p ty, a type argument, is not Sendable, as the end of a
  /// diagnostic that has named it.
  std::string notSendableReason(ast::Type *ty);
  /// The borrowing parameters' arguments: a `view` takes every form of the
  /// object and an `edit` a unique or `shared` one, neither counting it,
  /// and no borrow reaches a `mutex` cell.
  /// A store of @p src into @p what, a weak reference of type @p slotTy in
  /// form @p want: a `weak` one (`shared`) names a `shared` object and a
  /// `weak` one (`shared`) a `shared` object, so @p src
  /// is held in that form (or it is None).
  bool checkWeakStore(const ast::Expr *src, ast::Qualifier want,
                      ast::Type *slotTy, const std::string &what,
                      ast::SourceLocation loc);
  /// Whether @p e is a value nothing else holds: a literal, a call's
  /// result by value (not a borrowed or an `edit` one), `move x`, or a
  /// conditional of those (#368).
  bool isFreshValue(const ast::Expr *e);
  /// The value a `return` is checking, which leaves its local or by-value
  /// parameter as by `move` (a `return` is its last use): fresh.
  const ast::Expr *ImplicitMoveSource = nullptr;
  /// That @p arg may be borrowed by a @p mode parameter of the form @p want
  /// a type argument gave (#368): exactly that form, through each branch of
  /// a conditional, or for a `view` a fresh unique value, which becomes it;
  /// else the error, at @p what (`parameter 'x' of 'f'`).
  bool checkBorrowForm(ast::Expr *arg, ast::Qualifier want, ast::ParamMode mode,
                       const std::string &what);
  bool checkBorrowQualifiers(const ast::ParamModes &modes,
                             const std::vector<ast::Qualifier> &quals,
                             const std::vector<ast::Expr *> &args,
                             const std::string &callee);
  /// A qualifier written on a borrow (a `view` or `edit` parameter,
  /// result or local) is an error: a borrow takes the object whatever its
  /// qualifier, a `view` is read-only already, and an `edit` of an immutable
  /// object could not change it (owner, 2026-11-02).  @p q is the borrow's
  /// resolved qualifier (none for an `atomic` number, a cell) and @p written
  /// its annotation: one only a template's type argument gave (`view T` with
  /// T = `shared view Node`) is the borrowed object's form, and stands (#368);
  /// one written is an error whatever the argument is (#433).
  bool checkBorrowQualifier(ast::Qualifier q, const ast::Type *written,
                            ast::ParamMode mode, const std::string &what,
                            ast::SourceLocation loc);
  /// Error (and false) when @p place is a `mutex`: its contents are reached
  /// only in a `lock` block.
  bool checkNotMutex(const ast::Expr *place, ast::SourceLocation loc);
  /// The qualifier the type of @p e's array or tuple declares its element
  /// with (#368), for an element access; the bare form for anything else.
  ast::Qualifier elementQualifier(const ast::Expr *e);
  /// The spelling of a slot: "shared Node", "Node".
  static std::string qualifiedName(ast::Qualifier q, ast::Type *ty);
  /// The spelling of @p ty in form @p q, the qualifier on the innermost
  /// success of a result (through results and optionals), a result's form
  /// being its success's: "(shared K ! N) ! B2"; qualifiedName's otherwise.
  static std::string formName(ast::Qualifier q, ast::Type *ty);
  /// The source text of a place, for diagnostics: `x`, `x.f`, `xs[i]`.
  /// A message shows it (error()): a callee in it keeps its hidden
  /// qualifiers (`pick<$lib::C>(...)`), which displayName shows.
  static std::string placeText(const ast::Expr *e);
  /// How element @p ti leaves its tuple, which it leaves only with the
  /// others: destructured from the tuple, a binding for each element
  /// (`a, b, c = move t;`), or, for a tuple that is an array's element, the
  /// tuple taken out of its array by `mem::replace`.
  std::string tupleLeavesAdvice(const ast::TupleIndexExpr *ti) const;
  /// The variables a `move` has ended, by varKey: a forward "maybe moved"
  /// set over the body (the design's SemaMoves).
  MovedMap MovedVars;
  /// The key of the variable @p name that @p owner declares: the name and
  /// the scope's number, so that a variable that shadows another (a block's
  /// local, a `match` arm's or a `lock` block's binding) has a state of its
  /// own in MovedVars, DeclLoopDepth and TaskLocals, and the one it shadows
  /// keeps its own.
  static std::string varKey(const Scope *owner, std::string_view name);
  /// The key of the variable @p name names in the current scope.
  std::string varKey(std::string_view name) const;
  /// The name, and the number of the scope, that @p key was made from.
  static std::string_view keyName(std::string_view key);
  static unsigned keyScope(std::string_view key);
  /// The futures of the function being checked: its locals and parameters
  /// of a `future T` type, by varKey, with where each is declared.  Every
  /// path awaits a future, or moves it, before its scope ends
  /// (checkTasksAwaited); `await t;` makes t its value (holdsAwaitedValue).
  std::unordered_map<std::string, ast::SourceLocation> TaskLocals;
  /// The scope of the body being checked (a function's, a method's, a
  /// lambda's): a `return` checks the futures of every scope up to it.
  Scope *FunctionScope = nullptr;
  /// The futures of @p s not spent on every path: an error for each, at
  /// its declaration, or at @p loc when @p exit names the statement leaving
  /// (`return`, `break`, `continue`).
  void checkTasksAwaited(const Scope *s, const char *exit,
                         ast::SourceLocation loc);
  /// checkTasksAwaited of every scope from the current one up to, not
  /// including, @p stop.
  void checkTasksAwaitedUpTo(const Scope *stop, const char *exit,
                             ast::SourceLocation loc);
  /// Whether a future of a scope from the current one up to, not
  /// including, @p stop is not spent on every path: what
  /// checkTasksAwaitedUpTo would report, unreported.
  bool tasksPendingUpTo(const Scope *stop);
  /// Whether @p name may be spent (moved, awaited: @p what) at @p loc: a
  /// variable of the function's own, not a borrow, not a `weak` or a
  /// capture; an error otherwise.
  bool checkMovable(const std::string &name, ast::SourceLocation loc,
                    const char *what);
  /// Set by a statement no statement after it reaches (`return`, `break`,
  /// `continue`): its path's moves do not join what follows the branch.
  bool FlowEnded = false;
  /// The loops being checked, innermost last: the moves on entry (an
  /// iteration assigns again what it moves of the enclosing function's
  /// variables), the body's depth, and the moves at each `break`.
  struct LoopMoves {
    ast::SourceLocation Loc;
    unsigned Depth = 0;
    MovedMap Entry;
    std::vector<MovedMap> Breaks;
    /// The scope the loop stands in: a `break` or `continue` spends the
    /// futures of the scopes inside it (checkTasksAwaitedUpTo).
    Scope *Outer = nullptr;
    /// What is moved when the loop ends without an iteration, when that is
    /// more than Entry: a `while`'s condition has run.
    std::optional<MovedMap> NoIteration = std::nullopt;
  };
  std::vector<LoopMoves> LoopMoveStack;
  /// The (variable, loop) pairs reported as moved and not assigned again.
  std::set<std::string> LoopMovesReported;
  /// A `match` being checked: the moves on entry, and at the end of each
  /// arm that falls through, joined after the match (MatchMovesGuard).
  struct MatchMoves {
    ast::MatchStmt *Node;
    MovedMap Entry;
    std::vector<MovedMap> Arms;
    bool AllEnded = true;
  };
  std::vector<MatchMoves> MatchMoveStack;
  /// Around a `match`: joins its arms' moves on the way out.
  struct MatchMovesGuard {
    Sema &S;
    MatchMovesGuard(Sema &s, ast::MatchStmt *node);
    ~MatchMovesGuard();
  };
  /// Around one arm's check: starts it from the match's entry state and
  /// records where it leaves off.
  struct ArmMovesGuard {
    Sema &S;
    ArmMovesGuard(Sema &s);
    ~ArmMovesGuard();
  };
  /// MovedVars joined from the states @p paths of the branches of the
  /// @p what (an "if", a "loop", a "match") at @p loc: a variable moved on
  /// every path stays so; one moved on some paths only is "maybe moved".
  /// No path: MovedVars is left as it is (nothing after is reached).
  void joinMoves(const std::vector<MovedMap> &paths, const char *what,
                 ast::SourceLocation loc);
  /// The end of an iteration of @p loop (its body's end, a `continue` at
  /// @p loc): every variable of the enclosing function it moved was
  /// assigned again, or an error.
  void checkLoopIteration(const LoopMoves &loop, ast::SourceLocation loc);
  /// Opens the loop at @p loc for the moves of its body.
  void beginLoopMoves(ast::SourceLocation loc);
  /// Closes it: checks the body's end as an iteration's, and joins the
  /// paths out of the loop.
  void finishLoopMoves();
  /// `move x.f`: a unique reference field reached through unique fields of
  /// an owned variable leaves its slot, and the variable ends.  The field's
  /// type, or nullptr after an error.
  ast::Type *checkPartialMove(ast::UnaryExpr *node, ast::MemberAccessExpr *ma);
  /// Whether @p e is a part read out of a temporary of its own: a field, an
  /// element or a tuple member of a value no place holds, or of a unique
  /// object that is one.  Such a part leaves the temporary (#378).  A part
  /// of what a call lent (a `view` or `edit` result) stays where it is.
  bool partLeavesTemporary(const ast::Expr *e);
  /// Marks the parts of @p subject, a `match` subject or a branch of a
  /// conditional that is one, that leave a temporary and run a `__deinit__`
  /// (Expr::setLeavesTemporary).  False, with an error, for a branch that
  /// looks at such a value in a temporary it does not leave: the temporary
  /// ends with the branch, before the arms run.
  bool noteLeavesTemporary(ast::Expr *subject, bool branch = false);
  /// Why @p e cannot be lent `edit` whole (#378): it is the `self` of a
  /// method of a struct with a `__deinit__`, which stays the value it is
  /// (a callee or a borrow could put another there: in `__deinit__`, or in
  /// a method it calls, the value being destroyed would be handed on and
  /// the new one never destroyed).  Empty otherwise.
  std::string wholeSelfLent(const ast::Expr *e) const;
  /// Why no field leaves an object of @p ct by `move` (#378): a
  /// `__deinit__` that may run on the object, which is its class's, a
  /// superclass's, or one of a class derived from it, and reads the whole
  /// object.  Empty when none can run: the classes derived from it are
  /// known (none of a `final class` or of `Str`; this module's, of a class
  /// of a program's main module or an instance of its generic class) and
  /// declare none.  @p finalHelps is set when declaring the class `final`
  /// would let the field leave: it is this module's, and only a class
  /// another module derives could declare one.
  std::string deinitOfObject(const ast::ClassType *ct,
                             bool *finalHelps = nullptr) const;
  /// The rest of the error of a field moved out of an object that may run
  /// a `__deinit__` (deinitOfObject's @p why): what to write instead of
  /// `move @p place`.
  std::string keepWholeAdvice(const ast::ClassType *ct, bool finalHelps,
                              const std::string &place) const;
  /// The loop depth each variable was declared at, by varKey.
  std::unordered_map<std::string, unsigned> DeclLoopDepth;
  /// Set while an expression that is an `atomic` variable's handle (not
  /// its value) is checked: an argument to an `atomic` parameter, the
  /// initializer of an `atomic` variable.
  bool WantAtomicHandle = false;
  /// The `parallel for` loops being checked, innermost last: the loop and
  /// the scope its variable is bound in (names bound there or inside its
  /// body are an iteration's own).
  struct ParallelContext {
    ast::ForStmt *Loop;
    Scope *Boundary;
    /// LoopDepth inside its body: a `break` at this depth is of the loop
    /// itself, one deeper is of a loop in the body.
    unsigned LoopBase;
    /// A `continue` of this loop has been seen: what follows does not run
    /// on every iteration.
    bool SawContinue = false;
    /// The subscripts on a place's way to its root, each with the scope
    /// that binds it when it is a name.
    struct ElementPath {
      std::vector<const ast::Expr *> Indices;
      std::vector<Scope *> Owners;
    };
    /// The reads, in the body, of variables from outside the loop.
    struct Read {
      const ast::Expr *Node;
      std::string Name;
      /// The element read, where the name is read through a subscript.
      const ast::Expr *Element = nullptr;
      ElementPath Path = {};
      /// `xs.len()`, or the name of what an assignment writes: no element
      /// is read.
      bool ReadsNoElement = false;
    };
    std::vector<Read> Reads;
    /// What the body writes of the arrays from outside the loop.
    struct Write {
      std::string Name;
      const ast::Expr *Place;
      ElementPath Path;
    };
    std::vector<Write> Writes;
  };
  std::vector<ParallelContext> ParallelStack;
  /// The par-safe check and summaries (SemaParSafe.cpp), once every body is
  /// checked.
  struct ParSafety;
  bool checkParSafety(ast::TranslationUnit *tu);
  /// A function that can only call itself (SemaRecursion.cpp), once every
  /// body and instantiation is checked.
  bool checkEndlessRecursion(ast::TranslationUnit *tu);
  /// An importer may derive classes from this module's: set for an import
  /// and for `--emit-pkm`.  Without it, a module with a `main` is a program
  /// and knows every class derived from its own.
  bool OpenWorld = false;
  /// The unit being checked (visitTranslationUnit).
  const ast::TranslationUnit *Unit = nullptr;
  /// The places of the enclosing function that each `parallel for` body
  /// writes (checkParallelWrite): what is there was made anywhere, and the
  /// body may destroy it (#378), which the par-safe check counts.
  /// (With the type of the field written, where the write is of one.)
  std::unordered_map<const ast::ForStmt *,
                     std::vector<std::pair<const ast::Expr *, ast::Type *>>>
      ParallelOuterWrites;
  /// Whether @p owner, the scope a name is bound in, is outside the
  /// innermost `parallel for`.
  bool isOuterScope(Scope *owner) const;
  /// Whether a `parallel for` body may read @p name, of type @p ty, by the
  /// identifier @p node.
  bool checkParallelRead(const ast::Expr *node, const std::string &name,
                         ast::Type *ty, ast::SourceLocation loc);
  /// Calls @p f on each `parallel for` being checked, innermost first, that
  /// @p owner, the scope a name is bound in, is outside of.
  void forEachParallelOutside(Scope *owner,
                              const std::function<void(ParallelContext &)> &f);
  /// A reduction is mentioned nowhere else in its body (#368).
  bool checkReductionsNotRead(const ParallelContext &loop);
  /// The subscripts on the way from @p place to its root; @p last, if given,
  /// is the one applied to @p place itself.
  ParallelContext::ElementPath elementPath(const ast::Expr *place,
                                           const ast::Expr *last = nullptr);
  /// A `parallel for` body changes (@p how: "written", "passed 'edit'", ...)
  /// what @p place names, with @p last subscripting it if given.  Storage of
  /// the enclosing function changes only in an array, through a subscript
  /// that is the variable of each loop it is outside of (#368).
  bool checkParallelWrite(const ast::Expr *place, const ast::Expr *last,
                          const std::string &how, ast::SourceLocation loc,
                          const std::string *field = nullptr,
                          ast::Type *fieldTy = nullptr);
  /// The body reads the element @p e: of the read of its root just made.
  void noteParallelElementRead(const ast::Expr *e);
  /// The body's read of the name @p root reads no element of it.
  void noteParallelNoElementRead(const ast::Expr *root);
  /// An array the body writes is read only at the written paths (#368).
  bool checkWrittenArraysNotRead(const ParallelContext &loop);
  /// The left operands of the reductions, which are not reads of them.
  std::unordered_set<const ast::Expr *> ReductionOperands;
  /// The reads of a reduction reported, once with nested loops.
  std::unordered_set<const ast::Expr *> ReportedReductionReads;
  /// An assignment to a variable of the enclosing function in a `parallel
  /// for` body: a reduction, recorded on the loop.
  bool checkParallelAssign(ast::AssignStmt *node, ast::Type *varTy);
  /// An assignment to an `atomic` variable: a store, or `x += e` / `x -= e`
  /// as one atomic add.
  bool checkAtomicAssign(ast::AssignStmt *node, ast::AtomicType *at);
  /// An assignment to an `atomic` field: a store, an atomic add, or, in
  /// `__init__`, the cell of an `atomic` handle.
  bool checkAtomicMemberAssign(ast::MemberAssignStmt *node,
                               ast::AtomicType *at);
  /// The value assigned to the `atomic` place @p place: the operation it
  /// is, or nullopt after an error.  @p valTy is the value's type when it
  /// was resolved already.
  std::optional<ast::AssignStmt::AtomicKind>
  checkAtomicValue(const ast::Expr *place, ast::Expr *value,
                   ast::AtomicType *at, ast::SourceLocation loc,
                   ast::Type *valTy = nullptr);
  /// A warning when the atomic @p place of the enclosing function changes
  /// on every iteration of a `parallel for` (the statement at @p loc is
  /// the body's own, under no condition): each operation moves the cell's
  /// cache line between cores (benchmarks/README.md).  One reached at the
  /// loop's variable (`cs[i].hits`) is each iteration's own.  @p counts: the
  /// change is an add (`+=`, `-=`), which a reduction may stand in for.
  void warnAtomicEveryIteration(const ast::Expr *place, ast::SourceLocation loc,
                                bool counts);
  /// Whether @p node, a method call on the cell @p at, calls a method of
  /// the enum the cell holds: one that is no cell operation (`exchange`,
  /// `compareExchange`, `clone`), which runs on the tag the cell holds.
  static bool readsCellForMethod(const ast::MethodCallExpr *node,
                                 const ast::AtomicType *at);
  /// `x.exchange(v)` and `x.compareExchange(expected, desired)` on an
  /// `atomic` place: the result's type, or nullptr after an error.
  ast::Type *checkAtomicMethodCall(ast::MethodCallExpr *node,
                                   ast::AtomicType *at);
  /// The cell a slot of type @p want holds: the type itself, or the value
  /// of an optional of one (`T?` of a generic's `atomic int`), which takes
  /// the cell as the bare type does.  nullptr for anything else.
  static ast::AtomicType *cellSlot(ast::Type *want);
  /// What a literal flowing into @p want is: a cell's contents for a cell
  /// or an optional cell, which a new cell then holds; @p want itself for
  /// any other slot.
  ast::Type *cellContents(ast::Type *want);
  /// A variable, or a field or tuple element reached through variables,
  /// fields, tuple elements and elements of those (`gs[1].n`, #434).
  static bool isPlaceChain(const ast::Expr *e);
  /// Whether @p e, flowing into a slot of type @p slot (null where no type
  /// is written), is typed as the cell it names (WantAtomicHandle): a place
  /// given to a cell slot, an optional one too, or to no written type gives
  /// its cell, which then moves (`move c`) or is refused as a copy; to any
  /// other slot it gives the number it holds (`let v: int = c`).
  static bool givesCell(ast::Type *slot, const ast::Expr *e);
  /// Whether @p e is a literal of literals holding a number (`5`, `(7,
  /// 8)`, `[1, 2]`, `(1, "a")`): it reads and moves nothing, so an inferred
  /// call types it again after the other arguments, against the type they
  /// give its parameter (`mem::replace(xs[0], 5)` with `xs: [u8; 2]`), as an
  /// operator's literal operand takes the other operand's.
  static bool isLiteralOfNumbers(const ast::Expr *e);
  /// Whether @p e holds a literal of numbers nothing else in it gives a
  /// type: it is one, a tuple literal with one among its elements (`(x,
  /// 5)`), or an array literal whose elements all hold one (`[(x, 5), (x,
  /// 6)]`, where `[y, 5]` takes y's type).  An inferred call types those
  /// parts after the rest, as it does a literal argument.
  static bool holdsLiteralOfNumbers(const ast::Expr *e);
  /// Types the literals of numbers in @p e (holdsLiteralOfNumbers) as the
  /// parts of @p want they stand at, and the tuple and array literals
  /// around them as what they then hold; every other part keeps its type.
  /// The new type of @p e, or nullptr on an error (reported).
  ast::Type *typeLiteralParts(ast::Expr *e, ast::Type *want);
  /// @p e's type with its tuple and array literals' types rebuilt around the
  /// literal parts typed since (typeLiteralParts).
  ast::Type *literalPartsRetyped(ast::Expr *e);
  /// Adds to @p out the names in @p t where inference can bind a type
  /// parameter (unifyTypes): a named type, and the parts of a slice, fixed
  /// array, qualified type (`[atomic T; 2]` among them), result's value,
  /// tuple, optional, function or generic type.
  static void inferableNames(ast::Type *t, StringSet &out);
  /// Whether @p types name every one of @p params where inference can bind
  /// it (inferableNames).
  static bool inferableFrom(const std::vector<const std::string *> &params,
                            const std::vector<ast::Type *> &types);
  /// Whether @p e, a method call's receiver, is taken as the cell it names
  /// where it names one: a place, an element of one, or a field or tuple
  /// element of any value.
  static bool receiverTakesCell(const ast::Expr *e);
  /// Whether the place chain @p e starts at a `move` (`move x`, `(move
  /// x).f`): typing it again would see the variable moved.
  static bool movesPlace(const ast::Expr *e);
  /// An element of a place: `a[i]` of `a` or `o.a`.
  static bool isElementOfPlace(const ast::Expr *e);
  /// Whether two index expressions are written the same.
  static bool sameIndex(const ast::Expr *a, const ast::Expr *b);
  /// Whether @p e names an `atomic` variable, field (a class's or a
  /// struct's) or element (an array's or a tuple's).
  bool isAtomicPlace(const ast::Expr *e);
  /// `move` of a variable a live plain `match` binding reads is refused.
  bool checkNotReadByArm(const std::string &name, ast::SourceLocation loc);
  /// The `match` binding that looks at a value running a `__deinit__` in
  /// the place @p path (`o`, `d.slot`), in a part of it or in what holds it
  /// (#378): nothing counts a value, so what the binding reads is not
  /// replaced until its arm ends.  Empty for none.
  std::string lookedAtBy(const std::string &path) const;
  /// Reports @p place, or its field @p field, being @p how ("written",
  /// "passed 'edit'") while a `match` binding looks at such a value there
  /// (lookedAtBy).
  bool checkNotLookedAt(const ast::Expr *place, const std::string &how,
                        ast::SourceLocation loc,
                        const std::string *field = nullptr);
  /// The classes the send check let cross: every class derived from one,
  /// the instances too, is checked once the module's are all known.
  std::unordered_set<const ast::ClassType *> CrossedClasses;
  /// Each class of the module @p tu that extends a class whose objects are
  /// sent to another thread, by this module or by one it imports (its
  /// interface says so, names::kImplCrosses), crosses with it: the send
  /// check is of that class too.
  bool checkCrossedClasses(const ast::TranslationUnit *tu);
  /// What a `return`, `break` or `continue` may not leave: a lambda's body
  /// and a loop inside a `lock` block are the block's own.
  unsigned ReturnLockBase = 0;
  size_t ReturnParallelBase = 0;
  unsigned LockLoopBase = 0;
  /// Read the cell @p at that the argument @p arg handed over as a cell for
  /// a generic call's inference (`move c`), for a parameter of the instance
  /// that wants a value: the number it holds, which the place is typed as,
  /// its handle let go of.
  ast::Type *readCellArg(ast::Expr *arg, ast::AtomicType *at);
  /// Whether a value of @p srcTy, an array of numbers, goes into the array
  /// of cells @p dst of its shape as a new cell holding each element.
  bool cellsFor(ast::Type *dst, ast::Type *srcTy);
  /// `a[i] = v`, `a[i] += v` of a cell element @p at: one atomic operation.
  bool checkAtomicElementAssign(ast::SubscriptAssignStmt *node,
                                ast::AtomicType *at);
  /// `T` when @p ty is the standard library's `mem::Buffer<T>` (a struct of
  /// one field, `__data`, the runtime's buffer object as an `Obj`, declared
  /// by `::memory`); nullptr otherwise.
  ast::Type *bufferElementType(ast::Type *ty) const;
  /// Whether @p ct is the standard library's `mem::Box<T>` (a class of one
  /// field, `__data`, the value it holds, declared by `::memory`): its
  /// `get()` and `value()` are that field.
  bool isMemoryBox(const ast::ClassType *ct) const;
  /// A method call on a `mem::Buffer<T>` of the enclosing function in a
  /// `parallel for` body: a read (`at`, `get`, `len`), or `set` at the
  /// loop's variable; anything else is an error.
  bool checkParallelBufferCall(const ast::MethodCallExpr *node,
                               const std::string &name);
  /// Whether @p a and @p b name the same place (isPlaceChain).
  static bool samePlace(const ast::Expr *a, const ast::Expr *b);
  /// Whether @p e reads @p place: a walk of the operators, accesses and
  /// calls of an expression.
  static bool readsPlace(const ast::Expr *e, const ast::Expr *place);
  /// The send check of an async call: every reference argument is moved
  /// or a temporary, and never `shared`.
  bool checkSendArgs(const ast::CallExpr *call, const FunctionSig &sig);
  bool checkSendArgs(ast::SourceLocation loc,
                     const std::vector<ast::Expr *> &args,
                     const FunctionSig &sig);
  /// The send check of the arguments of a call of an async method.
  bool checkSendArgs(const ast::MethodCallExpr *call,
                     const ast::MethodDecl *method);
  /// What an `async fn` or method may be: its result crosses to its
  /// awaiter, and its parameters are by value (the task outlives the call).
  bool checkAsyncDecl(const ast::FuncDecl *fn, ast::Type *result);
  /// The part of checkAsyncDecl a trait's requirement has too, whose
  /// result is known only where it is implemented: by-value parameters and
  /// result, and no `shared fn`.
  bool checkAsyncModes(const ast::FuncDecl *fn);
  /// The type of a call of an `async fn` whose result is a @p result: a
  /// future, which owns its value (checkAsyncResultForm), so a result's
  /// qualifier is no part of it.
  ast::Type *taskOf(ast::Type *result);
  /// The receiver of a call of an async method: it crosses to the task,
  /// and one that is not frozen is lent, so the call is awaited in place.
  bool checkAsyncMethodCall(const ast::MethodCallExpr *call,
                            const ast::MethodDecl *method);
  /// The operand of the `await` being checked: a call of an async method
  /// there lends its receiver only while the caller waits.
  const ast::Expr *AwaitOperand = nullptr;
  /// The expression of the expression statement being checked: an `await t;`
  /// there keeps the value in the future variable `t`, whatever its type.
  const ast::Expr *AwaitStatement = nullptr;
  /// A future variable's state in MovedVars after its `await`: `By` is
  /// "await" once the variable is its value (on every path, not Maybe),
  /// "await-out" once the await gave the value on (a move of it), and
  /// "await-some" when some paths awaited it and others moved it.
  static bool holdsAwaitedValue(const MovedState &st) {
    return st.By == "await" && !st.Maybe;
  }
  /// The type a read of the variable @p name, declared @p ty, has: a
  /// future's value once it holds it (holdsAwaitedValue), as the body it
  /// belongs to has it where a lambda that reads it is written; @p ty
  /// otherwise.
  ast::Type *awaitedValueOf(const std::string &name, ast::Type *ty) const;
  /// Whether the future variable @p name is still a future where `await`
  /// @p node (at @p loc) awaits it: not after an `await` that made it its
  /// value, decided in the order they run (MovesInRunOrder).
  bool checkNotAwaited(const std::string &name, ast::SourceLocation loc,
                       const ast::ASTNode *node);
  /// A use of the future variable @p e names reported as an error: read as
  /// its value after, never again as one its scope leaves unawaited.
  void noteFutureReported(const ast::Expr *e);
  /// After an `await` of @p e refused where it is written (a `lock` block,
  /// a `parallel for` body, a `__deinit__`): the future @p e names is its
  /// value from here on, a variable of that type, which no path or loop
  /// check follows.
  void noteAwaitRefused(const ast::Expr *e);
  /// How many operands being checked run on some paths only (a branch of a
  /// conditional, the right of `&&` and `||`): an `await` of a task variable
  /// there would leave it unspent on the others.
  unsigned ConditionalOperand = 0;
  /// `move x`: the variable's type, and x ends; nullptr after an error.
  ast::Type *checkMove(ast::UnaryExpr *node);
  /// Error at @p loc (and false) when the cell @p place, reached through
  /// @p recv, is a frozen object's: those are read, never written.
  bool checkCellWritable(const ast::Expr *recv, const ast::Expr *place,
                         ast::SourceLocation loc);
  /// Whether @p e is a `view fn`'s own object or part of it (a field, an
  /// element, a tuple's part, on either branch of a conditional), which the
  /// method writes nothing of, its cells included.
  bool isViewFnSelfPart(const ast::Expr *e);
  /// Whether @p ty holds a cell in its own storage: a cell, or an optional,
  /// array, tuple, struct or enum payload holding one.  An object's cells
  /// are behind its reference, and are not.
  static bool holdsCellInline(ast::Type *ty);
  /// Whether @p ty is what an `atomic` cell holds: a number, a `bool`, a
  /// `char`, or an enum whose variants hold nothing.
  static bool isAtomicContents(ast::Type *ty);
  /// Why @p q may not be written over the array (or slice) @p inner, which
  /// is a value: its elements' form goes in its brackets, and the array is
  /// shared or locked in a `mem::Box`; empty when @p inner is no array.
  static std::string arrayQualifierRefusal(ast::Qualifier q, ast::Type *inner);
  /// Error at @p loc (and false) when @p name was moved.  @p owner: the
  /// scope that declares it, where the current one does not reach it (a
  /// capture, checked in the lambda's body against the moves of the body
  /// the lambda is written in).
  /// @p node: the use itself, which tells it from another use that shares
  /// its location.
  bool checkNotMoved(const std::string &name, ast::SourceLocation loc,
                     const ast::ASTNode *node, const Scope *owner = nullptr);
  /// The error for a use at @p loc of @p name, which @p st ended.
  void reportMoved(const std::string &name, const MovedState &st,
                   ast::SourceLocation loc);
  /// A use checkNotMoved checked while an operand is typed before one that
  /// runs before it: the variable's key, its name, where the use is, the
  /// node it is (which tells two uses apart where a frontend gives them one
  /// location, and one node typed twice apart from two nodes), and the move
  /// it runs after as far as is known then (none: it passed).
  struct CheckedUse {
    std::string Key;
    std::string Name;
    ast::SourceLocation Loc;
    const ast::ASTNode *Node;
    std::optional<MovedState> After;
    /// An `await` of a future (checkNotAwaited): after the first operand's
    /// `await` of it, a second one, where a read takes the value.
    bool Awaits = false;
  };
  /// The uses checkNotMoved checked in the body @c Body (a FunctionScope),
  /// and the moves made before the outermost of the pairs typed out of
  /// order there that are being typed (@c Root): a use after another move
  /// is decided once what runs before it is typed.
  struct CheckedUses {
    const Scope *Body = nullptr;
    const MovedMap *Root = nullptr;
    std::vector<CheckedUse> Uses;
  };
  /// Where checkNotMoved records the uses it checks while an operand is
  /// typed before the one that runs before it (MovesInRunOrder); null
  /// otherwise.
  CheckedUses *RecordedUses = nullptr;
  /// Around two operands typed in the other order than the one they run in
  /// (the right operand of `==` that gives its type to the left one, which
  /// runs first; docs/language/02-basics.md, "Evaluation order"): the moves
  /// are checked in the order they run.  The variables the first one's
  /// `move`s end are moved while the second is typed; what the second
  /// moves is not seen by the first; and the second's uses are decided
  /// against what the first moved once it is typed: one after a move of
  /// both is after the first's, which ran first.
  class MovesInRunOrder {
  public:
    /// @p first: the operand that runs first, and is typed second.
    MovesInRunOrder(Sema &s, const ast::Expr *first);
    ~MovesInRunOrder();
    MovesInRunOrder(const MovesInRunOrder &) = delete;
    MovesInRunOrder &operator=(const MovesInRunOrder &) = delete;
    /// The operand that runs second is typed: the other is typed next,
    /// from the moves before both.
    void typedSecond();
    /// Both are typed: a use in the second of what the first moved is an
    /// error, and the moves of both are kept.
    void finish();

  private:
    Sema &S;
    MovedMap Before;
    MovedMap Second;
    CheckedUses Record;
    CheckedUses *Outer;
    /// The keys of the variables the first operand's `move`s end, moved
    /// (Predicted) while the second is typed.
    std::vector<std::string> Predicted;
    /// The errors reported before the pair.
    unsigned Errors;
  };

  // -- Class analysis context
  //
  // Populated while visitClassDecl is running; nullptr outside of a class.
  //
  struct ClassContext {
    ast::ClassType *ClassType = nullptr; // the class being checked, or
    ast::StructType *Struct = nullptr;   // the struct, or
    ast::EnumType *Enum = nullptr;       // the enum (one of the three)
    /// The value type being checked, a struct or an enum: `self` names the
    /// receiver's storage there, where a class's method has a reference.
    /// Null in a class's method.
    ast::Type *value() const {
      return Struct ? static_cast<ast::Type *>(Struct)
                    : static_cast<ast::Type *>(Enum);
    }
    std::string MethodName;    // method currently being checked (empty = none)
    bool ViewMethod = false;   // it is a `view fn`: `self` is read-only
    bool SharedMethod = false; // a `shared fn`: `self` is a shared reference
    bool SuperInitRequired = false; // __init__ must call __super__
    /// The `__super__(...)` that is `__init__`'s first statement: the one
    /// call it may make (null when it does not begin with one).
    const ast::CallExpr *FrontSuperCall = nullptr;
  };

  ClassContext *CurrentClassCtx = nullptr;

  /// Set while a weak declaration's type resolves: its `shared` form is the
  /// parser's (`weak view T`), so a type that is not a class is the weak type
  /// check's to report (checkWeakType), not the qualifier's.
  bool ResolvingWeakDecl = false;

  /// What a method body does to `self`, for the warning on a method that
  /// never changes it but is not a `view fn` (SemaViewFn.cpp).
  struct MethodUse {
    ast::ClassType *Class = nullptr;   // the method's class, or
    ast::StructType *Struct = nullptr; // its struct, or
    ast::EnumType *Enum = nullptr;     // its enum
    /// Its value type, a struct or an enum; null in a class's method.
    ast::Type *value() const {
      return Struct ? static_cast<ast::Type *>(Struct)
                    : static_cast<ast::Type *>(Enum);
    }
    const ast::FuncDecl *Decl = nullptr;
    bool ChangesSelf = false; // writes `self`, calls a changing method on
                              // something reached through it, or returns
                              // part of it for its caller to change
    /// Whether the template's method could be a `view fn` depends on the
    /// instance: it returns or stores a copy of part of `self` that holds a
    /// type argument (`self.v` of a `T` field), which another instance's
    /// would share and a `view fn` cannot, or calls a method on such a part
    /// that its parameter's bounds do not require as a `view fn`, which
    /// another instance's argument may have change its object (#432).
    bool ArgumentDecides = false;
    std::vector<std::string> SelfCalls; // `self.m()` of a non-`view fn` m
  };
  std::deque<MethodUse> MethodUses; // stable addresses for CurrentMethodUse
  /// The use being recorded: the method body being checked (null outside).
  MethodUse *CurrentMethodUse = nullptr;

  // -- Function signature table

  /// Describes a known function's type signature.
  struct FunctionSig {
    ast::Type *ReturnType = nullptr;
    std::vector<ast::Type *> ParamTypes;
    /// True for entries not defined by this module: the compiler builtins
    /// registered in run() (print, Str<int>, open, ...) and the qualified
    /// `mod::fn` entries injected by imports.  Such entries are never
    /// re-exported, and a user declaration may never replace one.  Because a
    /// user-declared name never contains the module qualifier, a builtin entry
    /// found under a plain declared name is always a compiler builtin.
    bool IsBuiltin = false;
    /// An entry an import injected (IsBuiltin too): a function of Paykan
    /// code, whose by-value parameters own what they are given, as this
    /// module's do, unless it is Native.
    bool Imported = false;
    /// The parameters' modes: a user function's, or a constructor's
    /// `__init__`'s.
    ast::ParamModes Modes;
    /// A `native fn`, this module's or (as its interface says) an imported
    /// one: its body is C, which keeps nothing it is lent and changes only
    /// what its `edit` arguments name (docs/language/03-functions.md,
    /// "Native Functions").
    bool Native = false;
    /// An `async fn` (the concurrency prototype): ReturnType is the task
    /// of its result.
    bool Async = false;
    /// A `parallel for` body may call it (SemaParSafe.cpp); for an import,
    /// what its module's interface says.
    bool ParSafe = false;
    /// A `lock` block cannot call it: it may wait (it takes a lock, runs a
    /// `parallel for`, awaits a task or blocks on input, itself or through
    /// its calls), or calls what the compiler cannot resolve.
    bool Waits = false;
    /// The parameters' and the result's qualifiers (the prototype).
    std::vector<ast::Qualifier> ParamQuals;
    ast::Qualifier ResultQual;
    /// An instance's function whose result is a result its template wrote
    /// as a type parameter, not with `!` (rule 2 in an instance's body).
    bool ResultWrittenPlain = false;
  };

  /// Maps function names to their signatures.
  StringMap<FunctionSig> FunctionTable;

  /// Register a function signature.
  void declareFunction(std::string_view name, ast::Type *retTy,
                       std::vector<ast::Type *> paramTys,
                       bool isBuiltin = false);

  /// Look up a function signature, or nullptr if unknown.
  const FunctionSig *lookupFunction(std::string_view name) const;

  // -- Inferred results (`fn double(x: int) => x * 2;`,
  // docs/language/03-functions.md, "Expression bodies")
  //
  // A free function written with an expression and no result type is
  // registered with no result type; its body is checked before any other
  // body (inferResults), the result type taken from its expression and
  // written back.  One whose expression uses another such function infers
  // that one first, with the context of a body of its own; one whose
  // expression depends on itself is an error.  An instantiation of a
  // generic one is inferred where it is first used, as its body would be
  // checked at the end (checkPendingInstantiations).  So is a method of an
  // `impl` block, which is called directly (#480): with its type's other
  // bodies, or first where a body calls it.
  enum class Inference : uint8_t { Pending, InProgress, Done, Failed };
  struct PendingInstantiation;
  struct InferredFunction {
    ast::FuncDecl *Decl = nullptr;
    Inference State = Inference::Pending;
    /// An instantiation's: how its body is checked (null otherwise; a
    /// method's is found when it is inferred, inferNow).
    std::shared_ptr<PendingInstantiation> Instance;
    /// A method's: its declaration and its type (null for a function).
    ast::MethodDecl *Method = nullptr;
    ast::Type *Owner = nullptr;
  };
  StringMap<InferredFunction> InferredFunctions;
  std::unordered_map<const ast::MethodDecl *, InferredFunction> InferredMethods;
  /// Set once every free function's signature is registered: inference can
  /// start.
  bool InferenceReady = false;
  /// Check the bodies of the functions in @p fns with an inferred result.
  bool inferResults(const std::vector<ast::FuncDecl *> &fns);
  /// Whether the function named @p name has a result type to use at @p loc:
  /// true unless it is a function with an inferred result whose inference
  /// failed (reported) or depends on itself (reported here).  Infers it
  /// first when it has not been yet.
  bool inferResultOf(const std::string &name, ast::SourceLocation loc);
  /// The same of the method @p md.
  bool inferMethodResult(const ast::MethodDecl *md, ast::SourceLocation loc);
  /// Infer @p fn's result now, its body checked as a body of its own.
  bool inferNow(InferredFunction &fn, ast::SourceLocation loc);
  /// Whether @p fn's body can be checked now: a function's, or a method of
  /// the module's own types, always; a method of an instance once the
  /// instance waits for its bodies (its PendingInstantiation, which this
  /// finds: fn.Instance).
  bool bodyReady(InferredFunction &fn);
  /// Whether @p md's result is still to be inferred: a comparison with it
  /// waits until it is (PendingInferredChecks).
  bool resultPending(const ast::MethodDecl *md) const;
  /// The type of the value the one `return` of @p body returns, for a
  /// function or a lambda written `=> expression`; nullptr after an error
  /// (an expression with no value: @p subject is what its result is, and
  /// @p braces the form to write instead).
  ast::Type *returnedType(ast::CompoundStmt *body, const std::string &subject,
                          const std::string &braces);
  /// The checked function @p node's inferred result type, checked as a
  /// written one is and written back (to the declaration and its
  /// signature); nullptr after an error.
  ast::Type *inferredResultOf(ast::FuncDecl *node);
  /// A method of a class body, which is virtual, written `=> expression`
  /// needs its result type: report one with none (and give it the poison
  /// type, so its uses are not reported again).
  bool rejectInferredMethods(ast::TranslationUnit *tu);
  void reportInferredMethod(const ast::FuncDecl *fn);
  /// Queue the instantiation @p p for its body to be checked (last, or next
  /// when it grows: PendingNext), and record how, for one whose result is
  /// inferred.
  void queueInstantiation(PendingInstantiation p);

  /// The kind of top-level entity being declared, for checkDeclNameAvailable.
  enum class DeclKind { Function, Class, Enum, Trait, Struct };

  /// Top-level declarations — functions, classes and structs (whose
  /// constructors are called by their name), and enums — share one namespace
  /// with the compiler builtins: a name identifies exactly one entity.
  /// Returns true if @p name is free; otherwise emits a diagnostic at @p loc
  /// naming the existing entity (builtin function / builtin class / class /
  /// struct / enum / function) and returns false.
  bool checkDeclNameAvailable(const std::string &name, ast::SourceLocation loc,
                              DeclKind kind);

  /// RAII helper to push/pop a scope.  The scope lives on the heap so that
  /// CurrentScope never points into a stack frame (GCC's -Wdangling-pointer
  /// cannot see that the destructor restores CurrentScope).
  struct ScopeGuard {
    Sema &S;
    std::unique_ptr<Scope> ScopeObj;
    ScopeGuard(Sema &s);
    ~ScopeGuard();
  };

  // -- Internal helpers

  void error(ast::SourceLocation loc, const std::string &msg);
  void warning(ast::SourceLocation loc, const std::string &msg);
  void note(ast::SourceLocation loc, const std::string &msg);

  // Render a method signature for diagnostics, e.g. "Animal.describe() ->
  // int", each part in its form (#552: "Base.put(shared Node) -> void").
  static std::string signatureString(const ast::ClassType *owner,
                                     const std::string &methodName,
                                     ast::Type *retTy, ast::Qualifier retQual,
                                     const std::vector<ast::Type *> &paramTys,
                                     const std::vector<ast::Qualifier> &quals);
  // The signature of @p method, of @p owner, as signatureString renders it.
  static std::string signatureString(const ast::ClassType *owner,
                                     const ast::MethodDecl *method);

  // Type equality.  Resolved types are canonical (ASTContext interns them),
  // so this is pointer identity with a structural fallback.
  static bool typesEqual(ast::Type *a, ast::Type *b);

  // Returns true if a value of type `src` can be assigned to a location of
  // type `dst`.  This includes exact match, int->float promotion, ClassType
  // subtyping, and the optional-type rules (`T` -> `T?`, `S?` -> `T?` when
  // `S` -> `T`, `T?` -> `Obj`; never `T?` -> `T`).
  bool isAssignable(ast::Type *dst, ast::Type *src) const;

  /// The type the two operands of a binary operator, of the different types
  /// @p lhs and @p rhs, are both converted to, or nullptr when they have
  /// none: `float` for `int` with `float`, either way round, the one
  /// promotion between operands (docs/language/02-basics.md, "Sized numeric
  /// types").  Arithmetic, the ordering compares and `==` / `!=` all ask
  /// this one rule.
  ast::Type *promotedOperandType(const ast::Type *lhs,
                                 const ast::Type *rhs) const;

  // Expression-level assignability: isAssignable(dst, srcTy) plus the two
  // optional-type rules that depend on the expression itself, both of which
  // are RECORDED on the AST for the lowering:
  //   * `None` is the absent value of every `T?` and of nothing else
  //     (#394): its resolved type becomes that `T?` (giveNoneType), which
  //     is how the lowering knows the absent value to emit;
  //   * a primitive flowing into an optional primitive slot (`int` ->
  //     `int?`) is marked with the optional so the lowering boxes it.
  // A class that lost its superclass (or a subclass of one) against a class
  // that can have subclasses is not checked: the error that lost it the
  // superclass was reported, and the mismatch counts as a suppressed
  // follow-on (lostSuperclassMismatch, SW-32).
  bool checkAssignable(ast::Type *dst, ast::Type *srcTy, ast::Expr *src);
  /// Whether the tuples in @p dst and @p src (through optionals and nested
  /// tuples) hold their elements in the same forms (#368), the conversion
  /// isAssignable allows aside.
  static bool sameElementForms(const ast::Type *dst, const ast::Type *src);
  /// Whether @p a and @p b are the same type but for their parts' forms
  /// (#368): `(int, shared view Node)` and `(int, Node)`, for a comparison.
  static bool sameShapeOfParts(const ast::Type *a, const ast::Type *b);
  /// Whether @p srcTy, which is not assignable to @p dst, might be had each
  /// class on its class's superclass chain kept its superclass (one lost
  /// it, SuperclassLost): @p dst is a class that can have subclasses, or an
  /// optional of one, and @p srcTy a class, or an optional of one into an
  /// optional.
  bool lostSuperclassMismatch(ast::Type *dst, ast::Type *srcTy) const;

  // An array or tuple literal flowing into a slot whose element types it
  // must take: `[1, 2]` into `[int?]` and `(1, "a")` into `(int?, Str)` box
  // their primitives (Expr::CoercedType), a `None` element takes the slot's
  // `T?` (`(None, 1)` into `(Node?, int)`), and nested literals are adopted
  // recursively (`[("a", 1), ("b", n)]` into `[(Str, int?)]`).  The literal
  // is retyped to hold the destination's types at those positions.  Returns
  // the literal's (possibly new) type; @p srcTy otherwise.
  ast::Type *adoptLiteralElements(ast::Type *dst, ast::Type *srcTy,
                                  ast::Expr *src);

  // If `srcTy` is an optional and `dst` is not (the `T?` -> `T` narrowing
  // that needs a `match`), emit the "cannot use optional ... without
  // unwrapping" error at @p loc and return true; a `None` where no optional
  // is due likewise ("None is not a 'Node'").  Otherwise return false so
  // the caller emits its own generic mismatch diagnostic.
  bool diagnoseOptionalNarrowing(ast::SourceLocation loc, ast::Type *dst,
                                 ast::Type *srcTy);

  // -- `None` (#394; ast::NoneType)
  //
  // `None` has no type of its own: it is the absent value of the optional
  // its context expects.  The expression checker types it with the
  // placeholder ast::NoneType, and the optional slot it reaches gives the
  // literal its type.

  // (The literals visited are NoneLiterals, below with the instantiation
  // frames it records.)
  /// Whether @p e is `None`, or a conditional each of whose branches is:
  /// the expressions typed with the placeholder.
  static bool isNoneValue(const ast::Expr *e);
  /// Give @p e, a `None` or a conditional each of whose branches is one,
  /// the optional type @p optTy.
  static void giveNoneType(ast::Expr *e, ast::Type *optTy);
  /// Whether @p ty is the placeholder or holds it as a part: the type of a
  /// literal with a `None` no slot has typed (`(None, 1)`).  Structural
  /// types only can hold it (a tuple's elements, an array's, an
  /// optional's value, a function type's parts, under any qualifier).  A
  /// type that holds none is remembered (NoneFreeTypes): a tuple of
  /// tuples names each part's one canonical type many times over.
  bool holdsUntypedNone(const ast::Type *ty);
  std::unordered_set<const ast::Type *> NoneFreeTypes;
  /// False (after reporting it) when @p ty, the type of the value a
  /// variable @p name is declared with, holds an untyped `None`: the
  /// declaration must say which optional it is (`x: Node? = None;`).
  bool checkNotUntypedNone(ast::Type *ty, const std::string &name,
                           ast::SourceLocation loc);
  /// Whether `T?` of the value type @p ty is what a `None` beside a value
  /// of it means (`if c then x else None`, `[None, x]`): a reference, a
  /// function value, an enum, a tuple or a struct, a fixed-size array, a
  /// result or a set value (#551), a primitive.
  bool makesOptional(const ast::Type *ty) const;
  /// The error for `None` where a value alone is due (@p what: "call
  /// 'clone' on", "move"): it is no value until a slot types it.
  void errorNoneAlone(ast::SourceLocation loc, const std::string &what);
  /// run's last check: a `None` that no slot typed, in a program with no
  /// other error, is one (`None;`, `f(None)` for an `Obj`), so that the
  /// placeholder never reaches the lowering.
  void reportUntypedNones();

  // Emit the unwrap diagnostic for an operation that is not defined on an
  // optional value (member access, method call, subscript, arithmetic, …).
  void errorOptionalUnwrap(ast::SourceLocation loc, ast::OptionalType *optTy);
  /// Report `x.toString()` on @p ty, a tuple, struct, enum or optional with
  /// no text, @p why being noTextReason's.
  void errorNoToString(ast::SourceLocation loc, ast::Type *ty,
                       const std::string &why);

  // Returns the lowest common ancestor in the class hierarchy of two class
  // types, or nullptr if they share no common ancestor.
  static ast::ClassType *findLowestCommonAncestor(ast::ClassType *a,
                                                  ast::ClassType *b);

  /// What a type resolveType resolves is, the start of its diagnostics
  /// ("field 'n' in class 'L1<int>'", and " element 2" for that type's
  /// tuple element): its pieces are joined only when one is reported, as
  /// an instantiation's name in them can be long (SW-04).  It lives for a
  /// resolveType call: a nested type's points at its parent's, and a piece
  /// views text that outlives the call.
  class TypeContext {
  public:
    // A description whole; implicit, so a call site passes a string.
    TypeContext(std::string text) : Text(std::move(text)) {}
    TypeContext(const char *text) : Text(text) {}
    /// @p pieces, joined.
    TypeContext(std::initializer_list<std::string_view> pieces)
        : TypeContext(nullptr, pieces) {}
    /// @p parent's description, then @p pieces.
    TypeContext(const TypeContext &parent,
                std::initializer_list<std::string_view> pieces)
        : TypeContext(&parent, pieces) {}
    TypeContext(const TypeContext &) = delete;
    TypeContext &operator=(const TypeContext &) = delete;
    std::string str() const;
    /// Whether no type parameter bounded by a trait can stand where the
    /// type is written, or a part of it: a type argument of an `impl`
    /// block's trait (`Named` in `impl Conv<Named> for Box<T>`, a block has
    /// no parameters of its own), a trait's requirement (which is never
    /// generic), a `for` loop's variable (an integer), a conversion's source
    /// type, and an error set's member.
    bool noTypeParam() const { return NoTypeParam; }
    /// Says the type is one noTypeParam() is true of, as it is of its parts.
    void setNoTypeParam() { NoTypeParam = true; }
    /// The function whose signature, bounds or body the type is written
    /// in, as its parts are (null where none is said, as for a field's;
    /// for a lambda's, the function the lambda is in): a trait named as a
    /// type there is told of a type parameter that function can declare
    /// (traitTypeAdvice).
    const ast::FuncDecl *function() const { return Fn; }
    /// Says the type is written in @p fn, as its parts are.
    void setFunction(const ast::FuncDecl *fn) { Fn = fn; }

  private:
    TypeContext(const TypeContext *parent,
                std::initializer_list<std::string_view> pieces);
    static constexpr size_t kMaxPieces = 7;
    const TypeContext *Parent = nullptr;
    std::string Text;
    std::array<std::string_view, kMaxPieces> Pieces{};
    size_t NumPieces = 0;
    bool NoTypeParam = false;
    const ast::FuncDecl *Fn = nullptr;
  };
  /// What a message saying that @p context names trait @p trait, which is
  /// not a type, advises after it: a type parameter bounded by the trait,
  /// by a name the function, block or template it would go in does not
  /// use (`<U is Named>` in `impl Box<T>` or in `fn f<T>`); "" where none
  /// can be declared (TypeContext::noTypeParam), in a method of a class
  /// body or of an `impl ... for` block, and in an `__init__` or a
  /// `__deinit__`.  It changes nothing.
  std::string traitTypeAdvice(const std::string &trait,
                              const TypeContext &context) const;
  /// The `impl` block (the template's, for an instance's copy of one)
  /// whose method or `static fn` @p fn is, as written or as an instance's;
  /// null for a function of no block.  @p decl is set to the declaration
  /// whose type parameters are @p fn's own (a generic member's, for an
  /// instance of it).
  const ast::ImplDecl *blockOfFunction(const ast::FuncDecl *fn,
                                       const ast::FuncDecl *&decl) const;
  /// The function whose body is being checked, also in a lambda written in
  /// it, at any depth: the one that declares a type parameter the code
  /// names, as a lambda has none of its own.  Null outside a function.
  const ast::FuncDecl *enclosingFunction() const;
  // Resolve a declared AST Type* to its canonical equivalent from
  // ASTContext (e.g. a BuiltinType(Int) node -> Ctx.getIntTy(), a
  // ClassType("Str") -> Ctx.getStrTy()).  Returns nullptr and
  // emits an error on failure.
  ast::Type *resolveType(ast::Type *ty, ast::SourceLocation loc,
                         const TypeContext &context);
  /// The kinds of part of a type a qualifier may be written on (#368).
  enum class PartKind {
    TypeArgument, // `List<shared view Node>`
    TupleElement, // `(int, shared view Node)`, `(mutex Node, int)`
    ArrayElement, // `[shared view Node; 4]`, `[shared view Node]`
    FunctionPart, // `(shared view Node) -> shared Node`
    // No part: a whole place's type, a trait requirement's parameter or
    // result, as checkBoundArgument looks at it (checkRequirement).  Its
    // qualifier is its declaration's, which checkQualifierApplies judges.
    Whole,
  };
  /// One part being resolved: its kind, and the qualifier written (or
  /// substituted) on it.
  struct PartFrame {
    PartKind Kind;
    ast::Qualifier Qual;
  };
  /// resolveType of a part of a type (a tuple's element, a type argument,
  /// an array's element, a function type's parameter or result).  Its
  /// qualifier (#368) goes into @p qual, never to the declaration: the
  /// composite holds it (TupleType::ElemQuals and the like), or a type
  /// argument's canonical QualifiedType does.
  ast::Type *resolvePart(ast::Type *ty, ast::SourceLocation loc,
                         const TypeContext &context, PartKind kind,
                         ast::Qualifier &qual) {
    PartFrames.push_back({kind, {}});
    ast::Type *t = resolveType(ty, loc, context);
    qual = PartFrames.back().Qual;
    PartFrames.pop_back();
    return t;
  }
  /// What resolveType was allowed for the annotation it resolves (the
  /// one-shot flags SliceAllowed and InferredLengthAllowed).
  struct TypeFlags {
    bool Inferred;
    bool Slice;
    bool Future = false;
    ast::ParamMode FutureMode = ast::ParamMode::Value;
    bool Borrows = false;
  };
  /// Where the annotation being resolved leaves its qualifier: the part's
  /// frame, or the whole place's (SlotForms).
  ast::Qualifier &typeSlot() {
    if (inTypePart())
      return PartFrames.back().Qual;
    return SlotForms.size() > SlotBase ? SlotForms.back() : UnclaimedForm;
  }
  ast::Type *checkedType(ast::Type *canonical);
  ast::Type *resolveQualifiedAnnotation(ast::QualifiedType *qt,
                                        ast::SourceLocation loc,
                                        const TypeContext &context,
                                        const TypeFlags &flags);
  ast::Type *resolveAtomicAnnotation(ast::AtomicType *at,
                                     ast::SourceLocation loc,
                                     const TypeContext &context,
                                     const TypeFlags &flags);
  ast::Type *resolveClassNameAnnotation(ast::ClassType *ct,
                                        ast::SourceLocation loc,
                                        const TypeContext &context,
                                        const TypeFlags &flags);
  ast::Type *resolveSliceAnnotation(ast::ArrayType *at, ast::SourceLocation loc,
                                    const TypeContext &context,
                                    const TypeFlags &flags);
  ast::Type *resolveFixedArrayAnnotation(ast::FixedArrayType *ft,
                                         ast::SourceLocation loc,
                                         const TypeContext &context,
                                         const TypeFlags &flags);
  ast::Type *resolveGenericAnnotation(ast::GenericType *gt,
                                      ast::SourceLocation loc,
                                      const TypeContext &context,
                                      const TypeFlags &flags);
  ast::Type *resolveOptionalAnnotation(ast::OptionalType *ot,
                                       ast::SourceLocation loc,
                                       const TypeContext &context);
  ast::Type *resolveFunctionAnnotation(ast::FunctionType *fnt,
                                       ast::SourceLocation loc,
                                       const TypeContext &context);
  ast::Type *resolveTupleAnnotation(ast::TupleType *tt, ast::SourceLocation loc,
                                    const TypeContext &context,
                                    const TypeFlags &flags);
  /// A type argument, resolved: its qualifier (#368) on it, as the
  /// canonical QualifiedType a template's substitution holds.
  ast::Type *resolveTypeArgument(ast::Type *ty, ast::SourceLocation loc,
                                 const TypeContext &context) {
    ast::Qualifier q;
    ast::Type *t = resolvePart(ty, loc, context, PartKind::TypeArgument, q);
    return t ? Ctx.getQualifiedType(q, t) : nullptr;
  }
  /// The parts being resolved, innermost last.  Those below PartBase are an
  /// annotation's that a template's instantiation interrupted: at PartBase,
  /// an annotation is a whole place's, whose qualifier is the place's
  /// (SlotForms, above SlotBase).  A deque: resolveType holds a reference to
  /// the innermost frame while it resolves parts of its own.
  std::deque<PartFrame> PartFrames;
  size_t PartBase = 0;
  size_t SlotBase = 0;
  bool inTypePart() const { return PartFrames.size() > PartBase; }
  /// Whether qualifier @p q may be written on a part of @p kind; else
  /// reports why at @p loc.
  bool checkPartQualifier(ast::Qualifier q, PartKind kind,
                          ast::SourceLocation loc);
  /// Why qualifier @p q may not be written on a part of @p kind; empty when
  /// it may (checkPartQualifier, and an imported module's types).
  static std::string partQualifierRefusal(ast::Qualifier q, PartKind kind);
  /// Why a future may not own @p inner, written with qualifier @p q: a
  /// future owns its value, so neither a form other places share nor a cell
  /// every thread holds; empty when it may (resolveTaskAnnotation, and an
  /// imported module's types).
  static std::string futureValueRefusal(ast::Qualifier q, ast::Type *inner);
  /// The qualifier a template's written @p outer (on `T`) and @p inner (T's
  /// argument's) join to (#368, docs/design/concurrency.md "Generics and
  /// Copyable"), into @p out; false when they join to none.
  static bool joinQualifiers(ast::Qualifier outer, ast::Qualifier inner,
                             ast::Qualifier &out);
  // resolveType for what holds a value (a variable, a parameter, a field):
  // `void` has none, so it is reported (`<context> cannot have type
  // 'void'`) and nullptr returned.
  ast::Type *resolveValueType(ast::Type *ty, ast::SourceLocation loc,
                              const TypeContext &context);
  /// resolveType of a whole place's annotation: a variable's, a field's, a
  /// parameter's, a result's or a match arm's.
  SlotType resolveSlot(ast::Type *ty, ast::SourceLocation loc,
                       const TypeContext &context);
  /// resolveValueType of a whole place's annotation, as resolveSlot.
  SlotType resolveValueSlot(ast::Type *ty, ast::SourceLocation loc,
                            const TypeContext &context);
  /// The tuple, optional and function types resolveType has made, each
  /// checked whole, whatever the context: given again (a type argument put
  /// into a template, a signature written back), one is itself at once,
  /// without walking its elements again; an argument nested N deep has
  /// 3^N of them, and was walked once per level (SW-04).
  std::unordered_set<const ast::Type *> ResolvedTypes;
  // False (after reporting it) when @p ty, the type of the value a variable
  // @p name is declared with, is `void`: the expression produces none.
  bool checkNotVoidValue(ast::Type *ty, const std::string &name,
                         ast::SourceLocation loc);

  // -- Arrays (docs/language/09-arrays.md)
  //
  // A fixed-size array `[T; n]` is a value, of scalars, enums, references,
  // values or other such arrays; a slice `[T]` is a `view` or `edit`
  // parameter's type only.

  /// Set around the resolveType of a `view` or `edit` parameter's type:
  /// only there is `[T]` (a slice) a type.
  bool SliceAllowed = false;
  /// Set around the resolveType of a parameter's type and a local's
  /// annotation: only there may an array, a slice or a tuple have a `view`
  /// or `edit` element (docs/language/09-arrays.md, "Borrowed elements"),
  /// at any depth of arrays and tuples.
  bool BorrowsAllowed = false;
  /// The rules of an element's @p mode on its resolved type @p ty, written
  /// @p written (its qualifier): where the annotation being resolved, whose
  /// flags are @p flags, allows one; no qualifier; no cell.  @p what names
  /// the element, @p whole the type it is part of.
  bool checkElementMode(ast::ParamMode mode, ast::Type *ty,
                        const ast::Type *written, ast::Qualifier q,
                        const TypeFlags &flags, const std::string &what,
                        ast::Type *whole, const TypeContext &context,
                        ast::SourceLocation loc);
  /// Set around the resolveType of a local's annotation, a parameter's type
  /// and a result's (allowFuture): only there is `future T` a type.
  /// FutureMode is the parameter's mode: a future is taken by value.
  bool FutureAllowed = false;
  ast::ParamMode FutureMode = ast::ParamMode::Value;
  void allowFuture(ast::ParamMode mode = ast::ParamMode::Value) {
    FutureAllowed = true;
    FutureMode = mode;
  }
  /// `future T` (docs/language/19-concurrency.md): a task's handle, which
  /// owns its T, written where flags.Future allows it.
  ast::Type *resolveTaskAnnotation(ast::TaskType *tt, ast::SourceLocation loc,
                                   const TypeContext &context,
                                   const TypeFlags &flags);
  /// Set around the resolveType of a variable declaration's annotation when
  /// it has an initializer: only there can a length be `_` (inferred).
  bool InferredLengthAllowed = false;
  /// The most elements a fixed-size array holds, counted across its rows
  /// (`[[int; 3]; 2]` holds 6).
  static constexpr int64_t kMaxFixedArrayElements = 16384;
  /// The bytes @p ty takes inline in a fixed-size array; -1 when it cannot
  /// be an element (yet) or holds over kMaxFixedArrayElements elements.
  static int64_t fixedElementBytes(const ast::Type *ty);
  /// True when a length of the fixed-size array @p ty is `_`.
  static bool hasInferredLength(const ast::Type *ty);
  /// @p ty with each `_` length replaced by @p from's at the same depth;
  /// nullptr when @p from has no fixed-size array there.
  ast::Type *fillLengths(ast::Type *ty, ast::Type *from);
  /// Reports that @p from, at @p loc, gives the `_` lengths of @p ty none.
  void errorNoLengths(ast::SourceLocation loc, ast::Type *ty, ast::Type *from);
  /// Why @p arg cannot be passed for the slice @p param, appended to the
  /// argument's error ("" when @p param is not a slice).
  static std::string sliceArgNote(const ast::Type *param, const ast::Type *arg);
  /// Report the slice @p ty as a value, @p where; returns false.
  bool errorSliceHere(ast::SourceLocation loc, ast::Type *ty,
                      const std::string &where);
  /// False (after reporting it) when a type argument of @p name can hold no
  /// value of its own: a slice or `void` (none).
  bool checkTypeArgs(const std::string &name,
                     const std::vector<ast::Type *> &args,
                     ast::SourceLocation loc);
  /// checkTypeArgs of @p arg, type argument @p i (from 0) of @p name.
  bool checkTypeArg(const std::string &name, size_t i, ast::Type *arg,
                    ast::SourceLocation loc);
  /// The `let` local the place @p e is part of (its value): an element of a
  /// fixed-size array, a field of a struct, or a chain of those; "" when it
  /// is not one.
  std::string letValueRoot(const ast::Expr *e);
  /// The tuple element, if any, that holds the struct whose field @p e is
  /// (through any structs in between): part of a tuple, so immutable.  An
  /// `edit` element holds none: it names a place of its own.
  const ast::TupleIndexExpr *tupleElementHolding(const ast::Expr *e);
  /// Whether @p ti is a tuple's `edit` element (`t.0` of a `(edit int,
  /// Str)`): a place, the one it names.
  static bool isEditElement(const ast::TupleIndexExpr *ti);
  /// What holds @p place when it is an `edit` element (`es[i]`, `t.0`):
  /// the array, the slice or the tuple; null for any other place.
  static const ast::Expr *editElementHolder(const ast::Expr *place);

  // -- Private members (docs/design/visibility.md; SemaVisibility.cpp)

  /// The class or struct whose `static fn` body is being checked (its
  /// private members are reachable there), or nullptr.
  ast::Type *CurrentStaticOwner = nullptr;
  /// Set while a default `__init__` is declared: its parameters repeat the
  /// fields, whose types were checked already.
  bool DeclaringDefaultInit = false;
  /// The class, from @p ct up, that declares field @p name, or nullptr.
  static ast::ClassType *fieldOwner(ast::ClassType *ct,
                                    const std::string &name);
  /// The class, from @p ct up, that declares or overrides method @p name,
  /// or nullptr.
  static ast::ClassType *declaringClass(ast::ClassType *ct,
                                        const std::string &name);
  /// A use of member @p member of @p owner at @p loc: fine unless the name
  /// is private and the use is outside the owner's methods (reported).
  bool checkMemberAccess(ast::Type *owner, const std::string &member,
                         ast::SourceLocation loc);
  /// A call or function value `C::__m`: checkMemberAccess for the static
  /// method of class or struct `C`, when @p qualified has that form.
  bool checkStaticMemberUse(const std::string &qualified,
                            ast::SourceLocation loc);
  /// The private type @p ty names, anywhere in it, or "": none of
  /// SurfaceSkip, and none another module's written as it is (`m::_T`,
  /// refused where it resolves).
  std::string privateTypeIn(ast::Type *ty);
  /// A public declaration's type must not name a private type: @p what
  /// ("'f' is public but its result"), @p fix ("function"), reported.
  bool checkPublicSurface(const std::string &what, const std::string &fix,
                          ast::Type *ty, ast::SourceLocation loc);
  /// The names privateTypeIn passes over: a template's type parameters,
  /// which are no types of the module whatever their names, or the private
  /// types an instance's arguments hold, which are whoever's made it.
  StringSet SurfaceSkip;
  /// checkPublicSurface of what a template's public members are written
  /// with, once, for each of the module's own templates (#544): a generic
  /// function's parameters and result, a class's or struct's public fields
  /// and methods, and the members of their blocks (checkMethodTemplate
  /// checks a generic method's).  An instance's are the template's.
  bool checkTemplateSurfaces(ast::TranslationUnit *node);
  /// checkPublicSurface of @p ty, the result an instance's body gave a
  /// public member of a template: the private types the instance's
  /// arguments hold are whoever's made it.  Reported for one instance of
  /// each template (by @p name without its type arguments); the others fail
  /// quietly.
  bool checkInferredSurface(const std::string &name, const std::string &what,
                            const std::string &fix, ast::Type *ty,
                            ast::SourceLocation loc);
  /// The templates checkInferredSurface reported.
  StringSet InferredSurfaceReported;
  /// `m::_name` written in an importer: reported as private to its
  /// module, true; false when @p name is not of that form.  In another
  /// module's template (CurrentOrigin), `m` is a qualifier of that
  /// module's file (ModuleTemplates::Qualifiers).
  bool reportPrivateImport(const std::string &name, ast::SourceLocation loc);
  /// `Point::nope(1)`, called as @p callee: when what it is a member of is
  /// a type, reported as a function that type does not have
  /// (`'Point' has no static function 'nope'`), true; false otherwise.
  bool reportNoStatic(const std::string &callee, ast::SourceLocation loc);
  /// Whether @p name, written in another module's template (CurrentOrigin),
  /// would name a declaration of this file's own, or one of its imports'
  /// through a qualifier of this file's, where the template's module
  /// declares no such name (exportTemplates spelled every name it has
  /// otherwise): such a name names nothing in the template, as in the
  /// module (#437).  A type parameter's never does.
  bool hiddenFromTemplate(std::string_view name) const;
  /// The names this file's own top-level declarations are written by.
  StringSet OwnDeclNames;
  /// Whether code here may construct (@p verb "constructed"), or extend
  /// through `__super__` ("extended"), the type @p typeName whose
  /// initializer is @p init: always, unless the initializer is `___init__`
  /// and the type is another module's, outside that module's own templates.
  /// Reports it otherwise, naming the type as @p written.
  bool checkConstructible(const std::string &typeName,
                          const std::string &written,
                          const ast::MethodDecl *init, const char *verb,
                          ast::SourceLocation loc);
  /// Whether a declaration's name is its module's own (`_f`, `_T`,
  /// `_T::f`): the first segment is private to the module.
  bool isModuleOwnName(const std::string &name) const;
  /// Whether the function @p name is public: not its module's own, and a
  /// type's static function not private by its own name (`P::_f`,
  /// `P::__f`), as a method is not (#555).
  bool isPublicFunction(const std::string &name) const;
  /// The canonical name of the module that declares @p ty (for an
  /// instantiation, its template's), "" for this module's own or a builtin.
  std::string moduleOf(ast::Type *ty);
  /// The canonical name of the module whose code is being checked, "" for
  /// this module's own.
  std::string currentModule() const;
  /// `__` on a free function or a type, which only a member can have:
  /// reported, false.
  bool rejectTopLevelTypePrivate(ast::TranslationUnit *tu);
  /// False (after reporting it) when @p index is a constant out of
  /// @p fixed's bounds.
  bool checkFixedIndex(ast::FixedArrayType *fixed, const ast::Expr *index);
  /// `[v; n]` (n > 1) of elements of type @p elemTy: a Copyable `v` is
  /// evaluated once and copied, and any other is evaluated for each element
  /// (marked on @p node), so it is no place to copy from and moves nothing:
  /// a variable it moved is one in MovedVars that @p before did not have.
  /// Borrowed elements (@p elemMode) name `v` where it is: `view` ones
  /// each view it, and an `edit` place is named once.
  bool checkRepeatValue(ast::ArrayLiteralExpr *node, ast::Type *elemTy,
                        const MovedMap &before,
                        ast::ParamMode elemMode = ast::ParamMode::Value);
  /// Whether `[v; n]` @p node is one whose `v`, a place, checkRepeatValue
  /// reports rather than the copy rule (it is copied into no element).
  bool repeatsAPlace(const ast::ArrayLiteralExpr *node, ast::Type *elemTy);

  // -- Poisoned binders (#89)
  //
  // A binder whose declaration failed (a bad initializer, an unresolvable type
  // annotation, a failed destructuring, a match arm whose type is in error) is
  // still bound -- to ASTContext::getPoisonTy() -- so that its uses are not
  // reported as "use of undeclared variable".  A use of a poisoned name yields
  // no type and counts a suppressed follow-on (see SuppressedFollowOns), so
  // every enclosing check stays quiet: only the original error is reported.
  // A later valid assignment re-binds the name with the value's type.

  /// Bind @p name in @p scope to the poison type (replacing any binding there).
  /// Only called after the failure was reported.
  void declarePoisoned(Scope *scope, std::string_view name);

  /// Number of poisoned binders; a successful run must have none (run()
  /// guards that no poison type escapes Sema).
  unsigned PoisonedBindings = 0;

  /// True if @p name is a type name or the reserved `Stdin`, which no
  /// variable may be bound to.
  bool isTypeNameForVariable(const std::string &name) const;
  /// True if @p name is a function of the module whose code is checked (a
  /// generic one or a `native fn` included): this module's, or in another
  /// module's template that module's.  No variable may be bound to it, so a
  /// call by the name always means the function.
  bool isFunctionNameForVariable(const std::string &name) const;
  /// True (counting a suppressed follow-on) if @p name is such a function's
  /// and the binding of it in scope is poisoned: the assignment that bound
  /// it was reported (whether or not its value had an error of its own),
  /// and a later assignment or destructuring target binding it again is
  /// that error's follow-on (it is reported once).
  bool rebindsPoisonedFunctionName(const std::string &name);
  /// This module's top-level functions, generic and `native` ones included,
  /// by name: known before any signature is checked, so a method's
  /// parameter is checked against them too.
  StringSet ModuleFunctionNames;

  /// The guard every binder applies to the name it binds (#126): an inferred
  /// or typed declaration, a destructuring target, a function or method
  /// parameter, a lambda's, a `for` loop's variable, a match binding, and a
  /// field.  Reports, at @p loc, a name that cannot be a variable (see
  /// isTypeNameForVariable and isFunctionNameForVariable) as what it cannot
  /// be used as, @p what ("a parameter name"), and returns false.  @p binds
  /// is false for a name no code of the program reads as a variable (a
  /// native function's parameter, a field, a default `__init__`'s
  /// parameter): it is not refused for a function's name.
  bool checkBinderName(const std::string &name, ast::SourceLocation loc,
                       bool binds = true, std::string_view what = "a variable");
  /// In a method's own body (not a lambda's in it, which is a function of
  /// its own), `self` names what the method was called on, and the rules on
  /// `self` (an `__init__`'s field assignments, a `view fn`'s read-only
  /// `self`) and the lowering take it so: a declaration, a destructuring
  /// target, a `for` loop's variable or a match binding named `self` there
  /// is reported at @p loc, and false returned.
  bool checkNotSelf(const std::string &name, ast::SourceLocation loc);
  /// Reports a parameter of @p fn named like an earlier one, as a
  /// duplicate in @p what ("function 'f'") at it, and returns false.
  bool checkDistinctParams(const ast::FuncDecl *fn, const std::string &what);

  /// Declares a match arm's binding, of type @p bindTy, in the arm's scope:
  /// checkBinderName, and its kind: `n: view T` is a `view` local, `n:
  /// edit T` the storage of @p subject, which must be a place.  The
  /// binding holds the subject's form (#368), which a qualifier @p written
  /// on the arm must be.  A rejected binding is bound poisoned.
  bool bindArmName(ast::MatchArm *arm, const ast::Expr *subject,
                   ast::Type *bindTy, ast::Qualifier written = {});
  /// Whether a qualifier @p written on a type arm of type @p bindTy is the
  /// form of @p subject (#368), `view` included, else an error at @p loc
  /// that @p who ("'n' binds", "the arm matches") part of the subject.
  bool checkArmForm(const ast::Expr *subject, ast::Type *bindTy,
                    ast::Qualifier written, const std::string &who,
                    ast::SourceLocation loc);

  // Check that a variable is declared. Returns its type,
  // or nullptr (with error emitted) on failure.  A poisoned variable yields
  // nullptr without an error (a suppressed follow-on).
  ast::Type *checkIdentLive(std::string_view name, ast::SourceLocation loc);

  // -- Expression type-checker
  //
  // A separate ExprVisitor that walks expression trees and returns the
  // resolved Type* (nullptr on error).  It has access to Sema's symbol table,
  // ASTContext, and diagnostic helpers through a back-reference.
  //
  class ExprChecker : public ast::ExprVisitor<ExprChecker, ast::Type *> {
    Sema &S;

  public:
    explicit ExprChecker(Sema &sema) : S(sema) {}

    /// Dispatch to the visitXxx overloads and record the resulting type on
    /// the node (Expr::ResolvedType).  Every expression therefore carries its
    /// static type after Sema; the lowering relies on this for identifiers and
    /// literals too, e.g. to tell a `T?`-typed operand from a `T` one.
    ///
    /// A chain's links below @p e are typed first, innermost out
    /// (typeChainBelow), so that typing a chain of any length recurses no
    /// deeper than a few links: each link's visitor finds the type of the
    /// operand it visits first (ast::chainOperand) already there.
    ast::Type *visit(ast::Expr *e) {
      if (!ChainTypes.empty()) {
        auto typed = ChainTypes.find(e);
        if (typed != ChainTypes.end()) {
          ast::Type *ty = typed->second;
          ChainTypes.erase(typed);
          return ty;
        }
      }
      typeChainBelow(e);
      ast::Type *ty = ast::ExprVisitor<ExprChecker, ast::Type *>::visit(e);
      assert(!ChainTypes.count(ast::chainOperand(e)) &&
             "a chain link's visitor visits its operand");
      // In a `try`'s operand, a call or an `await` of a result is covered:
      // its value is the success (docs/language/20-errors.md).
      if (ty && S.inInstanceCode() && ast::isa<ast::MethodCallExpr>(e))
        ty = S.throughBound(e, ty);
      if (ty && !S.TryStack.empty())
        ty = S.coverResult(e, ty);
      if (ty) {
        e->setResolvedType(ty);
        S.noteMovedFrom(e);
        // A literal's borrowed elements name each place once where one
        // writes it (docs/language/09-arrays.md, "Borrowed elements").
        if ((ast::isa<ast::ArrayLiteralExpr>(e) ||
             ast::isa<ast::TupleLiteralExpr>(e)) &&
            ast::holdsBorrow(ty))
          S.checkElementsNameOnce(e);
      }
      return ty;
    }

    /// When @p e is a link of a chain whose operand is a link too: visit
    /// the links below @p e, innermost first, each as its operand's visitor
    /// would, and keep their types (null for an error, reported) in
    /// ChainTypes for the visit that comes to each.  The links' visitors
    /// take their operand before anything else, so this is the order they
    /// are visited in anyway.
    void typeChainBelow(ast::Expr *e);
    /// The types of the links typeChainBelow visited and nothing has taken
    /// yet.
    std::unordered_map<const ast::Expr *, ast::Type *> ChainTypes;

    /// visit(@p e) where the value flows into a slot of type @p expected
    /// (nullptr: unknown).  An array or tuple literal uses it: its
    /// elements are visited against the slot's element types, and an array
    /// literal whose elements disagree (`[("a", 1), ("b", n)]` with `n:
    /// int?`) takes the slot's element type when every element fits it.  A
    /// numeric literal (`5`, `-5`, `1.5`) flowing into a slot of a sized
    /// numeric type takes that type when it fits it
    /// (docs/design/sized-types.md).  A generic enum's variant written
    /// without type arguments takes the slot's (`Maybe::Nothing` into a
    /// `Maybe<int>`), in a conditional expression's arms too.
    ast::Type *visitExpecting(ast::Expr *e, ast::Type *expected,
                              bool soft = false) {
      // A `try` passes a call into a result-typed slot as it is.
      if (expected || !S.TryStack.empty())
        S.noteExpectation(e, expected);
      return visitInto(e, expected, soft);
    }
    /// visitExpecting's typing of @p e by @p expected, without the note a
    /// `try` or a lambda takes of the slot: a conditional expression's arm,
    /// which a `try` around the conditional covers, takes the slot's type,
    /// or the other arm's, this way.
    ast::Type *visitInto(ast::Expr *e, ast::Type *expected, bool soft = false) {
      // A literal flowing into a cell makes a new one holding it, so it
      // takes the contents' type (#434), as a declaration's initializer
      // does: `[0; 4]` into an `[atomic u8; 4]` is a `[u8; 4]`.
      if (ast::isa<ast::ArrayLiteralExpr>(e) || isNumericLiteral(e))
        expected = S.cellContents(expected);
      S.SoftExpectation =
          soft && expected &&
          (ast::isa<ast::ArrayLiteralExpr>(e) ||
           ast::isa<ast::TupleLiteralExpr>(e) || ast::isa<ast::TernaryExpr>(e));
      if (expected && (ast::isa<ast::ArrayLiteralExpr>(e) ||
                       ast::isa<ast::TupleLiteralExpr>(e)))
        S.LiteralExpectation = expected;
      else if (ast::isa<ast::EnumValueExpr>(e) || ast::isa<ast::CallExpr>(e) ||
               ast::isa<ast::TernaryExpr>(e))
        S.VariantExpectation = expected;
      else if (expected && ast::isa<ast::MethodCallExpr>(e))
        S.MethodExpectations[e] = expected; // by node: see there
      else if (ast::Type *sized = sizedLiteralTarget(e, expected))
        S.LiteralExpectation = sized;
      return visit(e);
    }

    /// Whether @p e is an integer or float literal, the negation of one, or
    /// the complement of an integer literal (`~0x0F`).
    static bool isNumericLiteral(const ast::Expr *e);
    /// The sized numeric type a literal @p e flowing into a slot of type
    /// @p expected (or a `T?` of it) takes, nullptr when @p expected is not
    /// one or @p e is not a numeric literal.  `int` and `float` slots leave
    /// a literal its own type, but for a `float` one an integer literal
    /// above INT64_MAX takes, and only an unsigned slot gives the
    /// complement of a literal a type (docs/design/bitwise.md).
    static ast::Type *sizedLiteralTarget(const ast::Expr *e,
                                         ast::Type *expected);
    /// The type of the literal @p node flowing into the sized type
    /// @p target: @p target when its value fits it, else an error (`the
    /// literal 256 does not fit in 'u8' (0 to 255)`).  An integer literal's
    /// value is a sign and a @p magnitude up to 2^64-1, a float literal's
    /// @p floatValue.
    ast::Type *checkSizedLiteral(ast::Expr *node, ast::Type *target,
                                 bool isInteger, bool negative,
                                 uint64_t magnitude, double floatValue);
    /// `x << n` and `x >> n` (visitBinaryExpr's): the value typed first,
    /// on its own, a literal count as an `unsigned` when the value is
    /// unsigned; both unsigned, of any widths; the value's type.  A literal
    /// count at or above the width is a warning (docs/design/bitwise.md).
    ast::Type *visitShift(ast::BinaryExpr *node);
    /// A method call, checked: visitMethodCallExpr's work but for the
    /// type arguments no method took.
    ast::Type *checkMethodCall(ast::MethodCallExpr *node);
    /// visitCallExpr's work before it types the arguments of @p node: a
    /// call this settles (a variant's, a call through a function value, or
    /// an error, null) is its type; std::nullopt is a call whose arguments
    /// are typed next, against @p expectedArgs (empty: none known), and
    /// @p inferred is whether its type arguments are inferred from them.
    /// visitCallExpr recurses a level per call nested in an argument, and
    /// this work, and checkCallAfterArgs', is not in its frame: neither is
    /// inlined there.
    [[gnu::noinline]] std::optional<ast::Type *>
    checkCallBeforeArgs(ast::CallExpr *node, ast::Type *expected,
                        std::vector<ast::Type *> &expectedArgs, bool &inferred);
    /// visitCallExpr's work once it has typed the arguments of @p node,
    /// @p argTypes (null for an error, reported): the call checked, its
    /// type; a generic one's instance made (@p inferred), after
    /// @p expected, the type its value flows into.
    [[gnu::noinline]] ast::Type *
    checkCallAfterArgs(ast::CallExpr *node, ast::Type *expected,
                       std::vector<ast::Type *> &argTypes, bool inferred);
    /// visit(@p operand) of a binary operator whose other operand has type
    /// @p otherTy: a numeric literal takes the other operand's sized type,
    /// and a generic enum's variant its type arguments (`m ==
    /// Maybe::Nothing`).
    ast::Type *visitOperand(ast::Expr *operand, ast::Type *otherTy) {
      if (otherTy &&
          (isNumericLiteral(operand) || ast::isa<ast::EnumValueExpr>(operand) ||
           ast::isa<ast::CallExpr>(operand) ||
           ast::isa<ast::MethodCallExpr>(operand) ||
           ast::isa<ast::TernaryExpr>(operand)))
        return visitExpecting(operand, otherTy);
      return visit(operand);
    }
    /// How much an operand of `==` or `!=`, or an arm of a conditional
    /// expression, needs the type of the other operand or arm: a generic
    /// enum's variant, or a call of a generic function, written without
    /// type arguments takes them from it, and a literal its element types
    /// or its sized number type.
    enum class OtherSide {
      NotNeeded, ///< typed on its own
      Helps,     ///< `Maybe::Just(n)`: may infer them from its fields; a
                 ///< literal: has a type of its own (`5`, `(1, s)`)
      Needed,    ///< `Maybe::Nothing`, `Result::Ok(1)`, `none()`: cannot
                 ///< infer them all from its fields or arguments
    };
    /// What @p e needs (a conditional, what the less needy of its arms
    /// does).  Of two sides, the one that needs the other less is typed
    /// first and gives its type to the other, so `Maybe::Nothing == m`,
    /// `if c then Maybe::Nothing else Maybe::Just(n)` and `Maybe::Just(1)
    /// == none()` work as their mirrors do; of two that need it as much,
    /// the first.
    OtherSide needsOtherSide(const ast::Expr *e) const;

    /// A literal flowing into a fixed-size array slot: exactly its length
    /// of elements, each of its element type, or with a @p soft expectation
    /// of the join of it and the elements' types.
    ast::Type *checkFixedArrayLiteral(ast::ArrayLiteralExpr *node,
                                      ast::FixedArrayType *fixed,
                                      bool soft = false);
    /// `E::V(a, b)`: variant @p variant of @p enumTy made with its fields,
    /// the arguments, as a struct's constructor takes them; the enum.
    /// @p argTypes: the arguments' types when they were visited already.
    ast::Type *
    checkVariantCall(ast::CallExpr *node, ast::EnumType *enumTy,
                     const std::string &variant,
                     const std::vector<ast::Type *> *argTypes = nullptr);
    /// The instantiation of the generic enum @p tmplName that @p node,
    /// its variant @p variant, makes: by the written type arguments
    /// (@p typeArgAnns, `Maybe<int>::Nothing`), else by the type the value
    /// flows into (@p expected, an instantiation of the template), else,
    /// for a call (@p argTypes non-null), by those inferred from its
    /// arguments (`Maybe::Just(1)`), which it visits into @p argTypes.
    /// nullptr after reporting an error.
    ast::EnumType *genericVariantEnum(
        ast::Expr *node, const std::string &tmplName,
        const std::string &variant, const std::vector<ast::Type *> &typeArgAnns,
        ast::Type *expected, std::optional<std::vector<ast::Type *>> *argTypes);
    /// The type of @p node, a read of a cell field of type @p at (a class's
    /// or a struct's) or of a tuple's cell element: @p at itself where the
    /// cell is wanted -- which the node is marked for -- and otherwise the
    /// number in it, read atomically.  (Sema.cpp's own.)
    template <typename Node>
    ast::Type *cellField(Node *node, ast::AtomicType *at);
#define EXPR_VISIT(Kind, Name, Cast) ast::Type *visit##Name(ast::Cast *node);
    PAYKAN_EXPR_NODES(EXPR_VISIT)
#undef EXPR_VISIT
  };

  ExprChecker EC{*this};

  // Visit an expression and return its resolved type (nullptr on error).
  ast::Type *resolveExprType(ast::Expr *expr);
  // The same for a value flowing into a slot of type @p expected (see
  // ExprChecker::visitExpecting).
  ast::Type *resolveExprType(ast::Expr *expr, ast::Type *expected);

  /// The slot type the array / tuple literal about to be visited flows into
  /// (set by visitExpecting, taken by the literal's visitor).
  ast::Type *LiteralExpectation = nullptr;
  /// With none, the array or tuple literal about to be visited takes its
  /// elements' modes from this type: a generic parameter's, as written
  /// (`xs: view [view T]` makes `count([a, b])` view `a` and `b`).
  const ast::Type *LiteralModes = nullptr;
  /// The element modes and the element LiteralModes of @p modes, an array,
  /// a slice or a tuple type (element @p i's): Value and null for any other.
  static ast::ParamMode literalElementMode(const ast::Type *modes,
                                           size_t i = 0);
  static const ast::Type *literalElementModes(const ast::Type *modes,
                                              size_t i = 0);
  /// Parameter @p i of the generic function or class @p callee (its
  /// `__init__`'s), as written, when it has borrowed elements: the
  /// LiteralModes of an argument literal.
  const ast::Type *templateParamModes(const std::string &callee,
                                      size_t i) const;
  /// Set with the expectation of the array literal, tuple literal or
  /// conditional about to be visited when it is soft: a conditional's other
  /// arm's type, not a slot's.  An array literal's element that does not
  /// convert into it widens the array to their join (#538).
  bool SoftExpectation = false;

  /// The places (file, line, column) of the literal shift counts warned
  /// about (ExprChecker::visitShift): once each, though several
  /// instantiations of a generic body reach one.
  std::set<std::tuple<std::string, size_t, size_t>> WarnedShiftCounts;

  // Value-mode match checking (primitive / Str subject with literal arms).
  bool checkValueMatch(ast::MatchStmt *node, ast::Type *subjectTy);

  // Enum-mode match checking: each non-wildcard arm names a bare variant of the
  // subject enum (parsed as a type-name arm).  No bindings are allowed.
  bool checkEnumMatch(ast::MatchStmt *node, ast::EnumType *subjectTy);

  // Optional-mode match checking: the subject is `T?`.  A type arm naming `T`
  // itself matches every non-None value (and binds it as `T`); a type arm
  // naming a strict subclass of `T` tests the present value's class as in
  // class mode; a `None` literal arm or `_` covers the absent case.
  bool checkOptionalMatch(ast::MatchStmt *node, ast::OptionalType *subjectTy);

  // -- Import resolution

  /// The directory of the file currently being analyzed.
  std::string ProjectRoot;

  /// The frontend imported modules are parsed with ("" = the default).
  std::string FrontendName;

  /// Canonical names of the modules currently being imported (for cycle
  /// detection).
  StringSet *ImportStack = nullptr;

  /// How deep the import being followed is: the imports, from the main
  /// file's down, whose modules are being located or loaded, shared like
  /// ImportStack by every Sema of one compilation.  Each module built from
  /// source on the way is analysed by a nested Sema on the native stack,
  /// and each cache entry's dependency is located in a nested call, so a
  /// chain deeper than kMaxImportDepth is an error (docs/grammar.md
  /// section 9), whether its modules come from source or from module files.
  unsigned *ImportDepth = nullptr;
  static constexpr unsigned kMaxImportDepth = 256;
  /// One more import followed (ImportDepth), for as long as it lives.
  class ImportLevel {
  public:
    explicit ImportLevel(unsigned *depth) : Depth(depth) {
      if (Depth)
        ++*Depth;
    }
    ~ImportLevel() {
      if (Depth)
        --*Depth;
    }
    ImportLevel(const ImportLevel &) = delete;
    ImportLevel &operator=(const ImportLevel &) = delete;

  private:
    unsigned *Depth;
  };
  /// Whether the import of @p canonical, the ImportLevel just entered, is
  /// nested deeper than kMaxImportDepth; reported at @p loc when it is.
  bool importTooDeep(const std::string &canonical, ast::SourceLocation loc);

  /// Canonical names (ModuleName.h) of the modules that failed to load in
  /// this compilation -- not found, not a source file, or with errors of
  /// their own.  Shared, like ImportStack, by every Sema of one compilation,
  /// so each failure is reported once however many import paths reach the
  /// module; a later import of it adds only a note (#132).
  StringSet *FailedModules = nullptr;

  /// Imports of modules in FailedModules: they fail this module without an
  /// error of its own (see SemaContext::ImportsFailedModule).
  unsigned RepeatedImportFailures = 0;

  /// Accumulated SemaContexts for each module built from source by this
  /// Sema, keyed by canonical name. Built by processImport; moved into the
  /// SemaContext returned by run().
  StringMap<std::shared_ptr<SemaContext>> AccumulatedImportContexts;

  /// Defining module (canonical name, ModuleName.h) of every class/enum this
  /// Sema has reconstructed from an import, or instantiated from another
  /// module's template, keyed by canonical type name: a type of a module
  /// is named by it (`$lib::tree::Node`, canonicalTypeName), so a type
  /// reached through several imports is one type, and two modules' types
  /// of one short name are two.
  StringMap<std::string> ImportedTypeOrigins;

  /// Every module qualifier this file's imports bind (each import's alias or
  /// last path segment, and its full module path) -> the module it names.
  /// One qualifier cannot name two modules: `util::f` would be ambiguous.
  struct ImportQualifier {
    std::string Module; ///< canonical module name (`::io`, `a::util`)
  };
  StringMap<ImportQualifier> ImportQualifiers;

  /// The qualifiers this file's imports claim, before any is processed ->
  /// the module each names: every import's alias or last path segment, and
  /// the full path of an import from the source root.  A system import's
  /// full path is its canonical name (`::math`), which no other import
  /// spells, so it claims nothing: it binds the path without the `::`
  /// (`math::sqrt` after `import ::math as m;`) only when no import claims
  /// that name for another module (OD-8), as `import math as mine;` does.
  StringMap<std::string> ClaimedImportQualifiers;

  /// Qualifiers (alias or last path segment, and the full module path) of the
  /// imports that failed -- a module that was not found, did not parse, had
  /// errors of its own or closes an import cycle.  The failure was reported
  /// once, at the import; a qualified name under one of these qualifiers
  /// (`m::f`, `m::T`) that does not resolve is a poisoned use (#119): it is
  /// absorbed silently as a suppressed follow-on (see SuppressedFollowOns).
  StringSet FailedImportQualifiers;

  /// True (counting a suppressed follow-on) if @p name is a qualified name
  /// under a failed import's qualifier: its use must not be reported.
  bool isFailedImportUse(std::string_view name);

  /// True (counting a suppressed follow-on) if @p name, or the type part of
  /// `name::member`, is an imported type's name that a declaration of this
  /// module took as well (SW-33): the declaration's error was reported, and
  /// a use of the name here means that declaration, not the imported type.
  /// Only an instantiation's name can be both (checkDeclNameAvailable).
  bool isImportClashUse(std::string_view name);

  /// Errors reported inside imported modules, through their own DiagEngine
  /// (with their own file name and source lines) and so not counted by Diags.
  /// They fail this module too: run() adds them to its error count.
  unsigned ImportedModuleErrors = 0;

  /// @p path for a diagnostic (module_utils::displayPath): under the source
  /// root, ProjectRoot as the main file's path gives it followed by the
  /// path from the root; as given otherwise.
  std::string displayPath(const std::filesystem::path &path) const;

  /// Where imports come from: source files, cache entries or prebuilt
  /// `.pkm` files.  The driver's (setResolver), or one run() makes, which
  /// neither reads nor writes the cache (OwnedResolver).
  modules::ModuleResolver *Resolver = nullptr;
  std::shared_ptr<modules::ModuleResolver> OwnedResolver;

public:
  struct ModuleTemplates;

  /// Info about an already-analyzed module.  Public (with ModuleCache) so
  /// tests can seed a cache entry and exercise the error paths of export
  /// reconstruction; production code only touches it in SemaImport.cpp.
  struct ModuleInfo {
    // Functions are stored as serialised name-strings so the cache entry never
    // holds raw Type* pointers into a foreign (potentially destroyed)
    // ASTContext.
    struct FunctionInfo {
      std::string Name;
      std::string ReturnTypeName;
      std::vector<std::string> ParamTypeNames;
      ast::ParamModes Modes; // `n: edit int`
      /// A `native fn` (FunctionSig::Native).
      bool Native = false;
      /// FunctionSig::ParSafe.
      bool ParSafe = false;
      /// FunctionSig::Async.
      bool Async = false;
      /// FunctionSig::Waits.
      bool Waits = false;
      bool operator==(const FunctionInfo &) const = default;
    };
    std::vector<FunctionInfo> ExportedFunctions;

    // Serialised class-type descriptions so they can be reconstructed in
    // any importing ASTContext without holding raw pointers into a foreign
    // arena.
    struct ClassInfo {
      std::string Name;
      std::string SuperClassName; // "" -> implicit Object root
      /// True when the class is declared in the module itself.  False for a
      /// class the module merely reached through its own imports: such a
      /// class is reconstructed (so the module's signatures that mention it
      /// resolve, with type identity preserved) but is NOT given the
      /// importer's qualifier — names are never re-exported transitively.
      bool IsLocal = true;
      /// A `final class`: an importer derives no class from it.
      bool Final = false;
      /// Canonical name (ModuleName.h) of the module that declares the
      /// class ("" for compiler builtins): the module's identity, used to
      /// detect two modules exporting different classes under one name, and
      /// what diagnostics show.
      std::string OriginModule;
      struct FieldInfo {
        std::string FieldName;
        std::string TypeName;
        bool Weak = false; // declared `weak` (a class field only)
        bool operator==(const FieldInfo &) const = default;
      };
      struct MethodInfo {
        std::string Name;
        std::string ReturnTypeName;
        std::vector<std::string> ParamTypeNames;
        uint16_t Flags = 0;    // ast::MethodDecl::Flags
        ast::ParamModes Modes; // `n: edit int`
        bool operator==(const MethodInfo &) const = default;
      };
      std::vector<FieldInfo> Fields;
      std::vector<MethodInfo> Methods;
      bool operator==(const ClassInfo &) const = default;
    };
    std::vector<ClassInfo> ExportedClasses;

    // Serialised struct-type descriptions: the fields in declaration order
    // and the methods (`__init__` first, then the `impl` methods), as a
    // ClassInfo's.
    struct StructInfo {
      std::string Name;
      bool IsLocal = true;      // see ClassInfo::IsLocal
      std::string OriginModule; // see ClassInfo::OriginModule
      std::vector<ClassInfo::FieldInfo> Fields;
      std::vector<ClassInfo::MethodInfo> Methods;
      bool operator==(const StructInfo &) const = default;
    };
    std::vector<StructInfo> ExportedStructs;

    // Serialised enum-type descriptions: the enum name plus its variant names
    // in declaration order (the index is the variant's underlying value).
    // A tagged union's variants with fields are listed too: each one's
    // fields are the struct `Name::variant` among ExportedStructs.
    struct EnumInfo {
      std::string Name;
      std::vector<std::string> Variants;
      bool IsLocal = true;      // see ClassInfo::IsLocal
      std::string OriginModule; // see ClassInfo::OriginModule
      std::vector<std::string> PayloadVariants;
      /// The methods of its `impl` blocks (#578), as a struct's.
      std::vector<ClassInfo::MethodInfo> Methods;
      bool operator==(const EnumInfo &) const = default;
    };
    std::vector<EnumInfo> ExportedEnums;
    /// The conformances of ExportedClasses and ExportedStructs to the
    /// built-in traits an `impl ... for` block gives
    /// (names::isImplBuiltinTrait), each recorded on its type itself (a
    /// subclass has its superclass's): `impl Hashable for Key`.  Local or
    /// reached, private or not, instantiations too: an importer reconstructs
    /// the type from this interface alone and needs them for bounds.  Sorted
    /// by (TypeName, Trait).
    struct ImplInfo {
      std::string TypeName;
      std::string Trait;
      bool operator==(const ImplInfo &) const = default;
    };
    std::vector<ImplInfo> ExportedImpls;
    /// The traits the module declares, each with the methods it requires
    /// (pkm TRAIT, docs/design/pkm.md §3.5).  An importer names them
    /// (`m::Greet` in an `is` list, a bound or an `impl ... for`) and so can
    /// instantiate a template of the module bounded by one.  A built-in
    /// trait is never listed: every module has those.  Nor is a trait the
    /// module merely reached through its own imports, which it does not
    /// re-export (docs/language/15-modules.md, "Non-Transitivity").  Sorted
    /// by name.
    struct TraitInfo {
      std::string Name;
      std::vector<ClassInfo::MethodInfo> Methods;
      bool operator==(const TraitInfo &) const = default;
    };
    std::vector<TraitInfo> ExportedTraits;
    /// The module's generic classes and functions; null when it has none.
    std::shared_ptr<const ModuleTemplates> Templates;
    bool operator==(const ModuleInfo &) const = default;
  };

  /// The generic classes and functions a module exports (docs/design/pkm.md
  /// §4), as their module resolved them: every name in a body that the
  /// module declares or imports is spelled with the hidden qualifier
  /// `$<canonical module>::` (hiddenQualifier), which an importer registers
  /// for the module and for each module in Uses, and no user code can write.
  struct ModuleTemplates {
    std::string Module;                    ///< canonical module name
    std::vector<ast::ClassDecl *> Classes; ///< in the module's ASTContext
    std::vector<ast::FuncDecl *> Functions;
    std::vector<ast::StructDecl *> Structs;
    std::vector<ast::EnumDecl *> Enums;
    /// The module's own traits, whole: a requirement's annotations are not
    /// resolved where the trait is declared (what `Self` and a type
    /// parameter mean is each implementation's, checkRequirement), so an
    /// importer resolves them itself and needs the declaration as written,
    /// with the names in it spelled by the hidden qualifier like a body's.
    /// The IFACE TRAIT records say which traits these are (pkm::TraitRec).
    std::vector<ast::TraitDecl *> Traits;
    /// The `impl` blocks of each of Classes and Structs, `impl Trait for`
    /// blocks too, which give an importer's instantiation the trait, the
    /// module's own as well (Traits; checkTraitImpl).
    std::unordered_map<const ast::Decl *, std::vector<ast::ImplDecl *>> Impls;
    /// The generic methods and generic `static fn`s (#353) of the module's
    /// classes and structs that are not generic: `impl` blocks by the
    /// type's name, holding those alone.
    std::vector<ast::ImplDecl *> MemberImpls;
    /// The modules the bodies name, the module itself first: canonical
    /// name and the file ModuleCache knows it by.
    std::vector<std::pair<std::string, std::string>> Uses;
    /// The qualifiers the module's file imports the modules of Uses by ->
    /// each one's module: how the module's code names another module's
    /// declarations, which is how a message in an importer's instance
    /// quotes it (reportPrivateImport) and how its advice spells it
    /// (adviceName).
    StringMap<std::string> Qualifiers;
    /// Where the bodies' source locations point, for diagnostics.
    std::string File;
    const std::vector<std::string> *Lines = nullptr;
    /// Keeps the ASTContext the bodies live in alive.
    std::shared_ptr<void> Owner;
  };

  /// The qualifier under which an importer registers module @p canonical
  /// for the bodies of its templates.
  static std::string hiddenQualifier(const std::string &canonical);
  /// @p name as diagnostics show it: each name in it under a hidden
  /// qualifier (`$lib::box::f`, `Box<$lib::box::Node>`) by its module's
  /// path (`lib::box::f`, `Box<lib::box::Node>`), but a type's canonical
  /// name (canonicalTypeName) as shownText shows it.  Every message
  /// error(), warning() and note() report is shown so, whatever names it
  /// spells.
  std::string displayName(const std::string &name) const {
    return shownText(name);
  }
  /// @p name as a message's advice spells it, for code to write: as
  /// displayName shows it, but another module's type always by its path,
  /// and a system module's name by the module's path without its `::`
  /// (`collections::List`), which qualifies the module in a file that
  /// imports it, where its canonical name (`::collections::List`)
  /// qualifies it in none.  In another module's template (CurrentOrigin),
  /// the code is that module's, and names its own types bare.
  std::string adviceName(const std::string &name) const {
    return shownText(name, /*code=*/true);
  }
  /// adviceName, adding to @p imports (once each) every module it spells a
  /// type of by its path because no import of this file names it: code
  /// that names such a type compiles once the file imports its module
  /// (`lib::b::NotFound` after `import lib::b;`, `error::Status` after
  /// `import ::error;`), and the advice says so (importsFirst).
  std::string adviceName(const std::string &name,
                         std::vector<std::string> &imports) const {
    return shownText(name, /*code=*/true, &imports);
  }
  /// What advice says before its code when the code needs @p imports
  /// (adviceName): "import 'lib::b' and ", "import '::error' and 'lib::b',
  /// and "; nothing when it needs none.
  static std::string importsFirst(const std::vector<std::string> &imports);
  /// @p imports quoted as a list: "'lib::b'", "'::error' and 'lib::b'".
  static std::string importList(const std::vector<std::string> &imports);
  /// displayName for code that has no Sema: every hidden qualifier taken
  /// off, a type's included.
  static std::string plainDisplayName(const std::string &name);
  /// adviceName for code that has no Sema, the same way.
  static std::string plainAdviceName(const std::string &name);

  /// Global cache of already-analyzed modules, keyed by the resolved path
  /// of the file they came from (a source, or a .pkm).
  static StringMap<ModuleInfo> ModuleCache;
  /// The analysis of each module of ModuleCache built from its source, by
  /// the same key: a later compilation in the process that imports the
  /// module gets it too (its importer's ImportedContexts), which an
  /// in-process lowering of the program needs for the module's code.
  static StringMap<std::shared_ptr<SemaContext>> ModuleContextCache;

  /// The exports of the module this Sema analysed (after run()): what an
  /// importer sees, in the module's own terms.  @p moduleName is its
  /// canonical name.
  ModuleInfo exportModuleInfo(ast::TranslationUnit *tu,
                              const std::string &moduleName) const;

  /// ModuleInfo as the IFACE records of a .pkm (pkm::Interface), and back.
  /// The two are the same declarations field for field; the Interface's
  /// module name, dependencies and display file are the resolver's to fill.
  /// fromInterface orders the declarations as exportModuleInfo does, so a
  /// module loaded from a file is injected exactly like one built in
  /// process.
  static pkm::Interface toInterface(const ModuleInfo &info);
  static ModuleInfo fromInterface(const pkm::Interface &iface);

  /// The templates of the module this Sema analysed, resolved for its
  /// importers; null when it has none.  @p canonical is its name.
  std::shared_ptr<ModuleTemplates>
  exportTemplates(ast::TranslationUnit *tu, const std::string &canonical);
  /// @p mt as the TMPL section of a .pkm (docs/design/pkm.md §4.3), and
  /// back.  The section records @p file as the bodies' file: the source's
  /// path from the source root (module_utils::relativeToRoot), not
  /// mt.File, which diagnostics show from where the compiler runs.
  /// encodeTemplates returns no bytes, with the reason in @p error, for a
  /// body the interchange format cannot write.  decodeTemplates builds the
  /// bodies in an ASTContext of their own (Owner); Uses names the modules,
  /// and the importer fills in the files they are cached under; File is
  /// the recorded one and the bodies have no source lines.
  static std::vector<uint8_t> encodeTemplates(const ModuleTemplates &mt,
                                              const std::string &file,
                                              std::string &error);
  static StatusOr<std::shared_ptr<ModuleTemplates>>
  decodeTemplates(std::span<const uint8_t> bytes, const std::string &canonical);
  /// What decodeTemplates checks of @p im, a block a file holds for the
  /// @p kind template @p name of @p mt, beyond its type parameters: what
  /// the module's own compilation refuses of a block whatever its
  /// instances are (registerGenericTemplates), its bounds, its trait and
  /// that trait's form, and a `__deinit__` only some instances would have.
  static Status checkFileBlock(const ast::ImplDecl &im, const char *kind,
                               const std::string &name,
                               const ModuleTemplates &mt);

  /// Whether every type the interface @p iface names, in its fields and
  /// signatures, is a builtin or one it describes, and no parameter is
  /// `void`: what an importer needs to reconstruct them (injectModule).
  /// The first that is not when not.
  static Status checkInterfaceTypes(const pkm::Interface &iface);
  /// What Sema reads of a module file of @p canonical when the file is
  /// loaded (modules::FrontendRead): its interface's types
  /// (checkInterfaceTypes) and its TMPL section @p templates, decoded
  /// (decodeTemplates; the ModuleTemplates loadModule takes, null without
  /// templates).  Or why the file cannot be used ("has a bad TMPL section:
  /// ...").
  static StatusOr<std::shared_ptr<void>>
  readImport(const pkm::Interface &iface, std::span<const uint8_t> templates,
             const std::string &canonical);

  /// Set the resolver imports go through (the driver's).  Child Semas
  /// inherit it.
  void setResolver(modules::ModuleResolver *resolver) { Resolver = resolver; }
  /// See OpenWorld.
  void setOpenWorld(bool open) { OpenWorld = open; }
  /// The canonical name of the module being checked (`::io`, `a::util`, a
  /// program's main module's): see SystemModule and OwnTypeQualifier.
  void setModuleName(std::string_view canonical);

private:
  /// Resolve a module path to an absolute file path.
  std::string resolveModulePath(const std::string &modulePath, bool isSystem,
                                ast::SourceLocation loc);
  /// The resolved path of module @p module's file @p file ("" with an error,
  /// which shows the file as @p shown, if it does not exist or is not a
  /// regular file).  @p kind is "module" or "system module".
  std::string checkModuleFile(const std::filesystem::path &file,
                              const std::string &shown,
                              const std::string &module, const char *kind,
                              ast::SourceLocation loc);

  /// Where a module was found: its source file, or the interface loaded
  /// from a `.pkm` by the resolver.
  struct LocatedModule {
    std::string Path;                      ///< source file, or the .pkm
    const pkm::Interface *Iface = nullptr; ///< set when loaded from a .pkm
  };
  /// Locate module @p canonical (an import of @p modulePath): through the
  /// resolver when there is one (resolving the dependencies a cache entry
  /// needs first), from the source tree otherwise.  Reports a module that
  /// cannot be found or used and returns false.
  bool locateModule(const std::string &canonical, bool isSystem,
                    const std::string &modulePath, ast::SourceLocation loc,
                    LocatedModule &out);
  /// The exports of module @p canonical: from ModuleCache, from the
  /// interface @p located holds, or by parsing and analysing its source.
  /// Returns nullptr after reporting the failure, with a note that @p loc
  /// imports the module unless @p importedHere is false (a cache entry's
  /// dependency, loaded before the entry is used: the entry's importer
  /// does not import it).
  const ModuleInfo *loadModule(const std::string &canonical,
                               const LocatedModule &located,
                               ast::SourceLocation loc,
                               bool importedHere = true);
  /// What is wrong with the first instance @p iface, the interface of a
  /// module file of @p canonical, describes that is not one of a template
  /// its module has with an argument for each of the template's parameters
  /// (#419), for a message after the file's name; empty when each is.  The
  /// template's module is @p info's or one loaded before it, from @p loc.
  std::string instanceWithoutTemplate(const pkm::Interface &iface,
                                      const ModuleInfo &info,
                                      const std::string &canonical,
                                      ast::SourceLocation loc);
  /// Make a module's exports visible under @p qualifier (and
  /// @p fullModulePath): reconstruct its types in Ctx and declare its
  /// functions.  An @p aliased import's functions under the full path yield
  /// to another module's of the same name (ImportedFnBindings).  Returns
  /// false after reporting a failure.
  bool injectModule(const ModuleInfo &info, const std::string &qualifier,
                    const std::string &fullModulePath,
                    const std::string &moduleName, ast::SourceLocation loc,
                    bool aliased = false);
  /// The module each imported function's qualified name was declared from
  /// (`lib::Node::mk`): a type's `static fn` of module `lib`, or under its
  /// full path a function of module `lib::Node`.
  struct ImportedFnBinding {
    std::string Module; ///< canonical module name
    std::string Name;   ///< the function's name in its module (`Node::mk`)
    bool ViaPath;       ///< bound under the module's full path
    bool Yields;        ///< an aliased import's full path: another wins
  };
  StringMap<ImportedFnBinding> ImportedFnBindings;
  /// A qualified name two modules' functions have, neither yielding:
  /// `lib::Node::mk` of module `lib`'s type and of module `lib::Node`
  /// (#529).  Its use is the error kept here.
  StringMap<std::string> AmbiguousImportedFns;
  /// Reports a use of @p name when two modules' functions have it
  /// (AmbiguousImportedFns); whether the name is unambiguous.
  bool checkUnambiguousImport(const std::string &name, ast::SourceLocation loc);
  /// Reports `lib::Node::A` when it is a variant of an enum `lib::Node` and,
  /// under the full path of module `lib::Node`, its function; whether it is
  /// the variant alone.
  bool checkVariantNotAFunction(const std::string &owner,
                                const std::string &variant,
                                ast::SourceLocation loc);

  /// Record the qualifiers @p imports claim (ClaimedImportQualifiers).
  void claimImportQualifiers(const std::vector<ast::ImportDecl *> &imports);

  /// Process a single import declaration.
  bool processImport(ast::ImportDecl *node);

  // -- `view` and `edit` parameters (SemaParamModes.cpp)

  /// Declare @p fn's parameters in the current scope, of @p types and in
  /// their forms, with the kinds of its `view` / `edit` ones, and how it
  /// returns its result (CurrentResult).
  void declareParams(const ast::FuncDecl *fn,
                     const std::vector<ast::Type *> &types);
  /// False (after reporting @p what at @p loc) when a parameter of mode
  /// @p mode and type @p ty is an `edit` cell, which is never lent by
  /// address: a function's, a lambda's or a function type's.
  bool checkNoInoutCell(ast::ParamMode mode, ast::Type *ty,
                        const std::string &what, ast::SourceLocation loc);
  /// The rules of the local borrow @p node (`x: view = e;`, `x: edit =
  /// k;`), just declared in the current scope: records its kind.
  bool checkLocalBorrow(const ast::VarDecl *node);
  /// Whether @p ty may be the type of a `weak` declaration: `T?` of a
  /// class `T` (docs/language/16-memory.md); an error names @p what
  /// otherwise.
  bool checkWeakType(ast::Type *ty, ast::SourceLocation loc,
                     const std::string &what);
  /// Why the place @p place cannot be @p use ("passed to 'edit' parameter
  /// 'n'", "named by 'edit' local 'x'"): an array element (not yet), a
  /// string's character, `self`, a `let` local or a `view`; "" when it can.
  /// Why @p place cannot be named by an `edit` (and so @p use), or "".
  /// @p letRootOk passes over a `let` root, for the one caller that binds a
  /// `let` subject as a `let` of its own: nothing is reassigned through a
  /// name that is read-only itself.
  std::string inoutPlaceError(const ast::Expr *place, const std::string &use,
                              bool letRootOk = false);

  // -- What cannot change through a `view` (SemaViews.cpp)

  /// Why the place @p e (a variable, or fields and elements reached from
  /// one) cannot be changed here, as the start of a diagnostic: "'n' is a
  /// 'view' parameter", "'self' is read-only in 'view fn get'"; "" when it
  /// can.
  /// With @p borrows, a variable viewed by a live `view` local cannot
  /// change either.  With @p copy, only whether a copy of @p e may share
  /// what can change through it is asked (viewOf): a lambda's captured
  /// copy is its own, read-only but not a `view`.
  /// @p written is the storage the answer is about, as placeText writes it,
  /// where that is a part of @p e: writing `self.n` goes through `self`, so
  /// `self` must not be a `view`, while a live `view` of `self.next` names
  /// other storage and keeps nothing of `self.n`.  "" asks about @p e.
  std::string frozenPlace(const ast::Expr *e, bool borrows = true,
                          bool copy = false, std::string_view written = {});
  /// Error at @p loc (and false) when the place @p e cannot be changed;
  /// @p what ends the diagnostic ("cannot assign to its field 'n'").
  /// @p written is the storage written (frozenPlace).
  bool checkChangeable(const ast::Expr *e, const std::string &what,
                       ast::SourceLocation loc, std::string_view written = {});
  /// A call of @p method, a `shared fn`, on the receiver of @p call: the
  /// method hands its `self` on, so the receiver is held in that shared
  /// form (`shared T`, `shared view T` for a `shared view fn`), or is a
  /// temporary nothing else holds.  True for any other method.
  bool checkSharedReceiver(const ast::MethodCallExpr *call,
                           const ast::MethodDecl *method,
                           const ast::Expr *recv = nullptr);
  /// A call of @p method on the receiver of @p call: unless it is a `view
  /// fn`, the receiver must be changeable.
  bool checkMethodReceiver(const ast::MethodCallExpr *call,
                           const ast::MethodDecl *method);
  /// Whether a value of type @p ty shares what it holds when it is copied
  /// (an object, string, array or tuple, or an optional of one), so that a
  /// copy of a `view` of it could change it.
  static bool sharesStorage(const ast::Type *ty);
  /// Why @p e is a `view` (frozenPlace, or a conditional with such a
  /// branch), as the start of a diagnostic; "" when it is not.
  std::string viewOf(const ast::Expr *e, bool borrows = true);
  /// A `view` can only be passed on to a `view` parameter: each of @p args
  /// against the parameters' @p modes of a call of @p callee.
  bool checkViewArgs(const ast::ParamModes &modes,
                     const std::vector<ast::Expr *> &args,
                     const std::string &callee);
  /// @p e, of type @p ty, is being stored (assigned, put in an array or
  /// tuple, pushed): not a `view` that shares what it holds.
  bool checkViewNotStored(const ast::Expr *e, const ast::Type *ty);
  /// @p e, of type @p ty, is being returned: not a `view` that shares what
  /// it holds, though part of `self` may be.
  bool checkViewNotReturned(const ast::Expr *e, const ast::Type *ty);
  /// Whether the place @p e, part of `self` in a method of an instance of
  /// a generic class or struct, holds a type argument: it is `self`, or
  /// starts with a field whose type in the template names a type parameter.
  bool holdsTypeArgument(const ast::Expr *e);
  /// @p e, a value that shares nothing here, is copied (returned or
  /// stored): in a method that is not a `view fn`, note when it is (or
  /// either branch of a conditional is) part of `self` that holds a type
  /// argument (MethodUse::ArgumentDecides).
  void noteTypeArgumentCopy(const ast::Expr *e);
  /// While a `match` arm binds a name: whether the subject is a `view`, so
  /// that the name is one too.
  bool MatchSubjectIsView = false;
  /// While an `edit` arm of a result binds one of its errors: a set member
  /// takes no qualifier, so the success's form does not decide whether the
  /// arm may change it (constPlace).
  bool InoutArmBindsError = false;
  /// While an arm of a result binds a name, its side already being wrong (an
  /// error arm written without its `!`): what side it binds is the better
  /// error, so how it binds is not reported over it.
  bool ArmSideUnmarked = false;
  /// The variable a place starts from: `c` for `c`, `c.a.n`, `c.xs[i]` and
  /// `c.t.0`; null for anything else (a call).
  static const ast::Identifier *placeRoot(const ast::Expr *e);
  /// What a place starts from: the variable, or the call, under its fields,
  /// elements and tuple slots.
  static const ast::Expr *placeBase(const ast::Expr *e);
  /// The mode of the element @p e is, an array's, a slice's or a tuple's
  /// (docs/language/09-arrays.md, "Borrowed elements"); a value for any
  /// other expression.
  static ast::ParamMode elementModeOf(const ast::Expr *e);
  /// The borrowed element the place @p e is or is part of, the one nearest
  /// its root (`parts[0]` of `parts[0].n`), of @p mode (any mode for a
  /// value); null when it is none.
  static const ast::Expr *
  borrowedElementOf(const ast::Expr *e,
                    ast::ParamMode mode = ast::ParamMode::Value);

  // -- Borrowed results (SemaResults.cpp)

  /// A call whose result is a borrow (`-> view T`) of what it was given:
  /// its receiver and the arguments to its `view` / `edit` parameters.
  struct BorrowResult {
    std::string Callee;
    ast::ParamMode Mode = ast::ParamMode::View;
    std::vector<const ast::Expr *> From;
    /// For each of From, whether the result can be in an object one
    /// reference past it: the object a class's receiver refers to, or one
    /// that a class-typed argument, or a struct's, a tuple's or a
    /// fixed-size array's storage, refers to and that can hold a place of
    /// the result's type (reachesPlace).
    std::vector<bool> PastFrom;
    /// The receiver, the first of From; null for a function's call.
    const ast::Expr *Receiver = nullptr;
  };
  std::unordered_map<const ast::Expr *, BorrowResult> BorrowResults;
  /// The result-mode rules of the declaration of @p fn (a method when
  /// @p method): `main` returns a copy, and a `view fn` no `edit`.
  bool checkResultDecl(const ast::FuncDecl *fn, bool method);
  /// Record that @p call, of @p callee with @p modes, parameter types
  /// @p paramTys and result type @p resultTy, returns a borrow of
  /// @p receiver (or null) and its borrowed @p args.
  void noteBorrowResult(const ast::Expr *call, const std::string &callee,
                        const ast::ParamModes &modes,
                        const std::vector<ast::Type *> &paramTys,
                        ast::Type *resultTy,
                        const std::vector<ast::Expr *> &args,
                        const ast::Expr *receiver);
  /// Whether storage of type @p ty holds a place of type @p place in its
  /// own bytes: it is one, or a struct, a tuple or a fixed-size array
  /// holding one.  Not through a reference, which leads to another object.
  static bool holdsPlace(ast::Type *ty, ast::Type *place);
  /// Whether an object a reference held in storage of type @p ty refers to
  /// can hold a place of type @p place, which an `edit` result of that
  /// type can then point to: @p ty is a class (not `Str` or `Obj`, whose
  /// storage no place reaches), or a struct, a tuple or a fixed-size array
  /// holding one in its own bytes, and a field of that class holds such a
  /// place, or the `edit` result of one of its methods does (an override,
  /// in a subclass, can return a field of its own).  Not a slice: its
  /// caller keeps no object in the array alive.  No place reaches into an
  /// optional, an enum or a function value.
  static bool reachesPlace(ast::Type *ty, ast::Type *place);
  /// The borrowed result the place @p e is part of, or null.
  const BorrowResult *borrowResultOf(const ast::Expr *e) const;
  /// Whether a `match` on @p e reads storage: a place, a call's `edit` or
  /// `view` result, or a conditional with a branch that is one (#368).
  bool readsStorage(const ast::Expr *e) const;
  /// Whether @p e is on an owned path (docs/design/concurrency.md, "Owned
  /// paths and borrowed roots"): a temporary, or a local or by-value
  /// parameter held uniquely followed only by unique fields and fixed-array
  /// elements.  Nothing else can reach what such a path names.
  bool onOwnedPath(const ast::Expr *e);
  /// For the call or `move` @p e, whose value is move-only, record the
  /// first place it may move that value out of that is not on an owned
  /// path (Expr::getMovedFrom): the lowering checks the value there (#368).
  void noteMovedFrom(ast::Expr *e);
  /// In the body of `mem::replace` or `mem::take`.
  bool inMemoryModuleTake() const;
  /// The call @p e has a borrowed and an owned `edit` place of one
  /// move-only type: what it exchanges is checked in the owned one.  A
  /// `shared` place given to a parameter of the plain type @p params names
  /// is borrowed too.
  void noteExchange(ast::Expr *e, const std::vector<ast::Expr *> &args,
                    const ast::ParamModes &modes,
                    const std::vector<ast::Type *> &params);
  /// Whether evaluating the place @p e again gives the same place and runs
  /// nothing.
  static bool isPurePlace(const ast::Expr *e);
  /// Whether a live plain `match` binding reads the variable @p name.
  bool isViewBindingSubject(const std::string &name) const;
  /// Whether a value moved out of @p slot is its caller's to check: @p slot
  /// is `self` or an `edit` parameter followed only by unique parts.
  bool slotIsCallers(const ast::Expr *slot);
  /// Whether the `view` result @p e lends the form @p want: all it borrows
  /// of its own type has that form (`pick(a)` with T inferred bare).
  bool lendsForm(const ast::Expr *e, ast::Qualifier want);
  /// Whether @p e is a call returning an `edit` result: a place.
  bool isInoutResult(const ast::Expr *e) const;
  /// Why @p e cannot be returned as the current function's borrowed result;
  /// "" when it is part of `self` or of a `view` / `edit` parameter (an
  /// `edit` one, and an `edit` argument's place, for an `edit` result).
  /// With @p holder, @p e is not what is returned but what holds it, a
  /// conditional's branch (`a` in `(if c then a else b).n`): what it may
  /// lend is checked, not that it is a place.
  std::string borrowedResultError(const ast::Expr *e, bool holder = false);
  /// How many more references the place @p e, one an `edit` result may
  /// borrow (borrowedResultError), could follow and stay in what the
  /// function's caller keeps alive: the object a class's `self` is, and the
  /// storage of a struct's `self` or of an `edit` parameter with each
  /// object a reference held there refers to (none in a slice's array).
  /// `self` and a parameter have one to follow, and each field of a class
  /// on the way takes one.  Below zero, the storage is in a separate
  /// object, which @p past refers to or (a value) holds; @p via is the call
  /// whose result is there, null when the place itself goes there.
  int inoutReach(const ast::Expr *e, const ast::Expr *&past,
                 const BorrowResult *&via) const;
  /// Why @p e, which the current function may borrow (borrowedResultError),
  /// cannot be its `edit` result: it is in an object its caller does not
  /// keep alive (inoutReach); "" when it is not.
  std::string separateObjectError(const ast::Expr *e) const;
  /// Where the `edit` result of call @p r, which a diagnostic follows a
  /// reference from (so it borrowed something), can point: the receiver or
  /// argument it can be farthest in (`'n'`, `an object 's' holds`).
  std::string resultPlaceText(const BorrowResult &r) const;

  // -- Where a `view fn` may be declared (SemaViewFn.cpp)

  /// The `view fn` rules of class method @p method, overriding @p base (null
  /// when it overrides nothing): `__init__` is never one, and an override is
  /// one exactly when @p base is.
  bool checkViewFnDecl(const ast::FuncDecl *method,
                       const ast::MethodDecl *base);
  /// Only a method can be a `view fn`: error on each free one in @p tu.
  bool rejectFreeViewFns(ast::TranslationUnit *tu);
  /// After every body is checked: warn about each method, with its
  /// overrides, that never changes `self` but is not a `view fn`.
  void warnMissingViewFns();

  // -- Exclusivity of local borrows (SemaBorrows.cpp)

  /// A live local borrow: `By` names (`edit`) or views `Root`, declared in
  /// `RootScope`, until statement `End` of `Block`.
  struct Borrow {
    std::string Root;
    const Scope *RootScope;
    std::string By;
    bool Inout;
    const std::vector<ast::Stmt *> *Block;
    size_t End;
    /// An `edit` borrow of storage the function does not own
    /// (reachedThrough): how the place, as written (Place, at At), is
    /// reached; "" for storage of the frame's.
    std::string Reached;
    std::string Place;
    ast::SourceLocation At;
    /// Reported as live across an `await` already.
    bool AcrossWait = false;
    /// An `edit` arm's binding: a copy of the subject that goes back to
    /// it after the binding's last use, or on the way out of the arm.
    bool WritesBack = false;
    /// Held by an array's or a tuple's borrowed elements, not by a `view`
    /// or an `edit` local.
    bool Element = false;
    /// The element of By that holds it, as the indices on the way there
    /// ("1", "0.2"); "" for all of By.  A borrow of a part of By takes on
    /// only what that part holds (borrowRoots).
    std::string Part = {};
  };
  std::vector<Borrow> Borrows;
  /// Who holds a borrow, for a message: "'edit' local 'x'", or "'x'" for
  /// an array or a tuple with borrowed elements.
  static std::string borrowHolder(const Borrow &b);
  /// How what each `view` local and `view` arm binding views is reached,
  /// by varKey, and whether a way there is one something may write
  /// (reachOf): a view of the frame's own storage is the frame's.
  std::unordered_map<std::string, std::pair<std::string, bool>> ViewLocalReach;
  /// How each `edit` local reaches storage the function does not own, by
  /// varKey ("" for storage of the frame's): a borrow of the local reaches
  /// it the same way.
  std::unordered_map<std::string, std::string> InoutLocalReach;
  /// The statement being checked of each block being checked, the innermost
  /// last (visitStatements).
  std::vector<std::pair<const std::vector<ast::Stmt *> *, size_t>> StmtCursor;
  /// How the storage @p place names is reached when the function's frame
  /// does not own it (docs/design/concurrency.md, "Borrows across a wait"):
  /// `through 'self'`, `through 'shared' reference 's'`, `through
  /// 'view' parameter 'h'`; "" for an owned path, the frame's own `edit`
  /// parameter (which its caller checked) and a struct method's `self`,
  /// followed by unique fields and elements.  The slot a place names is
  /// where the place is, whatever reference it holds; a part of what a
  /// `shared` reference names is in that object.  @p stable is set when
  /// every way there that the frame does not own goes through an object
  /// nothing writes, a frozen one or a `shared` one.
  std::string reachedThrough(const ast::Expr *place, bool *stable = nullptr);
  std::string reachOf(const ast::Expr *p, bool through, bool &written);
  /// The exclusivity records of startBorrow: one for each variable the
  /// place is rooted in.
  /// @p within is an element of the place, as Borrow::Part spells it (a
  /// destructuring's target).
  void borrowRoots(const ast::Expr *place, const std::string &by, bool inout,
                   const std::vector<ast::Stmt *> *block, size_t end,
                   std::string_view within = {});
  /// Whether the borrow @p b is used after the wait of @p wait, which is
  /// being checked: in a later statement of its block, or, in the statement
  /// of its last use, in what runs after the wait there (a later statement
  /// of a block inside it, a loop around the wait, the statement the wait
  /// is in but for what it and the `await`s before it awaited), on the
  /// paths that do not leave first (`return`, `break`, `continue`).  An
  /// `edit` arm's binding is used where it is written back.
  bool usedAfterWait(const Borrow &b, const ast::UnaryExpr *wait) const;
  /// Whether the borrow @p b is used after a point in the statement being
  /// checked: by what of that statement runs after it (@p afterInStmt, given
  /// the statement), or as usedAfterWait goes on from there.
  bool
  usedAfter(const Borrow &b,
            const std::function<bool(const ast::Stmt *)> &afterInStmt) const;
  /// Whether the `view` borrow @p b is over by the store of the assignment
  /// being checked: it is not used after the assignment, which reads all it
  /// uses before it stores (`cur = n.next`, in an `if` too).
  bool endsBeforeStore(const Borrow &b) const;
  /// The `await` @p wait: no `edit` borrow of storage the function does not
  /// own is live across it, as another task may change that storage while
  /// this one waits, and the borrow's update would be lost.
  bool checkBorrowsAcrossWait(const ast::UnaryExpr *wait);
  /// The (variable, line) pairs reported by checkNotBorrowed.
  std::set<std::pair<std::string, unsigned>> BorrowedUsesReported;
  /// Check @p stmts in order, starting each local borrow after its
  /// declaration and ending it after its last use there.
  bool visitStatements(const std::vector<ast::Stmt *> &stmts);
  /// A function or method body: visitStatements, without the borrows of
  /// whatever is being checked around it.
  bool visitBody(const std::vector<ast::Stmt *> &stmts);
  /// Start the borrow of the place @p place by @p by (a local borrow, a
  /// `match` arm's binding), live until statement @p end of @p block.
  /// False when the place itself waits: an `await` in the place of an
  /// `edit` borrow of storage the function does not own (reported).
  /// @p within: element @p within of the place (borrowRoots).
  bool startBorrow(const ast::Expr *place, const std::string &by, bool inout,
                   const std::vector<ast::Stmt *> *block, size_t end,
                   std::string_view within = {});
  /// Start the borrows of @p init, the initializer of @p by, a local of
  /// type @p ty with borrowed elements (docs/language/09-arrays.md,
  /// "Borrowed elements"): what each borrowed element of a literal names,
  /// or the place the whole is read from, live until statement @p end of
  /// @p block.  @p part is the element of @p by that @p init fills
  /// (Borrow::Part).
  bool startElementBorrows(const ast::Expr *init, const ast::Type *ty,
                           const std::string &by,
                           const std::vector<ast::Stmt *> *block, size_t end,
                           const std::string &part = "");
  /// Check the body of @p arm, a match over @p subject, its binding
  /// borrowing the subject when it is `n: view T` or `n: edit T` until its
  /// last use (MatchArm::bindingUses).
  bool visitArmBody(ast::MatchArm *arm, const ast::Expr *subject);
  /// The live borrow (`edit` or `view`) of the variable @p name, or null.
  /// @p place, as placeText writes it, is the storage asked about: a borrow
  /// of another part of the variable is none of it.  "" asks about the
  /// variable itself, which every borrow of it names.  @p storing asks for
  /// the store of an assignment being checked, by which a `view` last used
  /// in that assignment is over (endsBeforeStore).
  const Borrow *activeBorrow(const std::string &name, bool inout,
                             std::string_view place = "",
                             bool storing = false) const;
  /// Error at @p loc (and false) when variable @p name is named by a live
  /// `edit` local, and so cannot be used.
  bool checkNotBorrowed(const std::string &name, ast::SourceLocation loc);
  /// Why variable @p name cannot change while a `view` local of it is live,
  /// as the start of a diagnostic; "" when none is.  @p place is the storage
  /// asked about, and @p storing whether it is the store of an assignment
  /// being checked (activeBorrow).
  std::string viewedBy(const std::string &name, std::string_view place = "",
                       bool storing = false) const;
  /// An override @p method keeps each parameter's mode of @p base.
  bool checkOverrideModes(const ast::FuncDecl *method,
                          const ast::MethodDecl *base);
  /// The arguments @p args of @p call, a call of @p callee whose parameters
  /// have the modes @p modes and the types @p paramTys: an `edit`
  /// parameter takes a variable or a field of exactly its type, never a
  /// `view` parameter or a `let` local, and what it takes shares no storage
  /// with another `edit` or `view` argument, nor with the @p receiver of a
  /// method call of @p method.  Nor does a call in a later argument write
  /// what a `view` argument, or the receiver of a struct's `view fn`,
  /// borrows (CallWrites).  Arguments of the wrong type were reported
  /// already.
  bool checkInoutArgs(const ast::Expr *call, const ast::ParamModes &modes,
                      const std::vector<ast::Type *> &paramTys,
                      const std::vector<ast::Expr *> &args,
                      const std::string &callee,
                      const ast::Expr *receiver = nullptr,
                      const ast::MethodDecl *method = nullptr);
  /// A place a call writes, named as its caller names it: one passed to an
  /// `edit` parameter, or the receiver of a method that may change it.
  struct CallWrite {
    std::string Path;
    /// The call's callee, and the `edit` parameter (none for the receiver).
    std::string Callee;
    std::optional<std::string> Param;
    /// The argument or the receiver naming it, where a conflict is reported.
    const ast::Expr *At = nullptr;
    /// Whether a call it is nested in reported it already.
    bool Reported = false;
  };
  /// What each call checkInoutArgs checked writes, for the calls whose
  /// arguments it is nested in.
  std::unordered_map<const ast::Expr *, std::vector<CallWrite>> CallWrites;
  /// The places passing @p e borrows, as `checkInoutArgs` compares them: a
  /// variable or a chain of fields on one; an element borrows its array, a
  /// conditional both branches, a borrowed result what its call borrowed.
  void borrowedPaths(const ast::Expr *e, std::vector<std::string> &out);
  /// A place a literal's borrowed elements name (docs/language/09-arrays.md,
  /// "Borrowed elements"): its path (borrowedPaths), whether an `edit`
  /// element names it, the element's mode and its index path in the
  /// literal ("1", "0.1"), and where it is written.
  struct ElementPlace {
    std::string Path;
    bool Writes = false;
    ast::ParamMode Mode = ast::ParamMode::Value;
    std::string At;
    ast::SourceLocation Loc;
  };
  /// The places element @p elem, of type @p elemTy in mode @p mode, names
  /// (at index path @p at): a borrowed element's place, those a literal
  /// in it names, or what one with borrowed elements of its own names
  /// (passed on, by its own name).
  void elementPlaces(const ast::Expr *elem, const ast::Type *elemTy,
                     ast::ParamMode mode, const std::string &at,
                     std::vector<ElementPlace> &out);
  /// Those of every element of @p literal.
  void literalPlaces(const ast::Expr *literal, const std::string &at,
                     std::vector<ElementPlace> &out);
  /// No two elements of @p literal name one place where one of them is an
  /// `edit` element: a place is borrowed by one writer at a time.  (A
  /// literal in it checked its own elements.)
  bool checkElementsNameOnce(const ast::Expr *literal);
  /// Element @p index of a literal of type @p whole (null while it is
  /// inferred) is an `edit` element, of type @p elemTy: a place of exactly
  /// its type, which can change, as an `edit` argument is.
  bool checkEditElement(ast::Expr *elem, ast::Type *elemTy, size_t index,
                        const ast::Type *whole);

  /// Register classes: names and hierarchy, as stubs (phases 1–3).  Stores
  /// the topological class order in SortedClasses.
  bool declareClasses(const std::vector<ast::ClassDecl *> &classDecls);
  /// Lay the classes out: field types, method signatures and constructors
  /// (phases 4–4b), once what each type implements is recorded
  /// (recordConformances).  Method bodies are deferred to
  /// checkClassBodies() so that free functions can be forward-declared in
  /// between.
  bool populateClasses();

  /// Type-check class method bodies (phase 5) over SortedClasses.  Run after
  /// populateClasses and after free-function signatures are registered.
  bool checkClassBodies();

  /// Definite-assignment check for a constructor body: verify every own
  /// field in @p fields (a class's own, or a struct's) is assigned
  /// (self.field = …) on every control-flow path out of `body` (each return
  /// and the final fall-through).  Emits an error per field left
  /// possibly-unassigned, naming the @p kind ("class" or "struct") and
  /// @p typeName.  Returns true if all fields are definitely assigned.
  bool checkInitFieldsAssigned(
      const std::vector<std::pair<std::string, ast::Type *>> &fields,
      ast::CompoundStmt *body, ast::SourceLocation initLoc,
      const std::string &kind, const std::string &typeName);

  /// Topologically-sorted class decls (superclass before subclass), populated
  /// by declareClasses and consumed by populateClasses and checkClassBodies.
  std::vector<ast::ClassDecl *> SortedClasses;

  /// Error recovery for rejected class declarations.  A class whose name is
  /// taken (by a builtin, an import, an enum, or an earlier class) is dropped,
  /// and its name recorded in ErroneousNames.  A class whose superclass or
  /// members could not be resolved is still registered (on Obj, if its
  /// superclass is unusable), so the rest of the module can name it, and
  /// recorded in ErroneousClasses; its method bodies are not checked.  The
  /// declaration error is the one reported: calls by an erroneous name and
  /// member lookups on an erroneous class (or a subclass) report nothing.
  StringSet ErroneousNames;
  StringSet ErroneousClasses;
  /// Errors left unreported as follow-ons of the above, so that a check that
  /// reports only "if nothing inside was reported" stays quiet for them too.
  unsigned SuppressedFollowOns = 0;

  /// True if @p ct or one of its superclasses is in ErroneousClasses.
  bool isErroneousClass(const ast::ClassType *ct) const;
  /// The classes registered on Obj because their superclass is undefined,
  /// rejected, or closes a cycle: what they would be a subclass of is not
  /// known.  A subset of ErroneousClasses.
  StringSet SuperclassLost;
  /// The generic `static fn`s that joinGenericMembers refused in an
  /// instance for a name the compiler keeps, by the names their calls give
  /// (`Box<int>::destroy`).  A subset of ErroneousNames: such a function
  /// was generic, so a call of it with type arguments is a follow-on too.
  StringSet RefusedGenericStatics;

  /// Resolve a free function's signature (return + parameter types) and
  /// register it in the function table.  Run as a forward-declaration pass
  /// before any function or method body is checked, so calls resolve regardless
  /// of the order declarations appear in the module.
  bool declareFunctionSignature(ast::FuncDecl *node);
  bool checkNativeSignature(ast::FuncDecl *node, ast::Type *retTy,
                            const std::vector<ast::Type *> &paramTypes);
  bool checkNativeParamModes(const ast::FuncDecl *node,
                             const std::vector<ast::Type *> &types);
  /// Whether the C symbol native function @p node binds has one C
  /// signature (nativeSignature): the one an earlier native function of the
  /// module binds it with, and that of a function compiled code calls
  /// itself (pir::isRuntimeSymbol, pir::runtimeSignature).  Records the
  /// binding.
  bool checkNativeSymbol(const ast::FuncDecl *node);

  /// The native function that first binds each C symbol in this module,
  /// and the C signature it binds it with (checkNativeSymbol).  Natives of
  /// other modules are checked against these once the program is lowered
  /// (lowering::checkNativeSymbols).
  struct NativeBinding {
    const ast::FuncDecl *Decl = nullptr;
    pir::Signature Sig;
    /// The source it is declared in (another module's, for an instance of
    /// its generic native function), for a note that points at it.
    std::string File;
    const std::vector<std::string> *Lines = nullptr;
  };
  std::unordered_map<std::string, NativeBinding> NativeSymbols;

  /// Phase 4 for one class: resolve field types and method signatures into
  /// the pre-registered ClassType (superclass must already be populated).
  bool populateClassType(ast::ClassDecl *cd, ast::ClassType *ct);

  /// Phase 4b for one class: register the constructor function `Name(...)`;
  /// @p again replaces the one it has (joinLateImpls).
  void declareConstructor(ast::ClassDecl *cd, ast::ClassType *ct,
                          bool again = false);

  /// `cannot instantiate abstract class 'C': 'B.f' has no implementation`,
  /// naming every pure virtual slot of the abstract class @p ct, each by the
  /// class that declares it pure.
  void reportAbstractConstruction(const ast::ClassType *ct,
                                  ast::SourceLocation loc);

  /// The signature of @p method of @p owner (a class or a struct) as a
  /// MethodDecl with @p flags, its annotations resolved and written back;
  /// nullptr if one does not resolve.  @p overridden is the superclass
  /// method it overrides, if any.  A mistake that leaves the signature
  /// usable (an override that does not match) is reported and clears @p ok.
  /// One refused is recorded in RefusedMethods.
  ast::MethodDecl *declareMethod(ast::FuncDecl *method, ast::Type *owner,
                                 const ast::MethodDecl *overridden,
                                 uint16_t flags, bool &ok);
  ast::MethodDecl *resolveMethodDecl(ast::FuncDecl *method, ast::Type *owner,
                                     const ast::MethodDecl *overridden,
                                     uint16_t flags, bool &ok);

  /// Phase 4 for the `impl` blocks of @p cd's class: their methods join it.
  /// Those of the block @p only alone, when given.
  bool populateImplMethods(ast::ClassDecl *cd, ast::ClassType *ct,
                           const ast::ImplDecl *only = nullptr);
  /// The same for @p ed's enum (SemaEnum.cpp, #578): an enum takes the
  /// methods of its `impl` blocks as a struct does, with no `__init__` and
  /// no `__deinit__`.
  bool populateImplMethods(ast::EnumDecl *ed, ast::EnumType *et,
                           const ast::ImplDecl *only = nullptr);
  /// Phase 4 for every enum of @p tu: populateImplMethods for each.
  bool populateEnums(ast::TranslationUnit *tu);
  /// Whether @p fn, a `__deinit__` of @p owner, is declared as one is (#378):
  /// a class's plain `fn` with no parameters, no result and a body.
  bool checkDeinitDecl(const ast::FuncDecl *fn, const ast::Type *owner);

  /// Give @p cd, which declares no `__init__`, the default one: it takes the
  /// superclass constructor's arguments and then one per field of the class,
  /// passes the former to `__super__` and stores each of the latter.
  bool declareDefaultInit(ast::ClassDecl *cd, ast::ClassType *ct);
  /// That default `__init__` of @p ct, at @p loc, not declared yet.
  ast::FuncDecl *defaultInit(ast::ClassType *ct, ast::SourceLocation loc);

  /// The constructor of @p ct does nothing: it is the default `__init__` of
  /// a class with no fields, and so are its superclasses'.  An `__init__` of
  /// a subclass need not call it.  Remembered for each class while no type
  /// changes (ast::typeChanges: a late `__init__` replaces a default one),
  /// so a chain of n classes costs no walk up the chain each.
  bool doesNothing(const ast::ClassType *ct) const;
  mutable std::unordered_map<const ast::ClassType *, bool> DoNothing;
  mutable uint64_t DoNothingChanges = ~uint64_t{0};

  /// Report that @p cls's superclass @p super, which names no class, is not
  /// defined, or what it is instead: a struct, a trait, a builtin type, a
  /// type parameter of @p tmpl (the template @p cls is an instance of, or
  /// null), ...  A private import's name, or a failed import's, is not
  /// reported again.
  void reportUndefinedSuperclass(const std::string &super,
                                 const std::string &cls,
                                 const ast::ClassDecl *tmpl,
                                 ast::SourceLocation loc);

  /// What the instances of a class declaration derive from, by name, up
  /// its generic superclasses (`class W<T> extn Base<T>`), which are known
  /// only per instance.
  struct TemplateAncestry {
    /// The generic classes of the superclasses written with type
    /// arguments, nearest first.
    std::vector<const ast::ClassDecl *> Templates;
    /// The first superclass with no type arguments, by name ("" for none).
    std::string ClassName;
    /// The chain runs into a template whose superclass was lost: a cycle,
    /// reported (checkTemplateSuperclassCycles).
    bool Lost = false;
  };
  TemplateAncestry templateAncestry(const ast::ClassDecl *cd) const;
  /// Whether an instance of template @p tmpl may be a subclass of @p ct:
  /// @p ct is an instance of a template on its chain (whichever arguments
  /// the program gives), or a superclass of its first class that is not
  /// generic.
  bool derivesFrom(const ast::ClassDecl *tmpl, const ast::ClassType *ct) const;
  /// Report each generic class of @p tu whose chain of superclasses comes
  /// back to it (`class A<T> extn B<T>`, `class B<T> extn A<T>`), and put
  /// the generic classes of the cycle in SuperclassLost.
  void checkTemplateSuperclassCycles(const ast::TranslationUnit *tu);
  /// `class C extn Base<int>` and an instance of `class W<T> extn Base<T>`
  /// (@p tmpl, null for a class that is not generic): instantiate the
  /// superclass @p cd writes and make it @p ct's.  False, reported, when
  /// it is no generic class, a final one, or @p ct's own subclass.
  bool resolveGenericSuperclass(ast::ClassDecl *cd, ast::ClassType *ct,
                                const ast::ClassDecl *tmpl);
  /// The `__init__` template @p tmpl writes (null for the default one), and
  /// the names its parameter types give the type parameters: the class's,
  /// or those of the `impl` block it is in.
  std::pair<const ast::FuncDecl *, const std::vector<const std::string *> *>
  templateInit(const ast::ClassDecl *tmpl) const;
  /// Append the parameter types of @p tmpl's default `__init__`, by the
  /// class's names for its type parameters: its superclass constructor's
  /// (a generic superclass's with this class's arguments in), then its
  /// fields'.
  void defaultInitParams(const ast::ClassDecl *tmpl,
                         std::vector<ast::Type *> &out, unsigned depth = 0);

  /// `x: int, s: Str`: the parameters of @p fn, for a diagnostic.
  static std::string paramList(const ast::FuncDecl *fn);

  /// Reject an `__init__` in a class body: it goes in an `impl` block.
  bool rejectBodyInits(ast::TranslationUnit *tu);

  /// `destroy` names a class's compiler-generated destructor, and a struct
  /// has none: a method or `static fn` @p fn of @p owner (its class body's
  /// or an `impl` block's) named so is reported, and true returned.  So
  /// are the other names the compiler keeps, `__super__` among them (a
  /// generic type's is reported of its template, and its instance keeps
  /// it: false).
  /// Reports @p name when the compiler makes a member of the name
  /// (names::compilerMemberRole: `destroy`, `__walk`, `__parent`), declared
  /// in @p owner; whether the name is free.
  bool checkNotCompilerMember(const std::string &name, ast::SourceLocation loc,
                              const ast::Type *owner);
  bool rejectReservedDestroy(const ast::FuncDecl *fn, ast::Type *owner);
  /// The error for a member named `__super__` declared in @p kind
  /// '@p owner'.
  void reportReservedSuper(const ast::FuncDecl *fn, std::string_view kind,
                           const std::string &owner);

  /// Report each field of this module's generic class, struct or enum
  /// @p tmpl (a variant's too) named like a type, once, at the field: its
  /// first instantiation asks (populateClassType, populateStructType), and
  /// after the declarations every template does, so one never instantiated
  /// is checked too.  An instantiation leaves such a field out as a
  /// follow-on of that error.
  void checkTemplateFieldNames(const ast::Decl *tmpl);
  /// The local template @p tmpl, or nullptr for another module's (whose
  /// fields its module checked) and for none.
  const ast::Decl *localTemplate(const ast::Decl *tmpl) const {
    return tmpl && !foreignOrigin(tmpl) ? tmpl : nullptr;
  }
  /// The templates checkTemplateFieldNames looked at.
  std::unordered_set<const ast::Decl *> TemplateFieldsChecked;

  /// What each of the module's own types implements by an `impl Trait for`
  /// block or an `is` entry, recorded before any type is laid out: so a
  /// bound that an instance named in a field asks of a type is answered by
  /// what the type declares, wherever either is declared (#417).  A bare
  /// trait only: one with type arguments is recorded where its block is
  /// checked, as their resolution may make an instance.  checkTraitImpl
  /// takes a block's record back while it checks the block.
  void recordConformances(const ast::TranslationUnit *tu);
  /// Records ahead what the block @p im says @p ty implements, when that
  /// is a trait the type has by saying so, or opts out of
  /// (recordConformances, and an instance's blocks before the module's are
  /// checked).
  void recordAhead(const ast::ImplDecl *im, const ast::Type *ty);
  /// Set once recordConformances has run: what a type of the module says
  /// it implements is recorded from then on.
  bool ConformancesRecorded = false;
  /// Check that every `impl` block names a class or a struct of this
  /// module, and make its `static fn`s the module's functions `Type::name`.
  bool checkImplDecls(ast::TranslationUnit *tu);

  // -- Structs (SemaStruct.cpp, docs/language/11-structs.md)
  //
  // A struct is a value type with named fields and the methods of its `impl`
  // blocks; its type is an ast::StructType, a TupleType by its name.  Its
  // declaration goes through the same phases as a class's: the name, a
  // registered stub (so that class fields and signatures can name it), its
  // fields and methods, its constructor, and last its method bodies.

  /// Phases 1-2: check the struct names and register a stub for each.
  bool declareStructs(ast::TranslationUnit *tu);
  /// Phases 3-4: resolve the fields (in an order where every struct a field
  /// holds comes first, so a struct that contains itself is reported), the
  /// `impl` methods, the `__init__` (the default one when none is written)
  /// and the constructor function.
  bool populateStructs();
  bool populateStructType(ast::StructDecl *sd, ast::StructType *st);
  /// Phase 4 for the `impl` blocks of @p sd's struct: their methods join it.
  /// Those of the block @p only alone, when given.
  bool populateImplMethods(ast::StructDecl *sd, ast::StructType *st,
                           const ast::ImplDecl *only = nullptr);
  /// Give @p sd, which declares no `__init__`, the default one: one
  /// parameter per field, in order, stored into the field.
  bool declareDefaultInit(ast::StructDecl *sd, ast::StructType *st);
  /// That default `__init__` of @p st, at @p loc, not declared yet.
  ast::FuncDecl *defaultInit(ast::StructType *st, ast::SourceLocation loc);
  /// Register the constructor function `Name(...)`; @p again replaces the
  /// one it has (joinLateImpls).
  void declareConstructor(ast::StructDecl *sd, ast::StructType *st,
                          bool again = false);
  /// Phase 5: the method bodies, over SortedStructs.
  bool checkStructBodies();
  /// The method bodies of a value type: @p owner is its type, @p methods
  /// the methods its `impl` blocks gave it.
  bool checkValueBodies(ast::Type *owner,
                        const std::vector<ast::FuncDecl *> &methods);
  /// The body of @p method, a method of the class, struct or enum @p owner,
  /// checked as one of its own.  One whose result is inferred (#480) takes
  /// the type of its expression (inferredMethodResult).
  bool checkMethodBody(ast::FuncDecl *method, ast::Type *owner);
  /// The same, where its type's bodies are checked: once, for one whose
  /// result is inferred (a call may have checked it first).
  bool checkMethodBodyOnce(ast::FuncDecl *method, ast::Type *owner);
  /// The checked @p method's inferred result type, checked as a written one
  /// is and written back (to it and its MethodDecl); nullptr after an error.
  ast::Type *inferredMethodResult(ast::FuncDecl *method, ast::Type *owner);
  /// Report a `static fn` of an enum named like one of its variants: the
  /// function `E::name` is how the variant is written (#578).
  void errorStaticNamedLikeVariant(const ast::FuncDecl *fn,
                                   const std::string &owner);
  /// The bodies of the `impl` methods of the enum @p node (its own, or an
  /// instantiation's, which checkPendingInstantiationBodies checks).
  /// visitEnumDecl is the declaration pass; this one is phase 5.
  bool checkEnumMethodBodies(ast::EnumDecl *node);
  /// Phase 5 for every enum of @p tu: the bodies of its `impl` methods.
  bool checkEnumBodies(ast::TranslationUnit *tu);
  /// The module's structs declareStructs registered, in source order.
  std::vector<ast::StructDecl *> DeclaredStructs;
  /// `struct 'P'`, or for the struct of an enum's variant's fields
  /// `variant 'V' of enum 'E'`.
  static std::string describeStruct(const ast::StructType *st);
  /// The structs of the module's enums' variants' fields (`E::V`), by enum
  /// name: a struct that holds the enum holds them in place.
  StringMap<std::vector<std::string>> EnumPayloadStructs;
  /// The structs in the order populateStructs resolved them: every struct
  /// before the structs that hold it.
  std::vector<ast::StructDecl *> SortedStructs;

  // -- Generic structs: templates and instantiations, as for classes
  // (registerGenericTemplates registers them, resolveType and
  // resolveGenericCall instantiate them).

  /// Struct templates declared by this module (and, qualified, imported),
  /// by name.
  StringMap<ast::StructDecl *> StructTemplates;
  /// Instantiation cache by canonical instantiation name; nullptr records a
  /// failure.
  StringMap<ast::StructType *> StructInstantiations;
  /// What an instantiated StructType was made from (for inference through
  /// `Pair<T>` parameters).
  struct StructInstantiationInfo {
    const ast::StructDecl *Template;
    std::vector<ast::Type *> Args;
  };
  std::unordered_map<ast::StructType *, StructInstantiationInfo>
      StructInstantiationInfos;
  /// What @p st was instantiated from: an instantiation made here, or one
  /// an imported module made of a template this module sees.  nullptr for
  /// any other struct.
  const StructInstantiationInfo *structInstantiationInfo(ast::StructType *st);
  /// Instantiate struct template @p name with canonical @p args, or return
  /// the cached instantiation.  Registers the struct (stub, fields, `impl`
  /// methods, constructor) immediately and queues its bodies.  Returns
  /// nullptr after reporting an error.  @p written is the type application
  /// whose written arguments @p args are (writtenArgParams), if any.
  ast::StructType *instantiateStruct(const std::string &name,
                                     const std::vector<ast::Type *> &args,
                                     ast::SourceLocation loc,
                                     const ast::ASTNode *written = nullptr);
  /// Whether a value of @p ty holds a @p target in place: it is one, or a
  /// tuple, a struct, an enum, a result or a set value holding one.
  /// @p target is a struct being populated, which no settled and closed
  /// struct holds.
  bool holdsStruct(const ast::Type *ty, const ast::StructType *target);
  /// Records @p st, whose fields are all resolved (SettledStructs).
  void settleStruct(const ast::StructType *st);
  /// The structs whose fields are all resolved, each true when it is closed:
  /// every struct it holds in place is settled and closed too, so nothing it
  /// holds can change.
  std::unordered_map<const ast::StructType *, bool> SettledStructs;
  /// Instantiated structs in creation order (injectInstantiations).
  std::vector<ast::StructDecl *> InstantiatedStructDecls;
  std::vector<ast::StructDecl *> ForeignInstantiatedStructDecls;
  /// Instantiations of other modules' enum templates, which this module
  /// checks and the lowering emits once per program
  /// (SemaContext::ForeignEnums).
  std::vector<ast::EnumDecl *> ForeignInstantiatedEnumDecls;

  // -- Generic enums: templates and instantiations, as for structs
  // (registerGenericTemplates registers them; resolveType and a variant
  // with its type arguments, written or inferred, instantiate them).

  /// Enum templates declared by this module (and, qualified, imported), by
  /// name.
  StringMap<ast::EnumDecl *> EnumTemplates;
  /// Instantiation cache by canonical instantiation name; nullptr records a
  /// failure.
  StringMap<ast::EnumType *> EnumInstantiations;
  /// What an instantiated EnumType was made from (for inference through
  /// `Maybe<T>` parameters).
  struct EnumInstantiationInfo {
    const ast::EnumDecl *Template;
    std::vector<ast::Type *> Args;
  };
  std::unordered_map<ast::EnumType *, EnumInstantiationInfo>
      EnumInstantiationInfos;
  /// What @p et was instantiated from: an instantiation made here, or one
  /// an imported module made of a template this module sees.  nullptr for
  /// any other enum.
  const EnumInstantiationInfo *enumInstantiationInfo(ast::EnumType *et);
  /// Instantiate enum template @p name with canonical @p args, or return
  /// the cached instantiation.  Registers the enum and its variants' fields
  /// (the structs `Maybe<int>::Just`) immediately.  Returns nullptr after
  /// reporting an error.  @p written as for instantiateStruct.
  ast::EnumType *instantiateEnum(const std::string &name,
                                 const std::vector<ast::Type *> &args,
                                 ast::SourceLocation loc,
                                 const ast::ASTNode *written = nullptr);
  /// The module's own instantiations, in creation order: they join the
  /// module's enums (injectInstantiations), which its interface exports.
  std::vector<ast::EnumDecl *> InstantiatedEnumDecls;
  /// The type a variant of a generic enum written without its type
  /// arguments (`Maybe::Nothing`, `Maybe::Just(1)`) flows into (set by
  /// visitExpecting): an instantiation of its template gives them.
  ast::Type *VariantExpectation = nullptr;
  /// The type a method call flows into (set by visitExpecting), for a
  /// generic method whose own type parameters its arguments leave open
  /// (#353).  By the call's node, taken when that call is checked: the
  /// links of its receiver are typed before it, and each may be a call that
  /// would take a slot shared with them for its own.
  std::unordered_map<const ast::Expr *, ast::Type *> MethodExpectations;
  /// Whether @p name is a class, struct or function template.
  bool isTemplate(const std::string &name) const {
    return ClassTemplates.count(name) || StructTemplates.count(name) ||
           FuncTemplates.count(name);
  }
  /// Whether @p name is `Tmpl::member`, a function of the `impl` block of a
  /// class, struct or enum template (`Box<int>::of(1)`, resolveGenericCall).
  bool isTemplateStatic(const std::string &name) const {
    const size_t sep = name.rfind("::");
    if (sep == std::string::npos)
      return false;
    const std::string owner = name.substr(0, sep);
    return ClassTemplates.count(owner) || StructTemplates.count(owner) ||
           EnumTemplates.count(owner);
  }
  /// The size in bytes of a value of @p ty held in place, as the lowering
  /// lays it out (ModuleLowering::memLayout); 8 for a reference.
  static int64_t valueSize(const ast::Type *ty);
  /// Split the canonical instantiation name @p name (`Tmpl<arg1, arg2>`)
  /// into the template's name and its arguments, resolved in this context;
  /// false when it is not one or an argument does not resolve.
  bool parseInstantiationName(const std::string &name, std::string &base,
                              std::vector<ast::Type *> &args);
  /// Why the instance @p instName has no method @p member (no `static fn`,
  /// with @p statics) although its template declares one: each `impl` block
  /// that has it, a trait's too, has a bound the instance's arguments do not
  /// meet (`get` of `impl List<T is Copyable>` on a `List<Node>`), or was
  /// refused where it is written (RejectedBlocks).  The text after "no
  /// method ... on type ...": "" when no block has the member, or one that
  /// has it is the instance's.  Reports nothing.
  std::string unmetBlockOf(const std::string &instName,
                           const std::string &member, bool statics = false);
  /// The method @p name of @p ty, a class (its own or inherited, vtable or
  /// `impl`) or a struct (`impl`); nullptr for any other type.
  static ast::MethodDecl *methodOf(ast::Type *ty, const std::string &name);
  /// @p ty when it is a value type that may declare methods (a struct or
  /// an enum), null otherwise: what methodTemplatesOf and findMethodTemplate
  /// take beside a class.
  static ast::Type *asValueType(ast::Type *ty);
  /// "class", "struct" or "enum", for a diagnostic about @p ty.
  static const char *typeKindWord(const ast::Type *ty);
  /// The same word with its article, "a struct" or "an enum".
  static std::string typeKindPhrase(const ast::Type *ty);

  /// The `impl` blocks by the name of the class they add to: an
  /// instantiation's are copies of its template's.
  StringMap<std::vector<ast::ImplDecl *>> ImplsByClass;
  /// The `impl` blocks of the module's generic classes and structs, by
  /// template.
  std::unordered_map<const ast::Decl *, std::vector<ast::ImplDecl *>>
      TemplateImpls;
  /// The blocks of those that were refused where they are written
  /// (registerGenericTemplates): they join no instance.
  std::unordered_map<const ast::Decl *, std::vector<const ast::ImplDecl *>>
      RejectedBlocks;
  /// @p im as it is written, `impl Conv<Undefined> for Box<T>` or
  /// `impl Box<T is Nope>`; an `is` entry's as `is Conv<[T]>`.
  std::string writtenBlock(const ast::ImplDecl *im) const;
  /// Why @p ty does not implement @p trait when a block of its template
  /// that would give it was refused (RejectedBlocks, or RefusedImpls by
  /// checkBlockTraits): "'impl Conv<Undefined> for Box<T>' has an error";
  /// "" otherwise.
  std::string refusedBlockReason(const ast::Type *ty, const std::string &trait);
  /// The type parameters of the `impl` block an instantiation's method or
  /// `static fn` was copied from, by that block's own names (`impl Box<U>`):
  /// its declaration and its body are checked with those.
  std::unordered_map<const ast::FuncDecl *,
                     const std::vector<const std::string *> *>
      ImplMethodTypeParams;
  /// Record the methods of @p copy, an instantiation's copy of @p im, there.
  void noteImplTypeParams(const ast::ImplDecl *im, const ast::ImplDecl *copy);
  /// The `impl` block (the template's) each instance method came from.
  std::unordered_map<const ast::FuncDecl *, const ast::ImplDecl *>
      ImplMethodBlocks;
  /// Set once checkImplDecls has run (see PendingTraitImpls).
  bool ImplsChecked = false;

  // -- Traits (SemaTraits.cpp)

  struct TraitInfo {
    ast::TraitDecl *Decl = nullptr;
    bool IsBuiltin = false;
    /// A requirement's signature did not resolve (reported with the trait).
    bool Erroneous = false;
  };
  /// A trait with its type arguments: `Into<int>`.
  struct TraitRef {
    const TraitInfo *Trait = nullptr;
    std::vector<ast::Type *> Args;
  };
  /// A requirement's signature for one implementation of its trait.
  struct RequiredSig {
    ast::Type *Ret = nullptr;
    /// The result's qualifier, written or its type argument's.
    ast::Qualifier RetQual;
    std::vector<ast::Type *> Params;
    /// Each parameter's qualifier, written or its type argument's (#560).
    std::vector<ast::Qualifier> ParamQuals;
    ast::ParamModes Modes;
  };
  using Subst = std::unordered_map<std::string, ast::Type *>;

  StringMap<TraitInfo> Traits;
  /// The traits each type implements itself (a class also implements its
  /// superclasses'), by canonical type.
  std::unordered_map<const ast::Type *, std::vector<TraitRef>> TraitImpls;
  /// The trait the block @p im says @p ty has by saying so, when it can be
  /// told without resolving anything: a trait of the program's (another
  /// module's template's by its hidden qualifier), or one built in that a
  /// type has by its declaration, taking no type arguments.
  std::optional<TraitRef> saidTrait(const ast::ImplDecl *im,
                                    const ast::Type *ty) const;
  /// The conformances recorded ahead (recordAhead), by block.
  std::unordered_map<const ast::ImplDecl *,
                     std::pair<const ast::Type *, TraitRef>>
      EarlyConformances;
  /// What each block checkTraitImpl recorded implements, and for which
  /// type: an error's reason quotes a requirement as the block meets it.
  std::unordered_map<const ast::ImplDecl *, std::pair<ast::Type *, TraitRef>>
      BlockTraits;
  /// Each requirement as a block meets it (checkBlockMeets), by its `Self`
  /// and the trait's arguments, none where it does not resolve: a call
  /// through a bound and an error's reason read it, so it is resolved, and
  /// reported, once.
  using RequiredFor = std::tuple<const ast::Type *, const ast::FuncDecl *,
                                 std::vector<ast::Type *>>;
  std::map<RequiredFor, std::optional<RequiredSig>> RequiredSigs;
  /// The requirement @p req with the trait's arguments @p args as @p ty's
  /// block, or a superclass's, meets it: nullptr when no block resolved it,
  /// none when it did not resolve.
  const std::optional<RequiredSig> *
  requiredSigOf(const ast::Type *ty, const ast::FuncDecl *req,
                const std::vector<ast::Type *> &args = {}) const;
  /// The methods whose signatures were refused (declareMethod), by type: a
  /// requirement one would have met asks nothing more of it (#556).
  std::set<std::pair<const ast::Type *, std::string>> RefusedMethods;
  /// The methods written in a class body, which take no type parameters of
  /// their own (traitTypeAdvice).
  std::unordered_set<const ast::FuncDecl *> ClassBodyMethods;
  /// The generic members (#353) refused where they are declared
  /// (checkMethodTemplate), by the name of their type or template: their
  /// calls are follow-ons.
  std::set<std::pair<std::string, std::string>> RefusedMemberTemplates;
  /// Whether @p member of @p owner, a type or an instance of a template, is
  /// one of RefusedMemberTemplates.
  bool isRefusedMemberTemplate(const std::string &owner,
                               const std::string &member) const;
  /// The type `Self` names while a method's signature is resolved (in its
  /// body, the class or struct being checked), and while a free function or
  /// a `static fn` is declared or checked (its type, none for a free
  /// function).
  ast::Type *SelfType = nullptr;
  /// Set while a free function or a `static fn` is declared or checked:
  /// `Self` is SelfType alone there, not the class of a method body the
  /// declaration was reached from.
  bool SelfFixed = false;
  /// The type `Self` names here, or nullptr.
  ast::Type *selfTypeHere() const;
  /// The class, struct or enum whose `static fn` @p fn is (`P::make`,
  /// `Box<int>::of`), or nullptr for a free function.
  ast::Type *staticFnOwner(const ast::FuncDecl *fn) const;
  /// @p name with a leading `Self` spelled as the type it names (`Self` is
  /// `P`, `Self::make` is `P::make`), interned; nullptr when it has none, or
  /// when `Self` names nothing here.
  const std::string *spellSelf(const std::string &name);

  /// Register the builtin trait `Showable`, which `Obj` implements.
  // -- Error results (docs/language/20-errors.md, SemaErrors.cpp)

  /// `T ! E`, `! E`: the canonical result of the annotation @p ft.
  ast::Type *resolveFallibleAnnotation(ast::FallibleType *ft,
                                       ast::SourceLocation loc,
                                       const TypeContext &context);
  /// The members written in @p written (a result's) resolved and checked:
  /// an error type each and none named twice; the canonical list, or false
  /// after an error.  @p setText says where, as messages quote it
  /// ("'int ! A | B'").
  bool resolveErrorMembers(const std::vector<ast::Type *> &written,
                           const std::string &setText, ast::SourceLocation loc,
                           const TypeContext &context,
                           std::vector<ast::Type *> &out);
  /// A requirement of a trait, resolved for an implementation's block
  /// (resolveRequirement): the trait, how many instantiations deep the
  /// block is (InstantiationStack's size), and the part of the requirement
  /// being resolved, where it is written, in which file.
  struct BlockRequirement {
    const ast::Decl *Trait = nullptr;
    size_t Depth = 0;
    std::string Part; // "parameter 'o' of method 'cv' of trait 'Conv<int>'"
    ast::SourceLocation PartLoc;
    std::string File;
    const std::vector<std::string> *Lines = nullptr;
  };
  /// A member's check that it implements Raisable, which needs the
  /// program's `impl` blocks: run now when they are known, else when they
  /// are (checkPendingRaisables).
  struct PendingRaisable {
    ast::Type *Member;
    std::string SetText;
    ast::SourceLocation Loc;
    /// The trait whose own requirement names it (checkTraitDecls), which
    /// is wrong for every block when it is not Raisable.
    const ast::Decl *Of = nullptr;
  };
  std::vector<PendingRaisable> PendingRaisables;
  bool RaisablesKnown = false;
  bool checkMemberRaisable(const PendingRaisable &p);
  bool checkPendingRaisables();
  /// Whether @p ty implements Raisable: a class or a struct with an `impl
  /// Raisable for` block (a class through a superclass's too), or an
  /// error-set value.
  bool isRaisable(ast::Type *ty);
  /// The errors a value of @p ty may be: a result's members, a set value's,
  /// or @p ty itself (a single error type).
  static std::vector<ast::Type *> errorsOf(ast::Type *ty);
  /// The member of @p set an error of type @p x goes into: itself, or a
  /// superclass of it (at most one: no two members are related); null when
  /// none.
  static ast::Type *memberInto(ast::Type *x,
                               const std::vector<ast::Type *> &set);
  /// The members of @p src that do not go into @p dst, in @p src's order.
  static std::vector<ast::Type *>
  unfitMembers(const std::vector<ast::Type *> &src,
               const std::vector<ast::Type *> &dst);
  /// The set @p set with the errors @p added in: one a member takes adds
  /// nothing, and one a member derives from replaces that member, so that
  /// no two members are related (an advised set compiles).
  static std::vector<ast::Type *>
  withMembers(std::vector<ast::Type *> set,
              const std::vector<ast::Type *> &added);
  /// Whether a function can name @p ty as an error of its result: not a
  /// type private to another module than the code's (CurrentOrigin's, in
  /// another module's template), nor, when @p publicExit, one private to
  /// that module.  In another module's template, not the importer's own
  /// type either, which that module cannot name (#558).
  bool canNameError(ast::Type *ty, bool publicExit);
  /// Whether @p src is a result or a set value that converts into @p dst
  /// (docs/language/20-errors.md, "Conversions"), or @p dst a result whose
  /// success @p src converts to.  Called by isAssignable.
  bool resultAssignable(ast::Type *dst, ast::Type *src) const;
  /// Whether a function of result type @p ty returns no value: `void`, or
  /// `! E`, whose success has none (a `return;` or the end of its body is
  /// the success).
  bool returnsNoValue(const ast::Type *ty) const {
    if (const auto *ft = ty ? ast::dyn_cast<ast::FallibleType>(ty) : nullptr)
      ty = ft->getSuccessType();
    return ty == Ctx.getVoidTy();
  }
  /// No two members of @p members related by inheritance; @p success is
  /// the result's, for the advice, and so are @p unresolved, members not
  /// resolved yet (a trait's requirement leaves those that name a
  /// parameter to each implementation: checkBoundArgument).
  bool checkUnrelatedMembers(const std::vector<ast::Type *> &members,
                             const std::string &setText, ast::Type *success,
                             ast::SourceLocation loc,
                             const std::vector<ast::Type *> &unresolved = {});
  /// `'A' and 'B'` (a list of quoted type names).
  static std::string quotedList(const std::vector<ast::Type *> &types);

  /// What an error that leaves the code being checked meets: the declared
  /// set of the function, method or lambda, and how messages name it.
  struct ErrorExit {
    enum class Kind : uint8_t {
      Outside,  ///< no function (a module-level `let`)
      Function, ///< a function, method or lambda that may declare it
      Main,     ///< `main` (core: cannot fail)
      Init,     ///< `__init__`
      Deinit,   ///< `__deinit__`
      Fixed,    ///< its set is fixed elsewhere: Reason says where
    };
    Kind K = Kind::Outside;
    /// `'load'`, `the lambda`.
    std::string Who;
    /// The result as written in messages: `-> Config ! IoError`, or empty
    /// when it returns nothing.
    std::string Arrow;
    /// The declared set (empty when the result is not a result).
    std::vector<ast::Type *> Declared;
    /// The success type (void when it returns nothing).
    ast::Type *Success = nullptr;
    /// For Fixed: `it implements 'Source.read' ('-> Str ! A | B')`.
    std::string Reason;
    /// For a trait implementation's method: the errors the set of each
    /// requirement it meets takes (of the one, or the more derived of two
    /// related members of two), which the method may declare up to.
    std::vector<ast::Type *> Ceiling;
    /// For a lambda whose function type is fixed where it goes: that
    /// type's result, which its own has to be (function types compare
    /// exactly), so the result to declare.
    ast::Type *Expected = nullptr;
    /// Its result is inferred from its expression (`fn f() => e;`): the
    /// success is that expression's type, known once it is checked.
    bool Inferred = false;
    /// Its result is part of its module's public surface (a public
    /// function, or a public method of a public type): an error it
    /// declares cannot be a private type.
    bool Public = false;
  };
  /// A method's Kind is Function here even where another rule fixes its
  /// set: limitErrorExit says which, for an error that does not fit.
  ErrorExit errorExit();
  /// Of a method's @p x: the override it is, or the requirements it meets,
  /// which fix its set (Fixed, with Reason and Ceiling).
  void limitErrorExit(ErrorExit &x);
  /// The errors @p added as the exit @p x may declare them, in @p out:
  /// each one, or where the function cannot name it (canNameError), the
  /// nearest Raisable class above it that it can name; with a ceiling
  /// (Fixed), one that goes into it.  False, with no advice to give, when
  /// one of them has none.  @p replaced: the errors passed for a base.
  bool declarableErrors(const ErrorExit &x,
                        const std::vector<ast::Type *> &added,
                        std::vector<ast::Type *> &out,
                        std::vector<ast::Type *> &replaced);
  /// The function or lambda whose body is being checked (errorExit's).
  const void *exitOwner() const;
  /// Rule 1's errors in an expression whose type is the inferred result of
  /// the function or lambda Owner (ErrorExit::Inferred), reported once that
  /// type is known (reportInferredExits), with the result it advises.
  struct InferredExitError {
    const void *Owner;
    ast::SourceLocation Loc;
    std::string Head; ///< `'A' from 'g' is not handled, and 'f' `
    std::vector<ast::Type *> Unfit;
    /// Unfit as the function may declare them (declarableErrors), with
    /// whether it can, and the ones passed for a base.
    std::vector<ast::Type *> Declarable;
    bool CanDeclare = false;
    std::vector<ast::Type *> Replaced;
  };
  std::vector<InferredExitError> InferredExitErrors;
  /// Report the InferredExitErrors of the function or lambda being checked,
  /// whose inferred result is @p result (null after an error: no advice).
  void reportInferredExits(ast::Type *result);
  /// Where a `raise` or a `try` cannot leave the code it is in (a `lock`
  /// block, a `parallel for` body): the block's word, or nullptr.
  const char *closedExit() const;
  /// The expected function type a lambda being checked has (its argument's
  /// parameter, an annotated `let`'s or field's type) and how a message
  /// says so; set by the callers that pass one.
  struct LambdaExpectation {
    ast::FunctionType *Type = nullptr;
    std::string How; ///< `passed as a '...' (parameter 'f' of 'apply')`
  };
  std::unordered_map<const ast::LambdaExpr *, LambdaExpectation>
      LambdaExpectations;
  /// Rule 1 for errors @p errs leaving from @p source (`'parseInt'`, the
  /// set's source) at @p loc; false after reporting the ones the exit does
  /// not take.
  bool checkErrorsLeave(const std::vector<ast::Type *> &errs,
                        const std::string &source, ast::SourceLocation loc);

  /// A `try` being checked: what it covers so far.  A lambda's body pushes
  /// a barrier (Try null): its calls are its own.
  struct TryFrame {
    ast::TryExpr *Try = nullptr;
    std::vector<ast::Expr *> Covered;
    std::vector<ast::Type *> CoveredTypes;
    /// It cannot leave where it is (reported at the `try`).
    bool Closed = false;
    /// A task not awaited before it was reported.
    bool TasksReported = false;
  };
  std::vector<TryFrame> TryStack;
  /// While alive, the code checked is a body of its own (a lambda's, or a
  /// function's checked in the middle of another, an instance's): no `try`
  /// around it covers its calls.
  class TryBarrier {
    Sema &S;

  public:
    explicit TryBarrier(Sema &s) : S(s) { S.TryStack.emplace_back(); }
    ~TryBarrier() { S.TryStack.pop_back(); }
    TryBarrier(const TryBarrier &) = delete;
    TryBarrier &operator=(const TryBarrier &) = delete;
  };
  /// The slot types visitExpecting passed for the expressions about to be
  /// visited, which a covered call reads (a call passed to a result-typed
  /// parameter is not unwrapped).
  std::unordered_map<const ast::Expr *, ast::Type *> CoverExpectations;
  /// ExprChecker::visit's hook: @p e of type @p ty in a `try`'s operand,
  /// a call or an `await` of a result whose value is used where a result is
  /// not expected, is covered: the success type, after rule 1 and the task
  /// check of its failure edge.
  ast::Type *coverResult(ast::Expr *e, ast::Type *ty);
  /// The source text @p loc spans, when it is on one line of the file
  /// being checked; "" otherwise.
  std::string sourceText(ast::SourceLocation loc) const;
  /// The message for a lambda `fn(x: int) => raise E();` whose body is
  /// the raise @p node, of an error of type @p ty; false after it.
  bool reportRaiseLambda(const ast::RaiseStmt *node, ast::LambdaExpr *lambda,
                         ast::Type *ty);
  /// The `try` of the place @p p that compiles, in parentheses: `(try p)`
  /// when its value is Copyable, `(try move p)` when it is a local or a
  /// by-value parameter that nothing after the statement uses (its last
  /// use), and empty otherwise.
  std::string tryOfPlaceText(const ast::Expr *p);
  // Out of line (SemaErrors.cpp), so that the recursive visitors that call
  // them keep their frames small (docs/grammar.md section 9's limits).
  /// visitExpecting's: a `try`'s operand passes a call into a result-typed
  /// slot as it is; a lambda in a function-typed slot is that type.
  void noteExpectation(ast::Expr *e, ast::Type *expected);
  /// visitCallExpr's: the lambdas passed to @p sig's function-typed
  /// parameters, each with its parameter for rule 1's reason.
  void noteLambdaArgs(const ast::CallExpr *node, const FunctionSig *sig,
                      const std::vector<ast::Type *> &paramTys);
  /// visitVarDecl's: a lambda stored in a variable of a function type.
  void noteLambdaStored(const ast::VarDecl *node, ast::Type *declTy);
  /// `==` and `!=` with a result or a set value on either side: true when
  /// it decides them, with @p out bool for two of one type (a tagged
  /// union's) and null after reporting any other pair; false otherwise.
  bool resultEquality(const ast::BinaryExpr *node, ast::Type *lhs,
                      ast::Type *rhs, ast::Type *&out);
  /// Whether a result or a set value of type @p ty compares by @p op as
  /// its carrier: its success and its errors do, nested ones included.
  bool comparesAsCarrier(ast::Type *ty, ast::BinaryOpcode op);
  /// Whether values of types @p a and @p b compare by @p op (`==`, `!=`),
  /// as visitBinaryExpr allows them: of one type (a result or a set value's
  /// carrier comparing), numbers that promote, parts differing only in
  /// their forms, related classes, two optionals of such; @p bExpr, of
  /// type @p b, a numeric literal that takes a number's type.
  bool valuesCompare(ast::Type *a, ast::Type *b, const ast::Expr *bExpr,
                     ast::BinaryOpcode op);
  /// Two types (a conditional's arms, an array literal's elements) of which
  /// one is a result or a set value the other converts into: that type, else
  /// null.
  ast::Type *joinResultArms(ast::Type *a, ast::Type *b);
  /// A method call on a result or a set value: @p out its type (null after
  /// an error) when it is one, and true; false for any other receiver.
  bool resultMethodCall(ast::MethodCallExpr *node, ast::Type *recvTy,
                        ast::Type *&out);
  /// resolveType of a result or a set value annotation.
  ast::Type *resolveResultAnnotation(ast::Type *ty, ast::SourceLocation loc,
                                     const TypeContext &context);
  /// visitReturnStmt's rule 1 for a returned result whose set is larger:
  /// true when it reported one.
  bool reportReturnedSet(const ast::ReturnStmt *node, ast::Type *valTy);
  /// visitReturnStmt's advice for an error of the function's result
  /// returned as a value (an error leaves only by `raise`): true when it
  /// reported one.
  bool reportReturnedError(const ast::ReturnStmt *node, ast::Type *valTy);
  /// The subject, as written, of the `match` whose arm binds @p binding as
  /// a borrow, where `match move` on it would compile as it stands: a
  /// variable the function owns, which nothing uses after the `match` or in
  /// its arms and which is not moved again by a loop around it; "" otherwise.
  std::string movableMatchSubject(const std::string &binding);
  /// The declaration from @p from up to the `=>` before @p value, as
  /// written, without the `=>`; "" when the source is not at hand.
  std::string textBeforeArrow(ast::SourceLocation from,
                              ast::SourceLocation value) const;
  /// A call through a bound (docs/language/20-errors.md, "Generic code"): in an
  /// instance's body, a method call @p e of type @p ty on a receiver the
  /// template writes as a type parameter bounded by a trait with that method
  /// (boundRequirement) has the requirement's result, which the
  /// implementation's converts to: as the receiver's block met it.  None,
  /// a follow-on, for a trait whose own checks failed.
  ast::Type *throughBound(ast::Expr *e, ast::Type *ty);
  /// The requirement a method call @p call of an instance's body is made
  /// through, its trait's name in @p trait: where the template writes the
  /// receiver as a type parameter (typeIsParam) bounded by a trait with
  /// that method.  Null for any other receiver, which calls its own method
  /// in the template, whatever its type in this instance.  The receiver's
  /// type parameter, where it was read (only where a bound requires the
  /// method), in @p head.  A call goes through a bound that is a trait of
  /// the program's taking no type arguments; with @p anyTrait, the
  /// requirement of any bound is found.
  const ast::FuncDecl *boundRequirement(const ast::MethodCallExpr *call,
                                        std::string *trait,
                                        const std::string **head = nullptr,
                                        bool anyTrait = false) const;
  /// How rule 1 names the source of a covered expression: `'parseInt'`.
  std::string errorSource(const ast::Expr *e) const;
  /// The source a set value bound by `e: _` came from (its match's subject's
  /// source), by binding variable key.
  std::unordered_map<std::string, std::string> SetValueSources;

  /// Rule 2's check of an expression statement of type @p ty.
  bool checkResultUsed(ast::Expr *e, ast::Type *ty);
  /// Whether the callee of @p e (a call) writes its result type with `!`,
  /// as rule 2 reads it in a template instance's body.
  bool resultWrittenFallible(const ast::Expr *e) const;
  /// Function declarations whose result type is a result not written with
  /// `!` (a `T` bound to one, in an instance).
  std::unordered_set<const ast::FuncDecl *> PlainWrittenResults;
  /// Record whether @p fn's result is written with `!` (before Sema writes
  /// the canonical type back).
  void noteWrittenResult(const ast::FuncDecl *fn);

  /// The well-formedness of a declared result @p ret (resolved) of @p fn.
  bool checkResultWellFormed(const ast::FuncDecl *fn, ast::Type *ret,
                             bool native);
  /// The result-mode match: a subject of a result or a set value.
  bool checkResultMatch(ast::MatchStmt *node, ast::Type *subjectTy);
  /// By varKey: the locals written with a type and the parameters of an
  /// instance's code, with that type (read when a call asks).
  std::unordered_map<std::string, const ast::Type *> VarAnnotation;
  /// Whether the class or struct of the variable @p e's type, in an
  /// instance's code, is the template's choice, its type arguments aside:
  /// `self`, or a local or a parameter written with it (`r: Holder<T>`, not
  /// `t: T`), or an inferred local initialized with one.  Its fields are
  /// then the ones the template names.  False for any other expression.
  bool headWritten(const ast::Expr *e) const;
  /// By varKey: the inferred locals headWritten.
  std::unordered_set<std::string> VarHeadWritten;
  /// Whether the type @p ty, a qualifier and an optional aside, is one of
  /// the instance's type arguments.
  bool isInstanceArg(const ast::Type *ty) const;
  /// The spellings of the current instance's type arguments, and what
  /// isInstanceArg found of each type asked about.
  struct InstanceSpellings {
    std::vector<ast::Type *> Args;
    bool Made = false;
    std::vector<std::string> Bare; // a qualifier and an optional aside
    std::unordered_map<const ast::Type *, bool> IsArg;
  };
  mutable InstanceSpellings Spellings;
  const InstanceSpellings &instanceSpellings() const;
  /// Record what the local or the match arm's binding @p name, declared
  /// here with the annotation @p annotation (or none, with the initializer
  /// @p init), is written as: in an instance's code only.  @p written is
  /// what its template wrote with a type parameter in the annotation
  /// (WrittenDecls), null where that is not known.
  void noteWritten(const std::string &name, const ast::Type *annotation,
                   const ast::Expr *init,
                   const ast::WrittenDecl *written = nullptr);
  /// The same for the parameter @p p, just declared in an instance's code.
  void declareParamWritten(const ast::Param &p);
  /// What the template of a copy's declaration @p decl wrote with a type
  /// parameter in its annotation (WrittenDecls): null where not known.
  const ast::WrittenDecl *writtenDecl(const void *decl) const;
  /// By varKey: the same for the parameters and the locals written with a
  /// type of an instance's code (VarAnnotation), where it is known.
  std::unordered_map<std::string, ast::WrittenDecl> VarWritten;
  /// By "Type.field": the same for the fields of an instance, and of a
  /// class or struct that is none (which names no type parameter).
  std::unordered_map<std::string, ast::WrittenDecl> FieldWritten;
  /// Note what the field @p field of @p owner (@p instance: of an
  /// instance) writes with a type parameter (FieldWritten).
  void noteFieldWritten(const std::string &owner, const ast::VarDecl *field,
                        bool instance);
  /// Whether the annotation of the variable @p key (VarAnnotation) is a
  /// type parameter of the template: by VarWritten, or else by its
  /// spelling (isInstanceArg).
  bool annotationIsParam(const std::string &key) const;
  /// The type parameter the template writes @p e's type as, a qualifier
  /// and an optional aside: a variable's annotation (`t: T`, `move t`), an
  /// element's or a field's (`p.1` with `p: (S, T)`, `self.t`), an inferred
  /// local's initializer's, or what a call, a `try` or a conditional makes
  /// (valueWritten: `id(move t)`, `id<T>(t)`, `try move r`); null where
  /// none.
  const std::string *typeIsParam(const ast::Expr *e) const;
  /// What the template writes for @p call, a call of the generic function
  /// @p fd (a template of this module, or a generic method) with the
  /// arguments @p args: its result type, with each of @p fd's type
  /// parameters replaced by what it stands for, its written type argument
  /// (`id<S>(s)`, recorded for @p call) or else what the argument of a
  /// parameter written with it writes there (valueWritten: `id(move s)`,
  /// `pass(move r)` with `fn pass<U>(r: U ! A) -> U ! A`).  An inferred
  /// result is read where it is one parameter (`fn id<U>(u: U) => u;`).
  /// @p ownerParams, the type parameters of the generic class or struct
  /// it is a method of, are @p ownerArgs, its receiver's (none where
  /// null, whatever its arguments write).
  ast::WrittenDecl genericCallWritten(
      const ast::FuncDecl *fd, const ast::Expr *call,
      const std::vector<ast::Expr *> &args,
      const std::vector<const std::string *> *ownerParams = nullptr,
      const std::vector<ast::WrittenDecl> *ownerArgs = nullptr) const;
  /// The method @p name of the generic class or struct template @p tmpl,
  /// declared in it or in one of its `impl` blocks, with the type
  /// parameters it is written with in @p params: null where none.
  const ast::FuncDecl *
  templateMethod(const ast::Decl *tmpl, const std::string &name,
                 const std::vector<const std::string *> *&params) const;
  /// What the template writes for the type arguments of @p recv, a value
  /// of a generic class's or struct's instance: `self`'s (or a value
  /// written `Self`) are its parameters, another value's as its record
  /// writes them (`b: Box<S>`, `Box(move s)`); none where not known.
  std::optional<std::vector<ast::WrittenDecl>>
  receiverArgs(const ast::Expr *recv) const;
  /// What the template writes for @p c, a call of a generic class's or
  /// struct's constructor: the class with its type arguments, written or
  /// made by its arguments (`Box(move s)` is a `Box<S>`); nothing where
  /// neither says.
  ast::WrittenDecl constructorWritten(const ast::CallExpr *c) const;
  /// The template of @p ty, a generic class's or struct's instance
  /// (`Box<G>`), a qualifier aside: null where none.
  const ast::Decl *genericTemplateOf(const ast::Type *ty) const;
  /// @p rec, the record of a field of @p owner, a generic class's or
  /// struct's instance (FieldWritten), with each of its template's
  /// parameters replaced by the same of @p args, its receiver's type
  /// arguments (none where null).
  ast::WrittenDecl inClassArgs(const ast::WrittenDecl &rec,
                               const ast::Type *owner,
                               const std::vector<ast::WrittenDecl> *args) const;
  /// The same for @p c, a call of a template of this module or of a
  /// generic `static fn`; nothing for any other call.
  ast::WrittenDecl templateCallWritten(const ast::CallExpr *c) const;
  /// The same for @p c, a call of a `static fn` of a generic class or
  /// struct, its owner's type arguments written (`Box<S>::make(move s)`).
  ast::WrittenDecl ownerStaticWritten(const ast::CallExpr *c) const;
  /// The same for @p m, a call of a generic method; for a call through a
  /// bound (boundRequirement), the requirement's result, `Self` written
  /// as the receiver is (`s.dup()` with `fn dup() -> Self`); nothing for
  /// any other call.
  ast::WrittenDecl methodCallWritten(const ast::MethodCallExpr *m) const;
  /// The type parameters and their bounds of the template being
  /// instantiated (InstantiatingTemplates), left as they are where it has
  /// none; in a method of a class's or struct's `impl` block, the block's
  /// own bounds, by the same positions, in @p block (`impl
  /// List<T is Cloneable>`; left as it is elsewhere).
  void instanceParamBounds(const std::vector<const std::string *> *&params,
                           const ast::TypeParamBounds *&bounds,
                           const ast::TypeParamBounds **block = nullptr) const;
  /// Whether the template being instantiated bounds its type parameter
  /// @p param by one of @p traits.
  bool paramBoundBy(const std::string &param,
                    std::initializer_list<const char *> traits) const;
  /// By an instance's lambda whose result is inferred from one `return`
  /// (`fn(y: S) => y`): what that value writes, read in its body.
  std::unordered_map<const ast::LambdaExpr *, ast::WrittenDecl>
      LambdaResultWritten;
  /// The record of the variable @p name (VarWritten, VarElementWritten):
  /// null where none.
  const ast::WrittenDecl *varWritten(const std::string &name) const;
  /// By varKey: the inferred locals typeIsParam a type parameter, read from
  /// their initializers (interned names).
  std::unordered_map<std::string, const std::string *> VarHeadParam;
  /// By varKey: what the value an inferred local was initialized with
  /// writes, where it has parts (valueWritten): the elements of a tuple or
  /// an array literal, or of a value the template writes.
  std::unordered_map<std::string, ast::WrittenDecl> VarElementWritten;
  /// What the template writes for the value @p e makes, read now, in the
  /// scope it is in: a tuple literal's elements and an array literal's
  /// element (what each of its elements writes alike), each by this; a
  /// call of a template (templateCallWritten), of a function value or a
  /// lambda written with a result, a `try`'s success, and a conditional's
  /// two branches alike; a value it writes as a whole (writtenPart), as
  /// that writes it; the type parameter it is (typeIsParam), with no
  /// parts, otherwise.
  ast::WrittenDecl valueWritten(const ast::Expr *e) const;
  /// valueWritten's records, by expression, with the type each had: read
  /// once each, as a chain of calls reads its receivers in turn (each
  /// call's receiver again, through a bound or a class's method, would
  /// be quadratic or worse).  Cleared wherever a variable's or a field's
  /// record changes (forgetValuesWritten).
  struct ValueWrittenEntry {
    const ast::Type *Type;
    ast::WrittenDecl Written;
  };
  mutable std::unordered_map<const ast::Expr *, ValueWrittenEntry>
      ValuesWritten;
  /// valueWritten, read again.
  ast::WrittenDecl valueWrittenNow(const ast::Expr *e) const;
  /// Forget ValuesWritten: a record it was read by has changed.
  void forgetValuesWritten() { ValuesWritten.clear(); }
  /// Note what the variable @p name a destructuring declares here writes,
  /// the element @p index of @p value (valueWritten): its type parameter
  /// (VarHeadParam) and parts (VarElementWritten), or that its class is the
  /// template's (VarHeadWritten).
  void noteDestructured(const std::string &name, const ast::Expr *value,
                        size_t index);
  /// Note what the binding @p name of an `e: _` arm on @p subject writes:
  /// the subject's success where it holds exactly the value (@p value),
  /// a result of it where it holds the value and errors (@p result), and
  /// nothing of a parameter where it holds errors only.
  void noteWildcardWritten(const std::string &name, const ast::Expr *subject,
                           bool value, bool result);
  /// What the template writes for @p e, a variable or a part of one, its
  /// elements and the fields of values whose class it writes (`p.0`,
  /// `xs[i].1`, `self.h`, `self.b.t`): the record of the variable's
  /// annotation (VarWritten, VarElementWritten), then of each field
  /// (FieldWritten), followed down the elements as far as it writes them,
  /// with @p whole set where that is to @p e itself; none where none is.
  /// A field's record is read with its receiver's type arguments
  /// (inClassArgs): `b.t` with `b: Box<S>` is an `S`.
  std::optional<ast::WrittenDecl> writtenPart(const ast::Expr *e,
                                              bool *whole = nullptr) const;

  /// The pending `e: _` arms' binding types (rule 3 reads whether one may
  /// hold the success), by binding variable key.
  std::unordered_map<std::string, ast::Type *> WildcardSuccess;
  /// Set by privateTypeIn: the private type it found is a member of an
  /// error set (a message says "its error set").
  bool PrivateInErrorSet = false;

  void registerBuiltinTraits();
  /// Register the module's traits by name (their signatures are checked by
  /// checkTraitDecls, once classes can be named).
  bool declareTraits(ast::TranslationUnit *tu);
  bool checkTraitDecls(ast::TranslationUnit *tu);
  /// Check @p fn, a requirement of the trait @p traitName, for what no
  /// implementation changes, with `Self` and the trait's type parameters,
  /// @p params, as parameters (no stand-in is put for one): a type that
  /// names none of them resolves, and one that names one is checked by
  /// checkBoundArgument, as a bound's type argument is.  What the rest is
  /// is each implementation's, with its `Self` and its trait's arguments
  /// (checkTraitImpl).  False after reporting the first that is wrong.
  bool checkRequirement(const ast::FuncDecl *fn, const StringSet &params,
                        const std::string &traitName);
  /// @p fn's signature with @p subst applied (`Self` and the trait's type
  /// parameters); false after reporting a type that does not resolve.  For
  /// an implementation's block, @p block is where it is and @p trait the
  /// trait's declaration: what is wrong is reported there, with a note at
  /// the part of the requirement it is in (ResolvingRequirement).  Else
  /// where the requirement writes it.
  bool resolveRequirement(const ast::FuncDecl *fn, const Subst &subst,
                          const std::string &traitName, RequiredSig &out,
                          ast::SourceLocation block = {},
                          const ast::Decl *trait = nullptr);
  /// The trait the annotation @p ref names, given as many type arguments
  /// as it takes; nullptr after reporting at @p loc why not.  Resolves no
  /// type argument.  @p block is the `impl` block whose type parameters
  /// are named where @p ref is written, as its trait or a bound of one of
  /// its methods: a type parameter of the block that no trait is named like
  /// is reported as one, and as the block's trait written bare (`impl T for
  /// Box<T>`, not `impl T<int> for Box<T>`), one that a trait is named like
  /// too.  @p declaring is the template or generic member whose bounds
  /// @p ref is one of: a type parameter of its own that no trait is named
  /// like is reported as one too (`'T' is a type parameter of 'f'`).
  const TraitInfo *lookUpTrait(ast::Type *ref, ast::SourceLocation loc,
                               const ast::ImplDecl *block = nullptr,
                               const ast::Decl *declaring = nullptr);
  /// Whether @p name, as a trait, is a built-in trait's name of 0.3 (`Show`)
  /// that no trait or type of the module has; reported at @p loc then,
  /// with the name the trait has now.
  bool reportRenamedTrait(const std::string &name, ast::SourceLocation loc);
  /// The trait the annotation @p ref names (`Showable`, `Into<T>` with @p subst
  /// applied); nullopt after an error.  @p block as for lookUpTrait, and
  /// @p method the method or `static fn` of it whose bound @p ref is: the
  /// type arguments are written in that method (TypeContext::function),
  /// or, with no method, in a block's trait (TypeContext::noTypeParam).
  std::optional<TraitRef>
  resolveTraitRef(ast::Type *ref, const Subst &subst, ast::SourceLocation loc,
                  const ast::ImplDecl *block = nullptr,
                  const ast::FuncDecl *method = nullptr);
  static std::string traitRefName(const TraitRef &tr);
  /// Whether @p a and @p b are the same trait with the same type arguments.
  static bool sameTraitRef(const TraitRef &a, const TraitRef &b);
  /// Whether the trait annotation @p ref names a built-in trait (`Showable`,
  /// `Hashable`, `ValueType`): the same trait in every module.
  bool namesBuiltinTrait(const ast::Type *ref) const;
  /// The trait name the annotation @p ref spells (`Named` of `Named<T>`);
  /// "" for an annotation that names no trait.
  static std::string traitAnnotationName(const ast::Type *ref);
  /// The type whose implementation of @p tr @p ty has (itself or, for a
  /// class, a superclass); nullptr if it does not implement it.
  const ast::Type *traitImplOwner(ast::Type *ty, const TraitRef &tr);
  /// What an `impl TRAIT for` block may say whatever its type is: only
  /// `Sendable` is opted out of (`impl !Sendable for T;`), by the standard
  /// library and with no methods, and neither `Copyable` nor `Sendable` is
  /// implemented.  @p trait is the trait as written, @p builtin whether it
  /// is a built-in one, and @p what the type ("struct 'Handle'").
  /// Block @p im, `impl !Copyable for T;` or an entry `!Copyable`, opts
  /// @p ty out of built-in @p trait (checkImplForm checked the trait):
  /// recorded, unless a class cannot (`Equatable` and `Showable` it has
  /// through `Obj`; `Cloneable` a superclass has).
  bool checkOptOut(const ast::ImplDecl *im, ast::Type *ty,
                   const std::string &trait);
  /// A trait a type of the module both implements and opts out of, by the
  /// blocks of @p tu (an entry of a class or a struct is one) and the `is`
  /// lists of the enums among @p decls: `Copyable` also when it opts out
  /// of `Cloneable`, and `Hashable` of `Equatable`.
  bool checkOptOutConflicts(const ast::TranslationUnit *tu,
                            const std::vector<const ast::Decl *> &decls);
  /// The blocks reported already, not checked again: one that implements a
  /// trait its type opts out of (checkOptOutConflicts), a template's for
  /// each instance too, and one whose derived `clone` is a second
  /// (populateImplMethods).
  std::unordered_set<const ast::ImplDecl *> RefusedImpls;
  bool checkImplForm(const ast::ImplDecl *im, const std::string &trait,
                     bool builtin, const std::string &what);
  /// Why @p im, a block of @p trait (@p builtin, or not), is wrong in its
  /// form for every type, @p what (`class 'Box<T>'`): an opt-out of a trait
  /// no structure gives, or with methods, or a block of a trait a type has
  /// by what it holds or is; "" when it is not.  @p at is where to say so.
  /// checkImplForm reports it; decodeTemplates refuses a file that has one.
  static std::string implFormError(const ast::ImplDecl *im,
                                   const std::string &trait, bool builtin,
                                   const std::string &what,
                                   ast::SourceLocation &at);
  /// Why @p im has a `__deinit__` it cannot have: in a block with bounds,
  /// which only some instances have (#378); "" when it has none.  @p at is
  /// the `__deinit__`.
  static std::string conditionalDeinitError(const ast::ImplDecl *im,
                                            const ast::FuncDecl *&at);
  /// Check the trait of @p im, an `impl Trait for` block of a template
  /// (`impl Conv<int> for Box<T>`): it names a trait, with as many type
  /// arguments as it takes, and each argument names types there are.  No
  /// instance changes that, so a block that fails is reported here, once,
  /// at the block; it is no part of the template, and joins none of its
  /// instances.  Nothing is resolved here, so nothing is instantiated: what
  /// an argument is as a type is checkBlockTraits' and each instance's
  /// (checkTraitImpl).
  bool checkImplTrait(const ast::ImplDecl *im);
  /// The traits of the module's templates' blocks, each once, at its block,
  /// once every type of the module is declared and before any instance's
  /// copy is checked: what no instance changes (`Conv<Other<Node>>`,
  /// `Conv<[T]>`), as a bound's are (checkBoundTrait).  A block that fails
  /// is refused (RefusedImpls): its copies are follow-ons.
  bool checkBlockTraits();
  /// Whether every name in the type annotation @p ann names a type: one of
  /// @p params, a class of the module, a type that resolves by its name,
  /// or a template given as many type arguments as it takes.  Reports at
  /// @p loc, as @p context, the first that does not.  Instantiates nothing.
  bool namesTypes(ast::Type *ann, const StringSet &params,
                  ast::SourceLocation loc, const TypeContext &context);
  /// Whether @p name is a generic class, struct or enum that takes @p args
  /// type arguments; reports at @p loc why not.  Instantiates nothing.
  bool namesTemplate(const std::string &name, size_t args,
                     ast::SourceLocation loc);
  /// Check the bounds of @p im, an `impl` block of a template
  /// (`impl List<T is Cloneable>`, `impl Box<T is Named>`): each is a trait,
  /// with as many type arguments as it takes, made of the block's parameters
  /// and the module's types.  No instance changes what a bound names, so one
  /// that names nothing is reported here, once, however many instances there
  /// are; its block is no part of the template, and joins none of them.
  bool checkImplBounds(const ast::ImplDecl *im);
  /// Whether the type arguments @p args of an instance meet the bounds of
  /// its template's `impl` block @p im (`impl List<T is Cloneable>`), which
  /// is part of the instance only then.  Reports nothing: it is asked once
  /// for each instance.
  bool implBoundsHold(const ast::ImplDecl *im,
                      const std::vector<ast::Type *> &args);
  /// Whether @p ty has a text: implements the builtin `Showable`, whose
  /// `toString()` the print functions call.  A number, bool, char and
  /// object have one; a tuple, struct, enum or optional has one when every
  /// element, field, variant field or value does, so one holding a function
  /// value (which has none) has none.  Every rule about which types show
  /// themselves asks this.  When it has none, @p why (if given) says which
  /// part has none, from @p ty down ("field 'f' has type '(int) -> int'"),
  /// or is empty for a type without parts.
  bool hasText(ast::Type *ty, std::string *why = nullptr);
  /// The aggregates one hasText question looks into: the ones it is still
  /// deciding (the cycle guard, which takes one that holds itself to have
  /// a text: its error is reported where it is declared), and the ones it
  /// decided, each with why it has no text if it has none, so that an
  /// aggregate reached by many paths is looked into once.
  struct TextQuery {
    std::set<const ast::Type *> Open;
    std::unordered_map<const ast::Type *, std::optional<std::string>> Decided;
    /// How many times the cycle guard answered: a text decided after it
    /// answered may rest on it, and is not kept in Decided.
    unsigned Assumed = 0;
  };
  /// hasText, as part of @p query.
  bool hasText(ast::Type *ty, std::string *why, TextQuery &query);
  /// Whether @p ty implements the builtin `Equatable`, which `==` and `!=`
  /// ask: a number, bool, char and object (through `Obj`'s `equals`); a
  /// tuple, struct, enum, optional, fixed-size array, result or set value
  /// whose every part is, or a struct or an enum whose own block gives it
  /// its `equals`.  Not a function value, a cell, a task or what a mutex
  /// holds.  @p why is as hasText's.
  bool isEquatable(ast::Type *ty, std::string *why = nullptr);
  /// The end of a message that @p ty is not Equatable: "its field 'f' has
  /// type '(int) -> int', which is not Equatable" (isEquatable), or what
  /// a type without parts lacks; "" when it is Equatable or says nothing.
  std::string notEquatableReason(ast::Type *ty);
  /// Check that @p ty, an operand's type of `==` or `!=` @p node, is
  /// Equatable; reports at the operator why not.  In the archetype check,
  /// a type parameter it holds that is not bounded Equatable is reported
  /// too (noteArchetypeEquality).
  bool checkEquatable(const ast::BinaryExpr *node, ast::Type *ty);
  /// In the archetype check: each type parameter whose archetype @p ty is
  /// or holds, that no bound makes Equatable (`T is Equatable`, or
  /// Hashable), is reported at @p loc as a missing bound of `==`.
  void noteArchetypeEquality(ast::SourceLocation loc, const ast::Type *ty);
  /// What hasText and isEquatable ask: whether @p ty implements the builtin
  /// @p trait (`Showable` or `Equatable`) by its parts, or by its own block.
  bool partsMeet(ast::Type *ty, std::string *why, TextQuery &query,
                 std::string_view trait);
  /// Whether @p fn, a method of @p im, a block of the struct or enum
  /// @p owner whose blocks are @p impls, may be written there: its own
  /// `equals` or `toString` is in its `impl Equatable` or `impl Showable`
  /// block, or in any of its blocks when its list names that trait.
  /// Reports where it goes.
  bool checkValueSlotMethod(const ast::FuncDecl *fn, const ast::ImplDecl *im,
                            const std::vector<ast::ImplDecl *> &impls,
                            ast::Type *owner);
  /// Whether an `impl` block, or an `is` entry, gives @p ty (itself, not a
  /// superclass) the builtin trait @p trait.
  bool ownTraitImpl(const ast::Type *ty, std::string_view trait) const;
  /// The end of a message that @p ty, which has no text, does not implement
  /// `Showable`: "its field 'f' has type '(int) -> int', which does not
  /// implement it", naming the part that has none (hasText); "" for a type
  /// without parts.
  std::string noTextReason(ast::Type *ty);
  /// Record `impl Trait for A` (@p ty, a class or a struct) and check that
  /// A has every method the trait requires, with its signature.
  bool checkTraitImpl(ast::ImplDecl *im, ast::Type *ty);
  /// That @p ty, by its block @p im of trait @p tr, has every method the
  /// trait requires, with its signature, and the block no other.
  bool checkBlockMeets(ast::ImplDecl *im, ast::Type *ty, const TraitRef &tr);
  /// Whether method @p m has the signature @p sig of requirement @p req:
  /// its types, modes and forms (formMeets).
  static bool sameSignature(const ast::MethodDecl *m, const ast::FuncDecl *req,
                            const RequiredSig &sig);
  /// Whether a method that takes or gives a part in form @p have meets one
  /// declared to take or give it in @p want (an override its base, an
  /// implementation its trait's requirement), the part a parameter (@p
  /// param) or the result, passed by @p mode: a call through the base or
  /// the bound hands and holds it as @p want says (#368, #560), so the
  /// forms are the same.  But a plain `view` parameter takes any form a
  /// cell's contents are not reached through, as every `view` parameter
  /// does, and keeps no copy of it.
  static bool formMeets(ast::Qualifier want, ast::Qualifier have,
                        ast::ParamMode mode, bool param);
  /// A method's signature for a message: "shared view fn get(view Node,
  /// shared Node) -> shared Node", each part in its form.
  static std::string spellSignature(bool async, bool shared, bool view,
                                    const std::string &name,
                                    const std::vector<ast::Type *> &params,
                                    const std::vector<ast::Qualifier> &quals,
                                    const ast::ParamModes &modes,
                                    ast::Type *ret, ast::Qualifier retQual);
  /// "" when @p ty has every method @p tr requires, with its signature;
  /// otherwise why not: "it has no method 'view fn hash() -> int'", "its
  /// 'view fn hash() -> Str' does not match 'view fn hash() -> int'".
  /// With @p waits, a method whose result is still to be inferred is added
  /// to it instead of compared.
  std::string
  unmetRequirement(ast::Type *ty, const TraitRef &tr,
                   std::vector<const ast::MethodDecl *> *waits = nullptr);

  // -- `is` lists (SemaTraitLists.cpp)

  /// Add the blocks the `is` lists of @p tu's classes and structs stand for
  /// to its `impl` blocks (ast::listImpls), and report an entry of any list
  /// that repeats an earlier one, and one of a class's or struct's whose
  /// trait a bounded `impl ... for` block of the type also declares.
  bool addListImpls(ast::TranslationUnit *tu);
  /// The conformances the `is` entries recorded, each with its type: what
  /// tells an `impl ... for` block of the same trait (declared both ways,
  /// once) from a repeated entry.
  struct ListedConformance {
    const ast::Type *Type;
    TraitRef Ref;
    std::string Written; ///< the entry as written (its template's)
  };
  std::vector<ListedConformance> ListedConformances;
  /// The entry, as written, that listed @p tr for @p ty already; or null.
  const std::string *listedAs(const ast::Type *ty, const TraitRef &tr) const;
  bool listedAlready(const ast::Type *ty, const TraitRef &tr) const {
    return listedAs(ty, tr) != nullptr;
  }
  /// @p im's trait as written: its template's block's, for an instance's.
  std::string writtenTrait(const ast::ImplDecl *im) const;
  /// " ('Into<T>' and 'Into<int>')" for a repeated entry @p im whose
  /// earlier one was written @p before, when the two are spelled apart.
  std::string twiceSpellings(const std::string &before,
                             const ast::ImplDecl *im) const;
  /// For @p im, the block of an `is` entry of @p ty naming @p tr: true or
  /// false when the entry is a claim, decided (reported when false); nullopt
  /// when it is an ordinary block, which checkTraitImpl checks.  A claim is
  /// a trait the type has by its structure (`Copyable`, `Sendable`,
  /// `ValueType`, `Deinitializable`), built in (a struct's `Showable`, its
  /// `Cloneable` when every field is) or from a superclass, or that a block
  /// declares too.
  std::optional<bool> checkListClaim(ast::ImplDecl *im, ast::Type *ty,
                                     const TraitRef &tr);
  /// Whether @p ty has @p tr, which an entry at @p im claims; reports why
  /// not (claimReason).
  bool checkClaim(const ast::ImplDecl *im, ast::Type *ty, const TraitRef &tr);
  /// Why @p ty does not have the built-in trait @p tr: "its field 'name'
  /// has type 'Str', which is not Copyable".
  std::string claimReason(ast::Type *ty, const TraitRef &tr);
  /// Whether a claim waits: until the module's blocks are checked and
  /// every instance being made is whole (instancesMade).
  bool claimsWait() const;
  /// The entries whose claims waited (PendingClaims), checked.
  bool checkPendingClaims();
  /// The error for requirement @p req of @p tr that @p ty, whose `is` entry
  /// @p im names @p tr, has no method for: "'X' is 'Named' but has no method
  /// 'name': add 'view fn name() -> Str' in an 'impl X' block".
  std::string missingListMethod(const ast::ImplDecl *im, ast::Type *ty,
                                const TraitRef &tr, const ast::FuncDecl *req);
  /// The declaration of @p req that @p block, an entry's (a template's, for
  /// an instance), would write: `view fn into(x: int) -> T`.
  std::string listAdvice(const ast::ImplDecl *block, const ast::FuncDecl *req);
  /// The declaration of @p req with @p subst (`Self`, the trait's type
  /// parameters) substituted: `view fn into(x: int) -> T`.
  std::string signatureAdvice(const ast::FuncDecl *req, Subst subst);
  /// The declaration of this unit's class or struct @p type, or of the
  /// generic one whose instance it is (`Box<int>`); null for another
  /// module's type or one the compiler declares.
  const ast::Decl *ownTypeDecl(const std::string &type) const;
  /// @p type as an `impl` block's header writes it: an instance of a
  /// template by the template's name and parameters (`Pair<A, B>` for
  /// `Pair<int, Str>`), as its module writes them.
  std::string blockType(const std::string &type) const;
  /// The module that declares @p type, or its template, when it is another
  /// module's ("" for this module's and the compiler's).
  std::string declaringModule(const std::string &type) const;
  /// "an 'impl Cloneable for Bx<T>' block", with "in module 'lib'" when
  /// another module would write it.
  std::string blockFor(const std::string &type, const std::string &trait) const;
  /// How to declare that @p type implements @p trait, advice that compiles
  /// when applied literally: "declare it 'class B extn A is Cloneable'", or
  /// "add 'Cloneable' to B's 'is' list" when it has a list; empty when it is
  /// not this unit's type (ownTypeDecl).
  std::string isListFix(const std::string &type,
                        const std::string &trait) const;
  /// Check the `is` list of enum @p ed for @p et, its enum (an instance of
  /// it, @p subst its type arguments): an enum has no `impl` blocks, so a
  /// built-in trait is a claim, a trait without methods is implemented, and
  /// one with methods is not met.
  /// Which entries of an enum's list checkEnumTraits checks: its claims
  /// (isEnumClaim), the rest, or all.
  enum class EnumEntries { All, Claims, Rest };
  bool checkEnumTraits(const ast::EnumDecl *ed, ast::EnumType *et,
                       const Subst &subst, EnumEntries which);
  /// Whether the enum's entry @p entry names a built-in trait an enum has
  /// by what it holds or is, which the entry claims.
  bool isEnumClaim(const ast::Type *entry) const;
  /// Check what the `is` list of generic enum @p ed names, once for every
  /// instance: a trait, with as many type arguments as it takes, each made
  /// of types the module has (checkImplTrait).  A bad entry is reported
  /// here, and left out of each instance's check (BadEnumEntries).
  bool checkEnumTraitNames(const ast::EnumDecl *ed);
  std::unordered_set<const ast::Type *> BadEnumEntries;
  /// The `is` entries of generic classes that claim `Copyable` or
  /// `ValueType`, false of every instance: reported once, of the template
  /// (registerGenericTemplates), and of no instance (checkListClaim).
  std::unordered_set<const ast::ImplDecl *> FalseTemplateClaims;
  /// checkEnumTraits once the module's blocks are checked: now, or then.
  bool noteEnumTraits(const ast::EnumDecl *ed, ast::EnumType *et, Subst subst);
  /// The lists noteEnumTraits deferred (PendingEnumLists), checked.
  bool checkEnumTraitLists();

  // A type parameter's bounds are checked when its template is instantiated,
  // once the `impl ... for` blocks are recorded (TraitImplsKnown); until
  // then the check waits in PendingBoundChecks.
  bool TraitImplsKnown = false;
  /// Templates with a bound that names no trait (reported with them).
  std::set<const ast::Decl *> BadBounds;

  /// Check that the bounds of the module's templates name traits: each one
  /// that does not is reported once, where it is written (at its template,
  /// once for two that read the same, where it has no place of its own).
  bool checkBoundDecls(ast::TranslationUnit *tu);
  /// Check @p b, a bound of a template whose type parameters are @p params,
  /// for what no use changes: it names a trait, given as many type
  /// arguments as it takes, and no type argument is wrong whatever the
  /// parameters are.  A type argument that names no parameter resolves (as
  /// it does for each use); one that names a parameter is checked by
  /// checkBoundArgument.  Reports at @p loc the first that is wrong.  What
  /// a type argument that names a parameter is as a type is each use's,
  /// with the arguments it gives (`Conv<Other<A>>` of an `Other<W is
  /// Copyable>`): no stand-in is put for a parameter, and nothing is
  /// instantiated for one.  @p block and @p method as for resolveTraitRef,
  /// for the bound of a generic method or `static fn` of @p block;
  /// @p declaring as for lookUpTrait.
  bool checkBoundTrait(ast::Type *b, const StringSet &params,
                       ast::SourceLocation loc,
                       const ast::ImplDecl *block = nullptr,
                       const ast::FuncDecl *method = nullptr,
                       const ast::Decl *declaring = nullptr);
  /// Check @p ann, a bound's type argument or a part of one that names one
  /// of @p params, for what resolveType finds wrong whatever the parameters
  /// are, in the order it looks: a part that names none, resolved (a copy)
  /// as every use resolves it (`(A, Other<Node>)`); a form no type
  /// argument takes (`[A]`, `[A; 4]`, `atomic (A, int)`, `atomic Other<A>`,
  /// `atomic A?`, `atomic Self` of a trait's requirement, `mutex Gen<A>`,
  /// `mutex A`, `shared view (A, int)`, `(view shared view A) -> int`, `[A; 3]
  /// ! err::Status`, a function value where `Hashable` is needed); a template,
  /// by its name and arity; and the bounds that the template's arguments naming
  /// no parameter, or an object, do not meet (`cl::HashMap<float, A>`,
  /// `Other<Gen<A>>`).  What a parameter decides, or what is said of it, is
  /// each use's (`Conv<atomic A>`, `Conv<shared view (A, int)>`).
  /// @p kind and @p flags are what resolveType is given for @p ann.
  /// Reports at @p loc, as @p context, the first wrong; resolves and
  /// instantiates nothing that names a parameter.
  bool checkBoundArgument(ast::Type *ann, const StringSet &params,
                          ast::SourceLocation loc, const TypeContext &context,
                          PartKind kind, const TypeFlags &flags);
  /// What a part of a bound's type argument that names a parameter is,
  /// whatever the parameters are (checkBoundArgument): a parameter (or an
  /// optional of one), an object (an instance of a generic class), a value
  /// (a tuple, an instance of a generic struct or enum), a function value,
  /// or another (an array, `atomic`), each the optional of one too.
  enum class BoundShape { Param, Object, Value, Function, Other };
  BoundShape boundShape(const ast::Type *ann) const;
  /// The error for `atomic` of @p type, which is no number, `bool`, `char`
  /// or enum without fields; with how an object crosses threads
  /// when it is one (@p object).
  static std::string notAtomicContentsError(const std::string &type,
                                            bool object);
  /// The error for a qualifier @p q written on a function value of @p type
  /// (checkQualifierApplies).
  static std::string functionValueQualifierError(ast::Qualifier q,
                                                 const std::string &type);
  /// @p part, a part of a bound's type argument that names no parameter,
  /// resolved (its copy) as each use resolves it: given @p flags, as a part
  /// of @p kind, its qualifier in @p qual.
  ast::Type *resolveBoundPart(ast::Type *part, ast::SourceLocation loc,
                              const TypeContext &context, PartKind kind,
                              const TypeFlags &flags, ast::Qualifier &qual);
  /// Check @p gt, in a bound's type argument, an argument of which names a
  /// parameter (null in @p args, which holds the others made), for what
  /// its instance needs whatever the parameters are, as instantiateClass
  /// (and the struct's and the enum's) checks it: a template of that name;
  /// each argument made, one an instance takes (checkTypeArg); as many as
  /// it takes; `Copyable` of a generic class's instance, which none is;
  /// and the bounds of its parameters given an argument made, where they
  /// name no parameter given another (checkBounds).
  bool checkBoundInstance(const ast::GenericType *gt,
                          const std::vector<ast::Type *> &args,
                          ast::SourceLocation loc);
  /// The parameters and bounds of the checks checkBoundInstance makes of
  /// an instance's part, which a check waiting in PendingBoundChecks
  /// points to.
  std::deque<std::pair<std::vector<const std::string *>, ast::TypeParamBounds>>
      PartialBounds;
  /// The archetype check (#368; docs/language/13-generics.md, "The
  /// archetype check"): each template of this module once more, with an
  /// archetype (a move-only class, `%T`) for each type parameter without
  /// bounds and a type meeting them for each with bounds.  A copy of an
  /// archetype in the template's own code is a missing `T is Copyable`, which
  /// an instance with `int` never shows.  Everything else it finds, and
  /// everything it makes, is dropped (src/Sema/SemaArchetypes.cpp).
  /// Returns false after reporting a copy.
  bool checkArchetypes();
  struct ArchetypeCheck {
    std::unordered_set<const ast::Type *> Classes; // the archetypes
    /// The value archetypes, structs `%T` without fields, of the parameters
    /// bounded `Copyable`: values that copy and meet every other bound, so
    /// that what only another bound allows, `==` without `T is Equatable`,
    /// is told from what an `int` would allow.
    std::unordered_set<const ast::Type *> Values;
    /// The module's templates checked, each with the type arguments of its
    /// own instances (an archetype, or a stand-in, for each parameter; one
    /// more for each `impl` block bounded `Copyable`): only those
    /// instances' code reports, in its own parameters' names.
    std::unordered_map<const ast::Decl *, std::vector<std::vector<ast::Type *>>>
        Own;
    std::vector<std::pair<ast::SourceLocation, std::string>> Copies;
    std::unordered_set<std::string> Seen;
  };
  /// The archetype check in progress, or null.
  ArchetypeCheck *Archetypes = nullptr;
  /// The functions and types the archetype check made (its instances with
  /// an archetype, and those with a stand-in no other code asked for): none
  /// is in the module's code, so none is in its interface.
  StringSet ArchetypeMade;
  /// In the archetype check, a copy of @p ty at @p loc that only `T is
  /// Copyable` would allow, when @p ty holds the archetype of a type
  /// parameter `T` of the template whose code is being checked: recorded
  /// as "'T' is not 'Copyable': declare 'T is Copyable' " + @p what.
  /// @p view: the copy is of a value read out of a borrow, which `T is
  /// Copyable` allows when T is what shares storage.
  void noteArchetypeCopy(ast::SourceLocation loc, const ast::Type *ty,
                         const std::string &what, bool view = false);
  /// In the archetype check, the type parameter of the template whose own
  /// code is being checked that @p archetype stands for, when neither the
  /// template nor the `impl` block of the method being checked bounds it by
  /// the built-in trait @p trait; null when one does, and in any other code.
  const std::string *unboundArchetype(const ast::ClassType *archetype,
                                      std::string_view trait);
  /// unboundArchetype for `Sendable` (#378).
  const std::string *unsendableArchetype(const ast::ClassType *archetype);
  /// In the archetype check, @p member is a member of an error set of the
  /// template whose own code is being checked and is the archetype of a type
  /// parameter `E` of it: recorded as "'E' is not 'Raisable': declare 'E is
  /// Raisable' " + @p what.  Every member of a set is Raisable (docs/
  /// language/20-errors.md), and only the bound says so for a parameter,
  /// whatever the arguments its instances are given are.
  void noteArchetypeRaisable(ast::SourceLocation loc, const ast::Type *member,
                             const std::string &what);
  /// The archetype uncrossable last refused for that.
  const ast::ClassType *UnsentArchetype = nullptr;
  /// The built-in traits each class, struct and enum opts out of (`impl
  /// !Copyable for H;`, `struct H is !Copyable`): a module's own, and those
  /// its imports' interfaces say.
  std::unordered_map<const ast::Type *, std::unordered_set<std::string>>
      OptOuts;
  /// Records that @p ty opts out of built-in @p trait; a struct or an enum
  /// out of `Copyable` (or `Cloneable`, which implies it) says so in its
  /// type too (ast::StructType::isNotCopyable), for the walks that read
  /// the AST alone (sharesStorage).
  void recordOptOut(const ast::Type *ty, const std::string &trait);
  /// The type @p ty, or the class on its superclass chain, that opts out of
  /// built-in trait @p trait, or null: an opt-out of `Cloneable` is one of
  /// `Copyable` too, which every Copyable type would be.
  const ast::Type *optOutOf(const ast::Type *ty, std::string_view trait) const;
  /// Why @p ty does not implement @p trait when optOutOf says so, as
  /// "'H' opts out of 'Copyable'"; else "".
  std::string optOutReason(const ast::Type *ty, std::string_view trait) const;
  /// Whether the module being checked is one of the standard library's
  /// (`::name`).
  bool SystemModule = false;
  /// The canonical name of the module being checked (setModuleName).
  std::string ModuleName;
  /// A type belongs to the module that declares it (docs/language/
  /// 15-modules.md, "A type belongs to its module"): a module checked as
  /// one (an import, or `--emit-pkm`: OpenWorld) names each class, struct
  /// and enum it declares under its hidden qualifier, `$lib::tree::Node`
  /// (canonicalTypeName), the name the type has in every module of the
  /// program.  This is that qualifier, set by run(); empty for a program's
  /// main module, whose types keep their bare names (nothing imports it).
  std::string OwnTypeQualifier;
  /// The canonical name of the module's own type @p name as written.
  std::string canonicalTypeName(const std::string &name) const;
  /// The generic class, struct or enum whose key (templateKey) is @p key,
  /// or nullptr.
  const ast::Decl *typeTemplate(std::string_view key) const;
  /// The canonical name @p name of a type without its module's hidden
  /// qualifier, as its module writes it (`Node` for `$lib::tree::Node`);
  /// any other name as it is.
  std::string shortTypeName(const std::string &name) const;
  /// Whether @p name is under the module's own qualifier: a type of its own
  /// by its canonical name, or a function of one (`$lib::tree::Node::make`);
  /// not a submodule's type (`$lib::tree::sub::Node`), which is under it
  /// too.
  bool isOwnTypeName(std::string_view name) const;
  /// The names the module writes for the types qualifyOwnTypes named.
  StringSet OwnTypeNames;
  /// The name a function @p name of the module's code is known by: a
  /// constructor or a `static fn` of the module's own type, which the code
  /// spells by the name it writes (`Node::make`), by the type's canonical
  /// name (`$lib::tree::Node::make`), as FunctionTable, the checks' maps
  /// and the lowering hold it; any other name as it is.
  std::string functionKey(std::string_view name) const;
  /// Name each class, struct and enum the module declares, and the `impl`
  /// blocks and superclasses that name one, by canonicalTypeName.
  void qualifyOwnTypes(ast::TranslationUnit *tu);
  /// @p msg as a message shows it: displayName's, but a type's canonical
  /// name bare (`Node`) when it is this module's, or the only type of its
  /// name this module knows, and by its module's path (`lib::tree::Node`)
  /// otherwise; with @p code, as adviceName spells it (another module's
  /// type always by its path), adding to @p unimported, when given, each
  /// module it spells by its path because no import of this file names it.
  std::string shownText(const std::string &msg, bool code = false,
                        std::vector<std::string> *unimported = nullptr) const;
  /// In the archetype check, @p ty does not cross at @p loc because it
  /// holds such an archetype, of a type parameter `T`: recorded as "'T' is
  /// not 'Sendable': declare 'T is Sendable' " + @p what.
  void noteArchetypeSend(ast::SourceLocation loc, ast::Type *ty,
                         const std::string &what);
  /// The instantiations being made (their fields, signatures and `impl`
  /// blocks resolved), innermost last, each with its type arguments:
  /// beside InstantiatingTemplates, for the archetype check, as
  /// CurrentInstanceArgs is for the bodies.
  std::vector<std::pair<const ast::Decl *, const std::vector<ast::Type *> *>>
      MakingInstances;
  /// While alive, an instantiation of @p tmpl with @p args is being made.
  class MakingInstance {
    Sema &S;
    const ast::FuncDecl *SavedMethod;

  public:
    MakingInstance(Sema &s, const ast::Decl *tmpl,
                   const std::vector<ast::Type *> &args)
        : S(s), SavedMethod(std::exchange(s.ImplScopeMethod, nullptr)) {
      S.MakingInstances.push_back({tmpl, &args});
    }
    ~MakingInstance() {
      S.MakingInstances.pop_back();
      S.ImplScopeMethod = SavedMethod;
      if (S.MakingInstances.empty())
        S.instancesMade();
    }
    MakingInstance(const MakingInstance &) = delete;
    MakingInstance &operator=(const MakingInstance &) = delete;
  };
  /// Check that @p args implement the traits template @p tmpl (named
  /// @p name) requires of its type parameters.
  bool checkBounds(const ast::Decl *tmpl, const std::string &name,
                   const std::vector<const std::string *> &params,
                   const ast::TypeParamBounds &bounds,
                   const std::vector<ast::Type *> &args,
                   ast::SourceLocation loc);
  /// A note for an unmet bound of another module's trait @p tr: that this
  /// module declares a trait of the same name, which @p arg implements and
  /// which is a different trait.  Nothing when it does not, or when the
  /// trait is this module's own or built in.
  void noteSameNamedTrait(const TraitRef &tr, ast::Type *arg);
  /// The error for @p arg, given for @p param of template @p tmpl, which
  /// does not implement @p trait, a bound of it, for the reason @p why
  /// ("" for none) (checkBounds).
  static std::string unmetBoundError(const std::string &arg,
                                     const std::string &trait,
                                     const std::string &tmpl,
                                     const std::string &param,
                                     const std::string &why);
  /// checkBounds' first step: a bound of @p tmpl, another module's
  /// template, that is not a built-in trait is that module's own trait,
  /// never resolved here (#147), and is reported now
  /// (reportForeignTraitBound), whatever the arguments are.  False after
  /// reporting one.
  bool checkForeignBounds(const ast::Decl *tmpl, const std::string &name,
                          const std::vector<const std::string *> &params,
                          const ast::TypeParamBounds &bounds,
                          ast::SourceLocation loc);
  /// The bound checks under way, innermost last, each a template and its
  /// arguments (checkBounds).  A bound that names its own template's
  /// instance (`class Other<W is Conv<Other<W>>>`) makes that instance while
  /// the instance's bounds are checked: the check under way decides them.
  std::vector<std::pair<const ast::Decl *, std::vector<ast::Type *>>>
      BoundChecksUnderWay;
  /// False, after reporting it, for a check of the bounds of @p tmpl's
  /// instance with @p args inside checks of its own that it is too deep
  /// in, or grew too long a name from (kMaxInstantiationDepth,
  /// kMaxGrowingInstantiationName): its bounds name it with an ever-growing
  /// type argument (`class G<W is Conv<G<(W, int)>>>`), and each check asks
  /// for the next before any instance is made (checkBounds).  False, with
  /// nothing reported, for one inside a first check of @p tmpl that such a
  /// check inside was stopped in (StoppedBoundGrowth).
  bool checkGrowingBounds(const ast::Decl *tmpl, const std::string &name,
                          const std::vector<ast::Type *> &args,
                          ast::SourceLocation loc);
  /// Where in BoundChecksUnderWay the first check of a template is, under
  /// way, that a check of that template inside it was stopped in at a
  /// limit (checkGrowingBounds).
  std::vector<size_t> StoppedBoundGrowth;
  bool checkPendingBounds();
  /// Report that @p tmpl, another module's template, requires its type
  /// parameter @p param to implement @p trait, a trait of that module,
  /// @p module (#147).  At this module's own request of the instantiation
  /// that led to @p loc, when one is on InstantiationStack; at @p loc
  /// otherwise.  Once per place, template, type parameter and trait
  /// (ReportedForeignBounds).
  void reportForeignTraitBound(const std::string &tmpl,
                               const std::string &param,
                               const std::string &trait,
                               const std::string &module,
                               ast::SourceLocation loc);
  StringSet ReportedForeignBounds;

  // -- Generics
  //
  // Generic declarations are templates: they are registered by name here and
  // never type-checked as such.  Every use with a distinct tuple of canonical
  // type arguments instantiates the template once (cached by the canonical
  // name, e.g. `Box<int>`, `Pair<Str, int>`) into an ordinary ClassDecl /
  // FuncDecl clone with the type parameters substituted (ast::ASTCloner),
  // which is then registered, checked, and emitted like hand-written code.
  // Bodies of instantiations are checked from a worklist after all
  // hand-written bodies (they may trigger further instantiations).

  /// Class and function templates declared by this module, by name.
  StringMap<ast::ClassDecl *> ClassTemplates;
  StringMap<ast::FuncDecl *> FuncTemplates;

  /// Instantiation caches keyed by canonical instantiation name.  A null
  /// ClassType* / false records an instantiation that failed, so a repeated
  /// use neither re-instantiates nor re-reports.
  StringMap<ast::ClassType *> ClassInstantiations;
  StringMap<bool> FuncInstantiations;

  /// What an instantiated ClassType was made from (for inference through
  /// `Box<T>` parameters).
  struct InstantiationInfo {
    const ast::ClassDecl *Template;
    std::vector<ast::Type *> Args;
  };
  std::unordered_map<ast::ClassType *, InstantiationInfo>
      ClassInstantiationInfo;
  /// What @p ct was instantiated from: an instantiation made here, or one an
  /// imported module made of a template this module sees.  nullptr for any
  /// other class.
  const InstantiationInfo *instantiationInfo(ast::ClassType *ct);
  /// What @p ty was instantiated from, as recorded in @p infos, or, for an
  /// instance an imported module made, the template of @p templates its
  /// name gives, which it records there.
  template <typename Info, typename Ty, typename Decl>
  const Info *importedInstanceInfo(Ty *ty,
                                   std::unordered_map<Ty *, Info> &infos,
                                   const StringMap<Decl *> &templates);

  // -- Generic methods (#353): a method or a `static fn` of an `impl` block
  // with type parameters of its own.  It is a template of its owner: of the
  // type, for a class or struct that is not generic, and of the type's
  // template for a generic one (one template for every instance).  A call
  // instantiates it once per type argument list: a method as the `impl`
  // method `name<args>` of its owner, called directly, and a `static fn` as
  // the function `Owner::name<args>`.

  struct MethodTemplate {
    ast::FuncDecl *Fn = nullptr;
    const ast::ImplDecl *Impl = nullptr;
  };
  /// A type's generic methods and generic `static fn`s, by the type's name
  /// then theirs: a class's or struct's that is not generic, and each
  /// instance's, which has those of the blocks that joined it (a bounded
  /// block joins the instances that meet its bounds, joinGenericMembers).
  StringMap<StringMap<MethodTemplate>> MethodTemplates;
  /// A generic class's or struct's, by its template: every generic member
  /// of its `impl` blocks, in order.
  std::unordered_map<const ast::Decl *, std::vector<MethodTemplate>>
      TemplateMethodTemplates;
  /// The block of a template each instance's copy of one was made from
  /// (cloneImplFor).
  std::unordered_map<const ast::ImplDecl *, const ast::ImplDecl *> ImplCopyOf;
  /// The instances this module made, whose blocks joined them here; and
  /// the names of those another module made that were given their generic
  /// members on first use (methodTemplatesOf).
  std::unordered_set<const ast::Type *> InstancesMadeHere;
  StringSet ImportedInstancesJoined;
  /// The type parameters a generic method's code sees, its block's first
  /// and then its own, each with its bounds (the owner's and the block's
  /// for the block's): what an instantiation's type arguments answer to.
  struct MethodTemplateNames {
    std::vector<const std::string *> Params;
    ast::TypeParamBounds Bounds;
    /// The member's own bounds by the same positions, none for the
    /// block's parameters: what an instantiation checks (the owner's held
    /// when the owner was made, the block's when it joined).
    ast::TypeParamBounds Own;
  };
  std::unordered_map<const ast::Decl *, MethodTemplateNames>
      MethodTemplateParams;
  /// Record the names of @p fn, a generic member of the block @p im.
  void noteMethodTemplate(ast::FuncDecl *fn, const ast::ImplDecl *im,
                          const ast::TypeParamBounds *ownerBounds);
  /// Check the type parameters of @p fn, a generic method or `static fn` of
  /// the block @p im of @p ownerName: false, with an error, for a list
  /// that is not one.
  bool checkMethodTemplate(const std::string &ownerName,
                           const ast::FuncDecl *fn, const ast::ImplDecl *im);
  /// The generic members of @p block, a block of @p type's template that
  /// joins @p type, become the type's: false, with an error, for a name the
  /// type has already.
  bool joinGenericMembers(ast::Type *type, const ast::ImplDecl *block);
  /// A generic method found for a type: its template, the class, struct or
  /// enum that declares it (the type, or a superclass), and for a generic
  /// owner its type arguments.
  struct FoundMethodTemplate {
    MethodTemplate T;
    ast::ClassType *Class = nullptr;
    ast::StructType *Struct = nullptr;
    ast::EnumType *Enum = nullptr;
    std::vector<ast::Type *> OwnerArgs;
    std::string ownerName() const;
    /// The value type that declares it (Struct or Enum), null for a class's.
    ast::Type *value() const;
  };
  /// The generic methods and `static fn`s @p ct (or the value type
  /// @p value, a struct or an enum) itself declares, with its type
  /// arguments when it is an instance; null when none.
  const StringMap<MethodTemplate> *
  methodTemplatesOf(ast::ClassType *ct, ast::Type *value,
                    std::vector<ast::Type *> &ownerArgs,
                    ast::SourceLocation loc);
  /// The generic method @p name of @p ct (or one of its superclasses) or of
  /// the value type @p value; with @p statics, the generic `static fn` of
  /// that name, which is its type's own.  False when there is none.
  bool findMethodTemplate(ast::ClassType *ct, ast::Type *value,
                          const std::string &name, FoundMethodTemplate &out,
                          bool statics = false,
                          ast::SourceLocation loc = ast::SourceLocation());
  /// Whether the name @p name is taken on @p ty by a generic method (its
  /// own or an inherited one) or by its own generic `static fn`: @p owner
  /// is the type that declares it.
  bool methodTemplateOwner(ast::Type *ty, const std::string &name,
                           std::string &owner);
  /// Whether @p name, spelled bare, is a module-private type of another
  /// module: that module's own to name.
  bool isOthersPrivateType(const std::string &name) const;
  /// Whether the enum template @p owner declares a `static fn` named
  /// @p member: `Maybe::nothing` is that function of an instance, not the
  /// variant a bare `Maybe::Nothing` names (#578).
  bool enumTemplateStatic(const std::string &owner, const std::string &member);
  /// The generic `static fn` a call by @p callee (`Point::make`,
  /// `Box::withTag`) names, of a class, struct or enum or of a template of
  /// one; null when it names none.
  const ast::FuncDecl *genericStaticNamed(const std::string &callee);
  bool isGenericStatic(const std::string &callee) {
    return genericStaticNamed(callee) != nullptr;
  }
  /// The instantiations made, by `Owner.name<args>` and `Owner::name<args>`
  /// (no Fn: it failed, and was reported).
  struct MemberInstance {
    ast::FuncDecl *Fn = nullptr;
    ast::MethodDecl *Method = nullptr; // a method's
  };
  StringMap<MemberInstance> MemberInstantiations;
  /// The generic member and its block each instance's declaration was
  /// copied from (instantiateMember), for blockOfFunction.
  std::unordered_map<const ast::FuncDecl *, MethodTemplate> MemberInstanceOf;
  /// The methods among them, to add to their owners' declarations for the
  /// lowering (injectInstantiations): never while a class's methods are
  /// walked.
  struct MadeMethod {
    std::string Owner;
    ast::FuncDecl *Fn;
    ast::MethodDecl *Method;
    ast::Type *Type;
  };
  std::vector<MadeMethod> InstantiatedMethods;
  /// See SemaContext::ForeignMethodClasses.
  std::vector<ast::ClassDecl *> ForeignMethodClassDecls;
  std::vector<ast::StructDecl *> ForeignMethodStructDecls;
  std::vector<ast::EnumDecl *> ForeignMethodEnumDecls;
  /// Instantiate @p found with the type arguments @p args: the `impl`
  /// method `name<args>` of its owner or the function `Owner::name<args>`,
  /// declared now and its body queued.  Null, with an error, when it cannot
  /// be.
  const MemberInstance *instantiateMember(const FoundMethodTemplate &found,
                                          const std::vector<ast::Type *> &args,
                                          ast::SourceLocation loc,
                                          const ast::ASTNode *written);
  /// The type arguments of @p found's own parameters a call leaves out:
  /// from the arguments, the result and the type the call flows into.
  bool inferMemberTypeArgs(const FoundMethodTemplate &found,
                           const std::vector<ast::Expr *> &argExprs,
                           std::vector<ast::Type *> &argTypes,
                           ast::Type *expected, ast::SourceLocation loc,
                           std::vector<ast::Type *> &out);
  /// A call of a generic `static fn` (#353), @p typeArgs its own written
  /// ones: infers the ones left out, makes the instantiation and rebinds
  /// the call to it.
  bool resolveGenericStatic(ast::CallExpr *node,
                            const FoundMethodTemplate &found,
                            std::vector<ast::Type *> typeArgs,
                            std::vector<ast::Type *> &argTypes,
                            ast::Type *expected);
  /// A call of a generic method (#353): resolves the written type arguments
  /// of @p node, or infers them from @p argTypes and @p expected, makes the
  /// instantiation and rebinds the call to it.  Null when the receiver has
  /// no generic method of that name (@p failed false) or the call is in
  /// error (@p failed true, reported).
  ast::MethodDecl *resolveGenericMethodCall(ast::MethodCallExpr *node,
                                            ast::ClassType *ct,
                                            ast::Type *value,
                                            std::vector<ast::Type *> &argTypes,
                                            ast::Type *expected, bool &failed);

  /// A template one of whose instantiations is in progress, and that
  /// instantiation's name (interned, as its copy of the template has it).
  struct InstantiatingTemplate {
    const ast::Decl *Template;
    const std::string *Name;
    /// Which type parameters of the instantiation before it, the one it was
    /// requested in, each of its type arguments names as written at the
    /// request (writtenArgParams); null when that is not known: inferred,
    /// or asked for from elsewhere.
    const std::vector<uint64_t> *ArgParams;
  };
  /// An instantiation context: the instantiation, and where it was
  /// requested ("in instantiation of 'Box<int>' requested here").
  struct InstantiationFrame {
    std::string Name;
    ast::SourceLocation RequestLoc;
    /// The file RequestLoc is in (another module's, inside a template of it).
    std::string File;
    const std::vector<std::string> *Lines = nullptr;
    /// There for the notes alone: one of the instantiations the one being
    /// checked was requested in, which instantiationDepth() leaves out (its
    /// Depth counts it already, or the check never did).
    bool NotesOnly = false;
  };
  /// Instantiations whose bodies still have to be checked.
  struct PendingInstantiation {
    // exactly one of Class / Func / Struct / Enum
    ast::ClassDecl *Class = nullptr;
    ast::FuncDecl *Func = nullptr;
    ast::StructDecl *Struct = nullptr;
    ast::EnumDecl *Enum = nullptr;
    /// A generic method's instance, which Class or Struct holds alone: what
    /// is reported of its body later is found under it (InstanceFrames).
    ast::FuncDecl *Member = nullptr;
    /// How many instantiations deep its body is: one more than its request
    /// (instantiationDepth there), so that a body instantiating a template
    /// with an ever-growing argument (`Deep<Deep<T>>`) is stopped as a field
    /// doing it is, and a chain of 16 generic functions, each calling the
    /// next, is as deep as a chain of 16 generic classes, each holding the
    /// next.
    size_t Depth = 0;
    std::string Name;               // canonical instantiation name
    ast::SourceLocation RequestLoc; // where the instantiation was requested
    StringSet TypeParams;           // the template's type parameter names
    std::vector<ast::Type *> Args;  // its type arguments (#368)
    /// The module of a template of another module (null for this one's):
    /// its body's locations are in that module's file.
    const ModuleTemplates *Origin = nullptr;
    /// The file RequestLoc is in (see InstantiationFrame).
    std::string RequestFile;
    const std::vector<std::string> *RequestLines = nullptr;
    /// The templates its body is checked inside: InstantiatingTemplates
    /// where it was requested, then its own.
    std::vector<InstantiatingTemplate> Templates;
    /// The instantiations it was requested in (InstantiationStack there,
    /// without its own request): its body's errors name them after it, as
    /// its signature's do (enterPendingBody).
    std::vector<InstantiationFrame> Frames;
    /// Requested inside an instance of its own template, with type
    /// arguments grown from that one's (checkGrowingInstantiation): its body
    /// is checked next, so that a template growing in its bodies reaches the
    /// depth limit after as many bodies as the limit is deep, not after all
    /// the bodies of every level before it.
    bool Grows = false;
  };
  std::vector<PendingInstantiation> PendingInstantiations;
  /// Where in PendingInstantiations the next growing instance goes (one
  /// past the body being checked, and past those it asked for already); 0
  /// outside checkPendingInstantiationBodies, where each goes last.
  size_t PendingNext = 0;
  /// Push the frames @p p's body is checked under onto InstantiationStack,
  /// for the notes alone (its Depth counts them): those it was requested in
  /// that the stack does not hold already, then its own request.  The stack is
  /// empty where checkPendingInstantiations checks a body, and the use's where
  /// an inferred result's is checked, at its first use (inferResultOf). Returns
  /// the stack's size before, to cut it back to after.
  size_t enterPendingBody(const PendingInstantiation &p);
  /// Declare the `static fn`s of the `impl` blocks of the instantiation
  /// @p instName of @p type (ImplsByClass) as the functions `Inst::name`,
  /// their bodies pending like @p base, the instantiation's own entry.
  /// Those of the block @p only alone, when given.
  void declareInstantiationStatics(const std::string &instName, ast::Type *type,
                                   const PendingInstantiation &base,
                                   const ast::ImplDecl *only = nullptr);

  /// Instantiations in creation order; injected into the TranslationUnit at
  /// the end of run() so they are lowered.
  std::vector<ast::ClassDecl *> InstantiatedClassDecls;
  std::vector<ast::FuncDecl *> InstantiatedFuncDecls;

  /// Active instantiation contexts, outermost first.  Every error reported
  /// while this is non-empty is followed by a note per frame ("in
  /// instantiation of 'Box<int>' requested here").
  std::vector<InstantiationFrame> InstantiationStack;
  /// The instantiations being checked around a template's body when it was
  /// checked, for the notes of an error found after them.
  std::unordered_map<const ast::Decl *, std::vector<InstantiationFrame>>
      InstanceFrames;
  /// Where each class, struct and enum instantiation made here was first
  /// requested, by instantiation name: its template, the request, and the
  /// instantiations it was requested in (InstantiationStack then).
  struct InstantiationSite {
    const ast::Decl *Template = nullptr;
    InstantiationFrame Request;
    std::vector<InstantiationFrame> Frames;
  };
  StringMap<InstantiationSite> InstantiationSites;
  /// Records @p request, of an instantiation of @p tmpl, in
  /// InstantiationSites.
  void recordInstantiationSite(const ast::Decl *tmpl,
                               const InstantiationFrame &request);
  /// A bound check waiting for TraitImplsKnown.
  struct PendingBoundCheck {
    const ast::Decl *Template;
    const std::vector<const std::string *> *Params; // the template's own
    const ast::TypeParamBounds *Bounds;             // the template's own
    std::string Name;
    std::vector<ast::Type *> Args;
    ast::SourceLocation Loc;
    /// Where it was asked for: the diagnostic's file and instantiation notes.
    const ModuleTemplates *Origin;
    std::vector<InstantiationFrame> Frames;
    /// The template whose bounds asked for it (CheckingBoundsOf), if any:
    /// a bound its check fails for is wrong for every use (BadBounds).
    /// A trait's, for its requirements (checkTraitDecls): one wrong for
    /// every implementation.
    const ast::Decl *BoundOf = nullptr;
    /// The requirement an implementation's block resolved when it was
    /// asked for (ResolvingRequirement), if any (else its Trait is null):
    /// noted with its error.
    BlockRequirement Requirement;
  };
  std::vector<PendingBoundCheck> PendingBoundChecks;
  /// Set while checkPendingBounds runs the checks that waited.
  bool CheckingPendingBounds = false;
  /// The template whose bounds checkBoundDecls checks, or the trait whose
  /// requirements checkTraitDecls checks, while it does.
  const ast::Decl *CheckingBoundsOf = nullptr;
  /// The requirement checkTraitImpl resolves for a block, while it does
  /// (resolveRequirement), and a waiting check it asked for while that
  /// check is made (checkPendingBounds).  An error then is noted with the
  /// part of the requirement it is in (Sema::error).
  BlockRequirement *ResolvingRequirement = nullptr;
  /// Whether what is resolved now is ResolvingRequirement's own type, and
  /// not an instantiation it makes: what is wrong is the block's, and is
  /// reported at it (resolveFallibleAnnotation).
  bool inOwnRequirement() const {
    return ResolvingRequirement &&
           InstantiationStack.size() == ResolvingRequirement->Depth;
  }
  /// How many instantiations deep checkBounds resolves a bound's trait for
  /// one use's arguments, while it does: what the arguments make wrong in
  /// it is the use's.
  std::optional<size_t> ResolvingBoundUse;
  /// Whether what is resolved now is a type that a use's arguments
  /// complete, ResolvingRequirement's own or a bound's for a use, and not
  /// an instantiation it makes: a part of it that is wrong is reported at
  /// the use, not where the part is written (resolveFallibleAnnotation,
  /// resolveErrorMembers), as the parts resolveType reports at its location
  /// are.
  bool resolvingForUse() const {
    return inOwnRequirement() || ResolvingBoundUse == InstantiationStack.size();
  }
  /// The send check of an `async fn`'s result (checkAsyncDecl).
  struct PendingAsyncResult {
    const ast::FuncDecl *Fn;
    ast::Type *Result;
    /// The generic class or struct whose instance's method it is, and that
    /// instance's type arguments: the conditional-block hint is for them.
    const std::string *Owner;
    std::vector<ast::Type *> Args;
    /// Where it was declared: the diagnostic's file and instantiation notes.
    const ModuleTemplates *Origin;
    std::vector<InstantiationFrame> Frames;
  };
  /// The ones declared before what their types hold was known: a method of
  /// a class declared before the module's `impl` blocks were recorded, or
  /// of an instance made while another was.
  std::vector<PendingAsyncResult> PendingAsyncResults;
  bool checkAsyncResult(const PendingAsyncResult &check);
  /// What the result @p result of `async fn` @p fn (an implementation's, a
  /// trait's requirement) is: the value its future owns, so no future and
  /// no handle every thread holds (`atomic`, `mutex`).
  bool checkAsyncResultForm(const ast::FuncDecl *fn, ast::Type *result);
  /// Check those, once the module's types and `impl` blocks are known and
  /// no instance is being made.
  bool checkPendingAsyncResults();
  /// The instantiations whose deferred bound check failed (KF-6): made
  /// before the check could run, they would not have been made after it,
  /// so their bodies are not checked, and a bound check of an instantiation
  /// made in one of them is a follow-on.  By instantiation name.
  StringSet FailedBoundInstances;
  /// The instances one of whose `impl` blocks was found wrong after they
  /// were made (dropInstance): their bodies are not checked.  The ones
  /// their fields made are made all the same, as where an instance fails
  /// when it is made.  By instantiation name.
  StringSet DroppedInstances;
  /// The vtable of the class @p ct changed from @p before, or its
  /// `__init__` (@p init), after classes derived from it were laid out:
  /// each takes the new slots and a default `__init__` made again, and its
  /// `clone` is checked again (checkOwnClone).
  bool refreshSubclasses(ast::ClassType *ct,
                         const std::vector<ast::MethodDecl *> &before,
                         bool init);
  /// The declaration of the class @p ct, the module's or an instance's.
  ast::ClassDecl *classDeclOf(const ast::ClassType *ct) const;
  /// @p ty, an instance, is found wrong after it was made: it is dropped as
  /// one that fails where it is made is, and its uses from here on are
  /// follow-ons.  Nothing for another type.
  void dropInstance(const ast::Type *ty);
  /// Who asked for each instantiation before the bounds could be checked
  /// (TraitImplsKnown false): the innermost instantiation in progress at
  /// the request, or "" outside one.  By instantiation name.
  StringMap<StringSet> EarlyRequesters;
  /// The instantiations of EarlyRequesters asked for again afterwards
  /// outside every instantiation made only for failed bounds.
  StringSet LateRequested;
  /// Note a request, here, of the instantiation @p instName.
  void noteInstantiationRequest(const std::string &instName);
  /// Whether the instantiation @p instName was made only for those whose
  /// deferred bounds failed: each request of it was made inside one of
  /// them, or inside one made only for them.  Its bodies are a follow-on.
  bool madeOnlyForFailedBounds(const std::string &instName);
  /// Whether @p instName was asked for outside each of those (the
  /// instantiations in @p visiting, on the way, not counting).
  bool requestedFreely(const std::string &instName, StringSet &visiting);
  /// The name the instantiation of @p tmpl, named @p name where it was
  /// requested, with @p args has: InstantiationFrame::Name and
  /// PendingInstantiation::Name of it.
  std::string instanceNameOf(const ast::Decl *tmpl, const std::string &name,
                             const std::vector<ast::Type *> &args);
  /// The `None` literals the expression checker visited (#394).  Each is
  /// typed with the placeholder ast::NoneType until a slot gives it an
  /// optional type.
  struct VisitedNone {
    ast::NoneLiteral *Literal = nullptr;
    /// Where it was visited: the file and the instantiation notes of the
    /// error for one left untyped (reportUntypedNones).
    const ModuleTemplates *Origin = nullptr;
    std::vector<InstantiationFrame> Frames;
  };
  std::vector<VisitedNone> NoneLiterals;
  /// The depth of the instantiation whose body is being checked
  /// (checkPendingInstantiations); 0 in hand-written code.
  size_t CurrentInstantiationDepth = 0;
  /// How many instantiations deep the current point is: the body's own
  /// depth plus the instantiations in progress within it (the frames there
  /// for the notes alone left out).
  size_t instantiationDepth() const {
    size_t frames = 0;
    for (const InstantiationFrame &f : InstantiationStack)
      frames += f.NotesOnly ? 0 : 1;
    return CurrentInstantiationDepth + frames;
  }
  /// The `impl Trait for` blocks checked once their types are whole: the
  /// copies of instantiations made before the module's `impl` blocks are
  /// checked (ImplsChecked), or while a block that may join a part waits,
  /// and the module's own blocks of such types (checkPendingTraitImpls).
  struct PendingTraitImpl {
    ast::ImplDecl *Impl;
    ast::Type *Type; // the class (or struct) implementing the trait
    /// The instantiations in progress where the instance was made, its own
    /// request last, and the depth of the body it was made in
    /// (CurrentInstantiationDepth there): the block is checked as deep as
    /// it would be where the instance was made.
    std::vector<InstantiationFrame> Frames;
    const ModuleTemplates *Origin;
    size_t Depth = 0;
  };
  std::vector<PendingTraitImpl> PendingTraitImpls;
  /// The blocks checkTraitImpl recorded before the checks that wait
  /// for the `impl` blocks were made, compared with their requirements
  /// after those (checkWaitingBlocks): a requirement a check finds wrong,
  /// for every implementation or for a block, is that error, and no
  /// block's missing method (#511, #512).
  std::vector<PendingTraitImpl> WaitingBlocks;
  bool RequirementsDecided = false;
  bool checkWaitingBlocks();
  /// A comparison of a trait's requirement with methods whose results are
  /// not inferred yet, made again once they are, where it was asked.
  struct PendingInferredCheck {
    std::vector<const ast::MethodDecl *> Methods;
    std::function<bool()> Check;
    const ModuleTemplates *Origin = nullptr;
    std::vector<InstantiationFrame> Frames;
  };
  std::vector<PendingInferredCheck> PendingInferredChecks;
  /// Make the waiting comparisons whose methods can be inferred now (with
  /// @p all, every one: those whose inference failed are passed over).
  bool checkPendingInferredChecks(bool all);
  /// The block of an `is` entry whose claim waited (claimsWait), checked
  /// again once the claim can be told (checkListClaim).
  struct PendingClaim {
    ast::ImplDecl *Impl;
    ast::Type *Type;
    std::vector<InstantiationFrame> Frames;
    const ModuleTemplates *Origin;
  };
  std::vector<PendingClaim> PendingClaims;
  /// The `impl Hashable for` blocks read before what implements Equatable
  /// was known (ConformancesKnown): a Hashable type is Equatable, which its
  /// own block, declared after, may say (checkPendingHashables).
  std::vector<PendingClaim> PendingHashables;
  /// Whether @p ty, which the block @p im says is Hashable, is Equatable:
  /// an error at @p im if not.
  bool checkHashableEquatable(const ast::ImplDecl *im, ast::Type *ty);
  bool checkPendingHashables();
  /// An enum's `is` list noted before the module's blocks were checked
  /// (noteEnumTraits).
  struct PendingEnumTraits {
    const ast::EnumDecl *Decl;
    ast::EnumType *Type;
    Subst Args;
    EnumEntries Which;
    std::vector<InstantiationFrame> Frames;
    const ModuleTemplates *Origin;
  };
  std::vector<PendingEnumTraits> PendingEnumLists;
  /// A `mem::Buffer<T>` made for the element type Elem.  A buffer's
  /// elements are the runtime's to destroy, which runs no `__deinit__`
  /// (#378): whether Elem holds a struct with one is known once the
  /// module's `impl` blocks are, so the check waits (checkBufferElements).
  struct BufferElementCheck {
    ast::Type *Elem;
    /// The instantiations that asked for it, the buffer's own last.
    std::vector<InstantiationFrame> Frames;
    /// Whose code asked for it, which its advice is written in.
    const ModuleTemplates *Origin;
  };
  std::vector<BufferElementCheck> BufferElementChecks;
  bool checkBufferElements();
  /// A bounded `impl` block (`impl Box<T is Cloneable>`) of an instance made
  /// before what its bounds ask could be told: before the module's `impl`
  /// blocks were recorded, or while another instance was being made, its
  /// fields not all known.  The block joins the instance, when its bounds
  /// hold, once that is known (joinLateImpls).
  struct LateImpl {
    const ast::Decl *Template;
    ast::ImplDecl *Impl; // the template's block
    std::string Inst;
    std::vector<ast::Type *> Args;
    const ModuleTemplates *Origin;
    /// The instantiations in progress where the instance was asked for,
    /// then its own request.
    std::vector<InstantiationFrame> Frames;
    /// The instance's own entry (its declaration, its templates): none
    /// when the instance was not made.
    std::optional<PendingInstantiation> Base;
    /// Decided (joinLateImpls).
    bool Done = false;
  };
  std::vector<LateImpl> LateImpls;

  // The steps every instantiation of a template takes (a class's, a
  // struct's, an enum's, a function's and a generic method's).

  /// A copy of @p tmpl's code for its instance @p instName, in which
  /// @p params stand for @p args; what the copy writes with the parameters
  /// @p written (@p params when null) is recorded.
  ast::ASTCloner
  instanceCloner(const std::vector<const std::string *> &params,
                 const std::vector<ast::Type *> &args,
                 const std::string &instName, bool foreign,
                 const std::vector<const std::string *> *written = nullptr);
  /// Joins @p tmpl's `impl` blocks to its instance @p instName, of
  /// @p args, by their own names for its type parameters @p typeParams.  A
  /// block bounded on its parameters (`impl List<T is Cloneable>`) joins
  /// only the instances whose arguments meet the bounds (#369): now, or
  /// once what the bounds ask can be told (LateImpls, asked for by
  /// @p request, joinLateImpls).  Returns where its LateImpls start.
  size_t joinTemplateImpls(const ast::Decl *tmpl,
                           const std::vector<const std::string *> &typeParams,
                           const std::string &instName,
                           const std::vector<ast::Type *> &args,
                           const ModuleTemplates *origin,
                           const InstantiationFrame &request);
  /// The `impl Trait for` blocks of the instance @p instName, of type
  /// @p ty: checked, or queued until the module's are (PendingTraitImpls).
  bool checkInstanceTraitImpls(const std::string &instName, ast::Type *ty,
                               const ModuleTemplates *origin);
  /// The entry of the instance @p name of a template of @p typeParams, of
  /// @p args, whose body waits (PendingInstantiations); made while its
  /// request and its template are the innermost on the stacks.
  PendingInstantiation
  pendingInstance(const std::string &name, ast::SourceLocation loc,
                  const ModuleTemplates *origin,
                  const std::vector<const std::string *> &typeParams,
                  std::vector<ast::Type *> args, bool grows);
  /// The blocks from LateImpls[@p late] on that wait for @p base's instance
  /// are its own from here: before the outermost instance is whole, which
  /// joins them.
  void adoptLateImpls(size_t late, const PendingInstantiation &base);
  /// Set once the module's `impl` blocks, and the `impl ... for` copies of
  /// the instances made before them, are recorded (checkImplDecls): what a
  /// type implements can be told from then on.
  bool ConformancesKnown = false;
  /// An `impl Cloneable for C;` whose class has a field that was
  /// not whole when the block was read: whether `clone` can be derived is
  /// checked once it is (checkPendingCloneDerives).
  struct PendingCloneDerive {
    std::string Name;
    const ast::ClassType *Class;
    ast::SourceLocation Loc;
    bool Listed; ///< the block of an `is` entry
    const ModuleTemplates *Origin;
    std::vector<InstantiationFrame> Frames;
  };
  std::vector<PendingCloneDerive> PendingCloneDerives;
  /// Whether the `clone` of `impl Cloneable for @p name;` can be derived
  /// from the fields of @p ct: reported at @p loc when one has no clone.
  /// @p listed: the block is an `is` entry's, which the message does not
  /// quote.
  bool checkCloneDerive(const std::string &name, const ast::ClassType *ct,
                        ast::SourceLocation loc, bool listed);
  bool checkPendingCloneDerives();
  bool JoiningLateImpls = false;
  /// The instances whose fields are being resolved.
  std::unordered_set<const ast::Type *> HalfMade;
  /// The module's structs, a variant's fields too, whose fields are not
  /// resolved yet (populateStructs).
  std::unordered_set<const ast::Type *> UnlaidStructs;
  /// Whether what @p ty holds and implements can be told, and stays so: not
  /// before the module's `impl` blocks are recorded (recordConformances),
  /// for a struct of the module not laid out yet, an instance being made
  /// or one a block of LateImpls may still join, or a value or a class
  /// that holds one or derives from one.  @p made, an instance whose
  /// fields are all resolved, is taken as made.
  bool isWhole(const ast::Type *ty, const ast::Type *made = nullptr) const;
  /// Whether the bounded block @p im of an instance asked for with @p args
  /// waits in LateImpls: when an argument is not whole, or a bound is
  /// `Sendable` before every type is laid out (ConformancesKnown).
  bool joinsLater(const ast::ImplDecl *im,
                  const std::vector<ast::Type *> &args) const;
  /// Whether @p im is an `impl Cloneable for` block.
  bool isCloneableBlock(const ast::ImplDecl *im) const;
  /// Whether the `clone` of @p ct (declared by @p cd) is its own when its
  /// superclass is Cloneable: false, reported, when it inherits it, unless
  /// a block of LateImpls may give it one yet.
  bool checkOwnClone(const ast::ClassDecl *cd, ast::ClassType *ct);
  /// The copy of the template's block @p im for the instance @p instName
  /// with @p args, added to the instance's blocks (ImplsByClass).
  /// What its declarations write names the type's parameters as
  /// @p typeParams does (ASTCloner::writeParamsAs).
  ast::ImplDecl *
  cloneImplFor(ast::ImplDecl *im, const std::string &instName,
               const std::vector<ast::Type *> &args,
               const std::vector<const std::string *> &typeParams,
               bool foreign);
  /// Join the blocks of LateImpls whose bounds hold to their instances.
  bool joinLateImpls();
  /// The outermost instance being made is whole, and so is every instance
  /// it asked for: what waited for that is done (joinLateImpls,
  /// checkPendingTraitImpls, checkPendingAsyncResults).
  void instancesMade();
  /// Check the blocks of PendingTraitImpls whose types are whole, or every
  /// one when @p all: after a type's first that fails, its others are not
  /// checked, and an instance is dropped (dropInstance).
  bool checkPendingTraitImpls(bool all);
  static constexpr size_t kMaxInstantiationDepth = 16;
  /// The longest name an instantiation made inside an instantiation of its
  /// own template that would make it again with ever deeper type arguments
  /// may have, as diagnostics spell it (OD-2): a longer one is the
  /// ever-growing type argument the depth limit is for, stopped before the
  /// names grow to 2^16 or 3^16 types (SW-04).
  static constexpr size_t kMaxGrowingInstantiationName = 4096;
  /// The templates of the instantiations in progress here, outermost
  /// first: those being declared or populated, and, in an instantiation's
  /// body, the ones it was requested inside (PendingInstantiation::Templates).
  std::vector<InstantiatingTemplate> InstantiatingTemplates;
  /// Which type parameters the type arguments written in the copies of
  /// the instantiations name (ASTCloner::recordTypeArgs).
  ast::WrittenTypeArgMap WrittenTypeArgs;
  /// What the type annotations of the copies' declarations write with
  /// their templates' type parameters (ASTCloner::recordWrittenDecls).
  ast::WrittenDeclMap WrittenDecls;
  /// The call whose owner type's arguments (CallExpr::getOwnerTypeArgs,
  /// #353) an instantiation is being requested with: writtenArgParams
  /// reads that list's record for it, and the function's own otherwise.
  const ast::ASTNode *OwnerListOf = nullptr;
  /// Which type parameters of the innermost instantiation in progress the
  /// type arguments of @p written, the type application a request was
  /// written as, name: null when not known (no type application, or one
  /// of another copy's that names a type parameter).
  const std::vector<uint64_t> *
  writtenArgParams(const ast::ASTNode *written) const;
  /// How deeply each type argument of the instantiation name @p name nests
  /// its types: the most parentheses and angle brackets open at once in
  /// it.  An argument built from another (`(T, T)` of `T`) nests it once
  /// more.
  static std::vector<size_t> argumentNestings(const std::string &name);
  /// Whether the instantiation @p instName, of the template of
  /// InstantiatingTemplates[@p anchor] and requested with @p argParams
  /// (writtenArgParams) inside it, would make it ever again with deeper
  /// type arguments: one of its arguments holds one of that instantiation's
  /// nested more deeply, and, through the arguments the instantiations
  /// between pass on, goes back to where it was taken from.  By the same
  /// way from @p instName, it deepens again.
  bool argumentsGrow(size_t anchor, const std::string &instName,
                     const std::vector<uint64_t> *argParams) const;
  /// False, after reporting it, when the instantiation @p instName of
  /// @p tmpl, requested at @p loc with @p argParams inside an
  /// instantiation of @p tmpl (InstantiatingTemplates, the innermost one),
  /// grows its type arguments from that one's (argumentsGrow) and has a
  /// name over kMaxGrowingInstantiationName characters.
  /// @p grows: whether it grows from that one's, at any length.
  bool checkGrowingInstantiation(const ast::Decl *tmpl,
                                 const std::string &instName,
                                 const std::vector<uint64_t> *argParams,
                                 ast::SourceLocation loc, bool &grows);
  /// The templates stopped at a limit (the depth limit, or the name length
  /// of checkGrowingInstantiation), each with the first instances in
  /// progress where they were (InstantiationStack's first frame).  Any other
  /// instance of one requested inside one of those stops at once, with
  /// nothing reported, so that a template growing two ways at each level
  /// stops at its first path to the limit, not after each of its 2^16.
  std::unordered_map<const ast::Decl *, std::vector<InstantiationFrame>>
      StoppedTemplates;
  /// Whether the instance @p instName of @p tmpl may be made, requested at
  /// @p loc with @p argParams: @p tmpl did not stop inside the first
  /// instance in progress (that is a follow-on, SuppressedFollowOns), and
  /// it is within the depth limit and the name length of a growing one
  /// (checkGrowingInstantiation, which says whether it @p grows).  Over a
  /// limit, the error is reported, @p tmpl stops there, and @p refused
  /// records the instance as failed.
  bool mayInstantiate(const ast::Decl *tmpl, const std::string &instName,
                      const std::vector<uint64_t> *argParams,
                      ast::SourceLocation loc, bool &grows,
                      const std::function<void()> &refused);
  /// What @p tmpl is a template of: "class", "function", "method", ...
  const char *templateKind(const ast::Decl *tmpl) const;

  /// Type parameter names of the instantiation whose body or declarations
  /// are being checked (nullptr outside one).  Used to diagnose a type
  /// parameter used as a value, or as the name of a field, a parameter or a
  /// local (isTypeNameForVariable).
  const StringSet *CurrentTypeParams = nullptr;
  /// The type arguments of the template instance whose code is being
  /// checked (#368), or nullptr in the program's own code.  In a template's
  /// code a reference whose Copyable form a type argument gave (a `T` with
  /// T = `shared view Node`, Qualifier::FromArgument; an element of a `[T]`) is
  /// cloned and moved as its copy, the same object, and a `view` passes the
  /// form on to the template it calls; in the program's own code `s.clone()`
  /// of a `shared` variable is its class's clone.
  const std::vector<ast::Type *> *CurrentInstanceArgs = nullptr;
  bool inInstanceCode() const { return CurrentInstanceArgs != nullptr; }
  /// While alive, the code checked is the instance's with @p args, or the
  /// program's own when @p args is nullptr.
  class InstanceCode {
    Sema &S;
    const std::vector<ast::Type *> *Saved;

  public:
    InstanceCode(Sema &s, const std::vector<ast::Type *> *args)
        : S(s), Saved(std::exchange(s.CurrentInstanceArgs, args)) {}
    ~InstanceCode() { S.CurrentInstanceArgs = Saved; }
    InstanceCode(const InstanceCode &) = delete;
    InstanceCode &operator=(const InstanceCode &) = delete;
  };
  /// Whether @p q on a part of type @p ty, in a template's code, is a type
  /// argument's own Copyable form (the instance has `q ty` as an argument):
  /// a part's qualifier carries no FromArgument mark of its own.
  bool isArgumentForm(ast::Qualifier q, ast::Type *ty) const;
  /// Whether @p e, of type @p ty, read out of a borrow (stored, returned,
  /// passed by value), is a copy a type argument allows (#368): in a
  /// template's code, a reference held in a Copyable form a type argument
  /// gave (T = `shared view Node`), or a value of a Copyable type argument. The
  /// template's `T is Copyable` copies it, for every instance.
  bool copiesArgumentForm(const ast::Expr *e, ast::Type *ty);
  /// While alive, CurrentTypeParams is @p params: a template's declarations
  /// (its fields, its parameters, its methods' and `static fn`s') are
  /// checked with its own type parameters, not those of the generic body
  /// that instantiates it.
  class TypeParamScope {
    Sema &S;
    const StringSet *Saved;
    const ast::FuncDecl *SavedMethod;
    StringSet Params;

  public:
    TypeParamScope(Sema &s, const std::vector<const std::string *> &params);
    ~TypeParamScope() {
      S.CurrentTypeParams = Saved;
      S.ImplScopeMethod = SavedMethod;
    }
    TypeParamScope(const TypeParamScope &) = delete;
    TypeParamScope &operator=(const TypeParamScope &) = delete;
  };
  /// Open in @p scope a TypeParamScope of the names of the `impl` block
  /// @p fn was copied from, when it is an instantiation's (see
  /// ImplMethodTypeParams); otherwise leave it empty.
  void implTypeParamScope(std::optional<TypeParamScope> &scope,
                          const ast::FuncDecl *fn);
  /// The instance method whose `impl` block's names are open
  /// (implTypeParamScope): its signature, its body and the lambdas in it
  /// are in those names.  Null outside one.
  const ast::FuncDecl *ImplScopeMethod = nullptr;
  /// In the archetype check, whether the archetype @p arg meets the bound
  /// @p tr: every bound but `Copyable`, which no class meets.  An archetype
  /// stands for any type, so what a bound gives (a trait's methods) is
  /// each instance's question.
  bool archetypeMeets(const ast::Type *arg, const TraitRef &tr) const;

  /// Classes constructed inside each class's method bodies (by name).  Used to
  /// order instantiated classes for the lowering: a constructor must be
  /// emitted before a method that calls it.
  StringMap<StringSet> ConstructsEdges;

  // -- Templates of other modules (docs/design/pkm.md §4)

  /// Each registered template of another module, and its module.
  std::unordered_map<const ast::Decl *, const ModuleTemplates *>
      ForeignTemplates;
  /// Modules registered under their hidden qualifier (injectHidden).
  StringSet HiddenModules;
  /// The file each module this Sema loaded is cached under, by canonical
  /// name (ModuleTemplates::Uses).
  StringMap<std::string> ModulePaths;
  /// This module's instantiations of other modules' templates (see
  /// SemaContext::ForeignClasses).
  std::vector<ast::ClassDecl *> ForeignInstantiatedClassDecls;
  std::vector<ast::FuncDecl *> ForeignInstantiatedFuncDecls;
  /// See SemaContext::ForeignSources.
  std::unordered_map<const ast::Decl *, SemaContext::SourceFile>
      ForeignInstantiationSources;
  /// Record that @p d, an instantiation of a template of @p origin's
  /// module, points into that module's file.
  void noteForeignSource(const ast::Decl *d, const ModuleTemplates &origin);
  /// See SemaContext::ImportedNatives.
  StringSet ImportedNatives;
  /// See SemaContext::ImportedInstanceClasses.
  std::vector<ast::ClassDecl *> ImportedInstanceClassDecls;
  std::vector<ast::StructDecl *> ImportedInstanceStructDecls;
  /// The instantiations copyImportedInstance has seen, by name.
  StringSet CopiedInstances;
  /// When @p type, which this module's code uses at @p loc, is a class or
  /// struct an imported module's interface gives as an instantiation of a
  /// template this module sees (its module's TMPL), copy it and queue the
  /// copy's bodies (SemaContext::ImportedInstanceClasses), once; and the
  /// instantiations its fields hold (copyImportedParts).  Its uses are the
  /// ones that would make a copy of this module's own: a name for the type
  /// (instantiateClass, instantiateStruct), and a call of its method.
  void copyImportedInstance(ast::Type *type, ast::SourceLocation loc);
  /// Register module @p canonical, the origin of an imported instantiation
  /// (ImportedTypeOrigins), under its hidden qualifier, so that its
  /// templates are seen, when this module neither imports it nor sees it
  /// through an import's templates.
  void seeTemplatesOf(const std::string &canonical, ast::SourceLocation loc);
  /// The same for every class and struct a value of @p type holds in place
  /// or names: an optional's, an array's, a tuple's, a variant's.
  void copyImportedParts(ast::Type *type, ast::SourceLocation loc);
  /// The methods of the copy of the imported instantiation @p type of
  /// @p tmpl with @p args: @p methods, its class body's (cloned with it),
  /// then the copies of its template's `impl` blocks' and, when none is an
  /// `__init__`, its default one, which this appends.  Each signature is
  /// resolved, as an instantiation's are; the type's own methods are the
  /// ones the exporting module's interface gave it.  False, after which
  /// the copy is dropped, when one of them is not the type's.
  bool copiedMethods(const ast::Decl *tmpl,
                     const std::vector<ast::Type *> &args, ast::Type *type,
                     std::vector<ast::FuncDecl *> &methods);

  /// Register the templates of the module @p info describes under
  /// @p qualifier and @p fullModulePath, and every module their bodies
  /// name under its hidden qualifier.
  bool injectTemplates(const ModuleInfo &info, const std::string &qualifier,
                       const std::string &fullModulePath,
                       ast::SourceLocation loc);
  /// Register module @p canonical (described by @p info) under its hidden
  /// qualifier, once.
  bool injectHidden(const ModuleInfo &info, const std::string &canonical,
                    ast::SourceLocation loc);
  /// The module of template @p tmpl when it is another module's.
  const ModuleTemplates *foreignOrigin(const ast::Decl *tmpl) const;

  /// The module whose template is being checked (CurrentModule), or nullptr
  /// for this module's own code.
  const ModuleTemplates *CurrentOrigin = nullptr;
  /// This module's own file (Sema::run): an InstantiationFrame in it is a
  /// request this module's code made.
  std::string OwnSourceName;
  const std::vector<std::string> *OwnSourceLines = nullptr;
  /// While alive, the code checked is @p origin's module's (a template of
  /// another module, or this module's own code for a null origin), and
  /// diagnostics point into that module's file.
  class OriginSource {
    Sema &S;
    const ModuleTemplates *SavedOrigin;
    std::string SavedName;
    const std::vector<std::string> *SavedLines;
    bool Active;

  public:
    OriginSource(Sema &s, const ModuleTemplates *origin);
    ~OriginSource();
    OriginSource(const OriginSource &) = delete;
    OriginSource &operator=(const OriginSource &) = delete;
  };
  /// The instantiation frame for @p name requested at @p loc, in the file
  /// diagnostics currently point into.
  InstantiationFrame frameAt(const std::string &name, ast::SourceLocation loc);

  /// Register every generic declaration of the module as a template, checking
  /// its name and type parameter list.
  bool registerGenericTemplates(ast::TranslationUnit *tu);

  /// Canonical name of an instantiation: `Name<arg1, arg2>`.
  static std::string instantiationName(const std::string &templateName,
                                       const std::vector<ast::Type *> &args);
  /// The name of the class, struct or enum template @p tmpl in every module:
  /// its module's type name (canonicalTypeName, `$lib::tree::Box` for a
  /// module's, `Box` for the program's own), so no two templates share one.
  std::string templateKey(const ast::Decl *tmpl) const;
  /// The name of the instance of the class, struct or enum template @p tmpl
  /// with @p args, `$lib::tree::Box<int>`: the template's key and the
  /// arguments, so an instance belongs to its template's module as the
  /// module's types do, and the instances of two templates never share a
  /// name.
  std::string typeInstanceName(const ast::Decl *tmpl,
                               const std::vector<ast::Type *> &args) const;
  /// The instance @p instName of template @p tmpl with @p args that this
  /// module has already, recorded in @p made: one made here, nullptr for
  /// one refused (reported at its first request), or the one an imported
  /// module made, which it takes; std::nullopt for none.
  template <typename T>
  std::optional<T *>
  knownInstance(const ast::Decl *tmpl, const std::string &instName,
                const std::vector<ast::Type *> &args, StringMap<T *> &made,
                ast::SourceLocation loc);
  /// Declare the `static fn`s of template @p tmpl's blocks for @p type, its
  /// instance @p instName with @p args that an imported module made.
  void declareImportedStatics(const ast::Decl *tmpl,
                              const std::string &instName,
                              const std::vector<ast::Type *> &args,
                              ast::Type *type, ast::SourceLocation loc);

  /// Instantiate class template @p name with canonical @p args, or return the
  /// cached instantiation.  Registers the class (stub, fields, methods,
  /// constructor) immediately and queues its bodies.  Returns nullptr after
  /// reporting an error.  @p written as for instantiateStruct.
  ast::ClassType *instantiateClass(const std::string &name,
                                   const std::vector<ast::Type *> &args,
                                   ast::SourceLocation loc,
                                   const ast::ASTNode *written = nullptr);
  /// Report at @p loc that @p name, given type arguments, is no generic
  /// class: what it is instead (@p isClass: a class), or nothing.  The use
  /// of a dropped declaration or of a failed import's name is a follow-on.
  void reportNoClassTemplate(const std::string &name, bool isClass,
                             ast::SourceLocation loc);

  /// Instantiate function template @p name with canonical @p args, or return
  /// the cached instantiation.  Returns the instantiation's function name, or
  /// "" after reporting an error.  @p written as for instantiateStruct.
  std::string instantiateFunction(const std::string &name,
                                  const std::vector<ast::Type *> &args,
                                  ast::SourceLocation loc,
                                  const ast::ASTNode *written = nullptr);

  /// Names of the module's own concrete classes (set by
  /// registerGenericTemplates) and of every class whose fields and method
  /// signatures have been populated so far.  A generic class whose superclass
  /// is a local class may only be instantiated once that superclass is
  /// populated (its vtable prefix must be complete).
  StringSet LocalClassNames;
  StringSet PopulatedClasses;
  /// The default `__init__` of each class given one (declareDefaultInit).
  StringMap<const ast::FuncDecl *> DefaultInits;

  /// A failed unification: type parameter @p Param was deduced as both
  /// @p First and @p Second.
  struct InferenceConflict {
    std::string Param;
    ast::Type *First = nullptr;
    ast::Type *Second = nullptr;
  };

  /// Structural unification of a template parameter type @p pattern (which
  /// may mention type parameters as ClassType stubs) against a canonical
  /// argument type @p actual, extending @p bindings.  Returns false, filling
  /// @p conflict, on a conflicting binding (reported by the caller).  Shapes
  /// that do not match (e.g. an array pattern against a class argument) are
  /// not an inference failure: they are left to the ordinary argument check.
  bool unifyTypes(ast::Type *pattern, ast::Type *actual,
                  const StringSet &typeParams, StringMap<ast::Type *> &bindings,
                  InferenceConflict &conflict);

  /// @p a and @p b, types that differ in their parts' forms only (#368), as
  /// the one whose parts are the stronger of each pair (a unique part and a
  /// `shared` one join to the `shared` one); nullptr when they differ
  /// otherwise.  With @p values, as two elements of an array literal or two
  /// arms of a conditional, at the top or as parts: two classes join to
  /// their nearest common ancestor (`(Base, int)` of `(Base, int)` and
  /// `(Sub, int)`, #538), and a `None` beside a `T`, or a `T?` beside a `U`,
  /// to the optional of the join (`Base?` of `Sub?` and `Base`, #551).
  ast::Type *joinPartForms(ast::Type *a, ast::Type *b, bool values = false);
  /// Infer the type arguments of a generic call from its argument types.
  /// @p paramTypes are the template's declared parameter types; on success
  /// @p out holds one canonical type per type parameter, in order.  The
  /// hint on failure spells the call with them as @p spelling
  /// (`Tmpl<...>(...)` by default).  The type parameters the arguments
  /// leave open are taken from @p expected, the type the call's value flows
  /// into, matched against the template's result type @p resultPattern
  /// (`p: (int, Str?) = paired(1)` gives `paired`'s `U`).  The arguments
  /// @p argExprs, when given, are those the types are of: a literal of
  /// numbers, an argument or a part of a tuple literal one
  /// (holdsLiteralOfNumbers), is typed again against
  /// the type the rest give its part of the parameter, its argument's entry
  /// of @p argTypes with it.
  bool inferTypeArgs(const std::string &templateName,
                     const std::vector<const std::string *> &typeParams,
                     const std::vector<ast::Type *> &paramTypes,
                     std::vector<ast::Type *> &argTypes,
                     ast::SourceLocation loc, std::vector<ast::Type *> &out,
                     const std::string &spelling = "",
                     ast::Type *resultPattern = nullptr,
                     ast::Type *expected = nullptr,
                     const std::vector<ast::Qualifier> &argForms = {},
                     const std::vector<ast::Expr *> *argExprs = nullptr);
  /// The forms inference binds (#368): each argument's `shared` or `atomic
  /// shared` one, its parameter's mode given by @p modeOf (a by-value or
  /// `edit` `T` binds `shared view Node` for a `shared view Node` argument; a
  /// `view` the plain type, but in a template's code a type argument's form).
  std::vector<ast::Qualifier>
  inferenceForms(const std::vector<ast::Expr *> &args,
                 const std::function<ast::ParamMode(size_t)> &modeOf);

  /// Resolve a call whose callee is a template (or carries explicit type
  /// arguments): instantiate and rewrite the callee name.  A generic
  /// function's type arguments its arguments leave open come from
  /// @p expected, the type its value flows into.  Returns false after
  /// reporting an error.
  bool resolveGenericCall(ast::CallExpr *node,
                          std::vector<ast::Type *> &argTypes,
                          ast::Type *expected = nullptr);
  /// What inferStaticOwnerArgs did.
  enum class OwnerInference {
    Inferred, ///< the owner's arguments are in its out-parameter
    Reported, ///< the arguments contradict it, reported
    Open,     ///< nothing decides them: they are to be written
  };
  /// The type arguments of @p owner, the generic type @p tmpl, for the call
  /// @p node of its `static fn` @p member written without them (`G::mk(3)`,
  /// #479), inferred as a constructor's are: from the arguments' types
  /// @p argTypes, and from @p expected through its result.  Of a generic one,
  /// its own arguments @p typeArgs are inferred with them unless written.
  /// Several blocks that declare one (conditional blocks) are each tried,
  /// and inferred only if all those that infer it agree.  One that no block
  /// declares is reported (`'SB' has no static function 'nope'`), or is a
  /// follow-on of the refused block that does.
  OwnerInference
  inferStaticOwnerArgs(ast::CallExpr *node, const ast::Decl *tmpl,
                       const std::string &owner, const std::string &member,
                       const std::vector<ast::Type *> &typeArgs,
                       std::vector<ast::Type *> &argTypes, ast::Type *expected,
                       std::vector<ast::Type *> &ownerArgs);

  /// True when @p name is a conversion target (`Str`, `int`, `float`,
  /// `bool`, `char`), i.e. `name<Source>(value)` is
  /// a conversion, or the spelled form (`int<float>`) checkConversion rebinds
  /// such a call to.
  static bool isConversionTarget(std::string_view name);

  /// True when @p node is a call of the `Str` constructor rather than a
  /// conversion: `Str(s)` with a `Str` argument, or a `Str(...)` call whose
  /// argument count or argument is already wrong.
  bool isStrConstruction(ast::CallExpr *node,
                         const std::vector<ast::Type *> &argTypes) const;

  /// The conversion `Str<source>` of a type no runtime conversion takes, in
  /// @p pair: a type with a text (hasText) is its `toString()`, spelled
  /// `Str<T>` (the lowering's showCallOf), and a `Str` is the constructor,
  /// itself.  Returns false after reporting, at @p loc, a type without one.
  bool textConversion(ast::Type *source, ast::SourceLocation loc,
                      ConversionPair &pair);

  /// Check a conversion constructor without its type argument, `Target(value)`
  /// (#88): it picks the specialization whose source is exactly the
  /// argument's type (`Str(n)` with an `int` is `Str<int>(n)`), or reports
  /// that there is none.  Rebinds the callee like checkConversion.
  ast::Type *inferConversion(ast::CallExpr *node,
                             const std::vector<ast::Type *> &argTypes);

  /// Rebind a checked conversion @p node to @p pair's spelled form and
  /// return its result type, the target.
  ast::Type *applyConversion(ast::CallExpr *node, const ConversionPair *pair);

  /// Check a conversion constructor `Target<Source>(value)` (#64, #88): the
  /// pair must be one of a primitive target's closed set of specializations,
  /// or a `Str` of a type with a text (textConversion), and the argument
  /// must have exactly the Source type.  Rebinds the callee to the spelled
  /// conversion (`names::kConvIntFloat`, ...) for the lowering and returns
  /// the result type, or nullptr after reporting an error.
  ast::Type *checkConversion(ast::CallExpr *node,
                             const std::vector<ast::Type *> &argTypes);

  /// Check the bodies of every pending instantiation (transitively).
  bool checkPendingInstantiations();
  /// Check the bodies of the pending instantiations, and of those they
  /// queue in turn, and empty the list; move to @p held each one made only
  /// for failed bounds so far (madeOnlyForFailedBounds).
  bool checkPendingInstantiationBodies(std::vector<PendingInstantiation> &held);

  /// Append the instantiated declarations to the TranslationUnit.
  void injectInstantiations(ast::TranslationUnit *tu);

public:
  /// @p frontendName names the frontend used to parse imported modules; ""
  /// selects the build's default.  The driver passes the frontend it parsed
  /// the main file with, so one program is parsed by one frontend.
  explicit Sema(ast::ASTContext &ctx, DiagEngine &diags,
                const std::string &projectRoot = "",
                const std::string &frontendName = "");

  /// How run() checks the program's entry point, `main` (#132).  A module
  /// that is imported, or analysed on its own, needs none; a program that is
  /// built or run needs `fn main() -> int` or `fn main(args: view [Str]) ->
  /// int`.
  enum class EntryPoint {
    None,       ///< no check (the default; imported modules)
    IfDeclared, ///< a declared `main` must have an entry-point signature
    Required,   ///< ... and the program must declare one
  };
  void setEntryPointCheck(EntryPoint check) { EntryPointCheck = check; }

private:
  EntryPoint EntryPointCheck = EntryPoint::None;
  /// The check EntryPointCheck selects, over the main file's declarations.
  bool checkEntryPoint(ast::TranslationUnit *tu,
                       const std::vector<ast::FuncDecl *> &declaredFns);

public:
  // Entry point -- run semantic analysis on a TranslationUnit.
  // Returns a SemaContext whose bool operator is true on success.
  SemaContext run(ast::TranslationUnit *tu);

  // Access diagnostics after analysis.
  const std::vector<Diagnostic> &getDiagnostics() const {
    return Diags.getDiagnostics();
  }
  unsigned getErrorCount() const {
    return Diags.getErrorCount() + ImportedModuleErrors;
  }
  bool hasErrors() const { return getErrorCount() > 0; }

  // -- Visitor overrides

#define SEMA_VISIT(Kind, Name, Cast) bool visit##Name(ast::Cast *node);
  PAYKAN_STMT_NODES(SEMA_VISIT)
  PAYKAN_DECL_NODES(SEMA_VISIT)
  PAYKAN_TOPLEVEL_NODES(SEMA_VISIT)
#undef SEMA_VISIT
};

} // namespace sema
} // namespace paykan
