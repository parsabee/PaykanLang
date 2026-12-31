// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: the built-in `Equatable` and `Showable` of values
// (docs/language/06-traits.md).  A struct's or an enum's own `equals` is its
// `==` and its own `toString` its text, wherever the value is: on its own, in
// a tuple, a struct, an optional, a variant's fields or a fixed-size array,
// and in a generic body under its bound.  A class's blocks override Obj's.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

/// A point that compares by `x` alone and shows as `P<x>`.
const char *const kPoint = R"pkn(import ::io;
struct P { x: int; y: int; }
impl Equatable for P {
  view fn equals(other: view P) -> bool { return self.x == other.x; }
}
impl Showable for P {
  view fn toString() -> Str { return "P<" + Str(self.x) + ">"; }
}
)pkn";

} // namespace

TEST(Equatable, AStructsOwnEqualsAndTextAreUsed) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kPoint) + R"pkn(
fn main() -> int {
  let p = P(1, 2);
  let q = P(1, 3);
  io::println(Str(p == q) + " " + Str(p != P(2, 2)) + " " + Str(p.equals(q)));
  io::println(p);
  io::println(Str(p) + " " + p.toString());
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True True True\nP<1>\nP<1> P<1>\n");
  g.expectNoLeaks("AStructsOwnEqualsAndTextAreUsed");
}

// The runtime calls a part's own `equals` and `toString` (a CUSTOM entry of
// the layout) for what holds it.
TEST(Equatable, APartsOwnEqualsAndTextAreUsed) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kPoint) + R"pkn(
struct W { p: P; n: int; }
enum E { A(p: P), B }
fn main() -> int {
  let p = P(1, 2);
  let q = P(1, 3);
  io::println(Str((p, 1) == (q, 1)) + " " + Str(W(p, 1) == W(q, 1)) + " " +
              Str(E::A(p) == E::A(q)) + " " + Str(E::A(p) == E::B));
  io::println((p, 1));
  io::println(W(p, 1));
  io::println(E::A(p));
  let op: P? = p;
  let oq: P? = q;
  let on: P? = None;
  io::println(Str(op == oq) + " " + Str(op == on));
  io::println(op);
  io::println(on);
  io::println(op.toString() + " " + Str((op, on)));
  let pa: [P; 2] = [p, P(5, 0)];
  let pb: [P; 2] = [q, P(5, 1)];
  io::println(Str(pa == pb) + " " + Str(pa.equals([q, P(6, 1)])));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True True True False\n"
                      "(P<1>, 1)\n"
                      "W(p: P<1>, n: 1)\n"
                      "A(p: P<1>)\n"
                      "True False\n"
                      "P<1>\n"
                      "None\n"
                      "P<1> (P<1>, None)\n"
                      "True False\n");
  g.expectNoLeaks("APartsOwnEqualsAndTextAreUsed");
}

// An enum without fields is a number: its own `equals` is called on it, held
// in a slot, and in an optional's.
TEST(Equatable, AnEnumsOwnEqualsAndTextAreUsed) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
enum Color { Red, Green, Blue }
impl Color {
  view fn isBlue() -> bool { match self { Blue { return True; } _ { return False; } } }
}
impl Equatable for Color {
  view fn equals(other: view Color) -> bool { return self.isBlue() == other.isBlue(); }
}
impl Showable for Color {
  view fn toString() -> Str { return if self.isBlue() then "blue" else "warm"; }
}
fn main() -> int {
  io::println(Str(Color::Red == Color::Green) + " " +
              Str(Color::Red != Color::Blue) + " " +
              Str(Color::Red.equals(Color::Blue)));
  io::println(Color::Red);
  let a: Color? = Color::Red;
  let b: Color? = Color::Green;
  let n: Color? = None;
  io::println(Str(a == b) + " " + Str(a == n) + " " + Str(n == None));
  io::println(a);
  io::println(n);
  io::println(a.toString() + " " + Str((Color::Blue, 1)));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True True False\n"
                      "warm\n"
                      "True False True\n"
                      "warm\n"
                      "None\n"
                      "warm (blue, 1)\n");
  g.expectNoLeaks("AnEnumsOwnEqualsAndTextAreUsed");
}

// A generic body compares under its bound with the type's own `equals`: the
// standard library's collections too, a set's keys by `hash` and `equals`.
TEST(Equatable, AGenericBodyUsesTheOwnEquals) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kPoint) + R"pkn(import ::collections as cl;
struct Key { s: Str; }
impl Hashable for Key { view fn hash() -> int { return self.s.len(); } }
impl Equatable for Key {
  view fn equals(other: view Key) -> bool { return self.s.len() == other.s.len(); }
}
fn same<T is Equatable>(a: view T, b: view T) -> bool { return a == b; }
fn main() -> int {
  l = cl::List<P>();
  l.push(P(1, 3));
  io::println(Str(same(P(1, 2), P(1, 3))) + " " + Str(l.contains(P(1, 9))) +
              " " + Str(l.contains(P(2, 3))));
  s = cl::HashSet<Key>();
  s.add(Key("ab"));
  io::println(Str(s.contains(Key("cd"))) + " " + Str(s.contains(Key("a"))) +
              " " + Str(s.add(Key("xy"))) + " " + Str(s.len()));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True True False\nTrue False False 1\n");
  g.expectNoLeaks("AGenericBodyUsesTheOwnEquals");
}

// `x.equals(y)` of a value with no `equals` of its own is `x == y`; a
// fixed-size array compares element by element.
TEST(Equatable, TheBuiltinEqualsAndArrays) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
struct S { n: int; s: Str; }
fn main() -> int {
  let a: [int; 3] = [1, 2, 3];
  let b: [int; 3] = [1, 2, 3];
  let c: [Str; 2] = ["x", "y"];
  io::println(Str(a == b) + " " + Str(a != [1, 2, 4]) + " " +
              Str(c == ["x", "y"]) + " " + Str(c.equals(["x", "z"])));
  io::println(Str((1).equals(1)) + " " + Str((1, "a").equals((1, "b"))) + " " +
              Str(S(1, "a").equals(S(1, "a"))) + " " + Str(2.5.equals(2.5)));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True True True False\nTrue False True True\n");
  g.expectNoLeaks("TheBuiltinEqualsAndArrays");
}

// A class's `equals` and `toString` in a block override Obj's, as its body's
// do: `impl C { }` or the trait's block.
TEST(Equatable, AClassBlockOverridesObjs) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
class C { n: int; }
impl Equatable for C {
  view fn equals(other: Obj) -> bool {
    match other { o: view C { return o.n == self.n; } _ { return False; } }
  }
}
impl Showable for C { view fn toString() -> Str { return "C" + Str(self.n); } }
class D { n: int; }
impl D {
  view fn equals(other: Obj) -> bool { return True; }
  view fn toString() -> Str { return "D"; }
}
fn main() -> int {
  let o: Obj = C(1);
  io::println(Str(C(1) == C(1)) + " " + Str(C(1) == C(2)) + " " +
              Str(o == C(1)) + " " + Str(D(1) == D(2)));
  io::println(C(4));
  io::println(Str(D(1)) + " " + o.toString());
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True False True True\nC4\nD C1\n");
  g.expectNoLeaks("AClassBlockOverridesObjs");
}
