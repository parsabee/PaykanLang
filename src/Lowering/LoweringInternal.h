// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Internal declarations of the AST -> PIR lowering, the single home of the
// ownership rules (docs/pir.md §7): what every expression's value is
// (borrowed or owned), where retains, releases and string-temporary
// teardowns go, and how scopes are cleaned up.

#pragma once

#include "ASTContext.h"
#include "ASTVisitor.h"
#include "Sema.h"
#include "paykan/lowering/Lowering.h"
#include "paykan/modules/ModuleResolver.h"
#include "paykan/pir/Builder.h"
#include "paykan/pir/PIR.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace paykan::lowering {

using pir::Val;

/// The type name @p name as a program's text shows it: each type in it by
/// the name its module writes (`Pair<Node>` for `Pair<$lib::tree::Node>`),
/// a type being named by its module in the program
/// (Sema::canonicalTypeName).
std::string writtenTypeName(const std::string &name);

/// Ownership classification of an emitted expression value: Borrowed values
/// are left alone by the consumer, Owned ones are torn down by it (a tracked
/// raw string temporary with PaykanString_destroy, a fresh +1 box with
/// Paykan_release).
struct ExprValue {
  enum class Ownership { Borrowed, Owned };
  Val V;
  Ownership Own = Ownership::Borrowed;

  ExprValue() = default;
  ExprValue(Val v, Ownership own) : V(std::move(v)), Own(own) {}
  static ExprValue borrowed(Val v) {
    return {std::move(v), Ownership::Borrowed};
  }
  static ExprValue owned(Val v) { return {std::move(v), Ownership::Owned}; }
  bool isOwned() const { return Own == Ownership::Owned; }
};

/// Program-wide lowering state shared by every ModuleLowering: the modules
/// lowered so far (imports are lowered before their importer), where each
/// class is defined, and the SemaContext tree for import resolution.
struct ProgramLowering {
  const sema::SemaContext &Top;
  std::string ProjectRoot;
  std::ostream &Errs;
  /// The driver's resolver, or nullptr: a module it loaded from a `.pkm`
  /// is decoded, not lowered.
  modules::ModuleResolver *Resolver;
  /// Lowered modules in completion order (imports first); stable addresses.
  std::deque<pir::Module> Modules;
  /// The imports by canonical module name (Sema's identity of a module;
  /// nullptr while one is being lowered) and by the name the PIR gives them
  /// (claimName).
  std::unordered_map<std::string, pir::Module *> ByCanonical;
  std::unordered_map<std::string, pir::Module *> ByName;
  /// Every module name handed out (the main module's included).
  std::unordered_set<std::string> UsedNames;
  /// Class name -> name of the module whose ClassDecl defines it.
  std::unordered_map<std::string, std::string> ClassOrigins;
  /// An instantiation of another module's generic function
  /// (`$<module>::f<int>`) -> name of the module that emits it.
  std::unordered_map<std::string, std::string> FuncOrigins;
  /// The instantiations of other modules' templates (classes and
  /// functions), each emitted by the first module lowered that needs it.
  std::unordered_set<std::string> ForeignInstantiations;
  /// Each lowered or loaded module's direct imports, by canonical name.
  std::unordered_map<std::string, std::vector<std::string>> ImportsOf;
  /// Every SemaContext reachable from Top, keyed by canonical module name.
  std::unordered_map<std::string, const sema::SemaContext *> Contexts;
  bool Indexed = false;
  /// What the main module's code may know of the program (lowerProgram).
  World MainWorld = World::Open;
  /// Prints the lowering's warnings to Errs, as Sema prints its own.
  sema::DiagEngine Warnings;
  /// The places (file, line, column) warned about: once each, though
  /// several instantiations of a generic body reach one, and every module
  /// that uses an instantiation of another module's template lowers a copy
  /// of it.
  std::set<std::tuple<std::string, size_t, size_t>> Warned;

  ProgramLowering(const sema::SemaContext &top, std::string projectRoot,
                  std::ostream &errs, modules::ModuleResolver *resolver)
      : Top(top), ProjectRoot(std::move(projectRoot)), Errs(errs),
        Resolver(resolver), Warnings(errs) {}

  /// Warn @p msg at @p loc of @p file, unless that place was warned about.
  void warn(const sema::SemaContext::SourceFile &file, ast::SourceLocation loc,
            const std::string &msg);
  const sema::SemaContext *lookupImportContext(const std::string &canonical);
  /// Reserve @p name for a module, or `name.2`, `name.3`, ... when another
  /// module already has it.
  std::string claimName(const std::string &name);
  /// Lower (or, when the resolver loaded it from a `.pkm`, decode) the
  /// module of canonical name @p name once, and return it.
  pir::Module *lowerImport(const std::string &name);
  /// The module @p name is of when it is under a hidden qualifier:
  /// `$<module>::f`, named in the body of that module's template, or
  /// `$<module>::T::f` for a `static fn` of one of its types.  That is the
  /// longest prefix naming a lowered module (a submodule's name has its
  /// parent's as a prefix), and @p symbol is set to the rest, the name
  /// as the module writes it (the module names a `static fn` of its type
  /// by the type's canonical name, all of @p name); nullptr when no prefix
  /// does.
  const pir::Module *hiddenOrigin(const std::string &name,
                                  std::string &symbol) const;
};

/// Lowers ONE module (translation unit).  Imported modules get their own
/// instance (see LoweringProgram.cpp); the SymbolOrigins and the set of
/// already-lowered modules are shared across the program.
class ModuleLowering : public ast::ASTVisitor<ModuleLowering, Val> {
public:
  /// @p canonical is the module's canonical name, empty for the main
  /// module.
  ModuleLowering(ProgramLowering &program, const sema::SemaContext &semaCtx,
                 std::string moduleName, std::string canonical = "");

  /// Lower @p tu into Module.  Returns false after an internal error.
  bool run(ast::TranslationUnit *tu);

  pir::Module takeModule();

  /// Lower @p node; a statement once its held reads are noted
  /// (noteHeldReads, noteBorrowedReads).
  Val visit(ast::ASTNode *node);

  // -- Visitor overrides
#define LW_VISIT(Kind, Name, Cast) Val visit##Name(ast::Cast *node);
  PAYKAN_STMT_NODES(LW_VISIT)
  PAYKAN_DECL_NODES(LW_VISIT)
  PAYKAN_TOPLEVEL_NODES(LW_VISIT)
#undef LW_VISIT

private:
  ProgramLowering &PL;
  std::string Canonical;
  ast::ASTContext &ASTCtx;
  const sema::SemaContext &SemaCtx;
  std::ostream &Errs;
  /// The file the declaration being lowered points into: the module's, or
  /// for an instantiation of another module's template, that module's
  /// (SemaContext::ForeignSources).
  const sema::SemaContext::SourceFile *Source;

  /// Functions reachable through this module's imports: the qualified name
  /// used at call sites (`helper::add`, `path::to::helper::add`) -> the
  /// defining module and the plain symbol there.
  struct ImportedFn {
    std::string Module;
    std::string Plain;
  };
  std::unordered_map<std::string, ImportedFn> ImportedFunctions;
  /// Lower this module's imports and note what it uses of them; false,
  /// reported, when one cannot be lowered (the module is not lowered then).
  bool processImports(ast::TranslationUnit *tu);
  /// Mark this module's instantiations of templates shared (pir::Function::
  /// Shared): the classes and structs whose names carry type arguments,
  /// their functions, and the copies of other modules' generic functions.
  void markShared();
  /// The instantiations of other modules' templates this module emits:
  /// those of SemaContext::ForeignClasses / ForeignFunctions that no module
  /// lowered before it emits (each is emitted once per program).
  std::vector<ast::ClassDecl *> ForeignClasses;
  std::vector<ast::FuncDecl *> ForeignFuncs;
  std::vector<ast::StructDecl *> ForeignStructs;
  std::vector<ast::EnumDecl *> ForeignEnums;
  /// Whether @p recv is storage of its own, which an enum's method is
  /// handed as it is (emitReceiverAddress), rather than a temporary.
  static bool receiverIsPlace(const ast::Expr *recv);
  /// The classes and structs this module defines: its own, and its copies
  /// of other modules' instantiations (which another module may have
  /// defined first: ProgramLowering::ClassOrigins).
  std::unordered_set<std::string> OwnTypes;
  /// In the main module of a closed world (World::Closed), the classes
  /// derived from each class it defines: all of them are its own
  /// (indexSubclasses, isClosedClass).
  std::unordered_map<const ast::ClassType *, std::vector<ast::ClassType *>>
      Subclasses;
  void indexSubclasses(const std::vector<ast::ClassDecl *> &classes);

  pir::Module Mod;
  /// Functions in declaration order with stable addresses (the module vector
  /// is filled from this when the module is taken).
  std::deque<pir::Function> Funcs;
  /// Every program function by its PIR name in this module (definitions and
  /// module externs).  Runtime externs are not in it (RuntimeFuncs).
  std::unordered_map<std::string, pir::Function *> FuncByName;
  /// This module's native functions (instances included), by name.
  std::unordered_map<std::string, const ast::FuncDecl *> NativeDecls;
  /// Runtime extern functions declared in this module, by C symbol (their
  /// PIR name is pir::runtimeName(symbol)).
  std::unordered_map<std::string, pir::Function *> RuntimeFuncs;
  /// Module externs by origin, "<defining module>\n<symbol there>".
  std::unordered_map<std::string, pir::Function *> ExternByOrigin;
  std::unordered_map<std::string, pir::Class *> ClassByName;
  std::deque<pir::Class> Classes_;
  std::unordered_set<std::string> ExternGlobals;

  pir::Builder B;

  // -- Scoped symbol table (name -> local slot)

  struct Scope {
    Scope *Parent = nullptr;
    std::unordered_map<std::string, pir::LocalId> Locals;
    std::unordered_map<std::string, ast::Type *> ASTTypeMap;
    /// Variables whose slot stores an owned PaykanShared* box.
    std::unordered_set<std::string> SharedVars;
    /// `weak` variables (docs/language/16-memory.md): their slot
    /// stores a weak reference, loaded as a fresh +1 box on every read.
    std::unordered_set<std::string> WeakVars;
    struct VarMeta {
      pir::LocalId Local;
      ast::Type *ASTType;
      bool Weak = false; // released with weak.release, not release
      bool Mem = false;  // a value held in memory, released in place
    };
    /// What this scope's exit lets go, in declaration order: its owned
    /// variables (the `weak` ones among them) and its values held in
    /// memory that hold a reference or run a `__deinit__`.  They go in the
    /// reverse order, a value among the references as it was declared
    /// among them, so what a `__deinit__` prints or frees is in one order.
    std::vector<VarMeta> DeclOrder;
    /// `edit` parameters declared in this scope: their local holds the
    /// address of the caller's storage, of this type.
    std::unordered_map<std::string, pir::Type> InoutVars;
    /// The type each of them was declared with, which an assignment never
    /// narrows as it does ASTTypeMap's (visitAssignStmt): the type of the
    /// storage it names.
    std::unordered_map<std::string, ast::Type *> InoutPlaceTypes;
    /// The function's names for storage it never hands on: a method's
    /// `self`, its `edit`, `view` and slice parameters (markStable).
    std::unordered_set<std::string> StableVars;
    /// Extra owned boxes released at scope exit (e.g. a match subject).
    std::vector<Val> PendingReleases;
    /// The temporaries a `match` subject was read from, kept until the
    /// match ends (emitMemMatchSubject): a MemTemp's value, type and
    /// length each.
    std::vector<std::tuple<Val, ast::Type *, Val>> PendingMemTemps;
    /// What keeps each `edit` local's storage alive (holdObjects): a box's
    /// slot (null ASTType) or a value held in memory.
    std::unordered_map<std::string, std::vector<VarMeta>> ObjectHolds;
    /// A `match` arm's `n: edit T` (bindInoutArm): after n's last use in
    /// the arm (emitArmBody), or at the scope's exit by any way out before
    /// it, ahead of every release, n's own value (`Binding`, of type
    /// `BindTy`) is assigned back to the subject's storage, whose address
    /// `Place` holds and whose type is `PlaceTy`.  For a value held in
    /// memory, n is the part at `Offset`, after the word `Header` (a
    /// variant's tag, an optional's presence flag; none for the whole).
    /// A scalar or a reference n is stored there.  An n that is itself a
    /// tagged union of several of the subject's cases (a set value, a
    /// narrower result) goes back as the case its tag names: `Tags` maps
    /// each of n's tags to the subject's.
    struct WriteBack {
      const ast::MatchArm *Arm;
      pir::LocalId Place;
      pir::LocalId Binding;
      ast::Type *PlaceTy;
      ast::Type *BindTy;
      int64_t Offset;
      Val Header;
      std::vector<std::pair<int64_t, int64_t>> Tags = {};
      /// Whether the code a release runs may reach the subject's storage
      /// (placeMayBeReached): the replaced value goes after the store.
      bool Reached;
    };
    std::vector<WriteBack> WriteBacks;

    explicit Scope(Scope *parent = nullptr) : Parent(parent) {}

    bool hasLocal(const std::string &name) const;
    pir::LocalId lookup(const std::string &name) const; // asserts found
    bool isOwned(const std::string &name) const;
    /// Whether @p name is a `weak` variable (of this scope or an enclosing
    /// one, up to the scope that declares it).
    bool isWeak(const std::string &name) const;
    ast::Type *lookupASTType(const std::string &name) const;
    void updateASTType(const std::string &name, ast::Type *newTy);
    void declare(const std::string &name, pir::LocalId local, ast::Type *astTy);
    /// A `weak` variable of type @p astTy (`T?` of a class), whose local
    /// (of type `weak`) is released with weak.release at scope exit.
    void declareWeak(const std::string &name, pir::LocalId local,
                     ast::Type *astTy);
    /// A borrowed, never-released raw-object binding: `self` (the caller
    /// owns the object for the whole call, and Sema rejects assignments to
    /// `self`).  Match-arm bindings are ordinary owned variables, or names
    /// for their subject's (declareAlias; see emitTypeArmBody in
    /// LoweringMatch.cpp).
    void declareUnowned(const std::string &name, pir::LocalId local,
                        ast::Type *astTy);
    /// @p name, of type @p astTy, for the variable @p of: its local, owned
    /// or not, stable or not, an address of storage or not (a `lock`
    /// block's binding), as @p of is, and released only as @p of is.
    /// A match arm's `view` of a subject that is a borrow itself
    /// (ast::MatchArm::bindsUncounted): it counts what the subject counts,
    /// and is lent where the subject is.
    void declareAlias(const std::string &name, const std::string &of,
                      ast::Type *astTy);
    /// An `edit` parameter of type @p astTy, whose local holds the address
    /// of a @p pointee: the caller's storage, never owned here.
    void declareInout(const std::string &name, pir::LocalId local,
                      pir::Type pointee, ast::Type *astTy);
    /// The type an `edit` parameter @p name points to; Void for any other
    /// variable.
    pir::Type inoutType(const std::string &name) const;
    /// The type of the storage the `edit` name @p name names, as it was
    /// declared; null for any other variable.
    ast::Type *inoutPlaceType(const std::string &name) const;
    /// Mark @p name, declared in this scope, as storage the function never
    /// hands on: what it names outlives the function's own variables, which
    /// it may hand on at their last use (docs/pir.md §12).
    void markStable(const std::string &name) { StableVars.insert(name); }
    /// Whether the variable @p name is such storage (markStable).
    bool isStable(const std::string &name) const;
    Scope *findOwner(const std::string &name);
  };

