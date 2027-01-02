// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// AST -> PIR lowering: reads of storage the function does not own that a
// call may replace while their value is in use (docs/pir.md §7, "Reads a
// call may replace").
//
// A value read from an object's storage has no reference of its own: a
// field's (`h.b.s`, `self.child`), or an element's or a field's of a value
// held in an object's field (`h.a.xs[0]`, `h.a.p.name`).  Nor has one read
// from what an `edit` parameter or local, a value passed by address (a
// `view` one, a slice) or a struct method's `self` names, which is the
// caller's.  The object, or the caller, keeps it.  But a call made while
// the value is in use may replace it: one given an object reaches whatever
// the object reaches, and runs whatever a closure in it holds, so it may
// assign the field the value is in, or the field holding the object it is
// in, and the value is freed before it is used.  So may a call given such
// storage to change, as an `edit` argument or as the `self` of a struct's
// method that may change it.  A call given nothing but values that hold no
// object (numbers, strings, and arrays, tuples and structs of them) can
// replace none of it.  One that runs code the module has may let go only of
// references of the classes that code stores into or lets go of (effectOf,
// further down): a read of storage the function never hands on whose slot
// is of another class is not replaced.  Nor is one of a field of `self` no
// code stores into once its object is made, whatever the call does
// (isFixedRead, at the end of this file).
//
// So the lowering walks each statement's expressions in the order it
// evaluates them, knowing how long each value stays in use: an operand
// until its operator, a receiver until its method returns, an argument the
// callee borrows until the call returns, the place an assignment writes
// until the value is stored, an array's storage until its element is read.
// A read in use where a call that may replace it is made takes a reference
// of its own (ModuleLowering::HeldReads): a box read is retained after its
// load and owned like a call's result; for a value held in memory, its
// address is in use, and the object it is in is held instead (`h.a` of
// `h.a.xs`), as the object of a call-rooted field is (MemTemps).  An
// `edit` local holds the object for as long as it can be used, and a
// `match` with an arm's `n: edit T` until it ends.  A read with no such
// call while it is in use is read in place, as it was; one of storage the
// function never hands on that a call is made across which may let go of
// references, but not of its slot's, by a `stable` load, which the moves at
// last use count as held by the slot (docs/pir.md §6), as they counted the
// hold.
//
// A value held in memory read where it is but used only once the operands
// after it have run (an argument passed by address, a struct's `view fn`
// receiver, the left operand of `==`) is copied where it is evaluated when
// one of them may write its storage (SnapshotReads, "Reads the later
// operands may write" below).

#include "LoweringInternal.h"
#include "Names.h"

#include <algorithm>
#include <limits>

namespace paykan::lowering {

using pir::Type;

/// The walk over one statement's expressions (noteBorrowedReads).
struct ModuleLowering::BorrowedReads {
  ModuleLowering &L;
  /// The reads in use at this point of the statement, each one's hold
  /// keeping a value or the storage of one alive.
  std::vector<const ast::Expr *> Live;
  /// The strings `concat` is called on, which it changes where they are:
  /// never a string of their own (call).
  std::unordered_set<const ast::Expr *> ChangedInPlace;

  /// What an evaluated expression leaves to its user.
  struct Use {
    /// A box borrowed from storage the function does not own: the read to
    /// hold to keep it alive (the expression's own, or the one `Str(s)`
    /// passes on).
    const ast::Expr *Read = nullptr;
    /// A value held in memory, or a place: it is in storage the function
    /// does not own, and these reads' holds keep that storage alive.
    bool Borrowed = false;
    std::vector<const ast::Expr *> Owners;
  };

  /// How a call takes the arguments it borrows.
  enum class Callee {
    /// A function, a method, a constructor or a closure of the program: a
    /// reference is passed as a box of its own.
    Program,
    /// A native function of this module: it reads `x.f` where it is.
    Native,
    /// A builtin method: it reads every reference where it is.
    Builtin,
  };

  /// The call an `await` being evaluated awaits where it is written: its
  /// task uses what the call was given until the wait is over.
  const ast::Expr *Awaited = nullptr;

  explicit BorrowedReads(ModuleLowering &l) : L(l) {}

  void statement(ast::Stmt *s);
  Use eval(ast::Expr *e, bool place = false);

private:
  /// Where the storage of a place is, as far as what may write it goes.
  struct Storage {
    enum class Kind {
      /// A variable of the function's own (or a part of one held in
      /// memory), which only a place naming it is written through.
      Own,
      /// What a name for storage the function does not own names (an
      /// `edit` or `view` parameter or local, a struct method's `self`),
      /// or a slice's element: storage of the caller's, which may be an
      /// object's field.
      Caller,
      /// A field of an object (or a part of one held in memory).
      Object,
      /// What a call's `edit` result names: any of these.
      Anywhere,
    };
    Kind K = Kind::Anywhere;
    /// The variable (Own, Caller) or the object's field (Object) it is in.
    std::string Root;
    /// The parts of the root it is, outward: a field's name, a tuple
    /// element's `.<i>`, an empty name for any element of an array.
    std::vector<std::string> Path;
    /// The variable, when the root is one.
    const ast::Identifier *Var = nullptr;
  };
  /// The storage @p place is in; none for a temporary's.
  std::optional<Storage> storageOf(const ast::Expr *place) const;
  /// Whether a write to @p w may change what @p r reads.
  static bool overlaps(const Storage &r, const Storage &w);
  /// A value held in memory, read where it is, that is used only once the
  /// operands after it have run: an argument passed by address (copied by
  /// its callee, or read where it is, when the call is made), the receiver
  /// of a struct's `view fn`, the left operand of `==`.  One that an
  /// operand after it may write is copied where it is read
  /// (SnapshotReads).
  struct PendingRead {
    const ast::Expr *Read;
    Storage Where;
    /// The call (or the `==`) that uses it.
    const ast::Expr *User;
    /// The receiver of a buffer read in place (emitBufferRead), whose
    /// buffer is replaced only by a write of what holds a buffer of its
    /// type in memory: a hold of it is a count, which a `parallel for`
    /// body's iterations would take at once.
    bool InPlace = false;
  };
  std::vector<PendingRead> Pending;
  /// @p e is read where it is and used by @p user once the later operands
  /// have run (@p inPlace: PendingRead::InPlace).
  void pend(const ast::Expr *e, const ast::Expr *user, bool inPlace = false);
  /// A call @p by, made while reads are pending, writes what @p place
  /// names.
  void writes(const ast::Expr *place, const ast::Expr *by);
  /// A call @p by (or an `==`), made while reads are pending, which does
  /// @p effect, may store into the storage it reaches through an object,
  /// which its caller's names may name too.
  void writesThroughObjects(const Effect &effect, const ast::Expr *by);
  /// @p p's read may be written by @p by before it is used: it is copied
  /// where it is read.
  void snapshot(const PendingRead &p, const ast::Expr *by) {
    L.SnapshotReads.try_emplace(p.Read,
                                ModuleLowering::SnapshotRead{p.User, by});
  }

  /// What the links of a chain below the expression being evaluated left,
  /// evaluated innermost first (evalChainBelow) and not taken yet.
  std::unordered_map<const ast::Expr *, Use> Evaluated;
  /// When @p e is a link of a chain whose operand (ast::chainOperand) is a
  /// link too: evaluate the links below @p e, innermost first, so that
  /// evaluating a chain of any length recurses no deeper than a few links.
  /// Each link evaluates its operand, not as a place, before it does
  /// anything else, so that is the order they are evaluated in anyway.
  void evalChainBelow(ast::Expr *e);

  static std::vector<const ast::Expr *> holds(const Use &u) {
    if (u.Read)
      return {u.Read};
    return u.Owners;
  }
  template <typename F>
  void within(const std::vector<const ast::Expr *> &reads, F &&f) {
    const size_t n = Live.size();
    Live.insert(Live.end(), reads.begin(), reads.end());
    f();
    Live.resize(n);
  }
  /// A call @p by (or an `==`) is made that does @p effect: every read in
  /// use whose reference it may let go of takes one of its own.  A read of
  /// storage the function never hands on whose reference it cannot let go of,
  /// though it may let go of others (replaces), is read by a `stable` load
  /// (isStableRead).  A read of LentReads already has a reference of its own,
  /// its argument's copy, which the callee is not lent if the call may let go
  /// of it.  When it is given what reaches an object (@p reaches), it may also
  /// store into what a pending read reads (writesThroughObjects).  The reads
  /// in use from @p ownArgs on are the call's own arguments.
  void call(const Effect &does, const ast::Expr *by, bool reaches = true,
            size_t ownArgs = std::numeric_limits<size_t>::max()) {
    // And what the `__deinit__`s do of the values that may die in it
    // (handedOver): they are given what those values reach.
    Effect effect = does;
    if (const Effect dying = L.handedOver(by);
        dying.Unknown || dying.Releases || dying.Stores) {
      effect.add(dying);
      reaches = true;
    }
    if (reaches)
      writesThroughObjects(effect, by);
    for (size_t i = 0; i < Live.size(); ++i) {
      const ast::Expr *read = Live[i];
      if (detaches(effect, i, ownArgs))
        continue;
      if (L.LentReads.count(read)) {
        if (replaces(effect, read, /*forLending=*/true))
          L.NotLendable.insert(read);
      } else if (replaces(effect, read)) {
        L.HeldReads.insert(read);
      } else if (effect.Releases) {
        L.StableReads.insert(read);
      }
    }
  }
  bool replaces(const Effect &effect, const ast::Expr *read,
                bool forLending = false) const;
  /// Whether the read in use Live[@p i] is a string a call doing @p effect
  /// may change in place (Effect::ChangesStrings), used as its value: then
  /// a string of its own, the text it had where it was read (DetachedReads),
  /// held where it is read.  An operand, a `view` argument (lent or not);
  /// not the string itself, an `edit` argument's, a `shared` one's or what
  /// `concat` changes, nor the call's own `view` argument (from @p ownArgs
  /// on), a borrow of the string the callee changes, nor a field's whose
  /// text no code changes (isFixedTextRead).
  bool detaches(const Effect &effect, size_t i, size_t ownArgs) {
    const ast::Expr *read = Live[i];
    const bool lent = L.LentReads.count(read) > 0;
    if ((!effect.Unknown && !effect.ChangesStrings) || i >= ownArgs ||
        !L.isStringRead(read) || L.isFixedTextRead(read) ||
        ChangedInPlace.count(read) || (lent && !read->isViewedByCall()))
      return false;
    // Held, it is not lent either (isLentRead).
    L.DetachedReads.insert(read);
    L.HeldReads.insert(read);
    return true;
  }
  /// `move @p place`: a read in use of what the place holds, or of what
  /// that reaches, is let go of with it once the callee given it lets go of
  /// it, and takes a reference of its own; a string read, a string of its
  /// own (#425).
  void moves(const ast::UnaryExpr *move);
  /// The box read @p u leaves, given to a lending callee as a box of its
  /// own: a read of LentReads, in use until the call returns (its one
  /// element), unless its storage is a variable's that the statement may
  /// change (HeldVars).
  std::vector<const ast::Expr *> lendable(const Use &u);
  bool gives(ast::Expr *arg, Callee callee) const;
  Use variable(ast::Identifier *id) const;
  Use field(ast::MemberAccessExpr *ma);
  Use part(const ast::Expr *e, const Use &base);
  Use subscript(ast::SubscriptExpr *se);
  void binary(ast::BinaryExpr *be);
  Use callExpr(ast::CallExpr *ce, bool place);
  Use methodCall(ast::MethodCallExpr *mc, bool place);
  std::vector<const ast::Expr *>
  arguments(const ast::Expr *site, const std::vector<ast::Expr *> &args,
            Callee callee, bool given, const Effect &effect,
            const ast::Expr *self = nullptr, bool selfBorrowed = false);
  static Use result(const ast::Expr *call, bool place,
                    std::vector<const ast::Expr *> owners);
};

// Given such a value, a call can also run what a closure in it runs.  A Str
// reaches nothing; neither do the primitives, the enums without fields and
// what holds only these.
bool ModuleLowering::reachesObject(const ast::Type *ty) {
  if (!ty || ast::isa<ast::BuiltinType>(ty))
    return !ty;
  if (const auto *ct = ast::dyn_cast<ast::ClassType>(ty))
    return !(ct->isBuiltin() && ct->getName() == names::kString);
  if (const auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return reachesObject(ot->getInnerType());
  if (const auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty))
    return reachesObject(ft->getElementType());
  if (const auto *st = ast::dyn_cast<ast::SliceType>(ty))
    return reachesObject(st->getElementType());
  if (const auto *tt = ast::dyn_cast<ast::TupleType>(ty))
    return std::any_of(tt->getElementTypes().begin(),
                       tt->getElementTypes().end(),
                       [&](const ast::Type *e) { return reachesObject(e); });
  if (const auto *et = ast::dyn_cast<ast::EnumType>(ty)) {
    for (size_t i = 0; i < et->getNumVariants(); ++i)
      if (const ast::StructType *p = et->getPayload(i); p && reachesObject(p))
        return true;
    return false;
  }
  // A result holds its success or one of its errors.
  if (const auto *rt = ast::dyn_cast<ast::FallibleType>(ty))
    return reachesObject(rt->getSuccessType()) ||
           std::any_of(rt->getErrorTypes().begin(), rt->getErrorTypes().end(),
                       [&](const ast::Type *e) { return reachesObject(e); });
  if (const auto *set = ast::dyn_cast<ast::ErrorSetType>(ty))
    return std::any_of(set->getMembers().begin(), set->getMembers().end(),
                       [&](const ast::Type *e) { return reachesObject(e); });
  // A function value (its closure holds what it captured), or a type the
  // lowering does not know here.
  return true;
}

// Whether a call given @p arg may replace storage the function does not own:
// the argument reaches an object, or is such storage passed to an `edit`
// parameter.  A native function reads where they are the arguments it is not
// given to change (its `view` ones and the others, which C borrows), so only
// an `edit` argument lets it replace anything.
bool ModuleLowering::BorrowedReads::gives(ast::Expr *arg, Callee callee) const {
  if (callee == Callee::Native)
    return arg->isChangedByCall();
  if (reachesObject(arg->getResolvedType()))
    return true;
  if (!arg->isChangedByCall())
    return false;
  ast::Identifier *root = L.storageRoot(arg);
  return !root || L.CurrentScope->inoutType(root->getName()) != Type::Void;
}

const ast::Identifier *ModuleLowering::rootOf(const ast::Expr *e) {
  while (e) {
    if (const auto *id = ast::dyn_cast<ast::Identifier>(e))
      return id;
    if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e))
      e = ma->getReceiver();
    else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e))
      e = se->getArray();
    else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e))
      e = ti->getTuple();
    else
      return nullptr;
  }
  return nullptr;
}

// Whether a call that does @p effect may let go of the reference @p read
// borrows from its slot.  A field of `self` that no code stores into once
// its object is made keeps it, whatever the call does (isFixedRead).  Not
// knowing what it does, a call may let go of any other.  A read of
// storage the function never hands on (its `self`, an `edit`, `view` or
// slice parameter's) lives while that slot keeps its reference, which only
// letting go of a reference of the slot's class can take away: storing
// into the slot, or letting go of what holds it, whose class or value type
// then holds that class (dropEffect).  An `edit` name's slot may be of a
// superclass of its type: a `match` arm `n: edit T` names a field of a
// superclass as a T.  A read rooted in a variable the function may hand on
// at its last use keeps its reference whenever the call may let go of any
// (Effect::Releases): MoveAtLastUse keeps another variable's hand-off a
// copy while a borrowed read of it is in use across a call, and that
// variable's object would then die later than it does with the hold.
//
// A read to be lent (@p forLending) is the copy a box argument takes, a
// reference of its own whatever the read is rooted in: the call can take
// what the read found from the callee only by letting go of the slot's
// reference, so the slot's class decides for every root, as it does for
// the storage the function never hands on.
bool ModuleLowering::BorrowedReads::replaces(const Effect &effect,
                                             const ast::Expr *read,
                                             bool forLending) const {
  if (L.isFixedRead(read))
    return false;
  if (effect.Unknown)
    return true;
  const ast::Identifier *root = rootOf(read);
  if (!forLending && (!root || !L.CurrentScope->isStable(root->getName())))
    return effect.Releases;
  auto *ct = ast::dyn_cast<ast::ClassType>(L.slotType(read->getResolvedType()));
  if (!ct)
    return true;
  const bool name = ast::isa<ast::Identifier>(read);
  for (ast::ClassType *c = ct; c; c = name ? c->getSuperClass() : nullptr)
    if (effect.Types.count(L.slotType(c)))
      return true;
  return false;
}

