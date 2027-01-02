// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: a value held in memory (a struct, a tuple, a fixed-size
// array, a tagged union) is the value it had where it was evaluated
// (docs/language/02-basics.md, "Evaluation order").  Passed by address, its
// callee copies it (or reads it where it is) only once the later arguments
// have run, and `==` compares only once its right operand has; an operand
// after it that writes its storage, through an `edit` argument, a struct's
// method that may change it, or a call given the object it is in or a
// closure that reaches it, must not change the value used.  Each program
// runs as the driver runs one (the moves at last use, the lending and the
// reference-count elimination) and without the passes, under the tracking
// allocator: the copy the caller takes is released once it is used.  The
// objects a later call is given are `shared`, so the caller still
// reads them; a Named's name is a `shared view Str`, so a Named copies.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

#include <string>

using namespace paykan;
using namespace paykan::test;

namespace {

/// The declarations every program here shares.
const std::string kPrelude = R"(import ::io;
struct P { a: int; }
struct Named { name: shared view Str; n: int; }
class C { p: P; named: Named; n: int; t: (int, int); }
fn first(p: P, x: int) -> int => p.a;
fn reset(c: shared C) -> int {
  c.p = P(9);
  c.named = Named("z" + Str(9), 9);
  c.t = (9, 9);
  return 0;
}
fn bump(p: edit P) -> int { p = P(9); return 0; }
fn bumpT(t: edit (int, int)) -> int { t = (9, 9); return 0; }
fn fresh() -> C => C(P(1), Named("a" + Str(1), 1), 1, (1, 2));
)";

/// Run @p body (the rest of the program, after kPrelude) with and without
/// the driver's passes: each run prints @p expected and frees everything.
void expectOutput(const char *label, const std::string &body,
                  const std::string &expected) {
  const std::string source = kPrelude + body;
  {
    LeakGuard g;
    pir::Statistics stats;
    auto r = compilePassesAndRun(source, stats);
    ASSERT_TRUE(r.CompileOk) << label << ": " << r.StdErr;
    EXPECT_EQ(r.ExitCode, 0) << label << ": " << r.StdErr;
    EXPECT_EQ(r.StdOut, expected) << label;
    g.expectNoLeaks(label);
  }
  LeakGuard g;
  auto r = compileAndRun(source);
  ASSERT_TRUE(r.CompileOk) << label << ": " << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << label << ": " << r.StdErr;
  EXPECT_EQ(r.StdOut, expected) << label << " (no passes)";
  g.expectNoLeaks(label);
}

} // namespace

// The three shapes of the finding: a struct read through an object that a
// later argument's call replaces, a local a later `edit` argument
// replaces, and the left operand of `==`.
TEST(EvalOrder, MemArgumentIsTheValueRead) {
  expectOutput("field", R"(fn main() -> int {
  c: shared = fresh();
  io::println(Str(first(c.p, reset(c))));
  p = P(1);
  io::println(Str(first(p, bump(p))));
  q = P(1);
  io::println(Str(q == P(bump(q) + 9)));
  q = P(1);
  io::println(Str(q != P(bump(q) + 9)));
  c = fresh();
  io::println(Str(c.p == P(reset(c) + 9)));
  return 0;
})",
               "1\n1\nFalse\nTrue\nFalse\n");
}

// A tuple, a fixed-size array and a tagged union, through `edit`.
TEST(EvalOrder, EveryValueHeldInMemory) {
  expectOutput("kinds", R"(enum E { A(n: int), B }
fn firstT(t: (int, int), x: int) -> int => t.0;
fn firstA(a: [int; 3], x: int) -> int => a[0];
fn bumpA(a: edit [int; 3]) -> int { a = [9, 9, 9]; return 0; }
fn tag(e: E, x: int) -> Str => e.toString();
fn bumpE(e: edit E) -> int { e = E::B; return 0; }
fn main() -> int {
  t = (1, 2);
  io::println(Str(firstT(t, bumpT(t))));
  a = [1, 2, 3];
  io::println(Str(firstA(a, bumpA(a))));
  e = E::A(1);
  io::println(tag(e, bumpE(e)));
  e = E::A(1);
  io::println(Str(e == (if bumpE(e) == 0 then E::B else E::B)));
  c: shared = fresh();
  io::println(Str(firstT(c.t, reset(c))));
  t = (1, 2);
  io::println(Str(t == (bumpT(t) + 1, 2)));
  return 0;
})",
               "1\n1\nA(n: 1)\nFalse\n1\nTrue\n");
}

