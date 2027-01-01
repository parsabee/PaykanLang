// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: borrowed elements, `[view Str; 2]`, `view [view Str]`,
// `(view Str, int)` and `[edit int; 2]` (docs/language/09-arrays.md,
// "Borrowed elements").  An array or a tuple with such an element is a
// borrow: a parameter, a local or an argument holds it, it borrows what its
// elements name while it is used, and it copies out only what is Copyable.
// An `edit` element names a place, once, which it writes.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

const char *const kJoin =
    "import ::io;\n"
    "fn join(parts: view [view Str]) -> Str {\n"
    "  out = \"\";\n"
    "  for i in 0..parts.len() { out.concat(parts[i]); }\n"
    "  return out;\n"
    "}\n";

std::string program(const std::string &decls, const std::string &body) {
  return std::string(kJoin) + decls + "\nfn main() -> int {\n" +
         "  a = \"ab\";\n  b = \"cd\";\n" + body + "\n  return 0;\n}\n";
}

void expectOk(const std::string &decls, const std::string &body) {
  auto r = semaCheck(program(decls, body));
  EXPECT_TRUE(r.Ok) << body << "\n" << r.Diagnostics;
}

void expectError(const std::string &decls, const std::string &body,
                 const std::string &message) {
  auto r = semaCheck(program(decls, body));
  EXPECT_FALSE(r.Ok) << body;
  EXPECT_NE(r.Diagnostics.find(message), std::string::npos) << body << "\n"
                                                            << r.Diagnostics;
}

} // namespace

TEST(BorrowElements, ParametersLocalsAndArguments) {
  expectOk("fn two(ps: [view Str; 2]) -> int { return ps[0].len() + "
           "ps[1].len(); }\n"
           "fn pair(t: (view Str, int)) -> int { return t.0.len() + t.1; }",
           "  xs: [view Str; 2] = [a, b];\n"
           "  t: (view Str, int) = (a, 1);\n"
           "  s = join(xs) + join([a, \" \", b]) + join([a.clone(), b]);\n"
           "  n = two(xs) + two([b, a]) + pair(t) + pair((b, 2)) + xs.len();\n"
           "  owned: [Str; 2] = [\"x\", \"y\"];\n"
           "  s2 = join(owned);\n"
           "  io::println(s + s2 + Str(n) + a + b);");
}

TEST(BorrowElements, NestedAndInferredLocals) {
  expectOk("", "  xs: [view Str; 2] = [a, b];\n"
               "  k = xs;\n"
               "  g: [[view Str; 2]; 2] = [xs, [b, a]];\n"
               "  h = (xs, 1);\n"
               "  m = [xs, k];\n"
               "  rep: [view Str; 3] = [a; 3];\n"
               "  e: [view Str; 2] = if a.len() > 0 then xs else [b, b];\n"
               "  f: [view Str; 2] = xs;\n"
               "  io::println(join(k) + join(g[1]) + join(h.0) + join(m[0]) + "
               "join(rep) + join(e) + join(f));");
}

TEST(BorrowElements, OnlyAParameterOrALocalHoldsOne) {
  const std::string held = "its 'view' element is a borrow, which only a "
                           "parameter or a local can hold";
  expectError("struct S { names: [view Str; 2]; }", "", held);
  expectError("fn f(a: view Str) -> (view Str, int) { return (a, 1); }", "",
              held);
  expectError("fn f(o: [view Str; 2]?) {}", "", held);
  expectError("", "  o: [view Str; 2]? = None;", held);
  expectError("import ::memory as mem;",
              "  bx: mem::Box<[view Str; 2]> = mem::Box([\"x\", \"y\"]);",
              held);
  expectError("fn f(ps: [view shared Str; 2]) {}", "", "'shared'");
  expectError("fn f(ps: [view atomic int; 2]) {}", "",
              "is 'view' of an 'atomic' cell: an element borrows no cell");
  expectError("", "  let ps: [view Str; 2] = [a, b];",
              "it cannot be 'let' (nothing assigns it anyway)");
  expectError("async fn work(p: [view Str; 2]) -> int { return 1; }", "",
              "parameter 'p' of 'async fn' 'work' has type '[view Str; 2]', "
              "whose borrowed elements name what its caller holds: a task "
              "outlives the call that starts it");
  expectError("",
              "  ps: [view Str; 2] = [a, b];\n"
              "  f = fn () -> int { return ps.len(); };",
              "'ps' has type '[view Str; 2]', whose elements are borrows; a "
              "function cannot capture a borrow");
}