// The parts of the place @p e outward from the variable it is rooted in,
// the variable's name first: a field's name, `.<i>` for a tuple's element,
// an empty one for any element of an array; none for a call's result.
static std::vector<std::string> pathOf(const ast::Expr *e) {
  std::vector<std::string> parts;
  while (e) {
    if (const auto *id = ast::dyn_cast<ast::Identifier>(e)) {
      parts.push_back(id->getName());
      std::reverse(parts.begin(), parts.end());
      return parts;
    }
    if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
      parts.push_back(ma->getFieldName());
      e = ma->getReceiver();
    } else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
      parts.emplace_back();
      e = se->getArray();
    } else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
      parts.push_back("." + std::to_string(ti->getIndex()));
      e = ti->getTuple();
    } else {
      return {};
    }
  }
  return {};
}

void ModuleLowering::BorrowedReads::moves(const ast::UnaryExpr *move) {
  const ast::Expr *place = move->getOperand();
  ast::Type *ty = const_cast<ast::Expr *>(place)->getResolvedType();
  if (move->moveIsCopy() ||
      !(ast::isMemType(ty) ? L.movesBytes(move) : ast::isCountedRef(ty)))
    return;
  const std::vector<std::string> from = pathOf(place);
  if (from.empty())
    return;
  for (const ast::Expr *read : Live) {
    const std::vector<std::string> path = pathOf(read);
    if (path.size() < from.size() ||
        !std::equal(from.begin(), from.end(), path.begin()))
      continue;
    if (L.LentReads.count(read))
      L.NotLendable.insert(read);
    else
      L.HeldReads.insert(read);
    if (L.isStringRead(read))
      L.DetachedReads.insert(read);
  }
}

std::vector<const ast::Expr *>
ModuleLowering::BorrowedReads::lendable(const Use &u) {
  if (!u.Read)
    return {};
  if (const ast::Identifier *root = rootOf(u.Read);
      root && L.HeldVars.count(root->getName()))
    return {};
  L.LentReads.insert(u.Read);
  return {u.Read};
}

bool ModuleLowering::isLentRead(const ast::Expr *e) const {
  // `Str(s)` is `s`.
  while (const auto *ce = ast::dyn_cast<ast::CallExpr>(e)) {
    if (!IdentityCtors.count(ce->getCalleeName()) || ce->getNumArguments() != 1)
      break;
    e = ce->getArguments()[0];
  }
  return LentReads.count(e) && !NotLendable.count(e) && !isHeldRead(e);
}

// -- Reads the later operands may write
//
// A value held in memory is passed by address, and its callee copies it
// when the call starts (or reads it where it is, for a `view` parameter, a
// slice, a native function's); a struct's `view fn` reads its receiver where
// it is, and `==` compares two such values where they are.  Each is used
// only once the operands after it have run, which may write its storage:
// an `edit` argument naming it or a part of it, a struct method that may
// change it, or a call that reaches it through an object (`first(c.p,
// reset(c))`).  The value used would then be the one written, not the one
// read, which a box read or a number would be (docs/language/02-basics.md,
// "Evaluation order").  So such a read is copied into a temporary where it
// is evaluated (SnapshotReads), only when a later operand may write it: a
// call given only values that reach no object, or whose code stores into
// nothing its caller may hold (Effect::Stores), writes no storage of its
// caller's but through the places it is given to change.  One that stores
// into objects' fields (Effect::StoredFields) writes a read in an object's
// field of another name only through those places too, and one of the
// caller's storage only when that storage may be a part of what such a
// field holds (Effect::StoredParts): `at(xs, rng.next())`, whose `next`
// stores an `int` field of its object, cannot write the elements of the
// slice `xs`, nor `first(c.p, ctr.next())` the field `p`.

std::optional<ModuleLowering::BorrowedReads::Storage>
ModuleLowering::BorrowedReads::storageOf(const ast::Expr *place) const {
  Storage s;
  for (const ast::Expr *e = place;;) {
    if (const auto *id = ast::dyn_cast<ast::Identifier>(e)) {
      if (id->isFunctionRef() || !L.CurrentScope->hasLocal(id->getName()))
        return std::nullopt;
      s.K = L.CurrentScope->inoutType(id->getName()) == Type::Void
                ? Storage::Kind::Own
                : Storage::Kind::Caller;
      s.Root = id->getName();
      s.Var = id;
      break;
    }
    if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
      if (!L.getExprStructType(ma->getReceiver())) {
        s.K = Storage::Kind::Object;
        s.Root = ma->getFieldName();
        break;
      }
      s.Path.push_back(ma->getFieldName());
      e = ma->getReceiver();
    } else if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
      s.Path.push_back("." + std::to_string(ti->getIndex()));
      e = ti->getTuple();
    } else if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e)) {
      ast::Type *arrTy = se->getArray()->getResolvedType();
      if (ast::isa<ast::SliceType>(arrTy)) {
        s.K = Storage::Kind::Caller; // the caller's array
        break;
      }
      if (!ast::isa<ast::FixedArrayType>(arrTy))
        return std::nullopt; // a string's character
      s.Path.emplace_back();
      e = se->getArray();
    } else if (e->isInoutResult() && (ast::isa<ast::CallExpr>(e) ||
                                      ast::isa<ast::MethodCallExpr>(e) ||
                                      ast::isa<ast::CallValueExpr>(e))) {
      s.K = Storage::Kind::Anywhere;
      break;
    } else {
      return std::nullopt; // a temporary's
    }
  }
  std::reverse(s.Path.begin(), s.Path.end());
  return s;
}

// Two variables are separate storage, and so are two fields of objects of
// different names.  A name for the caller's storage may name any other
// storage of the caller's or any object's field, and an `edit` result
// anything.  In one storage, two parts are separate unless one is in the
// other: different fields or tuple elements; any two elements of an array
// may be the same one.
bool ModuleLowering::BorrowedReads::overlaps(const Storage &r,
                                             const Storage &w) {
  using Kind = Storage::Kind;
  if (r.K == Kind::Anywhere || w.K == Kind::Anywhere)
    return true;
  if (r.K != w.K || r.Root != w.Root)
    return r.K != Kind::Own && w.K != Kind::Own &&
           !(r.K == Kind::Object && w.K == Kind::Object);
  const size_t n = std::min(r.Path.size(), w.Path.size());
  for (size_t i = 0; i < n; ++i)
    if (!r.Path[i].empty() && !w.Path[i].empty() && r.Path[i] != w.Path[i])
      return false;
  return true;
}

void ModuleLowering::BorrowedReads::pend(const ast::Expr *e,
                                         const ast::Expr *user, bool inPlace) {
  // A value made where it is evaluated (a literal, a call's result, an
  // optional a value is wrapped into) is a temporary already, and a read
  // the statement holds (noteHeldReads) a copy.  A slice passed on is read
  // where it is too, its elements in the caller's array (emitSliceArg).
  ast::Type *t = e->getResolvedType();
  if ((!ast::isMemType(t) && !ast::isa<ast::SliceType>(t)) ||
      isMemOptionalWrap(e))
    return;
  std::optional<Storage> where = storageOf(e);
  if (!where || (where->Var && L.isHeldRead(where->Var)))
    return;
  Pending.push_back({e, std::move(*where), user, inPlace});
}

void ModuleLowering::BorrowedReads::writes(const ast::Expr *place,
                                           const ast::Expr *by) {
  std::optional<Storage> w = storageOf(place);
  for (const PendingRead &p : Pending) {
    if (w && !overlaps(p.Where, *w))
      continue;
    // A buffer is replaced by writing it or what holds it in memory: a
    // number, a reference or a value of neither is no part of it (`bump(
    // ys[i])` given an `int` to change), and a reference written lets go of
    // no object the read's storage is in while the read holds it (Live).
    if (ast::Type *written = place->getResolvedType(); p.InPlace && written) {
      ast::Type *read = p.Read->getResolvedType();
      auto holds = [&](ast::Type *outer, ast::Type *inner) {
        return L.memPartKeys(outer).count(
                   ast::typeName(L.canonicalizeDeclType(inner))) > 0;
      };
      if (!holds(written, read) && !holds(read, written))
        continue;
    }
    snapshot(p, by);
  }
}

void ModuleLowering::BorrowedReads::writesThroughObjects(const Effect &effect,
                                                         const ast::Expr *by) {
  if (!effect.Unknown && !effect.Stores)
    return;
  for (const PendingRead &p : Pending) {
    bool written = effect.Unknown || effect.StoresElsewhere;
    switch (p.Where.K) {
    case Storage::Kind::Own:
      continue;
    case Storage::Kind::Object:
      // A field of an object, of that name.
      written = written || effect.StoredFields.count(p.Where.Root) > 0;
      break;
    case Storage::Kind::Caller: {
      // Storage of the caller's, which may be a part of what a field holds.
      ast::Type *ty = p.Read->getResolvedType();
      const auto *slice = ast::dyn_cast<ast::SliceType>(ty);
      written =
          written || effect.StoredParts.count(
                         slice ? sliceKey(slice->getElementType())
                               : ast::typeName(L.canonicalizeDeclType(ty))) > 0;
      break;
    }
    case Storage::Kind::Anywhere:
      written = written || !effect.StoredFields.empty();
      break;
    }
    if (written)
      snapshot(p, by);
  }
}

std::string ModuleLowering::sliceKey(ast::Type *elem) {
  return "[]" + ast::typeName(elem);
}

const std::unordered_set<std::string> &
ModuleLowering::memPartKeys(ast::Type *ty) {
  if (auto it = MemPartKeys.find(ty); it != MemPartKeys.end())
    return it->second;
  std::unordered_set<std::string> keys;
  std::vector<ast::Type *> work = {ty};
  while (!work.empty()) {
    ast::Type *t = canonicalizeDeclType(work.back());
    work.pop_back();
    if (!keys.insert(ast::typeName(t)).second)
      continue;
    if (auto *ot = ast::dyn_cast<ast::OptionalType>(t)) {
      work.push_back(ot->getInnerType());
    } else if (auto *et = ast::dyn_cast<ast::EnumType>(t)) {
      for (size_t i = 0; i < et->getNumVariants(); ++i)
        if (ast::StructType *p = et->getPayload(i))
          work.push_back(p);
    } else if (auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
      // A struct's fields too.
      work.insert(work.end(), tt->getElementTypes().begin(),
                  tt->getElementTypes().end());
    } else if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(t)) {
      keys.insert(sliceKey(ft->getElementType()));
      work.push_back(ft->getElementType());
    }
  }
  return MemPartKeys[ty] = std::move(keys);
}

ModuleLowering::BorrowedReads::Use
ModuleLowering::BorrowedReads::variable(ast::Identifier *id) const {
  // The function's own variables are another rule's (noteHeldReads), and a
  // read that rule holds is a reference or a copy of its own.
  if (id->isFunctionRef() || L.isHeldRead(id) ||
      !L.CurrentScope->hasLocal(id->getName()))
    return {};
  // The caller's storage: an `edit` parameter or local, a value passed by
  // address, a struct method's `self`.
  switch (L.CurrentScope->inoutType(id->getName())) {
  case Type::Box:
    return {id, false, {}};
  case Type::Mem:
    return {nullptr, true, {}};
  default:
    return {};
  }
}

ModuleLowering::BorrowedReads::Use
ModuleLowering::BorrowedReads::field(ast::MemberAccessExpr *ma) {
  ast::Expr *recv = ma->getReceiver();
  // A struct's field is part of the struct's storage.
  if (L.getExprStructType(recv))
    return part(ma, eval(recv));
  // A class's field is in its object, which a variable, `self` or a
  // temporary keeps alive; one read from storage the function does not own
  // (`h.a` of `h.a.xs`) is kept by its hold.
  Use r = eval(recv);
  if (ast::isMemType(ma->getResolvedType()))
    return {nullptr, true, holds(r)};
  // A box read from the object's slot is borrowed, unless the read is a
  // reference of its own (a `weak` field's, a temporary's field).
  if (ast::isCountedRef(ma->getResolvedType()) && !L.isWeakFieldAccess(ma) &&
      !L.exprProducesFreshBox(ma))
    return {ma, false, {}};
  return {};
}

// @p e, a part of the value held in memory whose evaluation left @p base: of
// the same storage when it is held in memory too, else read in place, a box
// borrowed when the storage is.  When a hold keeps the storage alive, which
// ends once the part is read (ownElementRead), the box takes a reference of
// its own.
ModuleLowering::BorrowedReads::Use
ModuleLowering::BorrowedReads::part(const ast::Expr *e, const Use &base) {
  if (ast::isMemType(e->getResolvedType()))
    return base;
  if (!base.Borrowed || !ast::isCountedRef(e->getResolvedType()))
    return {};
  if (std::any_of(base.Owners.begin(), base.Owners.end(),
                  [&](const ast::Expr *o) { return L.isHeldRead(o); })) {
    L.HeldReads.insert(e);
    return {};
  }
  return {e, false, {}};
}

ModuleLowering::BorrowedReads::Use
ModuleLowering::BorrowedReads::subscript(ast::SubscriptExpr *se) {
  ast::Type *arrTy = se->getArray()->getResolvedType();
  if (!ast::dyn_cast<ast::FixedArrayType>(arrTy) &&
      !ast::dyn_cast<ast::SliceType>(arrTy)) {
    // A string's character: the string read is in use while the index is
    // computed.
    Use s = eval(se->getArray());
    within(holds(s), [&] { eval(se->getIndex()); });
    return {};
  }
  // The array's storage is in use while the index is computed.
  Use base = eval(se->getArray());
  within(base.Owners, [&] { eval(se->getIndex()); });
  return part(se, base);
}

void ModuleLowering::BorrowedReads::binary(ast::BinaryExpr *be) {
  ast::Expr *lhs = be->getLHS();
  ast::Expr *rhs = be->getRHS();
  ast::Type *lt = lhs->getResolvedType();
  ast::Type *rt = rhs->getResolvedType();
  const bool eq = be->getOpcode() == ast::BinaryOpcode::Eq ||
                  be->getOpcode() == ast::BinaryOpcode::Ne;
  // As ExprEmitter::visitBinaryExpr: values held in memory are compared in
  // place by the runtime, which calls their objects' `equals`; two optional
  // references are each a reference of their own, and so is the argument of
  // the `equals` another reference is the receiver of.
  if (eq &&
      (ast::isa<ast::OptionalType>(lt) || ast::isa<ast::OptionalType>(rt) ||
       ast::isa<ast::TupleType>(lt) || ast::isFunctionValue(lt) ||
       ast::isFunctionValue(rt) || ast::isTaggedUnion(lt))) {
    const bool none =
        ast::isa<ast::NoneLiteral>(lhs) || ast::isa<ast::NoneLiteral>(rhs);
    if (ast::isa<ast::TupleType>(lt) || ast::isTaggedUnion(lt) ||
        (!none && (ast::isFunctionValue(lt) || ast::isMemOptional(lt)))) {
      Use a = eval(lhs);
      const size_t pending = Pending.size();
      pend(lhs, be);
      within(a.Owners, [&] {
        Use b = eval(rhs);
        Pending.resize(pending);
        within(b.Owners, [&] {
          call(L.valueMethodEffect(lt, names::kMethodEquals), be);
        });
      });
      return;
    }
    eval(lhs);
    eval(rhs);
    if (!none && ast::isCountedRef(lt))
      call(L.valueMethodEffect(lt, names::kMethodEquals), be);
    return;
  }
  // An enum without fields that writes its own `equals`: a call of it.
  if (eq && lt && ast::isa<ast::EnumType>(lt) &&
      L.ownSlotMethod(lt, names::kMethodEquals)) {
    eval(lhs);
    eval(rhs);
    call(L.valueMethodEffect(lt, names::kMethodEquals), be);
    return;
  }
  const bool refs = lt && rt && ast::isCountedRef(lt) && ast::isCountedRef(rt);
  if (refs && (eq || be->getOpcode() == ast::BinaryOpcode::Add)) {
    // `a == b` is `a.equals(b)`, a Str's the runtime's; `a + b` joins two
    // strings in the runtime.  The left operand is in use until then, and
    // so is the right one of `==`, which `equals` (a vtable slot, which
    // lends) is given as a box of its own (lendable).
    Use a = eval(lhs);
    within(holds(a), [&] {
      Use b = eval(rhs);
      if (eq)
        within(lendable(b), [&] {
          call(L.valueMethodEffect(lt, names::kMethodEquals), be);
        });
    });
    return;
  }
  eval(lhs);
  eval(rhs);
}

