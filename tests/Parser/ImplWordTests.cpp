// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: a block that adds methods or a trait to a type is spelled
// `impl`, `impl Dog { ... }`, `impl Named for Dog { ... }` (docs/grammar.md
// section 4).  `impl` is a word where a declaration starts only; it is an
// identifier everywhere else.  `implement` is no word at all: it is an
// ordinary identifier, and `implement X { ... }` is an ordinary syntax
// error.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <algorithm>
#include <string>

using namespace paykan::test;
using namespace paykan;

namespace {

const char *const kMain = "\nfn main() -> int { return 0; }\n";

const char *const kTopLevel =
    "expected 'import', 'class', 'struct', 'enum', 'trait', 'impl', "
    "'fn', 'native', 'type' or 'errors' at top level";

} // namespace

// Every form of a block: inherent, of a trait, with `!`, bounded, without a
// body, with generic methods, and of another module's type.
TEST(ImplWord, EveryBlockForm) {
  auto [ok, driver] = parse(R"(
trait Named { view fn name() -> Str; }
trait Tag;
class Dog { n: int; }
class Box<T> { v: T; }
struct P { x: int; }
impl Dog {
  fn __init__(n: int) { self.n = n; }
  static fn make() -> Dog { return Dog(1); }
}
impl Named for Dog { view fn name() -> Str => "dog"; }
impl !Sendable for Dog;
impl Cloneable for Box<T is Cloneable>;
impl Tag for P;
impl Box<T> {
  view fn map<U>(f: (view T) -> U) -> U { return f(self.v); }
  static fn of<U>(u: U) -> Box<U> { return Box<U>(u); }
}
impl Box<T is Hashable> { view fn h() -> int { return self.v.hash(); } }
impl lib::Point { fn f() {} }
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
  // A block's span starts at `impl`.
  EXPECT_EQ(impls[1]->getLocation().getColumnStart(), 1u);
  EXPECT_EQ(impls[1]->getLocation().getColumnEnd(), 55u);
  EXPECT_EQ(impls[2]->getLocation().getColumnEnd(), 24u);
}

// `impl` is an identifier everywhere a declaration does not start, and so
// is `implement`: a function, a parameter, a local, a field, a method, a
// module alias, a type parameter and a class's name, which a block then
// names.
TEST(ImplWord, ImplAndImplementAreIdentifiersElsewhere) {
  auto [ok, driver] = parse(R"(
import ::io as implement;
import ::math as impl;
class Holder { implement: int; impl: int; }
impl Holder {
  view fn implement() -> int => self.implement;
  view fn impl() -> int => self.impl;
}
class implement { n: int; }
class impl { n: int; }
impl implement { fn get() -> int => self.n; }
impl impl { fn get() -> int => self.n; }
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

// `implement` where a declaration starts is an ordinary syntax error at
// `implement`, with no note, in every form of a block, and the
// declarations after it are read: the second error of each program is
// reported where it is.
TEST(ImplWord, ImplementIsAnOrdinarySyntaxError) {
  for (const char *decl : {
           "implement A { fn f() {} }",
           "implement A {\n  fn f() {}\n}",
           "implement Named for A { view fn name() -> Str => \"a\"; }",
           "implement Cloneable for A;",
           "implement !Sendable for A;",
           "implement Cloneable for Box<T is Cloneable>;",
           "implement Box<T> { view fn map<U>(u: U) -> U { return u; } }",
       }) {
    SCOPED_TRACE(decl);
    auto r = parseWithDiags(std::string("class A { n: int; }\n"
                                        "class Box<T> { v: T; }\n") +
                            decl + "\nclass C is ;\n" + kMain);
    EXPECT_FALSE(r.Ok);
    ASSERT_EQ(r.Diags.size(), 2u) << r.Text;
    EXPECT_EQ(r.Diags[0].Message,
              std::string("unexpected identifier 'implement'; ") + kTopLevel)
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

// What may follow `impl`, and what may not: each is one error where it is
// written.  A parameter or a field named `impl` after a broken declaration
// starts no block: recovery reads on to the next declaration.
TEST(ImplWord, MalformedBlocksAreRejected) {
  struct Case {
    const char *Src;
    const char *Error;
    bool AtEnd = false; // the source ends there, with no `main`
  };
  for (const Case &c : {
           Case{"impl { fn f() {} }",
                "1:6: error: unexpected '{'; expected a type name after "
                "'impl'"},
           Case{"impl;", "1:5: error: unexpected ';'; expected a type "
                         "name after 'impl'"},
           Case{"impl !;",
                "1:7: error: unexpected ';'; expected a trait's name after "
                "'impl !' ('impl !Sendable for T;')"},
           Case{"impl !Sendable A;",
                "1:16: error: unexpected identifier 'A'; expected 'for' after "
                "the trait of 'impl !' ('impl !Sendable for T;')"},
           Case{"impl Named for { }",
                "1:16: error: unexpected '{'; expected a type name after "
                "'for'"},
           Case{"impl A",
                "unexpected end of file; expected '{' to open the 'impl' "
                "block",
                true},
           Case{"impl Named for A",
                "unexpected end of file; expected '{' to open the 'impl' "
                "block, or ';' for one that adds no methods",
                true},
           Case{"fn g(x: , impl: int) {}",
                "1:9: error: unexpected ','; expected a type"},
           Case{"class K { n: ; impl: int; }",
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