  Scope *CurrentScope = nullptr;

  /// AST return type of the function being emitted (nullptr at top level).
  ast::Type *CurrentFuncReturnASTType = nullptr;

  /// ClassType of the method being emitted (nullptr otherwise).
  ast::ClassType *CurrentMethodClassType = nullptr;
  /// The method being emitted is that class's `__init__`.
  bool EmittingInit = false;
  /// The assignments of the `__init__` being emitted that give a field of
  /// its class's body its first value, in the object `new` zeroed: one of a
  /// reference field releases no old value (emitInitBody,
  /// lowerMemberAssignStmt).
  std::unordered_set<const ast::MemberAssignStmt *> FirstFieldStores;
  /// The parts of a compound assignment's target evaluated once
  /// (`xs[c.next()] += 1` calls `next` once), by the target's node and by
  /// its copy's in the value (EvaluateTargetOnce): ExprEmitter::visit and
  /// emitMemRead hand the value out for either, and exprProducesFreshBox
  /// says neither is a fresh reference (the statement holds the one a fresh
  /// one hands over).
  std::unordered_map<const ast::Expr *, Val> EvaluatedOnce;
  class EvaluateTargetOnce;

  struct LoopContext {
    Scope *EnclosingScope;
  };
  std::vector<LoopContext> LoopStack;

  // -- Builtin function table (Paykan name -> runtime symbol)

  struct FunctionInfo {
    const char *RuntimeName;
    pir::Signature Sig;
  };
  std::unordered_map<std::string, FunctionInfo> FunctionTable;
  std::unordered_set<std::string> IdentityCtors;
  void bootstrapBuiltins();

  bool HadInternalError = false;
  void reportInternalError(const std::string &msg);

  // -- Module-level interning

  std::unordered_map<std::string, std::string>
      InternedStrings; // content -> @sym
  std::unordered_map<std::string, std::string> InternedTupleLayouts;
  std::unordered_map<std::string, std::string> InternedEnumLayouts;
  /// The functions that call a struct's or an enum's own `equals` and
  /// `toString` for the runtime (slotFunction), by the type and whether it
  /// is the text.
  std::map<std::pair<const ast::Type *, bool>, std::string> SlotFunctions;
  /// Each tagged union's carrier (enumCarrier).
  std::unordered_map<const ast::EnumType *, ast::TupleType *> EnumCarriers;
  std::unordered_map<std::string, std::string> InternedTypeDescriptors;

  /// Address (ptr) of the interned C-string global holding @p content.
  Val internString(const std::string &content);
  /// The module's static string object of @p content (a `strobj` global,
  /// one per text): a shared string literal's value, an `obj` that is
  /// immortal (#363).
  Val internStringObject(const std::string &content);
  std::unordered_map<std::string, std::string>
      InternedStringObjects; // content -> @sym

  // -- Declarations

  /// Declare a runtime function by its C symbol (signature from the ABI
  /// table) and return the declaration, named `$rt.<symbol>` in PIR.
  const pir::Function &declareRuntime(const std::string &symbol);
  /// Declare a runtime extern object/vtable global by its C symbol and
  /// return a Val naming it (`@$rt.<symbol>`).
  Val externGlobal(const std::string &symbol, pir::ExternGlobal::Kind kind);
  Val externVTable(const std::string &symbol);
  /// Get-or-create a module function (body filled in later).
  pir::Function *getOrCreateFunction(const std::string &name,
                                     const pir::Signature &sig);
  /// Find a callable function: defined here, or declared extern from the
  /// module that defines it (through ImportedFunctions).  nullptr if unknown.
  pir::Function *lookupFunction(const std::string &name);
  /// Like lookupFunction for a class's generated function (`C`, `C.m`,
  /// `C.destroy`): found locally, or declared extern from the module that
  /// defines class @p ct (ProgramLowering::ClassOrigins).
  pir::Function *lookupClassFunction(ast::ClassType *ct,
                                     const std::string &symbol);
  /// The same for the class or struct named @p typeName (a struct's
  /// functions are `S`, its constructor, and `S.m`, its methods).
  pir::Function *lookupTypeFunction(const std::string &typeName,
                                    const std::string &symbol);
  /// Declare @p fn (defined in module @p modulePath) as extern here, named
  /// @p localName in this module (or a variant of it, if that is taken).
  pir::Function *declareExternFrom(const pir::Function &fn,
                                   const std::string &modulePath,
                                   const std::string &localName);
  /// This module uses @p name, declared extern: when it is an instantiation
  /// of another module's template that no dependency of this module has a
  /// copy of (typeOrigin), the module that emits it is this program's
  /// choice, so this module is not cached (docs/design/pkm.md §4.8).
  void noteExternUse(const std::string &name);
  /// The module whose class or struct @p type this module's externs name,
  /// or null.  For an instantiation (`Box<int>`) that is the first of this
  /// module's dependencies, nearest first, whose PIR has a copy of it:
  /// every program this module is in has that module, so this module's PIR
  /// does not depend on the program.  Otherwise, and for an instantiation
  /// no dependency has, it is the module that defines it in this program.
  const std::string *typeOrigin(const std::string &type);
  /// The instantiations typeOrigin found in a dependency.
  std::unordered_set<std::string> DependencyOrigins;
  /// typeOrigin's answers (pointers into module names and ClassOrigins,
  /// which do not move).
  std::unordered_map<std::string, const std::string *> TypeOrigins;
  /// The canonical names of the modules this one imports, in import order.
  std::vector<std::string> DirectImports;

  /// Call a runtime function by its C symbol.
  Val callRuntime(const std::string &symbol, const std::vector<Val> &args,
                  std::string resultName = "");

  // -- RAII helpers

  struct ScopeGuard {
    ModuleLowering &L;
    Scope ScopeObj;
    explicit ScopeGuard(ModuleLowering &l);
    ~ScopeGuard();
  };

  /// Saves and restores all per-function emission state around one body,
  /// which starts with the parameters' prologue (emitParamPrologue).
  struct FunctionStateGuard {
    ModuleLowering &L;
    pir::Builder::State SavedBuilder;
    ast::Type *SavedRetASTType;
    ast::ClassType *SavedMethodClassType;
    std::unordered_set<pir::ValueId> SavedStringTemps;
    std::vector<LoopContext> SavedLoops;
    size_t SavedReleasesInPlace = 0;
    FunctionStateGuard(ModuleLowering &l, pir::Function *fn,
                       ast::Type *retASTType, ast::ClassType *methodClassTy);
    ~FunctionStateGuard();
    FunctionStateGuard(const FunctionStateGuard &) = delete;
    FunctionStateGuard &operator=(const FunctionStateGuard &) = delete;
  };

  // -- Type helpers

  pir::Type toPIRType(ast::Type *ty);
  bool isObjectElementType(ast::Type *elemTy) const;
  ast::Type *canonicalizeDeclType(ast::Type *ty);
  ast::ClassType *resolveExprClassType(ast::Expr *expr);
  pir::Signature functionSignature(ast::FuncDecl *node);
  pir::Function *declareFunctionPrototype(ast::FuncDecl *node);

  // -- The concurrency prototype (docs/design/concurrency.md)

  /// A `parallel for`: a counted `while` with the parallel annotation
  /// (pir::Parallel), its reductions accumulated in partials.
  Val emitParallelFor(ast::ForStmt *node);
  /// An assignment to an `atomic` variable: a store or an atomic add.
  Val emitAtomicAssign(ast::AssignStmt *node);
  /// An assignment to the `atomic` field of the object @p objPtr (of class
  /// @p ct): a store, an atomic add, or the cell of a handle; false after
  /// an error.
  bool emitAtomicFieldAssign(ast::MemberAssignStmt *node, ast::AtomicType *at,
                             ast::ClassType *ct, const Val &objPtr);
  /// The same for a struct's `atomic` field, whose slot is at @p addr: the
  /// slot holds the cell, so a store or an add writes what the cell holds,
  /// and only a cell moved in replaces the slot.  False after an error.
  bool emitAtomicSlotAssign(ast::MemberAssignStmt *node, ast::AtomicType *at,
                            const Val &addr);
  /// The operation @p kind with @p value on the cell slot at @p addr (a
  /// struct's field, a tuple's element or an array's) holding @p at, its
  /// temporaries named after @p name.  False after an error.
  bool emitCellSlotAssign(ast::AssignStmt::AtomicKind kind, ast::Expr *value,
                          ast::AtomicType *at, const Val &addr,
                          const std::string &name);
  /// Whether @p e is an `atomic` place read as its handle (Sema's
  /// AtomicHandle on an identifier or a member access).
  static bool isAtomicHandleExpr(const ast::Expr *e);
  /// A new cell of the `atomic` type holding @p inner, with the value @p v.
  Val emitAtomicNew(ast::Type *inner, const Val &v, const std::string &name);
  /// The value of the cell @p cell (a box) holding @p inner, read atomically
  /// and in the type's canonical form.
  Val emitAtomicLoad(ast::Type *inner, const Val &cell,
                     const std::string &name);
  /// Stores @p v in the cell atomically.
  void emitAtomicStore(ast::Type *inner, const Val &cell, const Val &v);
  /// Adds @p v (or its negation) to the cell atomically; the value found,
  /// as emitAtomicLoad gives it.
  Val emitAtomicAdd(ast::Type *inner, const Val &cell, const Val &v,
                    bool negate, const std::string &name);
  /// A new cell holding @p e, a number of type @p inner.
  Val emitNewAtomicCell(ast::Type *inner, ast::Expr *e,
                        const std::string &name);
  /// The handle @p cell, read from @p handle, is used once @p later have
  /// been evaluated: whether the operation owns a reference to release
  /// after it (a temporary's, or a hold when one of them runs code).
  bool holdCell(const Val &cell, ast::Expr *handle,
                const std::vector<ast::Expr *> &later);
  /// Whether evaluating @p e calls anything.
  static bool runsCode(ast::Expr *e);
  /// `a[i] = v`, `a[i] += v`, `a[i] -= v` of a cell element.
  Val emitAtomicElementAssign(ast::SubscriptAssignStmt *node);
  /// @p v, of the value type held in a cell, as the cell's 64 bits: an
  /// integer, a bool or a char as an i64, a float as an f64.
  Val atomicToRaw(ast::Type *inner, const Val &v);
  /// The cell's 64 bits @p raw as a value of @p inner.
  Val atomicFromRaw(ast::Type *inner, const Val &raw, const std::string &name);
  /// Set while an `__init__` body is emitted (emitInitBody): an assignment
  /// to an `atomic` field finds no cell on the field's first value.
  bool InInitBody = false;
  /// The program's `main` for an `async fn main` (@p task): starts the task
  /// and awaits its result.
  void emitAsyncMainEntry(const pir::Function &task);
  /// Whether a call of @p fn starts a task (not the program's `async fn
  /// main`, whose caller is the entry point).
  bool startsAsyncTask(const ast::FuncDecl *fn) const;
  /// The call `await` is about to wait for, and what it held for its task
  /// to release once it has: a receiver lent to the task, or a temporary.
  const ast::FuncDecl *EntryPoint = nullptr;
  const ast::Expr *AwaitedCall = nullptr;
  std::function<void()> AfterAwait;
  /// What an async method's receiver is at the start of its task.
  enum class AsyncReceiver { None, Object, Struct };
  /// The function an `async fn` runs as a task, whose result is @p result.
  pir::Function *declareAsyncTask(const pir::Function *start, ast::Type *result,
                                  AsyncReceiver receiver);
  /// A task's result that is not 64 bits of a value: a pointer to it.
  static bool asyncResultOnHeap(const ast::Type *result);
  /// The body of @p start, which an `async fn` is called by: a plain
  /// function, so a virtual call and another module can reach it, that
  /// starts @p task and returns the handle.
  void emitAsyncStart(pir::Function &start, const pir::Function &task,
                      const std::vector<ast::Type *> &params,
                      const std::vector<ast::Param> &decls,
                      AsyncReceiver receiver);

  // -- Ownership predicates

  bool exprAlreadyShared(ast::Expr *expr) const;
  bool exprProducesFreshBox(ast::Expr *expr) const;
  /// A lambda, or a function used as a value: a fresh closure box.
  static bool isFunctionValueExpr(const ast::Expr *expr);
  /// A tagged union's variant made here: `E::B(x)`, or `E::A` of an enum
  /// with fields.
  static bool isVariantExpr(const ast::Expr *expr);
  ExprValue classifyExpr(ast::Expr *expr, const Val &val) const;
  void releaseIfOwned(const ExprValue &ev);

