// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: the built-in `Equatable` (docs/language/06-traits.md).  `==`,
// `!=` and `equals` are Equatable's: numbers, bool, char, Str, enums and
// every class have it; a struct, a tuple, a tagged union, an optional, a
// fixed-size array and a result have it when their parts do; a function value
// and a slice have none.  A struct or an enum writes its own `equals` in an
// `impl Equatable for` block, and its own `toString` in an `impl Showable for`
// one. A type parameter's values compare under `T is Equatable` (or Hashable,
// which implies it).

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

TEST(Equatable, ValuesWithEquatablePartsCompare) {
  auto r = semaCheck(R"(enum Dir { N, S }
enum Shape { Dot, Sq(side: int) }
struct P { x: int; y: float; }
class C { n: int; }
fn main() -> int {
  let a = 1 == 1 and 1.5 != 2.5 and True == True and 'a' == 'a';
  let b = "s" == "s" and Dir::N != Dir::S and Shape::Sq(1) == Shape::Dot;
  let c = P(1, 2.0) == P(1, 2.0) and (1, "s") != (2, "s");
  let o: P? = None;
  let q: P? = P(1, 2.0);
  let d = o == q and o == None and C(1) == C(1);
  let x: [int; 3] = [1, 2, 3];
  let y: [int; 3] = [1, 2, 4];
  let e = x != y and x.equals(y) and (1).equals(2) and (1, 2).equals((1, 2));
  let f = P(1, 2.0).equals(P(1, 2.0)) and Dir::N.equals(Dir::S);
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0) << r.Diagnostics;
}

// A function value has no `==`, nor does what holds one.
TEST(Equatable, AFunctionValueIsNotEquatable) {
  auto r = semaCheck(R"(fn add(a: int, b: int) -> int { return a + b; }
fn inc(n: int) -> int { return n + 1; }
struct H { f: (int) -> int; }
enum K { A(f: (int) -> int), B }
fn main() -> int {
  let b1 = add == add;
  let b2 = H(inc) == H(inc);
  let b3 = K::B != K::B;
  let b4 = H(inc).equals(H(inc));
  let fa: [(int) -> int; 2] = [inc, inc];
  let b5 = fa == fa;
  let b6 = (1, inc) == (1, inc);
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(
      r, {":6:12: error: operator '==' is not defined for type '(int, int) "
          "-> int': a function value is not Equatable",
          ":7:12: error: operator '==' is not defined for type 'H': its "
          "field 'f' has type '(int) -> int', which is not Equatable; write "
          "its 'equals' in an 'impl Equatable for H' block",
          ":8:12: error: operator '!=' is not defined for type 'K': its field "
          "'f' of variant 'A' has type '(int) -> int', which is not "
          "Equatable; write its 'equals' in an 'impl Equatable for K' block",
          ":9:12: error: 'H' has no method 'equals': its field 'f' has type "
          "'(int) -> int', which is not Equatable",
          ":11:12: error: operator '==' is not defined for type '[(int) -> "
          "int; 2]': its element has type '(int) -> int', which is not "
          "Equatable",
          ":12:12: error: operator '==' is not defined for type '(int, (int) "
          "-> int)': its element 1 has type '(int) -> int', which is not "
          "Equatable"});
  EXPECT_EQ(r.ErrorCount, 6) << r.Diagnostics;
}

// A slice is not Equatable, whatever its elements: neither `==` nor `equals`.
TEST(Equatable, ASliceIsNotEquatable) {
  auto r = semaCheck(R"(fn same(a: view [int], b: view [int]) -> bool {
  return a == b or a.equals(b);
}
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":2:10: error: operator '==' is not defined for types "
                "'[int]' and '[int]'",
                ":2:20: error: '[int]' has no method 'equals' with these "
                "arguments (a slice has 'len()')"});
  EXPECT_EQ(r.ErrorCount, 2) << r.Diagnostics;
}

// A type parameter's values compare only under a bound that says they can:
// Equatable, or Hashable, which implies it.  Copyable does not.
TEST(Equatable, ATypeParameterComparesUnderItsBound) {
  auto r = semaCheck(R"(fn same<T>(a: T, b: T) -> bool { return a == b; }
fn same2<T is Copyable>(a: T, b: T) -> bool { return a != b; }
fn same3<T>(a: T, b: T) -> bool { return a.equals(b); }
fn ok1<T is Equatable>(a: T, b: T) -> bool { return a == b; }
fn ok2<T is Hashable>(a: T, b: T) -> bool { return a == b and a.equals(b); }
class Box<T> { v: T; }
impl Box<T> { view fn has(x: T) -> bool { return self.v == x; } }
impl Box<T is Equatable> { view fn same(x: T) -> bool { return self.v == x; } }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":1:41: error: 'T' is not 'Equatable': declare 'T is "
                "Equatable' to compare its values with '=='",
                ":2:54: error: 'T' is not 'Equatable'",
                ":3:42: error: 'T' is not 'Equatable'",
                ":7:50: error: 'T' is not 'Equatable': declare 'T is "
                "Equatable' to compare its values with '==', or put the "
                "method in 'impl Box<T is Equatable>'"});
  EXPECT_EQ(r.ErrorCount, 4) << r.Diagnostics;
}

