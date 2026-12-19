// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: `not` negates a `bool` (docs/grammar.md section 7).  It is
// a keyword and a prefix operator at the level of `-`, `~`, `move`, `await`
// and `try`.  `!` is no expression operator: it is the result separator
// (`T ! E`, `! E`), part of `!=`, and the negative bound of `impl !Sendable
// for X;`, so `!x` is an ordinary syntax error.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <regex>
#include <string>

using namespace paykan::test;
using namespace paykan;

namespace {

const char *const kMain = "\nfn main() -> int { return 0; }\n";

/// The AST of `fn main` with @p stmt as its body, its spans left out, or ""
/// when it does not parse.
std::string shape(const std::string &stmt) {
  auto [ok, driver] = parse("fn main() -> int { " + stmt + " return 0; }");
  if (!ok)
    return "";
  static const std::regex span("<[0-9]+:[0-9]+-[0-9]+:[0-9]+>");
  return std::regex_replace(dumpAST(*driver), span, "");
}

} // namespace

// `not` binds as the old `!` did: tighter than every binary operator,
// looser than a postfix suffix, and nested with the other prefix
// operators in any order.  Each form has the AST of its parenthesised
// reading.
TEST(Not, BindsAsAPrefixOperator) {
  struct Case {
    const char *Src;
    const char *Reading;
  };
  for (const Case &c : {
           Case{"x = not a and b;", "x = (not a) and b;"},
           Case{"x = not a or b;", "x = (not a) or b;"},
           Case{"x = a and not b;", "x = a and (not b);"},
           Case{"x = not a == b;", "x = (not a) == b;"},
           Case{"x = not a < b;", "x = (not a) < b;"},
           Case{"x = a == not b;", "x = a == (not b);"},
           Case{"x = not not a;", "x = not (not a);"},
           Case{"x = not f(a);", "x = not (f(a));"},
           Case{"x = not a.b.c();", "x = not (a.b.c());"},
           Case{"x = not a[0];", "x = not (a[0]);"},
           Case{"x = not id<bool>(a < b);", "x = not (id<bool>(a < b));"},
           Case{"x = not -a;", "x = not (-a);"},
           Case{"x = not try f();", "x = not (try f());"},
           Case{"x = not await t;", "x = not (await t);"},
           Case{"x = -not a;", "x = -(not a);"},
           Case{"x = if not a then 1 else 2;", "x = if (not a) then 1 else 2;"},
           Case{"x = not(a);", "x = not a;"},
           Case{"x = not is;", "x = not (is);"},
           Case{"if not a { }", "if (not a) { }"},
           Case{"while not a { }", "while (not a) { }"},
           Case{"h = fn(v: bool) => not v;", "h = fn(v: bool) => (not v);"},
           Case{"g(not a, not b);", "g((not a), (not b));"},
           Case{"not a;", "(not a);"},
       }) {
    SCOPED_TRACE(c.Src);
    const std::string got = shape(c.Src);
    ASSERT_NE(got, "");
    EXPECT_EQ(got, shape(c.Reading));
  }
}

// A function returning a result next to a `not`, and the three `!`s that
// stay.
TEST(Not, TheOtherBangsStay) {
  EXPECT_TRUE(parse("fn f(c: bool) -> int ! E => if not c then 1 else 2;\n"
                    "fn g(c: bool) -> ! E { if not c { raise E(); } }\n"
                    "fn h(r: int ! E) -> bool => not (r != r);\n"
                    "class H { n: int; }\n"
                    "impl !Sendable for H;" +
                    std::string(kMain))
                  .Ok);
}

