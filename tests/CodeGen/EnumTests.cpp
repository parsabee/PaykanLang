// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// CodeGen / E2E tests for the `enum` type.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

static std::string wrapMain(const std::string &body) {
  return "import ::io; fn main() -> int {\n" + body + "\n  return 0;\n}\n";
}
static std::string withEnums(const std::string &enums,
                             const std::string &body) {
  return enums + "\n" + wrapMain(body);
}

TEST(EnumCodeGen, EqualityTrueBranch) {
  auto r = compileAndRun(withEnums("enum Color { Red, Green, Blue }", R"(
    c: Color = Color::Green;
    if c == Color::Green { io::println("yes"); }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "yes\n");
}

TEST(EnumCodeGen, EqualityFalseBranch) {
  auto r = compileAndRun(withEnums("enum Color { Red, Green, Blue }", R"(
    c: Color = Color::Green;
    if c == Color::Red { io::println("a"); } else { io::println("b"); }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "b\n");
}

TEST(EnumCodeGen, Inequality) {
  auto r = compileAndRun(withEnums("enum Color { Red, Green, Blue }", R"(
    c: Color = Color::Blue;
    if c != Color::Red { io::println("ne"); }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "ne\n");
}

TEST(EnumCodeGen, MatchVariant) {
  auto r = compileAndRun(withEnums("enum Color { Red, Green, Blue }", R"(
    c: Color = Color::Green;
    match c {
      Red   { io::println("r"); }
      Green { io::println("g"); }
      Blue  { io::println("b"); }
      _     { io::println("?"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "g\n");
}

TEST(EnumCodeGen, MatchWildcardFallthrough) {
  auto r = compileAndRun(withEnums("enum Color { Red, Green, Blue }", R"(
    c: Color = Color::Blue;
    match c {
      Red   { io::println("r"); }
      Green { io::println("g"); }
      _     { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "other\n");
}

TEST(EnumCodeGen, EnumThroughFunctionParam) {
  auto src =
      "import ::io; enum Dir { North, East, South, West }\n"
      "fn step(d: Dir) -> int {\n"
      "  match d {\n"
      "    North { io::println(\"N\"); }\n"
      "    East  { io::println(\"E\"); }\n"
      "    _     { io::println(\"?\"); }\n"
      "  }\n"
      "  return 0;\n"
      "}\n" +
      wrapMain("step(Dir::East);\n  step(Dir::North);\n  step(Dir::South);");
  auto r = compileAndRun(src);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "E\nN\n?\n");
}

TEST(EnumCodeGen, VariantOrderingValues) {
  // The third variant (index 2) is reached only when the subject equals it,
  // proving variants get implicit increasing values 0,1,2.
  auto r = compileAndRun(withEnums("enum E { A, B, C }", R"(
    e: E = E::C;
    if e == E::A { io::println("0"); }
    if e == E::B { io::println("1"); }
    if e == E::C { io::println("2"); }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2\n");
}

// A wildcard-less enum match that covers every variant (and whose arms all
// return) is exhaustive, so it satisfies the "always returns" requirement of a
// non-void function — no trailing return or `_` arm needed.
TEST(EnumCodeGen, ExhaustiveMatchSatisfiesReturn) {
  auto src = "enum Dir { North, East, South, West }\n"
             "fn name(d: Dir) -> Str {\n"
             "  match d {\n"
             "    North { return \"N\"; }\n"
             "    East  { return \"E\"; }\n"
             "    South { return \"S\"; }\n"
             "    West  { return \"W\"; }\n"
             "  }\n"
             "}\n" +
             wrapMain("io::println(name(Dir::South));");
  auto r = compileAndRun(src);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "S\n");
}

// Returning an enum from a function: the i64 value must flow back unboxed (an
// enum is not a ref type, so the return path must not wrap it in a
// PaykanShared).
TEST(EnumCodeGen, ReturnEnumFromFunction) {
  auto src = "enum Dir { North, East, South, West }\n"
             "fn opp(d: Dir) -> Dir {\n"
             "  match d {\n"
             "    North { return Dir::South; }\n"
             "    South { return Dir::North; }\n"
             "    East  { return Dir::West; }\n"
             "    West  { return Dir::East; }\n"
             "  }\n"
             "}\n" +
             wrapMain("x: Dir = opp(Dir::North);\n"
                      "  if x == Dir::South { io::println(\"south\"); }");
  auto r = compileAndRun(src);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "south\n");
}

// An array of enums holds raw (i64) values, not references: literal
// construction, subscript get/set, and len must all treat the element as a raw
// value rather than a boxed PaykanShared*.
TEST(EnumCodeGen, ArrayOfEnums) {
  auto src =
      "enum Dir { North, East, South, West }\n"
      "fn nm(d: Dir) -> Str {\n"
      "  match d {\n"
      "    North { return \"N\"; }\n"
      "    East  { return \"E\"; }\n"
      "    South { return \"S\"; }\n"
      "    West  { return \"W\"; }\n"
      "  }\n"
      "}\n" +
      wrapMain("xs: [Dir; 3] = [Dir::North, Dir::East, Dir::North];\n"
               "  xs[2] = Dir::South;\n" // subscript set
               "  xs[0] = Dir::West;\n"
               "  i: int = 0;\n"
               "  while i < xs.len() { io::println(nm(xs[i])); i = i + 1; }");
  auto r = compileAndRun(src);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "W\nE\nS\n");
}

// -- Enums shown by name

TEST(EnumCodeGen, ShownByName) {
  LeakGuard g;
  auto r = compileAndRun(withEnums("enum Dir { North, East }", R"(
    d = Dir::East;
    o: Dir? = Dir::North;
    io::println(d.toString() + " " + o.toString());
    io::println(d);
    io::println((d, 1));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "East North\nEast\n(East, 1)\n");
  g.expectNoLeaks("ShownByName");
}

// -- Variants with fields (a tagged union)

static const char *kShape = "import ::io;\n"
                            "class Tag {\n"
                            "  n: int;\n"
                            "  view fn toString() -> Str {\n"
                            "    return \"Tag\" + Str(self.n);\n"
                            "  }\n"
                            "}\n"
                            "enum Shape {\n"
                            "  Empty,\n"
                            "  Circle(r: float),\n"
                            "  Rect(w: int, h: int),\n"
                            "  Named(name: Str, tag: Tag?)\n"
                            "}\n";

TEST(EnumCodeGen, VariantsMadeMatchedAndShown) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kShape) + R"(
fn area(s: view Shape) -> int {
  match s {
    Empty { return 0; }
    c: Circle { return int(c.r * c.r); }
    r: Rect { return r.w * r.h; }
    n: view Named { return n.name.len(); }
  }
}
fn main() -> int {
  xs = [Shape::Empty, Shape::Circle(2.0), Shape::Rect(2, 3),
        Shape::Named("four", Tag(1))];
  total = 0;
  for i in 0..4 {
    io::println(xs[i]);
    total += area(xs[i]);
  }
  return total;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Empty\nCircle(r: 2)\nRect(w: 2, h: 3)\n"
                      "Named(name: four, tag: Tag1)\n");
  EXPECT_EQ(r.ExitCode, 14);
  g.expectNoLeaks("VariantsMadeMatchedAndShown");
}

// Assigning a variant releases the references of the one it replaces; a
// `move` hands them over (a variant holding a unique `Tag` has no copy); an
// `inout` binding changes the subject's fields.
TEST(EnumCodeGen, VariantOwnership) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kShape) + R"(
fn grow(s: inout Shape) {
  match s {
    r: inout Rect { r.w *= 10; }
    n: inout Named { n.name = n.name + "!"; }
    _ { }
  }
}
fn main() -> int {
  s = Shape::Named("a", Tag(1));
  copy = move s;
  s = Shape::Rect(1, 2);
  grow(s);
  grow(copy);
  io::println(s.toString() + " " + copy.toString());
  s = move copy;
  s = Shape::Empty;
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Rect(w: 10, h: 2) Named(name: a!, tag: Tag1)\n");
  g.expectNoLeaks("VariantOwnership");
}

TEST(EnumCodeGen, VariantEquality) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kShape) + R"(
fn main() -> int {
  a = Shape::Rect(1, 2);
  io::println(Str(a == Shape::Rect(1, 2)) + " " + Str(a == Shape::Rect(2, 1))
      + " " + Str(a != Shape::Empty) + " " + Str(Shape::Empty == Shape::Empty)
      + " " + Str(Shape::Named("x", None) == Shape::Named("x", None)));
  o: Shape? = None;
  p: Shape? = move a;
  io::println(Str(o == None) + " " + Str(o == p));
  o = Shape::Rect(1, 2);
  io::println(Str(o == p));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True False True True True\nTrue False\nTrue\n");
  g.expectNoLeaks("VariantEquality");
}

// A tagged union in a struct, a tuple, an optional, a List and an object's
// field; passed (to a function and to a lambda), returned, moved out of the
// List into the field; one variant's fields as a parameter.
TEST(EnumCodeGen, TaggedUnionHeldEverywhere) {
  LeakGuard g;
  auto r =
      compileAndRun(std::string(kShape) + "import ::collections as col;\n" + R"(
struct Slot { s: Shape; n: int; }
class Holder { s: Shape; }
fn rectArea(r: Shape::Rect) -> int { return r.w * r.h; }
fn make(k: int) -> Shape {
  return if k > 0 then Shape::Named(Str(k), None) else Shape::Empty;
}
fn main() -> int {
  slot = Slot(Shape::Circle(1.5), 1);
  t = (make(2), 3);
  o: Shape? = make(0);
  l = col::List<Shape>();
  l.push(make(5));
  l.push(Shape::Rect(3, 4));
  l.push(Shape::Empty);
  h = Holder(Shape::Empty);
  h.s = l.removeAt(0);
  f = fn(x: view Slot) => x.s.toString();
  io::println(slot.toString() + " " + t.toString() + " " + o.toString());
  io::println(h.s.toString() + " " + f(slot) + " " + Str(l.len()));
  match l.at(0) {
    r: Rect { io::println(rectArea(r)); }
    _ { }
  }
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "Slot(s: Circle(r: 1.5), n: 1) (Named(name: 2, tag: None), 3) "
            "Empty\nNamed(name: 5, tag: None) Circle(r: 1.5) 2\n12\n");
  g.expectNoLeaks("TaggedUnionHeldEverywhere");
}

// A generic enum: each instantiation is an enum of its own, made, matched,
// shown, compared and passed through generic code.
TEST(EnumCodeGen, GenericEnums) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;
enum Maybe<T> { Just(value: T), Nothing }
enum Result<T, E> { Ok(value: T), Err(error: E) }
struct Cell<T> { m: Maybe<T>; n: int; }
class Holder { m: Maybe<Str>; }
fn unwrapOr<T>(m: view Maybe<T>, d: T) -> T {
  match m {
    j: view Just { return j.value.clone(); }
    Nothing { return d; }
  }
}
fn parse(s: view Str) -> Result<int, Str> {
  if (s == "42") {
    return Result::Ok(42);
  }
  return Result::Err("not 42: " + s);
}
fn main() -> int {
  a = Maybe::Just("a");
  b: Maybe<Str> = Maybe::Nothing;
  io::println(a.toString() + " " + b.toString());
  io::println(unwrapOr(a, "x") + unwrapOr(b, "y"));
  io::println(Str(a == Maybe::Just("a")) + " " + Str(b == Maybe::Nothing));
  c = Cell(Maybe::Just(2), 3);
  h = Holder(move b);
  h.m = move a;
  io::println(c.toString() + " " + h.m.toString());
  xs: [Maybe<int>; 3] = [Maybe::Just(1), Maybe::Nothing, Maybe::Just(3)];
  total = 0;
  for i in 0..3 {
    total += unwrapOr(xs[i], 10);
  }
  match parse("42") {
    o: Ok { total += o.value; }
    e: Err { io::println(e.error); }
  }
  match parse("7") {
    o: Ok { total += o.value; }
    e: Err { io::println(e.error); }
  }
  return total;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Just(value: a) Nothing\nay\nTrue True\n"
                      "Cell<int>(m: Just(value: 2), n: 3) Just(value: a)\n"
                      "not 42: 7\n");
  EXPECT_EQ(r.ExitCode, 56);
  g.expectNoLeaks("GenericEnums");
}

// A variant without type arguments takes them from either side of `==` and
// `!=`, and from either arm of a conditional, here with a `Str` payload
// whose references the compares and the arms must keep and release.
TEST(EnumCodeGen, GenericVariantsTakeTheOtherSideEitherWay) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;
enum Maybe<T> { Just(value: T), Nothing }
enum Result<T, E> { Ok(value: T), Err(error: E) }
fn pick(n: int, s: Str) -> Str {
  m = if n > 0 then Maybe::Nothing else Maybe::Just(s.clone());
  k = if n > 1 then Maybe::Just(move s) else Maybe::Nothing;
  return m.toString() + " " + k.toString() + " " +
         Str(Maybe::Nothing == m) + " " + Str(Maybe::Nothing != k);
}
fn main() -> int {
  io::println(pick(0, "a"));
  io::println(pick(1, "b"));
  io::println(pick(2, "c"));
  r: Result<int, Str> = Result::Err("bad");
  io::println(Str(Result::Err("bad") == r) + " " + Str(Result::Ok(1) != r));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Just(value: a) Nothing False False\n"
                      "Nothing Nothing True False\n"
                      "Nothing Just(value: c) True True\n"
                      "True True\n");
  g.expectNoLeaks("GenericVariantsTakeTheOtherSideEitherWay");
}

// A generic function's call that takes its type arguments from the other
// side (`none()`, `ok(s)`) next to a variant made with fields, in either
// order, and a variant whose fields leave one open against one that does
// not.
TEST(EnumCodeGen, GenericCallsTakeTheOtherSideEitherWay) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;
enum Maybe<T> { Just(value: T), Nothing }
enum Result<T, E> { Ok(value: T), Err(error: E) }
enum Pair<A, B> { Both(a: A, b: B), Left(a: A), Neither }
fn none<T>() -> Maybe<T> => Maybe::Nothing;
fn ok<T, E>(v: T) -> Result<T, E> => Result::Ok(move v);
fn pick(n: int, s: Str) -> Str {
  m = if n > 0 then Maybe::Just(s.clone()) else none();
  k = if n > 1 then none() else Maybe::Just(s.clone());
  r: Result<Str, int> = Result::Ok(s.clone());
  o: view = if n > 0 then ok(s + "!") else r;
  p = if n > 0 then Pair::Left(s.clone()) else Pair::Both(s.clone(), n);
  return m.toString() + " " + k.toString() + " " + o.toString() + " " +
         p.toString() + " " + Str(Maybe::Just(s.clone()) == none()) + " " +
         Str(none() != Maybe::Just(s.clone())) + " " + Str(ok(move s) == r);
}
fn main() -> int {
  io::println(pick(0, "a"));
  io::println(pick(2, "b"));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(
      r.StdOut,
      "Nothing Just(value: a) Ok(value: a) Both(a: a, b: 0) False True "
      "True\n"
      "Just(value: b) Nothing Ok(value: b!) Left(a: b) False True True\n");
  g.expectNoLeaks("GenericCallsTakeTheOtherSideEitherWay");
}

// An `inout` arm's binding goes back to the subject after its last use,
// and a local that borrows the binding keeps it in use: a write through
// the local is the binding's.  (It was written back before that write.)
TEST(EnumCodeGen, ABorrowOfAnInoutBindingKeepsItInUse) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;
enum Account { Closed, Open(owner: int, balance: int) }
fn dep(a: inout Account) {
  match a {
    o: inout Open {
      x: inout = o.balance;
      x = x + 5;
      y: inout = x;
      y = y * 2;
    }
    Closed { }
  }
}
fn main() -> int {
  a = Account::Open(1, 10);
  dep(a);
  io::println(a.toString());
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Open(owner: 1, balance: 30)\n");
  g.expectNoLeaks("ABorrowOfAnInoutBindingKeepsItInUse");
}

// An enum's methods (#578): a `view fn` that reads `self`, a plain `fn` that
// assigns a variant to it, one that takes the enum, a method on a temporary,
// and a tagged union's, which binds its own fields.
TEST(EnumCodeGen, ImplMethods) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;

enum Color { Red, Green }

impl Color {
  view fn name() -> Str {
    match self { Red { return "red"; } Green { return "green"; } }
  }
  fn flip() {
    match self { Red { self = Color::Green; } Green { self = Color::Red; } }
  }
  view fn same(other: Color) -> bool { return self == other; }
}

enum Shape { Circle(r: int), Rect(w: int, h: int) }

impl Shape {
  view fn area() -> int {
    match self {
      c: view Circle { return 3 * c.r * c.r; }
      r: view Rect { return r.w * r.h; }
    }
  }
}

fn named(c: view Color) -> Str { return c.name(); }

fn main() -> int {
  c = Color::Red;
  io::println(c.name());
  c.flip();
  io::println(c.name() + " " + Str(c.same(Color::Green)) + " " + c.toString());
  io::println(Color::Red.name() + " " + named(c));
  shapes = [Shape::Rect(3, 4), Shape::Circle(2)];
  io::println(Str(shapes[0].area()) + " " + Str(shapes[1].area()) + " " +
              Str(Shape::Circle(1).area()));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "red\ngreen True Green\nred green\n12 12 3\n");
  g.expectNoLeaks("ImplMethods");
}

// A generic enum's `impl` block, a generic method and a `static fn` (#578):
// each instance gets the block's methods, a generic method is instantiated
// per call, and a `static fn` is the function `E::name`.
TEST(EnumCodeGen, GenericImplMethodsAndStatics) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;

enum Tag { A, B }

impl Tag {
  view fn pick<T is Showable>(x: view T) -> Str {
    return self.toString() + ":" + x.toString();
  }
  static fn first() -> Tag { return Tag::A; }
  static fn of<T is Showable>(x: view T) -> Str { return x.toString(); }
}

enum Maybe<T> { Just(v: T), Nothing }

impl Maybe<T> {
  view fn isJust() -> bool {
    match self { Just { return True; } Nothing { return False; } }
  }
  fn clear() { self = Maybe<T>::Nothing; }
  view fn describe<U is Showable>(tag: view U) -> Str {
    return tag.toString() + " " + Str(self.isJust());
  }
}

impl Maybe<T is Copyable> {
  static fn just(v: T) -> Maybe<T> { return Maybe<T>::Just(v); }
}

fn main() -> int {
  let t = Tag::first();
  io::println(t.pick(3) + " " + t.pick("s") + " " + Tag::of(True));
  m = Maybe<int>::just(5);
  io::println(Str(m.isJust()) + " " + m.toString() + " " + m.describe(1));
  m.clear();
  io::println(Str(m.isJust()) + " " + m.toString());
  let s = Maybe<Str>::Just("hi");
  io::println(s.toString() + " " + s.describe("tag"));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "A:3 A:s True\n"
                      "True Just(v: 5) 1 True\n"
                      "False Nothing\n"
                      "Just(v: hi) tag True\n");
  g.expectNoLeaks("GenericImplMethodsAndStatics");
}

// A method of an enum that is a number is handed the receiver's storage
// wherever it sits: a variable, a parameter, an element of an array or a
// slice, a struct's or a class's field, a tuple's element, an unwrapped
// optional and a temporary alike (the call emits the place, not the value).
TEST(EnumCodeGen, MethodsOnEveryPlace) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;

enum Tag { A, B }

impl Tag {
  view fn n() -> int {
    match self { A { return 1; } B { return 2; } }
  }
  fn flip() {
    match self { A { self = Tag::B; } B { self = Tag::A; } }
  }
}

struct Holder { t: Tag; }

class Box { t: Tag; }

fn give() -> Tag { return Tag::B; }
fn take(x: view Tag) -> int { return x.n(); }
fn change(x: inout Tag) -> int { x.flip(); return x.n(); }
fn second(xs: view [Tag]) -> int { return xs[1].n(); }

fn main() -> int {
  t = Tag::A;
  let l = Tag::B;
  io::println(Str(t.n()) + " " + Str(l.n()) + " " + Str(take(t)) + " "
      + Str(change(t)) + " " + Str(t.n()));

  marr: [Tag; 2] = [Tag::A, Tag::A];
  marr[1].flip();
  io::println(Str(marr[0].n() + marr[1].n()) + " " + Str(second(marr)));
  let grid = [[Tag::A, Tag::B], [Tag::B, Tag::A]];
  io::println(Str(grid[0][1].n()));

  h = Holder(Tag::A);
  h.t.flip();
  let b = Box(Tag::A);
  b.t.flip();
  hs: [Holder; 2] = [Holder(Tag::A), Holder(Tag::B)];
  hs[0].t.flip();
  io::println(Str(h.t.n()) + " " + Str(b.t.n()) + " "
      + Str(hs[0].t.n() + hs[1].t.n()));

  let pair = (Tag::A, Tag::B);
  o: Tag? = Tag::B;
  match o {
    v: Tag {
      io::println(Str(pair.0.n() + pair.1.n()) + " " + Str(v.n()) + " "
          + Str(Tag::A.n()) + " " + Str(give().n()));
    }
    None { }
  }
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 2 1 2 2\n"
                      "3 2\n"
                      "2\n"
                      "2 2 4\n"
                      "3 2 1 2\n");
  g.expectNoLeaks("MethodsOnEveryPlace");
}

// An enum's clone is a copy whose variant's fields are cloned as a
// struct's are (#369): a `Str` copied, a unique object cloned by its class,
// wherever the enum is held -- a local, a struct's field, a class's, a
// tuple's element, an optional, a fixed-size array, a template's `T`.  The
// clone and the original change apart, and each part dies once.
TEST(EnumCodeGen, AnEnumClonesTheFieldsOfItsVariant) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Tag is Cloneable { k: int; }
enum Item { Name(s: Str), Of(t: Tag, n: int), N }
enum Maybe<T> { Just(v: T), Nothing }
struct H { i: Item; k: int; }
class C is Cloneable { i: Item; }
fn show(i: view Item) -> Str {
  match i {
    n: view Name { return n.s.clone(); }
    o: view Of { return "Of" + Str(o.t.k) + "/" + Str(o.n); }
    N { return "N"; }
  }
}
fn bump(i: inout Item) {
  match i { o: inout Of { o.t.k = o.t.k + 10; o.n = 0; } Name { } N { } }
}
fn twice<T is Cloneable>(x: view T) -> (T, T) { return (x.clone(), x.clone()); }
fn main() -> int {
  a = Item::Of(Tag(1), 2);
  b = a.clone();
  bump(b);
  io::println(show(a) + " " + show(b) + " " + show(Item::Name("x").clone()) +
              " " + show(Item::N.clone()));
  h = H(Item::Of(Tag(3), 4), 7);
  g = h.clone();
  bump(g.i);
  io::println(show(h.i) + " " + show(g.i) + " " + Str(g.k));
  c = C(Item::Of(Tag(5), 1));
  d = c.clone();
  bump(d.i);
  io::println(show(c.i) + " " + show(d.i));
  u, w = move twice(a);
  bump(u);
  io::println(show(u) + " " + show(w));
  m = Maybe::Just(Tag(4));
  n = m.clone();
  match n { j: inout Just { j.v.k = 40; } Nothing { } }
  match m { j: view Just { io::println(Str(j.v.k)); } Nothing { } }
  o: Item? = Item::Of(Tag(6), 6);
  p = o.clone();
  match p { i: view Item { io::println(show(i)); } None { } }
  arr = [Item::Name("e"), Item::Of(Tag(8), 8)];
  q = arr.clone();
  bump(q[1]);
  io::println(show(arr[1]) + " " + show(q[1]) + " " + show(q[0]));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Of1/2 Of11/0 x N\nOf3/4 Of13/0 7\nOf5/1 Of15/0\n"
                      "Of11/0 Of1/2\n4\nOf6/6\nOf8/8 Of18/0 e\n");
  g.expectNoLeaks("AnEnumClonesTheFieldsOfItsVariant");
}

