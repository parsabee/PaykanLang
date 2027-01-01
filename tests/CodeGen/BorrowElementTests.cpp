// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen / E2E tests for borrowed elements, `[view Str; 2]`, `[edit int; 2]`,
// `view [view Str]` and `(view Str, int)` (docs/language/09-arrays.md,
// "Borrowed elements").  A `view` element holds what it names as a `view`
// local does: a reference of its own, let go with the array or the tuple,
// and never the one that runs a struct's `__deinit__`.  An `edit` element
// holds its place's address, and is read out of it into a slot that holds
// values.  Every case runs under the tracking allocator and asserts zero
// live heap blocks afterwards.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

const char *const kJoin = R"(import ::io;
fn join(parts: view [view Str]) -> Str {
  out = "";
  for i in 0..parts.len() { out.concat(parts[i]); }
  return out;
}
)";

} // namespace

TEST(BorrowElements, LocalsAndArgumentLiterals) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kJoin) + R"(
fn main() -> int {
  a = "ab";
  b = "cd";
  xs: [view Str; 2] = [a, b];
  t: (view Str, int) = (a, 1);
  io::println(join(xs));
  io::println(join([a, " ", b]));
  io::println(join([a.clone(), b]));
  io::println(t.0);
  owned: [Str; 3] = ["x", "y", "z"];
  io::println(join(owned));
  io::println(a);
  return t.1;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "abcd\nab cd\nabcd\nab\nxyz\nab\n");
  EXPECT_EQ(r.ExitCode, 1);
  g.expectNoLeaks("LocalsAndArgumentLiterals");
}

// A temporary element lives as long as the array holding it.
TEST(BorrowElements, ATemporaryLivesAsLongAsItsArray) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kJoin) + R"(
fn main() -> int {
  a = "ab";
  xs: [view Str; 3] = [a.clone(), "-", Str(42)];
  a.concat("!");
  io::println(join(xs));
  io::println(a);
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "ab-42\nab!\n");
  g.expectNoLeaks("ATemporaryLivesAsLongAsItsArray");
}

// Passed on by value, from a local or from a `view` parameter, the callee's
// copy holds references of its own: the caller's array is as it was.
TEST(BorrowElements, PassedOnByValue) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kJoin) + R"(
fn firsts(ps: [view Str; 2]) -> Str { return join(ps); }
fn viewer(ps: view [view Str; 2]) -> Str { return firsts(ps); }
fn pair(t: (view Str, int)) -> Str { return t.0 + Str(t.1); }
fn main() -> int {
  a = "ab";
  b = "cd";
  xs: [view Str; 2] = [a, b];
  k = xs;
  io::println(firsts(k));
  io::println(viewer(k));
  io::println(viewer(xs));
  io::println(firsts([b, a]));
  io::println(join(xs));
  t: (view Str, int) = (b, 1);
  io::println(pair(t) + pair(t) + t.0);
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "abcd\nabcd\nabcd\ncdab\nabcd\ncd1cd1cd\n");
  g.expectNoLeaks("PassedOnByValue");
}

// A struct with a `__deinit__` runs it once, where its value is: a variable's
// at its end, a temporary's when the call it is passed to returns (as a
// temporary passed alone does), never in the array that views it.
TEST(BorrowElements, ADeinitRunsWhereItsValueIs) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
struct Loud {
  n: int;
}
impl Loud {
  fn __deinit__() { io::println("deinit " + Str(self.n)); }
}
fn sum(ls: view [view Loud]) -> int {
  s = 0;
  for i in 0..ls.len() { s += ls[i].n; }
  return s;
}
fn pass(ls: [view Loud; 2]) -> int { return sum(ls); }
fn main() -> int {
  l1 = Loud(1);
  l2 = Loud(2);
  ls: [view Loud; 2] = [l1, l2];
  io::println(sum(ls));
  io::println(pass(ls));
  io::println(sum([l1, Loud(3)]));
  io::println(pass([Loud(4), l2]));
  io::println("end");
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "3\n3\ndeinit 3\n4\ndeinit 4\n6\nend\ndeinit 2\ndeinit 1\n");
  g.expectNoLeaks("ADeinitRunsWhereItsValueIs");
}