// The arguments @p args of the call @p site, evaluated in order, then the
// call, which does @p effect when it may replace borrowed storage at all:
// through what else it is given (@p given: a receiver or a closure that
// reaches an object; @p self, a struct's receiver it may change, when
// @p selfBorrowed says it is storage the function does not own), or what an
// argument gives.  Each argument's holds are in use while the later ones are
// computed; a reference the callee borrows, the place of an `edit`
// argument and a value read where it is stay in use through the call.  The
// result is what the `edit` arguments' storage is held by, which an `edit`
// result may be part of.
std::vector<const ast::Expr *> ModuleLowering::BorrowedReads::arguments(
    const ast::Expr *site, const std::vector<ast::Expr *> &args, Callee callee,
    bool given, const Effect &effect, const ast::Expr *self,
    bool selfBorrowed) {
  const size_t n = Live.size();
  const size_t pending = Pending.size();
  std::vector<const ast::Expr *> through;
  std::vector<const ast::Expr *> places;
  // What the call is given to change: its `edit` arguments, and the
  // receiver of a struct's method that may change `self`; a `view fn`'s
  // receiver is read where it is.
  std::vector<const ast::Expr *> changed;
  if (self && self->isChangedByCall())
    changed.push_back(self);
  else if (self)
    pend(self, site);
  bool mayReplace = given || selfBorrowed;
  // A native function changes only what it is given to change; any other
  // callee reaches what an object it is given reaches.
  bool reaches = given;
  for (ast::Expr *arg : args) {
    mayReplace = mayReplace || gives(arg, callee);
    reaches = reaches || (callee != Callee::Native &&
                          reachesObject(arg->getResolvedType()));
    const bool mem = L.isMemArg(arg) || isSliceArg(arg);
    Use u = eval(arg, /*place=*/arg->isChangedByCall());
    if (arg->isChangedByCall())
      changed.push_back(arg);
    else
      pend(arg, site);
    std::vector<const ast::Expr *> h = holds(u);
    // A reference the callee reads where it is: a builtin method's argument,
    // a native function's variable or `x.f` (emitBorrowedBox).
    auto borrowed = [&] {
      const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(arg);
      return callee == Callee::Builtin ||
             (callee == Callee::Native &&
              (ast::isa<ast::Identifier>(arg) ||
               (ma && ast::isa<ast::Identifier>(ma->getReceiver()))));
    };
    // By address, a value is read where it is through the call, unless a
    // parameter without a mode copies it when the call starts (a native
    // function reads every one where it is): either way it is read only
    // once the later arguments have run, and one they may write is copied
    // where it is evaluated instead (pend, SnapshotReads).
    const bool inPlace = arg->isChangedByCall() ||
                         (mem ? callee == Callee::Native ||
                                    arg->isViewedByCall() || isSliceArg(arg)
                              : u.Read && borrowed());
    if (!mem && !inPlace) {
      // A reference of its own, or a value.  A box read given to a callee
      // of the program, which lends, is in use until the call returns if
      // it is to be lent instead.
      if (callee == Callee::Program) {
        std::vector<const ast::Expr *> lent = lendable(u);
        Live.insert(Live.end(), lent.begin(), lent.end());
        through.insert(through.end(), lent.begin(), lent.end());
      }
      continue;
    }
    Live.insert(Live.end(), h.begin(), h.end());
    if (inPlace)
      through.insert(through.end(), h.begin(), h.end());
    if (arg->isChangedByCall())
      places.insert(places.end(), h.begin(), h.end());
  }
  Live.resize(n);
  // The call itself copies what it is given by address, or reads it where
  // it is, before it writes anything: only the reads pending outside it
  // are written before they are used.
  Pending.resize(pending);
  if (effect.Unknown || effect.Stores)
    for (const ast::Expr *place : changed)
      writes(place, site);
  within(through, [&] {
    if (mayReplace) {
      call(effect, site, reaches, /*ownArgs=*/n);
    } else if (self || std::any_of(args.begin(), args.end(), [](ast::Expr *a) {
                 const ast::Type *ty = a->getResolvedType();
                 return !ty || !ast::isa<ast::BuiltinType>(ty);
               })) {
      // It may append to a string it is given to share, or one a value it
      // is given shares, whatever else it does (a number shares none).
      for (size_t i = 0; i < n; ++i)
        detaches(effect, i, n);
    }
  });
  return places;
}

// What a call leaves: nothing borrowed, but for an `edit` result used where
// it is (@p place, or a value held in memory), the storage of what it is part
// of.
ModuleLowering::BorrowedReads::Use
ModuleLowering::BorrowedReads::result(const ast::Expr *call, bool place,
                                      std::vector<const ast::Expr *> owners) {
  if (call->isInoutResult() &&
      (place || ast::isMemType(call->getResolvedType())))
    return {nullptr, true, std::move(owners)};
  return {};
}

ModuleLowering::BorrowedReads::Use
ModuleLowering::BorrowedReads::callExpr(ast::CallExpr *ce, bool place) {
  // `Str(x)` of a value with a text is `x.toString()`.
  if (ast::MethodCallExpr *show = L.showCallOf(ce))
    return methodCall(show, place);
  const std::string &name = ce->getCalleeName();
  const std::vector<ast::Expr *> &args = ce->getArguments();
  // `Str(s)` is `s`.
  if (L.IdentityCtors.count(name) && args.size() == 1)
    return eval(args[0], place);
  // A variant made in place or a conversion: no call of the program, each
  // argument used at once.
  ast::Type *target = nullptr;
  ast::Type *source = nullptr;
  if (ce->getVariantEnum() || L.FunctionTable.count(name) ||
      L.conversionTypes(name, target, source)) {
    for (ast::Expr *a : args) {
      Use u = eval(a);
      // The text of a value with a part that writes its own `toString`
      // (Showable) calls it, the value in use until it returns.
      if (ast::Type *ty = a->getResolvedType();
          ty && L.FunctionTable.count(name) &&
          L.callsOwnSlot(ty, names::kMethodToString))
        within(holds(u), [&] {
          call(L.valueMethodEffect(ty, names::kMethodToString), ce);
        });
    }
    return {};
  }
  // A function value's code and closure are read first, and `__super__`
  // is given `self`.
  if (ce->calleeIsValue() || name == names::kMethodSuper) {
    arguments(ce, args, Callee::Program, /*given=*/true, Effect::unknown());
    return {};
  }
  const ast::FuncDecl *native = L.localNative(name);
  std::vector<const ast::Expr *> owners = arguments(
      ce, args, native ? Callee::Native : Callee::Program,
      /*given=*/false,
      native ? L.nativeEffect(*native, args) : L.calleeEffect(name, args));
  return result(ce, place, std::move(owners));
}

ModuleLowering::BorrowedReads::Use
ModuleLowering::BorrowedReads::methodCall(ast::MethodCallExpr *mc, bool place) {
  ast::Expr *recv = mc->getReceiver();
  ast::Type *rt = recv->getResolvedType();
  const std::string &name = mc->getMethodName();
  // A function value in a field: its code and closure are read first.
  if (mc->isFieldCall()) {
    eval(recv);
    arguments(mc, mc->getArguments(), Callee::Program, /*given=*/true,
              Effect::unknown());
    return {};
  }
  // An array's or a slice's length, a builtin hash, a Str's parse (`toInt()`
  // & co.), an `unsigned`'s `toInt()`: no call of the program.
  ast::BuiltinType::Kind parsed = ast::BuiltinType::Void;
  if (ast::dyn_cast<ast::SliceType>(rt) ||
      ast::dyn_cast<ast::FixedArrayType>(rt) ||
      (name == names::kMethodHash &&
       (ast::isa<ast::BuiltinType>(rt) || !reachesObject(rt))) ||
      (rt == L.ASTCtx.getStrTy() && ast::strParseKind(name, parsed)) ||
      (L.builtinKind(rt) == ast::BuiltinType::U64 &&
       name == names::kMethodToInt)) {
    eval(recv);
    return {};
  }
  // A buffer's element or length read in place (emitBufferRead): the
  // receiver's storage is read and the number loaded at once, as a
  // variable's value is, so nothing of it is in use once the read is made,
  // and no later operand's write is read instead of it.  But an index is
  // evaluated with the receiver's storage in use, and one that runs code
  // before the buffer is loaded from it: as a struct's `view fn` receiver
  // (below), a receiver a call there may write is the value it had where
  // it is read, its buffer held by a count (pend, SnapshotReads).  The
  // box's field that `bx.value()` and `bx.get()` are read as may be
  // written by any store, as a call's `edit` result names anything.
  if (L.isBufferReadInPlace(mc)) {
    Use r = eval(recv);
    const size_t pending = Pending.size();
    if (L.bufferReadBox(mc))
      Pending.push_back({recv, Storage{}, mc, /*InPlace=*/true});
    else
      pend(recv, mc, /*inPlace=*/true);
    within(r.Owners, [&] {
      for (ast::Expr *a : mc->getArguments())
        eval(a);
    });
    Pending.resize(pending);
    return {};
  }
  // A struct's method runs on the receiver's storage, in use until it
  // returns, which it may replace when it may change `self`.
  if (auto *st = L.getExprStructType(recv);
      st && (name != names::kMethodToString ||
             L.ownSlotMethod(st, names::kMethodToString))) {
    Use r = eval(recv);
    std::vector<const ast::Expr *> owners = r.Owners;
    within(r.Owners, [&] {
      // A `view fn`'s receiver is read where it is through the call, and
      // one with an `edit` result is the storage that result names.
      std::vector<const ast::Expr *> places = arguments(
          mc, mc->getArguments(), Callee::Program, reachesObject(st),
          L.effectOf(L.bodyOf(st->getName() + names::kNameSep + name)),
          recv->isChangedByCall() || !mc->isInoutResult() ? recv : nullptr,
          recv->isChangedByCall() && r.Borrowed);
      owners.insert(owners.end(), places.begin(), places.end());
      // Awaited where it is called, its task uses the receiver's storage
      // until the wait is over.
      if (mc == Awaited)
        call(Effect::unknown(), mc);
    });
    return result(mc, place, std::move(owners));
  }
  // The builtin text of a value: the runtime's, which calls its objects'
  // `toString`.
  if (name == names::kMethodToString &&
      (ast::isa<ast::OptionalType>(rt) || ast::isa<ast::TupleType>(rt) ||
       ast::isa<ast::EnumType>(rt) || ast::isa<ast::BuiltinType>(rt))) {
    Use r = eval(recv);
    within(holds(r),
           [&] { call(L.valueMethodEffect(rt, names::kMethodToString), mc); });
    return {};
  }
  // A class's method: the receiver is in use until it returns.
  Use r = eval(recv);
  auto *ct = ast::dyn_cast<ast::ClassType>(rt);
  std::vector<const ast::Expr *> owners = holds(r);
  if (name == names::kMethodConcat && ct == L.ASTCtx.getStrTy()) {
    ChangedInPlace.insert(recv);
    ChangedInPlace.insert(owners.begin(), owners.end());
  }
  within(holds(r), [&] {
    std::vector<const ast::Expr *> places = arguments(
        mc, mc->getArguments(),
        ct && ct->isBuiltin() ? Callee::Builtin : Callee::Program,
        reachesObject(rt), ct ? L.methodEffect(ct, name) : Effect::unknown());
    owners.insert(owners.end(), places.begin(), places.end());
    // (As a struct's: the task has the receiver until the wait is over.)
    if (mc == Awaited)
      call(Effect::unknown(), mc);
  });
  return result(mc, place, std::move(owners));
}

// Evaluate @p e (as a place, when its storage is what is used: an `edit`
// argument or local, a borrowed `match` subject) and say what it leaves.
void ModuleLowering::BorrowedReads::evalChainBelow(ast::Expr *e) {
  ast::Expr *operand = ast::chainOperand(e);
  if (!operand || !ast::chainOperand(operand) || Evaluated.count(operand))
    return;
  std::vector<ast::Expr *> links;
  for (ast::Expr *x = operand; ast::chainOperand(x); x = ast::chainOperand(x))
    links.push_back(x);
  for (auto it = links.rbegin(); it != links.rend(); ++it)
    Evaluated[*it] = eval(*it);
}

ModuleLowering::BorrowedReads::Use
ModuleLowering::BorrowedReads::eval(ast::Expr *e, bool place) {
  if (!e)
    return {};
  if (!place && !Evaluated.empty()) {
    auto done = Evaluated.find(e);
    if (done != Evaluated.end()) {
      Use u = std::move(done->second);
      Evaluated.erase(done);
      return u;
    }
  }
  evalChainBelow(e);
  // A variable as a place: its storage is the function's, or the caller's,
  // which the caller keeps.
  if (auto *id = ast::dyn_cast<ast::Identifier>(e))
    return place ? Use() : variable(id);
  if (auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    // A box field as a place: the storage of the object it is in.
    if (place && !ast::isMemType(ma->getResolvedType())) {
      if (L.getExprStructType(ma->getReceiver()))
        return eval(ma->getReceiver());
      return {nullptr, true, holds(eval(ma->getReceiver()))};
    }
    return field(ma);
  }
  if (auto *se = ast::dyn_cast<ast::SubscriptExpr>(e))
    return subscript(se);
  if (auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e))
    return part(ti, eval(ti->getTuple()));
  if (auto *be = ast::dyn_cast<ast::BinaryExpr>(e)) {
    binary(be);
    return {};
  }
  if (auto *ue = ast::dyn_cast<ast::UnaryExpr>(e)) {
    // A wait (docs/design/concurrency.md, "Borrows across a wait"): what
    // runs meanwhile, the task awaited among it, may let go of any
    // reference and store anywhere, as a call that does what is not known.
    // The call awaited keeps its receiver in use through the wait
    // (methodCall).
    if (ue->getOpcode() == ast::UnaryOpcode::Await) {
      const ast::Expr *saved = std::exchange(Awaited, ue->getOperand());
      eval(ue->getOperand());
      Awaited = saved;
      call(Effect::unknown(), ue);
      return {};
    }
    eval(ue->getOperand());
    if (ue->getOpcode() == ast::UnaryOpcode::Move)
      moves(ue);
    return {};
  }
  // A `try` gives its operand's success, or leaves with its error.
  if (auto *te = ast::dyn_cast<ast::TryExpr>(e))
    return eval(te->getOperand());
  if (auto *te = ast::dyn_cast<ast::TernaryExpr>(e)) {
    // The branch taken gives a reference or a copy of its own.
    eval(te->getCondition());
    eval(te->getTrueExpr());
    eval(te->getFalseExpr());
    return {};
  }
  if (auto *ce = ast::dyn_cast<ast::CallExpr>(e))
    return callExpr(ce, place);
  if (auto *mc = ast::dyn_cast<ast::MethodCallExpr>(e))
    return methodCall(mc, place);
  if (auto *cv = ast::dyn_cast<ast::CallValueExpr>(e)) {
    eval(cv->getCallee());
    arguments(cv, cv->getArguments(), Callee::Program, /*given=*/true,
              Effect::unknown());
    return {};
  }
  // A literal's elements are stored in it as they come.
  if (auto *al = ast::dyn_cast<ast::ArrayLiteralExpr>(e))
    for (ast::Expr *x : al->getElements())
      eval(x);
  if (auto *tl = ast::dyn_cast<ast::TupleLiteralExpr>(e))
    for (ast::Expr *x : tl->getElements())
      eval(x);
  // A lambda copies what it captures.
  return {};
}

