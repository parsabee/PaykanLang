// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: if/else, while, for, compound assignment, logical ops,
// ternary, break/continue

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

// ─── if / else / else-if ────────────────────────────────────────────────────

TEST(ControlFlow, IfStmt) {
  auto [ok, _] = parse(R"(import ::io;
    fn main() -> int {
      if True {
        io::println("yes");
      }
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, IfElseStmt) {
  auto [ok, _] = parse(R"(import ::io;
    fn main() -> int {
      x: int = 10;
      if x > 5 {
        io::println("big");
      } else {
        io::println("small");
      }
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, IfElifElse) {
  auto [ok, _] = parse(R"(import ::io;
    fn main() -> int {
      x: int = 42;
      if x > 100 {
        io::println("large");
      } elif x > 10 {
        io::println("medium");
      } else {
        io::println("small");
      }
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, NestedIf) {
  auto [ok, _] = parse(R"(import ::io;
    fn main() -> int {
      x: int = 5;
      if x > 0 {
        if x < 10 {
          io::println("single digit positive");
        }
      }
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

// ─── while ──────────────────────────────────────────────────────────────────

TEST(ControlFlow, WhileStmt) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      i: int = 0;
      while i < 5 {
        i = i + 1;
      }
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, WhileTrue) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      while True {
        return 0;
      }
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

// ─── for ─────────────────────────────────────────────────────────────────────

TEST(ControlFlow, ForStmt) {
  auto [ok, driver] = parse(R"(fn main() -> int {
  for i in 0..n { }
  for b: u8 in 9..=0 step -3 { break; }
  return 0;
}
)");
  ASSERT_TRUE(ok);
  std::string d = dumpAST(*driver);
  for (const char *e :
       {"ForStmt <2:3-2:20> ..\n    | |-VarDecl <2:7-2:8> 'i'\n"
        "    | |-IntegerLiteral <2:12-2:13> 0\n"
        "    | |-Identifier <2:15-2:16> 'n'\n"
        "    | `-CompoundStmt <2:18-2:18>\n",
        "ForStmt <3:3-3:40> ..= step\n    | |-VarDecl <3:7-3:12> 'b' type\n"
        "    | | `-BuiltinType 'u8'\n"
        "    | |-IntegerLiteral <3:16-3:17> 9\n"
        "    | |-IntegerLiteral <3:20-3:21> 0\n"
        "    | |-UnaryExpr <3:27-3:29> '-'\n"})
    EXPECT_NE(d.find(e), std::string::npos) << e << "\n" << d;
}

// `for _` binds no name: its VarDecl's name is empty, and `_` is still not
// an expression in the body.
TEST(ControlFlow, ForDiscardsItsVariable) {
  auto [ok, driver] = parse(R"(fn main() -> int {
  for _ in 0..n { }
  for _: u8 in 0..=255 { }
  return 0;
}
)");
  ASSERT_TRUE(ok);
  std::string d = dumpAST(*driver);
  for (const char *e :
       {"ForStmt <2:3-2:20> ..\n    | |-VarDecl <2:7-2:8> '_'\n",
        "    | |-VarDecl <3:7-3:12> '_' type\n"})
    EXPECT_NE(d.find(e), std::string::npos) << e << "\n" << d;

  EXPECT_FALSE(parse("fn main() -> int { for _ in 0..3 { x = _; } "
                     "return 0; }")
                   .Ok);
}

// `in` and `step` are words only in a `for` header: a variable or field may
// be named so, the step may be a variable named `step`, and the loop's
// variable may be named `in`.  The ends are any expressions, `..` taking
// the lowest precedence.
TEST(ControlFlow, ForInAndStepAreNotKeywords) {
  auto [ok, driver] = parse(R"(fn main() -> int {
  step = 2;
  for i in step - 1..step * 4 + 1 step step { }
  for in in 0..3 { x = in; }
  return 0;
}
)");
  ASSERT_TRUE(ok);
  std::string d = dumpAST(*driver);
  EXPECT_NE(d.find("ForStmt <3:3-3:48> .. step\n"), std::string::npos) << d;
  EXPECT_NE(d.find("| |-BinaryExpr <3:12-3:20> '-'"), std::string::npos) << d;
  EXPECT_NE(d.find("| |-BinaryExpr <3:22-3:34> '+'"), std::string::npos) << d;
  EXPECT_NE(d.find("| |-VarDecl <4:7-4:9> 'in'"), std::string::npos) << d;
}

TEST(ControlFlow, ForSyntaxErrors) {
  struct Case {
    const char *Loop;
    const char *Error;
  };
  for (const Case &c :
       {Case{"for x in xs { }", "expected '..' or '..=' in the 'for' loop's "
                                "range ('start..end')"},
        Case{"for (i in 0..3) { }",
             "expected the loop variable's name or '_' after 'for'"},
        Case{"for i 0..3 { }", "expected 'in' after the 'for' loop's variable"},
        Case{"for i in 0..3 2 { }",
             "expected 'step' or '{' after the 'for' loop's range"},
        Case{"for i in 0..3 step 2 3 { }",
             "expected '{' after the 'for' loop's step"}}) {
    auto r = parseWithDiags(std::string("fn main() -> int {\n  xs = 1;\n  ") +
                            c.Loop + "\n  return 0;\n}\n");
    EXPECT_FALSE(r.Ok) << c.Loop;
    ASSERT_FALSE(r.Diags.empty()) << c.Loop;
    EXPECT_NE(r.Diags[0].Message.find(c.Error), std::string::npos)
        << c.Loop << ": " << r.Diags[0].Message;
  }
}

// ─── compound assignment ────────────────────────────────────────────────────

// `t op= v` is the assignment `t = t op v`: the value reads the target
// through a copy of its expression, and the right-hand side is one operand
// whatever its operators.  A field's or an element's is marked compound:
// its target's parts are evaluated once, so `xs[f()] -= 2` calls `f` once.
// The same assignment written out is not.
TEST(ControlFlow, CompoundAssignmentIsAnAssignment) {
  auto [ok, driver] = parse(R"(fn main() -> int {
  x += 1;
  p.n *= a + b;
  xs[f()] -= 2;
  y /= 2; z %= 3;
  p.n = p.n * 2; xs[f()] = xs[f()] - 2;
  return 0;
}
)");
  ASSERT_TRUE(ok);
  std::string d = dumpAST(*driver);
  for (const char *e :
       {"AssignStmt <2:3-2:10> 'x'\n    | `-BinaryExpr <2:3-2:9> '+'\n"
        "    |   |-Identifier <2:3-2:4> 'x'\n"
        "    |   `-IntegerLiteral <2:8-2:9> 1\n",
        "MemberAssignStmt 'n' <3:3-3:16> compound\n"
        "    | |-Identifier <3:3-3:4> 'p'\n"
        "    | `-BinaryExpr <3:3-3:15> '*'\n"
        "    |   |-MemberAccessExpr 'n' <3:3-3:6>\n"
        "    |   | `-Identifier <3:3-3:4> 'p'\n"
        "    |   `-BinaryExpr <3:10-3:15> '+'\n",
        "SubscriptAssignStmt <4:3-4:16> compound\n"
        "    | |-Identifier <4:3-4:5> 'xs'\n"
        "    | |-CallExpr <4:6-4:9> 'f'\n"
        "    | `-BinaryExpr <4:3-4:15> '-'\n"
        "    |   |-SubscriptExpr <4:3-4:10>\n"
        "    |   | |-Identifier <4:3-4:5> 'xs'\n"
        "    |   | `-CallExpr <4:6-4:9> 'f'\n",
        "BinaryExpr <5:3-5:9> '/'", "BinaryExpr <5:11-5:17> '%'",
        "MemberAssignStmt 'n' <6:3-6:17>\n",
        "SubscriptAssignStmt <6:18-6:40>\n"})
    EXPECT_NE(d.find(e), std::string::npos) << e << "\n" << d;
}

TEST(ControlFlow, CompoundAssignmentTargets) {
  auto r = parseWithDiags("fn main() -> int {\n  f() += 1;\n  return 0;\n}\n");
  ASSERT_FALSE(r.Ok);
  ASSERT_FALSE(r.Diags.empty());
  EXPECT_EQ(r.Diags[0].Message, "left-hand side of '+=' must be an identifier, "
                                "field access, or subscript");
  // An operator and `=` apart are not one: `x + = 1` is a syntax error.
  auto apart =
      parseWithDiags("fn main() -> int {\n  x + = 1;\n  return 0;\n}\n");
  EXPECT_FALSE(apart.Ok);
}

// The bitwise compound assignments desugar as `+=` does
// (docs/design/bitwise.md); `>>=` is a `>` directly followed by `>=`.
TEST(ControlFlow, BitwiseCompoundAssignments) {
  auto [ok, driver] = parse(R"(fn main() -> int {
  x &= 1;
  x |= 2;
  x ^= 3;
  x <<= 4;
  x >>= 5;
  p.f >>= 1;
  xs[i] <<= 1;
  return 0;
}
)");
  ASSERT_TRUE(ok);
  std::string d = dumpAST(*driver);
  for (const char *e :
       {"AssignStmt <2:3-2:10> 'x'\n    | `-BinaryExpr <2:3-2:9> '&'\n"
        "    |   |-Identifier <2:3-2:4> 'x'\n"
        "    |   `-IntegerLiteral <2:8-2:9> 1\n",
        "AssignStmt <3:3-3:10> 'x'\n    | `-BinaryExpr <3:3-3:9> '|'\n",
        "AssignStmt <4:3-4:10> 'x'\n    | `-BinaryExpr <4:3-4:9> '^'\n",
        "AssignStmt <5:3-5:11> 'x'\n    | `-BinaryExpr <5:3-5:10> '<<'\n"
        "    |   |-Identifier <5:3-5:4> 'x'\n"
        "    |   `-IntegerLiteral <5:9-5:10> 4\n",
        "AssignStmt <6:3-6:11> 'x'\n    | `-BinaryExpr <6:3-6:10> '>>'\n"
        "    |   |-Identifier <6:3-6:4> 'x'\n"
        "    |   `-IntegerLiteral <6:9-6:10> 5\n",
        "MemberAssignStmt 'f' <7:3-7:13> compound\n"
        "    | |-Identifier <7:3-7:4> 'p'\n"
        "    | `-BinaryExpr <7:3-7:12> '>>'\n"
        "    |   |-MemberAccessExpr 'f' <7:3-7:6>\n",
        "SubscriptAssignStmt <8:3-8:15> compound\n"
        "    | |-Identifier <8:3-8:5> 'xs'\n"
        "    | |-Identifier <8:6-8:7> 'i'\n"
        "    | `-BinaryExpr <8:3-8:14> '<<'\n"
        "    |   |-SubscriptExpr <8:3-8:8>\n"})
    EXPECT_NE(d.find(e), std::string::npos) << e << "\n" << d;

  // The target of `>>=` is the expression before it, a comparison here.
  auto r =
      parseWithDiags("fn main() -> int {\n  a < b >>= c;\n  return 0;\n}\n");
  ASSERT_FALSE(r.Ok);
  ASSERT_FALSE(r.Diags.empty());
  EXPECT_EQ(r.Diags[0].Message, "left-hand side of '>>=' must be an "
                                "identifier, field access, or subscript");
  EXPECT_EQ(r.Diags[0].Loc.getColumnStart(), 3u);
  // `>>` and `=` apart are a shift with no right operand.
  EXPECT_FALSE(
      parseWithDiags("fn main() -> int {\n  x >> = 1;\n  return 0;\n}\n").Ok);
}

// ─── logical operators ──────────────────────────────────────────────────────

TEST(ControlFlow, LogicalAnd) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      a: bool = True and False;
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, LogicalOr) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      a: bool = True or False;
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, LogicalPrecedence) {
  // && binds tighter than ||
  auto [ok, _] = parse(R"(
    fn main() -> int {
      a: bool = True or False and True;
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, LogicalWithRelational) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      x: int = 5;
      y: int = 10;
      a: bool = x > 0 and y < 20;
      b: bool = x == 5 or y != 10;
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

// ─── ternary ────────────────────────────────────────────────────────────────

TEST(ControlFlow, TernaryBasic) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      x: int = if True then 1 else 2;
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, TernaryNested) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      x: int = if True then 1 else if False then 2 else 3;
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, TernaryWithRelational) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      a: int = 5;
      x: int = if a > 3 then 10 else 20;
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

// ─── break / continue ───────────────────────────────────────────────────────

TEST(ControlFlow, BreakInWhile) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      while True {
        break;
      }
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, ContinueInWhile) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      i: int = 0;
      while i < 10 {
        i = i + 1;
        continue;
      }
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