  /// The reads noteHeldReads and noteBorrowedReads found, which take a
  /// reference of their own.
  std::unordered_set<const ast::Expr *> HeldReads;
  /// The box reads of storage the function never hands on that
  /// noteBorrowedReads found in use where a call that may let go of
  /// references is made, though of none of their slot's class: read in
  /// place, the slot keeps their reference while they are used, and their
  /// load says so (`stable`, docs/pir.md §6), unless another call holds
  /// them (isStableRead).
  std::unordered_set<const ast::Expr *> StableReads;
  /// Note the reads among statement @p s's own expressions (not those of
  /// the statements in it) that a later part of the statement may replace
  /// while their value is in use: of a variable that holds a reference, in
  /// a statement that also passes it to an `edit` parameter, calls a
  /// method of its struct that may change it (ast::Expr::isChangedByCall)
  /// or moves it (#425).  Such a read takes a reference of its own,
  /// released once it is used: a box, retained (exprProducesFreshBox), or
  /// a value held in memory, copied into a temporary (emitMemValue).  A
  /// string read from a variable the statement moves is a string of its
  /// own (DetachedReads).
  void noteHeldReads(ast::Stmt *s);
  /// Note the reads among statement @p s's own expressions of storage the
  /// function does not own (an object's, or what an `edit` parameter, a
  /// value passed by address or a struct method's `self` names) that a call
  /// may replace while their value or storage is in use: one given an
  /// object, or that storage to change (LoweringHolds.cpp).  A box read is
  /// retained (exprProducesFreshBox); for a value held in memory, the
  /// object it is in is (MemTemps).
  void noteBorrowedReads(ast::Stmt *s);
  struct BorrowedReads;
  /// The variables noteHeldReads found the statement it last read may
  /// change (given to an `edit` parameter, or the receiver of a struct
  /// method that may change it): no read of their storage is lent.
  std::unordered_set<std::string> HeldVars;
  /// The box reads noteBorrowedReads found given to a lending callee
  /// (docs/pir.md §3) as a box of their own, a copy the callee may be lent
  /// instead (`retain lend`, docs/pir.md §6): of a field, an element, or
  /// what an `edit` parameter names, in storage of no variable of HeldVars.
  std::unordered_set<const ast::Expr *> LentReads;
  /// The reads of LentReads in use where a call is made that may let go of
  /// what they read: their copy is the caller's (not lent).
  std::unordered_set<const ast::Expr *> NotLendable;
  /// The values held in memory, read where they are, that noteBorrowedReads
  /// found the statement may write before they are used: an argument
  /// passed by address (which its callee copies, or reads, only once the
  /// later arguments have run), a struct's `view fn` receiver, the left
  /// operand of `==` or `!=`, when an operand after it may write its
  /// storage.  Each is copied into a temporary where it is read
  /// (emitMemValue), so it is the value it had then, as a box read or a
  /// number is (docs/language/02-basics.md, "Evaluation order").
  struct SnapshotRead {
    /// The call (or the `==`) that uses the value read.
    const ast::Expr *User;
    /// The first operand after it found that may write it: a call (of a
    /// function, a method, a constructor or a function value) or an `==`
    /// whose `equals` may.
    const ast::Expr *Writer;
  };
  std::unordered_map<const ast::Expr *, SnapshotRead> SnapshotReads;
  /// The reads of a string (`Str`, `Str?`) used once a later operand of
  /// their statement has moved what they were read from (`b + f(move b)`,
  /// `j.name + f(move j)`; noteHeldReads, noteBorrowedReads): each is a
  /// string of its own, a copy made where it is read (ExprEmitter::visit),
  /// as the callee owns the moved string and may change it in place
  /// (#425).  The left operand keeps the value it read
  /// (docs/language/02-basics.md, "Evaluation order").
  std::unordered_set<const ast::Expr *> DetachedReads;
  /// The elements of a tuple literal being destructured whose targets are
  /// `weak` variables (visitDestructureStmt), each with the local its weak
  /// reference goes in: emitElementInit makes it (emitWeakOf) and leaves
  /// the tuple's slot null.
  std::unordered_map<const ast::Expr *, pir::LocalId> WeakElements;
  /// Whether the box read @p e, an argument of a lending callee (or the
  /// argument `Str(e)` is), may be lent: in LentReads, of none of whose
  /// calls in use it is NotLendable, and not held (isHeldRead).
  bool isLentRead(const ast::Expr *e) const;
  bool isHeldRead(const ast::Expr *e) const { return HeldReads.count(e) > 0; }
  bool isStableRead(const ast::Expr *e) const {
    return StableReads.count(e) > 0 && !isHeldRead(e);
  }
  /// The keys of the types a value of type @p ty holds in memory, its own
  /// among them: each one's ast::typeName, and for a fixed-size array of
  /// elements of type E also that of the slices of E, `[]E` (sliceKey),
  /// whose elements it may be.  A value read of a type whose key is not
  /// one of them is no part of such a value.
  const std::unordered_set<std::string> &memPartKeys(ast::Type *ty);
  std::unordered_map<const ast::Type *, std::unordered_set<std::string>>
      MemPartKeys;
  /// The key of the elements of a slice of elements of type @p elem.
  static std::string sliceKey(ast::Type *elem);
  /// Whether a value of type @p ty may reach an object (any class but Str,
  /// a function value, or what holds one): given it, a call can change
  /// whatever the object reaches.
  static bool reachesObject(const ast::Type *ty);
  /// This module's functions and the methods of the classes and structs it
  /// defines, by PIR name (`f`, `C.m`, `S.m`): the bodies effectOf reads.
  /// Those of the copies of the instantiations its imports export too
  /// (readImportedCopies), which another module compiles.
  std::unordered_map<std::string, const ast::FuncDecl *> Bodies;
  /// The instantiations an import exports whose copies Sema checked
  /// (SemaContext::ImportedInstanceClasses), by name: every method of one
  /// is in Bodies, though this module emits none of them.
  std::unordered_set<std::string> ImportedCopies;
  /// Put the methods of those copies in Bodies, as declareStruct and
  /// declareClass put this module's.
  void readImportedCopies();
  /// The methods of the struct copies that the exporting module's code does
  /// not define (its file keeps of a copy it does not expose only what its
  /// own code reaches, docs/design/pkm.md §5.13), each with the struct it
  /// is a method of: this module emits them, as shared copies
  /// (declareDroppedCopyMethods, lowerDroppedCopyMethods).
  std::vector<std::pair<ast::StructDecl *, ast::FuncDecl *>> DroppedCopyMethods;
  /// The same of the class copies: the methods of their `impl` blocks,
  /// which are called directly (a class body's are its vtable's, which the
  /// exporting module always defines).
  std::vector<std::pair<ast::ClassDecl *, ast::FuncDecl *>>
      DroppedClassCopyMethods;
  /// The functions of DroppedCopyMethods, shared like this module's copies
  /// (markShared).
  std::unordered_set<std::string> DroppedCopyFunctions;
  /// Declare DroppedCopyMethods, before any body is emitted.
  void declareDroppedCopyMethods();
  /// Emit their bodies.
  void lowerDroppedCopyMethods();
  /// The class or struct whose method each body of Bodies is.
  std::unordered_map<const ast::FuncDecl *, ast::Type *> BodyOwners;
  /// The function or method named @p name in Bodies, or null.
  const ast::FuncDecl *bodyOf(const std::string &name) const;

  // -- Values moved out of borrowed storage (LoweringMoveOut.cpp, #368)
  /// Those of Bodies that may return a value moved out of what a caller
  /// named: they leave its check to their callers.
  std::unordered_set<const ast::FuncDecl *> MovesOut;
  bool MovesOutKnown = false;
  /// Fill MovesOut, once every body is known.
  void computeMovesOut();
  /// Whether the call or `move` @p e may give a value moved out of its slot.
  bool valueMovesOut(const ast::Expr *e);
  bool methodMovesOut(ast::ClassType *ct, const std::string &name);
  /// The result @p v of the call or `move` @p e, once checked when it may
  /// have come out of borrowed storage and its caller does not check it.
  Val emitMoveOutCheck(ast::Expr *e, Val v);
  /// The expression the `return` being lowered returns, or the error the
  /// `raise` being lowered raises.
  const ast::Expr *TailReturn = nullptr;
  /// Whether @p e is TailReturn, or a branch of the conditional it is.
  bool isTailReturnLeaf(const ast::Expr *e) const;
  /// Stop the program unless every object @p v (of type @p ty, moved out
  /// of @p place) holds uniquely has no other holder.
  void emitMovedValueCheck(const std::string &place, ast::Type *ty,
                           const Val &v);
  /// The check of the `mem::swap` @p e (Expr::getMovedInto).
  void emitSwapCheck(ast::Expr *e);
  /// Whether a value of type @p ty holds a unique reference: it reaches a
  /// by-value parameter or a new owner only by moving.
  static bool holdsUnique(const ast::Type *ty);
  /// holdsUnique of a value held in a place, or a part, of form @p q: a
  /// unique reference only when @p q is unique, except a result's errors.
  static bool holdsUnique(const ast::Type *ty, ast::Qualifier q);
  /// Whether `move` @p u moves the bytes out of a place of a type held in
  /// memory, leaving zeros: what they own has one owner again at once.
  static bool movesBytes(const ast::UnaryExpr *u);
  /// @p arm's binding at @p own has the bytes at @p from, in the match's
  /// slot: it takes the references over, or retains its own.
  void takeFromMatchSlot(const ast::MatchArm *arm, const Val &own,
                         const Val &from, ast::Type *ty);
  /// An arm that binds nothing has begun: the match's copy of a move-only
  /// subject in its slot at @p addr holds nothing any more.
  void dropMatchSlot(const Val &addr, ast::Type *ty);
  /// The `view` or `edit` local @p vd's borrow is over: its hold goes now.
  void endViewHold(const ast::VarDecl *vd);
  /// The statements of a block, ending each `view` local's hold after the
  /// last statement that uses it.
  void emitStatements(const std::vector<ast::Stmt *> &stmts);
  /// Whether @p e is a variable or a part of one.
  static bool isPartOfVariable(const ast::Expr *e);
  /// Whether no arm of @p node binds its subject, a variable or a part of
  /// one: the arms' tests are all it is read for, so it is not held.
  static bool matchHoldsNothing(const ast::MatchStmt *node);

  /// What running some code may do to references held by storage it does
  /// not own (LoweringHolds.cpp, docs/pir.md §7): the classes whose
  /// references it may let go of, or not known.
  struct Effect {
    /// What it does is not known: it may let go of any reference.
    bool Unknown = false;
    /// It may let go of a reference at all: it stores one where its caller
    /// may hold one, or makes a call that may (the rule without the types,
    /// which a read rooted in the function's own variables keeps).
    bool Releases = false;
    /// It may store into storage its caller may hold, a reference or not:
    /// a field of an object (but the one an `__init__` makes), an element
    /// of such storage, what an `edit` name or a struct method's `self`
    /// names.
    bool Stores = false;
    /// Of those stores, the ones into an object's field (or a part of what
    /// it holds), by the field's name: what a pending read in another
    /// object's field of the same name, or of a value of one of
    /// StoredParts, may see written (BorrowedReads::writesThroughObjects).
    /// Its stores through its own `edit` parameters and a struct method's
    /// `self` are its callers', who give it what they name to change.
    std::unordered_set<std::string> StoredFields;
    /// What the values of StoredFields hold in memory (memPartKeys).
    std::unordered_set<std::string> StoredParts;
    /// It may store into storage it does not name: a slice's element, what
    /// a call's `edit` result names.
    bool StoresElsewhere = false;
    /// The classes of the slots whose references it may let go of: the
    /// ones it may store into, and every one an object or a value it lets
    /// go of may hold (whose dying may let them go).
    std::unordered_set<const ast::Type *> Types;

    static Effect unknown() { return {true, true, true, {}, {}, true, {}}; }
    void add(const Effect &other);
  };
  /// What a call of @p fn does: Unknown for null or a function without a
  /// body (one another module compiles, a pure virtual method).
  const Effect &effectOf(const ast::FuncDecl *fn);
  struct EffectScan;
  /// effectOf's answers; Unknown for a function being read (a recursion).
  std::unordered_map<const ast::FuncDecl *, Effect> Effects;
  /// The classes letting go of a value of type @p ty may let go of: its
  /// own, and those of what it holds, and what dying objects of exact
  /// classes hold (isExactClass), or of closed classes and the classes
  /// derived from them (isClosedClass); Unknown for an object of another
  /// class, whose subclass may hold anything, and for a function value.
  const Effect &dropEffect(ast::Type *ty);
  std::unordered_map<const ast::Type *, Effect> DropEffects;
  /// What the `__deinit__`s do that run when a value of type @p ty dies
  /// (#378): the value's own, and those of what dies with it.  That is the
  /// program's code, given the value: a function that lets go of a value of
  /// its own (one it was handed, made or got from a call) runs it, where
  /// letting go of the references alone changes nothing its caller holds.
  /// An object's class is the one @p ty names when @p exact (it was made
  /// here); otherwise it may be of a class derived from it, as dropEffect
  /// has it.  Nothing for a type none of whose values runs one.
  const Effect &deinitEffect(ast::Type *ty, bool exact);
  std::map<std::pair<const ast::Type *, bool>, Effect> DeinitEffects;
  /// Whether letting go of a value of type @p ty may run a `__deinit__` at
  /// all: a struct's it holds, or one of an object that may die with it,
  /// as deinitEffect walks them.  So for an object of a class another
  /// module may derive from, a function value's closure and a type not
  /// known here.  (deinitEffect does not say: a `__deinit__` that only
  /// reads has no effect.)
  bool mayRunDeinit(ast::Type *ty);
  std::unordered_map<const ast::Type *, bool> MayRunDeinit;
  /// The deinitEffect of the values that may die in the call @p by or where
  /// its result is let go of: what it is handed for good and what it hands
  /// back.  Nothing for any other expression.
  Effect handedOver(const ast::Expr *by);
  /// A class no class derives from: Str, or a `final` one (an instance of
  /// a `final` generic class among them).
  static bool isExactClass(const ast::ClassType *ct);
  /// A class of the main module of a closed world (World::Closed): every
  /// class derived from it is one this module defines (Subclasses).
  bool isClosedClass(const ast::ClassType *ct) const;
  /// The canonical type of a slot holding @p ty: optionals stripped (a
  /// `T?` slot holds a T or None).
  ast::Type *slotType(ast::Type *ty);
  /// What the method @p name, run on an object of class @p ct, does: the
  /// one an `impl` block or, for an exact class, its vtable names, or for
  /// a closed class, that one or an override of a class derived from it;
  /// Unknown when another module compiles one of those or a subclass this
  /// module does not know may override it.
  Effect methodEffect(ast::ClassType *ct, const std::string &name);
  /// What the runtime's `toString` or `==` (@p method) of a value of type
  /// @p ty does: each object's in it.
  Effect valueMethodEffect(ast::Type *ty, const std::string &method);
  /// Whether the runtime's `toString` or `==` (@p method) of a value of
  /// type @p ty calls a struct's or an enum's own method (Showable,
  /// Equatable): the value's own, or a part's.
  bool callsOwnSlot(ast::Type *ty, const std::string &method);
  /// What the native function @p native does, given @p args: a Buffer
  /// function of the runtime's what kPaykanBufferFunctions says, any other
  /// nothing but through an `edit` argument, which makes it Unknown.
  Effect nativeEffect(const ast::FuncDecl &native,
                      const std::vector<ast::Expr *> &args);
  /// What constructing the class or struct @p name does (its `__init__`'s),
  /// or null when @p name is no class or struct.
  std::optional<Effect> constructorEffect(const std::string &name);
  /// What a call of the function or constructor @p name, given @p args,
  /// does: another module's native function (SemaContext::ImportedNatives)
  /// nothing but through an `edit` argument, as one of this module's.
  Effect calleeEffect(const std::string &name,
                      const std::vector<ast::Expr *> &args);
  /// The type of the values the private `Obj` field @p field of the struct
  /// @p st holds when that field is a runtime buffer: every store to it in
  /// the struct's methods is a new buffer of that type (PaykanBuffer_new)
  /// and every other use an argument of a Buffer function.  Null
  /// otherwise.
  ast::Type *bufferElementOf(ast::StructType *st, const std::string &field);
  struct BufferUses;
  /// bufferElementOf's answers, by `<struct>.<field>`.
  std::unordered_map<std::string, ast::Type *> BufferElements;
  /// The fields of classes that this module's code stores into once their
  /// objects are made (scanFieldStores, LoweringHolds.cpp).
  struct FieldStores {
    /// The code read does something the scan does not recognize: it may
    /// store into any field.
    bool Unknown = false;
    /// The fields stored into, as `<class>.<field>` of the class declaring
    /// each.
    std::unordered_set<std::string> Fields;
    /// The names of the fields a template stores into, whose types are not
    /// resolved in its body.
    std::unordered_set<std::string> Names;
  };
  FieldStores StoredFields;
  struct FieldStoreScan;
  /// The classes this module declares (its own and the instances of its
  /// templates), the fields of which isFixedField may know of.
  std::unordered_set<std::string> DeclaredClasses;
  /// Read the stores into class fields of every body of @p tu's module
  /// (Bodies) and, outside a program's main module, of its templates.
  void scanFieldStores(ast::TranslationUnit *tu);
  /// Whether the field @p field of class @p ct holds, for as long as its
  /// object lives, the reference its object's `__init__` gave it: a box
  /// field (not a weak one) of a class this module declares, which no code
  /// that may name it stores into but as `self.f = v` in an `__init__`'s
  /// own body.  Outside a program's main module, where an importer may
  /// name the class, only a private field's stores are all known.
  bool isFixedField(ast::ClassType *ct, const std::string &field);
  /// Whether the box read @p read is `self.f`, `self.f.g`, ... of fixed
  /// fields (isFixedField) in a class's method other than its `__init__`:
  /// the caller keeps `self` alive for the call, so no call it makes can
  /// let go of what the read finds.
  bool isFixedRead(const ast::Expr *read);
  /// The element @p elem of @p node, read in place from storage whose
  /// temporaries and holds MemTemps has past @p mark, which are released
  /// now: a box retained first when @p node is a +1 one
  /// (exprProducesFreshBox: a temporary's, a held read).
  Val ownElementRead(ast::Expr *node, const Val &elem, size_t mark);
  /// The variable whose own storage @p place is or is part of (`s`, `s.f`
  /// of a struct, `t.0`, `a[i]` of a fixed-size array), or null (a field of
  /// an object, a call's result).
  ast::Identifier *storageRoot(ast::Expr *place);
  /// The variable a read is a part of the storage of, or reached through
  /// (`h` of `h.b.s`, `xs` of `xs[i]`), or null (a call's result).
  static const ast::Identifier *rootOf(const ast::Expr *e);
  /// Whether @p e reads a string (`Str` or `Str?`) from a variable, or
  /// from what one reaches: a read DetachedReads may copy.
  bool isStringRead(const ast::Expr *e) const;
  /// @p val, the box of @p expr, as a reference of its own: a fresh +1 box
  /// as it is, a borrowed one retained, by a `retain lend` when @p lend
  /// and isLentRead(@p expr).
  Val takeSharedOwnership(ast::Expr *expr, const Val &val, bool lend = false);
  Val promoteIntToFloat(const Val &v, ast::Type *targetTy);
  /// @p v, computed for the numeric type @p ty, in the type's canonical form
  /// (docs/design/sized-types.md): a narrow integer's low bits sign- or
  /// zero-extended, a narrow float rounded; a constant is folded.  `int`,
  /// `unsigned`, `float` and every other type are left as they are.
  Val canonicalize(const Val &v, ast::Type *ty);
  /// The kind of the builtin type @p ty; Void for any other type.
  static ast::BuiltinType::Kind builtinKind(ast::Type *ty);
  /// The runtime function that prints a value of the builtin kind @p k.
  static const char *toStringRuntime(ast::BuiltinType::Kind k);
  /// The target and source of the conversion callee @p callee (`u8<int>`,
  /// `Str<float>`, `int<Str>`): false when it is not one (a generic class
  /// instantiation, say).
  bool conversionTypes(const std::string &callee, ast::Type *&target,
                       ast::Type *&source) const;
  /// bool -> i64 when the destination is i64 (runtime ABI, user i64 params).
  Val coerceBoolToI64(const Val &v, pir::Type dest);
  /// @p v as the PIR type @p dest of the slot it flows into: int -> float
  /// promotion and bool -> i64, the conversions Sema's assignability allows.
  Val coerceTo(const Val &v, pir::Type dest);

