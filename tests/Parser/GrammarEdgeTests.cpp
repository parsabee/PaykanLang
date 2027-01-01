// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Grammar corners where frontends have disagreed with docs/grammar.md (see
// its section 10).  These run on every frontend, out-of-tree ones included
// (paykan_add_frontend_tests, docs/writing-a-frontend-plugin.md).

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;
using namespace paykan::ast;

// -- Leading commas are syntax errors

TEST(GrammarEdge, LeadingCommaInArgumentListRejected) {
  EXPECT_FALSE(parse("fn main() -> int { f(, 1); return 0; }").Ok);
  EXPECT_FALSE(parse("fn main() -> int { f(,); return 0; }").Ok);
  EXPECT_FALSE(parse("fn main() -> int { x.m(, 1); return 0; }").Ok);
  EXPECT_TRUE(parse("fn main() -> int { f(1, 2); f(); return 0; }").Ok);
}

TEST(GrammarEdge, LeadingCommaInArrayLiteralRejected) {
  EXPECT_FALSE(parse("fn main() -> int { x: [int; 2] = [, 1]; return 0; }").Ok);
  EXPECT_FALSE(
      parse("fn main() -> int { x: [int; 2] = [, 1; 2]; return 0; }").Ok);
  EXPECT_TRUE(parse("fn main() -> int { x: [int; 2] = [1, 2]; y = [1; 2]; "
                    "z = []; return 0; }")
                  .Ok);
}

TEST(GrammarEdge, LeadingCommaInParamListRejected) {
  EXPECT_FALSE(parse("fn f(, a: int) {} fn main() -> int { return 0; }").Ok);
  EXPECT_TRUE(
      parse("fn f(a: int, b: Str) {} fn g() {} fn main() -> int { return 0; }")
          .Ok);
}

TEST(GrammarEdge, RepeatedCommaInEnumRejected) {
  EXPECT_FALSE(parse("enum E { a,, b } fn main() -> int { return 0; }").Ok);
  EXPECT_FALSE(parse("enum E { a, , } fn main() -> int { return 0; }").Ok);
  EXPECT_FALSE(parse("enum E { , a } fn main() -> int { return 0; }").Ok);
  // Exactly one trailing comma stays permitted.
  EXPECT_TRUE(parse("enum E { a, b, } fn main() -> int { return 0; }").Ok);
  EXPECT_TRUE(parse("enum E { a } fn main() -> int { return 0; }").Ok);
}

// -- A '<' opens a generic call only when `< types > (` fits

TEST(GrammarEdge, ComparisonOfCallResultIsNotAGenericCall) {
  // `f(a < b, c) > (d)`: the ')' closes the call's own parenthesis, so the
  // '<' cannot open a type argument list.
  auto [ok, driver] =
      parse("fn main() -> int { x: bool = f(a < b, c) > (d); return 0; }");
  ASSERT_TRUE(ok);
  auto *body = driver->getRoot()->getFuncDecls()[0]->getBody();
  auto *decl = cast<DeclStmt>(body->getStatements()[0]);
  auto *init = cast<VarDecl>(decl->getDecl())->getInitExpr();
  auto *gt = dyn_cast<BinaryExpr>(init);
  ASSERT_NE(gt, nullptr);
  EXPECT_EQ(gt->getOpcode(), BinaryOpcode::Gt);
  auto *call = dyn_cast<CallExpr>(gt->getLHS());
  ASSERT_NE(call, nullptr);
  EXPECT_EQ(call->getCalleeName(), "f");
  EXPECT_FALSE(call->hasTypeArgs());
  ASSERT_EQ(call->getNumArguments(), 2u);
  auto *lt = dyn_cast<BinaryExpr>(call->getArguments()[0]);
  ASSERT_NE(lt, nullptr);
  EXPECT_EQ(lt->getOpcode(), BinaryOpcode::Lt);
}

TEST(GrammarEdge, GenericCallInsideArgumentListStillParses) {
  // `f(a < b, c > (d))` has exactly the shape of a generic call a<b, c>(d).
  auto [ok, driver] =
      parse("fn main() -> int { x = f(a < b, c > (d)); return 0; }");
  ASSERT_TRUE(ok);
  auto *body = driver->getRoot()->getFuncDecls()[0]->getBody();
  auto *assign = cast<AssignStmt>(body->getStatements()[0]);
  auto *f = cast<CallExpr>(assign->getValue());
  ASSERT_EQ(f->getNumArguments(), 1u);
  auto *a = dyn_cast<CallExpr>(f->getArguments()[0]);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->getCalleeName(), "a");
  EXPECT_EQ(a->getTypeArgs().size(), 2u);
}

