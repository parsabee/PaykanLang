// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: `view` and `edit` on an element of an array, a slice or a
// tuple (`[view Str; 2]`, `view [view Str]`, `(view Str, edit int)`).  The
// parser keeps the mode on the aggregate; Sema decides where one may stand.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;
using namespace paykan::ast;

namespace {

const FuncDecl *onlyFunction(paykan::parser::ParserDriver &driver) {
  return driver.getRoot()->getFuncDecls().back();
}

} // namespace

// The mode right after `[` is the element's; one before the `[` the
// parameter's, as for any type.
TEST(BorrowElements, ArrayAndSliceElements) {
  auto [ok, driver] = parse(
      "fn f(a: [view Str; 2], b: view [view Str], c: [edit int; _], d: [edit "
      "int], e: view [Str]) { }\n");
  ASSERT_TRUE(ok);
  const FuncDecl *f = onlyFunction(*driver);
  ASSERT_EQ(f->getParams().size(), 5u);
  auto *a = dyn_cast<FixedArrayType>(f->getParams()[0].ParamType);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->getElemMode(), ParamMode::View);
  EXPECT_EQ(a->getLength(), 2);
  EXPECT_EQ(f->getParams()[0].Mode, ParamMode::Value);
  auto *b = dyn_cast<ArrayType>(f->getParams()[1].ParamType);
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->getElemMode(), ParamMode::View);
  EXPECT_EQ(f->getParams()[1].Mode, ParamMode::View);
  auto *c = dyn_cast<FixedArrayType>(f->getParams()[2].ParamType);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->getElemMode(), ParamMode::Inout);
  EXPECT_TRUE(c->isInferred());
  auto *d = dyn_cast<ArrayType>(f->getParams()[3].ParamType);
  ASSERT_NE(d, nullptr);
  EXPECT_EQ(d->getElemMode(), ParamMode::Inout);
  auto *e = dyn_cast<ArrayType>(f->getParams()[4].ParamType);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->getElemMode(), ParamMode::Value);
  EXPECT_EQ(f->getParams()[4].Mode, ParamMode::View);
}

// Each element of a tuple takes its own mode, or none.
TEST(BorrowElements, TupleElements) {
  auto [ok, driver] =
      parse("fn f(t: (view Str, edit int, bool), u: (Str, view Str)) { }\n");
  ASSERT_TRUE(ok);
  const FuncDecl *f = onlyFunction(*driver);
  auto *t = dyn_cast<TupleType>(f->getParams()[0].ParamType);
  ASSERT_NE(t, nullptr);
  ASSERT_EQ(t->getArity(), 3u);
  EXPECT_EQ(t->getElemMode(0), ParamMode::View);
  EXPECT_EQ(t->getElemMode(1), ParamMode::Inout);
  EXPECT_EQ(t->getElemMode(2), ParamMode::Value);
  auto *u = dyn_cast<TupleType>(f->getParams()[1].ParamType);
  ASSERT_NE(u, nullptr);
  EXPECT_EQ(u->getElemMode(0), ParamMode::Value);
  EXPECT_EQ(u->getElemMode(1), ParamMode::View);
}

// The AST dump shows an element's mode after the array's length, and a
// tuple's by the index of each element that has one.  (It shows a local's
// type and a function's result, not its parameters'.)
TEST(BorrowElements, Dump) {
  auto [ok, driver] = parse(R"(fn f() -> [view Str] {
  a: [view Str; 2] = [x, y];
  b: [edit int; _] = [i, j];
  t: (view Str, edit int, bool) = (x, i, True);
  u: (Str, view Str) = ("", x);
  w: [Str] = [];
}
)");
  ASSERT_TRUE(ok);
  std::string dump = dumpAST(*driver);
  for (const char *part :
       {"ArrayType <1:11-1:21> view\n", "FixedArrayType <2:6-2:19> 2 view\n",
        "FixedArrayType <3:6-3:19> _ edit\n",
        "TupleType <4:6-4:32> 3 elements view 0 edit 1\n",
        "TupleType <5:6-5:21> 2 elements view 1\n", "ArrayType <6:6-6:11>\n"})
    EXPECT_NE(dump.find(part), std::string::npos) << part << "\n" << dump;
}