  /// The receiver of a method call, field access, subscript or tuple index:
  /// its emitted value with its ownership (a call-rooted receiver is a fresh
  /// +1 box to tear down after the use) and the raw object it unwraps to.
  struct Receiver {
    ExprValue Owned;
    Val Raw;
    explicit operator bool() const { return static_cast<bool>(Raw); }
  };
  /// Emit @p expr as a receiver; the unwrapped object is named @p name.
  /// Raw is void when the expression failed.
  Receiver emitReceiver(ast::Expr *expr, const std::string &name = "recv.obj");
  /// The storage of a call's `edit` arguments (and of a struct receiver),
  /// by address and type: what an `edit` result of the call may be part of
  /// (takeInoutResult).
  using InoutPlaces = std::vector<std::pair<Val, ast::Type *>>;

  /// `retain`: with @p lend a `retain lend`, and a `retain nonnull` when
  /// @p ty, the type of the value retained, says it is never null
  /// (neverNull).
  void emitRetain(const Val &shared, bool lend = false,
                  ast::Type *ty = nullptr) {
    B.retain(shared, lend, neverNull(ty));
  }
  /// Whether a box of type @p ty is never null: a class value that is not
  /// optional.  Sema reads such a value only once it is set (a variable
  /// once assigned, a field once its `__init__` has stored it), and a
  /// native function never returns null for one; only a slot the moves at
  /// last use emptied, or memory never set (a tagged union's other
  /// variants), holds null, and neither is read as a value.  @p ty is the
  /// type of the value retained, wherever it is used (a backend releases
  /// the same value with no test either): an optional's box is not
  /// marked in the arm that knows it is set.
  static bool neverNull(ast::Type *ty) {
    return ast::isCountedRef(ty) && !ast::isa<ast::OptionalType>(ty);
  }
  void emitRelease(const Val &shared) { B.release(shared); }
  Val emitSharedNew(const Val &raw, std::string name = "shared");
  Val emitSharedGet(const Val &shared, std::string name = "obj");
  Val emitUnwrappedRef(ast::Expr *expr, std::string name = "ref.obj");
  /// @p expr as a box of its own (a +1 one).  With @p lend, for a box
  /// argument with a bit in its lending callee's ownership mask
  /// (hasOwnershipBit), a copy of a variable that noteHeldReads does not
  /// hold, or of a read of LentReads, is a `retain lend` (docs/pir.md §6).
  Val emitAsShared(ast::Expr *expr, bool lend = false);
  /// Whether the parameter @p param of a function of signature @p sig that
  /// lends when @p lends says so (pir::lends, pir::lendsType) is a box with
  /// a bit in its ownership mask (docs/pir.md §3).
  static bool hasOwnershipBit(const pir::Signature &sig, bool lends,
                              size_t param);
  /// @p arg's box for a native function to borrow: a variable's or a
  /// field's as it is, anything else a +1 box added to @p keep, which the
  /// caller releases after the call.
  Val emitBorrowedBox(ast::Expr *arg, std::vector<Val> &keep);
  Val emitAsSharedRaw(ast::Expr *expr, bool lend);

  // -- String temporaries

  std::unordered_set<pir::ValueId> OwnedStringTemps;
  void trackStringTemp(const Val &v);
  void untrackStringTemp(const Val &v);
  void destroyStringTempIfOwned(const Val &v);
  bool isTrackedStringTemp(const Val &v) const;
  Val wrapStringLiteral(const Val &rawStr, size_t len);

  // -- Conversions (#64, #88), by the spelled callee Sema rebinds them to

  /// A `Str<...>` conversion: returns an owned PaykanString temporary.
  static bool isStrConversion(const std::string &callee);
  /// `Str(x)` of a value no runtime conversion takes (a `Str<T>` callee
  /// Sema's textConversion rebinds it to, which FunctionTable does not
  /// hold): the call `x.toString()` it is, built once per call; nullptr for
  /// any other call.  The emitter and both hold analyses (BorrowedReads,
  /// EffectScan) take it in place of the call, so they agree on what it runs.
  ast::MethodCallExpr *showCallOf(ast::CallExpr *ce);
  std::unordered_map<const ast::CallExpr *, ast::MethodCallExpr *> ShowCalls;
  /// The call `x.toString()` a print of @p e is, when its type, or its
  /// optional's value, is a struct or an enum that writes its own
  /// `toString` (Showable), built once; nullptr for any other.
  ast::MethodCallExpr *ownShowCall(ast::Expr *e);
  std::unordered_map<const ast::Expr *, ast::MethodCallExpr *> OwnShowCalls;

  // -- Optionals

  static bool isNoneForOptional(ast::Expr *expr);
  /// True when Sema marked @p expr (a primitive) to become the present
  /// value of the optional primitive slot it flows into (`int` -> `int?`).
  static bool isOptionalWrap(const ast::Expr *expr);
  /// A tuple or a struct made the present value of its optional (Sema's
  /// coercion): held in memory as the optional's `(bool, T)`.
  static bool isMemOptionalWrap(const ast::Expr *expr);
  /// The type of the value @p e makes in memory: the optional a wrapped
  /// tuple or struct, or a None, becomes (Sema's coercion), else its own.
  ast::Type *memTypeOf(ast::Expr *e);
  /// Write the optional @p e (a tuple or a struct, isMemOptionalWrap) is
  /// wrapped into at @p dst: present, then @p e's value.
  void emitMemOptionalWrap(ast::Expr *e, const Val &dst);
  /// The expression whose value emitMemOptionalWrap is writing, which is
  /// not wrapped again.
  const ast::Expr *UnwrappedExpr = nullptr;
  /// Whether @p e, an array of numbers, is made an array of cells here
  /// (Sema's NewAtomicCell of an array type, Sema::cellsFor).
  bool makesCells(const ast::Expr *e) const;
  /// Write the array of cells @p e is made (makesCells) at @p dst: a new
  /// cell holding each of its numbers.
  void emitNewCells(ast::Expr *e, const Val &dst);
  /// The expression whose numbers emitNewCells is reading, which is not
  /// made cells again.
  const ast::Expr *CellsMadeExpr = nullptr;
  /// Whether @p e reads its `edit` elements out of their places here (Sema's
  /// ast::Expr::getEditsReadInto), into a value held in memory: a slice's
  /// are read by emitSliceArg.
  bool readsEdits(const ast::Expr *e) const;
  /// The expression whose own value readsEdits is reading.
  const ast::Expr *EditsReadExpr = nullptr;
  /// Writes at @p dst the value of type @p dstTy that the value of type
  /// @p srcTy at @p src is with each `edit` element's place read: its
  /// value copied, its references retained.
  void emitEditsRead(const Val &src, ast::Type *srcTy, const Val &dst,
                     ast::Type *dstTy);
  /// The @p len elements of slice @p from at @p addr read into memory of
  /// their own (Paykan_malloc) as slice @p to holds them (emitEditsRead):
  /// the address, which goes to MemTemps with @p to and @p len, for
  /// releaseSliceCopy.
  Val readEditsIntoSlice(const Val &addr, const Val &len, ast::SliceType *from,
                         ast::SliceType *to);
  /// Whether @p e is wrapped in its optional here, before any conversion
  /// into a result: the present value of a `(T ! E)?` is the converted
  /// value, while a `T? ! E` is converted from the value, its success
  /// wrapped inside (emitResultConvert).
  bool wrapsBeforeConverting(const ast::Expr *e) const;
  /// The optional type of @p expr's value when that is an optional of a
  /// value type (`int?` & co.): its own type, or the one it is wrapped into.
  /// nullptr otherwise.
  static ast::Type *valueOptionalType(ast::Expr *expr);
  /// The present `int?` & co. (@p optTy) of the primitive @p v.
  Val emitSome(const Val &v, ast::Type *optTy);
  /// Two optionals of one value type, equal when both are None or both are
  /// present with `==` payloads.
  Val emitValueOptionalEquals(const Val &a, const Val &b);
  /// The text of the optional value @p opt, "None" or its value's (what
  /// `Str<int>` & co. give): an owned string temporary.
  /// The text of the optional value @p opt, of the AST type @p astTy when
  /// known (an `unsigned?` prints unsigned).
  Val emitOptionalToString(const Val &opt, ast::Type *astTy = nullptr);
  /// An absent optional's text, "None", as a `Str` result: a new string
  /// in a box of its own.
  Val emitNoneText();
  Val emitOptionalEquality(ast::BinaryExpr *node);

  // -- Statements

  /// Release what @p scope holds: at its end (@p wayOut false), each value
  /// held in memory in place; on a way out of it (a `return`, `break` or
  /// `continue`, @p wayOut true) by emitMemDrop.
  void emitScopeCleanup(Scope &scope, bool wayOut);
  void emitAllScopesCleanup();
  void emitLoopScopesCleanup();
  /// Declare @p name by its first assignment, `name = rhsExpr`, of the value
  /// @p val, which for a variable holding a box is the box itself.
  Val emitImplicitVarDecl(const std::string &name, ast::Expr *rhsExpr,
                          const Val &val);
  void emitClassVarRebind(const std::string &name, ast::Expr *rhsExpr,
                          const Val &val);
  void emitBody(ast::CompoundStmt *body);
  void emitImplicitReturn(const pir::Signature &sig);
  void emitNativeBody(ast::FuncDecl *node, const pir::Function &fn);
  /// Call @p node's C symbol with @p args, one per parameter: a reference
  /// as a borrowed box, an `edit` argument as its address, a value as is.
  /// A value held in memory crosses by address: its argument in @p args is
  /// one, and a result of one is written to @p memResult.
  /// @p keep: the references among @p args that are the caller's own, which
  /// it releases after the call; one a function emitted in place takes over
  /// (emitBufferNative) leaves the list.
  Val emitNativeCall(const ast::FuncDecl &node, const std::vector<Val> &args,
                     const Val &memResult = Val(),
                     std::vector<Val> *keep = nullptr);
  /// emitNativeCall of `mem::swap`'s and the containers' move-out's runtime
  /// functions (Paykan_mem_swap, Paykan_mem_move_out), emitted in place
  /// (#365): two values of a known type trade their bytes, or one leaves
  /// its place for the result and zeros stay, where the runtime copied
  /// byte by byte to the size its PaykanType gives.  No value for any other
  /// function, or one bound with another signature than ::memory's.
  std::optional<Val> emitMoveNative(const ast::FuncDecl &node,
                                    const std::vector<Val> &args,
                                    const Val &memResult);
  /// The bytes of a value of type @p ty (its qualifier aside) in storage a
  /// generic native function reads: the `size` of emitTypeDescriptor's
  /// PaykanType for it.
  int64_t nativeValueSize(ast::Type *ty);
  /// emitNativeCall's call of the C symbol itself, whatever the function.
  Val emitNativeSymbolCall(const ast::FuncDecl &node,
                           const std::vector<Val> &args, const Val &memResult);
  /// The module's declaration of the C symbol @p node binds, with the
  /// signature @p csig; null, with an internal error reported, when the
  /// module declares the symbol with another.
  const pir::Function *declareNativeSymbol(const ast::FuncDecl &node,
                                           const pir::Signature &csig);
  /// emitNativeCall of one of the runtime's Buffer functions that reads,
  /// stores or exchanges values (PaykanBuffer_get, _isSet, _set, _swap), or
  /// adds or removes a slot at the end (_tryGrow by the constant 1, and
  /// _pop, while the allocation stays as it is: the function is called for
  /// the rest), emitted in place (#364): the runtime walks the value's
  /// PaykanType, which is known here.  The bounds check,
  /// the address, the test of a value never set and the counts of the
  /// references the value holds are what Buffer.c does, but for a store of
  /// a value that is the caller's
  /// own (one of @p keep, or a temporary held in memory: a `move`, a
  /// result): it moves in, where the runtime, which borrows its arguments,
  /// retains what the caller then releases.  No value for any other
  /// function, or for one bound with another signature than ::memory's.
  std::optional<Val> emitBufferNative(const ast::FuncDecl &node,
                                      const std::vector<Val> &args,
                                      const Val &memResult,
                                      std::vector<Val> *keep);
  /// The native function of this module named @p name, or nullptr.
  const ast::FuncDecl *localNative(const std::string &name) const;
  /// The PaykanType (src/Runtime/Runtime.h) a generic native function is
  /// passed for @p ty: a module data global, one per distinct description.
  Val emitTypeDescriptor(ast::Type *ty);
  /// The byte offsets of the words of a @p ty value at @p base that are all
  /// 0 only in storage never set, its PaykanType's `nunset` words: none
  /// when all zero bytes are a value of @p ty.
  std::vector<int64_t> unsetWords(ast::Type *ty, int64_t base);
  /// The kind word of @p ty's PaykanType.
  unsigned char nativeTypeKind(ast::Type *ty) const;
  Val emitValueMatch(ast::MatchStmt *node, const Val &subjRaw);
  Val emitEnumMatch(ast::MatchStmt *node, const Val &subjRaw);
  void emitMatchSwitch(const Val &subj,
                       const std::vector<std::pair<Val, ast::MatchArm *>> &arms,
                       ast::MatchArm *wildcard);
  /// Emit what `if (check0) body0 else if (check1) body1 ... else default`
  /// does, flat: the index of the first check that holds, the checks after
  /// it not evaluated, then a switch on it.
  void emitMatchChain(size_t n, const std::function<Val(size_t)> &emitCheck,
                      const std::function<void(size_t)> &emitBody,
                      const std::function<void()> &emitDefault);
  void emitMatchArmBody(ast::MatchArm *arm);
  ast::MatchArm *findWildcardArm(ast::MatchStmt *node);