TEST(BorrowElements, AViewElementIsReadOnly) {
  const std::string decls = "fn ed(s: edit Str) {}\nfn own(s: Str) {}\n"
                            "fn r(parts: [view Str; 2]) -> Str { return "
                            "parts[0]; }";
  expectError(decls, "",
              "'parts[0]' is a 'view' element; it cannot be "
              "returned");
  const std::string setup = "  parts: [view Str; 2] = [a, b];\n";
  expectError(decls, setup + "  parts[0] = b;\n  io::println(parts[1]);",
              "'parts' has 'view' elements; cannot assign to them");
  expectError(decls, setup + "  s: Str = parts[0];",
              "'parts[0]' is a 'view' element; it cannot be stored, only "
              "read or passed to a 'view' parameter");
  expectError(decls, setup + "  m = move parts[0];",
              "cannot move 'parts[0]': 'parts[0]' is a 'view' element, and "
              "what it names stays with its owner");
  expectError(decls, setup + "  parts[0].concat(\"x\");",
              "'parts[0]' is a 'view' element; 'concat' is not a 'view fn'");
  expectError(decls, setup + "  parts = [b, a];",
              "cannot assign to 'parts': it has type '[view Str; 2]', whose "
              "borrowed elements name what its initializer gave, for as long "
              "as it lives");
  expectError(decls, setup + "  ed(parts[0]);",
              "'parts[0]' is a 'view' element; it cannot be passed to 'edit' "
              "parameter 's'");
  expectError(decls, setup + "  own(parts[0]);",
              "'parts[0]' is a 'view' element; it can only be passed to a "
              "'view' parameter, and parameter 1 of 'own' is not one");
  expectError(decls,
              "  t: (view Str, int) = (a, 1);\n  t.1 = 5;\n"
              "  io::println(t.0);",
              "tuples are immutable");
  expectError(decls, "  t: (view Str, int) = (a, 1);\n  u: Str = t.0;",
              "'t.0' is a 'view' element; it cannot be stored");
}

TEST(BorrowElements, CopiedOutOnlyWhenCopyable) {
  expectOk("fn ints(p: [int; 2]) -> int { return p[0]; }\n"
           "fn viewer(q: view [view int; 2]) -> int { return ints(q); }\n"
           "fn back(q: [view int; 2]) -> [int; 2] { return q; }",
           "  x = 1;\n  y = 2;\n"
           "  vs: [view int; 2] = [x, y];\n"
           "  c: [int; 2] = vs;\n"
           "  d = back(vs);\n"
           "  e: int = vs[0];\n"
           "  io::println(c[0] + d[1] + e + viewer(vs) + ints(vs));");
  const std::string copies = "an array or a tuple with borrowed elements "
                             "copies out only when they are Copyable, and "
                             "never moves";
  expectError("",
              "  ps: [view Str; 2] = [a, b];\n  d: [Str; 2] = ps;\n"
              "  io::println(d[0]);",
              "cannot copy 'ps': '[view Str; 2]' holds move-only elements "
              "('Str'); " +
                  copies);
  expectError("",
              "  x = 1;\n  t: (view int, view Str) = (x, a);\n"
              "  e: (int, Str) = t;",
              "cannot copy 't': '(view int, view Str)' holds move-only "
              "element '.1' ('Str'); " +
                  copies);
  expectError("fn owns(p: [Str; 2]) -> int { return p.len(); }\n"
              "fn viewer(p: view [view Str; 2]) -> int { return owns(p); }",
              "", "cannot copy 'p'");
  expectError("", "  ps: [view Str; 2] = [a, b];\n  m = move ps;",
              "cannot move 'ps': it has type '[view Str; 2]', whose borrowed "
              "elements name what others own; pass it on as it is");
}