// A type argument may be a result (`f<int ! E>(x)`, `Box<! A>(...)`,
// docs/language/20-errors.md), so `g(a < b, !c > (d))` has the shape of the
// generic call a<b, ! c>(d), with `! c` a result without a value: it is one
// (Sema rejects `c`, no error type).  `!` is no expression operator: a
// `bool` is negated with `not`.
TEST(GrammarEdge, ABangInAnArgumentListIsAResultTypeArgument) {
  auto [ok, driver] =
      parse("fn main() -> int { x = g(a < b, !c > (d)); return 0; }");
  ASSERT_TRUE(ok);
  auto *body = driver->getRoot()->getFuncDecls()[0]->getBody();
  auto *g =
      cast<CallExpr>(cast<AssignStmt>(body->getStatements()[0])->getValue());
  ASSERT_EQ(g->getNumArguments(), 1u);
  auto *a = dyn_cast<CallExpr>(g->getArguments()[0]);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->getCalleeName(), "a");
  ASSERT_EQ(a->getTypeArgs().size(), 2u);
  EXPECT_TRUE(isa<FallibleType>(a->getTypeArgs()[1]));
  EXPECT_EQ(typeName(a->getTypeArgs()[1]), "! c");
  // `|` separates a set's members only after a type's `!`: these stay
  // comparisons.
  auto [ok2, driver2] =
      parse("fn main() -> int { x = g(a < b | c, d > (e)); return 0; }");
  ASSERT_TRUE(ok2);
  auto *body2 = driver2->getRoot()->getFuncDecls()[0]->getBody();
  auto *g2 =
      cast<CallExpr>(cast<AssignStmt>(body2->getStatements()[0])->getValue());
  ASSERT_EQ(g2->getNumArguments(), 2u);
  auto *lt = dyn_cast<BinaryExpr>(g2->getArguments()[0]);
  ASSERT_NE(lt, nullptr);
  EXPECT_EQ(lt->getOpcode(), BinaryOpcode::Lt);
  EXPECT_TRUE(
      parse("fn main() -> int { x = g(a < b, not c or d > (e)); return 0; }")
          .Ok);
}

// A result without a value is a type argument in an expression only as the
// last one (docs/grammar.md): before a `,` the `<` compares, so a `not c`
// there is an argument of its own, and a `!c` a syntax error.
TEST(GrammarEdge, AResultBeforeACommaIsNoTypeArgument) {
  for (const char *call :
       {"g(a < b, not c, d > (e))", "g(a < b, not c, not c > (e))",
        "o.m(a < b, not c, d > (e))"}) {
    auto [ok, driver] =
        parse(std::string("fn main() -> int { x = ") + call + "; return 0; }");
    ASSERT_TRUE(ok) << call;
    auto *body = driver->getRoot()->getFuncDecls()[0]->getBody();
    auto *value = cast<AssignStmt>(body->getStatements()[0])->getValue();
    const std::vector<Expr *> &args =
        isa<CallExpr>(value) ? cast<CallExpr>(value)->getArguments()
                             : cast<MethodCallExpr>(value)->getArguments();
    ASSERT_EQ(args.size(), 3u) << call;
    auto *lt = dyn_cast<BinaryExpr>(args[0]);
    ASSERT_NE(lt, nullptr) << call;
    EXPECT_EQ(lt->getOpcode(), BinaryOpcode::Lt) << call;
    auto *neg = dyn_cast<UnaryExpr>(args[1]);
    ASSERT_NE(neg, nullptr) << call;
    EXPECT_EQ(neg->getOpcode(), UnaryOpcode::Not) << call;
  }
  for (const char *call : {"g(a < b, !c, d > (e))", "o.m(a < b, !c, d > (e))",
                           "pair<! E, int>(1)"}) {
    EXPECT_FALSE(
        parse(std::string("fn main() -> int { x = ") + call + "; return 0; }")
            .Ok)
        << call;
  }
  // Last, it is the result `! E`.
  auto [ok, driver] =
      parse("fn main() -> int { x = pair<int, ! E>(1); return 0; }");
  ASSERT_TRUE(ok);
  auto *body = driver->getRoot()->getFuncDecls()[0]->getBody();
  auto *call =
      cast<CallExpr>(cast<AssignStmt>(body->getStatements()[0])->getValue());
  ASSERT_EQ(call->getTypeArgs().size(), 2u);
  EXPECT_EQ(typeName(call->getTypeArgs()[1]), "! E");
}

TEST(GrammarEdge, SubscriptComparisonIsNotAGenericCall) {
  EXPECT_TRUE(
      parse("fn main() -> int { x: bool = xs[a < b] > (d); return 0; }").Ok);
}

// `>>` is two `>` tokens written together (docs/design/bitwise.md), so a
// type argument list still closes with single `>` tokens, before any
// expression parser sees them; where the speculation for a generic call
// finds no `(` or `::` after its `>`, it rewinds, and the `>>` is a shift.
TEST(GrammarEdge, ShiftRightNextToGenerics) {
  auto [ok, driver] = parse("fn best<T is Cmp<T>>(x: T) -> T { return x; }\n"
                            "fn main() -> int {\n"
                            "  b: Box<Box<int>> = mk();\n"
                            "  c = id<Box<Box<int>>>(a);\n"
                            "  x: List<List<u8>> = l;\n"
                            "  o = Option<Box<int>>::Nothing;\n"
                            "  s = id<Box<u8>>(x) >> 2;\n"
                            "  t = f<a>>(b);\n"
                            "  u = a < b >> c;\n"
                            "  return 0;\n"
                            "}\n");
  ASSERT_TRUE(ok);
  FuncDecl *mainFn = nullptr;
  for (FuncDecl *f : driver->getRoot()->getFuncDecls())
    if (f->getName() == "main")
      mainFn = f;
  ASSERT_NE(mainFn, nullptr);
  const auto &stmts = mainFn->getBody()->getStatements();
  ASSERT_EQ(stmts.size(), 8u);
  auto valueOf = [&](size_t i) {
    return cast<AssignStmt>(stmts[i])->getValue();
  };
  auto *c = dyn_cast<CallExpr>(valueOf(1));
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->getTypeArgs().size(), 1u);
  EXPECT_TRUE(isa<EnumValueExpr>(valueOf(3)));
  // A generic call, then a shift.
  auto *s = dyn_cast<BinaryExpr>(valueOf(4));
  ASSERT_NE(s, nullptr);
  EXPECT_EQ(s->getOpcode(), BinaryOpcode::Shr);
  auto *call = dyn_cast<CallExpr>(s->getLHS());
  ASSERT_NE(call, nullptr);
  EXPECT_TRUE(call->hasTypeArgs());
  EXPECT_TRUE(isa<IntegerLiteral>(s->getRHS()));
  // `f < (a >> b)` and `a < (b >> c)`: comparisons Sema types.
  for (size_t i : {5u, 6u}) {
    auto *lt = dyn_cast<BinaryExpr>(valueOf(i));
    ASSERT_NE(lt, nullptr) << i;
    EXPECT_EQ(lt->getOpcode(), BinaryOpcode::Lt) << i;
    EXPECT_TRUE(isa<Identifier>(lt->getLHS())) << i;
    auto *shr = dyn_cast<BinaryExpr>(lt->getRHS());
    ASSERT_NE(shr, nullptr) << i;
    EXPECT_EQ(shr->getOpcode(), BinaryOpcode::Shr) << i;
  }
}

