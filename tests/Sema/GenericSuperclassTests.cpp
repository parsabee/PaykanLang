// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: a superclass that is an instance of a generic class
// (docs/language/13-generics.md, "Generic superclasses").  The instance is
// the superclass, its subclasses are its objects, its type arguments meet
// its bounds, and what is no class, a final one or a cycle is reported.  An
// instance can have subclasses, in another module too, unless its generic
// class is `final`.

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

// A subclass of an instance is given where the instance is expected, and
// one of another instance is not; the default `__init__` infers the type
// arguments through the superclass's, by the names of its `impl` block.
TEST(GenericSuperclass, AnInstanceIsTheSuperclass) {
  auto r = semaCheck(R"(class Base<T> { v: T; }
impl Base<U> { fn __init__(x: U) { self.v = move x; } }
class IntBox extn Base<int> { w: int; }
class W<T> extn Base<(T, int)> { k: Str; }
fn take(b: Base<int>) -> int { return 0; }
fn takePair(b: Base<(float, int)>) -> int { return 0; }
fn main() -> int {
  let n = take(IntBox(1, 2));
  let p = takePair(W((1.5, 2), "k"));
  let q = take(W((1.5, 2), "k"));
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":10:16: error: argument 1 of 'take' has type 'W<float>', "
                "expected 'Base<int>'"});
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
}

// What is no generic class's instance is reported, at the superclass, and
// a chain of superclasses back to its start, through generic classes too,
// at the generic class.
TEST(GenericSuperclass, WhatIsNoSuperclass) {
  auto r = semaCheck(R"(class Animal { n: int; }
final class Sealed<T> { v: T; }
struct Pair<A, B> { a: A; b: B; }
class A1<T> extn B1<T>;
class B1<T> extn A1<T>;
class C2 extn D2<int>;
class D2<T> extn C2;
class Self<T> extn Self<T>;
class X1 extn Animal<int>;
class X2 extn Sealed<int>;
class X3 extn Pair<int, int>;
class X4 extn Nope<int>;
class X5 extn Base;
class Base<T> { v: T; }
class X6 extn Base<int, int>;
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(
      r,
      {":4:1: error: cyclic inheritance involving class 'A1'",
       ":7:1: error: cyclic inheritance involving class 'D2'",
       ":8:1: error: cyclic inheritance involving class 'Self'",
       ":9:15: error: 'Animal' is not a generic class and takes no type "
       "arguments",
       ":10:15: error: cannot inherit from 'Sealed<int>': class is final",
       ":11:15: error: superclass 'Pair<int, int>' of class 'X3' is a struct, "
       "not a class",
       ":12:15: error: superclass 'Nope' of class 'X4' is not defined",
       ":13:1: error: superclass 'Base' of class 'X5' is a generic class: "
       "write its type arguments, as in 'extn Base<T>'",
       ":15:15: error: generic class 'Base' expects 1 type argument(s), got "
       "2"});
  EXPECT_EQ(r.ErrorCount, 9u) << r.Diagnostics;
}

// The superclass's type arguments meet its generic class's bounds, checked
// where the class that names them is instantiated.
TEST(GenericSuperclass, TheArgumentsMeetTheBounds) {
  auto r = semaCheck(R"(class Sorted<T is Hashable> { v: T; }
class Twice<T> extn Sorted<T>;
fn main() -> int {
  let ok = Twice<int>(1);
  let t = Twice<(int) -> int>(fn(x: int) -> int { return x; });
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":2:21: error: '(int) -> int' does not implement trait "
                "'Hashable', which 'Sorted' requires of 'T'",
                ":5:11: note: in instantiation of 'Twice<(int) -> int>' "
                "requested here"});
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
}

// A module others import does not know what is derived from an instance
// of its generic class: a field leaves such an object, and a `parallel for`
// body calls its virtual method, only when the generic class is `final`.
// A program's main module knows its own instances' subclasses.
TEST(GenericSuperclass, AnInstanceMayHaveSubclassesElsewhere) {
  auto lib = semaCheck(R"(class Bag<T> { name: Str; v: T; }
final class Box<T> { name: Str; v: T; }
fn bag(c: Bag<int>) -> Str { return move c.name; }
fn box(c: Box<int>) -> Str { return move c.name; }
)");
  EXPECT_FALSE(lib.Ok);
  expectAll(lib,
            {":3:37: error: cannot move 'c.name' out of 'c': a class another "
             "module derives from 'Bag<int>' may declare a '__deinit__', which "
             "runs on the whole object; declare 'Bag' a 'final class', or "
             "write 'mem::replace(c.name, v)'"});
  EXPECT_EQ(lib.ErrorCount, 1u) << lib.Diagnostics;

  auto calls =
      semaCheck(R"(class Bag<T> { v: T; view fn m() -> int { return 1; } }
final class Box<T> { v: T; view fn m() -> int { return 1; } }
fn calls() -> int {
  total = 0;
  parallel for i in 0..2 { total += Bag<int>(i).m() + Box<int>(i).m(); }
  return total;
}
)");
  EXPECT_FALSE(calls.Ok);
  expectAll(calls, {":5:37: error: a 'parallel for' body cannot call "
                    "'Bag<int>.m', which a class derived from 'Bag<int>' may "
                    "override"});
  EXPECT_EQ(calls.ErrorCount, 1u) << calls.Diagnostics;

  auto program = semaCheck(R"(class Bag<T> { name: Str; v: T; }
fn bag(c: Bag<int>) -> Str { return move c.name; }
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(program.Ok) << program.Diagnostics;

  // Unless one of its classes declares a `__deinit__`, which runs on it.
  auto deinit = semaCheck(R"(import ::io;
class Bag<T> { name: Str; v: T; }
class Loud<T> extn Bag<T> { fn __deinit__() { io::println("loud"); } }
fn bag(c: Bag<int>) -> Str { return move c.name; }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(deinit.Ok);
  expectAll(deinit, {":4:37: error: cannot move 'c.name' out of 'c': a "
                     "'Bag<int>' may be a 'Loud', which runs the '__deinit__' "
                     "of 'Loud'"});
  EXPECT_EQ(deinit.ErrorCount, 1u) << deinit.Diagnostics;
}