TEST(BorrowElements, PassedOnAsTheyAre) {
  const std::string decls =
      "fn takes(p: [view Str; 2]) -> int { return p.len(); }\n"
      "fn viewer(p: view [view Str; 2]) -> int { return takes(p); }\n"
      "fn both(t: (view Str, Str)) -> int { return t.0.len() + t.1.len(); }";
  expectOk(decls, "  ps: [view Str; 2] = [a, b];\n"
                  "  k = ps;\n"
                  "  io::println(takes(ps) + viewer(k) + both((a, \"x\")));");
  expectError(decls,
              "  t: (view Str, Str) = (a, \"own\");\n"
              "  io::println(both(t));",
              "cannot pass on 't': '(view Str, Str)' holds element '.1' "
              "('Str') of its own, which is not Copyable; an array or a tuple "
              "with borrowed elements is copied when passed on, and never "
              "moves");
  // Each way one is passed on: a local it declares, one whose type is
  // written, an element of a literal (its type inferred or written), and a
  // new name it is destructured into.
  for (const char *use : {"  u = t;", "  u: (view Str, Str) = t;",
                          "  g = [t, t];", "  g: [(view Str, Str); 1] = [t];"})
    expectError(decls,
                std::string("  t: (view Str, Str) = (a, \"own\");\n") + use,
                "cannot pass on 't'");
  expectError(decls,
              "  t: ((view Str, Str), int) = ((a, \"own\"), 1);\n"
              "  u, n = t;",
              "cannot pass on element 0 of '((view Str, Str), int)' to 'u': "
              "'(view Str, Str)' holds element '.1' ('Str') of its own, which "
              "is not Copyable");
}

TEST(BorrowElements, WhatTheyNameIsBorrowedWhileTheyAreUsed) {
  expectError("",
              "  parts: [view Str; 2] = [a, b];\n"
              "  a.concat(\"!\");\n"
              "  io::println(parts[0]);",
              "'a' is viewed by 'parts' until 'parts' is last used; 'concat' "
              "is not a 'view fn'");
  expectError("",
              "  owned: [Str; 2] = [\"x\", \"y\"];\n"
              "  ws: [view Str; 2] = owned;\n"
              "  owned[0] = \"z\";\n"
              "  io::println(ws[0]);",
              "'owned' is viewed by 'ws' until 'ws' is last used; cannot "
              "assign to its elements");
  expectError("",
              "  t: (view Str, int) = (b, 1);\n"
              "  b = \"new\";\n"
              "  io::println(t.0);",
              "'b' is viewed by 't' until 't' is last used; it cannot be "
              "assigned");
  // A local taken from one takes on what it borrows.
  expectError("",
              "  ps: [view Str; 2] = [a, b];\n"
              "  k = ps;\n"
              "  a.concat(\"!\");\n"
              "  io::println(k[0]);",
              "'a' is viewed by 'k' until 'k' is last used");
  // So does one an annotation declares, while another views it too, and
  // a conditional's: each branch's.
  for (const char *place : {"a", "b"})
    expectError("",
                "  xs: [view Str; 2] = [a, a];\n"
                "  g: [[view Str; 2]; 1] = [xs];\n"
                "  e: [view Str; 2] = if a.len() > 0 then xs else [b, b];\n"
                "  f: [view Str; 2] = xs;\n"
                "  io::println(f[1] + g[0][0]);\n"
                "  " +
                    std::string(place) +
                    ".concat(\"!\");\n"
                    "  io::println(e[0]);",
                "'" + std::string(place) +
                    "' is viewed by 'e' until 'e' is "
                    "last used");
  // A literal in a literal borrows what its elements name.
  expectError("",
              "  g: [[view Str; 2]; 2] = [[a, b], [b, b]];\n"
              "  a.concat(\"!\");\n"
              "  io::println(g[1][0]);",
              "'a' is viewed by 'g' until 'g' is last used");
  // Once the last use has passed, nothing is.
  expectOk("", "  parts: [view Str; 2] = [a, b];\n"
               "  io::println(parts[0]);\n"
               "  a.concat(\"!\");\n"
               "  b = \"new\";");
}

