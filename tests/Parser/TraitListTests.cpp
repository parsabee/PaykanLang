// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: the traits a type declares in its header, `class B extends A is
// Named and Into<int> { ... }`, and the class without a body, `class B extends
// A;` (docs/grammar.md section 4).  `is` is a word of a type declaration's
// header and of a type parameter's bounds only, an identifier everywhere
// else.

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

} // namespace

TEST(TraitList, ClassStructAndEnumListTraits) {
  auto [ok, driver] = parse(R"(
class A { n: int; }
class B extends A is Named and Into<int> {
  view fn name() -> Str => "b";
}
struct S is Copyable { x: int; }
enum E is Showable and Hashable { X, Y }
class Box<T is Showable> is Named and Into<T> { v: T; }
struct Pair<A, B> is Conv<(A, B)> { a: A; b: B; }
enum M<T> is Copyable { Just(v: T), Nothing }
class Plain { n: int; }
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  const ast::TranslationUnit *tu = driver->getRoot();
  ASSERT_EQ(tu->getClassDecls().size(), 3u);
  EXPECT_EQ(spelled(tu->getClassDecls()[1]->getTraits()),
            (Names{"Named", "Into<int>"}));
  EXPECT_EQ(tu->getClassDecls()[1]->getSuperClassName(), "A");
  EXPECT_EQ(tu->getClassDecls()[1]->getMethods().size(), 1u);
  EXPECT_TRUE(tu->getClassDecls()[0]->getTraits().empty());
  EXPECT_TRUE(tu->getClassDecls()[2]->getTraits().empty());
  EXPECT_EQ(spelled(tu->getStructDecls()[0]->getTraits()), (Names{"Copyable"}));
  EXPECT_EQ(spelled(tu->getEnumDecls()[0]->getTraits()),
            (Names{"Showable", "Hashable"}));
  EXPECT_EQ(spelled(tu->getGenericClassDecls()[0]->getTraits()),
            (Names{"Named", "Into<T>"}));
  EXPECT_EQ(spelled(tu->getGenericStructDecls()[0]->getTraits()),
            (Names{"Conv<(A, B)>"}));
  EXPECT_EQ(spelled(tu->getGenericEnumDecls()[0]->getTraits()),
            (Names{"Copyable"}));
  // The parser adds no block: Sema makes them from the lists.
  EXPECT_TRUE(tu->getImplDecls().empty());
}

// Each entry is where it is written; a name that is a builtin type's is a
// node of its own there, which Sema reports as no trait.
TEST(TraitList, EntriesAreLocated) {
  auto [ok, driver] =
      parse("class A is Named and int and Str and Into<int> { n: int; "
            "}\nfn main() -> int { return 0; }\n");
  ASSERT_TRUE(ok);
  const auto &list = driver->getRoot()->getClassDecls()[0]->getTraits();
  ASSERT_EQ(list.size(), 4u);
  const unsigned columns[] = {12, 22, 30, 38};
  for (size_t i = 0; i < list.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(list[i]->getLocation().getLineStart(), 1u);
    EXPECT_EQ(list[i]->getLocation().getColumnStart(), columns[i]);
  }
  EXPECT_EQ(spelled(list), (Names{"Named", "int", "Str", "Into<int>"}));
}

TEST(TraitList, TheListIsPrinted) {
  auto [ok, driver] = parse(R"(
class B extends A is Named and Into<int> { n: int; }
struct S is Copyable { x: int; }
enum E<T> is Showable { X(v: T) }
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  const std::string dump = dumpAST(*driver);
  EXPECT_NE(
      dump.find("ClassDecl <2:1-2:53> 'B' extends A is Named and Into<int>\n"),
      std::string::npos)
      << dump;
  EXPECT_NE(dump.find("StructDecl <3:1-3:33> 'S' is Copyable\n"),
            std::string::npos)
      << dump;
  EXPECT_NE(dump.find("EnumDecl <4:1-4:34> 'E' <T> is Showable {X(v)}"),
            std::string::npos)
      << dump;
}

// `class B extends A;`, a class with no fields and no methods, with or without
// a list, `final` too.
TEST(TraitList, ClassWithoutABody) {
  auto [ok, driver] = parse(R"(
class A { n: int; }
class B extends A;
class C extends A is Raisable;
final class D extends A is Named and Raisable;
class E;
class F<T> extends A is Into<T>;
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  const auto &classes = driver->getRoot()->getClassDecls();
  ASSERT_EQ(classes.size(), 5u);
  for (size_t i = 1; i < classes.size(); ++i) {
    SCOPED_TRACE(classes[i]->getName());
    EXPECT_TRUE(classes[i]->getFields().empty());
    EXPECT_TRUE(classes[i]->getMethods().empty());
  }
  EXPECT_EQ(classes[1]->getSuperClassName(), "A");
  EXPECT_TRUE(classes[1]->getTraits().empty());
  EXPECT_EQ(spelled(classes[2]->getTraits()), (Names{"Raisable"}));
  EXPECT_TRUE(classes[3]->isFinal());
  EXPECT_EQ(spelled(classes[3]->getTraits()), (Names{"Named", "Raisable"}));
  EXPECT_FALSE(classes[4]->hasSuperClass());
  const auto *f = driver->getRoot()->getGenericClassDecls()[0];
  EXPECT_EQ(spelled(f->getTraits()), (Names{"Into<T>"}));
  // An empty body is an error (EmptyBodyTests), with or without a list.
  auto r =
      parseWithDiags("class A { n: int; }\nclass C extends A is Raisable {}\n"
                     "fn main() -> int { return 0; }\n");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(
      r.Text.find("2:31: error: class 'C' has no fields or methods: "
                  "write 'class C extends A is Raisable;' without a body"),
      std::string::npos)
      << r.Text;
}

// `is` is a keyword only in a type declaration's header and a type
// parameter's bounds, as `errors` is one only at the top level.
TEST(TraitList, IsIsAnIdentifierElsewhere) {
  auto [ok, driver] = parse(R"(
class Is { is: int; }
implement Is {
  view fn is() -> int => self.is;
}
fn is(is: int) -> int {
  let is2 = is;
  return is2;
}
fn main() -> int {
  is = 1;
  let x = Is(is);
  return x.is() + is(is);
}
)");
  EXPECT_TRUE(ok);
}

TEST(TraitList, StructWithoutABodyIsRejected) {
  for (const char *src : {"struct S;", "struct S is Named;"}) {
    SCOPED_TRACE(src);
    auto r = parseWithDiags(std::string(src) + "\nfn main() -> int { return "
                                               "0; }\n");
    EXPECT_FALSE(r.Ok);
    EXPECT_NE(r.Text.find("error: struct 'S' has no fields: a struct has at "
                          "least one, in its body ('{ ... }'); only a class "
                          "can be declared without one"),
              std::string::npos)
        << r.Text;
  }
}

TEST(TraitList, MalformedListsAreRejected) {
  for (const char *src : {
           "class A is;",           // no trait
           "class A is Named and;", // a trailing 'and'
           "class A is and Named;",
           "class A is Named and and Hashable;",
           "class A is Named + Hashable {}",
           "class A is Named Hashable;",
           "class A is Named extends B;", // the superclass first
           "class A is (Named);",
           "class A is Named", // no body, no `;`
           "struct S is { x: int; }",
           "enum E;", // an enum has a body
           "enum E is Named;",
           "enum E is { X }",
           "class A<T> is Named<T;",
       }) {
    auto [ok, _] =
        parse(std::string(src) + "\nfn main() -> int { return 0; }\n");
    EXPECT_FALSE(ok) << src;
  }
  auto r = parseWithDiags("class A is;\nfn main() -> int { return 0; }\n");
  EXPECT_NE(r.Text.find("expected a trait's name in the 'is' list"),
            std::string::npos)
      << r.Text;
}

// The entries are joined by `and`, as a bound's traits are: a comma or a
// `+` is an ordinary syntax error, which names what may follow an entry.
TEST(TraitList, EntriesAreJoinedByAnd) {
  auto [ok, driver] = parse(R"(
class A is Named and Into<int> and Raisable { n: int; }
struct S is Copyable and Showable { x: int; }
enum E is Copyable and Showable { X }
class B extends A is Named and Hashable;
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  EXPECT_EQ(spelled(driver->getRoot()->getClassDecls()[0]->getTraits()),
            (Names{"Named", "Into<int>", "Raisable"}));
  EXPECT_EQ(spelled(driver->getRoot()->getClassDecls()[1]->getTraits()),
            (Names{"Named", "Hashable"}));
  struct Case {
    const char *Src;
    const char *Error;
  };
  for (const Case &c : {
           Case{"class A is Named, Raisable;",
                "1:17: error: unexpected ','; expected '{' to open the class "
                "body, 'and' before another trait, or ';' for a class without "
                "a body"},
           Case{"class A extends B is Named, Raisable;",
                "1:27: error: unexpected ','"},
           Case{"struct S is Copyable, Showable { x: int; }",
                "1:21: error: unexpected ','; expected '{' to open the struct "
                "body, or 'and' before another trait"},
           Case{"enum E is Copyable, Showable { X }",
                "1:19: error: unexpected ','; expected '{' to open the enum "
                "body, or 'and' before another trait"},
           Case{"class A is Named + Raisable {}",
                "1:18: error: unexpected '+'; expected '{' to open the class "
                "body, 'and' before another trait, or ';' for a class without "
                "a body"},
           Case{"class A extends B is Named + Raisable;",
                "1:28: error: unexpected '+'"},
           Case{"struct S is Copyable + Showable { x: int; }",
                "1:22: error: unexpected '+'; expected '{' to open the struct "
                "body, or 'and' before another trait"},
           Case{"enum E is Copyable + Showable { X }",
                "1:20: error: unexpected '+'; expected '{' to open the enum "
                "body, or 'and' before another trait"},
           Case{"class A is Named Raisable;",
                "1:18: error: unexpected identifier 'Raisable'; expected '{' "
                "to open the class body, 'and' before another trait, or ';'"},
           // Without a list, a class's body may be `;` too.
           Case{"class A extends B\nclass C;",
                "2:1: error: unexpected 'class'; expected '{' to open the "
                "class body, or ';' for a class without one"},
       }) {
    SCOPED_TRACE(c.Src);
    auto r = parseWithDiags(std::string(c.Src) +
                            "\nfn main() -> int { return 0; }\n");
    EXPECT_FALSE(r.Ok);
    EXPECT_NE(r.Text.find(c.Error), std::string::npos) << r.Text;
    EXPECT_EQ(r.Text.find("note:"), std::string::npos) << r.Text; // no hint
  }
}

// A superclass named after the list is reported with where it goes, and the
// declarations after it are read.
TEST(TraitList, ASuperclassAfterTheListSaysWhereItGoes) {
  for (const char *src :
       {"class B is Cloneable extends A;",
        "class B<T> is Named and Cloneable extends io::A { v: T; }"}) {
    SCOPED_TRACE(src);
    auto r = parseWithDiags(std::string("class A { n: int; }\n") + src +
                            "\nclass C is Named and ;\nfn main() -> int { "
                            "return 0; }\n");
    EXPECT_FALSE(r.Ok);
    const std::string super =
        std::string(src).find("io::A") == std::string::npos ? "A" : "io::A";
    EXPECT_NE(r.Text.find("error: a class names its superclass before its "
                          "'is' list: write 'extends " +
                          super + "' before 'is'"),
              std::string::npos)
        << r.Text;
    EXPECT_NE(
        r.Text.find("3:22: error: unexpected ';'; expected a trait's name"),
        std::string::npos)
        << r.Text;
  }
}
