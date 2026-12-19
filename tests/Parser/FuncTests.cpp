// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: function declarations, calls, parameters

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

TEST(Func, FunctionWithParams) {
  auto [ok, _] = parse(R"(
    fn add(a: int, b: int) -> int {
      return a + b;
    }
    fn main() -> int { return add(1, 2); }
  )");
  EXPECT_TRUE(ok);
}

TEST(Func, VoidFunction) {
  auto [ok, _] = parse(R"(import ::io;
    fn greet() {
      io::println("hi");
    }
    fn main() -> int { greet(); return 0; }
  )");
  EXPECT_TRUE(ok);
}

// A parameter written without its type gives the function a type parameter
// of its own, after the written ones: `fn add(a, b) => a + b;` is
// `fn add<typeof(a), typeof(b)>(a: typeof(a), b: typeof(b)) => a + b;`, a name
// no program can write.  A repeated name adds one (Sema reports the repeat).
// So may a method's of an `impl` block and a `static fn`'s, which may be
// generic; a function that cannot have type parameters of its own refuses
// one, and says why.
TEST(Func, UntypedParameters) {
  auto [ok, driver] = parse(R"(fn add(a, b) => a + b;
fn pick<T is Showable>(a: T, b) -> T { return a; }
fn show(label: Str, v) { }
fn twice(x, x) => 1;
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  std::string d = dumpAST(*driver);
  for (const char *e :
       {"FuncDecl <1:1-1:23> 'add' <typeof(a), typeof(b)> "
        "inferred\n",
        "FuncDecl <2:1-2:51> 'pick' <T is Showable, typeof(b)> ->\n",
        "FuncDecl <3:1-3:27> 'show' <typeof(v)>\n",
        "FuncDecl <4:1-4:21> 'twice' <typeof(x)> inferred\n"})
    EXPECT_NE(d.find(e), std::string::npos) << e << "\n" << d;

  const auto &generic = driver->getRoot()->getGenericFuncDecls();
  ASSERT_EQ(generic.size(), 4u);
  // The parameter's type names the added type parameter, and a written
  // bound list gains an empty one for it.
  const paykan::ast::FuncDecl *add = generic[0];
  const auto *aTy = paykan::ast::dyn_cast<paykan::ast::ClassType>(
      add->getParams()[0].ParamType);
  ASSERT_NE(aTy, nullptr);
  EXPECT_EQ(aTy->getName(), "typeof(a)");
  EXPECT_TRUE(add->getTypeParamBounds().empty());
  const auto &bounds = generic[1]->getTypeParamBounds();
  ASSERT_EQ(bounds.size(), 2u);
  EXPECT_EQ(bounds[0].size(), 1u);
  EXPECT_TRUE(bounds[1].empty());

  struct Case {
    const char *Src;
    const char *Error;
  };
  const std::string needs = "parameter 'x' needs a type ('x: int'): ";
  const std::string lambda = needs + "a lambda cannot have type parameters "
                                     "of its own";
  const std::string classMethod = needs + "a class body's method cannot "
                                          "have type parameters of its own";
  const std::string forMethod = needs + "a method of an 'impl ... for' block "
                                        "cannot have type parameters of its "
                                        "own";
  const std::string init =
      needs + "'__init__' cannot have type parameters of its own";
  const std::string deinit =
      needs + "'__deinit__' cannot have type parameters of its own";
  const std::string requirement =
      needs + "a trait's method cannot have type parameters of its own";
  for (const Case &c :
       {Case{"fn main() -> int { f = fn(x) => x * 2; return 0; }\n",
             lambda.c_str()},
        Case{"class A {\n  v: int;\n  fn get(x) -> int => 1;\n}\n",
             classMethod.c_str()},
        Case{"trait T { fn f(x: int) -> int; }\nstruct S { v: int; }\n"
             "impl T for S {\n  fn f(x) -> int => 1;\n}\n",
             forMethod.c_str()},
        Case{"struct S { v: int; }\nimpl S {\n  fn __init__(x) { }\n}\n",
             init.c_str()},
        Case{"class C { v: int; }\nimpl C {\n  fn __deinit__(x) { }\n}\n",
             deinit.c_str()},
        Case{"trait T { fn f(x) -> int; }\n", requirement.c_str()},
        Case{"native fn f(x) -> int = \"f\";\n",
             "parameter 'x' needs a type ('x: int'): a native function's "
             "parameters have types"},
        Case{"fn f(x: view) => 1;\n", "expected a type"}}) {
    auto r = parseWithDiags(c.Src);
    EXPECT_FALSE(r.Ok) << c.Src;
    EXPECT_NE(r.Text.find(c.Error), std::string::npos) << c.Src << r.Text;
  }
}

// A method of an `impl` block and a `static fn` take an untyped parameter
// as a free function does (#481): it adds a type parameter of their own,
// after the written ones, in a generic type's block too.
TEST(Func, UntypedParametersOfImplMethods) {
  auto [ok, driver] = parse(R"(struct V { n: int; }
impl V {
  view fn scaled(k) -> int => self.n * int(k);
  static fn twice(x) => x + x;
  fn mix<T>(a: T, b) { }
}
class Box<T> { v: T; }
impl Box<T> {
  fn put(u) { }
}
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  std::vector<std::vector<std::string>> params;
  for (const auto *impl : driver->getRoot()->getImplDecls())
    for (const auto *m : impl->getMethods()) {
      params.emplace_back();
      for (const std::string *t : m->getTypeParams())
        params.back().push_back(*t);
    }
  EXPECT_EQ(
      params,
      (std::vector<std::vector<std::string>>{
          {"typeof(k)"}, {"typeof(x)"}, {"T", "typeof(b)"}, {"typeof(u)"}}));
}

// A parameter named `_` takes its argument and names nothing, in every kind
// of function and in a lambda, with a mode as any other; a signature may
// have several (Sema lets them through).  It needs its type: an untyped
// parameter's type is named after it, which `_` gives nothing to.  The body
// cannot name it, `_` being no expression.
TEST(Func, UnnamedParameters) {
  auto [ok, driver] = parse(R"(fn second(_: int, b: int) -> int { return b; }
fn lent(_: view Str, _: inout int) { }
class C {
  n: int;
  fn get(_: int) -> int => self.n;
}
native fn cabs(_: int) -> int = "llabs";
fn main() -> int { f = fn(_: int) => 1; return 0; }
)");
  ASSERT_TRUE(ok);
  const auto &fns = driver->getRoot()->getFuncDecls();
  ASSERT_GE(fns.size(), 2u);
  EXPECT_EQ(fns[0]->getParams()[0].getName(), "_");
  EXPECT_EQ(fns[0]->getParams()[1].getName(), "b");
  EXPECT_EQ(fns[1]->getParams()[0].getName(), "_");
  EXPECT_EQ(fns[1]->getParams()[0].Mode, paykan::ast::ParamMode::View);
  EXPECT_EQ(fns[1]->getParams()[1].getName(), "_");
  EXPECT_EQ(fns[1]->getParams()[1].Mode, paykan::ast::ParamMode::Inout);

  struct Case {
    const char *Src;
    const char *Error;
  };
  for (const Case &c :
       {Case{"fn f(_) => 1;\n",
             "1:6: error: parameter '_' needs a type ('_: int'): it names no "
             "value to take the type of"},
        Case{"fn f(a: int, _) => 1;\n", "1:14: error: parameter '_' needs a "
                                        "type"},
        Case{"fn f(_: int) -> int { return _; }\n",
             "1:30: error: unexpected '_'; expected an expression"},
        Case{"fn f(1: int) => 1;\n",
             "1:6: error: unexpected integer literal; expected a parameter "
             "name or '_'"}}) {
    auto r = parseWithDiags(c.Src);
    EXPECT_FALSE(r.Ok) << c.Src;
    EXPECT_NE(r.Text.find(c.Error), std::string::npos) << c.Src << r.Text;
  }
}

// `fn f(...) -> T => e;` is `fn f(...) -> T { return e; }`: the body is one
// `return` spanning `e`, and the declaration ends at its `;`.  Without the
// result type the declaration is marked for Sema to infer it.  A method
// takes the same form; a trait's signature has no body of either kind.
TEST(Func, ExpressionBodies) {
  auto [ok, driver] = parse(R"(fn double(x: int) => x * 2;
fn half(x: int) -> int => x / 2;
class C {
  n: int;
  fn get() -> int => self.n;
}
fn main() -> int { return double(1); }
)");
  ASSERT_TRUE(ok);
  std::string d = dumpAST(*driver);
  for (const char *e :
       {"FuncDecl <1:1-1:28> 'double' inferred\n| `-CompoundStmt <1:22-1:27>\n"
        "|   `-ReturnStmt <1:22-1:27>\n"
        "|     `-BinaryExpr <1:22-1:27> '*'\n",
        "FuncDecl <2:1-2:33> 'half' ->\n| |-BuiltinType 'int'\n"
        "| `-CompoundStmt <2:27-2:32>\n"
        "|   `-ReturnStmt <2:27-2:32>\n",
        "FuncDecl <5:3-5:29> 'get' ->"})
    EXPECT_NE(d.find(e), std::string::npos) << e << "\n" << d;

  struct Case {
    const char *Src;
    const char *Error;
  };
  for (const Case &c :
       {Case{"fn f(x: int) => x\nfn main() -> int { return 0; }\n",
             "expected ';' after the function's expression"},
        Case{"fn f(x: int) x;\nfn main() -> int { return 0; }\n",
             "expected '{' or '=>' to start the function's body"},
        Case{"trait T { fn f() -> int => 1; }\n",
             "a trait method has no body: end its signature with ';'"},
        Case{"trait T { fn f() -> int = 1; }\n",
             "a trait method has no body: end its signature with ';'"},
        // `=` is a native function's: an expression body is `=>`.
        Case{"fn double(x: int) = x * 2;\nfn main() -> int { return 0; }\n",
             "an expression body starts with '=>', not '=': 'fn double(...) "
             "=> ...;'"}}) {
    auto r = parseWithDiags(c.Src);
    EXPECT_FALSE(r.Ok) << c.Src;
    EXPECT_NE(r.Text.find(c.Error), std::string::npos) << c.Src << r.Text;
  }
}