// A borrow of a borrow borrows what that one does: `v2` views `a` through
// `v1`, whose last use has passed.
TEST(BorrowElements, AViewOfAViewLocalBorrowsWhatItViews) {
  expectError("",
              "  v1: view Str = a;\n"
              "  v2: view Str = v1;\n"
              "  a.concat(\"!\");\n"
              "  io::println(v2);",
              "'a' is viewed by 'view' local 'v2' until 'v2' is last used; "
              "'concat' is not a 'view fn'");
}

TEST(BorrowElements, NotShownComparedOrCloned) {
  const std::string setup = "  ps: [view Str; 2] = [a, b];\n"
                            "  qs: [view Str; 2] = [b, a];\n";
  expectError("", setup + "  io::println(ps);",
              "type argument 1 of 'io::println' cannot be '[view Str; 2]': "
              "its borrowed elements are held only by a parameter or a local");
  expectError("", setup + "  z = ps == qs;",
              "operator '==' is not defined for type '[view Str; 2]': an "
              "array or a tuple with borrowed elements is not Equatable: "
              "compare its elements");
  expectError("", setup + "  c = ps.clone();",
              "'[view Str; 2]' is not Cloneable: an array or a tuple with "
              "borrowed elements is not Cloneable: copy its elements out");
}

TEST(BorrowElements, ATypeParameterNeverStandsForOne) {
  expectError("fn id<T>(x: T) -> T { return x; }",
              "  ps: [view Str; 2] = [a, b];\n  i = id(ps);",
              "type argument 1 of 'id' cannot be '[view Str; 2]'");
  expectError("import ::memory as mem;",
              "  ps: [view Str; 2] = [a, b];\n  bx = mem::Box(ps);",
              "type argument 1 of 'mem::Box' cannot be '[view Str; 2]'");
  // The parameter says where the borrow is, and a literal takes its modes
  // from it.
  expectOk("fn count<T>(xs: view [view T]) -> int { return xs.len(); }\n"
           "fn firstOf<T is Showable>(xs: view [view T]) -> Str { return "
           "xs[0].toString(); }",
           "  io::println(count([a, b, a]) + count([1, 2]));\n"
           "  io::println(firstOf([b, a]));\n"
           "  io::println(a + b);");
}

TEST(BorrowElements, DestructuringBorrowsOrCopies) {
  // A new name for a borrowed element borrows what it names, and only that.
  expectOk("", "  t: (view Str, view Str, int) = (a, b, 1);\n"
               "  s, u, n = t;\n"
               "  io::println(s);\n"
               "  a.concat(\"?\");\n"
               "  io::println(u);\n"
               "  io::println(n);");
  expectError("",
              "  t: (view Str, view Str, int) = (a, b, 1);\n"
              "  s, u, n = t;\n"
              "  b.concat(\"!\");\n"
              "  io::println(u);",
              "'b' is viewed by 'view' local 'u' until 'u' is last used");
  expectError("",
              "  t: (view Str, int) = (a, 1);\n"
              "  x: Str, _ = t;",
              "cannot copy element 0 of '(view Str, int)' into 'x': it is a "
              "'view' element, and 'Str' is not Copyable; a new name borrows "
              "it");
  expectError("",
              "  t: (view Str, Str) = (a, \"x\");\n"
              "  _, v = t;",
              "cannot copy element 1 of '(view Str, Str)' into 'v': 'Str' is "
              "not Copyable, and a tuple with borrowed elements gives up "
              "nothing (it never moves)");
  expectOk("", "  x = 1;\n"
               "  t: (view int, Str) = (x, \"y\");\n"
               "  m = 0;\n"
               "  m, _ = t;\n"
               "  io::println(m + t.1.len());");
}

