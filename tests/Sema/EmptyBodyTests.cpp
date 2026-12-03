// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: declarations written with `;` in place of their body
// (docs/language/06-traits.md, "Marker traits"; docs/language/05-classes.md,
// "A class without a body").  A trait with no methods, `trait Tag;`, an
// `implement ... for` block that adds none, `implement Tag for A;`, and a class
// with no fields and no methods, `class B extends A;`, are checked as the empty
// bodies they stand for were.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <string>

using namespace paykan::test;

// A marker trait is met by a block without methods, by a class's list and
// through a superclass; a generic marker takes its type arguments.
TEST(EmptyBody, MarkersAndBlocksWithoutMethods) {
  auto r = semaCheck(R"(
trait Tag;
trait Keyed<K>;
trait Named { view fn name() -> Str; }
class A {
  n: int;
  view fn name() -> Str => "a";
}
class B extends A;
final class C extends A is Keyed<Str>;
implement Tag for A;
implement Named for A;
implement Keyed<int> for B;
fn tagged<T is Tag and Named>(x: view T) -> Str => x.name();
fn keyed<T is Keyed<int>>(x: view T) -> int => 1;
fn byName<T is Keyed<Str>>(x: view T) -> int => 2;
fn main() -> int {
  let b = B(1);
  let s = tagged(A(1)) + tagged(b) + tagged(C(2));
  return keyed(b) + byName(C(3)) + s.len();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A type without the marker fails the bound, and a block without methods
// whose trait requires one is missing it.
TEST(EmptyBody, AMarkerIsRequiredAndABlockIsChecked) {
  auto r = semaCheck(R"(
trait Tag;
fn tagged<T is Tag>(x: view T) -> int => 1;
class D { n: int; }
fn main() -> int { return tagged(D(1)); }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("'D' does not implement trait 'Tag', which "
                               "'tagged' requires of 'T'"),
            std::string::npos)
      << r.Diagnostics;
  r = semaCheck(R"(
trait Named { view fn name() -> Str; }
class D { n: int; }
implement Named for D;
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("4:1: error: class 'D' does not implement "
                               "'view fn name() -> Str' of trait 'Named'"),
            std::string::npos)
      << r.Diagnostics;
}

// `implement Cloneable for X;` derives `clone`, for the instances a bounded
// block names only; one that cannot derive it says so in the `;` form.
TEST(EmptyBody, CloneableWithoutABody) {
  auto r = semaCheck(R"(
class Box<T> { v: T; }
implement Cloneable for Box<T is Cloneable>;
class Note { text: Str; }
implement Cloneable for Note;
fn main() -> int {
  let b = Box(1).clone();
  let n = Note("x").clone();
  return b.v + n.text.len();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  r = semaCheck(R"(
class Box<T> { v: T; }
implement Cloneable for Box<T is Cloneable>;
class Plain { n: int; }
fn main() -> int {
  let b = Box(Plain(1)).clone();
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(
      r.Diagnostics.find("no method 'clone' on type 'Box<Plain>': "
                         "'clone' is in 'implement Cloneable for Box<T is "
                         "Cloneable>', and 'Plain' is not 'Cloneable'"),
      std::string::npos)
      << r.Diagnostics;
  r = semaCheck(R"(
class Plain { n: int; }
class Holder { p: Plain; }
implement Cloneable for Holder;
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(
      r.Diagnostics.find("'implement Cloneable for Holder;' cannot derive "
                         "'clone': its field 'p' ('Plain') has no "
                         "clone"),
      std::string::npos)
      << r.Diagnostics;
}

// `implement !Sendable for X;` is the standard library's; another trait is not
// opted out of, and the advice shows the `;` form.
TEST(EmptyBody, NegativeBlocksWithoutABody) {
  auto r = semaCheck(R"(
class A { n: int; }
implement !Hashable for A;
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("'implement !Hashable for': only 'Sendable' is "
                               "opted out of ('implement !Sendable for T;')"),
            std::string::npos)
      << r.Diagnostics;
  r = semaCheck(R"(
class A { n: int; }
implement !Sendable for A;
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("only the standard library opts a type out of "
                               "'Sendable'"),
            std::string::npos)
      << r.Diagnostics;
}