TEST(ControlFlow, BreakContinueNested) {
  auto [ok, _] = parse(R"(
    fn main() -> int {
      while True {
        while True {
          break;
        }
        continue;
      }
      return 0;
    }
  )");
  EXPECT_TRUE(ok);
}

// ─── conditions without parentheses ─────────────────────────────────────────

namespace {
/// How many times @p what occurs in @p s.
size_t count(const std::string &s, const std::string &what) {
  size_t n = 0;
  for (size_t at = s.find(what); at != std::string::npos;
       at = s.find(what, at + 1))
    ++n;
  return n;
}
} // namespace

TEST(ControlFlow, ParenthesisedConditionIsAParenthesisedExpression) {
  // The old spelling still parses: `(x > 1)` is an expression.
  auto [ok, driver] = parse(R"(
    fn main() -> int {
      x = 2;
      if x > 1 { x = 0; } elif (x == 1) and (x < 3) { x = 1; }
      while x < 3 { x = x + 1; }
      return x;
    }
  )");
  ASSERT_TRUE(ok);
  std::string ast = dumpAST(*driver);
  EXPECT_EQ(count(ast, "IfStmt"), 2u) << ast;
  EXPECT_EQ(count(ast, "WhileStmt"), 1u) << ast;
}

TEST(ControlFlow, ThenAfterTheConditionMakesATernaryStatement) {
  // `if c then a else b;` is an expression statement; `if c {` is an
  // if-statement even when c holds a ternary, brackets or a lambda.
  auto [ok, driver] = parse(R"(
    fn main() -> int {
      c = True;
      if c then 1 else 2;
      if if c then False else True { c = False; }
      if if c then True else False { c = True; }
      if [1, 2][0] > 0 { c = True; }
      if fn(x: int) -> bool { return x > 0; }(1) { c = False; }
      while if c then False else c { c = False; }
      return 0;
    }
  )");
  ASSERT_TRUE(ok);
  std::string ast = dumpAST(*driver);
  EXPECT_EQ(count(ast, "IfStmt"), 4u) << ast;
  EXPECT_EQ(count(ast, "WhileStmt"), 1u) << ast;
  EXPECT_EQ(count(ast, "TernaryExpr"), 4u) << ast;
}

