// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: error results (docs/language/20-errors.md, docs/grammar.md
// sections 5 to 7): the result types `T ! E`, `T ! A | B` and `! E` and how
// they bind with suffixes, qualifiers, parentheses and function types; the
// `raise` statement, the `try` prefix operator, named sets (`type X = A |
// B;`) and the `e: _` arm; and every syntax error of the forms, each advice
// parsed.

#include "ASTPrinter.h"
#include "TestUtils.h"
#include <gtest/gtest.h>
#include <sstream>

using namespace paykan::test;
using namespace paykan::ast;

namespace {

// Parse and return the printed AST (empty string on parse failure).
std::string dumpAST(const std::string &src) {
  auto [ok, driver] = parse(src);
  if (!ok)
    return "";
  std::ostringstream os;
  ASTPrinter printer(os);
  printer.visit(driver->getRoot());
  return os.str();
}

bool has(const std::string &dump, const std::string &line) {
  return dump.find(line) != std::string::npos;
}

// The parameter types of the first function of @p src, which must parse.
std::vector<Type *> paramTypes(ParseResult &r) {
  std::vector<Type *> out;
  for (const Param &p : r.Driver->getRoot()->getFuncDecls()[0]->getParams())
    out.push_back(p.ParamType);
  return out;
}

// The first error of @p src: "line:col: message".
std::string firstError(const std::string &src) {
  auto r = parseWithDiags(src);
  EXPECT_FALSE(r.Ok) << src;
  if (r.Diags.empty())
    return "";
  const auto &d = r.Diags[0];
  return std::to_string(d.Loc.getLineStart()) + ":" +
         std::to_string(d.Loc.getColumnStart()) + ": " + d.Message;
}

// The text between the first two quotes after @p after in @p message.
std::string quoted(const std::string &message, const std::string &after) {
  size_t at = message.find(after);
  EXPECT_NE(at, std::string::npos) << message;
  if (at == std::string::npos)
    return "";
  size_t open = message.find('\'', at + after.size());
  size_t close = message.find('\'', open + 1);
  // The quoted text may hold quotes of its own ('fn() -> int { ... }'):
  // the one that ends it is followed by a space, a comma or the end.
  while (close != std::string::npos && close + 1 < message.size() &&
         message[close + 1] != ' ' && message[close + 1] != ',')
    close = message.find('\'', close + 1);
  return message.substr(open + 1, close - open - 1);
}

std::string fnWithResult(const std::string &type) {
  return "fn f() -> " + type + " { }\n";
}

std::string fnWithParam(const std::string &type) {
  return "fn f(x: " + type + ") { }\n";
}

} // namespace

// -- The types

TEST(ErrorResult, ResultTypeForms) {
  auto r = parse("fn f(a: int ! A, b: int ! A | B, c: ! E, "
                 "d: io::Err ! m::A | B<int>) { }\n");
  ASSERT_TRUE(r.Ok);
  auto ps = paramTypes(r);
  ASSERT_EQ(ps.size(), 4u);
  auto *a = dyn_cast<FallibleType>(ps[0]);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(typeName(a->getSuccessType()), "int");
  ASSERT_EQ(a->getNumErrors(), 1u);
  EXPECT_EQ(typeName(a->getErrorTypes()[0]), "A");
  // The location: the success type's first token to the last member.
  EXPECT_EQ(a->getLocation(), SourceLocation(1, 9, 1, 16));
  auto *b = dyn_cast<FallibleType>(ps[1]);
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->getNumErrors(), 2u);
  EXPECT_EQ(typeName(b), "int ! A | B");
  // `! E`: no value, the shared `void` its success; from its `!`.
  auto *c = dyn_cast<FallibleType>(ps[2]);
  ASSERT_NE(c, nullptr);
  auto *v = dyn_cast<BuiltinType>(c->getSuccessType());
  ASSERT_NE(v, nullptr);
  EXPECT_EQ(v->getTypeKind(), BuiltinType::Void);
  EXPECT_EQ(typeName(c), "! E");
  EXPECT_EQ(c->getLocation(), SourceLocation(1, 37, 1, 40));
  // Members are names: qualified, or with type arguments.
  auto *d = dyn_cast<FallibleType>(ps[3]);
  ASSERT_NE(d, nullptr);
  EXPECT_EQ(typeName(d), "io::Err ! m::A | B<int>");
  EXPECT_TRUE(isa<GenericType>(d->getErrorTypes()[1]));
}