// Through a function value: `g(c.p, k())`, a closure that reaches the object,
// and `h(t, bump(t))`; and a function value held in a field.
TEST(EvalOrder, FunctionValueCalls) {
  expectOutput("function values",
               R"(fn firstT(t: (int, int), x: int) -> int => t.0;
class Holder { f: (P, int) -> int; }
fn main() -> int {
  c: shared = fresh();
  g = first;
  k = fn() -> int => reset(c);
  io::println(Str(g(c.p, k())));
  h = firstT;
  t = (1, 2);
  io::println(Str(h(t, bumpT(t))));
  c = fresh();
  io::println(Str(first(c.p, k())));
  o = Holder(first);
  c = fresh();
  io::println(Str(o.f(c.p, reset(c))));
  return 0;
})",
               "1\n1\n1\n1\n");
}

// A method's arguments, a constructor's (of a class and of a struct, which
// take a value held in memory by address), `__super__`'s, and the receiver
// of a struct's `view fn`, which a later call writes through the object it
// is in (an `edit` argument writing it is an error); a method that may
// change `self` runs on the receiver's storage, as an `edit` argument
// does.
TEST(EvalOrder, MethodsConstructorsAndReceivers) {
  expectOutput("methods", R"(class Reader {
  base: int;
  view fn first(p: P, x: int) -> int => p.a + self.base;
}
struct Counter { k: int; }
impl Counter {
  view fn get(x: int) -> int => self.k;
  fn take(x: int) -> int => self.k;
}
fn bumpCounter(c: edit Counter) -> int { c = Counter(9); return 0; }
class Counted { k: Counter; }
fn recount(c: shared Counted) -> int { c.k = Counter(9); return 0; }
class Shown { p: P; x: int; }
struct Made { p: P; x: int; }
class Base { p: P; }
impl Base { fn __init__(p: P, x: int) { self.p = p; } }
class Derived extn Base { y: int; }
impl Derived {
  fn __init__(c: shared C) {
    __super__(c.p, reset(c));
    self.y = 0;
  }
}
struct Pair { p: P; q: P; }
impl Pair { fn bumpQ() -> int { self.q = P(7); return 0; } }
fn main() -> int {
  r = Reader(0);
  c: shared = fresh();
  io::println(Str(r.first(c.p, reset(c))));
  counted: shared = Counted(Counter(1));
  io::println(Str(counted.k.get(recount(counted))));
  k = Counter(1);
  io::println(Str(k.take(bumpCounter(k))));
  c = fresh();
  io::println(Str(Shown(c.p, reset(c)).p.a));
  c = fresh();
  io::println(Str(Made(c.p, reset(c)).p.a));
  c = fresh();
  io::println(Str(Derived(c).p.a));
  pair = Pair(P(1), P(2));
  io::println(Str(first(pair.q, pair.bumpQ())));
  return 0;
})",
               "1\n1\n9\n1\n1\n1\n2\n");
}

// A `view` parameter and a slice are given the value read, when a later
// call writes it through the object it is in (an `edit` argument writing
// it is an error), and so is an argument nested in another call's
// arguments, or given through an `edit` result.
TEST(EvalOrder, ViewsSlicesAndNesting) {
  expectOutput("views", R"(fn look(p: view P, x: int) -> int => p.a;
fn total(xs: view [int], x: int) -> int => xs[0] + xs[2];
class Arr { a: [int; 3]; }
fn resetArr(h: shared Arr) -> int { h.a = [9, 9, 9]; return 0; }
fn apply(f: () -> int) -> int => f();
struct Slot { p: P; q: P; }
impl Slot { fn slot() -> edit P { return self.p; } }
fn main() -> int {
  c: shared = fresh();
  io::println(Str(look(c.p, reset(c))));
  h: shared = Arr([1, 2, 3]);
  io::println(Str(total(h.a, resetArr(h))));
  c = fresh();
  io::println(Str(first(c.p, first(c.p, reset(c)))));
  c = fresh();
  io::println(Str(first(c.p, apply(fn() -> int => reset(c)))));
  s = Slot(P(1), P(2));
  io::println(Str(first(s.slot(), bump(s.p))));
  return 0;
})",
               "1\n4\n1\n1\n1\n");
}