// A type argument list's `>` directly followed by `=` is lexed as `>=` (and
// `>=>` as `>=` and `>`): the list takes the `>`, and the `=` is the
// declaration's (or the `=>` the expression body's), with no space needed.
// A `>=` the speculation for a generic call meets stays a comparison.
TEST(GrammarEdge, AGreaterEqualAfterATypeArgumentListClosesIt) {
  auto [ok, driver] = parse("fn mk() -> Box<int>=> Box(1);\n"
                            "fn main() -> int {\n"
                            "  a: Box<Box<int>>= v;\n"
                            "  let b: Box<int>= w;\n"
                            "  c: Map<int, Box<u8>>= m;\n"
                            "  d = f(a < b, c >= e);\n"
                            "  return 0;\n"
                            "}\n");
  ASSERT_TRUE(ok);
  FuncDecl *mk = nullptr, *mainFn = nullptr;
  for (FuncDecl *f : driver->getRoot()->getFuncDecls())
    (f->getName() == "mk" ? mk : mainFn) = f;
  ASSERT_NE(mk, nullptr);
  ASSERT_NE(mainFn, nullptr);
  EXPECT_EQ(typeName(mk->getReturnType()), "Box<int>");
  ASSERT_NE(mk->getBody(), nullptr);
  ASSERT_EQ(mk->getBody()->getStatements().size(), 1u);
  EXPECT_TRUE(isa<ReturnStmt>(mk->getBody()->getStatements()[0]));
  const auto &stmts = mainFn->getBody()->getStatements();
  ASSERT_EQ(stmts.size(), 5u);
  const char *types[] = {"Box<Box<int>>", "Box<int>", "Map<int, Box<u8>>"};
  const char *values[] = {"v", "w", "m"};
  for (size_t i = 0; i < 3; ++i) {
    auto *stmt = dyn_cast<DeclStmt>(stmts[i]);
    ASSERT_NE(stmt, nullptr) << i;
    auto *decl = cast<VarDecl>(stmt->getDecl());
    EXPECT_EQ(typeName(decl->getType()), types[i]) << i;
    auto *init = dyn_cast<Identifier>(decl->getInitExpr());
    ASSERT_NE(init, nullptr) << i;
    EXPECT_EQ(init->getName(), values[i]) << i;
  }
  auto *call = dyn_cast<CallExpr>(cast<AssignStmt>(stmts[3])->getValue());
  ASSERT_NE(call, nullptr);
  ASSERT_EQ(call->getArguments().size(), 2u);
  auto *ge = dyn_cast<BinaryExpr>(call->getArguments()[1]);
  ASSERT_NE(ge, nullptr);
  EXPECT_EQ(ge->getOpcode(), BinaryOpcode::Ge);
}

// -- The nesting limit is the same on every frontend (#120)
//
// docs/grammar.md section 9: nesting deeper than 512 levels is rejected with
// `nesting too deep`.  Each construct is built exactly at the limit (accepted)
// and one level past it (rejected), counting the function body as a level.

namespace {

std::string repeat(const std::string &s, int n) {
  std::string out;
  out.reserve(s.size() * static_cast<size_t>(n));
  for (int i = 0; i < n; ++i)
    out += s;
  return out;
}

std::string inMain(const std::string &stmts) {
  return "import ::io; fn main() -> int { " + stmts + " return 0; }\n";
}

// Parse @p src with every frontend: true if every one accepts it; false if
// every one rejects it, first with `nesting too deep (more than @p limit
// levels)`.
bool parsesOnEveryFrontend(const std::string &src, const std::string &what,
                           unsigned limit = 512) {
  auto path = writeTempFile(src);
  int accepted = 0, rejected = 0;
  for (const std::string &fe : paykan::frontend::Registry::get().names()) {
    paykan::parser::ParserDriver drv(fe);
    std::ostringstream os;
    paykan::sema::DiagEngine diag(os);
    drv.setDiagEngine(&diag);
    if (drv.parseFile(path) == 0) {
      ++accepted;
      continue;
    }
    ++rejected;
    // The first error is the nesting error (recursive descent may report
    // follow-on errors after it).
    const std::string text = os.str();
    EXPECT_EQ(text.find("error: "),
              text.find("error: nesting too deep (more than " +
                        std::to_string(limit) + " levels)"))
        << fe << ", " << what << ":\n"
        << text.substr(0, 2000);
  }
  std::filesystem::remove(path);
  EXPECT_TRUE(accepted == 0 || rejected == 0)
      << "frontends disagree on " << what;
  return rejected == 0;
}

// The construct @p make(n) nests n levels inside the function body.
template <typename F> void expectLimit(const char *what, F make) {
  EXPECT_TRUE(parsesOnEveryFrontend(make(511), std::string(what) + " x511"));
  EXPECT_FALSE(parsesOnEveryFrontend(make(512), std::string(what) + " x512"));
}

} // namespace

