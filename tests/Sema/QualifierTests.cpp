// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: the qualifiers of the concurrency prototype on places (the
// bare type, `shared`, `shared mutable`, `atomic`, `mutex`), what each one
// buys, the conversions between them, and the copy rule
// (docs/design/concurrency.md, "Ownership"; samples/concurrency/README.md).
// The bare type costs nothing: it has one owner, which writes through it,
// since no other name of the object sees the write.  Every word added buys
// one thing: `shared` several owners (read-only through them, until
// `shared mutable` buys the writes through any of them), `atomic` an object
// frozen for every thread, `mutex` an object written under a lock.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <string>

using namespace paykan::test;

namespace {

/// Expect @p r to have failed with each of @p diags (`line:col: error: ...`).
void expectErrors(const SemaResult &r,
                  std::initializer_list<const char *> diags) {
  EXPECT_FALSE(r.Ok);
  for (const char *diag : diags)
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
}

/// Expect no diagnostic at any of @p lines (`:N:`): the accepted statements
/// beside the rejected ones.
void expectCleanLines(const SemaResult &r,
                      std::initializer_list<const char *> lines) {
  for (const char *line : lines)
    EXPECT_EQ(r.Diagnostics.find(std::string(".pkn") + line), std::string::npos)
        << line << "\n"
        << r.Diagnostics;
}

/// Whether the written type @p ty (`Node`, `shared Node`, ...) is a unique
/// reference: the bare type.
bool isUniqueForm(const std::string &ty) {
  return ty.rfind("shared ", 0) != 0 && ty.rfind("atomic ", 0) != 0 &&
         ty.rfind("mutex ", 0) != 0;
}

/// `a 'NAME'`, or `an 'NAME'` for a name that starts with a vowel, as the
/// diagnostics print it (enough for the names of this file's programs).
std::string article(const std::string &s) {
  const bool vowel =
      !s.empty() && std::string("AEIOaeio").find(s[0]) != std::string::npos;
  return std::string(vowel ? "an '" : "a '") + s + "'";
}

/// The qualifier of the written type @p ty: `shared mutable` of `shared
/// mutable Node`, `` of `Node`.
std::string formOf(const std::string &ty) {
  std::string form;
  size_t at = 0;
  for (;;) {
    const size_t end = ty.find(' ', at);
    const std::string word = ty.substr(at, end - at);
    if (end == std::string::npos || (word != "shared" && word != "mutable" &&
                                     word != "atomic" && word != "mutex"))
      return form;
    form += (form.empty() ? "" : " ") + word;
    at = end + 1;
  }
}

/// The one message of a refused conversion: `cannot store a 'FROM' in
/// WHERE`, the slot by its form (`a 'shared' reference`, `a unique
/// reference`) and the reason: a unique reference becomes a `mutex` cell
/// only by `move`; every other form is stored only as it is.
std::string cannotStore(const std::string &from, const std::string &where,
                        const std::string &into) {
  const std::string src = formOf(from), dst = formOf(into);
  // A `mutex` form is a cell's.
  auto noun = [](const std::string &form) {
    return form.rfind("mutex", 0) == 0 ? " cell" : " reference";
  };
  return "error: cannot store " + article(from) + " in " + where + ", " +
         (dst.empty() ? "a unique reference" : article(dst) + noun(dst)) +
         ": " +
         (!isUniqueForm(from)
              ? article(src) + noun(src) + " is stored only as '" + src + "'"
              : std::string("a reference becomes a 'mutex' only by 'move'"));
}

/// The message of a refused copy of @p place, a unique reference of type
/// @p ty read from a place: it is moved, or the place is declared `shared`.
std::string cannotCopy(const std::string &place, const std::string &ty) {
  return "error: cannot copy '" + place + "' (a unique '" + ty +
         "'); write 'move " + place + "' to transfer it, or declare it '" +
         "shared " + ty + "'";
}

/// The message of a refused copy of @p place, a field of @p owner holding a
/// unique reference of type @p ty: taking the field ends the owner, so that
/// is what the message offers, or the field declared `shared`.
std::string cannotCopyField(const std::string &place, const std::string &owner,
                            const std::string &ty) {
  return "error: cannot copy '" + place + "' (a unique '" + ty +
         "'); write 'move " + place + "' to take it (which ends '" + owner +
         "'), or declare the field 'shared " + ty + "'";
}

/// The message of a write refused because @p name, declared with `let`,
/// holds in its own value the storage the write lands in.
std::string letFields(const std::string &name) {
  return "error: '" + name +
         "' is declared with 'let'; its fields are part of its value and "
         "cannot be assigned";
}

/// The head of a refused write through @p what (`'x'`, `field 'f'`), a
/// `shared` reference of type @p ty (`shared Node`): `shared mutable` is the
/// form the message offers.
std::string immutable(const std::string &what, const std::string &ty) {
  const std::string bare = ty.substr(std::string("shared ").size());
  return "error: " + what + " is immutable (" + article(ty) +
         "; write 'shared mutable " + bare + "' to change it)";
}

/// The head of a refused write through @p what, an `atomic` object of type
/// @p ty: its `atomic` fields are the only ones it changes, and nothing
/// makes the rest writable.
std::string frozen(const std::string &what, const std::string &ty) {
  return "error: " + what + " is an 'atomic " + ty +
         "', which changes its 'atomic' fields and nothing else";
}

/// The message of a qualifier written on a borrow: @p what is `parameter
/// 'n'`, `the result of 'h'` or `local 'v'`, @p written the modes and
/// qualifier as written (`view mutable`), @p mode the mode to keep.
std::string noQualifierOnBorrow(const std::string &what,
                                const std::string &written,
                                const std::string &mode) {
  return "error: " + what + " is '" + written +
         "': a borrow carries no qualifier; a 'view' takes every form of the "
         "object (read-only through it) and an 'inout' a unique or a 'shared "
         "mutable' one; write it without '" +
         written.substr(mode.size() + 1) + "'";
}

} // namespace

// The declared type converts, in every slot the same way.  A unique
// reference flows into every form, and becomes a `mutex` cell only by
// `move`; read from a place it flows only as `move x` (the copy rule), so a
// `T` read from a place is refused by `mutex T` as a conversion and by
// every other form as a copy, while `move x` goes anywhere.  A `shared`
// reference (`shared T`, `shared mutable T`), a frozen object (`atomic T`)
// and a cell (`mutex T`) convert only as they are, as a copy.  Each of the
// 30 pairs, in a variable.
TEST(Qualifier, ConversionsBetweenForms) {
  struct From {
    const char *Qual; // "" is unique
    const char *Expr;
  };
  const From froms[] = {{"", "a"},        {"", "move a"},
                        {"shared", "s"},  {"shared mutable", "sm"},
                        {"atomic", "ac"}, {"mutex", "lm"}};
  const char *const intos[] = {"", "shared", "shared mutable", "atomic",
                               "mutex"};
  auto typeOf = [](const std::string &qual) {
    return qual.empty() ? std::string("Node") : qual + " Node";
  };
  for (const From &from : froms)
    for (const char *into : intos) {
      const std::string fromQ = from.Qual, intoQ = into;
      const bool unique = fromQ.empty();
      const bool moved = std::string(from.Expr).rfind("move ", 0) == 0;
      // A unique reference read from a place is the copy rule's, except
      // into a cell, which the conversion refuses first.
      const bool copied = unique && !moved && intoQ != "mutex";
      const bool flows = unique ? moved : fromQ == intoQ;
      const std::string decl =
          "let x: " + typeOf(intoQ) + " = " + from.Expr + ";";
      auto r = semaCheck(R"(class Node { id: int; }
fn main() -> int {
  let a = Node(1);
  let s: shared Node = Node(3);
  let sm: shared mutable Node = Node(4);
  let ac: atomic Node = Node(5);
  let lm: mutex Node = Node(6);
  )" + decl + R"(
  return 0;
})");
      if (flows) {
        EXPECT_TRUE(r.Ok) << decl << "\n" << r.Diagnostics;
        EXPECT_EQ(r.ErrorCount, 0u) << decl << "\n" << r.Diagnostics;
        continue;
      }
      EXPECT_EQ(r.ErrorCount, 1u) << decl << "\n" << r.Diagnostics;
      if (copied) {
        expectErrors(
            r, {(":8:3: " + cannotCopy(from.Expr, typeOf(fromQ))).c_str()});
        continue;
      }
      expectErrors(r, {(":8:3: " + cannotStore(typeOf(fromQ), "variable 'x'",
                                               typeOf(intoQ)))
                           .c_str()});
    }

  // A declaration writes the qualifier with its type, or alone with the
  // type inferred (`x: shared mutable = e`, `y = e`, `let z: shared =
  // e`); a moved `T` flows into every form, `shared mutable T`, `mutex T`
  // and `atomic T` included, and a temporary into `shared T` or `atomic T`
  // as it is.
  auto ok = semaCheck(R"(class Node { id: int; }
fn main() -> int {
  let a = Node(1);
  let m: Node = move a;
  let u: Node = move m;
  let m2: Node = Node(10);
  let s: shared Node = move m2;
  let m3: Node = Node(11);
  let sm: shared mutable Node = move m3;
  let m4: Node = Node(12);
  let ac: atomic Node = move m4;
  let m5: Node = Node(13);
  let l: mutex Node = move m5;
  let b = Node(2);
  let bm: Node = move b;
  let c = Node(3);
  let cs: shared mutable Node = move c;
  let d = Node(4);
  let da: atomic Node = move d;
  let e = Node(5);
  let el: mutex Node = move e;
  let f = Node(6);
  let fs: shared Node = move f;
  let f2 = Node(14);
  let fa: atomic Node = move f2;
  let fs2: shared Node = Node(15);
  let fa2: atomic Node = Node(16);
  let s2: shared Node = s;
  let sm2: shared mutable Node = sm;
  let ac2: atomic Node = ac;
  let l2: mutex Node = l;
  x: shared mutable = Node(7);
  y = Node(8);
  let z: shared = move u;
  let m6: Node = Node(17);
  let w = move m6;
  let u2 = Node(18);
  let v: atomic = move u2;
  t: Node = Node(9);
  return s2.id + sm2.id + ac2.id + bm.id + cs.id + da.id + fs.id + fa.id + fs2.id + fa2.id + x.id + y.id + z.id + w.id + v.id + t.id;
})");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  EXPECT_EQ(ok.ErrorCount, 0u) << ok.Diagnostics;
}