TEST(ErrorResult, ResultsInEveryPlaceATypeIsWritten) {
  auto dump = dumpAST(R"(
type FileErrors = NotFound | Denied;
class C { r: int ! E; }
struct S { r: int ! E; }
enum V { A(r: int ! E), B }
trait T { view fn read() -> Str ! E; }
fn f(x: int ! E) -> int ! E {
  y: int ! E = x;
  for i: int ! E in 0..3 { }
  a, b: int ! E = (1, 2);
  g = fn(z: int ! E) -> ! E { };
  h: (int ! E) -> int ! E = k;
  b2 = Box<! E>(1);
  c = f<int ! E>(x);
  m = b.map<int ! E>(x);
  return 0;
}
)");
  ASSERT_FALSE(dump.empty());
  EXPECT_TRUE(has(dump, "TypeDecl <2:1-2:37> 'FileErrors' 2 types")) << dump;
  // The class's and the struct's fields, the variant's field, the trait's
  // result, the parameter and the result, the local, the loop's variable,
  // the destructuring target, the lambda's parameter and result, the
  // function type's parameter and result, and the type arguments.
  for (const char *line :
       {"FallibleType <7:21-7:28> 1 errors", "FallibleType <8:6-8:13> 1 errors",
        "FallibleType <13:12-13:15> 1 errors",
        "FallibleType <14:9-14:16> 1 errors",
        "FallibleType <15:13-15:20> 1 errors"})
    EXPECT_TRUE(has(dump, line)) << line << "\n" << dump;
}

// Suffixes bind tighter than `!`, which binds loosest: an optional or an
// array of results takes parentheses.
TEST(ErrorResult, SuffixesAndParentheses) {
  auto r = parse("fn f(a: int? ! A, b: (int ! A)?, c: (int ! A)[3], "
                 "d: int[] ! A, e: (int ! A) ! B, f: (int ! A)) { }\n");
  ASSERT_TRUE(r.Ok);
  auto ps = paramTypes(r);
  ASSERT_EQ(ps.size(), 6u);
  // `int? ! A`: a result whose value is optional.
  auto *a = dyn_cast<FallibleType>(ps[0]);
  ASSERT_NE(a, nullptr);
  EXPECT_TRUE(isa<OptionalType>(a->getSuccessType()));
  // `(int ! A)?`: an optional result.
  auto *b = dyn_cast<OptionalType>(ps[1]);
  ASSERT_NE(b, nullptr);
  EXPECT_TRUE(isa<FallibleType>(b->getInnerType()));
  EXPECT_EQ(typeName(b), "(int ! A)?");
  // `(int ! A)[3]`: an array of results.
  auto *c = dyn_cast<FixedArrayType>(ps[2]);
  ASSERT_NE(c, nullptr);
  EXPECT_TRUE(isa<FallibleType>(c->getElementType()));
  EXPECT_EQ(typeName(c), "(int ! A)[3]");
  auto *d = dyn_cast<FallibleType>(ps[3]);
  ASSERT_NE(d, nullptr);
  EXPECT_TRUE(isa<ArrayType>(d->getSuccessType()));
  // `(int ! A) ! B`: a result whose value is a result, never flattened.
  auto *e = dyn_cast<FallibleType>(ps[4]);
  ASSERT_NE(e, nullptr);
  auto *inner = dyn_cast<FallibleType>(e->getSuccessType());
  ASSERT_NE(inner, nullptr);
  EXPECT_EQ(typeName(inner->getErrorTypes()[0]), "A");
  EXPECT_EQ(typeName(e->getErrorTypes()[0]), "B");
  EXPECT_EQ(typeName(e), "(int ! A) ! B");
  // Redundant parentheses are allowed, and not kept.
  auto *f = dyn_cast<FallibleType>(ps[5]);
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(f->getLocation(), SourceLocation(1, 87, 1, 94));
  EXPECT_EQ(typeName(f), "int ! A");
  // A result in parentheses as a function's result.
  auto g = parse("fn g() -> (int ! A) { }\n");
  ASSERT_TRUE(g.Ok);
  EXPECT_EQ(typeName(g.Driver->getRoot()->getFuncDecls()[0]->getReturnType()),
            "int ! A");
}

