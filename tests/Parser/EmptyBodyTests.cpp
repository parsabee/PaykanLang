// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: a declaration with nothing in it has `;` in place of its body
// (docs/grammar.md section 4): a class with no fields and no methods, `class
// B extends A;`, a trait with no methods, `trait Tag;`, and an `implement ...
// for` block that adds no methods, `implement Tag for A;`.  An empty body, `{}`
// or one of comments only, is an error at its `{` that gives the form to write,
// and an inherent block that adds nothing is an error too.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace paykan::test;
using namespace paykan;

namespace {

/// The declarations a case's program starts with: a case's declaration may
/// name any of them.
const char *const kPrelude = "trait Named { view fn name() -> Str; }\n"
                             "class A is Named {\n"
                             "  n: int;\n"
                             "  view fn name() -> Str => \"a\";\n"
                             "}\n"
                             "class Box<T> { v: T; }\n";

/// One empty body: the declaration as written, after kPrelude, and the error
/// at its line (the prelude's six lines, then the declaration) and column.
struct Case {
  const char *Decl;
  unsigned Line;
  unsigned Column;
  const char *Message;
};

const std::vector<Case> &cases() {
  static const std::vector<Case> kCases = {
      {"class B extends A {}", 7, 19,
       "class 'B' has no fields or methods: write 'class B extends A;' without "
       "a "
       "body"},
      {"class B extends A { }", 7, 19,
       "class 'B' has no fields or methods: write 'class B extends A;' without "
       "a "
       "body"},
      // A body of comments only is empty.
      {"class B extends A {\n  // nothing yet\n}", 7, 19,
       "class 'B' has no fields or methods: write 'class B extends A;' without "
       "a "
       "body"},
      {"class E {}", 7, 9,
       "class 'E' has no fields or methods: write 'class E;' without a body"},
      // The header as written: `final`, the type parameters and their
      // bounds, the superclass and the list.
      {"final class B<T is Showable and Copyable, U> extends A is Named and "
       "Cloneable {}",
       7, 79,
       "class 'B' has no fields or methods: write 'final class B<T is "
       "Showable and Copyable, U> extends A is Named and Cloneable;' without "
       "a "
       "body"},
      {"trait Tag {}", 7, 11,
       "trait 'Tag' has no methods: write 'trait Tag;' without a body"},
      {"trait Keyed<K, V> {\n  // later\n}", 7, 19,
       "trait 'Keyed' has no methods: write 'trait Keyed<K, V>;' without a "
       "body"},
      {"implement Cloneable for A {}", 7, 27,
       "'implement Cloneable for A' adds no methods: write 'implement "
       "Cloneable for "
       "A;' without a body"},
      {"implement Cloneable for Box<T is Cloneable> { }", 7, 45,
       "'implement Cloneable for Box<T is Cloneable>' adds no methods: write "
       "'implement Cloneable for Box<T is Cloneable>;' without a body"},
      {"implement Named for Box<T> {}", 7, 28,
       "'implement Named for Box<T>' adds no methods: write 'implement Named "
       "for "
       "Box<T>;' without a body"},
      {"implement A {}", 7, 13, "'implement A' adds nothing: remove it"},
      {"implement A;", 7, 12, "'implement A' adds nothing: remove it"},
      {"implement Box<T is Showable> {\n}", 7, 30,
       "'implement Box<T is Showable>' adds nothing: remove it"},
      {"implement Box<T>;", 7, 17,
       "'implement Box<T>' adds nothing: remove it"},
  };
  return kCases;
}

/// The declaration the message of @p c advises: what it says to write, or
/// nothing when it says to remove the block.
std::string advised(const Case &c) {
  const std::string msg = c.Message;
  const std::string write = "write '";
  const size_t at = msg.find(write);
  if (at == std::string::npos)
    return "";
  const size_t from = at + write.size();
  return msg.substr(from, msg.find("' without a body") - from);
}

const char *const kMain = "\nfn main() -> int { return 0; }\n";

} // namespace