  // -- Expressions

  class ExprEmitter : public ast::ExprVisitor<ExprEmitter, Val> {
  public:
    ModuleLowering &L;
    explicit ExprEmitter(ModuleLowering &l) : L(l) {}
    /// Set for one call whose `edit` result is wanted as its address (an
    /// `edit` argument or local, a returned `edit` result) rather than
    /// read; the call consumes it.
    bool WantAddress = false;

    /// Every expression is emitted through here (it hides the visitor's own
    /// dispatch), so a primitive that Sema marked for its optional slot
    /// comes out as the optional value that slot expects, whichever site
    /// consumes it.  A chain's links below @p node are emitted first,
    /// innermost out (emitChainBelow), so that emitting a chain of any
    /// length recurses no deeper than a few links.
    Val visit(ast::Expr *node);

    /// The expression the visitor of the chain link @p e passes to visit()
    /// before it emits anything else, or null: a binary operator's left
    /// operand (but `==`'s and `!=`'s, which may compare in place); a class's
    /// or a builtin type's receiver, or a class's field's; and for a struct's
    /// method or field, a tuple index, a subscript of a fixed-size array or
    /// a call of a function value, what the operand's bytes are found from
    /// (memValueVisitsFirst).  Each mirrors its visitor's branches.
    ast::Expr *visitedFirst(ast::Expr *e);
    /// When the link @p e visits a link first: emit the links below @p e
    /// that are visited so, innermost first, and keep their values in
    /// ChainValues for the visit that comes to each.  That is the order
    /// they are emitted in anyway.
    void emitChainBelow(ast::Expr *e);
    /// The values of the links emitChainBelow emitted and nothing has taken
    /// yet.
    std::unordered_map<const ast::Expr *, Val> ChainValues;

    /// The optional value of the runtime's parse of the string object
    /// @p str into @p target, the core of `s.toInt()` & co.; @p owned, a
    /// temporary @p str is part of, is released after the parse.
    Val emitParseOf(const Val &str, const ExprValue &owned,
                    ast::BuiltinType::Kind target);

    Val emitIdentityCtor(ast::CallExpr *node);
    Val emitConversion(ast::CallExpr *node);
    Val emitBuiltinCall(ast::CallExpr *node);
    /// The arguments of the method call @p node for @p method, whose PIR
    /// signature is @p sig (the receiver first, at index 0), appended to
    /// @p args: a slice as two values, a value held in memory by address,
    /// an `edit` argument as its address (its kept objects in @p keep, and
    /// its storage in @p places when the method returns `edit`), a
    /// reference as a +1 box when the method is @p userDefined (a builtin
    /// borrows it), the owned temporaries among the rest in @p ownedArgs.
    /// False when an argument failed.
    bool emitMethodArgs(ast::MethodCallExpr *node,
                        const ast::MethodDecl *method,
                        const pir::Signature &sig, bool userDefined,
                        std::vector<Val> &args,
                        std::vector<ExprValue> &ownedArgs,
                        std::vector<Val> &keep, InoutPlaces &places);
    /// A call of a method of the value type @p owner, a struct or an enum
    /// (LoweringStruct.cpp): the receiver's address, then the arguments;
    /// @p wantAddress as for a call's `edit` result.
    Val emitValueMethodCall(ast::MethodCallExpr *node, ast::Type *owner,
                            bool wantAddress);
    /// `b.at(i)`, `b.get(i)` and `b.len()` of a `mem::Buffer<T>` @p st
    /// holding a number type @p elem, read in place (the prototype): a
    /// bounds check and a load, as a fixed array's element, with no call
    /// into the memory module and no count on the buffer.  An index that
    /// may run code (runsNoCode) is evaluated before the buffer's object,
    /// length and storage are loaded, and a receiver it may write
    /// (SnapshotReads) is copied first, which counts the object, as the
    /// call `at` would have them.  nullopt when the call is another method
    /// or another element type.
    std::optional<Val> emitBufferRead(ast::MethodCallExpr *node,
                                      ast::Type *elem);
    /// visitMethodCallExpr's kinds of call, each in a frame of its own: a
    /// field's function value, `hash()`, a Str's parse into @p target
    /// (`s.toInt()` & co.), an `unsigned`'s `toInt()`, an optional's
    /// `toString()`, a tuple's, a struct's, an enum's or a builtin type's,
    /// and a class's method.
    Val emitFieldCall(ast::MethodCallExpr *node);
    /// `x.exchange(v)` and `x.compareExchange(expected, desired)` on an
    /// `atomic` place (the prototype).
    Val emitAtomicMethodCall(ast::MethodCallExpr *node, ast::AtomicType *at);
    Val emitHashCall(ast::MethodCallExpr *node);
    Val emitStrParseCall(ast::MethodCallExpr *node,
                         ast::BuiltinType::Kind target);
    Val emitUnsignedToInt(ast::MethodCallExpr *node);
    Val emitOptionalToStringCall(ast::MethodCallExpr *node);
    Val emitShowCall(ast::MethodCallExpr *node);
    Val emitBuiltinClone(ast::MethodCallExpr *node);
    Val emitClassMethodCall(ast::MethodCallExpr *node, bool wantAddress);
    Val emitShortCircuit(ast::BinaryExpr *node, bool isAnd);
    /// The panics before an integer `/` or `%`: a zero divisor, and for a
    /// division of `int` values (@p checkOverflow) INT64_MIN / -1.
    Val emitIntDivGuards(const Val &lhs, const Val &rhs, bool isDiv,
                         bool checkOverflow);
    /// `value << count` (@p left) or `value >> count` of the unsigned type
    /// @p resultTy, whose count is the expression @p countExpr: 0 for every
    /// count at or above the width (docs/design/bitwise.md), the guard left
    /// out where the count is a constant or known to be below 64.
    Val emitShift(bool left, const Val &value, const Val &count,
                  const ast::Expr *countExpr, ast::Type *resultTy);

#define LW_EXPR(Kind, Name, Cast) Val visit##Name(ast::Cast *node);
    PAYKAN_EXPR_NODES(LW_EXPR)
#undef LW_EXPR
  };
  ExprEmitter Emitter{*this};
  Val emitExpr(ast::Expr *expr);

  // -- Classes (LoweringClass.cpp)

  /// The pir::Class for @p ct (declared locally or as extern), creating it.
  pir::Class *getOrCreateClass(ast::ClassType *ct);
  std::vector<std::pair<std::string, ast::Type *>>
  allFieldsInOrder(ast::ClassType *ct) const;
  ast::Type *fieldASTType(ast::ClassType *ct, const std::string &name) const;
  ast::ClassType *getExprClassType(ast::Expr *expr) const;
  std::string findConcreteMethodFuncName(ast::ClassType *ct,
                                         const std::string &name);
  pir::Function *lookupOwnMethodFunction(ast::ClassType *ct,
                                         const std::string &methodName);
  pir::Signature methodSignature(ast::MethodDecl *md);
  /// The signature of @p md's vtable slot in class @p ct (runtime methods
  /// borrow ref arguments as raw objects, user methods consume boxes).
  pir::Signature slotSignature(ast::ClassType *ct, ast::MethodDecl *md);
  pir::Signature constructorSignature(ast::ClassType *ct);
  /// Whether the object @p rawObjPtr is one of class @p ct or of a
  /// subclass of it, a class arm's test (#471); true without a test where
  /// @p known, the class the subject's type names, says so.
  Val emitIsInstance(const Val &rawObjPtr, ast::ClassType *ct,
                     ast::ClassType *known);
  Val emitIsExactType(const Val &rawObjPtr, ast::ClassType *ct);
  void declareClass(ast::ClassDecl *node);
  Val lowerClassDecl(ast::ClassDecl *node);
  void emitDestructor(ast::ClassDecl *node, ast::ClassType *ct);
  /// The class's walk (the concurrency prototype's freeze).
  void emitWalk(ast::ClassDecl *node, ast::ClassType *ct);
  /// The class's superclass link, its superclass's vtable (#471).
  void emitParent(ast::ClassDecl *node, ast::ClassType *ct);
  /// The body of @p fn, the function of @p ct's pure virtual @p method:
  /// Paykan_panic_pure_virtual, then unreachable.
  void emitPureVirtualTrap(pir::Function *fn, ast::ClassType *ct,
                           const std::string &method);
  /// The @p body of @p ct's `__init__`, whose `self` is the local @p self:
  /// its `__super__(...)` call, then the rest, with `vtable.store` of @p ct
  /// after the call when no field of @p ct needs assigning (else after the
  /// assignment Sema marks completesInit, lowerMemberAssignStmt).
  void emitInitBody(ast::CompoundStmt *body, ast::ClassType *ct,
                    pir::LocalId self);
  Val lowerMemberAssignStmt(ast::MemberAssignStmt *node);
  /// An element of a fixed-size array or a slice, written in place.
  Val lowerSubscriptAssignStmt(ast::SubscriptAssignStmt *node);
  Val lowerMemberAccessExpr(ast::MemberAccessExpr *node);
  /// Runtime symbol implementing @p name for the builtin class @p ct, or "".
  const char *builtinMethodSymbol(ast::ClassType *ct, const std::string &name);

  // -- Function values (LoweringClosure.cpp,
  // docs/language/14-function-types.md)

  /// A function value is held in place as the tuple `(int, Obj?)` this
  /// returns: its code's address (as an i64), then the box of its closure,
  /// the object holding its captures, or null when it captures nothing.  An
  /// optional function value is the same, None a zero code word.  The
  /// layout, retains, releases, equality and type descriptors of function
  /// values are this tuple's.
  ast::TupleType *functionValueShape();
  /// Where a function value's code word is in functionValueShape(): never
  /// 0 in a value, so a type descriptor names it among the words that tell
  /// storage never set (emitTypeDescriptor).
  static int64_t functionCodeOffset();
  /// What a value of @p ty held in memory is laid out as: @p ty itself, or
  /// a tuple for a function value (functionValueShape()), for the optional
  /// of a tuple, a struct or a tagged union (`(bool, T)`: present, then the
  /// value, None all zeros) and for a tagged union (enumCarrier()).
  ast::Type *memShapeOf(ast::Type *ty);
  /// Where the value of the optional tuple or struct @p optTy starts.
  int64_t memOptionalPayloadOffset(ast::Type *optTy);
  /// Whether the optional tuple, struct or function value at @p addr (of
  /// type @p optTy) is None.
  Val emitMemOptionalIsNone(const Val &addr, ast::Type *optTy);

  /// The code of each lambda (its `call` function, made once), and of each
  /// named function used as a value (a function forwarding to it).
  std::unordered_map<const ast::LambdaExpr *, std::string> LambdaCode;
  std::unordered_map<std::string, std::string> FunctionRefCode;
  unsigned NextClosureId = 0;
  /// The signature of the code of a function value of type @p fnt: the
  /// closure object (null when nothing is captured), then the parameters as
  /// a method's, a result held in memory written through a trailing pointer.
  pir::Signature closureSignature(ast::FunctionType *fnt);
  /// A closure class @p name with a field per capture and an object's
  /// vtable [destroy, toString, equals] (the destructor declared, its body
  /// to come).  @p captureWeak
  /// marks the captures of `weak` variables: a weak field of the closure,
  /// loaded as a strong reference for a call's duration.
  pir::Class *declareClosureClass(const std::string &name,
                                  const std::vector<ast::Type *> &captureTys,
                                  const std::vector<bool> &captureWeak);
  void emitClosureDestructor(const std::string &name,
                             const std::vector<ast::Type *> &captureTys,
                             const std::vector<bool> &captureWeak);
  /// The code of lambda @p node (and its closure class, when it captures
  /// anything), made once: the code's function name.  Its body is lowered
  /// before this returns, unless this is in another lambda's body: then
  /// after that body (PendingLambdas).
  const std::string &lowerLambda(ast::LambdaExpr *node);
  /// The body of the lambda @p node, which lowerLambda declared.
  void emitLambdaBody(ast::LambdaExpr *node);
  /// The lambdas whose bodies are lowered next, in order, while
  /// LoweringLambdaBodies: each one met in a body lowered before it.
  std::vector<ast::LambdaExpr *> PendingLambdas;
  bool LoweringLambdaBodies = false;
  /// Write a function value of lambda @p node to @p dst: its code, and a new
  /// closure with its captures copied in (owned by @p dst).
  void emitLambdaInto(ast::LambdaExpr *node, const Val &dst);
  /// The code forwarding to the function @p fnName (made once): its name.
  const std::string &lowerFunctionRef(const std::string &fnName,
                                      ast::FunctionType *fnt);
  /// Write the function value of the named function @p fnName to @p dst:
  /// its forwarding code and no closure.
  void emitFunctionRefInto(const std::string &fnName, ast::FunctionType *fnt,
                           const Val &dst);
  /// Call the function value at @p addr (whose closure the call keeps for
  /// its duration) of type @p fnt with @p argExprs; @p resultTy is the
  /// call's resolved type.
  Val emitClosureCall(const Val &addr, ast::FunctionType *fnt,
                      const std::vector<ast::Expr *> &argExprs,
                      ast::Type *resultTy);
  /// Call the function value @p callee (an expression of function type)
  /// with @p args; @p resultTy is the call's resolved type.
  Val emitFunctionValueCall(ast::Expr *callee,
                            const std::vector<ast::Expr *> &args,
                            ast::Type *resultTy);
  /// Whether the optional function value at @p addr is None.
  Val emitFunctionValueIsNone(const Val &addr);
  /// `match` on an optional held in memory: a function value's, a tuple's
  /// or a struct's.
  Val emitMemOptionalMatch(ast::MatchStmt *node);

  // -- Structs (LoweringStruct.cpp, docs/language/11-structs.md)
  //
  // A struct is a tuple of its fields to the lowering (ast::StructType is a
  // TupleType): held in memory, copied, retained and released like one.
  // Its methods are functions `S.m(self: ptr, ...)` whose `self` is the
  // receiver's address, its constructor `S(..., out: ptr)` writes the new
  // value where the caller's temporary is, and its text and equality go
  // through its layout (names included) like a tuple's.