// Copied out into an array that owns its elements, a Copyable element's
// `shared` reference is one more owner's.
TEST(BorrowElements, CopiedOutElementsAreOwned) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Node {
  name: Str;
}
impl Node {
  fn __init__(name: Str) { self.name = move name; }
}
struct Tag {
  n: int;
  who: shared Node;
}
fn copyOut(ts: [view Tag; 2]) -> [Tag; 2] { return ts; }
fn main() -> int {
  nd: shared Node = Node("nd");
  tg = Tag(7, nd);
  ts: [view Tag; 2] = [tg, tg];
  c = copyOut(ts);
  d: [Tag; 2] = ts;
  x = 1;
  vs: [view int; 2] = [x, x];
  e: [int; 2] = vs;
  io::println(c[1].who.name + d[0].who.name + Str(c[0].n + e[1]));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "ndnd8\n");
  g.expectNoLeaks("CopiedOutElementsAreOwned");
}

TEST(BorrowElements, NestedRepeatedAndDestructured) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kJoin) + R"(
fn main() -> int {
  a = "ab";
  b = "cd";
  xs: [view Str; 2] = [a, b];
  g: [[view Str; 2]; 2] = [xs, [b, a]];
  m = [xs, g[1]];
  rep: [view Str; 3] = [a; 3];
  t: (view Str, int) = (b, 5);
  s, n = t;
  e: [view Str; 2] = if n > 0 then xs else [b, b];
  io::println(join(g[1]) + join(m[0]) + join(rep) + join(e));
  io::println(s);
  return n;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "cdababcdababababcd\ncd\n");
  EXPECT_EQ(r.ExitCode, 5);
  g.expectNoLeaks("NestedRepeatedAndDestructured");
}

TEST(BorrowElements, MethodsLambdasGenericsAndLoops) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
struct Joiner {
  sep: Str;
}
impl Joiner {
  view fn join(parts: view [view Str]) -> Str {
    out = "";
    for i in 0..parts.len() {
      if i > 0 { out.concat(self.sep); }
      out.concat(parts[i]);
    }
    return out;
  }
}
fn count<T>(xs: view [view T]) -> int { return xs.len(); }
fn firstOf<T is Showable>(xs: view [view T]) -> Str { return xs[0].toString(); }
fn main() -> int {
  a = "ab";
  b = "cd";
  j = Joiner(", ");
  io::println(j.join([a, b, "ef"]));
  f = fn(p: view [view Str]) -> int { return p.len(); };
  io::println(f([a, b]));
  io::println(count([a, b, a]) + count([1, 2]));
  io::println(firstOf([b, a]));
  total = 0;
  for i in 0..3 {
    row: [view Str; 2] = [a, Str(i)];
    total += row[1].len() + count(row);
    io::println(j.join([row[0], Str(i * 10)]));
  }
  io::println(total);
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "ab, cd, ef\n2\n5\ncd\nab, 0\nab, 10\nab, 20\n9\n");
  g.expectNoLeaks("MethodsLambdasGenericsAndLoops");
}

// -- `edit` elements: each holds its place's address, and writes the place.