TEST(GrammarEdge, NestingLimitIsTheSameOnEveryFrontend) {
  expectLimit("blocks",
              [](int n) { return inMain(repeat("{ ", n) + repeat("} ", n)); });
  expectLimit("if statements", [](int n) {
    return inMain(repeat("if a { ", n) + repeat("} ", n));
  });
  expectLimit("parentheses", [](int n) {
    return inMain("x = " + repeat("(", n) + "1" + repeat(")", n) + ";");
  });
  expectLimit("array literals", [](int n) {
    return inMain("x = " + repeat("[", n) + "1" + repeat("]", n) + ";");
  });
  expectLimit("calls", [](int n) {
    return inMain("x = " + repeat("f(", n) + "1" + repeat(")", n) + ";");
  });
  expectLimit("subscripts", [](int n) {
    return inMain("x = " + repeat("a[", n) + "1" + repeat("]", n) + ";");
  });
  expectLimit("prefix operators",
              [](int n) { return inMain("x = " + repeat("not ", n) + "a;"); });
  expectLimit("complements",
              [](int n) { return inMain("x = " + repeat("~", n) + "a;"); });
  // `try` is a prefix operator; a result is a level over its success and
  // over its members.
  expectLimit("try prefixes",
              [](int n) { return inMain("x = " + repeat("try ", n) + "a;"); });
  expectLimit("error set members", [](int n) {
    return inMain("x: int ! " + repeat("B<", n - 1) + "int" +
                  repeat(">", n - 1) + " = 1;");
  });
  expectLimit("results of type applications", [](int n) {
    return inMain("x: " + repeat("B<", n - 1) + "int" + repeat(">", n - 1) +
                  " ! A = 1;");
  });
  // A shift as a shift's operand is in parentheses, a level, as a
  // comparison of a comparison is (neither chains).
  expectLimit("shifts of shifts", [](int n) {
    return inMain("x = " + repeat("(", n) + "a" + repeat(" << b)", n) +
                  " << b;");
  });
  expectLimit("unary minus", [](int n) {
    return inMain("x = a - " + repeat("- ", n) + "a;");
  });
  expectLimit("conditionals", [](int n) {
    return inMain("x = " + repeat("if a then 1 else ", n) + "2;");
  });
  expectLimit("nested then-branches", [](int n) {
    return inMain("x = " + repeat("if a then ", n) + "1" +
                  repeat(" else 2", n) + ";");
  });
  expectLimit("type applications", [](int n) {
    return inMain("x: " + repeat("B<", n) + "int" + repeat(">", n) + " = 1;");
  });
  expectLimit("tuple types", [](int n) {
    return inMain("x: " + repeat("(int, ", n) + "int" + repeat(")", n) +
                  " = 1;");
  });
  // A lambda's body, a function's `=>` body, a function type's result and a
  // lambda's result type are a level each, as a block is (#16).
  expectLimit("lambda bodies", [](int n) {
    return inMain("f = " + repeat("fn() => ", n) + "0;");
  });
  expectLimit("expression bodies", [](int n) {
    return "fn f() => " + repeat("-", n) + "1;\n" + inMain("");
  });
  expectLimit("function-type results", [](int n) {
    return inMain("x: " + repeat("() -> ", n) + "int = f;");
  });
  expectLimit("lambda result types", [](int n) {
    return inMain("f = fn() -> " + repeat("() -> ", n - 1) + "int => g;");
  });
  // Each array type's brackets and each `?` are a level around the type
  // they wrap.
  expectLimit("slice types", [](int n) {
    return inMain("x: " + repeat("[", n) + "int" + repeat("]", n) + " = y;");
  });
  expectLimit("fixed-size array types", [](int n) {
    return inMain("x: " + repeat("[", n) + "int" + repeat("; 1]", n) + " = y;");
  });
  expectLimit("optional suffixes", [](int n) {
    return inMain("x: " + repeat("[", n / 2) + "int" + repeat("?]", n / 2) +
                  (n % 2 ? "?" : "") + " = y;");
  });
  expectLimit("arrays of a type application", [](int n) {
    return inMain("x: " + repeat("[", n - 1) + "B<int>" + repeat("]", n - 1) +
                  " = y;");
  });
  // An `elif` is the `if` of an else branch, a level of its own; its block
  // is one more.
  expectLimit("elif chains", [](int n) {
    return inMain("if a { }" + repeat(" elif a { }", n - 1));
  });
  // Mixed: a prefix operator and a parenthesis are a level each.
  expectLimit("mixed", [](int n) {
    std::string s = "x = " + repeat("-(", n / 2) + (n % 2 ? "-1" : "1") +
                    repeat(")", n / 2) + ";";
    return inMain(s);
  });
  // Empty brackets at the limit add no level.
  EXPECT_TRUE(parsesOnEveryFrontend(
      inMain(repeat("{ ", 511) + "f(); x = []; " + repeat("} ", 511)),
      "empty brackets at the limit"));
}

// -- The chain limit is the same on every frontend (#17)
//
// docs/grammar.md section 9: each binary operator and each postfix suffix is
// a link of a chain over the deeper of its operands, and a chain of more
// than 2048 links along any path down the AST is rejected with `nesting too
// deep (more than 2048 levels)`.  Each construct is built with exactly 2048
// links (accepted) and 2049 (rejected).

