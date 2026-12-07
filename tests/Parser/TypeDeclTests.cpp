// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: `type` declarations, `type Pair<T> = (T, T);`
// (docs/grammar.md section 4, docs/language/21-types.md).  `type` is a word
// only at the start of a top-level declaration, before a name; it is an
// identifier everywhere else.  The definition is a type annotation without a
// borrow, and an `is` list may follow it.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <string>

using namespace paykan::test;
using namespace paykan;

namespace {

const char *const kMain = "\nfn main() -> int { return 0; }\n";

/// The first diagnostic's message for @p source, or "" when it parses.
std::string firstMessage(const std::string &source) {
  auto r = parseWithDiags(source);
  return r.Diags.empty() ? std::string() : r.Diags[0].Message;
}

} // namespace

// Every form: a plain type, a generic one with bounds, an `is` list, and a
// definition of each kind of type.
TEST(TypeDecl, EveryForm) {
  auto [ok, driver] = parse(R"(
type Fd = int;
type Pair<T> = (T, T);
type Index<K is Hashable & Eq, V> = cl::HashMap<K, V>;
type P = Point is Hashable & Eq;
type Callback = (view Str) -> int ! E;
type Grid = int[3];
type Maybe = m::Node?;
)" + std::string(kMain));
  ASSERT_TRUE(ok);
  const auto &types = driver->getRoot()->getTypeDecls();
  ASSERT_EQ(types.size(), 7u);
  EXPECT_EQ(types[0]->getName(), "Fd");
  EXPECT_FALSE(types[0]->isGeneric());
  EXPECT_EQ(ast::typeName(types[0]->getDefinition()), "int");
  EXPECT_EQ(types[1]->getName(), "Pair");
  ASSERT_EQ(types[1]->getTypeParams().size(), 1u);
  EXPECT_EQ(*types[1]->getTypeParams()[0], "T");
  EXPECT_EQ(ast::typeName(types[1]->getDefinition()), "(T, T)");
  ASSERT_EQ(types[2]->getTypeParams().size(), 2u);
  ASSERT_EQ(types[2]->getTypeParamBounds().size(), 2u);
  EXPECT_EQ(types[2]->getTypeParamBounds()[0].size(), 2u);
  EXPECT_TRUE(types[2]->getTypeParamBounds()[1].empty());
  ASSERT_EQ(types[3]->getTraits().size(), 2u);
  EXPECT_EQ(ast::typeName(types[3]->getTraits()[0]), "Hashable");
  EXPECT_EQ(ast::typeName(types[4]->getDefinition()), "(view Str) -> int ! E");
  EXPECT_EQ(ast::typeName(types[6]->getDefinition()), "m::Node?");
  // A declaration spans `type` to its `;`.
  EXPECT_EQ(types[0]->getLocation(), ast::SourceLocation(2, 1, 2, 15));
}

// `type` is an identifier wherever it does not start a top-level
// declaration before a name.
TEST(TypeDecl, TypeIsAnIdentifierElsewhere) {
  auto [ok, driver] = parse(R"(
struct Tok { type: int; }
fn type() -> int => 1;
fn main() -> int {
  type = 2;
  let t = Tok(type);
  return t.type + type();
}
)");
  ASSERT_TRUE(ok);
  EXPECT_TRUE(driver->getRoot()->getTypeDecls().empty());
}

// The syntax errors, each at its token.
TEST(TypeDecl, SyntaxErrors) {
  EXPECT_EQ(firstMessage("type V = view Node;" + std::string(kMain)),
            "a 'type' names a type, not a borrow: write 'type V = Node;', and "
            "'view V' where it is borrowed");
  EXPECT_EQ(firstMessage("type V = inout Node;" + std::string(kMain)),
            "a 'type' names a type, not a borrow: write 'type V = Node;', and "
            "'inout V' where it is borrowed");
  EXPECT_EQ(firstMessage("type X int;" + std::string(kMain)),
            "unexpected identifier 'int'; expected '=' after the type's name");
  EXPECT_EQ(firstMessage("type X<T> (T, T);" + std::string(kMain)),
            "unexpected '('; expected '=' after the type parameter list");
  EXPECT_EQ(firstMessage("type X = A is B C;" + std::string(kMain)),
            "unexpected identifier 'C'; expected ';' after the type "
            "declaration, or '&' before another trait");
  // Not inside a function: there `type` is a name, and a declaration is
  // pointed to the top level.
  EXPECT_EQ(firstMessage("fn f() { type X = int; }\n"),
            "unexpected identifier 'type'; a 'type' is declared at the top "
            "level of a module, not in a function");
  EXPECT_EQ(firstMessage("fn f() { type X<T> = (T, T); }\n"),
            "unexpected identifier 'type'; a 'type' is declared at the top "
            "level of a module, not in a function");
  // A keyword is no type's name.
  EXPECT_EQ(firstMessage("type None = int;" + std::string(kMain)),
            "unexpected 'None'; expected a type name after 'type'");
}

// A borrow's advice writes the definition without it, whole: each member,
// the type parameters with their bounds, and no qualifier under the
// borrow.  With no type after it, the error gives none.
TEST(TypeDecl, BorrowAdvice) {
  const auto borrow = [](const std::string &decl) {
    return firstMessage("import ::collections as cl;\nclass A;\nclass "
                        "Node;\n" +
                        decl + kMain);
  };
  EXPECT_EQ(borrow("type V = view cl::List<int>;"),
            "a 'type' names a type, not a borrow: write 'type V = "
            "cl::List<int>;', and 'view V' where it is borrowed");
  EXPECT_EQ(borrow("type V = int | view A;"),
            "a 'type' names a type, not a borrow: write 'type V = int | A;', "
            "and 'view V' where it is borrowed");
  EXPECT_EQ(borrow("type V = view A | Node;"),
            "a 'type' names a type, not a borrow: write 'type V = A | Node;', "
            "and 'view V' where it is borrowed");
  EXPECT_EQ(borrow("type V = view shared Node;"),
            "a 'type' names a type, not a borrow: write 'type V = Node;', and "
            "'view V' where it is borrowed");
  EXPECT_EQ(borrow("type V<K is Hashable> = inout cl::List<K>;"),
            "a 'type' names a type, not a borrow: write 'type V<K is "
            "Hashable> = cl::List<K>;', and 'inout V<...>' where it is "
            "borrowed");
  EXPECT_EQ(borrow("type V = view;"), "a 'type' names a type, not a borrow");
  EXPECT_EQ(borrow("type V = view 3;"), "a 'type' names a type, not a borrow");
}

// The recovery from an error before a `type` declaration stops at it, so
// an error in the declaration after it is reported too.
TEST(TypeDecl, RecoveryStopsAtAType) {
  auto r =
      parseWithDiags("let x = 1 + \ntype V = view Node;" + std::string(kMain));
  EXPECT_FALSE(r.Ok);
  ASSERT_GE(r.Diags.size(), 2u) << r.Text;
  EXPECT_NE(r.Diags[1].Message.find("not a borrow"), std::string::npos)
      << r.Text;
}