TEST(BorrowElements, ARepeatedViewViewsOnePlace) {
  expectOk("", "  rep: [view Str; 3] = [a; 3];\n  io::println(join(rep));");
}

TEST(BorrowElements, NoParallelForUse) {
  expectError("",
              "  ps: [view Str; 2] = [a, b];\n"
              "  total = 0;\n"
              "  parallel for i in 0..2 { total += ps[i].len(); }",
              "cannot be used in a 'parallel for' body");
}

// -- `edit` elements: each names a place, which it writes.

namespace {

const char *const kEditDecls =
    "struct P { x: int; name: Str; }\n"
    "class Box { v: int; s: Str; }\n"
    "fn mk() -> int { return 3; }\n"
    "fn bump(xs: [edit int; 2]) { xs[0] = xs[0] + 1; }\n"
    "fn grow(ss: edit [edit Str]) { ss[0].concat(\"!\"); }\n"
    "fn setAll(t: (edit Str, edit int)) { t.0 = \"set\"; t.1 = 42; }\n"
    "fn both(x: [edit int; 2], y: [edit int; 2]) {}\n"
    "fn one(x: edit int, y: [edit int; 2]) {}\n"
    "fn rd(x: int, y: [edit int; 2]) {}\n";

const char *const kInts = "  x = 1;\n  y = 2;\n";

} // namespace

TEST(BorrowElements, EditElementsNamePlaces) {
  expectOk("struct P { x: int; name: Str; }\n"
           "class Box { v: int; s: Str; }\n"
           "fn bump(xs: [edit int; 2]) { xs[0] = xs[0] + 1; }\n"
           "fn grow(ss: edit [edit Str]) { ss[0].concat(\"!\"); }\n"
           "fn setAll(t: (edit Str, edit int)) { t.0 = \"set\"; t.1 = 42; }\n"
           "fn twice(n: edit int) { n = n * 2; }",
           std::string(kInts) +
               "  bump([x, y]);\n"
               "  xs: [int; 2] = [1, 2];\n"
               "  bump([xs[0], xs[1]]);\n"
               "  p = P(1, \"p\");\n"
               "  bx = Box(5, \"bx\");\n"
               "  bump([p.x, bx.v]);\n"
               "  k = 0;\n"
               "  setAll((a, k));\n"
               "  grow([a, b]);\n"
               "  es: [edit int; 2] = [x, y];\n"
               "  es[0] = 100;\n"
               "  twice(es[1]);\n"
               "  bump(es);\n"
               "  t: (edit Str, int) = (b, 5);\n"
               "  t.0 = \"t\";\n"
               "  t.0.concat(\"?\");\n"
               "  nested: [edit [int; 2]; 1] = [xs];\n"
               "  nested[0][1] = 5;\n"
               "  again: [edit [edit int; 2]; 1] = [es];\n"
               "  again[0][1] = 9;\n"
               "  io::println(Str(x + y + k + p.x + xs[1]) + a + b);");
}