  /// The signature of the struct method @p md: the receiver's address
  /// first, then the parameters, then the address a result held in memory
  /// is written to (as methodSignature).
  pir::Signature structMethodSignature(ast::MethodDecl *md);
  /// The constructor's: the `__init__` parameters, then the address of the
  /// value to make.
  pir::Signature structConstructorSignature(ast::StructType *st);
  /// Declare the functions of @p sd's struct (its methods and constructor),
  /// before any body is emitted.
  void declareStruct(ast::StructDecl *sd);
  /// Emit the bodies: each method, and the constructor (zero the value,
  /// then `__init__`).
  Val lowerStructDecl(ast::StructDecl *sd);
  /// Emit the body of @p funcDecl, a method of @p node's class @p ct, into
  /// the function declareClass declared for it.
  void lowerClassMethod(ast::ClassDecl *node, ast::ClassType *ct,
                        ast::FuncDecl *funcDecl);
  /// Emit the body of @p funcDecl, a method of @p sd's struct @p st, into
  /// the function declareStruct declared for it.
  void lowerStructMethod(ast::StructDecl *sd, ast::StructType *st,
                         ast::FuncDecl *funcDecl);
  /// The struct type of @p e's value, canonical in this module, or nullptr.
  ast::StructType *getExprStructType(ast::Expr *e);
  /// The enum type of @p e's value, canonical in this module, or nullptr.
  ast::EnumType *getExprEnumType(ast::Expr *e);
  /// The declared name of a value type: a struct's or an enum's.
  static const std::string &valueTypeName(const ast::Type *ty);
  /// The address of a method's receiver @p recv of the value type @p owner:
  /// its own storage where it is a place, so a method that assigns to
  /// `self` writes the receiver, and a slot of its own for a temporary.
  /// Objects the address is reached through are added to @p keep, which the
  /// caller releases after the call.  @p readsCell: the receiver is the
  /// tag read from an `atomic` cell, a temporary whatever its place.
  Val emitReceiverAddress(ast::Expr *recv, ast::Type *owner,
                          std::vector<Val> &keep, bool readsCell = false);
  /// The functions of @p ed's enum methods, with their bodies to lower.
  void declareEnum(ast::EnumDecl *ed);
  /// Lower the body of @p funcDecl, a method of @p ed's enum @p et, into
  /// the function declareEnum declared for it.
  void lowerEnumMethod(ast::EnumDecl *ed, ast::EnumType *et,
                       ast::FuncDecl *funcDecl);
  /// The method bodies of @p ed's enum.
  Val lowerEnumDecl(ast::EnumDecl *ed);
  /// `T` when @p st is the standard library's `mem::Buffer<T>` (one field,
  /// `__data`, the runtime's buffer object as an `Obj`), which Sema says
  /// (SemaContext::BufferTypes); nullptr otherwise.
  ast::Type *bufferElementType(ast::StructType *st);
  /// Whether @p mc, a call on a `mem::Buffer<T>`, is an element or length
  /// read the lowering emits in place (ExprEmitter::emitBufferRead): `at`
  /// or `get` of a number, or `len`.  Such a read loads its number at once,
  /// as a variable's read does, so the holds analysis (LoweringHolds.cpp)
  /// takes it as one, not as a struct's `view fn` on its receiver, but for
  /// a call in its index (BorrowedReads::methodCall).
  bool isBufferReadInPlace(ast::MethodCallExpr *mc);
  /// The box of `bx.value().at(i)`, `bx.get().len()` & co.: the receiver
  /// of a `value()` or `get()` on a `mem::Box<mem::Buffer<T>>` (the
  /// standard library's box, SemaContext::BoxTypes), when the buffer read
  /// is one emitBufferRead emits in place (a number's element, or the
  /// length); nullptr otherwise.  The read takes the box's field itself,
  /// so the box is the link visited first (ExprEmitter::visitedFirst).
  ast::Expr *bufferReadBox(ast::MethodCallExpr *mc);
  /// Whether evaluating @p e runs no code that may change a buffer: a
  /// variable's or a field's value, a literal, an element of an array or a
  /// slice, a conversion of a number, a buffer's length or number read in
  /// place with such an index, and the arithmetic, comparisons, logic and
  /// conditionals of numbers, booleans and characters of these.  Anything
  /// else may call the program's code (ExprEmitter::emitBufferRead).
  bool runsNoCode(ast::Expr *e);
  /// `p.x` read, the receiver a struct: in place, as a tuple element.
  Val lowerStructFieldRead(ast::MemberAccessExpr *node, ast::StructType *st);
  /// `p.x = v`, the receiver a struct: written in place.
  Val lowerStructFieldAssign(ast::MemberAssignStmt *node, ast::StructType *st);

  // -- Values held in memory: fixed-size arrays and tuples (LoweringMem.cpp)

  struct MemLayout {
    int64_t Size = 0;
    int64_t Align = 1;
  };
  /// The bytes and alignment of a value of @p ty held in memory: a
  /// fixed-size array's are its elements', one after another, a tuple's its
  /// elements' at their alignments, like a C struct's fields.
  MemLayout memLayout(ast::Type *ty);
  /// memLayout's answers, by type.
  std::unordered_map<const ast::Type *, MemLayout> MemLayouts;
  MemLayout computeMemLayout(ast::Type *ty);
  /// The slot of an element of @p ty in mode @p mode: an `edit` element
  /// holds the address of the place it names (docs/language/09-arrays.md,
  /// "Borrowed elements"), any other the element's bytes.
  MemLayout elementLayout(ast::Type *ty, ast::ParamMode mode);
  /// The byte offset of element @p i of a value of the tuple type @p tt.
  int64_t tupleElementOffset(const ast::TupleType *tt, size_t i);
  /// True when letting go of a value of @p ty (isMemType) does something:
  /// it holds references, at any depth (each such slot owns a reference to
  /// its box), or a struct whose `__deinit__` runs (#378).
  static bool memHoldsRefs(const ast::Type *ty);
  /// Where, in a value of the struct @p st that declares a `__deinit__`, the
  /// byte is that says the storage holds a value of it: after its fields.
  int64_t deinitFlagOffset(const ast::StructType *st);
  /// The value of type @p ty at @p src was moved out, bytes and all: a
  /// struct with a `__deinit__` in it is in the storage it moved to, so the
  /// storage it left runs none when it is let go.  Wherever a copy of a
  /// value's bytes retains its references (emitMemRetain), this follows for
  /// the storage copied from: such a struct is never copied, only moved.
  void emitMemMovedOut(const Val &src, ast::Type *ty);
  /// A value held in memory: the address of its bytes, and whether they are
  /// a temporary (a call's result, a literal) whose references the consumer
  /// takes over.
  struct MemValue {
    Val Addr;
    bool Temp = false;
  };
  /// The bytes of @p e, an expression of a type held in memory: a
  /// variable's own (or, for an `edit` one, the value it names), an
  /// element's or a field's, or a temporary; for a read of SnapshotReads, a
  /// copy of them taken now, in a temporary.
  MemValue emitMemValue(ast::Expr *e);
  /// emitMemValue, without the copy a read of SnapshotReads takes.
  MemValue emitMemRead(ast::Expr *e);
  /// `move v` (movesBytes): the bytes, in a temporary that owns what they
  /// hold.
  MemValue emitMemMoved(ast::UnaryExpr *u);
  /// A temporary named @p name holding a copy of the value of type @p ty at
  /// @p addr, its references retained: its address.
  Val copyToTemporary(const Val &addr, ast::Type *ty, const std::string &name);
  /// A copy of the @p len elements at @p addr of a slice of type @p st, its
  /// references retained, in memory of its own (Paykan_malloc): its
  /// address, which goes to MemTemps with @p st and @p len, for
  /// releaseSliceCopy.
  Val copySliceToTemporary(const Val &addr, const Val &len, ast::SliceType *st);
  /// Release the references of the @p len elements of the copy at @p copy
  /// copySliceToTemporary made of a slice of type @p st, and free it.
  void releaseSliceCopy(const Val &copy, const Val &len, ast::SliceType *st);
  /// The expression emitMemValue(@p e) passes to visit() before it emits
  /// anything else, or null: a call itself, the object of a class's field,
  /// and for an element or a struct's field, the same for the whole it is
  /// in.  Null for a call with an `edit` result held in memory, which
  /// leaves what holds its storage in MemTemps for the consumer, past the
  /// mark that consumer took before it (ExprEmitter::emitChainBelow).
  ast::Expr *memValueVisitsFirst(ast::Expr *e);
  /// emitMemValue's address, borrowed: a temporary holding references is
  /// added to MemTemps, for its consumer to release with releaseMemTemps
  /// once done with it.
  Val emitMemAddress(ast::Expr *e);
  /// What addresses handed out depend on: temporaries holding references
  /// (with their type), and +1 boxes of the objects holding fields (with
  /// none).  A copy of a slice's elements (copySliceToTemporary) comes
  /// with the slice's type and its length.
  struct MemTemp {
    Val V;
    ast::Type *Ty = nullptr;
    Val Len;
    MemTemp() = default;
    MemTemp(Val v, ast::Type *ty, Val len = Val())
        : V(std::move(v)), Ty(ty), Len(std::move(len)) {}
  };
  std::vector<MemTemp> MemTemps;
  /// Set while a `match` subject that is looked at is read (#378), to the
  /// block the match is in: releaseMemTemps keeps the temporaries made in
  /// that block, which the match's scope then releases at its exit.  (One
  /// made in a block of the subject's own, a conditional's branch, is that
  /// block's to release.)
  const pir::Block *KeepMemTempsIn = nullptr;
  /// Releases one temporary of MemTemps.
  void releaseMemTemp(const Val &v, ast::Type *ty, const Val &len);
  /// Release what was added to MemTemps since its size was @p mark.
  void releaseMemTemps(size_t mark);
  // -- The builtin Cloneable (LoweringClone.cpp, #369)
  /// The clone of the object @p obj of reference type @p refTy: a new
  /// `Str`, or the object's `clone` through its vtable (+1).
  Val emitCloneObject(const Val &obj, ast::Type *refTy);
  /// emitCloneObject of the box @p box, null for a None of an optional
  /// @p refTy.
  Val emitCloneBox(const Val &box, ast::Type *refTy);
  /// Replace the reference a copy retained at @p slot with its clone.
  void cloneRefSlot(const Val &slot, ast::Type *refTy);
  /// Replace the cell a copy retained at @p slot with a new one holding what
  /// that cell holds now -- what a copy of a counter can honestly mean.
  /// @p cellTy is the slot's type: a cell, or an optional of one.
  void cloneCellSlot(const Val &slot, ast::Type *cellTy);
  /// A new cell (+1) of type @p at holding what the cell @p old holds now.
  /// With @p maybeNone, @p old may be null (an optional cell), and None
  /// clones to None.
  Val emitCloneCell(ast::AtomicType *at, const Val &old,
                    const std::string &name, bool maybeNone = false);
  /// In a copy at @p addr of a value of type @p ty (its references
  /// retained), replace each unique reference with its clone; a `shared`
  /// one or a handle stays the same object.  @p held is the qualifier the
  /// value is held with, which a result's value takes.
  void cloneMemParts(const Val &addr, ast::Type *ty, ast::Qualifier held = {});
  /// A clone of the value of type @p ty at @p src, held with @p held, in a
  /// temporary: its address.
  Val emitMemClone(const Val &src, ast::Type *ty, const std::string &name,
                   ast::Qualifier held = {});
  /// The body of the `clone` of class @p ct an empty `impl Cloneable for`
  /// block derives, into @p fn.
  void emitDerivedClone(pir::Function *fn, ast::ClassType *ct);
  /// Whether @p node is `x.clone()` of the builtin Cloneable: of a value
  /// with no `clone` method of its own.
  bool isBuiltinClone(const ast::MethodCallExpr *node) const;