void ModuleLowering::BorrowedReads::statement(ast::Stmt *s) {
  // A borrow that outlives the statement holds what its storage is in for
  // as long as it can be used: any later call may replace it.
  auto borrow = [&](ast::Expr *placeExpr) {
    Use u = eval(placeExpr, /*place=*/true);
    L.HeldReads.insert(u.Owners.begin(), u.Owners.end());
  };
  if (auto *x = ast::dyn_cast<ast::ReturnStmt>(s)) {
    eval(x->getReturnValue());
  } else if (auto *x = ast::dyn_cast<ast::RaiseStmt>(s)) {
    eval(x->getError());
  } else if (auto *x = ast::dyn_cast<ast::AssignStmt>(s)) {
    eval(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::DeclStmt>(s)) {
    if (auto *vd = ast::dyn_cast<ast::VarDecl>(x->getDecl())) {
      if (vd->getMode() == ast::ParamMode::Inout)
        borrow(vd->getInitExpr());
      else
        eval(vd->getInitExpr());
    }
  } else if (auto *x = ast::dyn_cast<ast::ExprStmt>(s)) {
    eval(x->getExpr());
  } else if (auto *x = ast::dyn_cast<ast::IfStmt>(s)) {
    eval(x->getCondition());
  } else if (auto *x = ast::dyn_cast<ast::WhileStmt>(s)) {
    eval(x->getCondition());
  } else if (auto *x = ast::dyn_cast<ast::LockStmt>(s)) {
    eval(x->getCell());
  } else if (auto *x = ast::dyn_cast<ast::ForStmt>(s)) {
    eval(x->getStart());
    eval(x->getEnd());
    eval(x->getStep());
  } else if (auto *x = ast::dyn_cast<ast::MatchStmt>(s)) {
    // With an `n: edit T` arm, the subject is evaluated as its storage,
    // once, and read there (emitMatchPlace).
    if (hasInoutArm(x))
      borrow(x->getSubject());
    else
      eval(x->getSubject());
  } else if (auto *x = ast::dyn_cast<ast::DestructureStmt>(s)) {
    eval(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::MemberAssignStmt>(s)) {
    // The object or the struct written to is in use until the value is
    // stored.
    ast::Expr *recv = x->getReceiver();
    Use r = eval(recv);
    within(L.getExprStructType(recv) ? r.Owners : holds(r),
           [&] { eval(x->getValue()); });
  } else if (auto *x = ast::dyn_cast<ast::SubscriptAssignStmt>(s)) {
    // The array's storage is in use until the element is stored.
    Use base = eval(x->getArray());
    within(base.Owners, [&] {
      eval(x->getIndex());
      eval(x->getValue());
    });
  }
}

void ModuleLowering::noteBorrowedReads(ast::Stmt *s) {
  BorrowedReads(*this).statement(s);
}

// -- What a call does
//
// A call lets go of a reference its caller's storage holds by storing into
// the slot holding it, or by letting go of what holds the slot (the last
// reference to the object it is in, a value it is part of).  What else it
// lets go of is its own: a variable's or a temporary's reference to an
// object its caller's storage still holds, or to one it made, and with no
// variables at module level it reaches nothing else.  So what a function
// does is read from its body (EffectScan): the classes of the slots it may
// store into, with what letting go of their values may let go of in turn
// (dropEffect), and what the calls it makes do; or not known, for anything
// it does that is not recognized.  Effect::Releases is the same reading
// without the types: whether it may let go of any reference at all.

void ModuleLowering::Effect::add(const Effect &other) {
  Unknown = Unknown || other.Unknown;
  Releases = Releases || other.Releases;
  Stores = Stores || other.Stores;
  StoredFields.insert(other.StoredFields.begin(), other.StoredFields.end());
  StoredParts.insert(other.StoredParts.begin(), other.StoredParts.end());
  StoresElsewhere = StoresElsewhere || other.StoresElsewhere;
  Types.insert(other.Types.begin(), other.Types.end());
  ChangesStrings = ChangesStrings || other.ChangesStrings;
}

/// The read of a function's body for effectOf.
struct ModuleLowering::EffectScan {
  ModuleLowering &L;
  /// The function read: a call of it from its own body does what the rest
  /// of the body does.
  const ast::FuncDecl *Fn;
  /// Storage the function does not own, as a store through a name for it
  /// lets go of: a value of type Value (null when not known), from a slot
  /// of type Slot or, for a class, of one of its superclasses (a `match`
  /// arm `n: edit T` names a field of a superclass as a T).  Names is the
  /// place an `edit` local or a `match` arm's binding was declared to
  /// name; null for an `edit` parameter's or a struct method's `self`,
  /// which is the caller's place, given to the call to change.
  struct Place {
    ast::Type *Value;
    ast::Type *Slot;
    const ast::Expr *Names;
  };
  /// Its names for such storage: `self` (a struct's), its `edit`
  /// parameters and locals, its `match` arms' `n: edit T`, each with every
  /// place it stood for (the scan does not follow scopes).
  std::unordered_map<std::string, std::vector<Place>> NotOwned;
  Effect Out;
  /// The names of strings the function may hold alone: its variables and
  /// its parameters without a mode, unless declared `shared`, and a name
  /// assigned a string of its own.  A name also bound otherwise (a `shared`
  /// one, an `edit` one, a destructured or a `match` arm's, one assigned
  /// what another name may share) is in Shares, as the scan does not follow
  /// scopes.
  std::unordered_set<std::string> Owns;
  std::unordered_set<std::string> Shares;
  /// Whether @p place is a string only the function holds: one of Owns,
  /// nowhere else bound.  A part of a value or an object may be a `shared`
  /// field's string, or the caller's.
  bool ownString(const ast::Expr *place) const {
    const auto *id = ast::dyn_cast<ast::Identifier>(place);
    return id && Owns.count(id->getName()) && !Shares.count(id->getName());
  }

  void unknown() { Out.add(Effect::unknown()); }
  /// A call that does @p effect.
  void runs(const Effect &effect) { Out.add(effect); }
  void runs(const ast::FuncDecl *callee) {
    if (callee != Fn)
      Out.add(L.effectOf(callee));
  }
  /// A slot holding a value of type @p ty is stored into.
  void drop(ast::Type *ty) {
    Out.Releases = Out.Releases || holdsReference(ty);
    Out.add(L.dropEffect(ty));
  }

  void store(const std::string &name);
  void storeField(ast::Expr *recv, const std::string &field);
  /// A store its caller may see into what @p place names: an object's
  /// field (Effect::StoredFields), or storage the function cannot name
  /// (Effect::StoresElsewhere).  A name for storage it does not own stands
  /// for the places it was declared to name (storesThrough), followed @p
  /// depth deep.
  void storesInto(const ast::Expr *place, unsigned depth = 0);
  void storesThrough(const std::string &name, unsigned depth = 0);
  /// A store into the field @p field, of type @p ty, of an object.
  void storesIntoField(const std::string &field, ast::Type *ty);
  /// How deep storesInto follows names declared to name others.
  static constexpr unsigned kNamesFollowed = 8;
  /// Whether @p place, which the function stores into or gives a call to
  /// change, is storage of its own: a variable (or a part of one held in
  /// memory) that names no storage it does not own, or what an `__init__`
  /// makes, a new object or a struct's result, which nothing else holds
  /// yet.  A store into any other is one its caller may see
  /// (Effect::Stores).
  bool ownPlace(const ast::Expr *place) const;
  /// The same for the field of what @p recv evaluates to.
  bool ownField(const ast::Expr *recv) const;
  /// Whether @p e is the `self` of an `__init__`: what it makes.
  bool isMade(const ast::Expr *e) const {
    const auto *self = ast::dyn_cast<ast::Identifier>(e);
    return self && self->getName() == names::kSelf &&
           Fn->getName() == names::kMethodInit && L.BodyOwners.count(Fn);
  }
  /// The calls given @p args change what an `edit` argument names.
  void changes(const std::vector<ast::Expr *> &args) {
    for (const ast::Expr *a : args)
      if (a->isChangedByCall() && !ownPlace(a)) {
        Out.Stores = true;
        storesInto(a);
      }
  }
  /// Whether a value of type @p ty holds a reference that storing another
  /// releases.
  static bool holdsReference(const ast::Type *ty) {
    return !ty || ast::isCountedRef(ty) || memHoldsRefs(ty);
  }
  /// Whether the arguments @p args give a call something to reach an object
  /// through, or storage holding a reference to change.
  static bool gives(const std::vector<ast::Expr *> &args) {
    return std::any_of(args.begin(), args.end(), [](const ast::Expr *a) {
      return reachesObject(a->getResolvedType()) ||
             (a->isChangedByCall() && holdsReference(a->getResolvedType()));
    });
  }
  void exprs(const std::vector<ast::Expr *> &es) {
    for (ast::Expr *e : es)
      expr(e);
  }
  void stmt(ast::Stmt *s);
  void expr(ast::Expr *e);
  void call(ast::CallExpr *ce);
  void methodCall(ast::MethodCallExpr *mc);
  /// The static type of @p e, as Sema recorded it (the function read is not
  /// the one being lowered, whose scope knows other names), or null.
  ast::Type *typeOf(const ast::Expr *e) const {
    ast::Type *ty = e->getResolvedType();
    return ty ? L.canonicalizeDeclType(ty) : nullptr;
  }
  /// The type of the field @p field of what @p recv evaluates to, or null.
  ast::Type *fieldType(const ast::Expr *recv, const std::string &field) const {
    ast::Type *ty = typeOf(recv);
    if (auto *st = ast::dyn_cast<ast::StructType>(ty))
      return st->findField(field);
    if (auto *ct = ast::dyn_cast<ast::ClassType>(ty))
      return ct->findField(field);
    return nullptr;
  }
};

void ModuleLowering::EffectScan::store(const std::string &name) {
  Out.Stores = true;
  storesThrough(name);
  for (const Place &p : NotOwned.at(name)) {
    drop(p.Value);
    for (auto *c = ast::dyn_cast<ast::ClassType>(L.slotType(p.Slot)); c;
         c = c->getSuperClass())
      Out.Types.insert(L.slotType(c));
  }
}

void ModuleLowering::EffectScan::storesInto(const ast::Expr *place,
                                            unsigned depth) {
  for (const ast::Expr *e = place;;) {
    if (const auto *id = ast::dyn_cast<ast::Identifier>(e)) {
      if (NotOwned.count(id->getName()) && !isMade(id))
        storesThrough(id->getName(), depth);
      return; // else a variable of its own
    }
    if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
      if (ast::isa<ast::StructType>(typeOf(ma->getReceiver()))) {
        e = ma->getReceiver();
        continue;
      }
      if (!isMade(ma->getReceiver()))
        storesIntoField(ma->getFieldName(),
                        fieldType(ma->getReceiver(), ma->getFieldName()));
      return;
    }
    if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
      e = ti->getTuple();
      continue;
    }
    if (const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e);
        se && ast::isa<ast::FixedArrayType>(typeOf(se->getArray()))) {
      e = se->getArray();
      continue;
    }
    // A slice's element, what a call's `edit` result names.
    Out.StoresElsewhere = true;
    return;
  }
}

void ModuleLowering::EffectScan::storesThrough(const std::string &name,
                                               unsigned depth) {
  for (const Place &p : NotOwned.at(name)) {
    if (!p.Names)
      continue; // the caller's place, given to the call to change
    if (depth == kNamesFollowed)
      Out.StoresElsewhere = true;
    else
      storesInto(p.Names, depth + 1);
  }
}

void ModuleLowering::EffectScan::storesIntoField(const std::string &field,
                                                 ast::Type *ty) {
  Out.StoredFields.insert(field);
  if (!ty) {
    Out.StoresElsewhere = true;
    return;
  }
  const std::unordered_set<std::string> &parts = L.memPartKeys(ty);
  Out.StoredParts.insert(parts.begin(), parts.end());
}

bool ModuleLowering::EffectScan::ownPlace(const ast::Expr *place) const {
  for (const ast::Expr *e = place;;) {
    if (const auto *id = ast::dyn_cast<ast::Identifier>(e))
      return !NotOwned.count(id->getName()) || isMade(id);
    if (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e))
      return ownField(ma->getReceiver());
    if (const auto *ti = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
      e = ti->getTuple();
      continue;
    }
    const auto *se = ast::dyn_cast<ast::SubscriptExpr>(e);
    if (!se || !ast::isa<ast::FixedArrayType>(typeOf(se->getArray())))
      return false; // a slice's element, or a call's result
    e = se->getArray();
  }
}

bool ModuleLowering::EffectScan::ownField(const ast::Expr *recv) const {
  return ast::isa<ast::StructType>(typeOf(recv)) ? ownPlace(recv)
                                                 : isMade(recv);
}

void ModuleLowering::EffectScan::storeField(ast::Expr *recv,
                                            const std::string &field) {
  if (!ownField(recv)) {
    Out.Stores = true;
    if (ast::isa<ast::StructType>(typeOf(recv)))
      storesInto(recv);
    else
      storesIntoField(field, fieldType(recv, field));
  }
  ast::Type *rt = typeOf(recv);
  if (auto *ct = ast::dyn_cast<ast::ClassType>(rt);
      ct && ct->isWeakField(field)) {
    // A weak reference: letting it go destroys nothing.
    Out.Releases = true;
    return;
  }
  if (auto *st = ast::dyn_cast<ast::StructType>(rt))
    if (ast::Type *elem = L.bufferElementOf(st, field)) {
      // A buffer: letting go of its last reference drops its values.
      Out.Releases = true;
      Out.Types.insert(L.slotType(st->findField(field)));
      Out.add(L.dropEffect(elem));
      return;
    }
  drop(fieldType(recv, field));
}

