// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: arrays, `[T; n]`, and slices, `view [T]` / `inout [T]`
// (docs/language/09-arrays.md).  An array is a value wherever one may be, of
// scalars, enums, references, values and other arrays; a slice is a `view` or
// `inout` parameter's type only.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

std::string wrapMain(const std::string &body) {
  return "import ::io; enum Color { Red, Green }\nfn main() -> int {\n" + body +
         "\n  return 0;\n}\n";
}

void expectOk(const std::string &body) {
  auto r = semaCheck(wrapMain(body));
  EXPECT_TRUE(r.Ok) << body << "\n" << r.Diagnostics;
}

void expectError(const std::string &source, const std::string &message) {
  auto r = semaCheck(source);
  EXPECT_FALSE(r.Ok) << source;
  EXPECT_NE(r.Diagnostics.find(message), std::string::npos) << source << "\n"
                                                            << r.Diagnostics;
}

void expectBodyError(const std::string &body, const std::string &message) {
  expectError(wrapMain(body), message);
}

} // namespace

TEST(FixedArray, LocalsOfScalarsAndEnums) {
  expectOk(
      "  xs: [int; 3] = [1, 2, 3];\n"
      "  fs: [float; 2] = [1, 2.5];\n" // an int element is promoted
      "  bs: [bool; 1] = [True];\n"
      "  cs: [char; 2] = ['a', 'b'];\n"
      "  es: [Color; 2] = [Color::Red, Color::Green];\n"
      "  grid: [[int; 3]; 2] = [[1, 2, 3], [4, 5, 6]];\n"
      "  row = grid[1];\n"
      "  n: int = row[2] + xs[0] + grid[0][1] + xs.len() + grid[1].len();\n"
      "  ys = xs;\n"
      "  ys[0] = n;\n"
      "  xs = ys;\n"
      "  grid[0] = row;\n"
      "  v: view = xs;\n"
      "  first = v[0];\n"
      "  r: inout = xs;\n"
      "  r[1] = first;");
}

TEST(FixedArray, LiteralsHaveTheArraysLengthAndElementType) {
  expectBodyError("  xs: [int; 3] = [1, 2];",
                  "array literal has 2 element(s), but '[int; 3]' has 3");
  expectBodyError("  xs: [int; 2] = [1, \"a\"];",
                  "array literal element of type 'Str' does not match the "
                  "element type 'int' of '[int; 2]'");
  expectBodyError("  g: [[int; 2]; 2] = [[1, 2], [3]];",
                  "array literal has 1 element(s), but '[int; 2]' has 2");
  // Two different lengths are two types.
  expectBodyError("  a: [int; 2] = [1, 2];\n  b: [int; 3] = a;",
                  "initializer of type '[int; 2]' does not match declared type "
                  "'[int; 3]'");
  // Without a slot, a literal has its elements' count and type.
  expectOk("  a = [1, 2];\n  b: [int; 2] = a;\n  g = [a, [3, 4]];\n"
           "  h: [[int; 2]; 2] = g;");
  expectBodyError("  a = [1, 2.5];\n  b: [int; 2] = a;",
                  "initializer of type '[float; 2]' does not match declared "
                  "type '[int; 2]'");
  expectBodyError("  a = [[1, 2], [3, 4]];\n  b: [int; 4] = a;",
                  "initializer of type '[[int; 2]; 2]' does not match declared "
                  "type '[int; 4]'");
}

TEST(FixedArray, ConstantIndexesAreChecked) {
  expectBodyError("  xs: [int; 3] = [1, 2, 3];\n  y = xs[3];",
                  "index 3 is out of bounds for '[int; 3]' (its indexes are 0 "
                  "to 2)");
  expectBodyError("  xs: [int; 3] = [1, 2, 3];\n  xs[-1] = 0;",
                  "index -1 is out of bounds for '[int; 3]'");
  expectBodyError("  xs: [int; 3] = [1, 2, 3];\n  y = xs[True];",
                  "array index must be 'int', got 'bool'");
}

TEST(FixedArray, ElementsArePartOfTheValue) {
  expectBodyError("  let xs: [int; 2] = [1, 2];\n  xs[0] = 5;",
                  "'xs' is declared with 'let'; its elements are part of its "
                  "value and cannot be assigned");
  expectBodyError("  let g: [[int; 2]; 2] = [[1, 2], [3, 4]];\n  g[1][0] = 5;",
                  "'g' is declared with 'let'");
  expectBodyError("  xs: [int; 2] = [1, 2];\n  v: view = xs;\n  v[0] = 5;",
                  "'v' is a 'view' local; cannot assign to its elements");
  expectBodyError("  xs: [int; 2] = [1, 2];\n  xs[0] = 1.5;",
                  "cannot assign value of type 'float' to array of 'int'");
}

