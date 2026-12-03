// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: a class names its superclass with `extends`, `class Dog
// extends Animal is Named { ... }` (docs/grammar.md section 4).  `extends`
// is a word of a class's header only, between its name and type parameters
// and its `is` list, `{` or `;`; it is an identifier everywhere else.  The
// old spelling, `class Dog : Animal`, is an ordinary syntax error.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace paykan::test;
using namespace paykan;

namespace {

/// The entries of @p list as spelled.
std::vector<std::string> spelled(const std::vector<ast::Type *> &list) {
  std::vector<std::string> out;
  out.reserve(list.size());
  for (ast::Type *t : list)
    out.push_back(ast::typeName(t));
  return out;
}

using Names = std::vector<std::string>;

const char *const kMain = "\nfn main() -> int { return 0; }\n";

} // namespace

// Every shape of a header: with a body or without, `final`, generic with
// bounds, a superclass of another module, an `is` list, and the header
// written across lines.
TEST(Extends, EveryHeaderShape) {
  auto [ok, driver] = parse(R"(
class A { n: int; }
class B extends A { m: int; }
final class F extends A;
class G<T is Showable, U> extends A is Named and Into<T> { v: T; u: U; }
class M extends lib::A;
class N extends a::b::C is Named and Into<int>;
final class P
    extends A
    is Named;
class Q is Named;
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  const ast::TranslationUnit *tu = driver->getRoot();
  const auto &classes = tu->getClassDecls();
  ASSERT_EQ(classes.size(), 7u);
  EXPECT_FALSE(classes[0]->hasSuperClass());
  EXPECT_EQ(classes[1]->getSuperClassName(), "A");
  EXPECT_EQ(classes[1]->getFields().size(), 1u);
  EXPECT_EQ(classes[2]->getSuperClassName(), "A");
  EXPECT_TRUE(classes[2]->isFinal());
  EXPECT_TRUE(classes[2]->getFields().empty());
  EXPECT_EQ(classes[3]->getSuperClassName(), "lib::A");
  EXPECT_EQ(classes[4]->getSuperClassName(), "a::b::C");
  EXPECT_EQ(spelled(classes[4]->getTraits()), (Names{"Named", "Into<int>"}));
  EXPECT_EQ(classes[5]->getSuperClassName(), "A");
  EXPECT_TRUE(classes[5]->isFinal());
  EXPECT_EQ(spelled(classes[5]->getTraits()), (Names{"Named"}));
  EXPECT_FALSE(classes[6]->hasSuperClass());
  EXPECT_EQ(spelled(classes[6]->getTraits()), (Names{"Named"}));
  const ast::ClassDecl *g = tu->getGenericClassDecls().at(0);
  EXPECT_EQ(g->getSuperClassName(), "A");
  EXPECT_EQ(spelled(g->getTraits()), (Names{"Named", "Into<T>"}));
  ASSERT_EQ(g->getTypeParamBounds().size(), 2u);
  EXPECT_EQ(spelled(g->getTypeParamBounds()[0]), (Names{"Showable"}));
  EXPECT_TRUE(g->getTypeParamBounds()[1].empty());
}

// The AST dump writes the word: `ClassDecl 'B' extends A is Named`.
TEST(Extends, TheDumpWritesExtends) {
  auto [ok, driver] = parse(R"(
class A { n: int; }
final class B extends A is Named;
class G<T is Showable> extends lib::A { v: T; }
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  const std::string dump = dumpAST(*driver);
  EXPECT_NE(dump.find("ClassDecl <3:1-3:34> 'B' final extends A is Named\n"),
            std::string::npos)
      << dump;
  EXPECT_NE(dump.find("ClassDecl <4:1-4:48> 'G' <T is Showable> extends "
                      "lib::A\n"),
            std::string::npos)
      << dump;
  EXPECT_EQ(dump.find(" : "), std::string::npos) << dump;
}

// `extends` is an identifier everywhere but a class's header: a function,
// a parameter, a local, a field, a method, a module alias, and a class's
// name, which `extends` then names as a superclass.
TEST(Extends, ExtendsIsAnIdentifierElsewhere) {
  auto [ok, driver] = parse(R"(
import ::io as extends;
class Holder { extends: int; }
implement Holder {
  view fn extends() -> int => self.extends;
}
class extends { n: int; }
class Sub extends extends;
fn extends(extends: int) -> int {
  let extends2 = extends;
  return extends2;
}
fn main() -> int {
  extends = 1;
  let h = Holder(extends);
  return h.extends() + extends(extends);
}
)");
  ASSERT_TRUE(ok);
  const auto &classes = driver->getRoot()->getClassDecls();
  ASSERT_EQ(classes.size(), 3u);
  EXPECT_EQ(classes[1]->getName(), "extends");
  EXPECT_FALSE(classes[1]->hasSuperClass());
  EXPECT_EQ(classes[2]->getSuperClassName(), "extends");
}

// `class Dog : Animal`, the old spelling, is an ordinary syntax error at
// the `:`, with no note, and the declarations after it are read: the second
// error of each program is reported where it is.
TEST(Extends, TheColonIsAnOrdinarySyntaxError) {
  struct Case {
    const char *Decl;
    unsigned Column;
    const char *Message;
  };
  const std::string body = "expected '{' to open the class body, or ';' for "
                           "a class without one";
  for (const Case &c : {
           Case{"class B : A { m: int; }", 9, "unexpected ':'; "},
           Case{"class B : A;", 9, "unexpected ':'; "},
           Case{"final class B : A;", 15, "unexpected ':'; "},
           Case{"class B<T is Showable> : A { v: T; }", 24, "unexpected ':'; "},
           Case{"class B : lib::A is Named;", 9, "unexpected ':'; "},
           Case{"class B: A { m: int; }", 8, "unexpected ':'; "},
       }) {
    SCOPED_TRACE(c.Decl);
    auto r = parseWithDiags(std::string("class A { n: int; }\n") + c.Decl +
                            "\nclass C is ;\n" + kMain);
    EXPECT_FALSE(r.Ok);
    ASSERT_EQ(r.Diags.size(), 2u) << r.Text;
    EXPECT_EQ(r.Diags[0].Message, c.Message + body) << r.Text;
    EXPECT_EQ(r.Diags[0].Loc.getLineStart(), 2u) << r.Text;
    EXPECT_EQ(r.Diags[0].Loc.getColumnStart(), c.Column) << r.Text;
    EXPECT_EQ(r.Diags[1].Loc.getLineStart(), 3u) << r.Text;
    EXPECT_EQ(r.Diags[1].Loc.getColumnStart(), 12u) << r.Text;
    EXPECT_EQ(r.Text.find("note:"), std::string::npos) << r.Text;
    EXPECT_EQ(r.Text.find("extends"), std::string::npos) << r.Text;
  }
}

// What may follow `extends`, and what may not: each is one error where it
// is written.
TEST(Extends, MalformedHeadersAreRejected) {
  struct Case {
    const char *Src;
    const char *Error;
  };
  for (const Case &c : {
           Case{"class B extends;",
                "1:16: error: unexpected ';'; expected a superclass name "
                "after 'extends'"},
           Case{"class B extends { m: int; }",
                "1:17: error: unexpected '{'; expected a superclass name "
                "after 'extends'"},
           Case{"class B extends A extends C;",
                "1:19: error: unexpected identifier 'extends'; expected '{' "
                "to open the class body, or ';' for a class without one"},
           Case{"class B extends A, C;",
                "1:18: error: unexpected ','; expected '{' to open the class "
                "body, or ';' for a class without one"},
           Case{"class B extends A is Named extends C;",
                "1:28: error: unexpected identifier 'extends'; expected '{' "
                "to open the class body, 'and' before another trait, or ';' "
                "for a class without a body"},
           Case{"enum E extends A { X }",
                "1:8: error: unexpected identifier 'extends'; expected '{' to "
                "open the enum body"},
           Case{"trait T extends U;",
                "1:9: error: unexpected identifier 'extends'"},
           Case{"struct S extends A { x: int; }",
                "1:10: error: a struct has no superclass: 'struct S { ... }' "
                "(a struct is a value, not an object; use a class to "
                "inherit)"},
       }) {
    SCOPED_TRACE(c.Src);
    auto r = parseWithDiags(std::string(c.Src) + kMain);
    EXPECT_FALSE(r.Ok);
    EXPECT_EQ(r.Diags.size(), 1u) << r.Text;
    EXPECT_NE(r.Text.find(c.Error), std::string::npos) << r.Text;
    EXPECT_EQ(r.Text.find("note:"), std::string::npos) << r.Text;
  }
}