void ModuleLowering::EffectScan::stmt(ast::Stmt *s) {
  if (!s || Out.Unknown)
    return;
  if (auto *x = ast::dyn_cast<ast::CompoundStmt>(s)) {
    for (ast::Stmt *t : x->getStatements())
      stmt(t);
  } else if (auto *x = ast::dyn_cast<ast::ReturnStmt>(s)) {
    expr(x->getReturnValue());
  } else if (auto *x = ast::dyn_cast<ast::RaiseStmt>(s)) {
    expr(x->getError()); // the function leaves with it, as with a return
  } else if (auto *x = ast::dyn_cast<ast::ExprStmt>(s)) {
    expr(x->getExpr());
  } else if (auto *x = ast::dyn_cast<ast::DeclStmt>(s)) {
    auto *vd = ast::dyn_cast<ast::VarDecl>(x->getDecl());
    if (!vd)
      return unknown();
    if (vd->getMode() == ast::ParamMode::Inout)
      NotOwned[vd->getName()].push_back(
          {vd->getType(), vd->getType(), vd->getInitExpr()});
    if (vd->getMode() != ast::ParamMode::Value || vd->isShared())
      Shares.insert(vd->getName());
    else
      Owns.insert(vd->getName());
    expr(vd->getInitExpr());
  } else if (auto *x = ast::dyn_cast<ast::AssignStmt>(s)) {
    if (NotOwned.count(x->getVarName()))
      store(x->getVarName());
    // A string of its own (a literal, a join, a clone, a moved one), or
    // one another name may share: what a place or a call gives.
    ast::Expr *v = x->getValue();
    const auto *u = ast::dyn_cast<ast::UnaryExpr>(v);
    const auto *mc = ast::dyn_cast<ast::MethodCallExpr>(v);
    if (ast::isa<ast::StringLiteral>(v) || ast::isa<ast::BinaryExpr>(v) ||
        (u && u->getOpcode() == ast::UnaryOpcode::Move) ||
        (mc && mc->getMethodName() == names::kMethodClone))
      Owns.insert(x->getVarName());
    else
      Shares.insert(x->getVarName());
    expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::MemberAssignStmt>(s)) {
    storeField(x->getReceiver(), x->getFieldName());
    expr(x->getReceiver());
    expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::SubscriptAssignStmt>(s)) {
    ast::Type *arr = typeOf(x->getArray());
    if (!ast::isa<ast::FixedArrayType>(arr) || !ownPlace(x->getArray())) {
      Out.Stores = true;
      if (ast::isa<ast::FixedArrayType>(arr))
        storesInto(x->getArray());
      else
        Out.StoresElsewhere = true; // a slice's element
    }
    ast::Type *elem = nullptr;
    if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(arr))
      elem = ft->getElementType();
    else if (auto *st = ast::dyn_cast<ast::SliceType>(arr))
      elem = st->getElementType();
    drop(elem);
    expr(x->getArray());
    expr(x->getIndex());
    expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::DestructureStmt>(s)) {
    for (const ast::DestructureStmt::Target &t : x->getTargets()) {
      if (!t.isSkip())
        Shares.insert(t.getName());
      if (!t.isSkip() && NotOwned.count(t.getName())) {
        Out.Releases = true;
        store(t.getName());
      }
    }
    expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::IfStmt>(s)) {
    expr(x->getCondition());
    stmt(x->getThenBranch());
    stmt(x->getElseBranch());
  } else if (auto *x = ast::dyn_cast<ast::WhileStmt>(s)) {
    expr(x->getCondition());
    stmt(x->getBody());
  } else if (auto *x = ast::dyn_cast<ast::LockStmt>(s)) {
    expr(x->getCell());
    stmt(x->getBody());
  } else if (auto *x = ast::dyn_cast<ast::ForStmt>(s)) {
    expr(x->getStart());
    expr(x->getEnd());
    expr(x->getStep());
    stmt(x->getBody());
  } else if (auto *x = ast::dyn_cast<ast::MatchStmt>(s)) {
    expr(x->getSubject());
    for (ast::MatchArm *arm : x->getArms()) {
      if (arm->hasBinding())
        Shares.insert(arm->getBinding());
      // A store through the binding replaces the bound value (the arm's
      // copy, of its binding's type), and its write-back replaces whatever
      // the subject's slot holds then, of the subject's type.
      if (arm->hasBinding() && arm->getMode() == ast::ParamMode::Inout) {
        ast::Type *subject = typeOf(x->getSubject());
        std::vector<Place> &places = NotOwned[arm->getBinding()];
        places.push_back({arm->getBindType(), subject, x->getSubject()});
        places.push_back({subject, subject, x->getSubject()});
      }
      stmt(arm->getBody());
    }
  } else if (!ast::isa<ast::BreakStmt>(s) && !ast::isa<ast::ContinueStmt>(s)) {
    unknown();
  }
}

void ModuleLowering::EffectScan::expr(ast::Expr *e) {
  if (!e || Out.Unknown || ast::isa<ast::Identifier>(e) ||
      ast::isa<ast::IntegerLiteral>(e) || ast::isa<ast::FloatLiteral>(e) ||
      ast::isa<ast::BoolLiteral>(e) || ast::isa<ast::CharLiteral>(e) ||
      ast::isa<ast::NoneLiteral>(e) || ast::isa<ast::StringLiteral>(e) ||
      ast::isa<ast::EnumValueExpr>(e) ||
      ast::isa<ast::LambdaExpr>(e)) // a lambda's body runs when it is called
    return;
  if (auto *x = ast::dyn_cast<ast::UnaryExpr>(e)) {
    // A function that waits lets other tasks run: it does what is not
    // known.
    if (x->getOpcode() == ast::UnaryOpcode::Await)
      return unknown();
    return expr(x->getOperand());
  }
  // A `try` leaves with its operand's error as a raise does.
  if (auto *x = ast::dyn_cast<ast::TryExpr>(e))
    return expr(x->getOperand());
  if (auto *x = ast::dyn_cast<ast::BinaryExpr>(e)) {
    expr(x->getLHS());
    expr(x->getRHS());
    // Values that reach objects are compared by the objects' `equals`;
    // `== None` compares a reference with null.
    if (ast::isa<ast::NoneLiteral>(x->getLHS()) ||
        ast::isa<ast::NoneLiteral>(x->getRHS()))
      return;
    ast::Type *lt = typeOf(x->getLHS());
    if (x->getOpcode() == ast::BinaryOpcode::Eq ||
        x->getOpcode() == ast::BinaryOpcode::Ne)
      runs(L.valueMethodEffect(lt, names::kMethodEquals));
    else if (reachesObject(lt))
      unknown();
    return;
  }
  if (auto *x = ast::dyn_cast<ast::TernaryExpr>(e)) {
    expr(x->getCondition());
    expr(x->getTrueExpr());
    expr(x->getFalseExpr());
  } else if (auto *x = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    expr(x->getReceiver());
  } else if (auto *x = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    expr(x->getArray());
    expr(x->getIndex());
  } else if (auto *x = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
    expr(x->getTuple());
  } else if (auto *x = ast::dyn_cast<ast::ArrayLiteralExpr>(e)) {
    exprs(x->getElements());
  } else if (auto *x = ast::dyn_cast<ast::TupleLiteralExpr>(e)) {
    exprs(x->getElements());
  } else if (auto *x = ast::dyn_cast<ast::CallExpr>(e)) {
    call(x);
  } else if (auto *x = ast::dyn_cast<ast::MethodCallExpr>(e)) {
    methodCall(x);
  } else {
    unknown(); // a call through a function value
  }
}

void ModuleLowering::EffectScan::call(ast::CallExpr *ce) {
  // `Str(x)` of a value with a text is `x.toString()`.
  if (ast::MethodCallExpr *show = L.showCallOf(ce))
    return methodCall(show);
  const std::string &name = ce->getCalleeName();
  const std::vector<ast::Expr *> &args = ce->getArguments();
  exprs(args);
  changes(args);
  Out.add(L.handedOver(ce)); // the `__deinit__`s it may run
  // `Str(s)`, a variant made in place or a conversion: the runtime's, given
  // numbers and strings.
  ast::Type *target = nullptr;
  ast::Type *source = nullptr;
  if ((L.IdentityCtors.count(name) && args.size() == 1) || ce->getVariantEnum())
    return;
  if (L.FunctionTable.count(name) || L.conversionTypes(name, target, source)) {
    if (gives(args))
      return unknown();
    // The text of a value with a part that writes its own `toString`
    // (Showable) calls it.
    for (ast::Expr *a : args)
      if (ast::Type *ty = typeOf(a);
          ty && L.callsOwnSlot(ty, names::kMethodToString))
        runs(L.valueMethodEffect(ty, names::kMethodToString));
    return;
  }
  if (ce->calleeIsValue())
    return unknown();
  if (name == names::kMethodSuper) {
    // The superclass's `__init__`, on this object.
    auto it = L.BodyOwners.find(Fn);
    auto *ct = it == L.BodyOwners.end()
                   ? nullptr
                   : ast::dyn_cast<ast::ClassType>(it->second);
    ast::ClassType *super = ct ? ct->getSuperClass() : nullptr;
    if (!super || super->isBuiltin())
      return unknown();
    Effect init = L.effectOf(
        L.bodyOf(super->getName() + names::kNameSep + names::kMethodInit));
    init.Releases = true;
    return runs(init);
  }
  if (const ast::FuncDecl *native = L.localNative(name))
    return runs(L.nativeEffect(*native, args));
  if (!gives(args))
    return;
  if (const ast::FuncDecl *fn = L.bodyOf(name))
    return runs(fn);
  runs(L.calleeEffect(name, args));
}

namespace {

/// Whether a builtin `clone()` of a @p ty held with qualifier @p q runs code
/// of the program's: a class's `clone`, of a unique reference among its
/// parts, or a part's written one.
bool clonesAnObject(ast::Type *ty, const ast::Type *strTy,
                    ast::Qualifier q = {}) {
  if (!ty || ast::isFunctionValue(ty))
    return false;
  // A `Str`'s clone is the runtime's copy; a shared reference is the same
  // object in the clone.
  if (ast::isCountedRef(ast::stripOptional(ty)))
    return q.Form == ast::QualForm::Unique && ast::stripOptional(ty) != strTy;
  if ((ast::isa<ast::StructType>(ty) || ast::isa<ast::EnumType>(ty)) &&
      ty->methods() && ty->methods()->find(names::kMethodClone))
    return true;
  if (auto *st = ast::dyn_cast<ast::StructType>(ty)) {
    for (size_t i = 0; i < st->getNumFields(); ++i)
      if (clonesAnObject(st->getElementType(i), strTy,
                         st->findFieldQualifier(st->getFieldName(i))))
        return true;
    return false;
  }
  if (auto *et = ast::dyn_cast<ast::EnumType>(ty)) {
    for (size_t i = 0; i < et->getNumVariants(); ++i)
      if (ast::StructType *payload = et->getPayload(i);
          payload && clonesAnObject(payload, strTy))
        return true;
    return false;
  }
  // A result's value is held as the result is; an error is unique.
  auto anyOf = [&](const std::vector<ast::Type *> &parts) {
    return std::any_of(parts.begin(), parts.end(),
                       [&](ast::Type *p) { return clonesAnObject(p, strTy); });
  };
  if (auto *ft = ast::dyn_cast<ast::FallibleType>(ty))
    return clonesAnObject(ft->getSuccessType(), strTy, q) ||
           anyOf(ft->getErrorTypes());
  if (auto *set = ast::dyn_cast<ast::ErrorSetType>(ty))
    return anyOf(set->getMembers());
  if (auto *tt = ast::dyn_cast<ast::TupleType>(ty)) {
    for (size_t i = 0; i < tt->getArity(); ++i)
      if (clonesAnObject(tt->getElementType(i), strTy, tt->getElemQual(i)))
        return true;
    return false;
  }
  if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(ty))
    return clonesAnObject(ft->getElementType(), strTy, ft->getElemQual());
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return clonesAnObject(ot->getInnerType(), strTy, q);
  // A number, a bool, a char: a copy.
  return false;
}

} // namespace

void ModuleLowering::EffectScan::methodCall(ast::MethodCallExpr *mc) {
  ast::Expr *recv = mc->getReceiver();
  const std::string &name = mc->getMethodName();
  expr(recv);
  exprs(mc->getArguments());
  changes(mc->getArguments());
  Out.add(L.handedOver(mc)); // the `__deinit__`s it may run
  // `s.concat(t)`, the one method of Str that changes its string in place,
  // of a string the function does not hold alone.
  if (name == names::kMethodConcat && typeOf(recv) == L.ASTCtx.getStrTy() &&
      !ownString(recv))
    Out.ChangesStrings = true;
  // A struct's method that may change `self` changes the receiver.
  if (recv->isChangedByCall() && !ownPlace(recv)) {
    Out.Stores = true;
    storesInto(recv);
  }
  if (mc->isFieldCall()) // a function value in a field
    return unknown();
  ast::Type *rt = typeOf(recv);
  // The builtin `clone()` of a value: a copy, retaining what it shares and
  // letting go of nothing, unless a unique object's clone (its class's) or
  // a part's written one runs, which may do anything.
  if (name == names::kMethodClone && L.isBuiltinClone(mc)) {
    ast::Qualifier held;
    if (mc->cloneInForm()) // a reference held so is the same object
      held.Form = ast::QualForm::Shared;
    if (clonesAnObject(rt, L.ASTCtx.getStrTy(), held))
      unknown();
    return;
  }
  if (ast::dyn_cast<ast::SliceType>(rt) ||
      ast::dyn_cast<ast::FixedArrayType>(rt))
    return; // `len()`
  if (auto *st = ast::dyn_cast<ast::StructType>(rt);
      st && (name != names::kMethodToString ||
             L.ownSlotMethod(st, names::kMethodToString)))
    return runs(L.bodyOf(st->getName() + names::kNameSep + name));
  // An enum's method (#578): the one its `impl` block gave it.
  if (auto *et = ast::dyn_cast<ast::EnumType>(rt); et && et->findMethod(name))
    return runs(L.bodyOf(et->getName() + names::kNameSep + name));
  // The builtin text, hash or equality of a value (which calls its objects'
  // methods), or a Str's method (the runtime's).
  auto *ct = ast::dyn_cast<ast::ClassType>(rt);
  if (!ct || !reachesObject(ct)) {
    if (name == names::kMethodToString || name == names::kMethodEquals)
      runs(L.valueMethodEffect(rt, name));
    else if (reachesObject(rt))
      unknown();
    return;
  }
  // A class's method: an `impl` one is the one the call runs.
  const ast::MethodDecl *md = ct->findMethod(name);
  if (md && md->isImpl()) {
    ast::ClassType *owner = ct->implOwner(name);
    return runs(owner ? L.bodyOf(owner->getName() + names::kNameSep + name)
                      : nullptr);
  }
  runs(L.methodEffect(ct, name));
}

const ast::FuncDecl *ModuleLowering::bodyOf(const std::string &name) const {
  auto it = Bodies.find(name);
  return it == Bodies.end() ? nullptr : it->second;
}

// An instantiation an import exports (the `List<Str>` of `collections::
// split`) is that module's copy, which the program links, compiled there.
// Its methods are its template's bodies with its type arguments, and Sema
// checked a copy of each from the template (docs/design/pkm.md §4.8): what
// a call of one does is read from them, as from this module's own copies,
// which are the same code.  A program that instantiates the template itself
// reads its own copy instead.
void ModuleLowering::readImportedCopies() {
  auto read = [&](const ast::FuncDecl *fn, const std::string &type,
                  ast::Type *owner) {
    Bodies[type + names::kNameSep + fn->getName()] = fn;
    BodyOwners[fn] = owner;
  };
  for (const ast::StructDecl *sd : SemaCtx.ImportedInstanceStructs) {
    ast::StructType *st = ASTCtx.lookupStructType(sd->getName());
    for (const ast::FuncDecl *fn : sd->getMethods())
      if (st->findMethod(fn->getName()))
        read(fn, sd->getName(), st);
    ImportedCopies.insert(sd->getName());
  }
  for (const ast::ClassDecl *cd : SemaCtx.ImportedInstanceClasses) {
    ast::ClassType *ct = ASTCtx.lookupClassType(cd->getName());
    for (const ast::FuncDecl *fn : cd->getMethods())
      if (fn->getName() != names::kMethodDestroy &&
          ct->findMethod(fn->getName()))
        read(fn, cd->getName(), ct);
    ImportedCopies.insert(cd->getName());
  }
  // The instantiations of generic methods on another module's type (#353)
  // are this module's bodies; the type's other methods are not here.
  for (const ast::StructDecl *sd : SemaCtx.ForeignMethodStructs)
    if (ast::StructType *st = ASTCtx.lookupStructType(sd->getName()))
      for (const ast::FuncDecl *fn : sd->getMethods())
        read(fn, sd->getName(), st);
  for (const ast::ClassDecl *cd : SemaCtx.ForeignMethodClasses)
    if (ast::ClassType *ct = ASTCtx.lookupClassType(cd->getName()))
      for (const ast::FuncDecl *fn : cd->getMethods())
        read(fn, cd->getName(), ct);
  for (const ast::EnumDecl *ed : SemaCtx.ForeignMethodEnums)
    if (ast::EnumType *et = ASTCtx.lookupEnumType(ed->getName()))
      for (const ast::FuncDecl *fn : ed->getMethods())
        read(fn, ed->getName(), et);
}

const ModuleLowering::Effect &
ModuleLowering::effectOf(const ast::FuncDecl *fn) {
  static const Effect kUnknown = Effect::unknown();
  if (!fn || !fn->getBody())
    return kUnknown;
  if (auto it = Effects.find(fn); it != Effects.end())
    return it->second;
  Effects[fn] = Effect::unknown(); // while it is read: a call of it from
                                   // another one
  EffectScan scan{*this, fn, {}, {}, {}, {}};
  auto owner = BodyOwners.find(fn);
  auto *st = owner == BodyOwners.end()
                 ? nullptr
                 : ast::dyn_cast<ast::StructType>(owner->second);
  scan.NotOwned[names::kSelf].push_back({st, st, nullptr});
  for (const ast::Param &p : fn->getParams()) {
    if (p.Mode == ast::ParamMode::Inout)
      scan.NotOwned[p.getName()].push_back({p.ParamType, p.ParamType, nullptr});
    if (p.Mode != ast::ParamMode::Value || p.Qual.Form == ast::QualForm::Shared)
      scan.Shares.insert(p.getName());
    else
      scan.Owns.insert(p.getName());
  }
  scan.stmt(fn->getBody());
  Effect &effect = Effects[fn];
  effect = std::move(scan.Out);
  return effect;
}