// A fixed-size array has `len()`, and `==` and `equals` (Equatable) when its
// elements do, with an array of its own length.
TEST(FixedArray, HasLenAndEquality) {
  expectBodyError("  xs: [int; 2] = [1, 2];\n  xs.first();",
                  "'[int; 2]' has no method 'first' with these arguments (a "
                  "fixed-size array has 'len()' and 'equals')");
  expectOk("  xs: [int; 2] = [1, 2];\n  ys: [int; 2] = [1, 2];\n"
           "  b = xs == ys and xs.equals(ys) and xs != [2, 1];");
  expectBodyError("  xs: [int; 2] = [1, 2];\n  ys: [int; 3] = [1, 2, 3];\n"
                  "  b = xs == ys;",
                  "operands of '==' have mismatched types '[int; 2]' and "
                  "'[int; 3]'");
}

// A parameter in every mode and a result can be a fixed-size array; a
// literal argument or result takes the slot's type.
TEST(FixedArray, ParametersAndResults) {
  auto r = semaCheck(R"(
    fn total(xs: view [int; 3]) -> int { return xs[0] + xs[1] + xs[2]; }
    fn twice(xs: [int; 3]) -> [int; 3] {
      xs[0] = xs[0] * 2;
      return xs;
    }
    fn zero(xs: inout [int; 3]) { xs = [0, 0, 0]; }
    fn unit() -> [[float; 2]; 2] { return [[1, 0], [0, 1]]; }
    class C { n: int; }
    impl C {
      fn __init__(xs: view [int; 3]) { self.n = total(xs); }
      view fn row(i: int) -> [int; 3] { return [i, self.n, i]; }
    }
    fn main() -> int {
      xs: [int; 3] = [1, 2, 3];
      ys = twice(xs);
      zero(ys);
      c = C([4, 5, 6]);
      zs: [int; 3] = c.row(total(xs));
      return total(twice([1, 1, 1])) + int(unit()[1][1]) + c.row(1)[0];
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  expectError("fn f(xs: [int; 3]) {}\n"
              "fn main() -> int { f([1, 2]); return 0; }",
              "array literal has 2 element(s), but '[int; 3]' has 3");
  expectError("fn f(xs: view [int; 3]) { xs[0] = 1; }\n"
              "fn main() -> int { return 0; }",
              "'xs' is a 'view' parameter; cannot assign to its elements");
  expectError("fn f() -> view [int; 2] { return [1, 2]; }\n"
              "fn main() -> int { return 0; }",
              "a 'view' result must be part of 'self' or of a 'view' or "
              "'inout' parameter");
  expectError("native fn f(xs: [int; 2]) = \"pk_f\";\n"
              "fn main() -> int { return 0; }",
              "'[int; 2]' cannot cross into C");
}

// A field is part of its object: changed only where the object can be, and
// assigned by `__init__` like any other.
TEST(FixedArray, Fields) {
  auto r = semaCheck(R"(
    class Grid { cells: [[int; 3]; 2]; tags: [Str; 2]; }
    impl Grid {
      fn set(c: int, v: int) { self.cells[1][c] = v; }
      view fn at(c: int) -> int { return self.cells[1][c]; }
    }
    class Box<T> { xs: [T; 2]; }
    fn total(xs: view [int; 3]) -> int { return xs[0] + xs[1] + xs[2]; }
    fn main() -> int {
      g = Grid([[1, 2, 3], [4, 5, 6]], ["a", "b"]);
      g.cells[0] = [7, 8, 9];
      g.tags = [g.tags[1].clone(), "c"];
      b = Box<int>([1, 2]);
      return total(g.cells[1]) + g.at(0) + b.xs[1] + g.tags[0].len();
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  expectError("class G { c: [int; 2]; }\n"
              "impl G { view fn f() { self.c[0] = 1; } }\n"
              "fn main() -> int { return 0; }",
              "'self' is read-only in 'view fn f'; cannot assign to its "
              "elements");
  expectError("class G { c: [int; 2]; }\n"
              "fn f(g: view G) { g.c[1] = 1; }\n"
              "fn main() -> int { return 0; }",
              "'g' is a 'view' parameter; cannot assign to its elements");
  expectError("class G { c: [int; 2]; n: int; }\n"
              "impl G { fn __init__() { self.n = 1; } }\n"
              "fn main() -> int { return 0; }",
              "field 'c' of class 'G' is not assigned on every path through "
              "'__init__'");
}

// A borrowed result of an array is one of any other type (#524): part of
// `self` or of a `view` or `inout` parameter, read through a `view` local or
// written through an `inout` one, for a function, a method and a trait's
// requirement.
TEST(FixedArray, BorrowedResults) {
  auto r = semaCheck(R"(
    fn row(m: view [[int; 3]; 2], i: int) -> view [int; 3] { return m[i]; }
    fn rowMut(m: inout [[int; 3]; 2], i: int) -> inout [int; 3] { return m[i]; }
    trait Rows { view fn r() -> view [int; 3]; fn w() -> inout [int; 3]; }
    class G is Rows {
      cells: [int; 3];
      view fn r() -> view [int; 3] { return self.cells; }
      fn w() -> inout [int; 3] { return self.cells; }
    }
    fn through<T is Rows>(t: inout T) -> int {
      x: inout = t.w();
      x[0] = 1;
      return t.r()[0];
    }
    fn main() -> int {
      m = [[1, 2, 3], [4, 5, 6]];
      v: view = row(m, 1);
      n = v[0];
      w: inout = rowMut(m, 0);
      w[1] = n;
      g = G([7, 8, 9]);
      return through(g) + g.r()[2];
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  expectError("fn f(xs: [int; 2]) -> view [int; 2] { return xs; }\n"
              "fn main() -> int { return 0; }",
              "'xs' is a copy: a 'view' result must be part of 'self' or of "
              "a 'view' or 'inout' parameter");
  expectError("fn f(xs: view [int; 2]) -> inout [int; 2] { return xs; }\n"
              "fn main() -> int { return 0; }",
              "'xs' is a 'view' parameter; it cannot be returned 'inout'");
  expectError("fn f(xs: inout [int; 2]) -> view [int; 2] { return xs; }\n"
              "fn main() -> int {\n  a = [1, 2];\n  v: view = f(a);\n"
              "  a[0] = 5;\n  return v[0];\n}\n",
              "'a' is viewed by 'view' local 'v' until 'v' is last used; "
              "cannot assign to its elements");
}

// An array is a value wherever one may be (#521, #541): a struct's or a
// variant's field, a tuple element, an optional, a result's value, a type
// argument and a conditional's arms.  It does not convert to `Obj`, so it is
// no arm of a match on one.
TEST(FixedArray, AnArrayIsAValueWhereverOneMayBe) {
  auto r = semaCheck(R"(
    import ::memory as mem;
    struct P { a: [int; 2]; t: (int, [Str; 2]); o: [int; 2]?; }
    enum Sh { Tri(sides: [int; 3]), Dot }
    class Err is Raisable { view fn message() -> Str => "e"; }
    struct Pair<A, B> { a: A; b: B; }
    fn id<T>(x: T) -> T { return x; }
    fn pick(c: bool) -> [int; 2] ! Err {
      if c { return [1, 2]; }
      raise Err();
    }
    fn main() -> int {
      p = P([1, 2], (3, ["a", "b"]), None);
      p.a[0] = 5;
      s = Sh::Tri([3, 4, 5]);
      match s { x: view Tri { p.a[1] = x.sides[2]; } Dot { } }
      t = (1, [2, 3]);
      n, arr = t;
      o: [int; 2]? = [1, 2];
      match o { v: [int; 2] { n = v[1]; } None { } }
      q = Pair(1, [1, 2]);
      b = mem::Box([4, 5]);
      ys = id([6, 7]);
      c = if n > 1 then [1, 2] else ys;
      k: [int; 2] = if n > 1 then arr else [3, 4];
      match pick(n > 1) { v: [int; 2] { n = v[0]; } !e: Err { } }
      return p.a[0] + t.1[0] + q.b[0] + b.get()[1] + c[0] + k[1] + n;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  expectBodyError("  o: Obj = \"o\";\n  match o { xs: [int; 2] { } _ { } }",
                  "match arm type must be a class type");
  expectBodyError("  o: Obj = [1, 2];",
                  "initializer of type '[int; 2]' does not match declared type "
                  "'Obj'");
}

// A requirement takes a slice and an array and returns an array, as a
// method does (#513): a class meets it, and is called through a bound.  A
// slice is a borrow's only, there as anywhere.
TEST(FixedArray, ARequirementTakesAndReturnsArrays) {
  auto r = semaCheck(R"(
    trait S {
      view fn f(xs: view [int]) -> int;
      view fn g(a: [int; 3]) -> int;
      view fn h() -> [int; 3];
      fn put(xs: inout [int]);
    }
    trait Of<Q> { view fn of(xs: view [Q]) -> [Q; 2]; }
    class C is S & Of<int> {
      view fn f(xs: view [int]) -> int => xs[0];
      view fn g(a: [int; 3]) -> int => a[1];
      view fn h() -> [int; 3] => [1, 2, 3];
      fn put(xs: inout [int]) { xs[0] = 4; }
      view fn of(xs: view [int]) -> [int; 2] => [xs[0], xs[1]];
    }
    fn use<T is S>(t: inout T) -> int {
      a = t.h();
      t.put(a);
      return t.f(a) + t.g(t.h());
    }
    fn main() -> int {
      c = C();
      return use(c) + c.of([5, 6])[1];
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  expectError("trait S { view fn f(xs: [int]) -> int; }\n"
              "fn main() -> int { return 0; }",
              "parameter 'xs' of method 'f' of trait 'S' has type '[int]': a "
              "slice can only be a 'view' or 'inout' parameter, and an array "
              "has a length ('[int; 3]')");
  expectError("trait S<Q> { view fn f(xs: [Q]) -> int; }\n"
              "fn main() -> int { return 0; }",
              "parameter 'xs' of method 'f' of trait 'S' has type '[Q]': a "
              "slice can only be a 'view' or 'inout' parameter, and an array "
              "has a length ('[Q; 3]')");
  // A class's method is compared with it: a slice is not an array.
  expectError("trait S { view fn f(xs: view [int]) -> int; }\n"
              "class C is S { view fn f(xs: view [int; 3]) -> int => xs[0]; }\n"
              "fn main() -> int { return 0; }",
              "'view fn f(view [int; 3]) -> int' of class 'C' does not match "
              "'view fn f(view [int]) -> int' of trait 'S'");
}

// Finding 64: a slice type where no parameter takes it suggests a length
// ('[int; 3]'), wherever it is written.
TEST(FixedArray, ASliceTypeSuggestsALength) {
  const std::string length = "has type '[int]': a slice can only be a 'view' "
                             "or 'inout' parameter, and an array has a length "
                             "('[int; 3]')";
  expectError("struct P { a: [int]; }\nfn main() -> int { return 0; }",
              "field 'a' in struct 'P' " + length);
  expectError("struct Q<T> { a: T; b: [int]; }\n"
              "fn main() -> int { q = Q(1, 2); return 0; }",
              "field 'b' in struct 'Q<int>' " + length);
  expectError("enum E { A(a: [int]), B }\nfn main() -> int { return 0; }",
              "field 'a' in variant 'A' of enum 'E' " + length);
  expectBodyError("  t: ([int], int) = ([1], 2);",
                  "variable 't' element 0 " + length);
  expectError("struct S { t: (int, [int]); }\nfn main() -> int { return 0; }",
              "field 't' in struct 'S' element 1 " + length);
  expectError("class C { a: [int]; }\nfn main() -> int { return 0; }",
              "field 'a' in class 'C' " + length);
  expectBodyError("  xs: [int] = [1];", "variable 'xs' " + length);
  expectError("fn f() -> [int] { return [1]; }\nfn main() -> int { return 0; }",
              length);
  expectBodyError("  o: [int]? = None;", "variable 'o' " + length);
  expectBodyError("  t: ([int]?, int)? = None;",
                  "variable 't' element 0 " + length);
  expectBodyError("  b: mem::Box<[int]> = None;", length);
}

// A slice is reached only through its parameter: it is no value of a local,
// a tuple, a conditional or a type argument.
TEST(FixedArray, ASliceIsNoValue) {
  const std::string noValue = "a slice ('[int]') can only be indexed, "
                              "measured with 'len()' or passed to a 'view' "
                              "or 'inout' array parameter";
  const auto inF = [](const std::string &body) {
    return "fn id<T>(x: T) -> T { return x; }\n"
           "fn f(xs: view [int], ys: view [int]) {\n" +
           body + "\n}\nfn main() -> int { return 0; }\n";
  };
  expectError(inF("  t = (xs, 1);"), "tuple element 0: " + noValue);
  expectError(inF("  c = if True then xs else ys;"),
              "a conditional expression: " + noValue);
  expectError(inF("  z = id(xs);"), "type argument 1 of 'id': " + noValue);
  expectError(inF("  z = xs;"), "variable 'z': " + noValue);
  expectError(inF("  a = [xs, ys];"), "an array element: " + noValue);
}

// An element is a reference like any other: a view of the array is a view
// of its elements, a `let` array fixes which objects its elements name and
// not what those objects hold, and an element is not an `inout` place yet.
TEST(FixedArray, ElementsOfReferenceTypes) {
  auto r = semaCheck(R"(
    class P { x: int; }
    fn names() -> [Str; 2] { return ["a", "b"]; }
    fn main() -> int {
      ss: [Str; 3] = ["a", names()[1], "c" + "d"];
      ps: [P; 2] = [P(1), P(2)];
      ps[1].x = ps[0].x;
      let fixed: [P; 1] = [P(3)];
      ps[0].x = fixed[0].x;
      os: [Str?; 2] = [None, ss[0].clone()];
      ts: [(int, Str); 1] = [(1, "one")];
      grid: [[Str; 2]; 2] = [[ss[0].clone(), ss[1].clone()], names()];
      return ss[2].len() + grid[1][0].len() + ts[0].0;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // The object an element holds is its own: `let` fixes which object the
  // element names, not what that object holds.
  EXPECT_TRUE(semaCheck("class P { x: int; }\n"
                        "fn main() -> int { let ps: [P; 1] = [P(3)]; ps[0].x = "
                        "4; return ps[0].x; }")
                  .Ok);
  expectError(
      "class P { x: int; }\n"
      "fn main() -> int { let ps: [P; 1] = [P(3)]; ps[0] = P(4); return "
      "ps[0].x; }",
      "'ps' is declared with 'let'; its elements are part of its "
      "value and cannot be assigned");
  expectError("class P { x: int; }\n"
              "fn f(ps: view [P; 2]) { ps[0].x = 1; }\n"
              "fn main() -> int { return 0; }",
              "'ps' is a 'view' parameter");
  expectError("fn f(ss: view [Str; 2]) -> Str { return ss[0]; }\n"
              "fn main() -> int { return 0; }",
              "'ss' is a 'view' parameter; it cannot be returned");
  expectBodyError("  let xs: [int; 2] = [1, 2];\n  r: inout = xs[1];",
                  "'xs' is declared with 'let' and cannot be named by "
                  "'inout' local 'r'");
  // A slice's element is in the array its caller lent: a place where the
  // slice is an `inout` one (#523), and refused as a `view` one is.
  EXPECT_TRUE(semaCheck("fn f(xs: inout [int]) { r: inout = xs[0]; r = 2; }\n"
                        "fn main() -> int { return 0; }")
                  .Ok);
  expectError("fn f(xs: view [int]) { r: inout = xs[0]; }\n"
              "fn main() -> int { return 0; }",
              "'xs' is a 'view' parameter; it cannot be named by 'inout' "
              "local 'r'");
}

// A fixed-size array's element is in the array's bytes, as a struct's field
// is in the struct's: an `inout` place where the array is one (a variable,
// a field, another element, an `inout` result), and so is a field of it.
// Elements at different literal indexes are different places; at any other
// index, an element may be any of them.  A temporary's die with the
// statement.
TEST(FixedArray, AnElementIsAnInoutPlace) {
  auto ok = semaCheck(R"(import ::memory as mem;
struct P { s: Str; n: int; }
class Bag { items: [Str; 2]; fn at(i: int) -> inout Str { return self.items[i]; } }
impl Bag { fn __init__() { self.items = ["a", "b"]; } }
fn bump(n: inout int) { n = n + 1; }
fn main() -> int {
  xs: [Node?; 2] = [None, None];
  let a = mem::take(xs[1]);
  ns: [[int; 2]; 2] = [[1, 2], [3, 4]];
  bump(ns[1][0]);
  ps: [P; 2] = [P("x", 1), P("y", 2)];
  bump(ps[0].n);
  mem::swap(ps[0].s, ps[1].s);
  ss: [Str; 2] = ["p", "q"];
  mem::swap(ss[0], ss[1]);
  e: inout Str = ss[1];
  e = "r";
  b = Bag();
  mem::swap(b.items[0], b.items[1]);
  r: inout = b.at(0);
  r = "c";
  match xs[0] { n: inout Node { n = Node(1); } None { } }
  return ns[1][0];
}
class Node { v: int; }
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  auto bad = semaCheck(R"(import ::memory as mem;
struct P { s: Str; n: int; }
fn bump(n: inout int) { n = n + 1; }
fn arr() -> [int; 2] { return [1, 2]; }
fn whole(a: inout [int; 2], b: inout int) {}
fn main() -> int {
  ss: [Str; 2] = ["a", "b"];
  i = 0; j = 1;
  mem::swap(ss[0], ss[0]);
  mem::swap(ss[i], ss[j]);
  ns: [int; 2] = [1, 2];
  whole(ns, ns[1]);
  ps: [P; 2] = [P("x", 1), P("y", 2)];
  mem::swap(ps[i].s, ps[1].s);
  bump(arr()[0]);
  return 0;
}
)");
  EXPECT_FALSE(bad.Ok);
  for (const char *d :
       {":9:20: error: 'ss[0]' is passed to two 'inout' parameters ('a' and "
        "'b')",
        ":10:20: error: 'ss' is passed to two 'inout' parameters ('a' and "
        "'b')",
        ":12:13: error: 'ns[1]' is part of 'ns', passed to 'inout' parameter "
        "'a'; it cannot also be passed to 'inout' parameter 'b'",
        ":14:22: error: 'ps[1].s' is part of 'ps', passed to 'inout' "
        "parameter 'a'; it cannot also be passed to 'inout' parameter 'b'",
        ":15:8: error: an element of an array that is not a variable or a "
        "field (a temporary, which dies with the statement) cannot be passed "
        "to 'inout' parameter 'n'"})
    EXPECT_NE(bad.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                          << bad.Diagnostics;
  EXPECT_EQ(bad.ErrorCount, 5u) << bad.Diagnostics;
}

// A slice's element is in the array its caller lent for the call, as a
// fixed-size array's is in the array's bytes (#523): an `inout` place where
// the slice is an `inout` parameter, for an argument, an `inout` local, an
// `inout` arm and an `inout` result, and so is a field of it.  The same
// literal-index rule tells two elements apart.  A `view` slice's element is
// refused as the `view` parameter is, and a `shared` element as it is in a
// fixed-size array.
TEST(FixedArray, ASlicesElementIsAnInoutPlace) {
  auto ok = semaCheck(R"(import ::memory as mem;
struct P { s: Str; n: int; }
class Node { v: int; }
fn bump(n: inout int) { n = n + 1; }
fn ints(xs: inout [int]) { bump(xs[0]); r: inout = xs[1]; r = 2; }
fn first(xs: inout [int]) -> inout int { return xs[0]; }
fn nodes(xs: inout [Node]) { mem::swap(xs[0], xs[1]); }
fn take(xs: inout [Node?]) -> Node? { return mem::take(xs[0]); }
fn arm(xs: inout [Node?]) {
  match xs[0] { n: inout Node { n = Node(n.v + 1); } None { } }
}
fn parts(ps: inout [P]) {
  bump(ps[0].n);
  mem::swap(ps[0].s, ps[1].s);
}
fn rows(m: inout [[int; 3]]) { bump(m[1][2]); }
fn two(xs: inout [Str], ys: inout [Str]) { mem::swap(xs[0], ys[0]); }
fn mutables(xs: inout [shared mutable Node]) { mem::swap(xs[0], xs[1]); }
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  auto bad = semaCheck(R"(import ::memory as mem;
class Node { v: int; }
fn bump(n: inout int) { n = n + 1; }
fn a(xs: view [int]) { bump(xs[0]); }
fn b(xs: view [int]) { r: inout = xs[0]; }
fn c(xs: view [int]) -> inout int { return xs[0]; }
fn d(xs: view [Node?]) { match xs[0] { n: inout Node { } None { } } }
fn e(xs: inout [Str], i: int) { mem::swap(xs[i], xs[0]); }
fn f(xs: inout [Str]) { mem::swap(xs[1], xs[1]); }
fn g(xs: inout [shared Node]) { mem::swap(xs[0], xs[1]); }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(bad.Ok);
  for (const char *d :
       {":4:29: error: 'xs' is a 'view' parameter; it cannot be passed to "
        "'inout' parameter 'n'",
        ":5:35: error: 'xs' is a 'view' parameter; it cannot be named by "
        "'inout' local 'r'",
        ":6:44: error: 'xs' is a 'view' parameter; it cannot be returned "
        "'inout'",
        ":7:32: error: 'xs' is a 'view' parameter; it cannot be bound by "
        "'inout' arm 'n'",
        ":8:50: error: 'xs[0]' is part of 'xs', passed to 'inout' parameter "
        "'a'; it cannot also be passed to 'inout' parameter 'b'",
        ":9:42: error: 'xs[1]' is passed to two 'inout' parameters ('a' and "
        "'b')",
        ":10:43: error: element 'xs[0]' is a 'shared Node', which nothing "
        "changes, so it cannot be passed to 'inout' parameter 'a'"})
    EXPECT_NE(bad.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                          << bad.Diagnostics;
  EXPECT_EQ(bad.Diagnostics.find("yet"), std::string::npos) << bad.Diagnostics;
}

// An optional value takes a presence flag padded to its value's alignment
// and the value.  An array holds at most 16384 elements, counted across its
// rows.
TEST(FixedArray, ElementsAndSize) {
  expectOk("  os: [int?; 2] = [None, 1];\n"
           "  bs: [bool?; 3] = [True, None, False];\n"
           "  os[0] = os[1];\n"
           "  b: bool = os[0] == None and bs[1] != None;");
  auto atMost =
      semaCheck("fn f(a: view [int?; 16384], b: view [[char; 128]; 128]) {}\n"
                "fn main() -> int { return 0; }");
  EXPECT_TRUE(atMost.Ok) << atMost.Diagnostics;
  expectError("fn f(big: view [int?; 16385]) {}\n"
              "fn main() -> int { return 0; }",
              "which is too big");
  expectError("class C { big: [int; 200000]; }\n"
              "fn main() -> int { return 0; }",
              "field 'big' in class 'C' has type '[int; 200000]', which is too "
              "big: a fixed-size array holds at most 16384 elements");
  expectError("fn f() -> [[char; 129]; 128] { return f(); }\n"
              "fn main() -> int { return 0; }",
              "which is too big");
  expectError("fn f(big: [[char; 9223372036854775807]; 1]) {}\n"
              "fn main() -> int { return 0; }",
              "which is too big");
}

// A `view [T]` or `inout [T]` parameter is a slice: it takes a fixed-size
// array of any length (a literal becomes one) or another slice, and is
// indexed, measured with `len()` and passed on, nothing else.
TEST(FixedArray, SliceParameters) {
  auto r = semaCheck(R"(
    fn sum(xs: view [int]) -> int { return xs[0] + xs.len(); }
    fn bump(xs: inout [int]) { xs[0] = sum(xs); }
    fn count<T>(xs: view [T]) -> int { return xs.len(); }
    class C { n: int; }
    impl C { fn __init__(xs: view [Str]) { self.n = xs[0].len(); } }
    fn main() -> int {
      a: [int; 3] = [1, 2, 3];
      g: [[int; 2]; 2] = [[1, 2], [3, 4]];
      bump(a);
      c = C(["ab"]);
      return sum(a) + sum([4, 5]) + sum(g[1]) + count(a) + c.n;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  const std::string slice = "a slice ('[int]') can only be indexed, measured "
                            "with 'len()' or passed to a 'view' or 'inout' "
                            "array parameter";
  expectError("fn f(xs: view [int]) {}\n"
              "fn main() -> int { s = \"ab\"; f(s); return 0; }",
              "argument 1 of 'f' has type 'Str', expected '[int]'");
  expectError("fn f(xs: view [float]) {}\n"
              "fn main() -> int { a: [int; 1] = [1]; f(a); return 0; }",
              "argument 1 of 'f' has type '[int; 1]', expected '[float]' (a "
              "slice takes a fixed-size array of exactly its element type)");
  expectError("fn f(xs: view [int]) {}\n"
              "fn main() -> int { g = [[1, 2], [3, 4]]; f(g); return 0; }",
              "argument 1 of 'f' has type '[[int; 2]; 2]', expected '[int]' (a "
              "slice takes a fixed-size array of exactly its element type)");
  expectError("fn f(xs: inout [int]) { xs.first(); }\n"
              "fn main() -> int { return 0; }",
              "'[int]' has no method 'first' with these arguments (a slice "
              "has 'len()')");
  expectError("fn f(xs: inout [int]) { xs = [1]; }\n"
              "fn main() -> int { return 0; }",
              "'xs' is a slice; assign its elements ('xs[i] = ...')");
  expectError("fn f(xs: inout [int]) { ys = xs; }\n"
              "fn main() -> int { return 0; }",
              "variable 'ys': " + slice);
  expectError("fn f(xs: inout [int]) { t = (xs, 1); }\n"
              "fn main() -> int { return 0; }",
              "tuple element 0: " + slice);
  expectError("fn f(xs: inout [int]) { ys = [xs, xs]; }\n"
              "fn main() -> int { return 0; }",
              "an array element: " + slice);
  expectError("fn id<T>(x: T) -> int { return 0; }\n"
              "fn f(xs: view [int]) -> int { return id(xs); }\n"
              "fn main() -> int { return 0; }",
              "type argument 1 of 'id': " + slice);
  expectError("fn f(xs: view [int]) { xs[0] = 1; }\n"
              "fn main() -> int { return 0; }",
              "'xs' is a 'view' parameter; cannot assign to its elements");
  expectError("fn f(xs: inout [int]) {}\n"
              "fn main() -> int { let a: [int; 1] = [1]; f(a); return 0; }",
              "'a' is declared with 'let' and cannot be passed to 'inout' "
              "parameter 'xs'");
}

// A length of `_` in a variable declaration with an initializer is the
// initializer's: an array literal's element count (its first element's
// lengths for a nested `_`), or the length of the fixed-size array anything
// else is.
TEST(FixedArray, InferredLengths) {
  auto r = semaCheck(R"(
    class A;
    class B extn A;
    fn fill<T is Copyable>(v: T) -> [T; 3] { return [v, v, v]; }
    fn main() -> int {
      x: [[int; _]; _] = [[1, 2, 3], [4, 5, 6]];
      y: [A; _] = [B(), A(), B()];
      z: [float; _] = fill<float>(1.5);
      return x[1][2] + y.len() + z.len();
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  expectOk("  x: [[int; _]; _] = [[1, 2, 3], [4, 5, 6]];\n"
           "  a: [[int; 3]; 2] = x;\n"
           "  rows: [[int; _]; _] = [a[0], [7, 8, 9], x[1]];\n"
           "  y: [[int; _]; 2] = x;\n"
           "  let c: [char; _] = ['h', 'i'];\n"
           "  f: [float; _] = [1, 2.5];\n"
           "  v: view [int; _] = x[1];\n"
           "  n: int = a[1][2] + y[0].len() + c.len() + v[0] + "
           "rows[2][0];");
  const std::string onlyHere = "has type '[int; _]': a length can be '_' only "
                               "in a variable declaration with an "
                               "initializer, which gives it";
  expectError("fn f(x: [int; _]) {}\nfn main() -> int { return 0; }",
              "parameter 'x' " + onlyHere);
  expectError("fn f() -> [int; _] { return [1]; }\n"
              "fn main() -> int { return 0; }",
              "function 'f' return type " + onlyHere);
  expectError("class C { xs: [int; _]; }\nfn main() -> int { return 0; }",
              "field 'xs' in class 'C' " + onlyHere);
  expectBodyError("  x: [int; _] = [];",
                  "an empty array literal gives '[int; _]' no length: a "
                  "fixed-size array has at least one element");
  expectBodyError("  x: [int; _] = 3;",
                  "'[int; _]' takes its lengths from a fixed-size array of its "
                  "shape, not from 'int'");
  expectBodyError("  x: [[int; _]; _] = [1, 2];",
                  "'[int; _]' takes its lengths from a fixed-size array of its "
                  "shape, not from 'int'");
  expectBodyError("  x: [[int; _]; _] = [[1, 2], [3]];",
                  "array literal has 1 element(s), but '[int; 2]' has 2");
  expectError(
      "fn big() -> [int; 8192] { return big(); }\n"
      "fn main() -> int {\n  x: [[int; _]; _] = [big(), big(), big()];\n"
      "  return 0;\n}\n",
      "variable 'x' has type '[[int; 8192]; 3]', which is too big");
}

// `[v; n]` is typed like a list literal of n elements: each copy takes the
// slot's element type (an `int` into a `[float; n]`, `None` into an optional),
// a `_` length is n, `[[0; 3]; 2]` is an `[[int; 3]; 2]`, and into a slice it
// is an array of n elements of the slice's element type.  The value is copied,
// so it is Copyable: a `Str`, a tuple holding one and an object are refused.
TEST(FixedArray, RepeatLiterals) {
  auto r = semaCheck(R"(
    class Node { v: int; }
    class Board { cells: [[char; 3]; 3]; }
    impl Board { fn __init__() { self.cells = [['.'; 3]; 3]; } }
    fn sum(xs: view [int]) -> int { return xs[0] + xs.len(); }
    fn first(xs: view [float]) -> float { return xs[0]; }
    fn count(xs: view [int?]) -> int { return xs.len(); }
    fn rows(g: view [[int; 3]]) -> int { return g.len(); }
    fn zeros() -> [float; 8] { return [0; 8]; }
    fn fill<T is Copyable>(v: T) -> [T; 4] { return [v; 4]; }
    fn main() -> int {
      fs: [float; 4] = [0; 4];
      os: [int?; 8] = [None; 8];
      ps: [float?; 2] = [1; 2];
      ns: [Node?; 2] = [None; 2];
      x: [int; _] = [7; 5];
      y: [int; 5] = x;
      g: [[int; _]; _] = [[0; 3]; 2];
      h: [[int; 3]; 2] = g;
      k: [[int; 3]; 3] = [[1; 3]; 3];
      a = [1; 3];
      b: [int; 3] = a;
      c = [2.5; 2];
      d: [float; 2] = c;
      z: [int; _] = fill<int>(3);
      return sum([1; 4]) + sum(x) + int(first([1; 2])) + count([None; 2]) +
             rows([[0; 3]; 2]) + rows(g) + int(zeros()[7]) + y[4] + h[1][2] +
             k[2][2] + b[2] + int(d[1]) + z[3] + int(fs[3]) + ns.len() +
             os.len() + ps.len();
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // A value that is not Copyable is evaluated for each element: a new
  // string, tuple or object in each, never a place copied into them, and
  // never a `move`, which would move its variable once per element.
  expectOk("  e: [Str; 2] = [\"s\"; 2];");
  expectOk("  m: [(int, Str); 3] = [(1, \"a\"); 3];");
  auto each = semaCheck("class Node { v: int; }\n"
                        "fn main() -> int { n: [Node; 3] = [Node(1); 3]; "
                        "s = \"x\"; t = [s.clone(); 2]; return 0; }");
  EXPECT_TRUE(each.Ok) << each.Diagnostics;
  expectBodyError("  s = \"x\";\n  e = [s; 2];",
                  "'[v; n]' evaluates its value for each of its 2 elements, "
                  "and 's' (a 'Str') is not Copyable: write a value made for "
                  "each, such as '[s.clone(); 2]'");
  // A `shared` variable copies, and the array holds its form (#368): `[k;
  // 3]` is a `[shared mutable Node; 3]`, evaluated once and copied, so it
  // copies in turn; a unique element would need `move`.
  auto shared = semaCheck("class Node { v: int; }\n"
                          "fn main() -> int { k: shared mutable = Node(2); "
                          "ks = [k; 3]; c = ks; c[1].v = 3; "
                          "u: [Node; 2] = [Node(1); 2]; d = move u; "
                          "return ks[0].v; }");
  EXPECT_TRUE(shared.Ok) << shared.Diagnostics;
  expectBodyError("  s = \"x\";\n  e = [move s; 3];",
                  "'[v; n]' evaluates its value for each of its 3 elements, "
                  "so it cannot move 's' (that would move it 3 times)");
  expectError("fn keep(s: Str) -> Str { return s; }\n"
              "fn main() -> int { s = \"x\"; e = [keep(move s); 2]; "
              "return 0; }",
              "so it cannot move 's' (that would move it 2 times)");
  expectBodyError("  x: [int; 3] = [0; 4];",
                  "array literal has 4 element(s), but '[int; 3]' has 3");
  expectBodyError("  g: [[int; 3]; 2] = [[0; 2]; 2];",
                  "array literal has 2 element(s), but '[int; 3]' has 3");
  expectBodyError("  g: [[int; 2]; 3] = [[0; 2]; 2];",
                  "array literal has 2 element(s), but '[[int; 2]; 3]' has 3");
  expectBodyError("  x: [Str; 2] = [1; 2];",
                  "array literal element of type 'int' does not match the "
                  "element type 'Str' of '[Str; 2]'");
  expectBodyError("  x: [int; 2] = [1.5; 2];",
                  "array literal element of type 'float' does not match the "
                  "element type 'int' of '[int; 2]'");
  expectError("class Node { v: int; }\n"
              "fn main() -> int { n: [Node; 2] = [None; 2]; return 0; }",
              "None is not a value of type 'Node': it is the absent value of "
              "an optional ('Node?')");
  expectError("fn f(xs: view [Str]) {}\n"
              "fn main() -> int { f([1; 3]); return 0; }",
              "array literal element of type 'int' does not match the element "
              "type 'Str' of '[Str; 3]'");
  expectBodyError(
      "  xs = [0; 20000];",
      "array literal of type '[int; 20000]' is too big: a fixed-size "
      "array holds at most 16384 elements");
  expectBodyError("  g = [[0; 200]; 100];",
                  "array literal of type '[[int; 200]; 100]' is too big");
  expectBodyError("  x: [int; _] = [0; 20000];",
                  "variable 'x' has type '[int; 20000]', which is too big");
  expectBodyError(
      "  xs = [0; 16384];\n  n: int = xs[16383] + xs.len();\n"
      "  y = xs[16384];",
      "index 16384 is out of bounds for '[int; 16384]' (its indexes "
      "are 0 to 16383)");
}