// A tuple with no mode keeps none, so it is the same type as before.
TEST(BorrowElements, ATupleWithoutModesHasNone) {
  auto [ok, driver] = parse("fn f(t: (Str, int)) { }\n");
  ASSERT_TRUE(ok);
  auto *t =
      dyn_cast<TupleType>(onlyFunction(*driver)->getParams()[0].ParamType);
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->getElemMode(0), ParamMode::Value);
  EXPECT_EQ(t->getElemMode(1), ParamMode::Value);
  EXPECT_EQ(dumpAST(*driver).find("elements view"), std::string::npos);
}

// Modes nest: each level of brackets or parentheses has its own.
TEST(BorrowElements, Nested) {
  auto [ok, driver] = parse("fn f(a: [(view Str, int); 2], b: [view [Str; 2]; "
                            "3], c: ([view Str; 2], edit [int; 2])) { }\n");
  ASSERT_TRUE(ok);
  const FuncDecl *f = onlyFunction(*driver);
  auto *a = dyn_cast<FixedArrayType>(f->getParams()[0].ParamType);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->getElemMode(), ParamMode::Value);
  auto *inner = dyn_cast<TupleType>(a->getElementType());
  ASSERT_NE(inner, nullptr);
  EXPECT_EQ(inner->getElemMode(0), ParamMode::View);
  auto *b = dyn_cast<FixedArrayType>(f->getParams()[1].ParamType);
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->getElemMode(), ParamMode::View);
  auto *row = dyn_cast<FixedArrayType>(b->getElementType());
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->getElemMode(), ParamMode::Value);
  auto *c = dyn_cast<TupleType>(f->getParams()[2].ParamType);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->getElemMode(0), ParamMode::Value);
  EXPECT_EQ(c->getElemMode(1), ParamMode::Inout);
  auto *first = dyn_cast<FixedArrayType>(c->getElementType(0));
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->getElemMode(), ParamMode::View);
}

// A local's annotation and a type in a function type's parameter take them
// as well.
TEST(BorrowElements, LocalsAndFunctionTypes) {
  auto [ok, driver] = parse(R"(fn f(g: ([view Str; 2]) -> int) {
  a: Str = "a";
  ps: [view Str; 2] = [a, a];
  t: (view Str, int) = (a, 1);
}
)");
  ASSERT_TRUE(ok);
  auto *fn =
      dyn_cast<FunctionType>(onlyFunction(*driver)->getParams()[0].ParamType);
  ASSERT_NE(fn, nullptr);
  ASSERT_EQ(fn->getNumParams(), 1u);
  EXPECT_EQ(fn->getMode(0), ParamMode::Value);
  auto *p = dyn_cast<FixedArrayType>(fn->getParamType(0));
  ASSERT_NE(p, nullptr);
  EXPECT_EQ(p->getElemMode(), ParamMode::View);
  std::string dump = dumpAST(*driver);
  EXPECT_NE(dump.find("FixedArrayType <3:7-3:20> 2 view"), std::string::npos)
      << dump;
  EXPECT_NE(dump.find("TupleType <4:6-4:21> 2 elements view 0"),
            std::string::npos)
      << dump;
}

// One type in parentheses is no tuple: it has no element to mark.  A mode
// goes once, right before the element's type.
TEST(BorrowElements, Rejections) {
  struct Case {
    const char *Type;
    const char *Error;
  };
  for (const Case &c :
       {Case{"(view int)",
             "1:10: error: 'view' marks a parameter of a function type ('(view "
             "Str) -> int') or an element of a tuple ('(view Str, int)'); a "
             "type in parentheses has neither"},
        Case{"(edit int)",
             "1:10: error: 'edit' marks a parameter of a function "
             "type"},
        Case{"[view view Str; 2]", "1:15: error: unexpected 'view'; expected a "
                                   "type"},
        Case{"[Str; view 2]", "1:15: error: unexpected 'view'; expected the "
                              "array's length"},
        Case{"[view; 2]", "1:14: error: unexpected ';'; expected a type"},
        Case{"(Str, view)", "1:19: error: unexpected ')'; expected a type"}}) {
    auto r = parseWithDiags(std::string("fn f(x: ") + c.Type + ") { }\n");
    EXPECT_FALSE(r.Ok) << c.Type;
    EXPECT_NE(r.Text.find(c.Error), std::string::npos) << c.Type << "\n"
                                                       << r.Text;
  }
}