// The same rule at a parameter, a field and a result, each named by the
// message; a temporary is unique and goes anywhere, a moved `T` too (a
// returned parameter is moved), and a `T` read from a place becomes a
// `mutex` cell only by `move` (`h.l = move c6`) and is otherwise the copy
// rule's (`giveUF`).
TEST(Qualifier, ConversionsAtParametersFieldsAndResults) {
  auto r = semaCheck(R"(class Node { id: int; }
class Holder { u: Node; s: shared Node; sm: shared mutable Node; ac: atomic Node; l: mutex Node; }
fn uniq(n: Node) -> int { return n.id; }
fn shr(n: shared Node) -> int { return n.id; }
fn shm(n: shared mutable Node) -> int { return n.id; }
fn atc(n: atomic Node) -> int { return n.id; }
fn lck(n: mutex Node) -> int { return 0; }
fn giveU(u: Node) -> Node { return u; }
fn giveUF(h: Holder) -> Node { return h.u; }
fn giveU2(u: Node) -> Node { return move u; }
fn giveT() -> Node { return Node(0); }
fn giveS(s: shared mutable Node) -> shared Node { return s; }
fn giveSM(s: shared Node) -> shared mutable Node { return s; }
fn giveAC(u: Node) -> atomic Node { return u; }
fn giveL(s: shared Node) -> mutex Node { return s; }
fn main() -> int {
  let u = Node(1);
  let s: shared Node = Node(3);
  let sm: shared mutable Node = Node(4);
  let ac: atomic Node = Node(5);
  let l: mutex Node = Node(6);
  let h: Holder = Holder(Node(0), Node(0), Node(0), Node(0), Node(0));
  n = uniq(Node(0)) + shr(Node(0)) + shm(Node(0)) + atc(Node(0)) + lck(Node(0));
  let a1 = Node(1); let a2 = Node(1); let a3 = Node(1);
  let b4 = Node(2); let b6 = Node(2);
  n = n + uniq(move a1) + shr(move a2) + atc(move a3) + shm(move b4) + lck(move b6);
  n = n + shr(s) + shm(sm) + atc(ac) + lck(l);
  n = n + lck(u);
  n = n + uniq(s) + shm(s) + atc(s);
  n = n + uniq(sm) + shr(sm) + atc(sm) + lck(sm);
  n = n + uniq(ac) + shr(ac) + uniq(l) + lck(ac);
  let c1 = Node(2); let c2 = Node(1); let c3 = Node(1);
  let c5 = Node(2); let c6 = Node(2);
  h.u = move c1;
  h.s = move c2;
  h.ac = move c3;
  h.sm = move c5;
  h.l = move c6;
  h.u = s;
  h.l = u;
  h.s = sm;
  h.sm = s;
  h.ac = s;
  h.u = ac;
  h.l = l;
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 22u) << r.Diagnostics;
  const std::string u = "Node", s = "shared Node", sm = "shared mutable Node",
                    ac = "atomic Node", l = "mutex Node";
  expectErrors(
      r, {(":9:32: " + cannotCopyField("h.u", "h", u)).c_str(),
          (":12:51: " + cannotStore(sm, "the result", s)).c_str(),
          (":13:52: " + cannotStore(s, "the result", sm)).c_str(),
          (":15:42: " + cannotStore(s, "the result", l)).c_str(),
          (":28:15: " + cannotStore(u, "parameter 1 of 'lck'", l)).c_str(),
          (":29:16: " + cannotStore(s, "parameter 1 of 'uniq'", u)).c_str(),
          (":29:25: " + cannotStore(s, "parameter 1 of 'shm'", sm)).c_str(),
          (":29:34: " + cannotStore(s, "parameter 1 of 'atc'", ac)).c_str(),
          (":30:16: " + cannotStore(sm, "parameter 1 of 'uniq'", u)).c_str(),
          (":30:26: " + cannotStore(sm, "parameter 1 of 'shr'", s)).c_str(),
          (":30:36: " + cannotStore(sm, "parameter 1 of 'atc'", ac)).c_str(),
          (":30:46: " + cannotStore(sm, "parameter 1 of 'lck'", l)).c_str(),
          (":31:16: " + cannotStore(ac, "parameter 1 of 'uniq'", u)).c_str(),
          (":31:26: " + cannotStore(ac, "parameter 1 of 'shr'", s)).c_str(),
          (":31:37: " + cannotStore(l, "parameter 1 of 'uniq'", u)).c_str(),
          (":31:46: " + cannotStore(ac, "parameter 1 of 'lck'", l)).c_str(),
          (":39:3: " + cannotStore(s, "field 'u'", u)).c_str(),
          (":40:3: " + cannotStore(u, "field 'l'", l)).c_str(),
          (":41:3: " + cannotStore(sm, "field 's'", s)).c_str(),
          (":42:3: " + cannotStore(s, "field 'sm'", sm)).c_str(),
          (":43:3: " + cannotStore(s, "field 'ac'", ac)).c_str(),
          (":44:3: " + cannotStore(ac, "field 'u'", u)).c_str()});
  // A returned (so moved), moved or new `T` in a result (lines 8, 10, 11,
  // 14); the temporaries, the moved `T` and the copies of each other form,
  // at a parameter (23, 26, 27) and a field (34 to 38, 45).
  expectCleanLines(r, {":8:", ":10:", ":11:", ":14:", ":23:", ":26:", ":27:",
                       ":34:", ":35:", ":36:", ":37:", ":38:", ":45:"});
}

// A `shared` reference is immutable, deeply: no field assignment (compound
// or nested either), no call of a method that is not a `view fn`, no
// `inout` argument of anything it holds; a `view fn` and a `view` argument
// are fine.  A unique field reads as its root does: under a `shared` root
// it is read-only, and a copy of it is refused by the copy rule, while a
// clone of it is a unique object of its own, written as any is.  A `shared
// mutable` field is the object's own form and keeps its writes through such
// a root.  A frozen object is immutable the same way, the message naming
// the form.
TEST(Qualifier, ASharedReferenceIsImmutable) {
  auto r = semaCheck(R"(class Inner { x: int; }
class Node {
  id: int;
  inner: Inner;
  s: shared mutable Inner;
  fn tick() { self.id += 1; }
  view fn get() -> int { return self.id; }
}
class Limits { lo: int; hi: int; fn widen() { self.hi += 1; } }
class Config { name: Str; limits: Limits; }
fn bump(n: inout int) { n += 1; }
fn grow(i: inout Inner) { }
fn keep(i: Inner) -> int { return i.x; }
fn look(i: view Inner) -> int { return i.x; }
fn main() -> int {
  let c: shared Node = Node(1, Inner(2), Inner(3));
  c.id = 5;
  c.id += 1;
  c.inner.x = 1;
  c.tick();
  bump(c.id);
  grow(c.inner);
  let i = c.inner.clone();
  i.x = 2;
  let i2: Inner = c.inner.clone();
  let i3: Inner = c.inner;
  n = c.get() + keep(c.inner.clone()) + look(c.inner) + c.inner.x + i2.x + i.x;
  let sh = c.s;
  sh.x = 9;
  c.s.x = 9;
  let cfg: atomic Config = Config("demo", Limits(0, 100));
  cfg.limits.hi = 5;
  cfg.limits.widen();
  cfg.name = "x";
  let lim = cfg.limits.clone();
  lim.hi = 1;
  let lc: Limits = cfg.limits.clone();
  let nm = cfg.name.clone();
  return n + c.get() + lim.hi + lc.lo + nm.len() + cfg.limits.lo;
}
impl Cloneable for Inner;
impl Cloneable for Limits;)");
  EXPECT_EQ(r.ErrorCount, 10u) << r.Diagnostics;
  const std::string c = immutable("'c'", "shared Node"),
                    cfg = frozen("'cfg'", "Config");
  const std::string field = "; cannot assign to its field '";
  expectErrors(
      r, {(":17:3: " + c + field + "id'").c_str(),
          (":18:3: " + c + field + "id'").c_str(),
          (":19:3: " + c + "; cannot assign to 'c.inner.x'").c_str(),
          (":20:3: " + c + "; 'tick' is not a 'view fn'").c_str(),
          (":21:8: " + c + "; it cannot be passed to 'inout' parameter 'n'")
              .c_str(),
          (":22:8: " + c + "; it cannot be passed to 'inout' parameter 'i'")
              .c_str(),
          (":26:3: error: cannot copy 'c.inner' (a unique 'Inner'); write "
           "'c.inner.clone()' to copy it, or declare the field 'shared Inner'"),
          (":32:3: " + cfg + "; cannot assign to 'cfg.limits.hi'").c_str(),
          (":33:3: " + cfg + "; 'widen' is not a 'view fn'").c_str(),
          (":34:3: " + cfg + field + "name'").c_str()});
  // A clone of what an immutable root holds is a unique object of its own,
  // written as any is (lines 24, 36); a `view fn`, a `view` argument, a `T`
  // argument (a clone) and a read are fine (23, 25, 27, 37, 38), and so is
  // the `shared mutable` field, written through the immutable root and
  // through its copy (28-30).
  expectCleanLines(r, {":23:", ":24:", ":25:", ":27:", ":28:", ":29:", ":30:",
                       ":35:", ":36:", ":37:", ":38:"});
}

// A unique reference is written through: one name holds the object, so a
// write through that name is seen by nobody else.  Through a bare `T`
// variable (`let n: Node`, `n = e`, `n: Node = e`), a bare `T` parameter and
// a bare `T` result, every write is fine: the fields (through an `inout`
// local too, and one taken out by `mem::replace` into a parameter) and the
// `shared mutable` fields of the object included.
TEST(Qualifier, AUniqueReferenceIsWritten) {
  auto r = semaCheck(R"(import ::memory as mem;
class Inner { x: int; }
class Node {
  id: int;
  inner: Inner;
  s: shared mutable Inner;
  fn tick() { self.id += 1; }
  view fn get() -> int { return self.id; }
}
fn bump(n: inout int) { n += 1; }
fn grow(i: inout Inner) { i.x += 1; }
fn change(i: Inner) -> int { i.x = 7; return i.x; }
fn fresh() -> Node { return Node(9, Inner(9), Inner(9)); }
fn main() -> int {
  let c: Node = Node(1, Inner(2), Inner(3));
  c.id = 5;
  c.id += 1;
  c.inner.x = 1;
  c.tick();
  bump(c.id);
  grow(c.inner);
  i: inout = c.inner;
  i.x = 2;
  c.s.x = 9;
  let sh = c.s;
  sh.x = 10;
  let j: Inner = Inner(4);
  n = c.get() + change(mem::replace(c.inner, Inner(5))) + change(move j);
  d = Node(2, Inner(2), Inner(3));
  d.tick();
  e: Node = Node(3, Inner(2), Inner(3));
  e.inner.x = 3;
  let f = fresh();
  f.id = 4;
  let g: Node = fresh();
  g.tick();
  return n + d.id + e.id + f.id + g.id;
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
}

// A unique reference read from a place moves into an owning slot: a `T`
// read from a place is refused at a variable, a parameter, a field and a
// result by the copy rule, with the one message; `move x` flows, a returned
// parameter flows, and a temporary flows, into every slot.
TEST(Qualifier, AUniqueReferenceMovesIntoEverySlot) {
  auto r = semaCheck(R"(class Node { id: int; }
class Holder { m: Node; }
class Wrap { n: Node; }
fn change(n: Node) { n.id = 1; }
fn give(w: Wrap) -> Node { return w.n; }
fn giveParam(n: Node) -> Node { return n; }
fn giveMoved(n: Node) -> Node { return move n; }
fn giveNew() -> Node { return Node(0); }
fn main() -> int {
  let a = Node(1);
  let m: Node = a;
  change(a);
  let h: Holder = Holder(Node(2));
  h.m = a;
  let b = Node(3);
  let bm: Node = move b;
  let c = Node(4);
  change(move c);
  let d = Node(5);
  h.m = move d;
  let e: Node = Node(6);
  let f = move e;
  f.id = 7;
  let g: Node = move f;
  let k: Node = Node(8);
  let l = giveNew();
  return bm.id + g.id + k.id + l.id + giveMoved(Node(9)).id + giveParam(Node(10)).id;
})");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  expectErrors(r,
               {":5:28: error: cannot copy 'w.n' (a unique 'Node'); write "
                "'move w.n' to take it (which ends 'w'), or declare the field "
                "'shared Node'",
                (":11:3: " + cannotCopy("a", "Node")).c_str(),
                (":12:10: " + cannotCopy("a", "Node")).c_str(),
                (":14:3: " + cannotCopy("a", "Node")).c_str()});
  expectCleanLines(r, {":6:", ":7:", ":8:", ":16:", ":18:", ":20:", ":22:",
                       ":23:", ":24:", ":25:", ":26:"});
}

// `shared T` and `shared mutable T` are both several owners on one thread (a
// copy is another owner): a `shared mutable` reference is written through every
// copy, a `shared` one is read only, and neither converts into the other,
// at a variable or a parameter.
TEST(Qualifier, SharedAndSharedMutable) {
  auto r = semaCheck(
      R"(class Node { id: int; fn tick() { self.id += 1; } view fn get() -> int { return self.id; } }
fn read(n: shared Node) -> int { return n.get(); }
fn write(n: shared mutable Node) { n.tick(); }
fn main() -> int {
  let s: shared mutable Node = Node(1);
  let t = s;
  t.id = 2;
  t.tick();
  write(s);
  write(t);
  n = read(s);
  let r: shared Node = Node(3);
  let q = r;
  r.id = 4;
  q.tick();
  write(r);
  n = n + read(r) + read(q) + r.get() + q.get() + s.get();
  let rs: shared Node = s;
  let sr: shared mutable Node = r;
  return n + t.id;
})");
  EXPECT_EQ(r.ErrorCount, 6u) << r.Diagnostics;
  const std::string s = "shared Node", sm = "shared mutable Node";
  expectErrors(
      r,
      {(":11:12: " + cannotStore(sm, "parameter 1 of 'read'", s)).c_str(),
       (":14:3: " + immutable("'r'", s) + "; cannot assign to its field 'id'")
           .c_str(),
       (":15:3: " + immutable("'q'", s) + "; 'tick' is not a 'view fn'")
           .c_str(),
       (":16:9: " + cannotStore(s, "parameter 1 of 'write'", sm)).c_str(),
       (":18:3: " + cannotStore(sm, "variable 'rs'", s)).c_str(),
       (":19:3: " + cannotStore(s, "variable 'sr'", sm)).c_str()});
  expectCleanLines(r, {":6:", ":7:", ":8:", ":9:", ":10:", ":13:", ":17:"});
}

// A mutex holds an object (a class's, a `Str`, or the optional of one): a
// number, a `bool`, a `char`, an enum without fields or a fixed array of
// them is shared as an `atomic` cell, any other value is locked in a
// `mem::Box`, and a fixed-size array or a task, which no box holds, in a
// class.
TEST(Qualifier, AMutexHoldsAnObject) {
  auto r = semaCheck(R"(import ::memory as mem;
struct P { x: int; }
enum Color { Red, Green }
enum Sh { E, L(s: Str) }
class Node { n: int; }
fn main() -> int {
  let a: mutex char = 'a';
  let b: mutex Color = Color::Red;
  let c: mutex [int; 2] = [1, 2];
  let d: mutex Sh = Sh::E;
  let e: mutex int? = None;
  let f: mutex [Str; 2] = ["a", "b"];
  let g: mutex mem::Box<P> = mem::Box<P>(P(1));
  let h: mutex Node? = None;
  let i: mutex Str = "s";
  return 0;
})");
  const std::string kMutex = "error: 'mutex' holds an object, not '";
  const std::string kArray = "error: 'mutex' cannot qualify an array, which "
                             "is a value ('";
  EXPECT_EQ(r.ErrorCount, 6u) << r.Diagnostics;
  expectErrors(
      r, {(":7:3: " + kMutex + "char': share it as 'atomic char'").c_str(),
          (":8:3: " + kMutex + "Color': share it as 'atomic Color'").c_str(),
          (":9:3: " + kArray +
           "[int; 2]'): write '[atomic int; 2]' for an array of cells, or "
           "'mutex mem::Box<[int; 2]>' to lock it")
              .c_str(),
          (":10:3: " + kMutex + "Sh': lock a 'mem::Box<Sh>'").c_str(),
          (":11:3: " + kMutex + "int?': lock a 'mem::Box<int?>'").c_str(),
          (":12:3: " + kArray +
           "[Str; 2]'): write '[mutex Str; 2]' for an array of 'mutex' "
           "elements, or 'mutex mem::Box<[Str; 2]>' to lock it")
              .c_str()});
  expectCleanLines(r, {":13:", ":14:", ":15:"});
}

// A qualifier before a slice is refused as one before an array is, offering
// the elements' form alone: a slice borrows an array, which no box holds.
TEST(Qualifier, AQualifierBeforeASliceOffersItsElementsForm) {
  auto r = semaCheck(R"(class Node { v: int; }
fn f(xs: view mutex [Node]) -> int { return 0; }
fn g(xs: view shared [int]) -> int { return 0; }
fn h(xs: view mutex [int]) -> int { return 0; }
fn k(xs: inout atomic [int]) -> int { return 0; }
fn ok(xs: view [mutex Node], ys: view [atomic int]) -> int { return 0; }
fn main() -> int { return 0; }
)");
  const std::string kSlice = "cannot qualify a slice, which borrows an array "
                             "('";
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  expectErrors(
      r, {(":2:6: error: 'mutex' " + kSlice +
           "[Node]'): write '[mutex Node]' for a slice of 'mutex' elements\n")
              .c_str(),
          (":3:6: error: 'shared' " + kSlice + "[int]')\n").c_str(),
          (":4:6: error: 'mutex' " + kSlice +
           "[int]'): write '[atomic int]' for a slice of cells\n")
              .c_str(),
          (":5:6: error: 'atomic' " + kSlice +
           "[int]'): write '[atomic int]' for a slice of cells\n")
              .c_str()});
  expectCleanLines(r, {":6:"});
}

// A value (`int`, `bool`, a struct, a tuple, a fixed array) takes no
// qualifier, wherever it is declared: a variable, a parameter, a field or
// a result.  `shared`, `shared mutable` and `atomic` qualify a reference,
// `atomic` over a value being the cell instead (`atomic int`,
// `[atomic int; 2]`); a `mutex` holds an object.  A value that
// holds a reference gets the hint to box it.  (An array's elements are
// qualified inside its brackets, `[shared Node; 2]`, #368; a qualifier on a
// whole array is refused, naming the box that shares it.)  A `Str`, an
// optional reference and a `mem::Box`
// are references and take every form; a `mem::Box` is written through
// `get()` wherever the reference it holds is written, and read by `value()`.
TEST(Qualifier, ValuesTakeNoQualifier) {
  auto r = semaCheck(R"(class Node { id: int; }
struct P { x: int; }
struct Pair { left: Node; n: int; }
class H { x: int; t: shared (int, int); }
fn f(p: shared P) -> int { return p.x; }
fn g(n: int) -> int { return n; }
fn h() -> shared int { return 1; }
fn main() -> int {
  let k: int = 1;
  let w: shared int = 2;
  let b: shared bool = True;
  let ac: atomic int = 1;
  let p: atomic P = P(1);
  let sp: shared P = P(1);
  let cp: P = P(1);
  let t: shared (int, int) = (1, 2);
  let ta: atomic (int, int) = (1, 2);
  let arr: [int; 2] = [1, 2];
  let aa: [atomic int; 2] = [1, 2];
  let l: mutex int = 1;
  let lp: mutex P = P(1);
  let lt: mutex (int, int) = (1, 2);
  let bp: atomic Pair = Pair(Node(4), 1);
  let ct: (int, Node) = (1, Node(2));
  let sm: shared mutable P = P(1);
  let san: atomic [Node; 2] = [Node(1), Node(2)];
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 15u) << r.Diagnostics;
  const std::string kShared = "error: 'shared' qualifies a reference; '";
  const std::string kSharedMutable =
      "error: 'shared mutable' qualifies a reference; '";
  const std::string kAtomic = "error: 'atomic' qualifies a reference; '";
  const std::string kMutex = "error: 'mutex' holds an object, not '";
  const char *const kAtomicArray =
      ":26:3: error: 'atomic' cannot qualify an array, which is a value "
      "('[Node; 2]'): write '[atomic Node; 2]' for an array of 'atomic' "
      "elements, or 'atomic mem::Box<[Node; 2]>' to share it frozen";
  expectErrors(
      r,
      {(":4:19: " + kShared + "(int, int)' is a value").c_str(),
       (":5:6: " + kShared + "P' is a value").c_str(),
       (":7:1: " + kShared + "int' is a value").c_str(),
       (":10:3: " + kShared + "int' is a value").c_str(),
       (":11:3: " + kShared + "bool' is a value").c_str(),
       (":13:3: " + kAtomic + "P' is a value").c_str(),
       (":14:3: " + kShared + "P' is a value").c_str(),
       (":16:3: " + kShared + "(int, int)' is a value").c_str(),
       (":17:3: " + kAtomic + "(int, int)' is a value").c_str(),
       (":20:3: " + kMutex + "int': share it as 'atomic int'").c_str(),
       (":21:3: " + kMutex + "P': lock a 'mem::Box<P>'").c_str(),
       (":22:3: " + kMutex + "(int, int)': lock a 'mem::Box<(int, int)>'")
           .c_str(),
       (":23:3: " + kAtomic +
        "Pair' is a value: box it ('mem::Box<Pair>') to share what it "
        "holds")
           .c_str(),
       (":25:3: " + kSharedMutable + "P' is a value").c_str(), kAtomicArray});
  // A value declared plainly, including one that holds a reference.  (The
  // cells of lines 12 and 19 are a `let` of their own, which warns.)
  expectCleanLines(r, {":6:", ":9:", ":15:", ":18:", ":24:"});

  auto ok = semaCheck(R"(import ::memory as mem;
class Node { id: int; }
struct Pair { left: Node; n: int; }
fn main() -> int {
  let st: atomic Str = "x";
  let ss: shared Str = "y";
  let cs: Str = "z";
  let ms: Str = "w";
  ms.concat("v");
  let ns: shared Node? = None;
  let cn: Node? = Node(1);
  let mn: Node? = Node(2);
  let an: atomic Node? = Node(3);
  let bp: atomic mem::Box<Pair> = mem::Box(Pair(Node(3), 4));
  let sb: shared mem::Box<Pair> = mem::Box(Pair(Node(5), 6));
  let mb: mem::Box<Pair> = mem::Box(Pair(Node(7), 8));
  mb.get().n = 9;
  let smb: shared mutable mem::Box<Pair> = mem::Box(Pair(Node(7), 8));
  smb.get().n = 10;
  return st.len() + ss.len() + cs.len() + ms.len() + bp.value().n + sb.value().n + mb.value().n + smb.value().n;
})");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  EXPECT_EQ(ok.ErrorCount, 0u) << ok.Diagnostics;
}

// `atomic T` is the cell of a number, a `bool` or a `char` over a value,
// and the frozen object over a reference: `atomic int` is the cell,
// `atomic Node` the object every thread reads.  A value that is neither,
// a struct or a tuple, is no cell's contents and no reference either, and
// the message names the forms a reference takes.
TEST(Qualifier, AtomicHoldsAValueOrFreezesAnObject) {
  auto ok = semaCheck(R"(class Box { n: atomic int; done: atomic bool; }
fn f(c: view atomic int) -> int { return c; }
fn main() -> int {
  hits: atomic int = 0;
  let b = Box(0, False);
  hits += 1;
  b.n += 2;
  let was = b.done.exchange(True);
  let plain: int = hits;
  return f(b.n) + plain + (if was then 1 else 0);
})");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  EXPECT_EQ(ok.ErrorCount, 0u) << ok.Diagnostics;

  // A reference of every shape: a class, a string, an optional, and a cell
  // of an array (an array of references is a value, as `shared` has it).
  auto refs = semaCheck(R"(class Node { id: int; }
class Holder { n: atomic Node; }
fn f(n: atomic Node) -> int { return 1; }
fn g() -> atomic Node { return Node(1); }
fn main() -> int {
  let a: atomic Node = Node(2);
  let s: atomic Str = "s";
  let o: atomic Node? = Node(3);
  let c: [atomic int; 2] = [1, 2];
  return a.id + s.len() + c[0];
})");
  EXPECT_TRUE(refs.Ok) << refs.Diagnostics;
  EXPECT_EQ(refs.ErrorCount, 0u) << refs.Diagnostics;

  auto r = semaCheck(R"(struct P { x: int; }
class Holder { p: atomic P; }
fn f(p: atomic P) -> int { return 1; }
fn g() -> atomic (int, int) { return (1, 2); }
fn main() -> int {
  let a: atomic P = P(2);
  let t: atomic (int, int) = (1, 2);
  k: atomic int = 3;
  k += 1;
  return k;
})");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  const std::string p = ": error: 'atomic' qualifies a reference; 'P' is a "
                        "value";
  const std::string tuple = ": error: 'atomic' qualifies a reference; "
                            "'(int, int)' is a value";
  expectErrors(r, {(":2:16" + p).c_str(), (":3:6" + p).c_str(),
                   (":4:1" + tuple).c_str(), (":6:3" + p).c_str(),
                   (":7:3" + tuple).c_str()});
}

// A borrow is written with no qualifier, as a parameter, a result or a
// local: a `view` is read-only already and takes every form of the object,
// an `inout` names a unique or `shared mutable` one and writes through it,
// neither counting it.  Every qualifier is refused the same way, the
// message keeping the mode.
TEST(Qualifier, BorrowsCarryNoQualifier) {
  auto r = semaCheck(R"(class Node { id: int; }
fn a(n: inout shared mutable Node) { }
fn b(n: view shared Node) -> int { return n.id; }
fn c(n: view atomic Node) -> int { return n.id; }
fn d(n: inout mutex Node) { }
fn e(n: view shared mutable Node) -> int { return n.id; }
fn f(n: inout Node) -> inout shared mutable Node { return n; }
fn g(n: view Node) -> view shared Node { return n; }
fn main() -> int {
  s: shared mutable Node = Node(1);
  v: view shared Node = s;
  w: inout shared mutable Node = s;
  x: view atomic Node = s;
  return v.id + x.id;
})");
  EXPECT_EQ(r.ErrorCount, 10u) << r.Diagnostics;
  const std::string param = "parameter 'n'";
  expectErrors(
      r,
      {(":2:6: " + noQualifierOnBorrow(param, "inout shared mutable", "inout"))
           .c_str(),
       (":3:6: " + noQualifierOnBorrow(param, "view shared", "view")).c_str(),
       (":4:6: " + noQualifierOnBorrow(param, "view atomic", "view")).c_str(),
       (":5:6: " + noQualifierOnBorrow(param, "inout mutex", "inout")).c_str(),
       (":6:6: " + noQualifierOnBorrow(param, "view shared mutable", "view"))
           .c_str(),
       (":7:1: " + noQualifierOnBorrow("the result of 'f'",
                                       "inout shared mutable", "inout"))
           .c_str(),
       (":8:1: " +
        noQualifierOnBorrow("the result of 'g'", "view shared", "view"))
           .c_str(),
       (":11:3: " + noQualifierOnBorrow("local 'v'", "view shared", "view"))
           .c_str(),
       (":12:3: " +
        noQualifierOnBorrow("local 'w'", "inout shared mutable", "inout"))
           .c_str(),
       (":13:3: " + noQualifierOnBorrow("local 'x'", "view atomic", "view"))
           .c_str()});
}

// A borrow is judged by the qualifier written on it (#433): one written
// on a template's type parameter is an error whatever the argument is,
// `shared mutable Node` as `Node`, and one only the argument gives is the
// object's form and stands, in a block's trait as in a function's
// parameter, a local or a lambda.  A block's trait refused `(view T) -> int`
// for `Bx<shared Node>`, and `view shared A` was accepted for A = `shared
// Node`.
TEST(Qualifier, ABorrowIsJudgedByTheQualifierWrittenOnIt) {
  auto bad = semaCheck(R"(class Node { n: int; }
class Bx<T> { v: T; view fn m(x: view shared T) -> int { return 1; } }
fn h(x: view Node) -> int { return x.n; }
fn g<A>(f: (view shared mutable A) -> int) -> int { return 0; }
fn p<A>(x: view shared A) -> int { return 1; }
fn r<A>(x: A) -> view shared A { return x; }
fn q<A>(a: A) -> int { v: view shared A = a; return 1; }
fn main() -> int {
  s: shared Node = Node(1);
  b = Bx<shared Node>(s);
  return g<shared mutable Node>(h) + g<Node>(h) + p<shared Node>(s) +
         q<shared Node>(s) + b.m(s) + r<shared Node>(s);
})");
  EXPECT_EQ(bad.ErrorCount, 6u) << bad.Diagnostics;
  const std::string fn = "parameter 'f' parameter 1";
  expectErrors(
      bad,
      {(":2:31: " + noQualifierOnBorrow("parameter 'x'", "view shared", "view"))
           .c_str(),
       (":4:9: " + noQualifierOnBorrow(fn, "view shared mutable", "view"))
           .c_str(),
       (":4:9: " + noQualifierOnBorrow(fn, "view shared mutable", "view"))
           .c_str(),
       (":5:9: " + noQualifierOnBorrow("parameter 'x'", "view shared", "view"))
           .c_str(),
       (":6:1: " + noQualifierOnBorrow("the result of 'r<shared Node>'",
                                       "view shared", "view"))
           .c_str(),
       (":7:24: " + noQualifierOnBorrow("local 'v'", "view shared", "view"))
           .c_str()});
  auto good = semaCheck(R"(trait Conv<Q> { view fn cv() -> int; }
class Node { n: int; }
class Bx<T> {
  v: T;
  view fn m(x: view T) -> int { return 1; }
  view fn k() -> int { f = fn(x: view T) => 2; return f(self.v); }
}
impl Conv<(view T) -> int> for Bx<T> { view fn cv() -> int { return 1; } }
fn h(x: view Node) -> int { return x.n; }
fn g<A>(f: (view A) -> int) -> int { return 0; }
fn q<A>(a: A) -> int { v: view A = a; return 1; }
fn main() -> int {
  s: shared Node = Node(1);
  m: shared mutable Node = Node(2);
  b = Bx<shared Node>(s);
  c = Bx<shared mutable Node>(m);
  return g<shared mutable Node>(h) + g<shared Node>(h) + q<shared Node>(s) +
         b.m(s) + b.cv() + c.cv() + b.k() + c.k();
})");
  EXPECT_EQ(good.ErrorCount, 0u) << good.Diagnostics;
}

// Every place a borrow is written refuses a qualifier on it: a method's
// result, a function type in a block's trait or in a bound (beside a type
// parameter), a lambda's parameter, and a local with its type or without.
TEST(Qualifier, EveryBorrowSiteRefusesAWrittenQualifier) {
  auto r = semaCheck(R"(trait Conv<Q> { view fn cv() -> int; }
class Node { n: int; view fn me() -> view shared Node { return self; } }
class Bx<T> { v: T; }
impl Conv<(view shared Node) -> int> for Bx<T> { view fn cv() -> int => 1; }
fn g<T is Conv<(view shared Node, view T) -> int>>(t: view T) -> int => 1;
fn main() -> int {
  s: shared Node = Node(1);
  f = fn(x: view shared Node) => x.n;
  v: view shared = s;
  w: view shared Node = s;
  return f(s) + v.n + w.n;
})");
  EXPECT_EQ(r.ErrorCount, 6u) << r.Diagnostics;
  const std::string arg = "type argument 1 of trait 'Conv' parameter 1";
  expectErrors(
      r,
      {(":2:22: " +
        noQualifierOnBorrow("the result of 'me'", "view shared", "view"))
           .c_str(),
       (":4:1: " + noQualifierOnBorrow(arg, "view shared", "view")).c_str(),
       (":5:11: " + noQualifierOnBorrow(arg, "view shared", "view")).c_str(),
       (":8:10: " + noQualifierOnBorrow("parameter 'x'", "view shared", "view"))
           .c_str(),
       (":9:3: " + noQualifierOnBorrow("local 'v'", "view shared", "view"))
           .c_str(),
       (":10:3: " + noQualifierOnBorrow("local 'w'", "view shared", "view"))
           .c_str()});
}

// A unique or `shared mutable` object passes to `inout T` and to `view T`,
// and is named by an `inout` or `view` local; `shared T` and a frozen object
// pass to `view T` (and are read through a `view` local) but not to
// `inout T`, each refused with its own message.  A `mutex` cell is never
// borrowed: not by a `view` or `inout` parameter, and its contents are
// reached in a `lock` block only, not by a field read or a method call,
// through the variable or a `view` of it.
TEST(Qualifier, AWritableObjectPassesToInoutEveryFormToViewAMutexToNeither) {
  auto r = semaCheck(
      R"(class Node { id: int; fn tick() { self.id += 1; } view fn get() -> int { return self.id; } }
fn grow(n: inout Node) { n.id = 9; }
fn show(n: view Node) -> int { return n.id; }
fn main() -> int {
  u = Node(1);
  s: shared mutable Node = Node(2);
  sc: shared Node = Node(3);
  ac: atomic Node = Node(4);
  l: mutex Node = Node(5);
  grow(u);
  grow(s);
  n = show(u) + show(s) + show(sc) + show(ac) + show(Node(6));
  w: inout = s;
  w.id = 3;
  w2: inout = u;
  w2.id = 4;
  v: view = s;
  v2: view = u;
  v3: view = ac;
  n = n + v.id + v2.id + v3.id + v.get() + u.get() + s.get() + sc.get() + ac.get();
  u.tick();
  s.tick();
  grow(sc);
  grow(ac);
  show(l);
  grow(l);
  n = n + l.id;
  l.tick();
  v4: view = l;
  n = n + v4.id;
  lock l as held: view { n = n + held.id; }
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 8u) << r.Diagnostics;
  const std::string inout = "; it cannot be passed to 'inout' parameter 'n'";
  expectErrors(
      r,
      {(":23:8: " + immutable("'sc'", "shared Node") + inout).c_str(),
       (":24:8: " + frozen("'ac'", "Node") + inout).c_str(),
       ":25:8: error: 'l' is a 'mutex Node': a cell's contents are reached in "
       "a "
       "'lock' block, not borrowed by 'view' parameter 'n' of 'show'",
       ":26:8: error: 'l' is a 'mutex Node': a cell's contents are reached in "
       "a "
       "'lock' block, not borrowed by 'inout' parameter 'n' of 'grow'",
       ":27:11: error: 'l' is a 'mutex Node': reach its contents in 'lock l as "
       "c: view { }' (or 'inout')",
       ":28:3: error: 'l' is a 'mutex Node': reach its contents in 'lock l as "
       "c: "
       "view { }' (or 'inout')",
       ":29:3: error: 'l' is a 'mutex Node': reach its contents in 'lock l as "
       "c: view { }' (or 'inout')",
       ":30:11: error: 'v4' is a 'mutex Node': reach its contents in 'lock v4 "
       "as c: view { }' (or 'inout')"});
  // The unique and `shared mutable` objects borrowed every way, the other
  // forms viewed (lines 10 to 22), and the `lock` block (line 31).
  expectCleanLines(r, {":10:", ":11:", ":12:", ":13:", ":14:", ":15:", ":16:",
                       ":17:", ":18:", ":19:", ":20:", ":21:", ":22:", ":31:"});
}

// No operator takes a mutex: `==` and `!=` on one, either side, and
// `Str(x)` of one are its contents', reached in a `lock` block (#527).
TEST(Qualifier, NoOperatorTakesAMutex) {
  auto r = semaCheck(R"(class Node {
  id: int;
  view fn equals(other: Obj) -> bool {
    match other { o: view Node { return o.id == self.id; } _ { return False; } }
  }
}
fn main() -> int {
  let g: mutex Node = Node(1);
  n = Node(1);
  a = g == n;
  b = n == g;
  c = g != n;
  d = g == g;
  e = Str(g);
  lock g as v: view { f = v == n; }
  return 0;
})");
  const std::string msg =
      "error: 'g' is a 'mutex Node': reach its contents in 'lock g as c: "
      "view { }' (or 'inout')";
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  expectErrors(r, {(":10:7: " + msg).c_str(), (":11:7: " + msg).c_str(),
                   (":12:7: " + msg).c_str(), (":13:7: " + msg).c_str(),
                   (":14:7: " + msg).c_str()});
  expectCleanLines(r, {":15:"});
}

// A field follows its root.  A unique field is written under a unique root
// and under a `shared mutable` one, and is immutable under an immutable
// root, the message naming that root; it reads as a unique `T`, so the copy
// rule refuses a copy of it and names that form.  A `shared mutable` field
// keeps its writes under every root, an immutable one included; a `shared`
// field is immutable under every root, the message naming the field.  Under
// a frozen root every field is frozen, and a unique one reads as a bare `T`,
// which the local that copies it is written through.
TEST(Qualifier, AFieldFollowsItsRoot) {
  auto r = semaCheck(R"(class Node { id: int; fn tick() { self.id += 1; } }
class Pair { left: Node; right: shared mutable Node; s: shared Node; }
class Deep { left: Node; n: int; }
fn main() -> int {
  let p: Pair = Pair(Node(1), Node(2), Node(3));
  p.left.id = 1;
  p.left.tick();
  p.right.id = 2;
  p.right.tick();
  p.s.id = 3;
  p.s.tick();
  let l = p.left;
  l.id = 4;
  let r = p.right;
  r.id = 5;
  let rs: shared Node = p.right;
  let s = p.s;
  s.id = 6;
  let sm: shared mutable Pair = Pair(Node(1), Node(2), Node(3));
  sm.left.id = 1;
  sm.right.id = 2;
  sm.s.id = 3;
  let sh: shared Pair = Pair(Node(1), Node(2), Node(3));
  sh.left.id = 1;
  sh.right.id = 2;
  sh.s.id = 3;
  let ac: atomic Deep = Deep(Node(1), 2);
  ac.left.id = 1;
  ac.left.tick();
  let al = ac.left;
  al.id = 1;
  let am: Node = ac.left;
  return l.id + r.id + rs.id + s.id + al.id;
})");
  EXPECT_EQ(r.ErrorCount, 12u) << r.Diagnostics;
  const std::string field = "; cannot assign to its field 'id'";
  const std::string tick = "; 'tick' is not a 'view fn'";
  const std::string fieldS = immutable("field 's'", "shared Node");
  // A field of a variable that owns its object leaves by `move`; of a
  // handle, in exchange.
  auto copied = [](const std::string &place, const std::string &ty) {
    const std::string root = place.substr(0, place.find('.'));
    // (Nothing is written through the frozen `ac`.)
    return "error: cannot copy '" + place + "' (a unique '" + ty + "'); " +
           (root == "ac"
                ? std::string()
                : "write 'move " + place + "' to take it (which ends '" + root +
                      "'), or ") +
           "declare the field 'shared " + ty + "'\n";
  };
  expectErrors(
      r,
      {(":10:3: " + fieldS + "; cannot assign to 'p.s.id'").c_str(),
       (":11:3: " + fieldS + tick).c_str(),
       (":12:3: " + copied("p.left", "Node")).c_str(),
       (":16:3: " +
        cannotStore("shared mutable Node", "variable 'rs'", "shared Node"))
           .c_str(),
       (":18:3: " + immutable("'s'", "shared Node") + field).c_str(),
       (":22:3: " + fieldS + "; cannot assign to 'sm.s.id'").c_str(),
       (":24:3: " + immutable("'sh'", "shared Pair") +
        "; cannot assign to 'sh.left.id'")
           .c_str(),
       (":26:3: " + fieldS + "; cannot assign to 'sh.s.id'").c_str(),
       (":28:3: " + frozen("'ac'", "Deep") + "; cannot assign to 'ac.left.id'")
           .c_str(),
       (":29:3: " + frozen("'ac'", "Deep") + tick).c_str(),
       (":30:3: " + copied("ac.left", "Node")).c_str(),
       (":32:3: " + copied("ac.left", "Node")).c_str()});
  // The unique and `shared mutable` fields written through a writable root
  // (lines 6 to 9, 20, 21), the `shared mutable` field through an immutable
  // one (25), the copies of a `shared mutable` and a `shared` field (14, 17)
  // and the locals a refused copy leaves (13, 31).
  expectCleanLines(r,
                   {":6:", ":7:", ":8:", ":9:", ":13:", ":14:", ":15:", ":17:",
                    ":19:", ":20:", ":21:", ":23:", ":25:", ":27:", ":31:"});
}

// `let t = s` (and `t: shared mutable = s`) takes its qualifier from the
// initializer: of a `shared mutable` reference it is `shared mutable`, so it
// is written through and copies on, but never becomes unique or `shared`; of
// a `shared` one it is `shared`, immutable; of a unique one (moved, as a
// unique one is) a unique one, written through, and leaving again only by
// `move`; of a frozen object another frozen reference; of a handle another
// handle, used as the first.
TEST(Qualifier, TheInferredQualifierIsTheInitializers) {
  auto r = semaCheck(R"(class Node { id: int; fn tick() { self.id += 1; } }
fn main() -> int {
  let s: shared mutable Node = Node(1);
  let t = s;
  t.id = 22;
  t.tick();
  let u: Node = t;
  let t2: shared mutable Node = t;
  t3: shared mutable = s;
  t3.id = 1;
  let r: shared Node = Node(2);
  let d = r;
  d.id = 3;
  let e: Node = d;
  let rr: shared Node = d;
  let cc = Node(4);
  let f = move cc;
  f.id = 5;
  let g: Node = f;
  let h: Node = move f;
  let sf: shared Node = move h;
  let ac: atomic Node = Node(8);
  let k = ac;
  k.id = 1;
  let kk: Node = k;
  let l: mutex Node = Node(9);
  let n = l;
  lock n as nn: inout { nn.id = 5; }
  let nu: Node = n;
  return t2.id + t3.id + rr.id + sf.id;
})");
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  const std::string field = "; cannot assign to its field 'id'";
  expectErrors(
      r,
      {(":7:3: " + cannotStore("shared mutable Node", "variable 'u'", "Node"))
           .c_str(),
       (":13:3: " + immutable("'d'", "shared Node") + field).c_str(),
       (":14:3: " + cannotStore("shared Node", "variable 'e'", "Node")).c_str(),
       (":19:3: " + cannotCopy("f", "Node")).c_str(),
       (":24:3: " + frozen("'k'", "Node") + field).c_str(),
       (":25:3: " + cannotStore("atomic Node", "variable 'kk'", "Node"))
           .c_str(),
       (":29:3: " + cannotStore("mutex Node", "variable 'nu'", "Node"))
           .c_str()});
  expectCleanLines(r, {":5:", ":6:", ":8:", ":9:", ":10:", ":12:", ":15:",
                       ":17:", ":18:", ":20:", ":21:", ":23:", ":27:", ":28:"});
}

// `self` is mutable in every method but a `view fn`: a `fn` assigns its
// fields (nested too), passes them to `inout` and calls any method, and
// `__init__` builds it the same way.  In a `view fn` each of those is
// refused, the message naming the method; a `view fn` reads and calls
// other `view fn`s.
TEST(Qualifier, SelfIsMutableOutsideAViewFn) {
  auto r = semaCheck(R"(class Inner { x: int; }
class Node {
  id: int;
  inner: Inner;
  fn tick() { self.id += 1; self.inner.x = 1; bump(self.id); grow(self.inner); self.tock(); }
  fn tock() { }
  view fn get() -> int { return self.id + self.peek(); }
  view fn peek() -> int { return self.inner.x; }
  view fn bad() -> int { self.id = 1; self.inner.x = 2; self.tick(); bump(self.id); grow(self.inner); return self.get(); }
}
impl Node { fn __init__(id: int) { self.id = id; self.inner = Inner(0); self.inner.x = id; self.tick(); } }
fn bump(n: inout int) { n += 1; }
fn grow(i: inout Inner) { i.x += 1; }
fn main() -> int {
  let n = Node(1);
  let m: Node = Node(2);
  m.tick();
  return n.get() + n.bad() + m.get();
})");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  const std::string self = ": error: 'self' is read-only in 'view fn bad'; ";
  expectErrors(
      r, {(":9:26" + self + "cannot assign to its field 'id'").c_str(),
          (":9:39" + self + "cannot assign to 'self.inner.x'").c_str(),
          (":9:57" + self + "'tick' is not a 'view fn'").c_str(),
          (":9:75" + self + "it cannot be passed to 'inout' parameter 'n'")
              .c_str(),
          (":9:90" + self + "it cannot be passed to 'inout' parameter 'i'")
              .c_str()});
  expectCleanLines(r, {":5:", ":7:", ":8:", ":11:", ":17:", ":18:"});
}

// A `match move` binding takes no qualifier: it owns the subject in the
// subject's form, so one of a unique subject reads, writes and calls any
// method, and one of a `shared` subject only reads.  A plain binding of a
// place says how it binds: an `inout` arm borrows a writable place that is
// not `let`, a `view` arm reads without a copy, and a bare arm of a place is
// refused -- it is the owning spelling, which only `match move` gives.
TEST(Qualifier, AMatchBindingFollowsItsSubject) {
  auto r = semaCheck(
      R"(class Node { id: int; fn tick() { self.id += 1; } view fn get() -> int { return self.id; } }
fn main() -> int {
  let n = Node(1);
  k = 0;
  match move n { x: Node { x.id = 1; x.tick(); k = x.get(); } }
  m: Node = Node(2);
  match move m { x: Node { x.id = 2; x.tick(); } }
  m = Node(3);
  match m { x: inout Node { x.id = 3; x.tick(); } }
  match m { x: view Node { k = k + x.get(); } }
  match m { x: Node { x.id = 6; k = k + x.get(); } }
  let o: Node? = Node(3);
  match move o { x: Node { x.id = 4; k = k + x.get(); } None { } }
  let sc: shared Node = Node(4);
  match move sc { x: shared Node { x.id = 7; x.tick(); } }
  let lm: Node = Node(5);
  match lm { x: inout Node { x.id = 6; } }
  return m.id + k;
})");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  const std::string x = immutable("'x'", "shared Node");
  expectErrors(
      r, {":11:13: error: 'x' binds part of 'm', which the 'match' reads: "
          "write 'x: view Node' to read it, or 'x: inout Node' to change it",
          (":15:36: " + x + "; cannot assign to its field 'id'").c_str(),
          (":15:46: " + x + "; 'tick' is not a 'view fn'").c_str()});
  // A `move` binding of a unique subject written and called (5, 7, 13), an
  // `inout` arm (9) and a `view` arm (10), and an `inout` arm of a `let`
  // subject (17), which takes the `let` with it: the object it names is its
  // own, and `lm.id` is written the same way without the arm.
  expectCleanLines(r, {":5:", ":7:", ":9:", ":10:", ":13:", ":17:"});
}

// An object held in a value (a struct field, an array element, a tuple
// element) is its own, not the variable's: `let` fixes the storage it names,
// and a field or an element holding a reference names the reference, never
// what it points at, so the object is written and its methods called through
// a `let` variable exactly as through one without.  What `let` keeps is the
// value's own storage -- its field, its element -- and what `inout` may
// rebind of it, each of which really does rewrite that storage.
TEST(Qualifier, ObjectsHeldInAValueAreTheirOwn) {
  auto r = semaCheck(R"(class Node { id: int; fn tick() { self.id += 1; } }
struct Pair { left: Node; n: int; }
fn grow(n: inout Node) { n.id = 2; }
fn main() -> int {
  let p = Pair(Node(1), 2);
  p.left.id = 2;
  p.left.tick();
  p.n = 3;
  grow(p.left);
  q = Pair(Node(1), 2);
  q.left.id = 3;
  q.n = 3;
  grow(q.left);
  let arr = [Node(1), Node(2)];
  arr[0].id = 4;
  arr[1].tick();
  arr[0] = Node(5);
  let t = (Node(1), 2);
  t.0.id = 5;
  t.0.tick();
  brr = [Node(1), Node(2)];
  brr[0].id = 6;
  brr[1].tick();
  u = (Node(1), 2);
  u.0.id = 7;
  u.0.tick();
  return p.left.id + q.n + arr[0].id + t.0.id + brr[0].id + u.0.id;
})");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  expectErrors(
      r, {":8:3: error: 'p' is declared with 'let'; its fields are part of "
          "its value and cannot be assigned",
          ":9:8: error: 'p' is declared with 'let' and cannot be passed to "
          "'inout' parameter 'n'",
          ":17:3: error: 'arr' is declared with 'let'; its elements are part "
          "of its value and cannot be assigned"});
  // The object writes: through the `let` half (6, 7, 15, 16, 19, 20) and
  // the half without it (11, 12, 13, 22, 23, 25, 26) alike.
  expectCleanLines(r, {":6:", ":7:", ":11:", ":12:", ":13:", ":15:", ":16:",
                       ":19:", ":20:", ":22:", ":23:", ":25:", ":26:"});
}

// A `let` subject lends its storage to an `inout` arm as a `let` of its
// own, so a tagged union's payload is reached the way a struct's field is:
// the objects it points to are their own and the arm writes them, while the
// payload's own storage stays frozen and the blame for it names the
// subject, no `let` having been written on the binding.  A borrow arm is
// unchanged, and so is a subject without `let`.
TEST(Qualifier, AnArmOfALetUnionReachesWhatItsPayloadPointsTo) {
  auto r = semaCheck(
      R"(class Conn { sent: int; fn tick() { self.sent += 1; } }
enum State { Idle, Live(c: Conn), Count(k: int) }
fn main() -> int {
  let st = State::Live(Conn(0));
  match st {
    a: inout Live {
      a.c.sent = 1;
      a.c.tick();
      a.c = Conn(9);
    }
    b: inout Count { b.k = 2; }
    Idle { }
  }
  let bt = State::Live(Conn(0));
  match bt {
    d: Live { d.c.sent = 3; }
    _ { }
  }
  ct = State::Live(Conn(0));
  match ct {
    e: inout Live {
      e.c.sent = 4;
      e.c = Conn(5);
    }
    _ { }
  }
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  const std::string frozen = letFields("st");
  expectErrors(r, {(":9:7: " + frozen).c_str(), (":11:22: " + frozen).c_str(),
                   ":16:5: error: 'd' binds part of 'bt', which the 'match' "
                   "reads: write 'd: view Live' to read it, or "
                   "'d: inout Live' to change it"});
  // The object's own writes, through the `let` (7, 8) and without it (22),
  // and the payload's own storage where no `let` holds it (23).
  expectCleanLines(r, {":7:", ":8:", ":22:", ":23:"});
}

// The copy rule: a move-only value read from a place (a unique reference, or
// a struct holding one) flows into an owning slot (a variable, a parameter,
// the result) only by `move`, and `[v; n]` copies it; a field leaves by
// `mem::replace` (or `mem::take`, where it is optional).  A `shared`
// reference, a handle, a value of Copyable parts, a temporary, a `view`
// argument and a returned local (a `return` moves it) are fine.
TEST(Qualifier, CopyRule) {
  auto ok = semaCheck(R"(class Node { id: int; }
class Owned { left: Node; }
impl Owned { fn __init__(l: Node) { self.left = move l; } }
struct Point { x: int; y: int; }
fn make() -> Node { let n = Node(1); return move n; }
fn make2() -> Node { let n = Node(1); return n; }
fn byValue(n: Node) -> Node { return n; }
fn take(n: Node) -> int { return n.id; }
fn takeShared(n: shared Node) -> int { return n.id; }
fn takeAtomic(n: atomic Node) -> int { return n.id; }
fn look(n: view Node) -> int { return n.id; }
fn main() -> int {
  let a = Node(2);
  let m: Node = Node(3);
  let s: shared Node = Node(4);
  let t = s;
  let sm: shared mutable Node = Node(5);
  let sm2 = sm;
  let ac: atomic Node = Node(6);
  let ac2 = ac;
  let l: mutex Node = Node(7);
  let l2 = l;
  let p = Point(1, 2);
  let q = p;
  let o = Owned(Node(8));
  n = takeShared(s) + takeAtomic(ac) + look(a) + look(m) + look(s) + a.id + m.id + o.left.id + q.x + t.id + sm2.id + ac2.id;
  n = n + take(move a) + take(move m) + take(Node(9)) + take(Node(10)) + make().id + make2().id + byValue(Node(14)).id;
  let arr = [Point(1, 2); 3];
  let b = Node(11);
  let bs: shared Node = move b;
  let c = Node(12);
  let ca: atomic Node = move c;
  let d: Node = Node(13);
  let dm: shared mutable Node = move d;
  lock l2 as held: view { n = n + held.id; }
  return n + arr[0].x + bs.id + ca.id + dm.id;
})");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  EXPECT_EQ(ok.ErrorCount, 0u) << ok.Diagnostics;

  const std::string copies = R"(class Node { id: int; }
struct Holder { n: Node; k: int; }
impl Holder { fn __init__(n: Node, k: int) { self.n = move n; self.k = k; } }
fn make() -> Node { let n = Node(1); return n; }
fn take(n: Node) -> int { return n.id; }
fn main() -> int {
  let a = Node(2);
  let b = a;
  n = take(a);
  let h = Holder(Node(3), 1);
  let h2 = h;
  let k = h.n;
  let arr = [Node(4); 3];
  let m: Node = Node(5);
  let md = m;
  let sm: shared mutable Node = m;
  let ac: atomic Node = a;
  return n + b.id + h2.k + k.id + arr[0].id + md.id + sm.id + ac.id + make().id;
})";
  auto r = semaCheck(copies);
  // `[Node(4); 3]` makes a node for each element, no copy.
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  const char *const kUnique =
      "error: cannot copy 'a' (a unique 'Node'); write 'move a' to transfer "
      "it, or declare it 'shared Node'";
  const std::string kM = cannotCopy("m", "Node");
  expectErrors(
      r, {(":8:3: " + std::string(kUnique)).c_str(),
          (":9:12: " + std::string(kUnique)).c_str(),
          ":11:3: error: cannot copy 'h': 'Holder' holds move-only field 'n' "
          "('Node'); write 'move h' to transfer it",
          ":12:3: error: cannot copy 'h.n' (a unique 'Node'); write 'move "
          "h.n' to take it (which ends 'h'), or declare the field 'shared "
          "Node'",
          (":15:3: " + kM).c_str(), (":16:3: " + kM).c_str(),
          (":17:3: " + std::string(kUnique)).c_str()});
}

// `mut` is no word of the language: a field, a parameter and a local take
// the name, and where a type is written it is a name like any other.
TEST(Qualifier, MutIsAnOrdinaryName) {
  auto ok = semaCheck(R"(class Node { mut: int; }
fn twice(mut: int) -> int { return mut * 2; }
fn main() -> int {
  let mut = 2;
  let n = Node(mut);
  return twice(n.mut);
}
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;

  auto type = semaCheck(R"(class Node { n: int; }
fn main() -> int {
  x: mut = Node(1);
  return 0;
}
)");
  EXPECT_EQ(type.ErrorCount, 1u) << type.Diagnostics;
  expectErrors(type,
               {":3:3: error: variable 'x' has unknown class type 'mut'\n"});
}

// An override's message spells both signatures in their forms (#552): the
// base's as it declares them, so it never reads as if the base had the
// override's forms.  A plain `view` parameter overrides one of a type
// argument's form, as it takes what any `view` takes.
TEST(Qualifier, AnOverrideIsSpelledInItsForms) {
  auto r = semaCheck(R"(class Node { id: int; }
class Base {
  n: shared Node;
  fn get() -> shared Node { return self.n; }
  fn put(x: shared Node) { }
  fn two(x: shared Node) { }
}
class D extn Base {
  fn get() -> Node { return Node(1); }
  fn put(x: Node) { }
  fn two(x: shared Node, y: int) { }
}
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  for (const char *d :
       {"9:3: error: override of 'Base.get() -> shared Node' takes and gives "
        "the forms it does: its result is 'Node', not 'shared Node'",
        "10:3: error: override of 'Base.put(shared Node) -> void' takes and "
        "gives the forms it does: its parameter 'x' is 'Node', not 'shared "
        "Node'",
        "11:3: error: override of 'Base.two(shared Node) -> void' has "
        "incompatible signature 'D.two(shared Node, int) -> void'"})
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  auto views = semaCheck(R"(class Node { id: int; }
class Base<A> { fn take(x: view A) -> int { return 1; } }
class D extn Base<shared Node> { fn take(x: view Node) -> int { return x.id; } }
class E extn Base<shared mutable Node> {
  fn take(x: view Node) -> int { return x.id; }
}
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(views.Ok) << views.Diagnostics;
  // A borrow that keeps a copy does not override one that lends no form.
  auto keeps = semaCheck(R"(class Node { id: int; }
class Base { fn take(x: view Node) -> int { return 1; } }
class Mid<A> extn Base { fn take(x: view A) -> int { return 2; } }
fn main() -> int {
  m = Mid<shared Node>();
  return 0;
}
)");
  EXPECT_FALSE(keeps.Ok);
  EXPECT_NE(keeps.Diagnostics.find("its parameter 'x' is 'shared Node', not "
                                   "'Node'"),
            std::string::npos)
      << keeps.Diagnostics;
  // A borrowed result lends its form, which a caller through the base may
  // copy as another owner: a plain one does not meet a `shared` one.
  auto lends = semaCheck(R"(class Node { id: int; }
class Base<A> {
  v: A;
  view fn get() -> view A { return self.v; }
}
class D extn Base<shared Node> {
  view fn get() -> view Node { return Node(1); }
}
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(lends.Ok);
  EXPECT_NE(lends.Diagnostics.find("its result is 'Node', not 'shared Node'"),
            std::string::npos)
      << lends.Diagnostics;
  // A result passed another way is the modes' error alone.
  auto modes = semaCheck(R"(class Node { id: int; }
class Base<A> {
  v: A;
  view fn get() -> view A { return self.v; }
}
class D extn Base<shared Node> {
  view fn get() -> Node { return Node(1); }
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(modes.ErrorCount, 1u) << modes.Diagnostics;
  EXPECT_EQ(modes.Diagnostics.find("forms it does"), std::string::npos)
      << modes.Diagnostics;
}