// A slice parameter passed on to another sees the elements read too, when a
// later argument writes them: copied by its length, which only the running
// program knows, its references kept and let go of after the call, through
// a function, a method, a constructor and a function value alike.
TEST(EvalOrder, ASlicePassedOnIsTheValueRead) {
  expectOutput("slices", R"(class A { xs: [int; 3]; ss: [Str; 3]; }
class K {
  n: int;
  view fn pick(ss: view [Str], x: int) -> Str => ss[2] + "";
}
class Kept { s: Str; }
impl Kept { fn __init__(ss: view [Str], x: int) { self.s = ss[1] + ""; } }
fn total(xs: view [int], x: int) -> int => xs[0] + xs[1] + xs[2];
fn names(ss: view [Str], x: int) -> Str => ss[0] + ss[2];
fn resetA(a: shared A) -> int {
  a.xs = [9, 9, 9];
  a.ss = ["z" + Str(1), "z" + Str(2), "z" + Str(3)];
  return 0;
}
fn ints(xs: view [int], a: shared A) -> int => total(xs, resetA(a));
fn strs(ss: view [Str], a: shared A) -> Str => names(ss, resetA(a));
fn method(ss: view [Str], a: shared A) -> Str => K(0).pick(ss, resetA(a));
fn made(ss: view [Str], a: shared A) -> Str => Kept(ss, resetA(a)).s;
fn value(ss: view [Str], a: shared A) -> Str {
  f = names;
  return f(ss, resetA(a));
}
fn freshA() -> A => A([1, 2, 3], ["a" + Str(1), "b", "c" + Str(3)]);
fn main() -> int {
  a: shared = freshA();
  io::println(Str(ints(a.xs, a)));
  a = freshA();
  io::println(strs(a.ss, a));
  a = freshA();
  io::println(method(a.ss, a));
  a = freshA();
  io::println(made(a.ss, a));
  a = freshA();
  io::println(value(a.ss, a) + " " + a.ss[0]);
  return 0;
})",
               "6\na1c3\nc3\nb\na1c3 z1\n");
}

// The copy holds its own references: what a later call lets go of from the
// storage stays alive until the callee has used the copy, and the copy's
// references are released after the call.
TEST(EvalOrder, CopyKeepsItsReferences) {
  expectOutput("references",
               R"(fn label(v: Named, x: int) -> Str => v.name + Str(v.n);
fn bumpNamed(v: edit Named) -> int { v = Named("y" + Str(8), 8); return 0; }
fn main() -> int {
  c: shared = fresh();
  io::println(label(c.named, reset(c)));
  v = Named("b" + Str(2), 2);
  io::println(label(v, bumpNamed(v)));
  c = fresh();
  io::println(Str(c.named == Named("a" + Str(1), reset(c) + 1)));
  io::println(c.named.name);
  return 0;
})",
               "a11\nb22\nTrue\nz9\n");
}