  /// Retain, or release, every reference held by the value of type @p ty at
  /// @p addr (nothing for one of plain values).
  void emitMemRetain(const Val &addr, ast::Type *ty);
  void emitMemRelease(const Val &addr, ast::Type *ty);
  /// emitMemRelease of the value of type @p ty a whole `mem` local holds,
  /// at @p local, its `local.addr`: on a way out of a scope, or when a
  /// temporary is done with.  A value of more than kReleasesInPlace
  /// references is released in place while the function's
  /// ReleasesInPlaceLeft lasts, and by a call of its type's drop function
  /// once it does not: a function's ways out, each of which releases
  /// everything its scopes hold, cost it code linear in their number.
  void emitMemDrop(const Val &local, ast::Type *ty);
  /// The releases a function's ways out and temporaries may write in place
  /// for its values of more than kReleasesInPlace references
  /// (FunctionStateGuard starts each function with this many), and what is
  /// left of them in the current one.
  static constexpr size_t kWayOutReleasesInPlace = 512;
  size_t ReleasesInPlaceLeft = kWayOutReleasesInPlace;
  /// The releases emitMemRelease writes in place for a value of type @p ty:
  /// one per reference, an array's element's once when a loop visits them,
  /// and every variant's fields of a tagged union.
  size_t memReleaseCount(ast::Type *ty);
  std::unordered_map<const ast::Type *, size_t> MemReleaseCounts;
  /// The module's drop function of @p ty, `.drop.<ty>(ptr)` (docs/pir.md
  /// §7), made once: its name.  It releases the references of the value at
  /// the address it takes as emitMemReleaseByTag does.
  std::string dropFunction(ast::Type *ty);
  /// Release the references of the value of type @p ty at @p addr, those of
  /// a tagged union's current variant only, by a `switch` on its tag: the
  /// other variants' fields are zeros, and a union all zeros (never set, or
  /// whose references were handed on) releases null references.  A struct
  /// with a `__deinit__` runs it first, when the storage holds a value of
  /// it.  With @p movedOut nothing is let go: the same walk says the value
  /// left (emitMemMovedOut).
  void emitMemReleaseByTag(const Val &addr, ast::Type *ty,
                           bool movedOut = false);
  /// Call @p fn with the box in each reference slot of the value of type
  /// @p ty at @p addr, and the type of the reference the slot holds, or
  /// null for one that may hold null even in a value that is set: an
  /// optional's payload, a tagged union's variants (the other variants'
  /// are zeros), a function value's closure (@p set false below them).
  void forEachMemRef(const Val &addr, ast::Type *ty,
                     const std::function<void(Val, ast::Type *)> &fn,
                     bool set = true);
  /// Call @p fn with the address of each of the slots @p from to @p to
  /// (exclusive), @p stride bytes apart, of the memory at @p base: one by
  /// one for a few, in a loop for more.
  void forEachSlot(const Val &base, int64_t from, int64_t to, int64_t stride,
                   const std::function<void(Val)> &fn);
  /// Calls @p fn with each index below @p n, in a loop.
  void forEachIndex(const Val &n, const std::function<void(Val)> &fn);
  /// forEachSlot's loop, up to @p to slots known when the program runs.
  void forEachSlotUpTo(const Val &base, int64_t from, const Val &to,
                       int64_t stride, const std::function<void(Val)> &fn);
  /// The address of element @p index of the fixed-size array @p array,
  /// after a bounds check.
  Val emitFixedElementAddress(ast::Expr *array, ast::Expr *index);
  /// The address of element @p index of the tuple @p tuple.
  Val emitTupleElementAddress(ast::Expr *tuple, size_t index);
  /// Writes `value` to the `ty` slot at `addr`, taking the new value
  /// before dropping the old (a value held in memory is assigned by
  /// emitMemAssign, as `reached` says).
  void emitStoreAt(const Val &addr, ast::Type *ty, ast::Expr *value,
                   bool reached);
  /// The value held in memory that @p e is a part of, when it is one, read
  /// in place: a struct's field (`s.f`), a tuple's element (`t.0`) or an
  /// element of a fixed-size array or a slice (`a[i]`); else null.
  ast::Expr *wholeOf(ast::Expr *e);
  /// The address of the part @p e (wholeOf) of the value at @p whole: its
  /// element's or field's offset, an index after its bounds check.
  Val emitPartAddress(ast::Expr *e, const Val &whole);
  /// emitFixedElementAddress, and emitTupleElementAddress, of the array or
  /// the tuple at @p base.
  Val elementAddressIn(ast::Expr *array, ast::Expr *index, const Val &base);
  Val tupleElementIn(ast::Expr *tuple, size_t index, const Val &base);
  /// Write the value of @p e, of a type held in memory, into the bytes at
  /// @p dst: a literal element by element, anything else copied.  @p e must
  /// not read @p dst (a new variable's storage).
  void emitMemInit(ast::Expr *e, const Val &dst);
  /// Write the value of @p e, of type @p ty (an element of a literal), into
  /// the slot at @p dst: an owned box for a reference, the bytes of a value
  /// held in memory.
  void emitElementInit(ast::Expr *e, ast::Type *ty, const Val &dst);
  /// Write the address of the place @p e (a literal's `edit` element) into
  /// the slot at @p dst.  An object on the way that nothing else holds
  /// (emitInoutArg) is kept: by the variable being declared, when
  /// ElementKeeps says so, or else for the statement, as a call's
  /// argument's is.
  void emitEditElementInit(ast::Expr *e, const Val &dst);
  /// The objects a variable with `edit` elements keeps alive for as long as
  /// it can be used (declareMemVar), while its initializer is written.
  std::vector<Val> *ElementKeeps = nullptr;
  /// Initialise the array of type @p ft at @p dst from `[elem; n]`.
  void emitFixedRepeat(ast::ArrayLiteralExpr *lit, ast::FixedArrayType *ft,
                       const Val &dst);
  /// A variable @p name of a type held in memory, initialised with @p init
  /// (zero without one), declared in the current scope: its local.
  pir::LocalId declareMemVar(const std::string &name, ast::Type *ty,
                             ast::Expr *init);
  /// Whether the argument @p arg of a parameter of type @p paramTy is passed
  /// as its address: an `edit` one's, of a type other than a future's (a
  /// task, a `ptr` too).
  static bool passedByAddress(pir::Type paramTy, const ast::Expr *arg) {
    return paramTy == pir::Type::Ptr &&
           !ast::isa<ast::TaskType>(
               const_cast<ast::Expr *>(arg)->getResolvedType());
  }
  /// The zero of @p ty: what a variable without an initializer starts as.
  Val zeroValue(pir::Type ty);
  /// The slot that holds the task of the future @p name (declareFuture).
  static std::string futureHandleName(const std::string &name) {
    return name + ".future";
  }
  /// A future @p name of type @p tt, whose task is @p task: the task in the
  /// slot futureHandleName names, which a read of the future as a future
  /// loads, and @p name's own slot, empty until an `await t;` stores the
  /// value there (emitAwaitInPlace).
  void declareFuture(const std::string &name, ast::TaskType *tt,
                     const Val &task);
  /// `await t` of a future variable that keeps its value
  /// (ast::UnaryExpr::awaitStores): the value goes to t's slot, and, when
  /// @p wantValue, the expression is a copy of it.
  Val emitAwaitInPlace(ast::UnaryExpr *node, bool wantValue);
  /// Copy the value of @p value into the place of type @p placeTy at
  /// @p dst (an assignment: @p value may read @p dst), which the code a
  /// release runs may reach when @p reached (placeMayBeReached).  The value
  /// replaced is of the place's type, which may be wider than the new
  /// one's (a tuple of a subclass in a tuple of its base).
  void emitMemAssign(const Val &dst, ast::Type *placeTy, ast::Expr *value,
                     bool reached);
  /// Lets go of the value of @p ty at @p dst, which the caller stores over
  /// next.  One that runs a struct's `__deinit__` (#378), or one whose
  /// release may run any where that code may reach @p dst
  /// (releaseAfterStore), is moved to a slot of its own instead, whose
  /// address is returned: the caller releases it once the new value is in
  /// place.  A null Val when it was released where it is.
  Val emitMemSetAside(const Val &dst, ast::Type *ty, bool reached);
  /// Whether an assignment that replaces a value of type @p ty lets go of
  /// it after the new one is stored: when letting go of it may run a
  /// `__deinit__` (mayRunDeinit), the program's code, and that code may
  /// reach the place (@p reached), where it must find the new value.
  /// Elsewhere the two orders are alike, and the old one goes first.
  bool releaseAfterStore(ast::Type *ty, bool reached);
  /// Whether the code a release runs (a `__deinit__`) may reach the
  /// storage the assignment target @p place names: through another
  /// reference to the object it is in, through the name the caller gave
  /// it, or through a slice.  Not a variable that holds its value here
  /// (variableMayBeReached), nor a struct's field or a fixed-size array's
  /// element in one, at any depth.
  bool placeMayBeReached(ast::Expr *place);
  /// Whether such code may reach the variable @p name's storage: that of an
  /// `edit` name or a struct method's `self`, which is its caller's.  Not
  /// that of a variable that holds its value in place (a lambda captures a
  /// copy), nor the value a struct's `__init__` makes (StructInit), which
  /// no other code has yet.
  bool variableMayBeReached(const std::string &name);
  /// The type of the storage the variable @p name names, which an
  /// assignment replaces: an `edit` name's declared type, never one an
  /// assignment narrowed; @p valueTy when nothing is known.
  ast::Type *variablePlaceType(const std::string &name, ast::Type *valueTy);
  /// The `__init__` of a struct being emitted (lowerStructMethod).
  const pir::Function *StructInit = nullptr;
  /// A parameter @p name of a type held in memory, whose value @p arg is the
  /// address of the caller's value: copied for a by-value one, the address
  /// kept for a `view` or `edit` one.
  void declareMemParam(const std::string &name, const pir::Value &arg,
                       ast::Type *ty, ast::ParamMode mode,
                       ast::Qualifier qual = {});
  /// A temporary for a call's result of type @p ty (held in memory): its
  /// address, passed as the call's last argument, where the callee writes
  /// the result.
  Val emitMemResultSlot(ast::Type *ty);
  /// The scalar or box element of type @p ty at @p addr, read in place: a
  /// box borrowed from its slot, by a `stable` load when @p stable
  /// (isStableRead).
  Val emitElementLoad(const Val &addr, ast::Type *ty, bool stable = false);
  /// The layout of the tuple type @p tt the runtime reads (Runtime.h,
  /// "Tuples"), as constant data; a struct's holds its name and its fields'
  /// ("Structs").  The structs and enums its CUSTOM entries name are added
  /// to @p customs, each at its index.
  Val emitTupleLayout(ast::TupleType *tt, std::vector<ast::Type *> &customs);
  /// The text of the tuple or struct @p e, a new string
  /// (PaykanTuple_toString / PaykanStruct_toString).
  Val emitTupleToString(ast::Expr *e);
  /// Whether the tuples or structs @p a and @p b are equal
  /// (PaykanTuple_equals / PaykanStruct_equals); a struct's own `equals`
  /// (Equatable) where it writes one.
  Val emitTupleEquals(ast::Expr *a, ast::Expr *b);
  /// Whether the fixed-size arrays @p a and @p b are equal, element by
  /// element (PaykanTuple_equals of a tuple of the one array).
  Val emitFixedArrayEquals(ast::Expr *a, ast::Expr *b);
  /// Append to @p words the layout of the tuple or struct @p tt
  /// (emitTupleLayout).
  void appendTupleLayout(std::vector<int64_t> &words, ast::TupleType *tt,
                         std::vector<ast::Type *> &customs);
  /// Append to @p words the layout entry of a part of type @p e at @p off
  /// (Runtime.h, "Tuples"): its kind, its offset, and what the kind has
  /// after them.
  void appendLayoutEntry(std::vector<int64_t> &words, ast::Type *e, int64_t off,
                         std::vector<ast::Type *> &customs);
  /// Append to @p words the layout of the enum @p et (Runtime.h, "Enums").
  void appendEnumLayout(std::vector<int64_t> &words, ast::EnumType *et,
                        std::vector<ast::Type *> &customs);
  /// The method @p name (`equals` or `toString`) the struct or enum @p ty
  /// writes of its own (Equatable, Showable); null for any other type.
  ast::MethodDecl *ownSlotMethod(ast::Type *ty, const std::string &name);
  /// The function of @p ty's own method @p name (ownSlotMethod).
  pir::Function *ownSlotFunction(ast::Type *ty, const std::string &name);
  /// Whether the struct or enum @p ty's own `equals` holds of the values at
  /// @p a and @p b, called on them in place.
  Val emitOwnEquals(ast::Type *ty, const Val &a, const Val &b);
  /// The text of the struct or enum at @p addr by @p ty's own `toString`, a
  /// fresh +1 box.
  Val emitOwnToString(ast::Type *ty, const Val &addr);
  /// The function that calls @p ty's own `equals` (@p text false) or
  /// `toString` for the runtime (names::kSlotFnPrefix), made once.
  const std::string &slotFunction(ast::Type *ty, bool text);
  /// The table of functions the layout's CUSTOM entries @p customs name,
  /// the `equals` ones for an equality, the `toString` ones for a text
  /// (@p text), each other slot NULL; NULL for none.
  Val emitSlotTable(const std::vector<ast::Type *> &customs, bool text);
  /// The data global holding @p words, one per distinct layout, named
  /// @p prefix and a number.
  Val internLayout(std::unordered_map<std::string, std::string> &interned,
                   const char *prefix, std::vector<int64_t> words);

  // -- Enums (LoweringEnum.cpp, docs/language/07-enums.md)
  /// What the tagged union @p et is laid out as: its tag, an int, then each
  /// variant's fields, a struct, in place (a variant without fields has
  /// none).  Only the current variant's are set; the others are all zeros,
  /// so a copy's retains and a release's releases reach every variant's
  /// references alike (null ones are skipped).
  ast::TupleType *enumCarrier(ast::EnumType *et);
  /// Where the fields of variant @p i of the tagged union @p et are.
  int64_t variantPayloadOffset(ast::EnumType *et, size_t i);
  /// Write the variant the call @p call makes (`E::V(x, y)`) to @p dst.
  void emitVariantInit(ast::CallExpr *call, const Val &dst);
  /// The layout of the enum @p et the runtime reads, as constant data; the
  /// structs and enums its CUSTOM entries name are added to @p customs.
  Val emitEnumLayout(ast::EnumType *et, std::vector<ast::Type *> &customs);
  /// The text of the enum value @p e (PaykanEnum_toString), a new string.
  Val emitEnumToString(ast::Expr *e);
  /// The text of the enum held at @p addr, as emitEnumToString.
  Val emitEnumToStringAt(const Val &addr, ast::EnumType *et);
  /// Whether the tagged unions @p a and @p b are equal (PaykanEnum_equals).
  Val emitEnumEquals(ast::Expr *a, ast::Expr *b);
  /// `match` on a tagged union: a switch on its tag, each arm's binding the
  /// variant's fields.
  Val emitPayloadEnumMatch(ast::MatchStmt *node);
  // -- Error results (LoweringErrors.cpp, docs/language/20-errors.md)
  //
  // A result (`T ! E`, `! E`) or an error set's value (`A | B`) is held in
  // memory as its carrier, a tagged union laid out as an enum's: variant 0
  // is the success (its value the one field, none for `! E` or a set
  // value), variant i the i-th error of the canonical set.  A raise and a
  // failing `try` write the function's result as a `return` does, then
  // leave by a `return`'s way out.