// `;` in place of a body: the class, the trait and the block have no
// members, as an empty body had.
TEST(EmptyBody, DeclarationsWithoutABody) {
  auto [ok, driver] = parse(R"(
trait Tag;
trait Keyed<K, V>;
class A { n: int; }
class B extends A;
final class C extends A is Tag;
class D<T is Showable> extends A;
implement Tag for A;
implement Keyed<int, Str> for B;
implement !Sendable for A;
implement Cloneable for Box<T is Cloneable>;
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  const ast::TranslationUnit *tu = driver->getRoot();
  const auto &traits = tu->getTraitDecls();
  ASSERT_EQ(traits.size(), 2u);
  EXPECT_EQ(traits[0]->getName(), "Tag");
  EXPECT_TRUE(traits[0]->getMethods().empty());
  EXPECT_TRUE(traits[0]->getTypeParams().empty());
  EXPECT_TRUE(traits[1]->getMethods().empty());
  ASSERT_EQ(traits[1]->getTypeParams().size(), 2u);
  // Its span takes in the `;`, as a bodiless class's does.
  EXPECT_EQ(traits[0]->getLocation().getColumnEnd(), 11u);
  EXPECT_EQ(tu->getClassDecls().at(1)->getLocation().getColumnEnd(), 19u);
  const auto &classes = tu->getClassDecls();
  ASSERT_EQ(classes.size(), 3u);
  for (const ast::ClassDecl *cd : classes) {
    SCOPED_TRACE(cd->getName());
    if (cd->getName() == "A")
      continue;
    EXPECT_TRUE(cd->getFields().empty());
    EXPECT_TRUE(cd->getMethods().empty());
  }
  EXPECT_TRUE(classes[2]->isFinal());
  const ast::ClassDecl *d = tu->getGenericClassDecls().at(0);
  EXPECT_TRUE(d->getFields().empty() && d->getMethods().empty());
  ASSERT_EQ(d->getTypeParamBounds().size(), 1u);
  const auto &impls = tu->getImplDecls();
  ASSERT_EQ(impls.size(), 4u);
  for (const ast::ImplDecl *im : impls) {
    SCOPED_TRACE(im->getTypeName());
    EXPECT_TRUE(im->getMethods().empty());
    EXPECT_NE(im->getTrait(), nullptr);
  }
  EXPECT_EQ(ast::typeName(impls[1]->getTrait()), "Keyed<int, Str>");
  EXPECT_TRUE(impls[2]->isNegative());
  EXPECT_EQ(impls[3]->getTypeName(), "Box");
  ASSERT_EQ(impls[3]->getTypeParams().size(), 1u);
  ASSERT_EQ(impls[3]->getTypeParamBounds().size(), 1u);
  EXPECT_EQ(ast::typeName(impls[3]->getTypeParamBounds()[0].at(0)),
            "Cloneable");
}

// An empty body is one error, at its `{` (an inherent block's `;` at the
// `;`), with no note, and the declarations after it are read: no cascade.
TEST(EmptyBody, AnEmptyBodyIsAnError) {
  for (const Case &c : cases()) {
    SCOPED_TRACE(c.Decl);
    auto r = parseWithDiags(std::string(kPrelude) + c.Decl + kMain);
    EXPECT_FALSE(r.Ok);
    ASSERT_EQ(r.Diags.size(), 1u) << r.Text;
    EXPECT_EQ(r.Diags[0].Message, c.Message);
    EXPECT_EQ(r.Diags[0].Loc.getLineStart(), c.Line) << r.Text;
    EXPECT_EQ(r.Diags[0].Loc.getColumnStart(), c.Column) << r.Text;
    EXPECT_EQ(r.Text.find("note:"), std::string::npos) << r.Text;
  }
}

// The advice applied literally compiles: the declaration it says to write
// in place of the empty one, or the program without the block.
TEST(EmptyBody, TheAdviceCompiles) {
  for (const Case &c : cases()) {
    SCOPED_TRACE(c.Decl);
    const std::string fixed = std::string(kPrelude) + advised(c) + kMain;
    auto r = semaCheck(fixed);
    EXPECT_TRUE(r.Ok) << fixed << "\n" << r.Diagnostics;
  }
}

// Several empty bodies in one file are each reported once, and an error
// after them still is.
TEST(EmptyBody, EachIsReportedOnce) {
  auto r = parseWithDiags("trait Tag {}\n"                  // 1
                          "class A { n: int; }\n"           // 2
                          "class B extends A is Tag {\n"    // 3
                          "  // nothing yet\n"              //
                          "}\n"                             //
                          "implement Tag for A {}\n"        // 6
                          "implement A { }\n"               // 7
                          "fn main() -> int { x: int = ; }" // 8
  );
  EXPECT_FALSE(r.Ok);
  std::vector<unsigned> lines;
  lines.reserve(r.Diags.size());
  for (const auto &d : r.Diags)
    lines.push_back(d.Loc.getLineStart());
  EXPECT_EQ(lines, (std::vector<unsigned>{1, 3, 6, 7, 8})) << r.Text;
}

// A body left unclosed before later declarations is reported once, where
// the first of them starts, and once at the end of the file, as before
// `;` stood for a body: the recovery steps over `class B extends A;`,
// `trait T;` and an `implement` line whole, and never reads `implement` as
// a field's or an expression's name.
TEST(EmptyBody, AnUnclosedBodyIsReportedOnce) {
  const auto errorLines = [](const DiagParseResult &r) {
    std::vector<unsigned> lines;
    for (const auto &d : r.Diags)
      if (d.Level == sema::Diagnostic::Error)
        lines.push_back(d.Loc.getLineStart());
    return lines;
  };
  const std::string later = "class B extends A;\n"                  // 2
                            "final class C extends A is Tag;\n"     // 3
                            "trait Mark;\n"                         // 4
                            "implement Tag for B;\n"                // 5
                            "implement !Sendable for C;\n"          // 6
                            "implement A { fn g() -> int => 2; }\n" // 7
                            "fn main() -> int { return 0; }\n";     // 8
  struct Unclosed {
    const char *Open;             // on line 1, after the prelude
    std::vector<unsigned> Errors; // the lines of the errors
  };
  for (const Unclosed &u : {
           // Line 2, then the end of the file (line 9).
           Unclosed{"class D { n: int;", {2, 9}},
           Unclosed{"class D { n: int", {2, 9}},
           Unclosed{"implement A { fn h() -> int => 1;", {2, 9}},
           Unclosed{"fn f() -> int { let x = 1;", {2, 9}},
           Unclosed{"fn f(b: bool) -> int { if b { return 1;", {2, 9}},
           Unclosed{"fn f() -> int { let x = g(1,", {2, 9}},
           // `fn main` is no member of these, and the statement has an
           // error of its own.
           Unclosed{"struct D { n: int;", {2, 8, 9}},
           Unclosed{"trait D { fn m() -> int;", {2, 8, 9}},
           Unclosed{"fn f(e: E) -> int { match e { X { return 1; }", {2, 8, 9}},
           Unclosed{"fn f() -> int { let x = ;", {1, 2, 9}},
       }) {
    SCOPED_TRACE(u.Open);
    auto r = parseWithDiags("trait Tag; class A { n: int; } enum E { X, Y } " +
                            std::string(u.Open) + "\n" + later);
    EXPECT_FALSE(r.Ok);
    EXPECT_EQ(errorLines(r), u.Errors) << r.Text;
    EXPECT_EQ(r.Text.find("after the name"), std::string::npos) << r.Text;
    EXPECT_EQ(r.Text.find("after the expression"), std::string::npos) << r.Text;
  }
  // Starting with an `implement` line, the error is at its `implement`.
  for (const Unclosed &u : {
           Unclosed{"class D { n: int;", {2, 5}},
           Unclosed{"struct D { n: int;", {2, 4, 5}},
           Unclosed{"fn f() -> int { let x = 1;", {2, 5}},
       }) {
    SCOPED_TRACE(u.Open);
    auto r =
        parseWithDiags("trait Tag; class A { n: int; } " + std::string(u.Open) +
                       "\nimplement Tag for A;\nclass B extends A;\n"
                       "fn main() -> int { return 0; }\n");
    EXPECT_EQ(errorLines(r), u.Errors) << r.Text;
    EXPECT_NE(r.Text.find("2:1: error: unexpected identifier 'implement'"),
              std::string::npos)
        << r.Text;
  }
}

// The form a `{` is expected in names `;` where it may stand for the body.
TEST(EmptyBody, AMissingBodySaysWhatMayFollow) {
  struct Missing {
    const char *Src;
    const char *Error;
  };
  for (const Missing &m : {
           Missing{"trait Tag\n",
                   "2:1: error: unexpected 'fn'; expected '{' to open the "
                   "trait body, or ';' for a trait without methods"},
           Missing{"class A { n: int; }\nimplement Named for A\n",
                   "3:1: error: unexpected 'fn'; expected '{' to open the "
                   "'implement' block, or ';' for one that adds no methods"},
           Missing{"class A { n: int; }\nimplement A\n",
                   "3:1: error: unexpected 'fn'; expected '{' to open the "
                   "'implement' block\n"},
       }) {
    SCOPED_TRACE(m.Src);
    auto r =
        parseWithDiags(std::string(m.Src) + "fn main() -> int { return 0; }\n");
    EXPECT_FALSE(r.Ok);
    EXPECT_NE(r.Text.find(m.Error), std::string::npos) << r.Text;
  }
}

// A struct still has a field, an enum its variants, and a function's body
// is no declaration's: `fn f() {}` does nothing.
TEST(EmptyBody, StructsEnumsAndFunctionsAreUnchanged) {
  for (const char *src : {"struct S {}", "struct S;", "enum E {}", "enum E;"}) {
    auto [bad, _] = parse(std::string(src) + kMain);
    EXPECT_FALSE(bad) << src;
  }
  auto [ok, driver] =
      parse("fn f() {}\nclass A { n: int; }\n"
            "implement A { fn g() {} }\nfn main() -> int { f(); "
            "return 0; }\n");
  EXPECT_TRUE(ok);
}
