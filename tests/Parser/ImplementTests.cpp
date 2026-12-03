// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: a block that adds methods or a trait to a type is spelled
// `implement`, `implement Dog { ... }`, `implement Named for Dog { ... }`
// (docs/grammar.md section 4).  `implement` is a word where a declaration
// starts only; it is an identifier everywhere else.  `impl` is no keyword:
// it is an ordinary identifier, and the old spelling, `impl X { ... }`, is
// an ordinary syntax error.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <algorithm>
#include <string>

using namespace paykan::test;
using namespace paykan;

namespace {

const char *const kMain = "\nfn main() -> int { return 0; }\n";

const char *const kTopLevel =
    "expected 'import', 'class', 'struct', 'enum', 'trait', 'implement', "
    "'fn', 'native' or 'errors' at top level";

} // namespace

// Every form of a block: inherent, of a trait, with `!`, bounded, without a
// body, with generic methods, and of another module's type.
TEST(Implement, EveryBlockForm) {
  auto [ok, driver] = parse(R"(
trait Named { view fn name() -> Str; }
trait Tag;
class Dog { n: int; }
class Box<T> { v: T; }
struct P { x: int; }
implement Dog {
  fn __init__(n: int) { self.n = n; }
  static fn make() -> Dog { return Dog(1); }
}
implement Named for Dog { view fn name() -> Str => "dog"; }
implement !Sendable for Dog;
implement Cloneable for Box<T is Cloneable>;
implement Tag for P;
implement Box<T> {
  view fn map<U>(f: (view T) -> U) -> U { return f(self.v); }
  static fn of<U>(u: U) -> Box<U> { return Box<U>(u); }
}
implement Box<T is Hashable> { view fn h() -> int { return self.v.hash(); } }
implement lib::Point { fn f() {} }
)" + std::string(kMain));
  ASSERT_TRUE(ok);
  const auto &impls = driver->getRoot()->getImplDecls();
  ASSERT_EQ(impls.size(), 8u);
  EXPECT_EQ(impls[0]->getTypeName(), "Dog");
  EXPECT_EQ(impls[0]->getTrait(), nullptr);
  EXPECT_EQ(impls[0]->getMethods().size(), 2u);
  ASSERT_NE(impls[1]->getTrait(), nullptr);
  EXPECT_EQ(ast::typeName(impls[1]->getTrait()), "Named");
  EXPECT_FALSE(impls[1]->isNegative());
  EXPECT_TRUE(impls[2]->isNegative());
  EXPECT_EQ(ast::typeName(impls[2]->getTrait()), "Sendable");
  EXPECT_TRUE(impls[2]->getMethods().empty());
  EXPECT_EQ(impls[3]->getTypeName(), "Box");
  ASSERT_EQ(impls[3]->getTypeParamBounds().size(), 1u);
  EXPECT_EQ(ast::typeName(impls[3]->getTypeParamBounds()[0].at(0)),
            "Cloneable");
  EXPECT_TRUE(impls[3]->getMethods().empty());
  EXPECT_EQ(impls[4]->getTypeName(), "P");
  ASSERT_EQ(impls[5]->getMethods().size(), 2u);
  EXPECT_EQ(impls[5]->getMethods()[0]->getTypeParams().size(), 1u);
  EXPECT_EQ(impls[5]->getMethods()[1]->getTypeParams().size(), 1u);
  ASSERT_EQ(impls[6]->getTypeParamBounds().size(), 1u);
  EXPECT_EQ(impls[7]->getTypeName(), "lib::Point");
  // A block's span starts at `implement`.
  EXPECT_EQ(impls[1]->getLocation().getColumnStart(), 1u);
  EXPECT_EQ(impls[1]->getLocation().getColumnEnd(), 60u);
  EXPECT_EQ(impls[2]->getLocation().getColumnEnd(), 29u);
}

// `implement` is an identifier everywhere a declaration does not start, and
// so is `impl`: a function, a parameter, a local, a field, a method, a
// module alias, a type parameter and a class's name, which a block then
// names.
TEST(Implement, ImplementAndImplAreIdentifiersElsewhere) {
  auto [ok, driver] = parse(R"(
import ::io as implement;
import ::math as impl;
class Holder { implement: int; impl: int; }
implement Holder {
  view fn implement() -> int => self.implement;
  view fn impl() -> int => self.impl;
}
class implement { n: int; }
class impl { n: int; }
implement implement { fn get() -> int => self.n; }
implement impl { fn get() -> int => self.n; }
fn id<implement, impl>(a: implement, b: impl) -> implement { return a; }
fn implement(implement: int, impl: int) -> int {
  let implement2 = implement + impl;
  return implement2;
}
fn impl(impl: int) -> int { return impl; }
fn main() -> int {
  implement = 1;
  impl = 2;
  let h = Holder(implement, impl);
  return h.implement() + h.impl() + implement(implement, impl) + impl(impl);
}
)");
  ASSERT_TRUE(ok);
  const ast::TranslationUnit *tu = driver->getRoot();
  const auto &classes = tu->getClassDecls();
  ASSERT_EQ(classes.size(), 3u);
  EXPECT_EQ(classes[1]->getName(), "implement");
  EXPECT_EQ(classes[2]->getName(), "impl");
  const auto &impls = tu->getImplDecls();
  ASSERT_EQ(impls.size(), 3u);
  EXPECT_EQ(impls[1]->getTypeName(), "implement");
  EXPECT_EQ(impls[2]->getTypeName(), "impl");
  EXPECT_EQ(tu->getImports().size(), 2u);
}