TEST(BorrowElements, EditElementsWriteTheirPlaces) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
struct P { x: int; name: Str; }
impl P { fn setX(v: int) { self.x = v; } view fn getX() -> int { return self.x; } }
class Box { v: int; s: Str; }
fn bump(xs: [edit int; 2]) { xs[0] = xs[0] + 1; xs[1] = xs[1] + 10; }
fn grow(ss: edit [edit Str]) { for i in 0..ss.len() { ss[i].concat("!"); } }
fn twice(n: edit int) { n = n * 2; }
fn setAll(t: (edit Str, edit int)) { t.0 = "set"; t.1 = 42; }
fn main() -> int {
  a = 1;
  b = 2;
  bump([a, b]);
  io::println(Str(a) + " " + Str(b));
  s1 = "x";
  s2 = "y";
  ss: [edit Str; 2] = [s1, s2];
  grow(ss);
  io::println(s1 + s2);
  es: [edit int; 2] = [a, b];
  es[0] = 100;
  twice(es[1]);
  bump(es);
  io::println(Str(es[0]) + " " + Str(es[1]));
  io::println(Str(a) + " " + Str(b));
  p = P(1, "p");
  bx = Box(5, "bx");
  ps: [edit int; 2] = [p.x, bx.v];
  ps[0] = 7;
  ps[1] = 8;
  io::println(Str(p.x) + " " + Str(bx.v));
  xs: [int; 3] = [1, 2, 3];
  ys: [edit int; 2] = [xs[0], xs[2]];
  ys[1] = 30;
  again: [edit [edit int; 2]; 1] = [ys];
  again[0][0] = 10;
  io::println(Str(xs[0]) + " " + Str(xs[2]));
  name = "n";
  k = 0;
  setAll((name, k));
  io::println(name + " " + Str(k));
  tn: (edit Str, int) = (name, 5);
  x, n = tn;
  x.concat("?");
  io::println(name + " " + Str(n));
  qs: [edit P; 1] = [p];
  qs[0].setX(3);
  io::println(Str(qs[0].getX()));
  io::println(Str(p.x));
  sb: shared Box = Box(1, "a");
  other = sb;
  bs: [edit Box; 1] = [sb];
  bs[0] = Box(2, "b");
  io::println(Str(sb.v) + Str(other.v));
  rows: [edit [int; 3]; 1] = [xs];
  rows[0][1] = 20;
  io::println(Str(xs[0]) + " " + Str(xs[1]));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2 12\nx!y!\n101 34\n101 34\n7 8\n10 30\nset 42\n"
                      "set? 5\n3\n3\n21\n10 20\n");
  g.expectNoLeaks("EditElementsWriteTheirPlaces");
}

// Into a slot that holds values, each `edit` element's place is read: a
// copy of it, or a `view` of it, of its own.
TEST(BorrowElements, EditElementsReadOut) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
struct P { x: int; name: Str; }
fn sum(xs: view [int]) -> int { t = 0; for i in 0..xs.len() { t = t + xs[i]; } return t; }
fn joined(xs: view [view Str]) -> Str { r = ""; for i in 0..xs.len() { r.concat(xs[i]); } return r; }
fn fwd(xs: edit [edit int]) -> int { return sum(xs); }
fn fwds(xs: edit [edit Str]) -> Str { return joined(xs); }
fn first(xs: [edit int; 3]) -> [int; 3] { return xs; }
fn takeArr(a: [int; 2]) -> int { return a[0] * 10 + a[1]; }
fn takeView(a: view [int; 2]) -> int { return a[0] + a[1]; }
fn main() -> int {
  a = 1;
  b = 2;
  c = 3;
  es: [edit int; 3] = [a, b, c];
  d: [int; 3] = es;
  es[0] = 10;
  io::println(Str(d[0]) + " " + Str(sum(es)));
  f = first(es);
  io::println(Str(f[0] + f[1] + f[2]) + " " + Str(fwd(es)));
  io::println(Str(a));
  s = "x";
  t = "y";
  ss: [edit Str; 2] = [s, t];
  io::println(joined(ss) + fwds(ss));
  vs: [view Str; 2] = ss;
  io::println(vs[0] + vs[1]);
  p = P(4, "p");
  tp: (edit int, edit Str) = (p.x, p.name);
  q: (int, view Str) = tp;
  io::println(Str(q.0) + q.1);
  e2: [edit int; 2] = [a, b];
  io::println(Str(takeArr(e2)) + " " + Str(takeView(e2)));
  o: [int; 2]? = e2;
  match o { v: [int; 2] { io::println(Str(v[1])); } None { io::println("none"); } }
  n: [[edit int; 2]; 2] = [[a, b], [c, p.x]];
  m: [[int; 2]; 2] = n;
  io::println(Str(m[1][1]));
  zs: [int; 6] = [1, 2, 3, 4, 5, 6];
  s1 = "a";
  s2 = "b";
  s3 = "c";
  s4 = "d";
  s5 = "e";
  long: [edit int; 6] = [zs[5], zs[4], zs[3], zs[2], zs[1], zs[0]];
  ld: [int; 6] = long;
  long[0] = 60;
  ls: [edit Str; 5] = [s1, s2, s3, s4, s5];
  lv: [view Str; 5] = ls;
  io::println(Str(ld[0]) + Str(ld[5]) + " " + Str(sum(long)) + lv[0] + lv[4]);
  io::println(Str(zs[5]));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 15\n15 15\n10\nxyxy\nxy\n4p\n102 12\n2\n4\n"
                      "61 75ae\n60\n");
  g.expectNoLeaks("EditElementsReadOut");
}