  /// Whether @p ty is a result or a set value.
  static bool isResultType(const ast::Type *ty) {
    return ty &&
           (ast::isa<ast::FallibleType>(ty) || ast::isa<ast::ErrorSetType>(ty));
  }
  /// The errors of the result or set value @p ty, in canonical order.
  static const std::vector<ast::Type *> &errorsOf(const ast::Type *ty);
  /// The carrier of the result or set value @p ty, made once.
  ast::EnumType *resultCarrier(ast::Type *ty);
  std::unordered_map<const ast::Type *, ast::EnumType *> ResultCarriers;
  /// The tagged union a value of @p ty is held as: a payload enum itself,
  /// the carrier of a result or a set value, or null for any other type.
  ast::EnumType *payloadEnum(ast::Type *ty);
  /// The tag an error of type @p err has in the result or set value @p ty:
  /// its member's index plus one, the member equal to it or else the class
  /// member it derives from (docs/language/20-errors.md, "Error sets"); -1 when
  /// there is none.
  int64_t errorTag(ast::Type *ty, ast::Type *err);
  /// Whether @p e converts into a result or a set value where it is used
  /// (Expr::getResultCoercion), and is not the value being converted.
  bool isResultWrap(const ast::Expr *e) const {
    return e->getResultCoercion() && e != ResultUnwrapped;
  }
  /// The value whose conversion emitResultConvert is writing.
  const ast::Expr *ResultUnwrapped = nullptr;
  /// The type of @p e's value where it is passed: the result it converts
  /// into, or its own.
  ast::Type *argType(ast::Expr *e) const {
    return isResultWrap(e) ? e->getResultCoercion() : e->getResolvedType();
  }
  /// Whether an argument @p e is passed as a value held in memory: not a
  /// number that becomes a new `atomic` cell where it is passed (a box),
  /// and an array of numbers made an array of cells (makesCells) is.
  bool isMemArg(ast::Expr *e) const {
    if (ast::Type *cells = e->getNewAtomicCell())
      return ast::isMemType(cells);
    return ast::isMemType(argType(e));
  }
  /// Write @p e converted into the result or set value @p dstTy at @p dst,
  /// fresh storage: a value as the success, an error as its member, a
  /// result or a set value widened; @p raised, an error or a set value
  /// raised into the function's result.
  void emitResultConvert(ast::Expr *e, ast::Type *dstTy, const Val &dst,
                         bool raised = false);
  /// Widen the result or set value of type @p srcTy at @p src, a temporary
  /// whose payload moves (its region is zeroed), into fresh storage of type
  /// @p dstTy at @p dst.  With @p errorsOnly the success is never there.
  void emitWiden(const Val &src, ast::Type *srcTy, ast::Type *dstTy,
                 const Val &dst, bool errorsOnly = false);
  /// Whether @p e is a result (or an optional of one) whose unique value
  /// Sema made a cell or a frozen object where it is stored
  /// (Sema::materializeFlow), and is not being made so already.
  bool makesResult(const ast::Expr *e) const;
  /// The type of what @p e writes in memory, where makesResult(@p e): its
  /// conversion's, its optional's or its own.
  ast::Type *madeResultType(ast::Expr *e);
  /// Make the value of the result of type @p ty at @p addr, which owns it,
  /// what @p form says, through optionals and nested results: a cell
  /// (`mutex`) or a frozen object (`atomic`).  A None or an error
  /// stays as it is.
  void emitResultMade(const Val &addr, ast::Type *ty, ast::QualForm form);
  /// The expression whose result makesResult is making now.
  const ast::Expr *MadeResult = nullptr;
  /// @p v as a temporary the caller may move out of: a temporary as it is,
  /// a place copied (its references retained).
  Val ownedTemporary(const MemValue &v, ast::Type *ty, const std::string &name);
  /// Whether @p e is a local or a by-value parameter that the `return` or
  /// the `raise` being lowered hands on (its last use): its bytes leave
  /// it, and its teardown finds zeros.
  bool leavesAtTail(const ast::Expr *e);
  /// Whether @p e leaves at the tail (leavesAtTail) into the result being
  /// made a cell or a frozen object (MadeResult): that result itself, a
  /// branch of its conditional, or the value an optional or a result wraps
  /// there.  Its bytes leave it, so the cell or the freeze has one owner.
  bool leavesIntoMade(const ast::Expr *e);
  /// The storage a `return`, a `raise` or a failing `try` writes the
  /// function's result to: the caller's slot, or in a task a new heap block.
  Val resultDestination();
  /// Leave the function once its result is written at @p dst
  /// (resultDestination): the scopes' releases, then `ret`.
  void emitResultExit(const Val &dst);
  /// `return;` or the end of the body of a `! E` function: the success.
  /// @p cleanup: the scopes are still to be released (a `return;`).
  void emitSuccessNoValue(bool cleanup);
  /// Whether the function being emitted returns `! E`.
  bool returnsNoValueResult() const;
  /// Whether @p e holds a `try` (not counting a lambda's body).
  bool containsTry(const ast::Expr *e);
  std::unordered_map<const ast::Expr *, bool> ContainsTry;
  /// The covered expressions of the `try`s being emitted, with their result
  /// types (ast::TryExpr::getCovered).
  std::unordered_map<const ast::Expr *, ast::Type *> CoveredNow;
  /// The covered expression whose result is being emitted.
  const ast::Expr *EmittingCovered = nullptr;
  /// Whether @p e is a covered expression to unwrap here.
  bool isCoveredNow(const ast::Expr *e) const {
    return e != EmittingCovered && !CoveredNow.empty() && CoveredNow.count(e);
  }
  /// The covered expression @p e: its result in a temporary, the failure
  /// edge leaving with its error, and on success its value as @p e's
  /// success type gives it (a scalar, a +1 box, the address of a value
  /// held in memory that the caller takes over).
  Val emitCovered(ast::Expr *e);
  /// Whether the `try` @p t gives its operand's success as emitCovered
  /// does: its operand is the expression it covers.
  static bool unwrapsOperand(const ast::TryExpr *t) {
    const auto &covered = t->getCovered();
    return std::find(covered.begin(), covered.end(), t->getOperand()) !=
           covered.end();
  }
  /// What a statement holds that a failing `try` lets go of on its way out:
  /// a +1 box, a string temporary, or a value held in memory (Ty).
  struct TryHold {
    Val V;
    ast::Type *Ty = nullptr;
    bool String = false;
  };
  std::vector<TryHold> TryHolds;
  /// Release what TryHolds and MemTemps hold, as a failing `try` leaves.
  void releaseTryHolds();
  /// Whether the storage at @p v is held for a failing `try` already.
  bool isTryHeld(const Val &v) const {
    for (const TryHold &h : TryHolds)
      if (h.V.isValue() && v.isValue() && h.V.id() == v.id())
        return true;
    return false;
  }
  /// Before a literal or a variant whose elements hold a `try` is built in
  /// place at @p dst: zeros there, held for a failing `try`, so such a
  /// `try` lets go of exactly the elements written.
  void holdInPlace(ast::Expr *e, ast::Type *ty, const Val &dst);
  /// The elements of the literals and variants holdInPlace held: each is
  /// built in its whole's storage.
  std::unordered_set<const ast::Expr *> HeldElements;
  /// TryHolds back to @p mark once what it holds past it is handed on.
  struct TryHoldMark {
    ModuleLowering &L;
    size_t Mark;
    explicit TryHoldMark(ModuleLowering &l) : L(l), Mark(l.TryHolds.size()) {}
    ~TryHoldMark() { L.TryHolds.resize(Mark); }
    TryHoldMark(const TryHoldMark &) = delete;
    TryHoldMark &operator=(const TryHoldMark &) = delete;
  };
  /// `match` on a result or a set value (result mode).
  Val emitResultMatch(ast::MatchStmt *node);
  /// A set value's `message()`: its member's.
  Val emitSetMessage(ast::MethodCallExpr *node);
  /// The result type the method @p mc calls declares, when a call through
  /// a bound gives it the requirement's result instead
  /// (docs/language/20-errors.md, "Generic code"): the implementation's own,
  /// which converts into it.  Null otherwise.
  ast::Type *implResultOf(ast::MethodCallExpr *mc);
  /// A call through a bound whose implementation declares @p own: the call
  /// as the implementation's, converted into a temporary of the
  /// requirement's result, whose address is the value.
  Val emitBoundCall(ast::MethodCallExpr *mc, ast::Type *own);

  /// True when @p arg is passed for a slice parameter: a fixed-size array
  /// Sema took for one, or a slice passed on.
  static bool isSliceArg(const ast::Expr *arg);
  /// Push what @p arg passes for a slice parameter: the address of its
  /// elements and their number.  False when it failed.  A slice passed on
  /// that a later operand may write (SnapshotReads) passes a copy of its
  /// elements in memory of its own, which is warned about.
  bool emitSliceArg(ast::Expr *arg, std::vector<Val> &args);
  /// How the warning for a copy of a slice's elements names the call (or
  /// the `==`) @p e: its function's, method's or constructor's name as
  /// Sema's messages name it, though unqualified when it is of the module
  /// of another module's template the body is an instantiation of
  /// (Source, hiddenOrigin), or "a function value" for an expression
  /// called.
  std::string callLabel(const ast::Expr *e) const;
  /// The number of elements of the slice parameter @p e names.
  Val emitSliceLength(ast::Expr *e);

  // -- `edit` parameters (LoweringInout.cpp)

  /// The PIR type of a parameter of type @p ty and mode @p mode: `ptr` for
  /// `edit`, toPIRType's otherwise.
  pir::Type paramPIRType(ast::Type *ty, ast::ParamMode mode);
  /// Append the PIR types of a parameter of type @p ty and mode @p mode to
  /// @p out: one, or a slice's two (the address of its elements and their
  /// number).
  void appendParamTypes(std::vector<pir::Type> &out, ast::Type *ty,
                        ast::ParamMode mode);
  /// The start of the body of @p fn, when it lends (docs/pir.md §3): for
  /// each box parameter %p with a bit in the ownership mask, `%p.own =
  /// owned %p`, `%p.lent = not %p.own` and `if %p.lent { retain %p }`, so
  /// that the body owns every parameter, as it did before the mask,
  /// whether its caller handed it over or lent it.
  void emitParamPrologue(const pir::Function &fn);
  /// Name @p fn's PIR parameters from @p first after @p params (a slice's
  /// second is `<name>.len`).
  static void nameParams(pir::Function &fn, size_t first,
                         const std::vector<ast::Param> &params);
  /// Declare parameter @p name of a function being emitted, of type @p astTy,
  /// mode @p mode and qualifier @p qual, whose value is @p params[@p at]
  /// (and the next one for a slice), in the current scope; returns how many
  /// values it takes.  A by-value parameter that may be a string is made the
  /// function's own string here (#363): the body writes through it, so it is
  /// never a literal's static object, and the body owns it either way
  /// (emitParamPrologue).
  size_t declareParam(const std::string &name,
                      const std::vector<pir::Value> &params, size_t at,
                      ast::Type *astTy, ast::ParamMode mode,
                      ast::Qualifier qual);
  /// @p box, the value of @p expr, as a string of its own where Sema marked
  /// it (#363, Expr::isUnshared): PaykanString_owned takes the one
  /// reference @p box carries and gives one back.
  Val ownIfUnshared(const ast::Expr *expr, const Val &box);
  /// Store @p v into variable @p name (local @p local) when it is an
  /// `edit` parameter, through its address; false for any other variable.
  bool storeInout(const std::string &name, pir::LocalId local, const Val &v);
  /// True when variable @p name's storage holds a box: an owned reference
  /// variable's own slot, or the caller's slot an `edit` reference
  /// parameter points to.
  bool holdsBox(const std::string &name) const;
  /// The box in variable @p name's storage, borrowed (holdsBox); an
  /// `edit` parameter's slot is read by a `stable` load when @p stable
  /// (isStableRead).
  Val loadVarBox(const std::string &name, bool stable = false);
  /// Put the +1 box @p newBox in variable @p name's storage (holdsBox),
  /// releasing the box it held.
  void storeVarBox(const std::string &name, const Val &newBox);
  /// A fresh +1 box (or null) loaded from the `weak` variable @p name.
  Val loadWeakVar(const std::string &name);
  /// Make the `weak` variable @p name refer to what the +1 box @p box names
  /// (consuming @p box), dropping the weak reference it held.
  void storeWeakVar(const std::string &name, const Val &box);
  /// A new weak reference to what @p e names, for a `weak` local or field
  /// (null for no @p e or `None`).  A variable's is made from the variable's
  /// own box, and a conditional's in the branch taken, so no copy of a
  /// variable is made for it: the move-at-last-use pass would make such a
  /// copy a transfer at the variable's last use, and the weak reference
  /// would then hold the object's only reference (#423).  Any other value is
  /// a +1 box, released once the weak reference is made.
  Val emitWeakOf(ast::Expr *e, const std::string &name);
  /// Whether @p e reads a `weak` field of a class (`obj.next` with `weak
  /// next: Node?`): such a read is a fresh +1 box, like a call's result.
  bool isWeakFieldAccess(const ast::Expr *e) const;
  /// The address passed for the `edit` argument @p arg: a variable's
  /// `local.addr`, the address an `edit` parameter holds, or a field's
  /// `field.addr`.  A +1 box the caller keeps for the duration of the call
  /// (a field's object that no variable holds) goes to @p keep, for
  /// releaseAfterCall.
  /// With @p keepObject, a field's object is kept even when a variable
  /// holds it (a local borrow outlives the statement).
  Val emitInoutArg(ast::Expr *arg, std::vector<Val> &keep,
                   bool keepObject = false);
  /// An `edit` local (`x: edit = k;`): a `ptr` local holding the address
  /// of what it names, whose object (for a field) a hidden local keeps.
  Val emitInoutLocal(ast::VarDecl *node);
  /// The address of the storage an `edit` result names: @p place, part of
  /// `self` or of an `edit` parameter, or a conditional of two such.
  Val emitPlaceAddress(ast::Expr *place);
  /// The address a call returning an `edit` result returns.
  Val emitCallAddress(ast::Expr *call);
  /// A call's `edit` result @p addr read as a value of type @p astTy (a
  /// box is retained, as a call's result is owned).
  Val loadInoutResult(const Val &addr, ast::Type *astTy);
  /// The `edit` result @p addr of @p call, in storage that the boxes
  /// @p keep and @p recv and MemTemps past @p mark hold, or in an object
  /// held where one of @p places is (the storage of the call's `edit`
  /// arguments, and of a struct receiver): used where it is (@p wantAddress,
  /// or a value held in memory), they go to MemTemps for its user to
  /// release, with what @p places hold (holdObjectsIn); read, they are
  /// released once it is.
  Val takeInoutResult(const Val &addr, ast::Expr *call, bool wantAddress,
                      const std::vector<Val> &keep, size_t mark,
                      const InoutPlaces &places,
                      const ExprValue &recv = ExprValue());
  /// Hold in MemTemps what the storage of type @p ty at @p addr holds that
  /// reaches an object, as it is now: the object a reference there names
  /// (a +1 box), or a copy of a value held in memory, its references
  /// retained.
  void holdObjectsIn(const Val &addr, ast::Type *ty);
  /// Hold each box of @p keep, the object of a field a borrow @p name
  /// names, and what MemTemps past @p mark holds, in hidden owned locals of
  /// the current scope: a field's object stays alive as long as the borrow
  /// can be used.
  void holdObjects(const std::string &name, std::vector<Val> keep, size_t mark);
  /// An `edit` local @p name, of type @p astTy, for the variable or field
  /// @p place.
  void emitInoutBinding(const std::string &name, ast::Expr *place,
                        ast::Type *astTy);
  /// Whether an arm of @p node binds `n: edit T`.
  static bool hasInoutArm(const ast::MatchStmt *node);
  /// The storage of @p subject, the subject of a `match` with an
  /// `n: edit T` arm: a local holding its address, found once, before any
  /// arm runs, so that a call on the way to it runs once and n goes back
  /// where the matched value was read.  The objects it is in are held by
  /// hidden locals of the current scope, the match's, until the match ends.
  /// None when it could not be found (an internal error, reported).
  std::optional<pir::LocalId> emitMatchPlace(ast::Expr *subject);
  /// The subject of @p node, a value held in memory, copied to @p dst, its
  /// references retained; with an `n: edit T` arm, read from its storage,
  /// which @p place then holds the address of (emitMatchPlace).  False when
  /// that could not be found.
  bool emitMemMatchSubject(ast::MatchStmt *node, const Val &dst,
                           std::optional<pir::LocalId> &place);
  /// @p arm's `n: edit T`, n already bound to its own copy of the matched
  /// value (the local @p binding, of type @p bindTy; the part at @p offset
  /// after @p header of a value held in memory): n goes back to the
  /// subject's storage, of type @p placeTy, whose address @p place holds
  /// (emitMatchPlace) and which the code a release runs may reach when
  /// @p reached (placeMayBeReached), after its last use, or on a way out
  /// of the arm's scope before it (Scope::WriteBack).
  void bindInoutArm(const ast::MatchArm *arm, pir::LocalId binding,
                    pir::LocalId place, bool reached, ast::Type *placeTy,
                    ast::Type *bindTy, int64_t offset = 0,
                    const Val &header = Val());
  /// The body of @p arm, in the arm's scope: an `edit` binding bound by
  /// bindInoutArm is written back after the statement of its last use
  /// (MatchArm::bindingUses), so what the arm does to the subject after
  /// that stays.
  void emitArmBody(const ast::MatchArm *arm);
  /// Assign an `edit` arm's binding back to its subject (Scope::WriteBack).
  void emitWriteBack(const Scope::WriteBack &wb);
  /// Release the boxes emitInoutArg kept for a call that has returned.
  void releaseAfterCall(const std::vector<Val> &keep);
  /// For a call of a method of @p ct, a class defined in another module:
  /// an internal error unless @p sig is the signature of vtable slot
  /// @p slot there (so no caller passes a value where an address is due).
  bool checkImportedSlot(ast::ClassType *ct, uint32_t slot,
                         const pir::Signature &sig);
};

} // namespace paykan::lowering