TEST(ControlFlow, ConditionNeedsABlock) {
  EXPECT_FALSE(parse("fn main() -> int { if 1 > 0 return 0; }").Ok);
  EXPECT_FALSE(parse("fn main() -> int { while True return 0; }").Ok);
  EXPECT_FALSE(parse("fn main() -> int { if { } return 0; }").Ok);
}

// ─── elif ───────────────────────────────────────────────────────────────────

TEST(ControlFlow, ElifChainsNestAsElseBranches) {
  // Each `elif` is an IfStmt in the else branch of the one before; it may
  // start its own line.
  auto [ok, driver] = parse(R"(
    fn main() -> int {
      x = 1;
      if x > 0 { x = 2; }
      elif x == 0 { x = 3; }
      elif x == -1 { x = 4; }
      else { x = 5; }
      if x > 9 { x = 6; } elif x > 8 { x = 7; }
      return if x > 0 then 1 else if x == 0 then 0 else -1;
    }
  )");
  ASSERT_TRUE(ok);
  std::string ast = dumpAST(*driver);
  EXPECT_EQ(count(ast, "IfStmt"), 5u) << ast;
  EXPECT_EQ(count(ast, "TernaryExpr"), 2u) << ast;
}

TEST(ControlFlow, EachFormRejectsTheOthersElseIf) {
  EXPECT_FALSE(
      parse("fn main() -> int { if True { } else if False { } return 0; }").Ok);
  EXPECT_FALSE(
      parse("fn main() -> int { return if True then 1 elif False then 2 "
            "else 3; }")
          .Ok);
  // `elif` is reserved, and only continues an if-statement.
  EXPECT_FALSE(parse("fn main() -> int { elif = 1; return 0; }").Ok);
  EXPECT_FALSE(parse("fn main() -> int { elif True { } return 0; }").Ok);
}