// Whether a call given @p args may change what one of them names: it is
// given to an `edit` parameter.
static bool changesAnArgument(const std::vector<ast::Expr *> &args) {
  return std::any_of(args.begin(), args.end(),
                     [](const ast::Expr *a) { return a->isChangedByCall(); });
}

ModuleLowering::Effect
ModuleLowering::calleeEffect(const std::string &name,
                             const std::vector<ast::Expr *> &args) {
  if (const ast::FuncDecl *fn = bodyOf(name))
    return effectOf(fn);
  if (std::optional<Effect> ctor = constructorEffect(name))
    return *ctor;
  // Another module's native function: its interface says so, and its body
  // only hands what it is given to C, which keeps nothing and changes only
  // what it is given to change (docs/language/03-functions.md, "Native
  // Functions").
  if (SemaCtx.ImportedNatives.contains(name))
    return changesAnArgument(args) ? Effect::unknown() : Effect();
  return Effect::unknown();
}

ModuleLowering::Effect ModuleLowering::callEffect(ast::Expr *call) {
  // As BorrowedReads reads the call (callExpr, methodCall).
  if (auto *ce = ast::dyn_cast<ast::CallExpr>(call)) {
    if (ast::MethodCallExpr *show = showCallOf(ce))
      return callEffect(show);
    const std::string &name = ce->getCalleeName();
    const std::vector<ast::Expr *> &args = ce->getArguments();
    if (IdentityCtors.count(name) && args.size() == 1)
      return Effect();
    ast::Type *target = nullptr;
    ast::Type *source = nullptr;
    if (ce->getVariantEnum() || FunctionTable.count(name) ||
        conversionTypes(name, target, source)) {
      Effect e;
      for (ast::Expr *a : args)
        if (ast::Type *ty = a->getResolvedType();
            ty && FunctionTable.count(name) &&
            callsOwnSlot(ty, names::kMethodToString))
          e.add(valueMethodEffect(ty, names::kMethodToString));
      return e;
    }
    if (ce->calleeIsValue() || name == names::kMethodSuper)
      return Effect::unknown();
    if (const ast::FuncDecl *native = localNative(name))
      return nativeEffect(*native, args);
    return calleeEffect(name, args);
  }
  auto *mc = ast::dyn_cast<ast::MethodCallExpr>(call);
  if (!mc || mc->isFieldCall())
    return Effect::unknown();
  const std::string &name = mc->getMethodName();
  ast::Expr *recv = mc->getReceiver();
  ast::Type *rt = recv->getResolvedType();
  if (!rt)
    return Effect::unknown();
  ast::BuiltinType::Kind parsed = ast::BuiltinType::Void;
  if (ast::dyn_cast<ast::SliceType>(rt) ||
      ast::dyn_cast<ast::FixedArrayType>(rt) ||
      (name == names::kMethodHash &&
       (ast::isa<ast::BuiltinType>(rt) || !reachesObject(rt))) ||
      (rt == ASTCtx.getStrTy() && ast::strParseKind(name, parsed)) ||
      (builtinKind(rt) == ast::BuiltinType::U64 &&
       name == names::kMethodToInt) ||
      isBufferReadInPlace(mc))
    return Effect();
  if (ast::StructType *st = getExprStructType(recv);
      st && (name != names::kMethodToString ||
             ownSlotMethod(st, names::kMethodToString)))
    return effectOf(bodyOf(st->getName() + names::kNameSep + name));
  if (auto *et = ast::dyn_cast<ast::EnumType>(rt); et && et->findMethod(name))
    return effectOf(bodyOf(et->getName() + names::kNameSep + name));
  if (name == names::kMethodToString &&
      (ast::isa<ast::OptionalType>(rt) || ast::isa<ast::TupleType>(rt) ||
       ast::isa<ast::EnumType>(rt) || ast::isa<ast::BuiltinType>(rt) ||
       ast::isa<ast::StructType>(rt)))
    return valueMethodEffect(rt, names::kMethodToString);
  if (auto *ct = ast::dyn_cast<ast::ClassType>(rt))
    return methodEffect(ct, name);
  return Effect::unknown();
}

std::optional<ModuleLowering::Effect>
ModuleLowering::constructorEffect(const std::string &name) {
  ast::StructType *st = ASTCtx.lookupStructType(name);
  if (!st && !ASTCtx.lookupClassType(name))
    return std::nullopt;
  // A new object, or the caller's storage zeroed: the stores of its
  // `__init__` into it let go of what the `__init__` puts there before
  // (and of nothing else in the slots they fill first); a struct's default
  // constructor only fills them.
  Effect e;
  if (const ast::FuncDecl *init =
          bodyOf(name + names::kNameSep + names::kMethodInit))
    e = effectOf(init);
  else if (!st || st->getInitMethod())
    return Effect::unknown(); // compiled in another module
  e.Releases = true;
  return e;
}

bool ModuleLowering::isExactClass(const ast::ClassType *ct) {
  return (ct->isBuiltin() && ct->getName() == names::kString) || ct->isFinal();
}

// The main module of a program is imported by no module (an import of it
// would close a cycle, which Sema rejects), and no other module's template
// can name its classes: every class derived from one of them is a class it
// defines, a declaration of its own or an instantiation of a template, its
// own or another module's (whose superclass is never a type parameter).
bool ModuleLowering::isClosedClass(const ast::ClassType *ct) const {
  return Canonical.empty() && PL.MainWorld == World::Closed &&
         OwnTypes.count(ct->getName());
}

void ModuleLowering::indexSubclasses(
    const std::vector<ast::ClassDecl *> &classes) {
  if (!Canonical.empty() || PL.MainWorld != World::Closed)
    return;
  for (const ast::ClassDecl *cls : classes) {
    ast::ClassType *ct = ASTCtx.lookupClassType(cls->getName());
    for (ast::ClassType *c = ct ? ct->getSuperClass() : nullptr; c;
         c = c->getSuperClass())
      Subclasses[c].push_back(ct);
  }
}

ast::Type *ModuleLowering::slotType(ast::Type *ty) {
  ty = canonicalizeDeclType(ty);
  if (auto *ot = ast::dyn_cast<ast::OptionalType>(ty))
    return canonicalizeDeclType(ot->getInnerType());
  return ty;
}

const ModuleLowering::Effect &ModuleLowering::dropEffect(ast::Type *ty) {
  if (auto it = DropEffects.find(ty); it != DropEffects.end())
    return it->second;
  // While it is worked out, anything: a `__deinit__` it runs may let go of
  // a value of the type again.
  DropEffects[ty] = Effect::unknown();
  Effect e;
  // What a dying value's `__deinit__` does is the drop's to do (#378): the
  // program's code, which may store and let go as any call may.
  auto runs = [&](const std::string &owner) {
    e.add(effectOf(bodyOf(owner + names::kNameSep + names::kMethodDeinit)));
  };
  std::unordered_set<const ast::Type *> seen;
  std::vector<ast::Type *> work = {ty};
  while (!work.empty() && !e.Unknown) {
    ast::Type *t = slotType(work.back());
    work.pop_back();
    if (!t) {
      e = Effect::unknown();
      break;
    }
    if (!seen.insert(t).second)
      continue;
    if (ast::isa<ast::BuiltinType>(t)) {
      continue; // a number holds nothing
    } else if (auto *et = ast::dyn_cast<ast::EnumType>(t)) {
      for (size_t i = 0; i < et->getNumVariants(); ++i)
        if (ast::StructType *p = et->getPayload(i))
          work.push_back(p);
    } else if (auto *st = ast::dyn_cast<ast::StructType>(t)) {
      if (st->getDeinitMethod())
        runs(st->getName());
      for (size_t i = 0; i < st->getNumFields(); ++i) {
        ast::Type *elem = bufferElementOf(st, st->getFieldName(i));
        if (elem)
          e.Types.insert(slotType(st->getElementType(i)));
        work.push_back(elem ? elem : st->getElementType(i));
      }
    } else if (auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
      work.insert(work.end(), tt->getElementTypes().begin(),
                  tt->getElementTypes().end());
    } else if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(t)) {
      work.push_back(ft->getElementType());
    } else if (auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
      // A result holds its success or one of its errors.
      work.push_back(rt->getSuccessType());
      work.insert(work.end(), rt->getErrorTypes().begin(),
                  rt->getErrorTypes().end());
    } else if (auto *set = ast::dyn_cast<ast::ErrorSetType>(t)) {
      work.insert(work.end(), set->getMembers().begin(),
                  set->getMembers().end());
    } else if (auto *ct = ast::dyn_cast<ast::ClassType>(t);
               ct && (isExactClass(ct) || isClosedClass(ct))) {
      // An object that dies runs the `__deinit__`s its class and its
      // superclasses declare, then lets go of what its fields hold (the
      // object a weak one names stays); its destructor runs no other code.
      // One of a closed class may be of a class derived from it.
      e.Types.insert(ct);
      std::vector<ast::ClassType *> classes = {ct};
      if (auto sub = Subclasses.find(ct); sub != Subclasses.end())
        classes.insert(classes.end(), sub->second.begin(), sub->second.end());
      for (ast::ClassType *k : classes)
        for (ast::ClassType *c = k; c && !c->isBuiltin();
             c = c->getSuperClass()) {
          if (c->getDeinitMethod())
            runs(c->getName());
          for (const auto &[name, fieldTy] : c->getFields())
            if (!c->isWeakField(name))
              work.push_back(fieldTy);
        }
    } else {
      // An object of a class a subclass of which may hold anything, a
      // function value's closure, or a type not known here.
      e = Effect::unknown();
    }
  }
  e.Releases = e.Releases || e.Unknown || !e.Types.empty();
  return DropEffects[ty] = std::move(e);
}

// The values that may die in a call, or where its result is let go of, are
// the ones it is handed for good (a `move` among its arguments) and the one
// it hands back.  Their `__deinit__`s are the program's code, given what the
// values reach: nothing of the caller's when the call was given nothing that
// reaches an object.  (A value a call is only lent stays its caller's, and
// one the callee makes and lets go of is in the callee's own effect.)
ModuleLowering::Effect ModuleLowering::handedOver(const ast::Expr *by) {
  Effect e;
  const std::vector<ast::Expr *> *args = nullptr;
  bool makes = false;
  bool given = false;
  if (const auto *ce = by ? ast::dyn_cast<ast::CallExpr>(by) : nullptr) {
    args = &ce->getArguments();
    makes = ASTCtx.lookupClassType(ce->getCalleeName()) != nullptr ||
            ASTCtx.lookupStructType(ce->getCalleeName()) != nullptr;
  } else if (const auto *mc =
                 by ? ast::dyn_cast<ast::MethodCallExpr>(by) : nullptr) {
    args = &mc->getArguments();
    // (A receiver that reaches an object is the call's to reach it through.)
    given = reachesObject(mc->getReceiver()->getResolvedType());
  } else {
    return e;
  }
  for (const ast::Expr *a : *args) {
    given = given || reachesObject(a->getResolvedType());
    if (const auto *u = ast::dyn_cast<ast::UnaryExpr>(a);
        u && u->getOpcode() == ast::UnaryOpcode::Move)
      e.add(deinitEffect(u->getOperand()->getResolvedType(), /*exact=*/false));
  }
  ast::Type *result = const_cast<ast::Expr *>(by)->getResolvedType();
  if (given && result && !by->isInoutResult())
    e.add(deinitEffect(result, makes));
  return e;
}

const ModuleLowering::Effect &ModuleLowering::deinitEffect(ast::Type *ty,
                                                           bool exact) {
  const std::pair<const ast::Type *, bool> key{ty, exact};
  if (auto it = DeinitEffects.find(key); it != DeinitEffects.end())
    return it->second;
  // While it is worked out, anything: a `__deinit__` it runs may let go of
  // a value of the type again.
  DeinitEffects[key] = Effect::unknown();
  Effect e;
  auto runs = [&](const std::string &owner) {
    e.add(effectOf(bodyOf(owner + names::kNameSep + names::kMethodDeinit)));
  };
  std::set<std::pair<const ast::Type *, bool>> seen;
  std::vector<std::pair<ast::Type *, bool>> work = {{ty, exact}};
  while (!work.empty() && !e.Unknown) {
    auto [part, known] = work.back();
    work.pop_back();
    ast::Type *t = slotType(part);
    if (!t) {
      e = Effect::unknown();
      break;
    }
    if (!seen.insert({t, known}).second || ast::isa<ast::BuiltinType>(t))
      continue;
    if (auto *et = ast::dyn_cast<ast::EnumType>(t)) {
      for (size_t i = 0; i < et->getNumVariants(); ++i)
        if (ast::StructType *p = et->getPayload(i))
          work.push_back({p, false});
    } else if (auto *st = ast::dyn_cast<ast::StructType>(t)) {
      if (st->getDeinitMethod())
        runs(st->getName());
      for (size_t i = 0; i < st->getNumFields(); ++i) {
        ast::Type *elem = bufferElementOf(st, st->getFieldName(i));
        work.push_back({elem ? elem : st->getElementType(i), false});
      }
    } else if (auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
      for (ast::Type *elem : tt->getElementTypes())
        work.push_back({elem, false});
    } else if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(t)) {
      work.push_back({ft->getElementType(), false});
    } else if (auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
      // A result holds its success or one of its errors, of a class derived
      // from the one it names, perhaps.
      work.push_back({rt->getSuccessType(), false});
      for (ast::Type *error : rt->getErrorTypes())
        work.push_back({error, false});
    } else if (auto *set = ast::dyn_cast<ast::ErrorSetType>(t)) {
      for (ast::Type *member : set->getMembers())
        work.push_back({member, false});
    } else if (auto *ct = ast::dyn_cast<ast::ClassType>(t)) {
      if (ct->isBuiltin() && ct->getName() == names::kString)
        continue;
      known = known || isExactClass(ct);
      if (!known && !isClosedClass(ct)) {
        // A class derived from it elsewhere may declare one.
        e = Effect::unknown();
        break;
      }
      std::vector<ast::ClassType *> classes = {ct};
      if (!known)
        if (auto sub = Subclasses.find(ct); sub != Subclasses.end())
          classes.insert(classes.end(), sub->second.begin(), sub->second.end());
      for (ast::ClassType *k : classes)
        for (ast::ClassType *c = k; c && !c->isBuiltin();
             c = c->getSuperClass()) {
          if (c->getDeinitMethod())
            runs(c->getName());
          // What it holds may die with it (the object a weak field names
          // stays).
          for (const auto &[name, fieldTy] : c->getFields())
            if (!c->isWeakField(name))
              work.push_back({fieldTy, false});
        }
    } else {
      // A function value's closure, or a type not known here.
      e = Effect::unknown();
    }
  }
  return DeinitEffects[key] = std::move(e);
}