namespace {

// The chain @p make(n) is n links long.
template <typename F> void expectChainLimit(const char *what, F make) {
  EXPECT_TRUE(
      parsesOnEveryFrontend(make(2048), std::string(what) + " x2048", 2048));
  EXPECT_FALSE(
      parsesOnEveryFrontend(make(2049), std::string(what) + " x2049", 2048));
}

// @p n copies of @p term joined by @p op: n - 1 links.
std::string joined(const std::string &term, const std::string &op, int n) {
  std::string out = term;
  for (int i = 1; i < n; ++i)
    out += op + term;
  return out;
}

} // namespace

TEST(GrammarEdge, ChainLimitIsTheSameOnEveryFrontend) {
  expectChainLimit("+ chains", [](int n) {
    return inMain("x = " + joined("1", " + ", n + 1) + ";");
  });
  expectChainLimit("and chains", [](int n) {
    return inMain("x = " + joined("a", " and ", n + 1) + ";");
  });
  for (const char *op : {" & ", " | ", " ^ "})
    expectChainLimit(op, [op](int n) {
      return inMain("x = " + joined("a", op, n + 1) + ";");
    });
  expectChainLimit("method calls", [](int n) {
    return inMain("x = s" + repeat(".m()", n) + ";");
  });
  expectChainLimit(
      "fields", [](int n) { return inMain("x = s" + repeat(".f", n) + ";"); });
  expectChainLimit("tuple indexes", [](int n) {
    return inMain("x = t" + repeat(".0", n) + ";");
  });
  expectChainLimit("subscripts", [](int n) {
    return inMain("x = a" + repeat("[0]", n) + ";");
  });
  // `f()` is a call of `f`; `(f)()` one of the value `f` holds.
  expectChainLimit("calls of function values", [](int n) {
    return inMain("x = (f)" + repeat("()", n) + ";");
  });
  // A field assigned to is a link, and `+=` is one more over it.
  expectChainLimit("compound assignments", [](int n) {
    return inMain("s" + repeat(".f", n - 1) + " += 1;");
  });
  expectChainLimit(">>= assignments", [](int n) {
    return inMain("s" + repeat(".f", n - 1) + " >>= 1;");
  });
  // Links count along every path down the AST: through parentheses, the
  // operand of a higher precedence and the arguments of a call.
  expectChainLimit("parenthesised chains", [](int n) {
    return inMain("x = " + repeat("(", 64) + "1" +
                  repeat(repeat(" + 1", 32) + ")", 64) +
                  repeat(" + 1", n - 2048) + ";");
  });
  expectChainLimit("chains of higher precedence", [](int n) {
    return inMain("x = 1 + " + joined("1", " * ", 1025) +
                  repeat(" + 1", n - 1025) + ";");
  });
  expectChainLimit("chains in arguments", [](int n) {
    return inMain("x = f(fn() => a" + repeat(".b", n - 1) + ").c;");
  });
}

// Past the limit, the nested block is skipped whole: the nesting error is the
// only one, on every frontend (#132; recursive descent used to resume one
// '}' early and report the rest of the function at top level).
TEST(GrammarEdge, NestingTooDeepInBlocksIsTheOnlyError) {
  const std::string blocks = repeat("{ ", 600) + repeat("} ", 600);
  for (const std::string &src :
       {inMain(blocks),
        inMain(blocks + "x: int = 1; f(x);") + "fn g() -> int { return 1; }\n",
        inMain("a = True; " + repeat("if a { ", 600) + repeat("} ", 600)),
        inMain("a = True; " + repeat("while a { ", 600) + repeat("} ", 600)),
        "class C { fn m() -> int { " + blocks + " return 0; } }\n" +
            inMain("")}) {
    auto path = writeTempFile(src);
    for (const std::string &fe : paykan::frontend::Registry::get().names()) {
      paykan::parser::ParserDriver drv(fe);
      std::ostringstream os;
      paykan::sema::DiagEngine diag(os);
      drv.setDiagEngine(&diag);
      EXPECT_NE(drv.parseFile(path), 0) << fe;
      EXPECT_EQ(drv.getErrorCount(), 1u) << fe << ":\n" << os.str();
      EXPECT_NE(os.str().find("error: nesting too deep (more than 512 "
                              "levels)"),
                std::string::npos)
          << fe << ":\n"
          << os.str();
    }
    std::filesystem::remove(path);
  }
}

TEST(GrammarEdge, PathologicalNestingIsRejectedNotCrashed) {
  // 100,000 levels used to overflow the stack in the passes after a parse
  // that kept its own stack on the heap (Sema, the AST printer), and lambda
  // bodies, function-type results and type suffixes in the parser or in
  // Sema (#16).
  for (const char *open : {"{ ", "(", "-", "if a then ", "fn() => "}) {
    std::string src = "import ::io; fn main() -> int { ";
    std::string o(open);
    if (o == "{ ")
      src += repeat(o, 100000) + repeat("} ", 100000);
    else
      src += "x = " + repeat(o, 100000) + "1;";
    EXPECT_FALSE(parsesOnEveryFrontend(src + " return 0; }", open));
  }
  // And 100,000 links of a chain, in Sema and the lowering (#17).
  for (const char *link : {" + 1", ".m()", ".0", "[0]"}) {
    EXPECT_FALSE(parsesOnEveryFrontend(
        inMain("x = a" + repeat(link, 100000) + ";"), link, 2048));
  }
  const std::pair<const char *, const char *> shapes[] = {
      {"() -> ", ""}, {"[", "]"}, {"[", "; 1]"}, {"[", "?]"}};
  for (const auto &[open, close] : shapes) {
    const std::string type =
        repeat(open, 100000) + "int" + repeat(close, 100000);
    EXPECT_FALSE(parsesOnEveryFrontend(
        "fn g(x: " + type + ") -> int { return 0; }\n" + inMain(""),
        std::string(open) + close));
  }
}

// -- Error locations agree where they cheaply can (#120)