// A function type's result takes the set; `->` stays right-associative.
TEST(ErrorResult, FunctionTypes) {
  auto r = parse("fn f(a: (int) -> int ! A, b: ((int) -> int) ! A, "
                 "c: (int ! A) -> int, d: (A) -> (B) -> C ! E, "
                 "e: () -> ! E, g: (int ! A, Str)) { }\n");
  ASSERT_TRUE(r.Ok);
  auto ps = paramTypes(r);
  ASSERT_EQ(ps.size(), 6u);
  // A function that may fail.
  auto *a = dyn_cast<FunctionType>(ps[0]);
  ASSERT_NE(a, nullptr);
  EXPECT_TRUE(isa<FallibleType>(a->getReturnType()));
  EXPECT_EQ(typeName(a), "(int) -> int ! A");
  // A fallible value whose success is a function.
  auto *b = dyn_cast<FallibleType>(ps[1]);
  ASSERT_NE(b, nullptr);
  EXPECT_TRUE(isa<FunctionType>(b->getSuccessType()));
  EXPECT_EQ(typeName(b), "((int) -> int) ! A");
  // A parenthesised list followed by `->`: the parameters.
  auto *c = dyn_cast<FunctionType>(ps[2]);
  ASSERT_NE(c, nullptr);
  ASSERT_EQ(c->getNumParams(), 1u);
  EXPECT_TRUE(isa<FallibleType>(c->getParamType(0)));
  EXPECT_EQ(typeName(c), "(int ! A) -> int");
  // `(A) -> ((B) -> (C ! E))`.
  auto *d = dyn_cast<FunctionType>(ps[3]);
  ASSERT_NE(d, nullptr);
  auto *dr = dyn_cast<FunctionType>(d->getReturnType());
  ASSERT_NE(dr, nullptr);
  EXPECT_TRUE(isa<FallibleType>(dr->getReturnType()));
  auto *e = dyn_cast<FunctionType>(ps[4]);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(typeName(e), "() -> ! E");
  auto *g = dyn_cast<TupleType>(ps[5]);
  ASSERT_NE(g, nullptr);
  EXPECT_TRUE(isa<FallibleType>(g->getElementType(0)));
  EXPECT_EQ(typeName(g), "(int ! A, Str)");
}

// A qualifier covers the plain type inside the `!`: the set describes the
// function's exit, not the value's storage.
TEST(ErrorResult, QualifiersCoverTheSuccess) {
  auto r = parse("fn f(a: mutable C ! A, b: shared mutable C ! A, "
                 "c: atomic int ! A) -> view T ! E { }\n");
  ASSERT_TRUE(r.Ok);
  auto ps = paramTypes(r);
  for (Type *t : ps) {
    auto *ft = dyn_cast<FallibleType>(t);
    ASSERT_NE(ft, nullptr) << typeName(t);
  }
  auto *a = cast<FallibleType>(ps[0]);
  auto *q = dyn_cast<QualifiedType>(a->getSuccessType());
  ASSERT_NE(q, nullptr);
  EXPECT_TRUE(q->getQualifier().Mutable);
  EXPECT_EQ(typeName(a), "mutable C ! A");
  EXPECT_EQ(typeName(ps[1]), "shared mutable C ! A");
  EXPECT_TRUE(isa<AtomicType>(cast<FallibleType>(ps[2])->getSuccessType()));
  // `-> view T ! E` parses (the mode is read before the type); Sema rejects
  // it.
  auto *fn = r.Driver->getRoot()->getFuncDecls()[0];
  EXPECT_EQ(fn->getResultMode(), ParamMode::View);
  EXPECT_TRUE(isa<FallibleType>(fn->getReturnType()));
}

TEST(ErrorResult, TypeArguments) {
  auto r = parse("fn main() -> int {\n"
                 "  b: Box<! A> = Box<! A>();\n"
                 "  c = f<int ! E>(x);\n"
                 "  d: cl::List<(Str) -> int ! E> = l;\n"
                 "  e: cl::List<int ! A | B> = l;\n"
                 "  return 0;\n"
                 "}\n");
  ASSERT_TRUE(r.Ok);
  const auto &stmts =
      r.Driver->getRoot()->getFuncDecls()[0]->getBody()->getStatements();
  auto *b = cast<VarDecl>(cast<DeclStmt>(stmts[0])->getDecl());
  EXPECT_EQ(typeName(b->getType()), "Box<! A>");
  auto *bc = dyn_cast<CallExpr>(b->getInitExpr());
  ASSERT_NE(bc, nullptr);
  ASSERT_EQ(bc->getTypeArgs().size(), 1u);
  EXPECT_TRUE(isa<FallibleType>(bc->getTypeArgs()[0]));
  auto *c = dyn_cast<CallExpr>(cast<AssignStmt>(stmts[1])->getValue());
  ASSERT_NE(c, nullptr);
  ASSERT_EQ(c->getTypeArgs().size(), 1u);
  EXPECT_EQ(typeName(c->getTypeArgs()[0]), "int ! E");
  auto *d = cast<VarDecl>(cast<DeclStmt>(stmts[2])->getDecl());
  EXPECT_EQ(typeName(d->getType()), "cl::List<(Str) -> int ! E>");
  auto *e = cast<VarDecl>(cast<DeclStmt>(stmts[3])->getDecl());
  EXPECT_EQ(typeName(e->getType()), "cl::List<int ! A | B>");
}

