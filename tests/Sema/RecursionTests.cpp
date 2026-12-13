// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: a function that can only call itself (docs/language/
// 03-functions.md, "Recursion").  Every path through its body reaches the
// call, so nothing it is given makes it return; a function with a path that
// does not recurse is an ordinary recursion and is left alone.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

/// The one error of @p src, or its diagnostics when it has none.
std::string onlyRecursion(const std::string &src) {
  auto r = semaCheck(src);
  if (r.Ok)
    return "(no error)\n" + r.Diagnostics;
  return r.Diagnostics;
}

} // namespace

// -- What can only recurse

TEST(Recursion, AnExpressionBodyThatCallsItself) {
  EXPECT_NE(onlyRecursion("fn f(x: int) -> int => f(x);\n"
                          "fn main() -> int { return f(1); }\n")
                .find("'f' never returns: it always calls itself (give it a "
                      "path that returns without the call)"),
            std::string::npos);
}

TEST(Recursion, ABlockBodyThatCallsItself) {
  // The statements before the call do not branch, so the call is reached
  // whatever the argument is.
  EXPECT_NE(onlyRecursion("fn f(x: int) -> int {\n"
                          "  let y = x + 1;\n"
                          "  return f(y);\n}\n"
                          "fn main() -> int { return f(1); }\n")
                .find("'f' never returns: it always calls itself"),
            std::string::npos);
}

TEST(Recursion, ACallInAnArgumentIsReachedToo) {
  // `helper(f(n))` evaluates `f(n)` to call `helper` at all.
  EXPECT_NE(onlyRecursion("fn helper(n: int) -> int { return n; }\n"
                          "fn f(n: int) -> int { return helper(f(n)); }\n"
                          "fn main() -> int { return f(1); }\n")
                .find("'f' never returns: it always calls itself"),
            std::string::npos);
}

TEST(Recursion, ACallInAConditionIsReachedToo) {
  EXPECT_NE(onlyRecursion("fn f(n: int) -> int {\n"
                          "  if f(n) == 0 { return 1; }\n"
                          "  return 2;\n}\n"
                          "fn main() -> int { return f(1); }\n")
                .find("'f' never returns: it always calls itself"),
            std::string::npos);
}

TEST(Recursion, MainItself) {
  EXPECT_NE(onlyRecursion("fn main() -> int { return main(); }\n")
                .find("'main' never returns: it always calls itself"),
            std::string::npos);
}

TEST(Recursion, TwoFunctionsThatCallEachOther) {
  const std::string d = onlyRecursion("fn a(n: int) -> int => b(n);\n"
                                      "fn b(n: int) -> int => a(n);\n"
                                      "fn main() -> int { return a(1); }\n");
  EXPECT_NE(d.find("'a' never returns: it always calls 'b', which always "
                   "calls 'a' (give one of them a path that returns without "
                   "the call)"),
            std::string::npos)
      << d;
  // The rest of the cycle is noted where each call is.
  EXPECT_NE(d.find("note: 'b' always calls 'a' here"), std::string::npos) << d;
}

TEST(Recursion, AChainOfThree) {
  const std::string d = onlyRecursion("fn a(n: int) -> int => b(n);\n"
                                      "fn b(n: int) -> int => c(n);\n"
                                      "fn c(n: int) -> int => a(n);\n"
                                      "fn main() -> int { return a(1); }\n");
  EXPECT_NE(d.find("'a' never returns: it always calls 'b', which always "
                   "calls 'c', which always calls 'a'"),
            std::string::npos)
      << d;
  EXPECT_NE(d.find("note: 'b' always calls 'c' here"), std::string::npos) << d;
  EXPECT_NE(d.find("note: 'c' always calls 'a' here"), std::string::npos) << d;
}

TEST(Recursion, AnInstantiationThatCallsItself) {
  // A generic recurses per instantiation, which is what the error names.
  EXPECT_NE(
      onlyRecursion("fn loopy<T is Copyable>(x: T) -> int => loopy<T>(x);\n"
                    "fn main() -> int { return loopy<int>(1); }\n")
          .find("'loopy<int>' never returns: it always calls itself"),
      std::string::npos);
}

// -- What is an ordinary recursion

TEST(Recursion, ABaseCaseInAnIf) {
  auto r = semaCheck("fn down(n: int) -> int {\n"
                     "  if n == 0 { return 0; }\n"
                     "  return 1 + down(n - 1);\n}\n"
                     "fn main() -> int { return down(3); }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Recursion, ABaseCaseInAMatchArm) {
  auto r = semaCheck("fn pick(n: int) -> int {\n"
                     "  match n {\n"
                     "    0 { return 0; }\n"
                     "    _ { return pick(n - 1); }\n"
                     "  }\n}\n"
                     "fn main() -> int { return pick(3); }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Recursion, ABaseCaseInAnExpressionBody) {
  auto r = semaCheck(
      "fn fact(n: int) -> int => if n <= 1 then 1 else n * fact(n - 1);\n"
      "fn main() -> int { return fact(5); }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Recursion, ACallOnTheRightOfAnd) {
  // `and` runs its right side only for a true left side.
  auto r = semaCheck("fn any(n: int) -> bool { return n > 0 and any(n - 1); }\n"
                     "fn main() -> int { return 0; }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Recursion, ACallInALoopBody) {
  auto r = semaCheck("fn each(n: int) -> int {\n"
                     "  for i in 0..n {\n"
                     "    return each(n - 1);\n"
                     "  }\n"
                     "  return 0;\n}\n"
                     "fn main() -> int { return each(3); }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Recursion, ACallInALambda) {
  // A lambda's body runs where the lambda is called, not where it is made.
  auto r = semaCheck("fn later(n: int) -> int {\n"
                     "  let f = fn(x: int) -> int => later(x);\n"
                     "  return n;\n}\n"
                     "fn main() -> int { return later(1); }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Recursion, AChainThatIsNoCycle) {
  auto r = semaCheck("fn a(n: int) -> int => b(n);\n"
                     "fn b(n: int) -> int => c(n);\n"
                     "fn c(n: int) -> int => n;\n"
                     "fn main() -> int { return a(1); }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Recursion, AMethodThatCallsItself) {
  // A method is left alone: a call of one may reach an override.
  auto r = semaCheck("class C { n: int; }\n"
                     "impl C {\n"
                     "  fn __init__(n: int) { self.n = n; }\n"
                     "  view fn go() -> int => self.go();\n}\n"
                     "fn main() -> int { return C(1).go(); }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}