bool ModuleLowering::mayRunDeinit(ast::Type *ty) {
  if (auto it = MayRunDeinit.find(ty); it != MayRunDeinit.end())
    return it->second;
  // deinitEffect's walk, for an object of any class derived from the one a
  // slot names, stopped at the first `__deinit__` it finds.
  bool runs = false;
  std::unordered_set<const ast::Type *> seen;
  std::vector<ast::Type *> work = {ty};
  while (!work.empty() && !runs) {
    ast::Type *t = slotType(work.back());
    work.pop_back();
    if (!t) {
      runs = true;
      break;
    }
    if (!seen.insert(t).second || ast::isa<ast::BuiltinType>(t))
      continue;
    if (auto *et = ast::dyn_cast<ast::EnumType>(t)) {
      for (size_t i = 0; i < et->getNumVariants(); ++i)
        if (ast::StructType *p = et->getPayload(i))
          work.push_back(p);
    } else if (auto *st = ast::dyn_cast<ast::StructType>(t)) {
      runs = st->getDeinitMethod() != nullptr;
      for (size_t i = 0; i < st->getNumFields(); ++i) {
        ast::Type *elem = bufferElementOf(st, st->getFieldName(i));
        work.push_back(elem ? elem : st->getElementType(i));
      }
    } else if (auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
      work.insert(work.end(), tt->getElementTypes().begin(),
                  tt->getElementTypes().end());
    } else if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(t)) {
      work.push_back(ft->getElementType());
    } else if (auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
      // A result holds its success or one of its errors.
      work.push_back(rt->getSuccessType());
      work.insert(work.end(), rt->getErrorTypes().begin(),
                  rt->getErrorTypes().end());
    } else if (auto *set = ast::dyn_cast<ast::ErrorSetType>(t)) {
      // A set value holds one of its members.
      work.insert(work.end(), set->getMembers().begin(),
                  set->getMembers().end());
    } else if (auto *ct = ast::dyn_cast<ast::ClassType>(t)) {
      if (ct->isBuiltin() && ct->getName() == names::kString)
        continue;
      if (!isExactClass(ct) && !isClosedClass(ct)) {
        runs = true; // a class derived from it elsewhere may declare one
        break;
      }
      std::vector<ast::ClassType *> classes = {ct};
      if (auto sub = Subclasses.find(ct); sub != Subclasses.end())
        classes.insert(classes.end(), sub->second.begin(), sub->second.end());
      for (ast::ClassType *k : classes)
        for (ast::ClassType *c = k; c && !c->isBuiltin();
             c = c->getSuperClass()) {
          runs = runs || c->getDeinitMethod() != nullptr;
          // What it holds may die with it (the object a weak field names
          // stays).
          for (const auto &[name, fieldTy] : c->getFields())
            if (!c->isWeakField(name))
              work.push_back(fieldTy);
        }
    } else {
      // A function value's closure, or a type not known here.
      runs = true;
    }
  }
  return MayRunDeinit[ty] = runs;
}

ModuleLowering::Effect ModuleLowering::methodEffect(ast::ClassType *ct,
                                                    const std::string &name) {
  const ast::MethodDecl *md = ct->findMethod(name);
  if (md && md->isImpl()) {
    ast::ClassType *owner = ct->implOwner(name);
    return effectOf(owner ? bodyOf(owner->getName() + names::kNameSep + name)
                          : nullptr);
  }
  // A virtual method: the one its vtable names, the closest class's from it
  // up that defines it, for an exact class; for a closed class, that one or
  // an override of a class derived from it, as an object of one has that
  // class's vtable (or, while a superclass's `__init__` runs, the
  // superclass's, through a reference of the superclass's type only).  A
  // pure one's trap stops the program.
  Effect e = Effect::unknown();
  if (!isExactClass(ct) && !isClosedClass(ct))
    return e;
  auto implementation = [&](ast::ClassType *c, const ast::FuncDecl *fn) {
    const ast::MethodDecl *m = c->findMethod(name);
    return m && m->isPure() ? Effect() : effectOf(fn);
  };
  for (ast::ClassType *c = ct; c; c = c->getSuperClass()) {
    if (c->isBuiltin()) {
      e = Effect(); // `Obj`'s or `Str`'s: the runtime's, which runs no code
      break;
    }
    if (const ast::FuncDecl *fn =
            bodyOf(c->getName() + names::kNameSep + name)) {
      e = implementation(c, fn);
      break;
    }
    if (!OwnTypes.count(c->getName()) && !ImportedCopies.count(c->getName()))
      break; // another module's class, compiled there
  }
  if (auto sub = Subclasses.find(ct); sub != Subclasses.end())
    for (ast::ClassType *c : sub->second)
      if (const ast::FuncDecl *fn =
              bodyOf(c->getName() + names::kNameSep + name))
        e.add(implementation(c, fn));
  e.Releases = true;
  return e;
}

ModuleLowering::Effect
ModuleLowering::valueMethodEffect(ast::Type *ty, const std::string &method) {
  Effect e;
  std::vector<ast::Type *> work = {ty};
  while (!work.empty() && !e.Unknown) {
    ast::Type *t = slotType(work.back());
    work.pop_back();
    if (t && ast::isa<ast::BuiltinType>(t))
      continue;
    // A struct's or an enum's own `equals` or `toString` (Equatable,
    // Showable): the method, which the runtime calls for it.
    if (t && ownSlotMethod(t, method)) {
      const ast::FuncDecl *fn =
          bodyOf(valueTypeName(t) + names::kNameSep + method);
      e.add(fn ? effectOf(fn) : Effect::unknown());
      continue;
    }
    if (auto *et = ast::dyn_cast<ast::EnumType>(t)) {
      for (size_t i = 0; i < et->getNumVariants(); ++i)
        if (ast::StructType *p = et->getPayload(i))
          work.push_back(p);
    } else if (auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
      // A struct too: the runtime compares and prints the fields.
      work.insert(work.end(), tt->getElementTypes().begin(),
                  tt->getElementTypes().end());
    } else if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(t)) {
      work.push_back(ft->getElementType());
    } else if (auto *ct = ast::dyn_cast<ast::ClassType>(t)) {
      e.add(methodEffect(ct, method));
    } else {
      e = Effect::unknown(); // a function value, or a type not known
    }
  }
  e.Releases = e.Unknown || reachesObject(ty);
  return e;
}

bool ModuleLowering::callsOwnSlot(ast::Type *ty, const std::string &method) {
  std::vector<ast::Type *> work = {ty};
  std::unordered_set<const ast::Type *> seen;
  while (!work.empty()) {
    ast::Type *t = slotType(work.back());
    work.pop_back();
    if (!t || !seen.insert(t).second)
      continue;
    if (ownSlotMethod(t, method))
      return true;
    if (auto *et = ast::dyn_cast<ast::EnumType>(t)) {
      for (size_t i = 0; i < et->getNumVariants(); ++i)
        if (ast::StructType *p = et->getPayload(i))
          work.push_back(p);
    } else if (auto *tt = ast::dyn_cast<ast::TupleType>(t)) {
      work.insert(work.end(), tt->getElementTypes().begin(),
                  tt->getElementTypes().end());
    } else if (auto *ft = ast::dyn_cast<ast::FixedArrayType>(t)) {
      work.push_back(ft->getElementType());
    } else if (auto *rt = ast::dyn_cast<ast::FallibleType>(t)) {
      work.push_back(rt->getSuccessType());
      work.insert(work.end(), rt->getErrorTypes().begin(),
                  rt->getErrorTypes().end());
    } else if (auto *set = ast::dyn_cast<ast::ErrorSetType>(t)) {
      work.insert(work.end(), set->getMembers().begin(),
                  set->getMembers().end());
    }
  }
  return false;
}

ModuleLowering::Effect
ModuleLowering::nativeEffect(const ast::FuncDecl &native,
                             const std::vector<ast::Expr *> &args) {
  const bool inout = changesAnArgument(args);
  for (const names::BufferFunction &f : names::kPaykanBufferFunctions) {
    if (native.getNativeSymbol() != f.Symbol)
      continue;
    Effect e;
    if (f.Drops) {
      // It drops values of the type its buffer holds, which memory's
      // Buffer<T> makes with the T it passes.
      if (native.getTypeArgs().empty())
        return Effect::unknown();
      e = dropEffect(native.getTypeArgs().front());
    }
    e.Releases = inout;
    return e;
  }
  // Any other changes what it is given to change, and nothing else
  // (docs/language/03-functions.md, "Native functions").
  return inout ? Effect::unknown() : Effect();
}

// What a buffer's field may hold is derived from the code that may store
// into it: the struct's own, as the field is private to it.  A store is an
// assignment (any other way to change a field names it, which is a use
// that is not an argument of a Buffer function), so every object it holds
// is a buffer of the type each store makes it with.
struct ModuleLowering::BufferUses {
  ModuleLowering &L;
  const ast::Type *Struct;
  const std::string &Field;
  /// The type of what the buffers stored hold, once one is seen.
  ast::Type *Elem;
  /// No other use of the field is seen.
  bool Ok;

  bool isField(const ast::Expr *e) const {
    const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(e);
    return ma && ma->getFieldName() == Field && of(ma->getReceiver());
  }
  /// Whether @p recv is a value of the struct.
  bool of(const ast::Expr *recv) const {
    ast::Type *ty = recv->getResolvedType();
    return ty && L.slotType(ty) == Struct;
  }
  void stmt(ast::Stmt *s);
  void expr(ast::Expr *e);
  /// @p value is stored to the field: it must be `_new<T>(n)`, a new
  /// buffer of T's.
  void storeBuffer(ast::Expr *value);
};

ast::Type *ModuleLowering::bufferElementOf(ast::StructType *st,
                                           const std::string &field) {
  const std::string key = st->getName() + names::kNameSep + field;
  if (auto it = BufferElements.find(key); it != BufferElements.end())
    return it->second;
  BufferElements[key] = nullptr;
  if (!names::isTypePrivateName(field) || !st->getInitMethod() ||
      slotType(st->findField(field)) != slotType(ASTCtx.getObjTy()))
    return nullptr;
  // A generic method of the struct (#353) is code of the struct that
  // another module may be the one to make: its stores are not all here,
  // unless this is a program's main module, which makes its own.
  if (!(Canonical.empty() && PL.MainWorld == World::Closed) &&
      SemaCtx.GenericMemberTypes.count(st->getName()))
    return nullptr;
  // Every method of the struct is lowered here, so every store to the
  // field that code can make is among the bodies this module has.
  std::vector<ast::MethodDecl *> methods = st->getImplMethods();
  methods.push_back(st->getInitMethod());
  for (const ast::MethodDecl *md : methods)
    if (!bodyOf(st->getName() + names::kNameSep + md->getName()))
      return nullptr;
  BufferUses uses{*this, st, field, nullptr, true};
  for (const auto &[name, fn] : Bodies)
    uses.stmt(fn->getBody());
  return BufferElements[key] = uses.Ok ? uses.Elem : nullptr;
}

void ModuleLowering::BufferUses::stmt(ast::Stmt *s) {
  if (!s || !Ok)
    return;
  if (auto *x = ast::dyn_cast<ast::CompoundStmt>(s)) {
    for (ast::Stmt *t : x->getStatements())
      stmt(t);
  } else if (auto *x = ast::dyn_cast<ast::ReturnStmt>(s)) {
    expr(x->getReturnValue());
  } else if (auto *x = ast::dyn_cast<ast::RaiseStmt>(s)) {
    expr(x->getError());
  } else if (auto *x = ast::dyn_cast<ast::ExprStmt>(s)) {
    expr(x->getExpr());
  } else if (auto *x = ast::dyn_cast<ast::DeclStmt>(s)) {
    auto *vd = ast::dyn_cast<ast::VarDecl>(x->getDecl());
    Ok = vd != nullptr;
    if (vd)
      expr(vd->getInitExpr());
  } else if (auto *x = ast::dyn_cast<ast::AssignStmt>(s)) {
    expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::MemberAssignStmt>(s)) {
    expr(x->getReceiver());
    if (x->getFieldName() == Field && of(x->getReceiver()))
      storeBuffer(x->getValue());
    else
      expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::SubscriptAssignStmt>(s)) {
    expr(x->getArray());
    expr(x->getIndex());
    expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::DestructureStmt>(s)) {
    expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::IfStmt>(s)) {
    expr(x->getCondition());
    stmt(x->getThenBranch());
    stmt(x->getElseBranch());
  } else if (auto *x = ast::dyn_cast<ast::WhileStmt>(s)) {
    expr(x->getCondition());
    stmt(x->getBody());
  } else if (auto *x = ast::dyn_cast<ast::LockStmt>(s)) {
    expr(x->getCell());
    stmt(x->getBody());
  } else if (auto *x = ast::dyn_cast<ast::ForStmt>(s)) {
    expr(x->getStart());
    expr(x->getEnd());
    expr(x->getStep());
    stmt(x->getBody());
  } else if (auto *x = ast::dyn_cast<ast::MatchStmt>(s)) {
    expr(x->getSubject());
    for (ast::MatchArm *arm : x->getArms())
      stmt(arm->getBody());
  } else if (!ast::isa<ast::BreakStmt>(s) && !ast::isa<ast::ContinueStmt>(s)) {
    Ok = false;
  }
}

void ModuleLowering::BufferUses::storeBuffer(ast::Expr *value) {
  auto *ce = ast::dyn_cast<ast::CallExpr>(value);
  const ast::FuncDecl *native =
      ce ? L.localNative(ce->getCalleeName()) : nullptr;
  if (!native || native->getNativeSymbol() != names::kPaykanBufferNew ||
      native->getTypeArgs().empty()) {
    Ok = false;
    return;
  }
  ast::Type *elem = L.slotType(native->getTypeArgs().front());
  Ok = !Elem || Elem == elem;
  Elem = elem;
  for (ast::Expr *a : ce->getArguments())
    expr(a);
}

void ModuleLowering::BufferUses::expr(ast::Expr *e) {
  if (!e || !Ok)
    return;
  if (isField(e)) {
    Ok = false; // used otherwise than by a Buffer function
    return;
  }
  if (auto *x = ast::dyn_cast<ast::CallExpr>(e)) {
    const ast::FuncDecl *native = L.localNative(x->getCalleeName());
    const bool buffer =
        native && std::any_of(std::begin(names::kPaykanBufferFunctions),
                              std::end(names::kPaykanBufferFunctions),
                              [&](const names::BufferFunction &f) {
                                return native->getNativeSymbol() == f.Symbol;
                              });
    for (ast::Expr *a : x->getArguments()) {
      if (buffer && isField(a))
        expr(ast::cast<ast::MemberAccessExpr>(a)->getReceiver());
      else
        expr(a);
    }
  } else if (auto *x = ast::dyn_cast<ast::MethodCallExpr>(e)) {
    expr(x->getReceiver());
    for (ast::Expr *a : x->getArguments())
      expr(a);
  } else if (auto *x = ast::dyn_cast<ast::CallValueExpr>(e)) {
    expr(x->getCallee());
    for (ast::Expr *a : x->getArguments())
      expr(a);
  } else if (auto *x = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    expr(x->getReceiver());
  } else if (auto *x = ast::dyn_cast<ast::UnaryExpr>(e)) {
    expr(x->getOperand());
  } else if (auto *x = ast::dyn_cast<ast::TryExpr>(e)) {
    expr(x->getOperand());
  } else if (auto *x = ast::dyn_cast<ast::BinaryExpr>(e)) {
    expr(x->getLHS());
    expr(x->getRHS());
  } else if (auto *x = ast::dyn_cast<ast::TernaryExpr>(e)) {
    expr(x->getCondition());
    expr(x->getTrueExpr());
    expr(x->getFalseExpr());
  } else if (auto *x = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    expr(x->getArray());
    expr(x->getIndex());
  } else if (auto *x = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
    expr(x->getTuple());
  } else if (auto *x = ast::dyn_cast<ast::ArrayLiteralExpr>(e)) {
    for (ast::Expr *el : x->getElements())
      expr(el);
  } else if (auto *x = ast::dyn_cast<ast::TupleLiteralExpr>(e)) {
    for (ast::Expr *el : x->getElements())
      expr(el);
  } else if (auto *x = ast::dyn_cast<ast::LambdaExpr>(e)) {
    stmt(x->getBody());
  }
}