// What worked before still does: a number or a string is read where it is
// evaluated, a deeper chain whose object a call replaces keeps the object
// it read from, and a later call that writes another part, or nothing the
// argument is in, leaves the value alone.
TEST(EvalOrder, ControlsThatAlreadyWorked) {
  expectOutput("controls", R"(class D { c: C; }
fn firstN(n: int, x: int) -> int => n;
fn shout(s: edit Str) -> Str { s = s + "!"; return s.clone(); }
fn swapIn(d: shared D) -> int { d.c = fresh(); d.c.p = P(5); return 0; }
fn bumpN(n: edit int) -> int { n = 9; return 0; }
fn reads(c: view C) -> int => c.p.a;
struct Pair { p: P; q: P; }
fn main() -> int {
  c = fresh();
  io::println(Str(firstN(c.n, bumpN(c.n))));
  s = "hi";
  io::println(s + shout(s));
  d: shared = D(fresh());
  io::println(Str(first(d.c.p, swapIn(d))));
  pair = Pair(P(1), P(2));
  io::println(Str(first(pair.q, bump(pair.p))));
  c = fresh();
  io::println(Str(first(c.p, bumpN(c.n))));
  c = fresh();
  io::println(Str(first(c.p, reads(c))));
  p = P(1);
  io::println(Str(bump(p) + first(p, 0)));
  return 0;
})",
               "1\nhihi!\n1\n2\n1\n1\n9\n");
}

// The left operand of `==` that takes its type from the right one (a tuple
// literal, a generic enum's variant) is typed after it, and runs first: it
// reads a variable that the right one then moves, and the comparison is of
// the value it read.
TEST(EvalOrder, TheLeftOfEqualityReadsBeforeTheRightMoves) {
  expectOutput("equality", R"(class Job { n: int; }
enum Pair<A, B> { Left(a: A), Right(b: B) }
fn tupMove(j: Job) -> (int, int) => (j.n, 1);
fn leftMove(j: Job) -> Pair<int, Str> => Pair::Left(j.n + 1);
fn main() -> int {
  a = Job(1);
  io::println(Str((a.n, 1) == tupMove(move a)));
  b = Job(2);
  io::println(Str(Pair::Left(b.n) == leftMove(move b)));
  return 0;
})",
               "True\nFalse\n");
}

// `target op= e` evaluates its target once (#484): the index, the call a
// receiver is the result of and an array or a struct that is one, each run
// once, and the element or the field they name is read, combined and
// written.  An element of a `Str` array, a fresh object's field and a
// temporary struct's are written as an `int`'s is.
TEST(EvalOrder, ACompoundAssignmentEvaluatesItsTargetOnce) {
  expectOutput("compound", R"(class Counter {
  k: int;
  fn next() -> int {
    self.k = self.k + 1;
    return self.k - 1;
  }
}
class Cell { n: int; s: Str; }
struct Qy { y: int; }
struct Pt { x: int; q: Qy; }
class Holder {
  a: shared Cell;
  b: shared Cell;
  calls: int;
  fn get(i: int) -> shared Cell {
    self.calls = self.calls + 1;
    return if i == 0 then self.a else self.b;
  }
}
fn mk(c: edit int) -> Pt { c = c + 1; return Pt(1, Qy(5)); }
fn mkCell(c: edit int) -> Cell { c = c + 1; return Cell(c, "x"); }
fn main() -> int {
  c = Counter(0);
  xs: [int; 3] = [100, 200, 300];
  xs[c.next()] += 1;
  io::println(Str(xs[0]) + " " + Str(xs[1]) + " " + Str(xs[2]) + " " + Str(c.k));
  ss: [Str; 2] = ["a", "b"];
  ss[c.next() - 1] += "z";
  io::println(ss[0] + " " + ss[1] + " " + Str(c.k));
  h = Holder(Cell(1, "p"), Cell(2, "q"), 0);
  h.get(c.next() - 2).n *= 10;
  h.get(1).s += "!";
  io::println(Str(h.a.n) + " " + Str(h.b.n) + " " + h.b.s + " " + Str(h.calls) + " " + Str(c.k));
  grid: [[int; 2]; 2] = [[1, 2], [3, 4]];
  grid[c.next() - 3][c.next() - 3] *= 3;
  io::println(Str(grid[0][1]) + " " + Str(grid[1][0]) + " " + Str(c.k));
  ps: [Pt; 2] = [Pt(1, Qy(1)), Pt(2, Qy(2))];
  ps[c.next() - 5].q.y -= 7;
  ps[c.next() - 5].x -= 7;
  io::println(Str(ps[0].q.y) + " " + Str(ps[1].q.y) + " " + Str(ps[0].x) + " " + Str(ps[1].x) + " " + Str(c.k));
  n = 0;
  mk(n).x += 1;
  mk(n).q.y += 1;
  mkCell(n).n += 1;
  mkCell(n).s += "y";
  io::println(Str(n));
  i = 0;
  xs[i] += 5;
  xs[i] = xs[i] + c.next();
  io::println(Str(xs[0]) + " " + Str(c.k));
  return 0;
})",
               "101 200 300 1\naz b 2\n10 2 q! 2 3\n6 3 5\n-6 2 1 -5 "
               "7\n4\n113 8\n");
}