TEST(BorrowElements, EditElementsInLoopsTasksAndGenerics) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
import ::memory as mem;
fn swap2<T>(xs: [edit T; 2], spare: T) {
  t = mem::replace(xs[0], move spare);
  t = mem::replace(xs[1], move t);
  ignore = mem::replace(xs[0], move t);
}
fn fill<T is Cloneable>(xs: edit [edit T], v: view T) {
  for i in 0..xs.len() { xs[i] = v.clone(); }
}
async fn one() -> int { return 1; }
async fn work(n: int) -> int {
  a = n;
  b = 2;
  es: [edit int; 2] = [a, b];
  s = "s";
  vs: [view Str; 1] = [s];
  let t = one();
  x = await t;
  es[0] = es[0] + x;
  io::println(vs[0]);
  return a + b;
}
fn main() -> int {
  a = 1;
  b = 2;
  es: [edit int; 2] = [a, b];
  parallel for i in 0..2 { es[i] = es[i] * 10; }
  io::println(Str(a) + " " + Str(b));
  let t = work(5);
  io::println(Str(await t));
  s = "a";
  u = "b";
  swap2([s, u], "");
  swap2([a, b], 0);
  io::println(s + u + Str(a) + Str(b));
  fill([s, u], "z");
  ns: [edit int; 2] = [a, b];
  fill(ns, 7);
  io::println(s + u + Str(a + b));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "10 20\ns\n8\nba2010\nzz14\n");
  g.expectNoLeaks("EditElementsInLoopsTasksAndGenerics");
}

// A value read before a call is the one used, when the call replaces what
// an `edit` element names.
TEST(BorrowElements, AReadBeforeACallThatReplacesAnElementsPlace) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
fn repE(ss: [edit Str; 1]) -> Str { ss[0] = "new"; return "x"; }
fn repT(t: (edit Str, int)) -> Str { t.0 = "tup"; return "y"; }
fn main() -> int {
  w = "b".clone();
  z = w + repE([w]);
  io::println(z + " " + w);
  v = "c".clone();
  q = v + repT((v, 1));
  io::println(q + " " + v);
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "bx new\ncy tup\n");
  g.expectNoLeaks("AReadBeforeACallThatReplacesAnElementsPlace");
}