namespace {

// The diagnostics every frontend prints for @p src, by frontend.
std::vector<std::string> diagnosticsOfEveryFrontend(const std::string &src) {
  auto path = writeTempFile(src);
  std::vector<std::string> out;
  for (const std::string &fe : paykan::frontend::Registry::get().names()) {
    paykan::parser::ParserDriver drv(fe);
    std::ostringstream os;
    paykan::sema::DiagEngine diag(os);
    diag.setSourceInfo("t.pkn", nullptr);
    drv.setDiagEngine(&diag);
    EXPECT_NE(drv.parseFile(path), 0) << fe;
    out.push_back(os.str());
  }
  std::filesystem::remove(path);
  return out;
}

} // namespace

TEST(GrammarEdge, CommonErrorsAreLocatedAlike) {
  for (const auto &d :
       diagnosticsOfEveryFrontend("fn main() -> int { x = t.00; return 0; }"))
    EXPECT_EQ(d.rfind("t.pkn:1:25: error: tuple index must not have leading "
                      "zeros: .00\n",
                      0),
              0u)
        << d;
  for (const auto &d : diagnosticsOfEveryFrontend(
           "class C { items: [Str cell; }\nfn main() -> int { return 0; }"))
    EXPECT_EQ(d.rfind("t.pkn:1:23: error: ", 0), 0u) << d;
  // A lexical error after a syntax error is reported after it, although the
  // recursive-descent parser lexes it first, while looking ahead for a
  // generic call: diagnostics come in source order.
  for (const auto &d : diagnosticsOfEveryFrontend(
           "fn main() -> int { x = f<int, @>(1) + ; return 0; }")) {
    EXPECT_NE(d.find("t.pkn:1:31: error: invalid character '@'"),
              std::string::npos)
        << d;
    size_t last = 0;
    for (size_t at = 0; (at = d.find("t.pkn:1:", at)) != std::string::npos;
         ++at) {
      size_t col = std::stoul(d.substr(at + 8));
      EXPECT_LE(last, col) << d;
      last = col;
    }
  }
}

// -- Recovery ends with the failed statement or member (#497)

namespace {

// The `line:col` of each error in @p src.
std::vector<std::string> errorPlaces(const std::string &src) {
  auto r = parseWithDiags(src);
  EXPECT_FALSE(r.Ok);
  std::vector<std::string> out;
  for (const auto &d : r.Diags)
    if (d.Level == paykan::sema::Diagnostic::Error)
      out.push_back(std::to_string(d.Loc.getLineStart()) + ":" +
                    std::to_string(d.Loc.getColumnStart()));
  return out;
}

using Places = std::vector<std::string>;

} // namespace

// After a failed statement, parsing resumes right after it: after its `;`,
// or after the `}` of a block it opened (and the `elif` and `else` blocks
// after that), never inside the next statement.  `( )` and `[ ]` nest like
// `{ }`, so the `;` of `[v; n]` ends nothing.  Each mistake is one error,
// and the next statement's own error is still reported.
TEST(GrammarEdge, RecoveryEndsWithTheFailedStatement) {
  const std::string peak = "class Peak { value: float; }\n"
                           "fn main() -> int {\n"
                           "  let m: mutex = Peak(1.0);\n"
                           "  lock m as p {\n"
                           "    let x = p.value;\n"
                           "  }\n";
  EXPECT_EQ(errorPlaces(peak + "  curve = [0.0; 4];\n  return 0;\n}\n"),
            Places{"4:15"});
  EXPECT_EQ(errorPlaces(peak + "  let y = 1 +;\n  return 0;\n}\n"),
            (Places{"4:15", "7:14"}));
  EXPECT_EQ(errorPlaces("fn main() -> int {\n"
                        "  let a: = [0; 4];\n"
                        "  return 0;\n"
                        "}\n"),
            Places{"2:10"});
  EXPECT_EQ(errorPlaces("fn f(x: int) -> int { return x; }\n"
                        "fn main() -> int {\n"
                        "  for i in 0.. {\n"
                        "    let x = 1;\n"
                        "  }\n"
                        "  xs = [0; 4];\n"
                        "  if 1 + { a = 1; } elif 2 { b = [2; 2]; } else { }\n"
                        "  f(1 +, fn() -> int { return 1; });\n"
                        "  f(1 +;\n"
                        "  let y = 2 *;\n"
                        "  match 1 { 1 { c = 1; } _ { } } +;\n"
                        "  return 0;\n"
                        "}\n"),
            (Places{"3:16", "7:10", "8:8", "9:8", "10:14", "11:34"}));
}

// So does a failed member, and a failed match arm: the next member's or
// arm's own error is reported.
TEST(GrammarEdge, RecoveryEndsWithTheFailedMember) {
  EXPECT_EQ(errorPlaces("class A {\n"
                        "  fn f(x: ) -> int { return 1; }\n"
                        "  n: ;\n"
                        "  fn g() -> int { return [2; 1][0]; }\n"
                        "  m: int = ;\n"
                        "}\n"
                        "enum E { X, Y, Z }\n"
                        "fn h(e: E) -> int {\n"
                        "  match e {\n"
                        "    X: { return 1; }\n"
                        "    Y { let q = 1 +; return 2; }\n"
                        "    Z { return 3; }\n"
                        "  }\n"
                        "  let w = 3 *;\n"
                        "  return 0;\n"
                        "}\n"
                        "fn main() -> int { return 0; }\n"),
            (Places{"2:11", "3:6", "5:10", "10:8", "11:20", "14:14"}));
}

