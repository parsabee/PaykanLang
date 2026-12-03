// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: `let` locals cannot be reassigned.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

TEST(Let, CannotBeReassigned) {
  auto r = semaCheck(R"(fn main() -> int {
  let n = 3;
  n = 4;
  b = 0;
  n, b = (5, 6);
  {
    n = 7;
  }
  return n;
})");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  for (const char *diag : {":3:3: error: 'n' is declared with 'let' and "
                           "cannot be reassigned",
                           ":5:3: error: 'n' is declared with 'let' and "
                           "cannot be reassigned",
                           ":7:5: error: 'n' is declared with 'let' and "
                           "cannot be reassigned"})
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
}

// A `let` local is otherwise an ordinary variable: it takes its
// initializer's type (or its annotation), an inner block may declare its own
// variable of the same name, and the object a `let` reference holds can
// still be changed through it when the reference is `mutable` (an object an
// array holds follows the array's `let`: see the Qualifier tests).
TEST(Let, IsAnOrdinaryLocalOtherwise) {
  auto ok = semaCheck(R"(
    class Point { x: int; }
    implement Point { fn __init__(x: int) { self.x = x; } }
    fn main() -> int {
      let n = 3;
      let f: float = 2;
      let p: mutable Point = Point(1);
      ps = [Point(2)];
      p.x = n;
      ps[0].x = p.x;
      { n: int = 4; n = 5; }
      i = 0;
      while i < 2 { let k = i; i = i + k + 1; }
      return n + p.x + ps[0].x;
    }
  )");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;

  auto r = semaCheck(R"(fn main() -> int {
  let s = "a";
  t: int = s;
  let u: int = "b";
  return 0;
})");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(
      r.Diagnostics.find(":3:3: error: initializer of type 'Str' does "
                         "not match declared type 'int' for variable 't'"),
      std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(
      r.Diagnostics.find(":4:3: error: initializer of type 'Str' does "
                         "not match declared type 'int' for variable 'u'"),
      std::string::npos)
      << r.Diagnostics;
}
