// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: opting a type out of a built-in trait its structure gives it,
// `!Copyable` in its `is` list or `impl !Sendable for T;` (#482,
// docs/language/06-traits.md, "Opting out").  Any module opts out of
// `Copyable`, `Cloneable`, `Equatable`, `Showable` and `Sendable`; what
// holds such a type is affected too; a class keeps what `Obj` and its
// superclass give it; and a trait both implemented and opted out of is one
// error.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

void expectAll(const SemaResult &r, std::initializer_list<const char *> diags) {
  for (const char *d : diags)
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
}

} // namespace

// A struct, an enum, a class and a generic type opt out, by an entry or a
// block: what they still have is unchanged.
TEST(OptOut, ATypeOptsOut) {
  auto r = semaCheck(R"(import ::io;
struct Fd is Cloneable & !Copyable { raw: int; }
struct Secret is !Showable & !Equatable { key: int; }
struct Window { id: int; }
impl !Sendable for Window;
enum Mode is !Copyable { Read, Write }
class Node is Cloneable & !Copyable { v: int; }
class Pinned is !Sendable { v: int; }
struct Slot<T> is !Copyable { v: T; }
struct Cell<T> { v: T; }
impl !Cloneable for Cell<T>;
fn close(f: Fd) -> int { return f.raw; }
fn main() -> int {
  let f = Fd(3);
  let g = f.clone();
  let s = Secret(7);
  let m = Mode::Write;
  let n = Node(1).clone();
  let slot = Slot<int>(2);
  let moved = move slot;
  let c = Cell<Str>("x");
  io::println(Str(close(move f) + g.raw + s.key + n.v + moved.v + c.v.len()));
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// Each opt-out takes away its trait, with the reason, and from what holds
// the type: a copy, a clone, `==`, a text, a send and a bound.
TEST(OptOut, WhatEachOptOutTakesAway) {
  auto r = semaCheck(R"(import ::io;
struct Fd is !Copyable { raw: int; }
struct Bare is !Cloneable { raw: int; }
struct Secret is !Showable & !Equatable { key: int; }
struct Window { id: int; }
impl !Sendable for Window;
enum Mode is !Copyable { Read, Write }
struct Holder { f: Fd; }
fn twice<T is Copyable>(v: T) -> (T, T) { return (v, v); }
async fn show(w: Window) -> int { return w.id; }
fn main() -> int {
  let f = Fd(3);
  let g = f;
  let b = Bare(1).clone();
  let s = Secret(7);
  io::println(s);
  let same = s == s;
  let text = Str((1, s));
  let m = twice(Mode::Read);
  let h = twice(Holder(Fd(1)));
  let n = await show(Window(1));
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 8u) << r.Diagnostics;
  expectAll(
      r, {":13:3: error: cannot copy 'f': 'Fd' opts out of 'Copyable'; write "
          "'move f' to transfer it, or 'f.clone()' to copy it",
          ":14:11: error: 'Bare' is not Cloneable: 'Bare' opts out of "
          "'Cloneable'",
          ":16:3: error: 'Secret' does not implement trait 'Showable', which "
          "'io::println' requires of 'T': 'Secret' opts out of 'Showable'",
          ":17:14: error: operator '==' is not defined for type 'Secret': "
          "'Secret' opts out of 'Equatable'\n",
          ":18:14: error: 'Str' cannot convert a value of type '(int, "
          "Secret)', which does not implement trait 'Showable': its element "
          "1 has type 'Secret', which does not implement it",
          ":19:11: error: 'Mode' does not implement trait 'Copyable', which "
          "'twice' requires of 'T': 'Mode' opts out of 'Copyable'",
          ":20:11: error: 'Holder' does not implement trait 'Copyable', "
          "which 'twice' requires of 'T': it holds move-only field 'f' "
          "('Fd')",
          ":21:22: error: cannot send 'Window(...)' (a 'Window'): it is "
          "'Window', which its module keeps on the thread that made it "
          "('!Sendable')"});
}

// `!Cloneable` is `!Copyable` too: every Copyable type is Cloneable.
TEST(OptOut, NotCloneableIsNotCopyable) {
  auto r = semaCheck(R"(struct Once { id: int; }
impl !Cloneable for Once;
fn twice<T is Copyable>(v: T) -> (T, T) { return (v, v); }
fn main() -> int {
  let o = Once(1);
  let p = o;
  let q = twice(Once(2));
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  expectAll(r, {":6:3: error: cannot copy 'o': 'Once' opts out of 'Cloneable', "
                "and every Copyable type is Cloneable; write 'move o' to "
                "transfer it",
                ":7:11: error: 'Once' does not implement trait 'Copyable', "
                "which 'twice' requires of 'T': 'Once' opts out of "
                "'Cloneable', and every Copyable type is Cloneable"});
}

// A class has `equals` and `toString` through `Obj`, and is what its
// superclass is: it cannot opt out of what they give it, and its own
// opt-out holds for its subclasses, which may say it again.
TEST(OptOut, AClassKeepsWhatObjAndItsSuperclassGiveIt) {
  auto r = semaCheck(R"(class A is !Equatable { n: int; }
class B { n: int; }
impl !Showable for B;
class Shape is Cloneable { n: int; }
class Circle extn Shape is !Cloneable { r: int; }
class Plain is !Cloneable { n: int; }
class Sub extn Plain is Cloneable { m: int; }
class Again extn Plain is !Cloneable { m: int; }
class Later extn Plain { m: int; }
impl !Cloneable for Later;
class Pinned is !Sendable { n: int; }
class Child extn Pinned { m: int; }
async fn go(c: Child) -> int { return c.m; }
fn main() -> int {
  let n = await go(Child(1, 2));
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  expectAll(r, {":1:13: error: class 'A' cannot opt out of 'Equatable': every "
                "class implements it through 'Obj'",
                ":3:1: error: class 'B' cannot opt out of 'Showable': every "
                "class implements it through 'Obj'",
                ":5:29: error: class 'Circle' cannot opt out of 'Cloneable': "
                "its superclass 'Shape' is Cloneable, and a 'Shape' may be a "
                "'Circle'",
                ":7:25: error: class 'Sub' cannot implement 'Cloneable': its "
                "superclass 'Plain' opts out of it",
                ":15:20: error: cannot send 'Child(...)' (a 'Child'): it is "
                "'Pinned', which its module keeps on the thread that made it "
                "('!Sendable')"});
}

// Only the five traits a type has by its structure are opted out of, and
// an opt-out has no body.
TEST(OptOut, OnlyAStructuralTraitIsOptedOutOf) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
struct S { v: int; }
impl !Hashable for S;
impl !Named for S;
struct T is !Raisable { v: int; }
enum E is !ValueType { A }
struct P is !Deinitializable { v: int; }
struct Q { v: int; }
impl !Copyable for Q { fn f() -> int { return 1; } }
enum G<X> is !Hashable { A(v: X) }
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  const char *only = "a type implements it only by saying so, so there is "
                     "nothing to opt out of";
  expectAll(r, {":3:1: error: struct 'S' cannot opt out of 'Hashable': ",
                ":4:1: error: struct 'S' cannot opt out of 'Named': ",
                ":5:14: error: struct 'T' cannot opt out of 'Raisable': ",
                ":6:12: error: enum 'E' cannot opt out of 'ValueType': it says "
                "where a value is held, which follows from its kind",
                ":7:14: error: struct 'P' cannot opt out of 'Deinitializable': "
                "a type is Deinitializable by the '__deinit__' it declares, "
                "and every class is",
                ":9:24: error: 'impl !Copyable for' takes no methods",
                ":10:15: error: enum 'G' cannot opt out of 'Hashable': "});
  EXPECT_NE(r.Diagnostics.find(only), std::string::npos) << r.Diagnostics;
}

// A class that opts out of `Cloneable` has no `clone`, nor do its
// subclasses, and a class that holds one derives none; the advice says so
// rather than to declare it Cloneable.
TEST(OptOut, AClassThatOptsOutOfCloneableHasNoClone) {
  auto r = semaCheck(R"(class C is !Cloneable { n: int; }
class D extn C;
class P { n: int; }
impl !Cloneable for P;
class H { p: P; }
impl Cloneable for H;
fn main() -> int { let c = C(1).clone(); let d = D(2).clone(); return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  expectAll(r, {":6:1: error: 'impl Cloneable for H;' cannot derive 'clone': "
                "its field 'p' ('P') has no clone: 'P' opts out of "
                "'Cloneable'; write the 'clone' instead\n",
                ":7:28: error: class 'C' is not Cloneable: 'C' opts out of "
                "'Cloneable'\n",
                ":7:50: error: class 'D' is not Cloneable: 'C' opts out of "
                "'Cloneable'\n"});
}

// A trait the type both implements and opts out of is one error, at the
// later of the two, and the trait it implements is not checked as well:
// `Copyable` with `!Cloneable` and `Hashable` with `!Equatable` too, and a
// bounded block beside a generic class's `!Cloneable`.
TEST(OptOut, ImplementingAndOptingOutIsOneError) {
  auto r = semaCheck(R"(struct H is Copyable & !Copyable { v: int; }
struct K is !Cloneable { v: int; }
impl Cloneable for K { view fn clone() -> K { return K(self.v); } }
struct L is Copyable & !Cloneable { v: int; }
struct M is !Equatable { v: int; }
impl Hashable for M { view fn hash() -> int { return self.v; } }
enum E is Showable & !Showable { A }
struct N { v: int; }
impl !Showable for N;
impl Showable for N { view fn toString() -> Str { return "n"; } }
class Bx<T> is !Cloneable { k: int; }
impl Cloneable for Bx<T is Cloneable>;
fn main() -> int { let b = Bx<int>(1); return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  expectAll(r, {":1:25: error: struct 'H' lists 'Copyable' and '!Copyable': a "
                "type implements a trait or opts out of it, not both",
                ":3:1: error: struct 'K' implements 'Cloneable' and opts out "
                "of it: drop one",
                ":4:25: error: struct 'L' lists 'Copyable' and opts out of "
                "'Cloneable', which every Copyable type implements: drop one",
                ":6:1: error: struct 'M' implements 'Hashable' and opts out of "
                "'Equatable', which every Hashable type implements: drop one",
                ":7:23: error: enum 'E' lists 'Showable' and '!Showable'",
                ":10:1: error: struct 'N' implements 'Showable' and opts out "
                "of it: drop one",
                ":12:1: error: class 'Bx' implements 'Cloneable' and opts out "
                "of it: drop one"});
}