// What the --dump-ast tree shows of a result: its success first, then the
// members.
TEST(ErrorResult, DumpedTree) {
  auto dump = dumpAST("fn f() -> int ! A | B { }\n");
  ASSERT_FALSE(dump.empty());
  EXPECT_TRUE(has(dump, "  |-FallibleType <1:11-1:22> 2 errors\n"
                        "  | |-BuiltinType 'int'\n"
                        "  | |-ClassType <1:17-1:18> 'A'\n"
                        "  | `-ClassType <1:21-1:22> 'B'\n"))
      << dump;
}

// `(int)` keeps today's error: only a function type or a result is written
// in parentheses alone.
TEST(ErrorResult, OtherParenthesisedTypesStayErrors) {
  EXPECT_EQ(firstError(fnWithResult("(int)")),
            "1:15: unexpected ')'; expected ',' (a tuple type needs at least "
            "two element types; there are no parenthesised types)");
}

// -- The syntax errors of the types (docs/grammar.md section 9), and their
// advice, each parsed as the program would write it.

TEST(ErrorResult, SetSyntaxErrors) {
  struct Case {
    const char *Type;
    const char *Error;
  };
  for (const Case &c : {
           Case{"int !", "1:17: unexpected '{'; expected an error type after "
                         "'!'"},
           Case{"int ! A |", "1:21: unexpected '{'; expected an error type "
                             "after '|'"},
           Case{"int ! shared E", "1:17: an error set's member is the name of "
                                  "an error type, not 'shared E'"},
           Case{"int ! (A, B)", "1:17: an error set's member is the name of an "
                                "error type, not '(A, B)'"},
           Case{"int ! void", "1:17: an error set's member is the name of an "
                              "error type, not 'void'"},
           Case{"int ! A | mutable B", "1:21: an error set's member is the "
                                       "name of an error type, not 'mutable "
                                       "B'"},
           Case{"void ! E", "1:11: a result without a value is written '! E', "
                            "not 'void ! E'"},
       })
    EXPECT_EQ(firstError(fnWithResult(c.Type)), c.Error) << c.Type;
  // `x: shared ! E = e;`: a qualifier alone infers the whole type.
  EXPECT_EQ(firstError("fn f() { x: shared ! E = e; }\n"),
            "1:20: unexpected '!'; expected a type");
}

// Each advice, written as it says, parses.
TEST(ErrorResult, SetSyntaxErrorAdvice) {
  struct Case {
    const char *Type;
    const char *Error;
  };
  for (const Case &c : {
           Case{"int ! A || B",
                "1:19: an error set separates its types with '|': 'A | B'"},
           Case{"int ! A |= B",
                "1:19: an error set separates its types with '|': 'A | B'"},
           Case{"int ! A ! B", "1:19: a type has one error set: write 'int ! "
                               "A | B', or '(int ! A) ! B' for a result whose "
                               "value is a result"},
           Case{"int ! A | B ! C | D",
                "1:23: a type has one error set: write 'int ! A | B | C | "
                "D', or '(int ! A | B) ! C | D' for a result whose value is a "
                "result"},
           Case{"int ! E?", "1:18: an error set takes no suffix: write '(int "
                            "! E)?' for an optional result, or 'int? ! E' for "
                            "a result whose value is optional"},
           Case{"int ! E[3]", "1:18: an error set takes no suffix: write "
                              "'(int ! E)[3]' for an array of results"},
           Case{"int ! E[]", "1:18: an error set takes no suffix: write '(int "
                             "! E)[]' for an array of results"},
           Case{"int ! E[2][3]", "1:18: an error set takes no suffix: write "
                                 "'(int ! E)[2][3]' for an array of results"},
       }) {
    const std::string error = firstError(fnWithParam(c.Type));
    // The parameter's type starts at column 9, the result's at 11.
    const std::string asResult = firstError(fnWithResult(c.Type));
    EXPECT_EQ(asResult, c.Error) << c.Type;
    for (const char *after : {"write ", ", or "}) {
      if (asResult.find(after) == std::string::npos)
        continue;
      std::string fix = quoted(asResult, after);
      // A separator's advice is the set: written after the success.
      if (fix.find('!') == std::string::npos)
        fix.insert(0, "int ! ");
      EXPECT_TRUE(parse(fnWithParam(fix)).Ok) << c.Type << " -> " << fix;
    }
    EXPECT_FALSE(error.empty()) << c.Type;
  }
  // `! E?`: the success is not written, so only the optional result.
  EXPECT_EQ(firstError(fnWithResult("! E?")),
            "1:14: an error set takes no suffix: write '(! E)?' for an "
            "optional result");
  EXPECT_TRUE(parse(fnWithResult("(! E)?")).Ok);
}

// -- Statements and expressions