TEST(BorrowElements, AnEditElementNamesItsPlaceOnce) {
  const std::string once = "an 'edit' element is the one name of its place "
                           "while it is borrowed";
  expectError(kEditDecls, std::string(kInts) + "  bump([x, x]);",
              "'x' is named by 'edit' element 0; it cannot also be named by "
              "'edit' element 1; " +
                  once);
  expectError(kEditDecls,
              std::string(kInts) + "  zs: [int; 2] = [1, 2];\n"
                                   "  bump([zs[x], zs[y]]);",
              "'zs' is named by 'edit' element 0; it cannot also be named "
              "by 'edit' element 1");
  expectError(kEditDecls,
              "  p = P(1, \"q\");\n  ps: [edit int; 2] = [p.x, p.x];",
              "'p.x' is named by 'edit' element 0");
  expectError(kEditDecls, "  x = 1;\n  es: [edit int; 2] = [x; 2];",
              "an 'edit' element names its place once: '[x; 2]' would name "
              "it 2 times");
  expectError(kEditDecls,
              std::string(kInts) + "  es: [edit int; 2] = [x, y];\n"
                                   "  both(es, es);",
              "'es' is passed to parameter 1; it cannot also be passed to "
              "parameter 2");
  expectError(kEditDecls, std::string(kInts) + "  one(x, [x, y]);",
              "'x' is passed to 'edit' parameter 'x'; it cannot also be "
              "named by 'edit' element 0 of argument 2");
  // A parameter by value is a copy, made before the call.
  expectOk(kEditDecls, std::string(kInts) + "  rd(x, [x, y]);");
  expectError(kEditDecls,
              std::string(kInts) + "  es: [edit int; 2] = [x, y];\n"
                                   "  rd(x, es);",
              "'x' is borrowed by 'es' until 'es' is last used; it cannot be "
              "used before then");
  expectError(kEditDecls,
              std::string(kInts) + "  es: [edit int; 2] = [x, y];\n"
                                   "  f: [edit int; 2] = es;\n"
                                   "  es[0] = 3;\n  f[0] = 4;",
              "'es' is borrowed by 'f' until 'f' is last used; it cannot be "
              "used before then");
}

TEST(BorrowElements, AnEditElementNamesAWritablePlace) {
  expectError(kEditDecls, "  x = 1;\n  bump([x, 5]);",
              "'edit' element 1 of '[edit int; 2]' must name a variable or "
              "a field");
  expectError(kEditDecls, "  x = 1;\n  bump([mk(), x]);",
              "'edit' element 0 of '[edit int; 2]' must name a variable or "
              "a field");
  expectError(kEditDecls, "  let c = 1;\n  y = 2;\n  bump([c, y]);",
              "'c' is declared with 'let' and cannot be named by an 'edit' "
              "element");
  expectError(std::string(kEditDecls) +
                  "fn viaView(v: view int) { w = 1; bump([v, w]); }",
              "",
              "'v' is a 'view' parameter; it cannot be named by an 'edit' "
              "element");
  expectError(kEditDecls,
              std::string(kInts) + "  vl: view int = x;\n  bump([vl, y]);",
              "'vl' is a 'view' local; it cannot be named by an 'edit' "
              "element");
  expectError(kEditDecls,
              std::string(kInts) + "  vs: [view int; 2] = [x, y];\n"
                                   "  es: [edit int; 2] = [vs[0], y];",
              "'vs[0]' is a 'view' element; it cannot be named by an 'edit' "
              "element");
  expectError(kEditDecls, "  c: atomic int = 1;\n  es: [edit int; 1] = [c];",
              "'c' is 'atomic': it has no address and cannot be named by an "
              "'edit' element");
  expectError(kEditDecls,
              "  m: mutex Box = Box(1, \"a\");\n  es: [edit Box; 1] = [m];",
              "'m' is a 'mutex Box': reach its contents in");
  expectError(kEditDecls, "  x = 1.5;\n  y = 2;\n  bump([x, y]);",
              "array literal element of type 'float' does not match the "
              "element type 'int' of '[edit int; 2]'");
  expectError("class Animal { n: int; }\nclass Dog extn Animal;",
              "  d = Dog(1);\n  an: [edit Animal; 1] = [d];",
              "'edit' element 0 of '[edit Animal; 1]' has type 'Animal', but "
              "what it names has type 'Dog'");
  expectOk("struct Q { v: int; }\n"
           "impl Q { fn poke() { es: [edit Q; 1] = [self]; es[0].v = 1; } }",
           "");
  expectError("struct Q { v: int; }\n"
              "impl Q { view fn peek() { es: [edit Q; 1] = [self]; } }",
              "",
              "'self' is read-only in 'view fn peek'; it cannot be named by "
              "an 'edit' element");
  // An `edit` element is its place's address, whatever the place holds.
  expectOk("fn rows(r: [edit [[int; 128]; 128]; 2]) {}", "");
  expectError("fn f(bs: [edit shared Str; 1]) {}", "",
              "a borrow carries no qualifier");
  expectError("fn f(cs: [edit atomic int; 1]) {}", "",
              "is 'edit' of an 'atomic' cell: an element borrows no cell");
}