// An operand read before a later operand moves its variable keeps the value
// it read (#425): the read takes a reference of its own, released once the
// operator has used it, so the callee given the moved value does not free
// what the operator then reads.  A string read is a string of its own, as
// the callee owns the moved one and may change it in place.  Every local's
// form, a by-value parameter, an optional, a field reached through the
// variable, and the left operand of `==` (a string's, an object's `equals`).
TEST(EvalOrder, AReadBeforeAMoveOfItsVariableKeepsItsValue) {
  expectOutput(
      "moved", R"(class Job {
  name: Str;
  view fn equals(o: Obj) -> bool {
    match o {
      j: view Job { return self.name == j.name; }
      _ { return False; }
    }
  }
}
fn drop(s: Str) -> Str { return "|"; }
fn same(s: Str) -> Str { return "12xyz"; }
fn dropShared(s: shared view Str) -> Str { return "|"; }
fn dropOpt(s: Str?) -> Str? { return "12xyz"; }
fn keep(j: Job) -> Str { return "|"; }
fn twin(j: Job) -> Job { return Job("12xyz"); }
fn param(b: Str) -> Str { return b + drop(move b); }
fn main() -> int {
  let b = Str(12) + "xyz";
  io::println(b + drop(move b));
  let e = Str(12) + "xyz";
  io::println(Str(e == same(move e)));
  x = Str(12) + "xyz";
  x += drop(move x);
  io::println(x);
  let s: shared view Str = Str(12) + "xyz";
  io::println(s + dropShared(move s));
  io::println(param(Str(12) + "xyz"));
  let o: Str? = Str(12) + "xyz";
  io::println(Str(o == dropOpt(move o)));
  let j = Job(Str(12) + "xyz");
  io::println(j.name + keep(move j));
  let k = Job(Str(12) + "xyz");
  io::println(Str(k == twin(move k)));
  let l = Job(Str(12) + "xyz");
  io::println(drop(l.name + keep(move l)) + "~");
  return 0;
})",
      "12xyz|\nTrue\n12xyz|\n12xyz|\n12xyz|\nTrue\n12xyz|\nTrue\n|~\n");
}

// A store into a field of an object the value moves (#425): the object read
// first is held until the store, and dies after it, with the value stored
// (docs/language/02-basics.md, "Evaluation order": the place assigned is
// evaluated before the value).  So for a compound assignment, a field
// reached through the variable, and a field that is itself moved.
TEST(EvalOrder, AStoreIntoAnObjectTheValueMovesWritesItBeforeItDies) {
  expectOutput("store", R"(class Job {
  n: int;
  fn __deinit__() { io::println("deinit " + Str(self.n)); }
}
class Box2 { b: Job; }
fn consume(j: Job) -> int { return j.n + 10; }
fn box(b: Box2) -> int { return b.b.n + 10; }
fn main() -> int {
  a = Job(1);
  a.n = consume(move a);
  b = Job(1);
  b.n += consume(move b);
  c = Job(1);
  c.n = c.n + consume(move c);
  d = Box2(Job(1));
  d.b.n = consume(move d.b);
  e = Box2(Job(2));
  e.b.n = box(move e);
  io::println("done");
  return 0;
})",
               "deinit 11\ndeinit 12\ndeinit 12\ndeinit 11\ndeinit 12\ndone\n");
}