// `!x` is an ordinary syntax error at its `!`, with no note and no hint,
// wherever an expression goes, and the program after it is read: the
// second error is reported where it is.
TEST(Not, ABangIsNoPrefixOperator) {
  struct Case {
    const char *Stmt;
    unsigned Column; // of the `!`, in "fn main() -> int { " + Stmt
  };
  for (const Case &c : {
           Case{"x = !a;", 24},
           Case{"x = !!a;", 24},
           Case{"x = !(a);", 24},
           Case{"if !a { }", 23},
           Case{"while !a { }", 26},
           Case{"return !a;", 27},
           Case{"x = a and !b;", 30},
           Case{"x = a == !b;", 29},
           Case{"x = if !a then 1 else 2;", 27},
           Case{"x = if a then !b else c;", 34},
           Case{"g(!a);", 22},
           Case{"g(a, !b);", 25},
           Case{"x = [!a, b];", 25},
           Case{"x = (!a, b);", 25},
           Case{"h = fn(v: bool) => !v;", 39},
           Case{"!a;", 20},
           Case{"match a { True { x = !a; } _ { } }", 41},
       }) {
    SCOPED_TRACE(c.Stmt);
    auto r = parseWithDiags(std::string("fn main() -> int { ") + c.Stmt +
                            " return 0; }\nfn k() -> int { x = ; }\n");
    EXPECT_FALSE(r.Ok);
    ASSERT_EQ(r.Diags.size(), 2u) << r.Text;
    EXPECT_EQ(r.Diags[0].Message, "unexpected '!'; expected an expression")
        << r.Text;
    EXPECT_EQ(r.Diags[0].Loc.getLineStart(), 1u) << r.Text;
    EXPECT_EQ(r.Diags[0].Loc.getColumnStart(), c.Column) << r.Text;
    EXPECT_EQ(r.Diags[1].Loc.getLineStart(), 2u) << r.Text;
    EXPECT_EQ(r.Text.find("note:"), std::string::npos) << r.Text;
    EXPECT_EQ(r.Text.find("'not'"), std::string::npos) << r.Text;
  }
  // An expression body, and a `!` at the top level.
  auto body =
      parseWithDiags("fn f(b: bool) -> bool => !b;" + std::string(kMain));
  ASSERT_EQ(body.Diags.size(), 1u) << body.Text;
  EXPECT_EQ(body.Diags[0].Message, "unexpected '!'; expected an expression");
  EXPECT_EQ(body.Diags[0].Loc.getColumnStart(), 26u);
  auto top = parseWithDiags("!x;" + std::string(kMain));
  ASSERT_EQ(top.Diags.size(), 1u) << top.Text;
  EXPECT_EQ(top.Diags[0].Loc.getColumnStart(), 1u);
  // `! =` is no `!=`.
  auto spaced = parseWithDiags("fn main() -> int { k = x ! = y; return 0; }");
  ASSERT_EQ(spaced.Diags.size(), 1u) << spaced.Text;
  EXPECT_EQ(spaced.Diags[0].Message,
            "unexpected '!'; expected ';' after the assignment");
  EXPECT_EQ(spaced.Diags[0].Loc.getColumnStart(), 26u);
}

// `not` is a keyword: never a name, and a word that only starts with it is
// an identifier.
TEST(Not, IsAKeyword) {
  struct Case {
    const char *Src;
    const char *Error;
  };
  for (const Case &c : {
           Case{"fn not() {}",
                "1:4: error: unexpected 'not'; expected a function name "
                "after 'fn'"},
           Case{"fn f(not: int) {}", "1:6: error: unexpected 'not'; expected a "
                                     "parameter name or '_'"},
           Case{"struct S { not: int; }",
                "1:12: error: unexpected 'not'; expected a field ('name: "
                "Type;') in the struct body"},
           Case{"fn f() { let not = 1; }",
                "1:14: error: unexpected 'not'; expected a variable name "
                "after 'let'"},
           Case{"fn f(a: A) { b = a.not; }",
                "1:20: error: unexpected 'not'; expected a field or method "
                "name after '.'"},
           Case{"fn f() { not = 1; }",
                "1:14: error: unexpected '='; expected an expression"},
           Case{"import ::not;",
                "1:10: error: unexpected 'not'; expected a module name"},
       }) {
    SCOPED_TRACE(c.Src);
    auto r = parseWithDiags(std::string(c.Src) + kMain);
    EXPECT_FALSE(r.Ok);
    ASSERT_EQ(r.Diags.size(), 1u) << r.Text;
    EXPECT_NE(r.Text.find(c.Error), std::string::npos) << r.Text;
  }
  EXPECT_TRUE(parse("fn f(nothing: bool, knot: bool, not_: bool) -> bool => "
                    "not nothing and not knot and not not_;" +
                    std::string(kMain))
                  .Ok);
}