TEST(ErrorResult, RaiseStatements) {
  auto dump = dumpAST("fn f() -> ! E {\n"
                      "  raise E(\"bad\");\n"
                      "  if c { raise e; }\n"
                      "}\n");
  ASSERT_FALSE(dump.empty());
  EXPECT_TRUE(has(dump, "RaiseStmt <2:3-2:18>\n")) << dump;
  EXPECT_TRUE(has(dump, "`-CallExpr <2:9-2:17> 'E'")) << dump;
  EXPECT_TRUE(has(dump, "RaiseStmt <3:10-3:18>\n")) << dump;
  EXPECT_EQ(firstError("fn f() { raise; }\n"),
            "1:15: unexpected ';'; expected an expression after 'raise' (the "
            "error it leaves with)");
  EXPECT_EQ(firstError("fn f() { raise }\n"),
            "1:16: unexpected '}'; expected an expression after 'raise' (the "
            "error it leaves with)");
  EXPECT_EQ(firstError("fn f() { raise e }\n"),
            "1:18: unexpected '}'; expected ';' after the raise statement");
}

// `raise` is not an expression.
TEST(ErrorResult, RaiseIsAStatement) {
  const std::string error =
      firstError("fn f() -> ! E { x = g(raise E(1)); }\n");
  EXPECT_EQ(error, "1:23: 'raise' is a statement: write it on its own, 'raise "
                   "E(1);'");
  EXPECT_TRUE(parse("fn f() -> ! E { " + quoted(error, "own, ") + " }\n").Ok);
  EXPECT_EQ(firstError("fn f() { return raise; }\n"),
            "1:17: 'raise' is a statement");
  // A lambda with a result type and an expression body: the advice is the
  // lambda with a block, which parses.
  const std::string lambda =
      firstError("fn f() { g = fn(x: int) -> int ! ParseError => raise "
                 "ParseError(\"bad\"); }\n");
  EXPECT_EQ(lambda, "1:48: 'raise' is a statement: write the lambda with a "
                    "block, 'fn(x: int) -> int ! ParseError { raise "
                    "ParseError(\"bad\"); }'");
  EXPECT_TRUE(parse("fn f() { g = " + quoted(lambda, "block, ") + "; }\n").Ok);
  // Without a result type the lambda is kept, its body the raise: the
  // advice needs the type its context gives, which Sema knows.
  auto r = parse("fn f() { g = fn(x: int) => raise ParseError(\"bad\"); }\n");
  ASSERT_TRUE(r.Ok);
  auto *assign = cast<AssignStmt>(
      r.Driver->getRoot()->getFuncDecls()[0]->getBody()->getStatements()[0]);
  auto *l = dyn_cast<LambdaExpr>(assign->getValue());
  ASSERT_NE(l, nullptr);
  EXPECT_TRUE(l->hasInferredResult());
  EXPECT_EQ(l->getReturnType(), nullptr);
  ASSERT_EQ(l->getBody()->getStatements().size(), 1u);
  auto *raise = dyn_cast<RaiseStmt>(l->getBody()->getStatements()[0]);
  ASSERT_NE(raise, nullptr);
  EXPECT_EQ(raise->getLocation(), SourceLocation(1, 28, 1, 51));
  // A function or a method with an expression body: the advice is it with
  // a block, which parses; without a result type, no code.
  const std::string fn = firstError("fn f() -> ! E => raise E(1);\n");
  EXPECT_EQ(fn, "1:18: 'raise' is a statement: write the function with a "
                "block, 'fn f() -> ! E { raise E(1); }'");
  EXPECT_TRUE(parse(quoted(fn, "block, ") + "\n").Ok);
  const std::string method =
      firstError("impl K { static fn mk(n: int) -> int ! E => raise E(n); }\n");
  EXPECT_EQ(method, "1:45: 'raise' is a statement: write the method with a "
                    "block, 'static fn mk(n: int) -> int ! E { raise E(n); }'");
  EXPECT_TRUE(parse("impl K { " + quoted(method, "block, ") + " }\n").Ok);
  EXPECT_EQ(firstError("fn f() => raise E(1);\n"),
            "1:11: 'raise' is a statement: write the function with a block "
            "and its result type");
}