// The read before the move is a value of its own, whatever the callee does
// to what it was given (#425): a literal's string and one made at run time
// agree, and so do a string field of a struct and of an object, read
// through the variable moved or through the field moved.  So is a read
// before a call given the string to change (an `edit` argument, a method
// changing its object's field, AStringReadIsNotChangedInPlaceByALaterCall).
// An `edit` argument whose variable a later operand moves names the string
// the move hands on.
TEST(EvalOrder, AReadBeforeAMoveIsNotChangedByTheCallee) {
  expectOutput("changed", R"(struct S { name: Str; }
class Job { name: Str; }
class Cl { name: Str; fn bang() -> Str { self.name.concat("!"); return "|"; } }
class Two { b: Job; }
struct Hold { j: Job; }
fn own(s: Str) -> Str { s.concat("~"); return s; }
fn lit() -> Str { return "lit"; }
fn rename(s: S) -> Str { s.name.concat("!"); return "|"; }
fn renameJ(j: Job) -> Job { j.name.concat("!"); return j; }
fn grow(s: edit Str) -> Str { s.concat("+"); return "|"; }
fn show(j: Job) -> Str { return j.name.clone(); }
fn main() -> int {
  let a = lit();
  io::println(a + own(move a));
  let b = Str(12) + "x";
  io::println(b + own(move b));
  let s = S(Str(12) + "xyz");
  io::println(s.name + rename(move s));
  let j = Job(Str(12) + "xyz");
  io::println(j.name + renameJ(move j).name);
  d = Two(Job(Str(12) + "xyz"));
  io::println(d.b.name + renameJ(move d.b).name);
  h = Hold(Job(Str(12) + "xyz"));
  io::println(h.j.name + renameJ(move h.j).name);
  x = Job(Str(12) + "xyz");
  io::println(grow(x.name) + show(move x));
  t = "lit";
  io::println(t + grow(t));
  c = Cl("lit");
  io::println(c.name + c.bang());
  return 0;
})",
               "litlit~\n12x12x~\n12xyz|\n12xyz12xyz!\n12xyz12xyz!\n"
               "12xyz12xyz!\n|12xyz+\nlit|\nlit|\n");
}

// A string read before a call that may append to it in place (`concat`) is
// the text it had where it was read (docs/language/02-basics.md,
// "Evaluation order"): an operand of `+` or `==` (or what `equals` is
// called on), or an argument, read from
// a variable, a struct's field, an element or an object's field, whether
// the call is given it to change, the value or object it is in, or reaches
// it through a `shared` name of its own.  What `concat` is called on, and
// what an `edit` parameter is given, are places, changed where they are.
// A read after the call sees the change.
TEST(EvalOrder, AStringReadIsNotChangedInPlaceByALaterCall) {
  expectOutput("in place", R"(struct Q { x: int; name: Str; }
impl Q {
  fn grow() -> Str { self.name.concat("!"); return "x"; }
}
class O { name: Str; }
class S { name: shared Str; }
fn app(s: edit Str) -> Str { s.concat("!"); return "x"; }
fn same(s: edit Str) -> Str { s.concat("!"); return "a"; }
fn bumpQ(q: edit Q) -> int { q.name.concat("!"); return 1; }
fn viaParam(s: edit Str) -> Str { return s + app(s); }
fn touch(o: shared O) -> Str { o.name.concat("!"); return "x"; }
fn touchA(o: shared O) -> Str { o.name.concat("!"); return "a"; }
fn alias(o: shared S) -> Str { t = o.name; t.concat("!"); return "x"; }
fn put(s: edit Str, t: Str) { s.concat(move t); }
fn pair(a: view Str, b: Str) -> Str { return a + b; }
fn main() -> int {
  s = "a";
  io::println(s + app(s));
  s = "a";
  io::println(Str(s == same(s)));
  q = Q(1, "a");
  io::println(q.name + app(q.name));
  q = Q(1, "a");
  io::println(q.name + Str(bumpQ(q)));
  xs: [Str; 2] = ["a", "b"];
  io::println(xs[0] + app(xs[0]) + xs[1]);
  s = "a";
  io::println(viaParam(s) + " " + s);
  o = O("a");
  io::println(o.name + app(o.name));
  r = Q(1, "a");
  io::println(r.name + r.grow());
  s = "a";
  io::println(s + app(s) + s);
  let so: shared = O("a");
  io::println(so.name + touch(so));
  io::println(pair(so.name, touch(so)));
  let sa: shared = S("a");
  io::println(sa.name + alias(sa));
  let ip: shared = O("a");
  ip.name.concat(touch(ip));
  io::println(ip.name);
  let ep: shared = O("a");
  put(ep.name, touch(ep));
  io::println(ep.name);
  s = "a";
  io::println(Str(s.equals(same(s))));
  let eq: shared = O("a");
  io::println(Str(eq.name.equals(touchA(eq))));
  let tc: shared = O("c");
  let cc = tc.name.len() > 0;
  (if cc then tc.name else eq.name).concat(touch(tc));
  io::println(tc.name);
  return 0;
})",
               "ax\nTrue\nax\na1\naxb\nax a!\nax\nax\naxa!\nax\na!x\n"
               "ax\na!x\na!x\nTrue\nTrue\nc!x\n");
}