// The old spelling, `impl` where a declaration starts, is an ordinary
// syntax error at `impl`, with no note, in every form of a block, and the
// declarations after it are read: the second error of each program is
// reported where it is.
TEST(Implement, TheOldSpellingIsAnOrdinarySyntaxError) {
  for (const char *decl : {
           "impl A { fn f() {} }",
           "impl A {\n  fn f() {}\n}",
           "impl Named for A { view fn name() -> Str => \"a\"; }",
           "impl Cloneable for A;",
           "impl !Sendable for A;",
           "impl Cloneable for Box<T is Cloneable>;",
           "impl Box<T> { view fn map<U>(u: U) -> U { return u; } }",
       }) {
    SCOPED_TRACE(decl);
    auto r = parseWithDiags(std::string("class A { n: int; }\n"
                                        "class Box<T> { v: T; }\n") +
                            decl + "\nclass C is ;\n" + kMain);
    EXPECT_FALSE(r.Ok);
    ASSERT_EQ(r.Diags.size(), 2u) << r.Text;
    EXPECT_EQ(r.Diags[0].Message,
              std::string("unexpected identifier 'impl'; ") + kTopLevel)
        << r.Text;
    EXPECT_EQ(r.Diags[0].Loc.getLineStart(), 3u) << r.Text;
    EXPECT_EQ(r.Diags[0].Loc.getColumnStart(), 1u) << r.Text;
    const std::string d = decl;
    const unsigned next =
        4u + static_cast<unsigned>(std::count(d.begin(), d.end(), '\n'));
    EXPECT_EQ(r.Diags[1].Loc.getLineStart(), next) << r.Text;
    EXPECT_EQ(r.Diags[1].Loc.getColumnStart(), 12u) << r.Text;
    EXPECT_EQ(r.Text.find("note:"), std::string::npos) << r.Text;
  }
}

// What may follow `implement`, and what may not: each is one error where it
// is written.  A parameter or a field named `implement` after a broken
// declaration starts no block: recovery reads on to the next declaration.
TEST(Implement, MalformedBlocksAreRejected) {
  struct Case {
    const char *Src;
    const char *Error;
    bool AtEnd = false; // the source ends there, with no `main`
  };
  for (const Case &c : {
           Case{"implement { fn f() {} }",
                "1:11: error: unexpected '{'; expected a type name after "
                "'implement'"},
           Case{"implement;", "1:10: error: unexpected ';'; expected a type "
                              "name after 'implement'"},
           Case{"implement !;",
                "1:12: error: unexpected ';'; expected a trait's name after "
                "'implement !' ('implement !Sendable for T;')"},
           Case{"implement !Sendable A;",
                "1:21: error: unexpected identifier 'A'; expected 'for' after "
                "the trait of 'implement !' ('implement !Sendable for T;')"},
           Case{"implement Named for { }",
                "1:21: error: unexpected '{'; expected a type name after "
                "'for'"},
           Case{"implement A",
                "unexpected end of file; expected '{' to open the 'implement' "
                "block",
                true},
           Case{"implement Named for A",
                "unexpected end of file; expected '{' to open the 'implement' "
                "block, or ';' for one that adds no methods",
                true},
           Case{"fn g(x: , implement: int) {}",
                "1:9: error: unexpected ','; expected a type"},
           Case{"class K { n: ; implement: int; }",
                "1:14: error: unexpected ';'; expected a type"},
       }) {
    SCOPED_TRACE(c.Src);
    auto r = parseWithDiags(std::string(c.Src) + (c.AtEnd ? "" : kMain));
    EXPECT_FALSE(r.Ok);
    EXPECT_EQ(r.Diags.size(), 1u) << r.Text;
    EXPECT_NE(r.Text.find(c.Error), std::string::npos) << r.Text;
    EXPECT_EQ(r.Text.find("note:"), std::string::npos) << r.Text;
  }
}