// And a failed top-level item (#502): recovery stops after its `;` or the
// `}` of its body, as well as at the next declaration, so what follows is
// parsed, and a top-level `let` or an unknown word there is reported.
TEST(GrammarEdge, RecoveryEndsWithTheFailedItem) {
  EXPECT_EQ(errorPlaces("fn g(x: int ? ?) -> int { return 1; }\n"
                        "let limit = 10;\n"
                        "fn main() -> int { return 0; }\n"),
            (Places{"1:15", "2:1"}));
  EXPECT_EQ(errorPlaces("blah X = 3;\n"
                        "blah Y = 4;\n"
                        "fn main() -> int { return 0; }\n"),
            (Places{"1:1", "2:1"}));
  EXPECT_EQ(errorPlaces("fn f(x: ) -> int => g([1; 2]);\n"
                        "let a = 1;\n"
                        "fn h(x: ) => fn() -> int { return 1; };\n"
                        "let b = 1;\n"
                        "class A { n: int; }\n"
                        "}\n"
                        "import ::io\n"
                        "fn main() -> int { return 0; }\n"),
            (Places{"1:9", "2:1", "3:9", "4:1", "6:1", "8:1"}));
}

// -- Negative numbers are match patterns (#51)

// `-` and a number is one literal of the negated value, spanning both (the
// AST interchange format's `(int -1)`), with or without space between them;
// `-9223372036854775808` (or `-0x8000_0000_0000_0000`) is INT64_MIN, and a
// larger magnitude is out of range.  Anything else after a `-` is still not
// a pattern: the one error is at it, and asks for a number (it was
// `unexpected '-'; expected a type`).  Before #51 a negative number was that
// error too, though the AST interchange reader took `(int -1)` and Sema and
// the lowering ran it.
TEST(GrammarEdge, NegativeNumbersAreMatchPatterns) {
  auto [ok, driver] = parse("fn main() -> int {\n"
                            "  match 1 { -1 { } - 2 { } 3 { } _ { } }\n"
                            "  match 1.5 { -2.5 { } -0.0 { } _ { } }\n"
                            "  match 1 { -9223372036854775808 { } _ { } }\n"
                            "  match 1 { -0x80 { } -0x8000_0000_0000_0000 { } "
                            "_ { } }\n"
                            "  return 0;\n"
                            "}\n");
  ASSERT_TRUE(ok);
  std::string dump = dumpAST(*driver);
  for (const char *line :
       {"IntegerLiteral <2:13-2:15> -1\n", "IntegerLiteral <2:20-2:23> -2\n",
        "IntegerLiteral <2:28-2:29> 3\n",
        "FloatLiteral <3:15-3:19> -2.500000e+00\n",
        "FloatLiteral <3:24-3:28> -0.000000e+00\n",
        "IntegerLiteral <4:13-4:33> -9223372036854775808\n",
        "IntegerLiteral <5:13-5:18> -128\n",
        "IntegerLiteral <5:23-5:45> -9223372036854775808\n"})
    EXPECT_NE(dump.find(line), std::string::npos) << line << dump;
  EXPECT_EQ(dump.find("UnaryExpr"), std::string::npos) << dump;
  for (const char *arm : {"-9223372036854775809", "-0x8000_0000_0000_0001",
                          "- 0xFFFF_FFFF_FFFF_FFFF"}) {
    auto r = parseWithDiags(std::string("fn main() -> int {\n  match 1 { ") +
                            arm + " { } _ { } }\n  return 0;\n}\n");
    EXPECT_FALSE(r.Ok) << arm;
    ASSERT_FALSE(r.Diags.empty()) << arm;
    std::string magnitude = arm + 1;
    if (magnitude[0] == ' ')
      magnitude.erase(0, 1);
    EXPECT_EQ(r.Diags[0].Message, "integer is out of range: -" + magnitude)
        << arm;
    EXPECT_EQ(r.Diags[0].Loc.getColumnStart(), 13u) << arm;
  }
  struct Case {
    const char *Arm;
    const char *Found;
    unsigned Column;
  };
  for (const Case &c :
       {Case{"-True", "'True'", 14}, Case{"--1", "'-'", 14},
        Case{"-x", "identifier 'x'", 14}, Case{"-'a'", "character literal", 14},
        Case{"- 'a'", "character literal", 15},
        Case{"-\"s\"", "string literal", 14}, Case{"-None", "'None'", 14},
        Case{"-(1)", "'('", 14}, Case{"-", "'{'", 15}}) {
    auto r = parseWithDiags(std::string("fn main() -> int {\n  match 1 { ") +
                            c.Arm + " { } _ { } }\n  return 0;\n}\n");
    EXPECT_FALSE(r.Ok) << c.Arm;
    ASSERT_EQ(r.Diags.size(), 1u) << c.Arm << "\n" << r.Text;
    EXPECT_EQ(r.Diags[0].Message,
              std::string("unexpected ") + c.Found +
                  "; expected a number after '-' in a match pattern")
        << c.Arm;
    EXPECT_EQ(r.Diags[0].Loc.getColumnStart(), c.Column) << c.Arm;
  }
}