// An argument that does not meet an `Equatable` bound names the part that
// does not compare, or the opt-out, as one unmet `Showable` bound does; one
// with no part to name says nothing more.
TEST(Equatable, AnUnmetBoundNamesWhatDoesNotCompare) {
  auto r = semaCheck(R"(struct F { f: (int) -> int; }
struct G is !Equatable { n: int; }
fn same<T is Equatable>(a: view T, b: view T) -> bool { return a == b; }
fn id(x: int) -> int { return x; }
fn main() -> int {
  let a = same(F(id), F(id));
  let b = same(G(1), G(1));
  let c = same([id, id], [id, id]);
  let d = same(id, id);
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":6:11: error: 'F' does not implement trait 'Equatable', "
                "which 'same' requires of 'T': its field 'f' has type '(int) "
                "-> int', which is not Equatable",
                ":7:11: error: 'G' does not implement trait 'Equatable', "
                "which 'same' requires of 'T': 'G' opts out of 'Equatable'",
                ":8:11: error: '[(int) -> int; 2]' does not implement trait "
                "'Equatable', which 'same' requires of 'T': its element has "
                "type '(int) -> int', which is not Equatable",
                ":9:11: error: '(int) -> int' does not implement trait "
                "'Equatable', which 'same' requires of 'T'\n"});
  EXPECT_EQ(r.ErrorCount, 4) << r.Diagnostics;
}

// A struct's or an enum's own `equals` is its `==`, and its own `toString`
// its text: each in the trait's block, with the trait's signature.
TEST(Equatable, AValuesOwnEqualsIsInItsTraitsBlock) {
  auto r = semaCheck(R"(struct P { x: int; }
impl P { view fn equals(other: view P) -> bool { return True; } }
struct Q { x: int; }
impl Q { view fn toString() -> Str { return "q"; } }
struct R { x: int; }
impl Equatable for R { view fn equals(other: view R) -> int { return 1; } }
enum E { A, B }
impl E { view fn equals(other: view E) -> bool { return True; } }
struct L is Equatable { f: (int) -> int; }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":2:10: error: 'equals' of struct 'P' is its '==': write it "
                "in an 'impl Equatable for P' block",
                ":4:10: error: 'toString' of struct 'Q' is its text: write "
                "it in an 'impl Showable for Q' block",
                ":6:24: error: 'view fn equals(view R) -> int' of struct 'R' "
                "does not match 'view fn equals(view R) -> bool' of trait "
                "'Equatable'",
                ":8:10: error: 'equals' of enum 'E' is its '==': write it in "
                "an 'impl Equatable for E' block",
                ":9:13: error: struct 'L' is not 'Equatable': its field 'f' "
                "has type '(int) -> int', which is not Equatable"});
  EXPECT_EQ(r.ErrorCount, 5) << r.Diagnostics;
}

// What writes its own `equals` is Equatable whatever its parts are, and so
// is what holds it; an `is` list may name the traits, the methods in a block
// of the type's.  A class overrides Obj's in a block too.
TEST(Equatable, AValueThatWritesItsOwnEqualsIsEquatable) {
  auto r = semaCheck(R"(fn inc(n: int) -> int { return n + 1; }
struct G { f: (int) -> int; }
impl Equatable for G { view fn equals(other: view G) -> bool { return True; } }
impl Showable for G { view fn toString() -> Str { return "g"; } }
struct M is Equatable & Showable { x: int; }
impl M {
  view fn equals(other: view M) -> bool { return True; }
  view fn toString() -> Str { return "m"; }
}
enum E { A, B }
impl Equatable for E { view fn equals(other: view E) -> bool { return True; } }
class C { n: int; }
impl Equatable for C { view fn equals(other: Obj) -> bool { return True; } }
class D { n: int; }
impl D { view fn equals(other: Obj) -> bool { return True; } }
fn same<T is Equatable>(a: T, b: T) -> bool { return a == b; }
fn main() -> int {
  let a = G(inc) == G(inc) and (G(inc), 1) == (G(inc), 1);
  let b = M(1) != M(2) and E::A == E::B and C(1) == C(2) and D(1) == D(2);
  let c = same(G(inc), G(inc)) and Str(G(inc)) == "g";
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0) << r.Diagnostics;
}

// A Hashable type is Equatable, by its parts or by a block of its own,
// which may come after the Hashable one.
TEST(Equatable, AHashableTypeIsEquatable) {
  auto r = semaCheck(R"(struct F { f: (int) -> int; }
impl Hashable for F { view fn hash() -> int { return 0; } }
struct G { f: (int) -> int; }
impl Hashable for G { view fn hash() -> int { return 0; } }
impl Equatable for G { view fn equals(other: view G) -> bool { return True; } }
struct S { x: int; }
impl Hashable for S { view fn hash() -> int { return self.x; } }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":2:1: error: struct 'F' cannot implement 'Hashable': its "
                "field 'f' has type '(int) -> int', which is not Equatable, "
                "and a Hashable type is Equatable"});
  EXPECT_EQ(r.ErrorCount, 1) << r.Diagnostics;
}