// An `edit` element of a tuple passed on, a struct's field through one, an
// element of the size of a `bool` or a `char` (its place's address all the
// same), a conversion that keeps one `edit` element and reads another, and
// a conditional's temporary read out of.
TEST(BorrowElements, EditElementsOfEveryShape) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
struct P { x: int; name: Str; }
class Box { v: int; }
fn twice(n: edit int) { n = n * 2; }
fn setFlags(fs: [edit bool; 3]) { fs[1] = True; fs[2] = not fs[2]; }
fn pair(t: (edit bool, edit char)) { t.0 = True; t.1 = 'z'; }
fn main() -> int {
  x = 3;
  p = P(1, "p");
  t: (edit int, edit P) = (x, p);
  twice(t.0);
  t.1.x = 40;
  t.1.name.concat("!");
  inner: [edit int; 1] = [t.0];
  inner[0] = inner[0] + 1;
  io::println(Str(x) + " " + Str(p.x) + p.name);
  f1 = False;
  f2 = False;
  f3 = True;
  setFlags([f1, f2, f3]);
  io::println(Str(f1) + Str(f2) + Str(f3));
  b = False;
  c = 'a';
  pair((b, c));
  io::println(Str(b) + Str(c));
  s = "s";
  y = 1;
  both: (edit int, edit Str) = (y, s);
  part: (edit int, view Str) = both;
  part.0 = 9;
  io::println(part.1);
  io::println(Str(y));
  b1: shared Box = Box(1);
  b2: shared Box = Box(2);
  k1 = 10;
  k2 = 20;
  flag = k1 > 0;
  tp1: (edit int, shared Box) = (k1, b1);
  tp2: (edit int, shared Box) = (k2, b2);
  q: (int, shared Box) = if flag then tp1 else tp2;
  io::println(Str(q.0) + " " + Str(q.1.v));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "7 40p!\nFalseTrueFalse\nTruez\ns\n9\n10 1\n");
  g.expectNoLeaks("EditElementsOfEveryShape");
}

// The value an `edit` element's place held is let go after the new one is
// stored: a `__deinit__` it runs that reaches the place sees the new value
// (StructTests' DeinitMayReachTheStorageItsValueWasIn, through an element).
TEST(BorrowElements, ADeinitThatReachesAnElementsPlaceSeesTheNewValue) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Reg { slot: G?; }
struct G { r: shared Reg; id: int; }
impl G {
  fn __deinit__() {
    io::println("deinit " + Str(self.id));
    if self.id == 2 {
      self.r.slot = G(self.r, 3);
    }
  }
}
fn clear(es: [edit G?; 1]) { es[0] = None; }
fn clearT(t: (edit G?, int)) { t.0 = None; }
fn main() -> int {
  let r: shared = Reg(None);
  r.slot = G(r, 2);
  clear([r.slot]);
  io::println("slot holds one: " + Str(r.slot != None));
  r.slot = None;
  r.slot = G(r, 2);
  clearT((r.slot, 0));
  io::println("slot holds one: " + Str(r.slot != None));
  r.slot = None;
  io::println("end");
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "deinit 2\nslot holds one: True\ndeinit 3\ndeinit 2\n"
                      "slot holds one: True\ndeinit 3\nend\n");
  g.expectNoLeaks("ADeinitThatReachesAnElementsPlaceSeesTheNewValue");
}

// The same when the struct has no `__deinit__` of its own but holds an
// object whose `__deinit__` reaches the place, and the element is a local's.
TEST(BorrowElements, AnObjectsDeinitThatReachesAnElementsPlaceSeesTheNewValue) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Reg { slot: W?; }
class Watch {
  r: shared Reg;
  id: int;
  fn __deinit__() {
    io::println("deinit " + Str(self.id));
    if self.id == 2 {
      self.r.slot = W(Watch(self.r, 3));
    }
  }
}
struct W { w: Watch; }
fn main() -> int {
  let r: shared = Reg(None);
  r.slot = W(Watch(r, 2));
  es: [edit W?; 1] = [r.slot];
  es[0] = None;
  io::println("slot holds one: " + Str(r.slot != None));
  r.slot = None;
  r.slot = W(Watch(r, 2));
  t: (edit W?, int) = (r.slot, 0);
  t.0 = None;
  io::println("slot holds one: " + Str(r.slot != None));
  r.slot = None;
  io::println("end");
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "deinit 2\nslot holds one: True\ndeinit 3\ndeinit 2\n"
                      "slot holds one: True\ndeinit 3\nend\n");
  g.expectNoLeaks("AnObjectsDeinitThatReachesAnElementsPlaceSeesTheNewValue");
}