// An enum with a part that has no clone writes its own, in an `impl
// Cloneable for` block or by listing the trait: that `clone` is the one
// every clone of the enum runs, in a struct, a tuple, an optional, a class's
// derived clone, an array and a template, and the copy it replaces is let
// go of.
TEST(EnumCodeGen, AnEnumsWrittenCloneIsTheOneEveryCloneRuns) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Node { k: int; }
enum E { A(n: Node), B(k: int) }
impl Cloneable for E {
  view fn clone() -> E {
    match self {
      a: view A { return E::B(a.n.k + 100); }
      b: view B { return E::B(b.k); }
    }
  }
}
enum L is Cloneable { A(n: Node), N }
impl L {
  view fn clone() -> L {
    io::print("L.clone ");
    return L::N;
  }
}
struct H { e: E; l: L; }
class C is Cloneable { e: E; }
fn show(e: view E) -> Str {
  match e { a: view A { return "A" + Str(a.n.k); } b: view B { return "B" + Str(b.k); } }
}
fn twice<T is Cloneable>(x: view T) -> (T, T) { return (x.clone(), x.clone()); }
fn main() -> int {
  e = E::A(Node(1));
  io::println(show(e.clone()) + " " + show(e));
  h = H(E::A(Node(2)), L::A(Node(0)));
  g = h.clone();
  io::println(show(g.e));
  t = (E::A(Node(3)), 1).clone();
  io::println(show(t.0));
  o: E? = E::A(Node(4));
  p = o.clone();
  match p { x: view E { io::println(show(x)); } None { } }
  c = C(E::A(Node(5)));
  d = c.clone();
  io::println(show(d.e));
  arr = [E::A(Node(6)), E::B(7)];
  q = arr.clone();
  io::println(show(q[0]) + show(q[1]));
  x, y = move twice(E::A(Node(8)));
  io::println(show(x) + show(y));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "B101 A1\nL.clone B102\nB103\nB104\nB105\nB106B7\n"
                      "B108B108\n");
  g.expectNoLeaks("AnEnumsWrittenCloneIsTheOneEveryCloneRuns");
}