// The same when the call reaches the string through another name: a
// `shared` parameter given the string or a `shared` name for it, a copy of
// a struct whose field shares it, another name for the object it is in, an
// object it is given while the string is what an `edit` parameter names,
// an array or a tuple of `shared` strings (or a name the callee gives its
// element, by destructuring or in a `match` arm, as a name of its own
// elsewhere too), read through an element, a field or a call's result, a
// callee appending through one it calls, a `view` argument or parameter,
// an optional string, a struct a call returns or names (`-> edit`), and a
// function value appending to a field its object's
// `__init__` alone stores.  A compound assignment's target, `Str(s)` and a
// conditional's branch are read before the call too.  What a `shared`
// parameter is given is the string itself, which the callee appends to.
TEST(EvalOrder, AStringReadIsNotChangedInPlaceThroughAnotherName) {
  expectOutput("another name", R"(class O { name: Str; }
struct Q { name: shared Str; }
fn app(s: edit Str) -> Str { s.concat("!"); return "x"; }
fn viaParam(s: shared Str) -> Str { s.concat("!"); return "x"; }
fn viaC(s: shared Str) -> Str { s.concat("!"); return "c"; }
fn viaQ(q: Q) -> Str { q.name.concat("!"); return "x"; }
fn touch(o: shared O) -> Str { o.name.concat("!"); return "x"; }
fn both(s: edit Str, o: shared O) -> Str { return s + touch(o); }
fn keep(x: shared Str, y: Str) -> Str { x.concat(move y); return "k"; }
fn viaArr(xs: [shared Str; 2]) -> Str { xs[0].concat("!"); return "x"; }
fn viaTup(t: (shared Str, int)) -> Str { t.0.concat("!"); return "x"; }
fn viaDes(t: (shared Str, int)) -> Str { e, n = t; e.concat("!"); return "x"; }
class SF { name: shared Str; }
fn touchF(o: shared SF) -> Str { o.name.concat("!"); return "y"; }
fn mkF(s: shared SF) -> shared SF { return s; }
struct QF { name: shared Str; }
impl QF {
  fn grow() -> Str { self.name.concat("!"); return "x"; }
}
fn viaTouch(o: shared O) -> Str { return touch(o); }
fn viaDecl(s: shared SF) -> Str { t: shared Str = s.name; t.concat("!"); return "x"; }
fn viaTwice(s: shared SF, c: bool) -> Str {
  if c {
    t: Str = "own";
    t.concat("!");
  } else {
    t, n = (s.name, 1);
    t.concat("!");
  }
  return "x";
}
fn pairV(a: view Str, b: Str) -> Str { return a + b; }
fn viewed(s: view Str, o: shared O) -> Str { return s + touch(o); }
fn viewedIf(s: view Str, o: shared O, c: bool) -> Str {
  return (if c then s else "z") + touch(o);
}
fn mkQF(q: QF) -> QF { return q; }
struct QE { name: Str; }
class HE {
  q: QE;
  fn slot() -> edit QE { return self.q; }
}
fn touchE(h: shared HE) -> Str { h.q.name.concat("!"); return "x"; }
fn viaOpt(s: shared Str?) -> Str? {
  match s {
    v: shared Str { v.concat("!"); }
    None { }
  }
  return "q";
}
class Note { text: Str; }
class Pad {
  note: Note;
  view fn read(f: () -> int) -> Str { return self.note.text + Str(f()); }
}
class M { name: shared Str?; }
fn viaArm(m: shared M) -> Str {
  match m.name {
    v: shared Str { v.concat("!"); }
    None { }
  }
  return "x";
}
fn viaTwiceArm(m: shared M, c: bool) -> Str? {
  if c {
    v: Str = "own";
    v.concat("!");
  } else {
    match m.name {
      v: shared Str { v.concat("!"); }
      None { }
    }
  }
  return "r";
}
fn main() -> int {
  let a: shared = "a" + "";
  io::println(a + viaParam(a));
  let b: shared = a;
  io::println(b + viaParam(a));
  q = Q("a" + "");
  q2 = q;
  io::println(q.name + viaQ(q2));
  let o: shared = O("a");
  let o2: shared = o;
  io::println(o.name + touch(o2));
  let p: shared = O("a");
  io::println(both(p.name, p));
  s = "a";
  s += app(s);
  io::println(s);
  s = "a";
  io::println(Str(s) + app(s));
  let c = s.len() > 0;
  s = "a";
  t = "t";
  io::println((if c then s else t) + app(s));
  let w: shared = "w" + "";
  io::println(keep(w, viaParam(w)) + " " + w);
  let e: shared = "e" + "";
  xs: [shared Str; 2] = [e, e];
  io::println(xs[0] + viaParam(e));
  io::println(xs[1] + viaArr(xs));
  u = (e, 1);
  io::println(u.0 + viaTup(u));
  io::println(u.0 + viaDes(u));
  io::println(u.0 + viaParam(e));
  let m: shared = M("m" + "");
  io::println(Str(m.name) + viaArm(m) + " " + Str(m.name));
  let pad: shared = Pad(Note("n"));
  k = fn() -> int { pad.note.text.concat("!"); return 1; };
  io::println(pad.read(k) + " " + pad.note.text);
  let c1: shared = "c" + "";
  let c2: shared = c1;
  io::println(Str(c2.equals(viaC(c1))));
  let sf: shared = SF("f" + "");
  io::println(keep(sf.name, touchF(sf)) + " " + sf.name);
  let g1: shared = SF("g" + "");
  io::println(mkF(g1).name + viaParam(g1.name));
  let g2: shared = SF("h" + "");
  qf = QF(g2.name);
  io::println(mkF(g2).name + qf.grow());
  let o3: shared = O("i");
  io::println(o3.name + viaTouch(o3));
  let g3: shared = SF("j" + "");
  io::println(g3.name + viaDecl(g3));
  let g4: shared = SF("k" + "");
  io::println(g4.name + viaTwice(g4, g4.name.len() > 5));
  let m2: shared = M("r" + "");
  io::println(Str(m2.name == viaTwiceArm(m2, m2.name == None)));
  let a5: shared = "n" + "";
  let b5: shared = a5;
  io::println(pairV(b5, viaParam(a5)));
  let x1: shared Str? = "q" + "";
  let x2: shared = x1;
  io::println(Str(x1 == viaOpt(x2)));
  let o4: shared = O("s");
  io::println(viewed(o4.name, o4));
  let o5: shared = O("t");
  io::println(viewedIf(o5.name, o5, o5.name.len() > 0));
  let g5: shared = SF("u" + "");
  qf2 = QF(g5.name);
  io::println(mkQF(qf2).name + viaParam(g5.name));
  let he: shared = HE(QE("v"));
  io::println(he.slot().name + touchE(he));
  return 0;
})",
               "ax\na!x\nax\nax\nax\nax\nax\nax\nk w!x\nex\ne!x\ne!!x\n"
               "e!!!x\ne!!!!x\nmx m!\nn1 n!\nTrue\nk f!y\ngx\nhx\nix\njx\nkx\nTrue\nnx\nTrue\nsx\ntx\nux\nvx\n");
}