TEST(BorrowElements, AnEditElementStaysWithItsOwner) {
  const std::string setup = "  ss: [edit Str; 2] = [a, b];\n";
  expectError("", setup + "  s = ss[0];",
              "cannot copy 'ss[0]' (a unique 'Str')");
  expectError("", setup + "  s = move ss[0];",
              "cannot move 'ss[0]': 'ss[0]' is an 'edit' element, and what it "
              "names stays with its owner");
  expectError("", setup + "  ss = [b, a];",
              "cannot assign to 'ss': it has type '[edit Str; 2]', whose "
              "borrowed elements name what its initializer gave, for as long "
              "as it lives");
  expectError("", setup + "  io::println(ss);",
              "type argument 1 of 'io::println' cannot be '[edit Str; 2]'");
  expectError("", setup + "  f = fn () -> int { return ss.len(); };",
              "'ss' has type '[edit Str; 2]', whose elements are borrows; a "
              "function cannot capture a borrow");
  expectError("async fn work(p: [edit int; 2]) -> int { return 1; }", "",
              "parameter 'p' of 'async fn' 'work' has type '[edit int; 2]'");
  // The elements are written where they are, so an `edit` slice takes
  // them held as it holds them.
  expectError("fn w(xs: edit [int]) { xs[0] = 5; }",
              std::string(kInts) + "  vs: [view int; 2] = [x, y];\n  w(vs);",
              "argument 1 of 'w' has type '[view int; 2]', but 'edit' "
              "parameter 'xs' has type '[int]'");
  expectError("fn w(xs: edit [int]) { xs[0] = 5; }",
              std::string(kInts) + "  es: [edit int; 2] = [x, y];\n  w(es);",
              "argument 1 of 'w' has type '[edit int; 2]', but 'edit' "
              "parameter 'xs' has type '[int]'");
  expectError("fn w(xs: edit [view int]) {}",
              "  ys: [int; 2] = [1, 2];\n  w(ys);",
              "argument 1 of 'w' has type '[int; 2]', but 'edit' parameter "
              "'xs' has type '[view int]'");
}

// A `view` of `edit` elements only reads what they name.
TEST(BorrowElements, AViewOfEditElementsOnlyReads) {
  const std::string decls = "fn twice(n: edit int) { n = n * 2; }\n";
  expectError(decls + "fn f(t: view (edit int, int)) { twice(t.0); }", "",
              "'t' is a 'view' parameter; its 'edit' elements cannot be passed "
              "to 'edit' parameter 'n'");
  expectError(decls + "fn g(es: view [edit int]) { twice(es[0]); }", "",
              "'es' is a 'view' parameter; its 'edit' elements cannot be "
              "passed to 'edit' parameter 'n'");
  expectError(decls + "fn g(es: view [edit int; 2]) { twice(es[0]); }", "",
              "'es' is a 'view' parameter; its 'edit' elements cannot be "
              "passed to 'edit' parameter 'n'");
  expectError("fn g(es: view [edit int; 2]) { y: edit int = es[1]; }", "",
              "'es' is a 'view' parameter; its 'edit' elements cannot be "
              "named by 'edit' local 'y'");
  expectError("fn g(es: view [edit int; 2]) { b: [edit int; 1] = [es[1]]; }",
              "",
              "'es' is a 'view' parameter; its 'edit' elements cannot be "
              "named by an 'edit' element");
  expectError(decls + "fn h(t: view (edit int, int)) { t.0 = 1; }", "",
              "'t' is a 'view' parameter; cannot assign to its element '.0'");
  expectOk(decls + "fn k(t: (edit int, int)) { twice(t.0); t.0 = t.1; }\n"
                   "fn m(es: [edit int; 2]) { twice(es[1]); }",
           std::string(kInts) +
               "  t: (edit int, int) = (x, 1);\n  k(t);\n"
               "  inner: [edit int; 1] = [t.0];\n  inner[0] = 2;");
}