// `try` is a prefix operator at the level of `!`, `-`, `move` and `await`:
// it covers its operand's postfix suffixes and no further.
TEST(ErrorResult, TryReach) {
  auto r = parse("fn f() -> int ! E {\n"
                 "  a = try db.find(id).profile().name();\n"
                 "  b = try a() + b();\n"
                 "  c = try a() and b();\n"
                 "  d = try (a() + b());\n"
                 "  e = try await t;\n"
                 "  g = not try ok();\n"
                 "  h = -try n();\n"
                 "  try f();\n"
                 "  return try f();\n"
                 "}\n");
  ASSERT_TRUE(r.Ok);
  const auto &s =
      r.Driver->getRoot()->getFuncDecls()[0]->getBody()->getStatements();
  auto value = [&](size_t i) { return cast<AssignStmt>(s[i])->getValue(); };
  // The whole postfix chain, argument lists included.
  auto *a = dyn_cast<TryExpr>(value(0));
  ASSERT_NE(a, nullptr);
  EXPECT_TRUE(isa<MethodCallExpr>(a->getOperand()));
  EXPECT_EQ(a->getLocation(), SourceLocation(2, 7, 2, 39));
  // `(try a()) + b()` and `(try a()) && b()`.
  for (size_t i : {1u, 2u}) {
    auto *bin = dyn_cast<BinaryExpr>(value(i));
    ASSERT_NE(bin, nullptr) << i;
    EXPECT_TRUE(isa<TryExpr>(bin->getLHS())) << i;
    EXPECT_TRUE(isa<CallExpr>(bin->getRHS())) << i;
  }
  auto *d = dyn_cast<TryExpr>(value(3));
  ASSERT_NE(d, nullptr);
  EXPECT_TRUE(isa<BinaryExpr>(d->getOperand()));
  auto *e = dyn_cast<TryExpr>(value(4));
  ASSERT_NE(e, nullptr);
  auto *aw = dyn_cast<UnaryExpr>(e->getOperand());
  ASSERT_NE(aw, nullptr);
  EXPECT_EQ(aw->getOpcode(), UnaryOpcode::Await);
  for (size_t i : {5u, 6u}) {
    auto *u = dyn_cast<UnaryExpr>(value(i));
    ASSERT_NE(u, nullptr) << i;
    EXPECT_TRUE(isa<TryExpr>(u->getOperand())) << i;
  }
  auto *stmt = dyn_cast<ExprStmt>(s[7]);
  ASSERT_NE(stmt, nullptr);
  EXPECT_TRUE(isa<TryExpr>(stmt->getExpr()));
  auto *ret = dyn_cast<ReturnStmt>(s[8]);
  ASSERT_NE(ret, nullptr);
  EXPECT_TRUE(isa<TryExpr>(ret->getReturnValue()));
  auto dump = dumpAST("fn f() { try g(); }\n");
  EXPECT_TRUE(has(dump, "`-TryExpr <1:10-1:17>\n")) << dump;
  EXPECT_EQ(firstError("fn f() { x = try; }\n"),
            "1:17: unexpected ';'; expected an expression");
}

// `raise` and `try` are keywords, no longer identifiers.
TEST(ErrorResult, RaiseAndTryAreKeywords) {
  EXPECT_FALSE(parse("fn f() { try = 1; }\n").Ok);
  EXPECT_FALSE(parse("fn raise() { }\n").Ok);
  EXPECT_FALSE(parse("fn f(try: int) { }\n").Ok);
  EXPECT_FALSE(parse("class raise;\n").Ok);
  // `errors` is an ordinary name: the named sets are `type` declarations.
  EXPECT_TRUE(parse("fn f(errors: int) { errors = errors + 1; }\n").Ok);
  EXPECT_TRUE(parse("import samples::errors::m;\n").Ok);
  EXPECT_TRUE(parse("struct S { errors: int; }\nfn errors() { }\n").Ok);
}

// -- Named error sets: `type` declarations joined with `|`