// Number literals in the forms of other languages are rejected (docs/grammar.md
// section 10), each with one error at the literal, never read as a number
// followed by an identifier.
TEST(GrammarEdge, NumberLiteralsOfOtherLanguagesAreRejected) {
  struct Case {
    const char *Literal;
    const char *Error;
  };
  const Case cases[] = {
      {"0X1F", "the prefix of a hexadecimal literal is '0x', in lower case: "
               "'0X1F'"},
      {"0x_FF", "a '_' in a number must stand between two digits: '0x_FF'"},
      {"1__0", "'_' separates digits only in hexadecimal and binary "
               "literals: '1__0'"},
      {"1_000", "'_' separates digits only in hexadecimal and binary "
                "literals: '1_000'"},
      {"1e1_0", "'_' separates digits only in hexadecimal and binary "
                "literals: '1e1_0'"},
      {"1_", "'_' separates digits only in hexadecimal and binary "
             "literals: '1_'"},
      {"1.5_", "'_' separates digits only in hexadecimal and binary "
               "literals: '1.5_'"},
      {"255u8", "there are no literal suffixes: '255u8' (a literal takes its "
                "type from the context, as in 'x: u8 = 255')"},
      {"0x1.5", "a hexadecimal literal has no fraction: '0x1.5'"},
  };
  for (const Case &c : cases) {
    auto r = parseWithDiags(std::string("fn main() -> int {\n  let x = ") +
                            c.Literal + ";\n  return 0;\n}\n");
    EXPECT_FALSE(r.Ok) << c.Literal;
    ASSERT_EQ(r.Diags.size(), 1u) << c.Literal << "\n" << r.Text;
    EXPECT_EQ(r.Diags[0].Message, c.Error) << c.Literal;
    EXPECT_EQ(r.Diags[0].Loc.getColumnStart(), 11u) << c.Literal;
  }
  EXPECT_FALSE(parse("fn main() -> int {\n  let t = (1, 2);\n"
                     "  let x = t.0x1;\n"
                     "  return 0;\n}\n")
                   .Ok);
}

// A literal above INT64_MAX parses wherever a literal does, on every
// frontend alike: the magnitude of INT64_MIN after a `-` too.  Sema checks
// it against its context's type (tests/Sema/SizedTypeTests.cpp,
// LiteralRangesAtTheLimits and Int64MinIsStillWrittenAsAnExpression).
TEST(GrammarEdge, WideLiteralsParseOnEveryFrontend) {
  for (const char *expr : {"-9223372036854775808", "5 - 9223372036854775808",
                           "9223372036854775808"}) {
    auto r = parseWithDiags(std::string("fn main() -> int {\n  let x = ") +
                            expr + ";\n  return 0;\n}\n");
    EXPECT_TRUE(r.Ok) << expr << "\n" << r.Text;
    EXPECT_TRUE(parse(std::string("fn main() -> int {\n  let x = ") + expr +
                      ";\n  return 0;\n}\n")
                    .Ok)
        << expr;
  }
}

// A `>>` or `>>=` with anything between its two tokens, a `>>>`, and a chain
// of shifts are rejected on every frontend (docs/grammar.md section 10),
// each with the error that says why.
TEST(GrammarEdge, ShiftFormsOfOtherLanguagesAreRejected) {
  struct Case {
    const char *Statement;
    const char *Error;
  };
  const Case cases[] = {
      {"x = a > > b;", "unexpected '>'; expected an expression ('>>' is "
                       "written without a space)"},
      {"x = a >\n  > b;", "unexpected '>'; expected an expression ('>>' is "
                          "written without a space)"},
      {"x > >= 1;", "unexpected '>='; expected an expression ('>>=' is "
                    "written without a space)"},
      {"x = a >>> b;", "unexpected '>'; expected an expression (there is no "
                       "'>>>': '>>' of an unsigned value shifts in zeros)"},
      {"x = a << b << c;", "unexpected '<<'; shift operators cannot be "
                           "chained; parenthesise the shift"},
  };
  for (const Case &c : cases) {
    const std::string src = std::string("fn main() -> int {\n  ") +
                            c.Statement + "\n  return 0;\n}\n";
    EXPECT_FALSE(parse(src).Ok) << c.Statement;
    for (const auto &d : diagnosticsOfEveryFrontend(src))
      EXPECT_NE(d.find(std::string("error: ") + c.Error), std::string::npos)
          << c.Statement << "\n"
          << d;
  }
}

// Error results (docs/grammar.md sections 5, 6 and 10): the forms another
// language's error sets use, or a generated grammar accepts by accident.
TEST(GrammarEdge, ErrorSetFormsOfOtherLanguagesAreRejected) {
  for (const char *type :
       {"int ! A || B", "int ! A |= B", "int ! A |", "int ! A ! B", "int ! E?",
        "int ! [E; 3]", "int ! [E]", "int !", "void ! E", "int ! shared E",
        "int ! (A, B)", "int ! void", "A | B", "! A | ", "int ! (A)"}) {
    EXPECT_FALSE(parse(std::string("fn f() -> ") + type + " { }").Ok) << type;
    EXPECT_FALSE(parse(std::string("fn f(x: ") + type + ") { }").Ok) << type;
  }
  for (const char *arm : {"_: NotFound { }", "e: _ ", "_: _ { }",
                          "e: shared _ { }", "view e: _ { }"})
    EXPECT_FALSE(parse(std::string("fn f() { match g() { ") + arm + " } }").Ok)
        << arm;
  // A `_` binding takes a mode, as a named type's arm does.
  for (const char *arm : {"e: view _ { }", "e: inout _ { }"})
    EXPECT_TRUE(parse(std::string("fn f() { match g() { ") + arm + " } }").Ok)
        << arm;
  // `raise` is a statement; its error is required.
  EXPECT_FALSE(parse("fn f() { raise; }").Ok);
  EXPECT_FALSE(parse("fn f() { x = raise e; }").Ok);
  EXPECT_FALSE(parse("fn f() { g = fn() -> ! E => raise e; }").Ok);
  // The forms that are written so parse.
  EXPECT_TRUE(parse("fn f(x: int ! A | B, y: ! A, z: (int ! A)?) -> int? ! "
                    "A { match g() { e: _ { } } }")
                  .Ok);
}