TEST(BorrowElements, EditElementsCopyOutWhenCopyable) {
  expectOk("struct P { x: int; name: Str; }\n"
           "fn sum(xs: view [int]) -> int { return xs[0]; }\n"
           "fn first(xs: [edit int; 2]) -> [int; 2] { return xs; }\n"
           "fn arr(q: [int; 2]) -> int { return q[0]; }\n"
           "fn fwd(xs: edit [edit int]) -> int { return sum(xs); }",
           std::string(kInts) +
               "  es: [edit int; 2] = [x, y];\n"
               "  d: [int; 2] = es;\n"
               "  n = sum(es) + arr(es) + fwd(es) + first(es)[1] + es[0];\n"
               "  o: [int; 2]? = es;\n"
               "  ss: [edit Str; 2] = [a, b];\n"
               "  vs: [view Str; 2] = ss;\n"
               "  j = join(ss) + join(vs);\n"
               "  p = P(4, \"p\");\n"
               "  tp: (edit int, edit Str) = (p.x, p.name);\n"
               "  q: (int, view Str) = tp;\n"
               "  io::println(Str(n + d[0] + q.0) + q.1 + j);");
  const std::string setup = "  ss: [edit Str; 2] = [a, b];\n";
  expectError("", setup + "  d: [Str; 2] = ss;",
              "cannot copy 'ss': '[edit Str; 2]' holds move-only elements "
              "('Str'); an array or a tuple with borrowed elements copies out "
              "only when they are Copyable, and never moves");
  expectError("fn take(q: [Str; 2]) {}", setup + "  take(ss);",
              "cannot copy 'ss': '[edit Str; 2]' holds move-only elements");
  expectError("struct P { x: int; name: Str; }",
              "  p = P(1, \"n\");\n"
              "  tp: (edit int, edit Str) = (p.x, p.name);\n"
              "  q: (int, Str) = tp;",
              "cannot copy 'tp': '(edit int, edit Str)' holds move-only "
              "element '.1' ('Str')");
  // What a `view` of them names stays borrowed while it is used.
  expectError("",
              setup + "  vs: [view Str; 2] = ss;\n  a.concat(\"!\");\n"
                      "  io::println(vs[0]);",
              "'a' is viewed by 'vs' until 'vs' is last used; 'concat' is not "
              "a 'view fn'");
  expectError("",
              setup + "  vs: [view Str; 2] = ss;\n  ss[0] = \"q\";\n"
                      "  io::println(vs[0]);",
              "'ss' is viewed by 'vs' until 'vs' is last used; cannot assign "
              "to its elements");
}

TEST(BorrowElements, EditElementsInAParallelFor) {
  expectOk("", std::string(kInts) +
                   "  es: [edit int; 2] = [x, y];\n"
                   "  parallel for i in 0..2 { es[i] = es[i] * 10; }\n"
                   "  io::println(Str(x + y));");
  expectError("",
              std::string(kInts) + "  es: [edit int; 2] = [x, y];\n"
                                   "  parallel for i in 0..2 { es[0] = i; }",
              "'es' is written in a 'parallel for' body at an index other "
              "than the loop's variable 'i'");
  expectError("",
              std::string(kInts) + "  t: (edit int, edit int) = (x, y);\n"
                                   "  parallel for i in 0..2 { t.0 = i; }",
              "'t' is written in a 'parallel for' body");
  expectError("fn bump(xs: [edit int; 2]) { xs[0] = 1; }",
              std::string(kInts) + "  parallel for i in 0..2 { bump([x, y]); }",
              "'x' is named by an 'edit' element in a 'parallel for' body");
}