TEST(ErrorResult, NamedSets) {
  auto r = parse("type FileErrors = NotFound | Denied;\n"
                 "type One = io::Closed;\n"
                 "type All = FileErrors | Parse<int> | io::Closed;\n");
  ASSERT_TRUE(r.Ok);
  const auto &sets = r.Driver->getRoot()->getTypeDecls();
  ASSERT_EQ(sets.size(), 3u);
  EXPECT_EQ(sets[0]->getName(), "FileErrors");
  EXPECT_EQ(sets[0]->getLocation(), SourceLocation(1, 1, 1, 37));
  ASSERT_EQ(sets[0]->getMembers().size(), 2u);
  EXPECT_TRUE(sets[0]->isErrorSet());
  EXPECT_EQ(typeName(sets[0]->getMembers()[1]), "Denied");
  // One member is a plain `type`, which names the error.
  ASSERT_EQ(sets[1]->getMembers().size(), 1u);
  EXPECT_FALSE(sets[1]->isErrorSet());
  EXPECT_EQ(typeName(sets[1]->getMembers()[0]), "io::Closed");
  ASSERT_EQ(sets[2]->getMembers().size(), 3u);
  EXPECT_TRUE(isa<GenericType>(sets[2]->getMembers()[1]));
  auto dump = dumpAST("type E = A | B;\n");
  EXPECT_TRUE(has(dump, "`-TypeDecl <1:1-1:16> 'E' 2 types\n"
                        "  |-ClassType <1:10-1:11> 'A'\n"
                        "  `-ClassType <1:14-1:15> 'B'\n"))
      << dump;
  EXPECT_EQ(firstError("type X = ;\n"),
            "1:10: unexpected ';'; expected a type");
  EXPECT_EQ(firstError("type X = A | ;\n"),
            "1:14: unexpected ';'; expected a type");
  EXPECT_EQ(firstError("type X = A || B;\n"),
            "1:12: a 'type' joins its members with '|': 'A | B'");
  EXPECT_EQ(firstError("type X = A |= B;\n"),
            "1:12: a 'type' joins its members with '|': 'A | B'");
  EXPECT_EQ(firstError("type X = A\nfn f() { }\n"),
            "2:1: unexpected 'fn'; expected ';' after the type declaration");
  // A function type's result would take the members after it.
  EXPECT_EQ(firstError("type X = (int) -> int | A;\n"),
            "1:10: a function type joined with '|' is written in "
            "parentheses: '((int) -> int) | A'");
  EXPECT_EQ(firstError("type X = A | (int) -> int;\n"),
            "1:14: a function type joined with '|' is written in "
            "parentheses: 'A | ((int) -> int)'");
  EXPECT_TRUE(parse("type X = ((int) -> int) | A;\n").Ok);
  EXPECT_TRUE(parse("type X = A | ((int) -> int);\n").Ok);
  // `errors X = ...;` is no declaration: `errors` is an ordinary name.
  EXPECT_EQ(firstError("errors X = A | B;\n"),
            "1:1: unexpected identifier 'errors'; expected 'import', 'class', "
            "'struct', 'enum', 'trait', 'impl', 'fn', 'native' or 'type' at "
            "top level");
  EXPECT_EQ(firstError("let x = 1;\n"),
            "1:1: unexpected 'let'; expected 'import', 'class', 'struct', "
            "'enum', 'trait', 'impl', 'fn', 'native' or 'type' at top level "
            "('let' only starts a local declaration: 'let x = 1;')");
  // Not inside a function.
  EXPECT_FALSE(parse("fn f() { type X = A | B; }\n").Ok);
}

// -- Match arms

TEST(ErrorResult, WildcardArmBinding) {
  auto r = parse("fn f() {\n"
                 "  match g() {\n"
                 "    v: int { }\n"
                 "    ! NotFound { }\n"
                 "    void { }\n"
                 "    e: _ { raise e; }\n"
                 "  }\n"
                 "}\n");
  ASSERT_TRUE(r.Ok);
  auto *m = cast<MatchStmt>(
      r.Driver->getRoot()->getFuncDecls()[0]->getBody()->getStatements()[0]);
  ASSERT_EQ(m->getArms().size(), 4u);
  // `void { }`: the success arm of a `! E`, a type arm.
  EXPECT_FALSE(m->getArms()[2]->isWildcard());
  auto *e = m->getArms()[3];
  EXPECT_TRUE(e->isWildcard());
  EXPECT_EQ(e->getBinding(), "e");
  EXPECT_EQ(e->getLocation(), SourceLocation(6, 5, 6, 22));
  auto dump = dumpAST("fn f() { match g() { e: _ { } } }\n");
  EXPECT_TRUE(has(dump, "MatchArm wildcard binding='e'\n")) << dump;
  // A `void` arm with a binding parses: Sema says it binds nothing.
  EXPECT_TRUE(parse("fn f() { match g() { v: void { } } }\n").Ok);
}

TEST(ErrorResult, ArmSyntaxErrors) {
  const std::string mode =
      firstError("fn f() { match g() { e: view _ { } } }\n");
  EXPECT_EQ(mode, "1:25: a '_' binding takes no mode: write 'e: _'");
  EXPECT_TRUE(
      parse("fn f() { match g() { " + quoted(mode, "write ") + " { } } }\n")
          .Ok);
  EXPECT_EQ(firstError("fn f() { match g() { e: inout _ { } } }\n"),
            "1:25: a '_' binding takes no mode: write 'e: _'");
  const std::string unbound =
      firstError("fn f() { match g() { _: NotFound { } } }\n");
  EXPECT_EQ(unbound, "1:22: an arm without a binding names its type alone: "
                     "write the arm as 'NotFound'");
  EXPECT_TRUE(
      parse("fn f() { match g() { " + quoted(unbound, "as ") + " { } } }\n")
          .Ok);
  EXPECT_EQ(firstError("fn f() { match g() { _: io::Closed { } } }\n"),
            "1:22: an arm without a binding names its type alone: write the "
            "arm as 'io::Closed'");
  // A marked one keeps its mark.
  const std::string marked =
      firstError("fn f() { match g() { ! _: NotFound { } } }\n");
  EXPECT_EQ(marked, "1:24: an arm without a binding names its type alone: "
                    "write the arm as '! NotFound'");
  EXPECT_TRUE(
      parse("fn f() { match g() { " + quoted(marked, "as ") + " { } } }\n").Ok);
}