// -- Fields stored only at construction
//
// A class's field keeps the reference its object's `__init__` gives it
// (`self.f = v` in the body of the class's `__init__` or of a derived
// class's) for as long as the object lives when no other code stores into
// it: an assignment (a compound one too), an `edit` argument or local, a
// `match` with an arm's `n: edit T` (which writes its subject back), and an
// `-> edit` function's result, which its caller may write through, are
// stores; a lambda's body is code of its own, wherever it is written.  An
// `__init__` runs once, on an object no one else has yet (`self` names it
// in all of the body: nothing there may bind the name), and is called by
// nothing but its constructor and a derived class's `__init__` (Sema), so
// its stores are made in its own frame, under any code that reads the
// object, and none is made while a call made by such code runs.  A native
// function stores only through its `edit` arguments (docs/language/
// 03-functions.md), and an object's destructor runs no code of the program.
//
// What code may store into a field depends on what may name it.  The main
// module of a program (World::Closed) is the only one naming its classes and
// the instances of its templates, and it lowers every function run on them:
// its own, the methods of its classes, and its copies of other modules'
// templates, whose bodies may name a type argument's fields; a template
// itself runs only as such a copy.  Any other module may be imported, and
// an importer may name its classes, so only a private field's stores are all
// known there: one its importers' code cannot name (an importer's copy of
// another module's template cannot either), stored by none of the module's
// code and none of its templates, which may run in an importer's copy, and
// whose fields are known there by name only.
//
// A string field that is not `shared` keeps its text too when no code calls
// `concat` on it where it is: no other name shares its string (a `weak` one
// names a `shared` object), and the other ways to name it to change it (an
// `edit` argument, local or arm, an `-> edit` result) are stores.

struct ModuleLowering::FieldStoreScan {
  ModuleLowering &L;
  /// A template's body, whose types are not resolved: a store is known by
  /// its field's name only, and any argument may be an `edit` one.
  bool Template;
  /// The statements read are an `__init__`'s own (not a lambda's in it).
  bool Init = false;
  /// The function read returns `-> edit`: its caller may store into what
  /// it returns.
  bool InoutResult = false;

  /// Read @p fn's body: an `__init__`'s stores into `self` are its
  /// object's construction (a struct's, of its own storage).
  void function(const ast::FuncDecl *fn) {
    Init = fn->getName() == names::kMethodInit;
    InoutResult = fn->getResultMode() == ast::ParamMode::Inout;
    stmt(fn->getBody());
  }
  void stmt(ast::Stmt *s);
  void expr(ast::Expr *e);
  void exprs(const std::vector<ast::Expr *> &es) {
    for (ast::Expr *e : es)
      expr(e);
  }
  /// The arguments @p args of a call, which may change those passed to its
  /// `edit` parameters.
  void arguments(const std::vector<ast::Expr *> &args) {
    for (ast::Expr *a : args)
      if (Template)
        place(a);
      else
        expr(a);
  }
  /// The storage @p e names is stored into: its own field's, and when it
  /// is a value held in memory (a struct's field, a tuple's element, an
  /// array's), that of what holds it.
  void place(ast::Expr *e);
  /// The field @p name of what @p recv evaluates to is stored into.
  void field(const ast::Expr *recv, const std::string &name);
  /// The string @p recv names is changed where it is (`concat`).
  void text(ast::Expr *recv);
  /// A field of what @p recv evaluates to is stored into: an object's is
  /// in the object, and a struct's part of where the struct is held.
  void holder(ast::Expr *recv) {
    if (!Template && ast::dyn_cast<ast::ClassType>(typeOf(recv)))
      expr(recv);
    else
      place(recv);
  }
  ast::Type *typeOf(const ast::Expr *e) const {
    return L.canonicalizeDeclType(e->getResolvedType());
  }
  /// Evaluate @p e's parts.
  void parts(ast::Expr *e);
};

void ModuleLowering::FieldStoreScan::field(const ast::Expr *recv,
                                           const std::string &name) {
  ast::Type *ty = Template ? nullptr : typeOf(recv);
  if (ast::dyn_cast<ast::StructType>(ty))
    return; // a struct's field: no fixed read is part of a struct
  for (auto *c = ast::dyn_cast<ast::ClassType>(ty); c; c = c->getSuperClass())
    for (const auto &[f, fieldTy] : c->getFields())
      if (f == name) {
        L.StoredFields.Fields.insert(c->getName() + names::kNameSep + name);
        return;
      }
  L.StoredFields.Names.insert(name);
}

void ModuleLowering::FieldStoreScan::text(ast::Expr *recv) {
  if (auto *x = ast::dyn_cast<ast::TernaryExpr>(recv)) {
    text(x->getTrueExpr());
    return text(x->getFalseExpr());
  }
  // A variable's string is its own or a `shared` one, an element's is no
  // field's, and a call's `edit` result is stored into where it is returned.
  auto *x = ast::dyn_cast<ast::MemberAccessExpr>(recv);
  if (!x)
    return;
  ast::Type *ty = Template ? nullptr : typeOf(x->getReceiver());
  if (ast::dyn_cast<ast::StructType>(ty))
    return; // a struct's field: no fixed read is part of a struct
  for (auto *c = ast::dyn_cast<ast::ClassType>(ty); c; c = c->getSuperClass())
    for (const auto &[f, fieldTy] : c->getFields())
      if (f == x->getFieldName()) {
        L.StoredFields.TextFields.insert(c->getName() + names::kNameSep + f);
        return;
      }
  L.StoredFields.TextNames.insert(x->getFieldName());
}

void ModuleLowering::FieldStoreScan::place(ast::Expr *e) {
  if (auto *x = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    field(x->getReceiver(), x->getFieldName());
    return holder(x->getReceiver());
  }
  if (auto *x = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    expr(x->getIndex());
    return place(x->getArray());
  }
  if (auto *x = ast::dyn_cast<ast::TupleIndexExpr>(e))
    return place(x->getTuple());
  if (auto *x = ast::dyn_cast<ast::TernaryExpr>(e)) {
    expr(x->getCondition());
    place(x->getTrueExpr());
    return place(x->getFalseExpr());
  }
  // A variable, or a call's `edit` result: what its function returns is a
  // place stored into there.
  parts(e);
}

void ModuleLowering::FieldStoreScan::stmt(ast::Stmt *s) {
  if (!s || L.StoredFields.Unknown)
    return;
  if (auto *x = ast::dyn_cast<ast::CompoundStmt>(s)) {
    for (ast::Stmt *t : x->getStatements())
      stmt(t);
  } else if (auto *x = ast::dyn_cast<ast::ReturnStmt>(s)) {
    if (InoutResult && x->getReturnValue())
      place(x->getReturnValue());
    else
      expr(x->getReturnValue());
  } else if (auto *x = ast::dyn_cast<ast::RaiseStmt>(s)) {
    expr(x->getError());
  } else if (auto *x = ast::dyn_cast<ast::ExprStmt>(s)) {
    expr(x->getExpr());
  } else if (auto *x = ast::dyn_cast<ast::DeclStmt>(s)) {
    auto *vd = ast::dyn_cast<ast::VarDecl>(x->getDecl());
    if (!vd) {
      L.StoredFields.Unknown = true;
    } else if (vd->getMode() == ast::ParamMode::Inout && vd->getInitExpr()) {
      place(vd->getInitExpr());
    } else {
      expr(vd->getInitExpr());
    }
  } else if (auto *x = ast::dyn_cast<ast::AssignStmt>(s)) {
    expr(x->getValue()); // a variable's own storage
  } else if (auto *x = ast::dyn_cast<ast::MemberAssignStmt>(s)) {
    ast::Expr *recv = x->getReceiver();
    // What an `__init__` gives its object (or a struct's `__init__` its
    // own storage): `self` names it in all of the body, as nothing there
    // may bind the name (Sema::checkNotSelf).
    const auto *id = ast::dyn_cast<ast::Identifier>(recv);
    if (Init && id && id->getName() == names::kSelf) {
      expr(recv);
    } else {
      field(recv, x->getFieldName());
      holder(recv);
    }
    expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::SubscriptAssignStmt>(s)) {
    place(x->getArray());
    expr(x->getIndex());
    expr(x->getValue());
  } else if (auto *x = ast::dyn_cast<ast::DestructureStmt>(s)) {
    expr(x->getValue()); // into variables
  } else if (auto *x = ast::dyn_cast<ast::IfStmt>(s)) {
    expr(x->getCondition());
    stmt(x->getThenBranch());
    stmt(x->getElseBranch());
  } else if (auto *x = ast::dyn_cast<ast::WhileStmt>(s)) {
    expr(x->getCondition());
    stmt(x->getBody());
  } else if (auto *x = ast::dyn_cast<ast::LockStmt>(s)) {
    expr(x->getCell());
    stmt(x->getBody());
  } else if (auto *x = ast::dyn_cast<ast::ForStmt>(s)) {
    expr(x->getStart());
    expr(x->getEnd());
    expr(x->getStep());
    stmt(x->getBody());
  } else if (auto *x = ast::dyn_cast<ast::MatchStmt>(s)) {
    // An arm's `n: edit T` writes its copy back to the subject.
    const std::vector<ast::MatchArm *> &arms = x->getArms();
    if (std::any_of(arms.begin(), arms.end(), [](const ast::MatchArm *a) {
          return a->hasBinding() && a->getMode() == ast::ParamMode::Inout;
        }))
      place(x->getSubject());
    else
      expr(x->getSubject());
    for (ast::MatchArm *arm : arms) {
      expr(arm->getLiteralPattern());
      stmt(arm->getBody());
    }
  } else if (!ast::isa<ast::BreakStmt>(s) && !ast::isa<ast::ContinueStmt>(s)) {
    L.StoredFields.Unknown = true;
  }
}

void ModuleLowering::FieldStoreScan::expr(ast::Expr *e) {
  if (!e || L.StoredFields.Unknown)
    return;
  // An `edit` argument, or the receiver of a struct's method that may
  // change `self`.
  if (e->isChangedByCall())
    return place(e);
  parts(e);
}

void ModuleLowering::FieldStoreScan::parts(ast::Expr *e) {
  if (ast::isa<ast::Identifier>(e) || ast::isa<ast::IntegerLiteral>(e) ||
      ast::isa<ast::FloatLiteral>(e) || ast::isa<ast::BoolLiteral>(e) ||
      ast::isa<ast::CharLiteral>(e) || ast::isa<ast::NoneLiteral>(e) ||
      ast::isa<ast::StringLiteral>(e) || ast::isa<ast::EnumValueExpr>(e))
    return;
  if (auto *x = ast::dyn_cast<ast::UnaryExpr>(e)) {
    expr(x->getOperand());
  } else if (auto *x = ast::dyn_cast<ast::TryExpr>(e)) {
    expr(x->getOperand());
  } else if (auto *x = ast::dyn_cast<ast::BinaryExpr>(e)) {
    expr(x->getLHS());
    expr(x->getRHS());
  } else if (auto *x = ast::dyn_cast<ast::TernaryExpr>(e)) {
    expr(x->getCondition());
    expr(x->getTrueExpr());
    expr(x->getFalseExpr());
  } else if (auto *x = ast::dyn_cast<ast::MemberAccessExpr>(e)) {
    expr(x->getReceiver());
  } else if (auto *x = ast::dyn_cast<ast::SubscriptExpr>(e)) {
    expr(x->getArray());
    expr(x->getIndex());
  } else if (auto *x = ast::dyn_cast<ast::TupleIndexExpr>(e)) {
    expr(x->getTuple());
  } else if (auto *x = ast::dyn_cast<ast::ArrayLiteralExpr>(e)) {
    exprs(x->getElements());
  } else if (auto *x = ast::dyn_cast<ast::TupleLiteralExpr>(e)) {
    exprs(x->getElements());
  } else if (auto *x = ast::dyn_cast<ast::CallExpr>(e)) {
    arguments(x->getArguments());
  } else if (auto *x = ast::dyn_cast<ast::MethodCallExpr>(e)) {
    // A call on a box field cannot replace it; one on a value held in
    // memory may change it, and is marked so (isChangedByCall).  A string's
    // `concat` changes its text.
    if (x->getMethodName() == names::kMethodConcat &&
        (Template || typeOf(x->getReceiver()) == L.ASTCtx.getStrTy()))
      text(x->getReceiver());
    expr(x->getReceiver());
    arguments(x->getArguments());
  } else if (auto *x = ast::dyn_cast<ast::CallValueExpr>(e)) {
    expr(x->getCallee());
    arguments(x->getArguments());
  } else if (auto *x = ast::dyn_cast<ast::LambdaExpr>(e)) {
    // Its body runs when it is called, after any `__init__` it is made in.
    const bool init = Init;
    const bool inout = InoutResult;
    Init = InoutResult = false;
    stmt(x->getBody());
    Init = init;
    InoutResult = inout;
  } else {
    L.StoredFields.Unknown = true;
  }
}

void ModuleLowering::scanFieldStores(ast::TranslationUnit *tu) {
  for (const ast::ClassDecl *cls : tu->getClassDecls())
    DeclaredClasses.insert(cls->getName());
  for (const auto &[name, fn] : Bodies)
    FieldStoreScan{*this, /*Template=*/false}.function(fn);
  // A program's main module runs its templates only as its own copies.
  if (Canonical.empty() && PL.MainWorld == World::Closed)
    return;
  auto templates = [&](const std::vector<ast::FuncDecl *> &fns) {
    for (const ast::FuncDecl *fn : fns)
      FieldStoreScan{*this, /*Template=*/true}.function(fn);
  };
  templates(tu->getGenericFuncDecls());
  for (const ast::ClassDecl *cd : tu->getGenericClassDecls())
    templates(cd->getMethods());
  for (const ast::StructDecl *sd : tu->getGenericStructDecls())
    templates(sd->getMethods());
  for (const ast::ImplDecl *im : tu->getImplDecls()) {
    if (!im->getTypeParams().empty()) {
      templates(im->getMethods());
      continue;
    }
    // A generic method of a type that is not generic (#353) is a template
    // too: an importer may make an instantiation this module never does.
    for (const ast::FuncDecl *fn : im->getMethods())
      if (!fn->getTypeParams().empty())
        FieldStoreScan{*this, /*Template=*/true}.function(fn);
  }
}

bool ModuleLowering::isFixedField(ast::ClassType *ct,
                                  const std::string &field) {
  if (StoredFields.Unknown)
    return false;
  for (ast::ClassType *c = ct; c; c = c->getSuperClass())
    for (const auto &[f, fieldTy] : c->getFields()) {
      if (f != field)
        continue;
      if (!DeclaredClasses.count(c->getName()) || c->isWeakField(field) ||
          !ast::isCountedRef(canonicalizeDeclType(fieldTy)))
        return false;
      if (!(Canonical.empty() && PL.MainWorld == World::Closed) &&
          !names::isPrivateName(field))
        return false;
      return !StoredFields.Fields.count(c->getName() + names::kNameSep +
                                        field) &&
             !StoredFields.Names.count(field);
    }
  return false;
}

bool ModuleLowering::isFixedTextRead(const ast::Expr *read) {
  const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(read);
  if (!ma || !isFixedRead(read))
    return false;
  const std::string &field = ma->getFieldName();
  auto *ct = ast::dyn_cast<ast::ClassType>(
      canonicalizeDeclType(ma->getReceiver()->getResolvedType()));
  if (!ct || !ct->findFieldQualifier(field).isUnique() ||
      StoredFields.TextNames.count(field))
    return false;
  for (ast::ClassType *c = ct; c; c = c->getSuperClass())
    for (const auto &[f, fieldTy] : c->getFields())
      if (f == field)
        return !StoredFields.TextFields.count(c->getName() + names::kNameSep +
                                              field);
  return false;
}

bool ModuleLowering::isFixedRead(const ast::Expr *read) {
  if (!CurrentMethodClassType || EmittingInit)
    return false;
  for (const auto *ma = ast::dyn_cast<ast::MemberAccessExpr>(read); ma;
       ma = ast::dyn_cast<ast::MemberAccessExpr>(ma->getReceiver())) {
    auto *ct = ast::dyn_cast<ast::ClassType>(
        canonicalizeDeclType(ma->getReceiver()->getResolvedType()));
    if (!ct || !isFixedField(ct, ma->getFieldName()))
      return false;
    if (const auto *id = ast::dyn_cast<ast::Identifier>(ma->getReceiver()))
      return id->getName() == names::kSelf &&
             CurrentScope->isStable(names::kSelf) &&
             CurrentScope->inoutType(names::kSelf) == Type::Void;
  }
  return false;
}

} // namespace paykan::lowering