// `_ = e;` and `let _ = e;` discard one value (docs/grammar.md, discardStmt).
TEST(ControlFlow, DiscardStatement) {
  EXPECT_TRUE(parse("fn g() -> int { return 1; } "
                    "fn main() -> int { _ = g(); return 0; }")
                  .Ok);
  EXPECT_TRUE(parse("fn g() -> int { return 1; } "
                    "fn main() -> int { let _ = g(); return 0; }")
                  .Ok);
  // Any expression is discardable, not only a call.
  EXPECT_TRUE(parse("fn main() -> int { _ = 1 + 2; return 0; }").Ok);
  // A lone `_` that is neither a discard (`_ =`) nor a destructuring (`_,`)
  // is still an error.
  EXPECT_FALSE(parse("fn main() -> int { _; return 0; }").Ok);
  EXPECT_FALSE(parse("fn main() -> int { let _; return 0; }").Ok);
}

// A malformed discard is one error, at the token that is wrong, and one
// that names the discard where the statement could have been one.  The
// destructurings beside it keep their errors.
TEST(ControlFlow, MalformedDiscardIsOneError) {
  const char *const cases[][2] = {
      {"_ = a, b;", "2:8: error: unexpected ','; expected ';' after the "
                    "discard"},
      {"_ = = x;", "2:7: error: unexpected '='; expected an expression"},
      {"_ =;", "2:6: error: unexpected ';'; expected an expression"},
      {"_ = x = y;", "2:9: error: unexpected '='; expected ';' after the "
                     "discard"},
      {"_ = _;", "2:7: error: unexpected '_'; expected an expression"},
      {"(_) = x;", "2:4: error: unexpected '_'; expected an expression"},
      {"_ = x\n  return 0;", "3:3: error: unexpected 'return'; expected ';' "
                             "after the discard"},
      {"_: int = 1;", "2:4: error: unexpected ':'; expected '=' (a discard, "
                      "'_ = f();') or ',' (a destructuring, '_, b = t;')"},
      {"_ += 1;", "2:5: error: unexpected '+='; expected '=' (a discard"},
      {"_ == x;", "2:5: error: unexpected '=='; expected '=' (a discard"},
      {"_.f = 1;", "2:4: error: unexpected '.'; expected '=' (a discard"},
      {"_;", "2:4: error: unexpected ';'; expected '=' (a discard"},
      {"let _;", "2:8: error: unexpected ';'; expected '=' after 'let _' (a "
                 "discard, 'let _ = f();')"},
      {"let _: int = 1;", "2:8: error: unexpected ':'; expected '=' after "
                          "'let _'"},
      {"let _ = ;", "2:11: error: unexpected ';'; expected an expression"},
      {"let _, b = (1, 2);", "2:8: error: 'let' declares one variable; "
                             "destructuring with 'let' is not supported yet"},
      {"_, b = 1, 2;", "2:11: error: unexpected ','; expected ';' after the "
                       "destructuring statement"},
  };
  for (const auto &c : cases) {
    auto r = parseWithDiags(std::string("fn main() -> int {\n  ") + c[0] +
                            "\n  return 0;\n}\n");
    EXPECT_FALSE(r.Ok) << c[0];
    if (testFrontend() != "recursive-descent")
      continue; // the wording of a syntax error is the frontend's
    EXPECT_EQ(r.Diags.size(), 1u) << c[0] << "\n" << r.Text;
    EXPECT_NE(r.Text.find(c[1]), std::string::npos) << c[0] << "\n" << r.Text;
  }
}