// -- The error arm: `! e: E { }` (20-errors.md, "Matching a result")

TEST(ErrorResult, ErrorArmMark) {
  auto r = parse("fn f() {\n"
                 "  match g() {\n"
                 "    s: Status { }\n"
                 "    ! e: Status { }\n"
                 "    ! NotFound { }\n"
                 "    ! e: inout Missing { }\n"
                 "    ! e: view Missing { }\n"
                 "    !e: FileErrors { }\n"
                 "    _ { }\n"
                 "  }\n"
                 "}\n");
  ASSERT_TRUE(r.Ok);
  auto *m = cast<MatchStmt>(
      r.Driver->getRoot()->getFuncDecls()[0]->getBody()->getStatements()[0]);
  ASSERT_EQ(m->getArms().size(), 7u);
  const std::vector<MatchArm *> &arms = m->getArms();
  EXPECT_FALSE(arms[0]->hasErrorMark());
  for (size_t i = 1; i < 6; ++i)
    EXPECT_TRUE(arms[i]->hasErrorMark()) << i;
  EXPECT_FALSE(arms[6]->hasErrorMark());
  // The arm starts at its `!`.
  EXPECT_EQ(arms[1]->getLocation(), SourceLocation(4, 5, 4, 20));
  EXPECT_EQ(arms[1]->getBinding(), "e");
  EXPECT_FALSE(arms[2]->hasBinding());
  EXPECT_EQ(arms[3]->getMode(), ParamMode::Inout);
  EXPECT_EQ(arms[4]->getMode(), ParamMode::View);
  EXPECT_EQ(arms[5]->getBinding(), "e");
  auto dump = dumpAST("fn f() { match g() { v: int { } ! e: A { } } }\n");
  EXPECT_TRUE(has(dump, "MatchArm error binding='e'\n")) << dump;
  EXPECT_TRUE(has(dump, "MatchArm binding='v'\n")) << dump;
}

TEST(ErrorResult, ErrorArmSyntaxErrors) {
  // Each is reported once, and the arm is read as if unmarked: the
  // advice, applied, parses.
  struct Case {
    const char *Arm, *Error, *Fixed;
  };
  const Case cases[] = {
      {"! ! e: A { }", "1:24: an error arm takes one '!': drop the second '!'",
       "! e: A { }"},
      {"!!A { }", "1:23: an error arm takes one '!': drop the second '!'",
       "!A { }"},
      {"! _ { }",
       "1:22: '_' takes what the arms above leave, error or not: drop the "
       "'!'",
       "_ { }"},
      {"! e: _ { }",
       "1:22: 'e: _' takes what the arms above leave, error or not: drop the "
       "'!'",
       "e: _ { }"},
      {"! 3 { }",
       "1:22: '!' marks an arm that names an error type, not a literal "
       "pattern: drop the '!'",
       "3 { }"},
      {"! -1 { }",
       "1:22: '!' marks an arm that names an error type, not a literal "
       "pattern: drop the '!'",
       "-1 { }"},
      {"! None { }",
       "1:22: '!' marks an arm that names an error type, not a literal "
       "pattern: drop the '!'",
       "None { }"},
  };
  for (const Case &c : cases) {
    const std::string src =
        std::string("fn f() { match g() { ") + c.Arm + " } }\n";
    auto r = parseWithDiags(src);
    EXPECT_FALSE(r.Ok) << src;
    ASSERT_EQ(r.Diags.size(), 1u) << src;
    EXPECT_EQ(firstError(src), c.Error);
    EXPECT_TRUE(
        parse(std::string("fn f() { match g() { ") + c.Fixed + " } }\n").Ok)
        << c.Fixed;
  }
  // A `-` before a name is no literal: only the error the arm gets
  // without the `!` is reported.
  for (const char *arm : {"! - A { }", "! -A { }"}) {
    const std::string src =
        std::string("fn f() { match g() { ") + arm + " } }\n";
    auto r = parseWithDiags(src);
    EXPECT_FALSE(r.Ok) << src;
    ASSERT_EQ(r.Diags.size(), 1u) << src << "\n" << r.Text;
    EXPECT_EQ(r.Diags[0].Message,
              "unexpected identifier 'A'; expected a number after '-' in a "
              "match pattern")
        << src;
  }
}
