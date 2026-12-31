// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Fixed-size arrays, `[T; n]` (docs/language/09-arrays.md): values held in
// `mem` slots, copied whole, read and written in place.  Every test runs on the
// backend the suite is built for (llvm and c) and checks zero live heap blocks.
// The index panic is a death test in DriverTests.cpp.

#include "CodeGenTestUtils.h"

#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

std::string wrapMain(const std::string &body) {
  return "import ::io; enum Color { Red, Green, Blue }\nfn main() -> int {\n" +
         body + "\n  return 0;\n}\n";
}

void expectOutput(const std::string &body, const std::string &expected) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(body));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, expected);
  g.expectNoLeaks(body.c_str());
}

} // namespace

TEST(FixedArray, ElementsOfEveryScalarType) {
  expectOutput(R"(
    xs: [int; 3] = [1, 2, 3];
    fs: [float; 2] = [1, 2.5];
    bs: [bool; 2] = [True, False];
    cs: [char; 3] = ['a', 'b', 'c'];
    es: [Color; 2] = [Color::Blue, Color::Red];
    xs[1] = xs[0] + xs[2];
    fs[0] = fs[0] / 4.0;
    bs[1] = not bs[1];
    cs[0] = 'z';
    io::println(Str(xs[0]) + " " + Str(xs[1]) + " " + Str(xs[2]));
    io::println(Str(fs[0]) + " " + Str(fs[1]));
    io::println(Str(bs[0]) + " " + Str(bs[1]) + " " + Str(cs[0]) + Str(cs[2]));
    match es[0] {
      Blue { io::println("blue"); }
      _ { io::println("not blue"); }
    }
  )",
               "1 4 3\n0.25 2.5\nTrue True zc\nblue\n");
}

// A copy is independent of its source: initialising, assigning and
// declaring by assignment all copy the bytes.
TEST(FixedArray, CopiesAreIndependent) {
  expectOutput(R"(
    a: [int; 3] = [1, 2, 3];
    b = a;
    b[0] = 10;
    c: [int; 3] = b;
    c[1] = 20;
    a = c;
    a[2] = 30;
    io::println(Str(a[0]) + " " + Str(a[1]) + " " + Str(a[2]));
    io::println(Str(b[0]) + " " + Str(b[1]) + " " + Str(b[2]));
    io::println(Str(c[0]) + " " + Str(c[1]) + " " + Str(c[2]));
  )",
               "10 20 30\n10 2 3\n10 20 3\n");
}

// A literal assigned to an array is built first, so it can read the array it
// replaces.
TEST(FixedArray, AssignedLiteralReadsTheOldValue) {
  expectOutput(R"(
    xs: [int; 3] = [1, 2, 3];
    xs = [xs[2], xs[0], xs[1]];
    io::println(Str(xs[0]) + " " + Str(xs[1]) + " " + Str(xs[2]));
  )",
               "3 1 2\n");
}

// `[[int; 3]; 2]` is two `[int; 3]`s: grid[i][j] with i < 2 and j < 3.  A row
// is a value too.
TEST(FixedArray, ArraysOfArrays) {
  expectOutput(R"(
    grid: [[int; 3]; 2] = [[1, 2, 3], [4, 5, 6]];
    row = grid[1];
    row[0] = 40;
    grid[0] = row;
    grid[1][2] = 60;
    io::println(Str(grid.len()) + " " + Str(grid[0].len()));
    i = 0;
    while i < grid.len() {
      j = 0;
      line = "";
      while j < grid[i].len() {
        line = line + Str(grid[i][j]) + " ";
        j = j + 1;
      }
      io::println(line);
      i = i + 1;
    }
    io::println(Str(row[0]) + " " + Str(row[2]));
  )",
               "2 3\n40 5 6 \n4 5 60 \n40 6\n");
}

// An `inout` local names the array itself; a `view` local holds a copy that
// cannot change while it is in use.
TEST(FixedArray, LocalBorrows) {
  expectOutput(R"(
    xs: [int; 3] = [1, 2, 3];
    r: inout = xs;
    r[0] = 100;
    r = [7, 8, 9];
    v: view = xs;
    io::println(Str(v[0]) + " " + Str(v[1]) + " " + Str(v.len()));
    xs[2] = 0;
    io::println(Str(xs[0]) + " " + Str(xs[2]));
  )",
               "7 8 3\n7 0\n");
}

// A by-value parameter is the callee's own copy, a `view` one reads the
// caller's array and an `inout` one changes it; a result is a value like any
// other, also from a method and as an element or a receiver.
TEST(FixedArray, ParametersAndResults) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn total(xs: view [int; 3]) -> int { return xs[0] + xs[1] + xs[2]; }
    fn bumped(xs: [int; 3]) -> [int; 3] {
      xs[0] = xs[0] + 100;
      return xs;
    }
    fn swap(a: inout [int; 3], b: inout [int; 3]) {
      tmp = a;
      a = b;
      b = tmp;
    }
    fn unit() -> [[float; 2]; 2] { return [[1, 0], [0, 1]]; }
    class Stats { n: int; }
    impl Stats {
      fn __init__(xs: view [int; 3]) { self.n = total(xs); }
      view fn doubled(xs: [int; 3]) -> [int; 3] {
        return [xs[0] * 2, xs[1] * 2, self.n];
      }
    }
    fn main() -> int {
      xs: [int; 3] = [1, 2, 3];
      ys = bumped(xs);
      io::println(Str(xs[0]) + " " + Str(ys[0]) + " " + Str(total(ys)) + " " +
              Str(total([4, 5, 6])));
      swap(xs, ys);
      io::println(Str(xs[0]) + " " + Str(ys[0]));
      io::println(Str(unit()[1][1]) + " " + Str(unit().len()));
      s = Stats(ys);
      d = s.doubled(xs);
      io::println(Str(d[0]) + " " + Str(d[2]) + " " + Str(s.doubled(xs)[1]));
      xs = bumped(bumped(xs));
      return xs[0] - 300;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 1); // 101 + 200 - 300
  EXPECT_EQ(r.StdOut, "1 101 106 15\n101 1\n1 2\n202 6 4\n");
  g.expectNoLeaks("ParametersAndResults");
}

// An element is an `inout` place: passed to a parameter (`mem::take`,
// `mem::replace`, `mem::swap` among them), named by an `inout` local or arm,
// returned `inout`; in an array local, in an array of arrays, in a struct
// element's field and in an object's array field.  What an element held
// leaves with what took it, and the array still owns the rest.
TEST(FixedArray, AnElementIsAnInoutPlace) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    class Node { v: int; }
    struct P { s: Str; n: int; }
    class Bag { items: [Str; 3]; }
    impl Bag {
      fn __init__() { self.items = ["a", "b", "c"]; }
      fn at(i: int) -> inout Str { return self.items[i]; }
    }
    fn bump(n: inout int) { n = n + 1; }
    fn grow(s: inout Str) { s = s + "!"; }
    fn main() -> int {
      xs: [Node?; 3] = [None, Node(1), None];
      let a = mem::take(xs[1]);
      match a { n: view Node { io::print(Str(n.v)); } None { io::print("-"); } }
      match xs[1] { n: view Node { io::println(" kept"); } None { io::println(" taken"); } }
      ns: [int; 2] = [1, 2];
      i = 1;
      bump(ns[0]); bump(ns[i]); bump(ns[i]);
      ps: [P; 2] = [P("x", 1), P("y", 2)];
      grow(ps[1].s);
      bump(ps[0].n);
      grid: [[int; 2]; 2] = [[1, 2], [3, 4]];
      bump(grid[1][0]);
      io::println(Str(ns[0]) + Str(ns[1]) + " " + ps[1].s + Str(ps[0].n) + " " +
                  Str(grid[1][0]));
      ss: [Str; 2] = ["p", "q"];
      e: inout Str = ss[1];
      e = e + "q";
      let old = mem::replace(ss[0], "r");
      mem::swap(ss[0], ss[1]);
      ys: [Node?; 2] = [Node(5), None];
      match ys[0] { n: inout Node { n = Node(n.v + 10); } None { } }
      match ys[0] { n: view Node { io::print(Str(n.v) + " "); } None { } }
      b = Bag();
      grow(b.items[0]);
      grow(b.at(2));
      io::println(old + ss[0] + ss[1] + " " + b.items[0] + b.items[2]);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 taken\n24 y!2 4\n15 pqqr a!c!\n");
  g.expectNoLeaks("AnElementIsAnInoutPlace");
}

TEST(FixedArray, IndexesComputedAtRunTime) {
  expectOutput(R"(
    sq: [int; 5] = [0; 5];
    i = 0;
    while i < sq.len() {
      sq[i] = i * i;
      i = i + 1;
    }
    total = 0;
    k = sq.len() - 1;
    while k >= 0 {
      total = total + sq[k];
      k = k - 1;
    }
    io::println(Str(total));
  )",
               "30\n");
}

// An element of a reference type is a reference: a copy of the array
// shares its elements' objects, and an assigned element or array lets go of
// the ones it replaces.
TEST(FixedArray, ElementsOfReferenceTypes) {
  expectOutput(R"(
    ss: [Str; 3] = ["a", "b", "c"];
    ss[1] = ss[0] + ss[2];
    ss[2] = ss[2].clone();
    copy = ss.clone();
    copy[0] = "z";
    ss = ss.clone();
    io::println(ss[0] + ss[1] + ss[2] + " " + copy[0] + copy[1]);
    grid: [[Str; 3]; 2] = [["a", "b", "c"], ["d", "e", "f"]];
    row = grid[1].clone();
    grid[0] = row.clone();
    grid = [grid[1].clone(), [row[2].clone(), row[1].clone(), row[0].clone()]];
    grid[1][1] = "E";
    io::println(grid[0][0] + grid[1][1] + grid[1][2] + row[1]);
    os: [Str?; 2] = [None, "x"];
    match os[1] {
      s: view Str { io::println("some " + s); }
      None { io::println("none"); }
    }
    ts: [(int, Str); 2] = [(1, "one"), (2, "two")];
    io::println(ts[1].1);
    big: [Str; 6] = ["1", "2", "3", "4", "5", "6"];
    b2 = big.clone();
    b2[5] = "x";
    r: inout = big;
    r[0] = "R";
    io::println(big[0] + big[5] + b2[0] + b2[5]);
  )",
               "aacc zac\ndEde\nsome x\ntwo\nR61x\n");
}

// A call's result or a literal owns its elements: one that initialises a
// place hands them over, one that is only read, passed or dropped lets go
// of them; so do the variables a loop iteration or a return leaves.
TEST(FixedArray, TemporariesAndScopesLetGoOfTheirElements) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Animal {
      name: Str;
      view fn speak() -> Str { return "it " + self.name; }
    }
    impl Animal {
      fn __init__(n: Str) { self.name = move n; }
    }
    class Dog extn Animal {
      view fn speak() -> Str { return "woof " + self.name; }
    }
    impl Dog {
      fn __init__(n: Str) { __super__(move n); }
    }
    class Kennel { first: Str; }
    impl Kennel {
      fn __init__(dogs: view [Animal; 2]) { self.first = dogs[0].speak(); }
      fn pair(extra: [Str; 2]) -> [Str; 2] { return [self.first.clone(), extra[1].clone()]; }
    }
    fn names() -> [Str; 2] { return ["ann", "bob"]; }
    fn shout(xs: [Str; 2]) -> [Str; 2] {
      xs[1] = xs[1] + "!";
      return xs;
    }
    fn rename(xs: inout [Str; 2]) { xs[0] = "q"; }
    fn find(xs: [Str; 5], s: Str) -> int {
      i = 0;
      while i < xs.len() {
        pair: [Str; 2] = [xs[i].clone(), s.clone()];
        if pair[0] == pair[1] {
          return i;
        }
        i = i + 1;
      }
      return -1;
    }
    fn main() -> int {
      i = 0;
      hits = 0;
      while names()[0] == "ann" and i < 3 {
        pair: [Str; 2] = [Str(i), "x"];
        i = i + 1;
        if i == 2 {
          continue;
        }
        if pair[0] == "9" {
          break;
        }
        hits = hits + pair[1].len();
      }
      io::println(Str(hits) + " " + Str(find(["a", "b", "c", "d", "e"], "c")) +
              " " + Str(find(["a", "b", "c", "d", "e"], "z")));
      names();
      ns = shout(names());
      io::println(ns[0] + ns[1] + " " + shout(ns.clone())[1] + " " +
              Str(names().len()) + " " + Str(names()[1].len()));
      rename(ns);
      zoo: [Animal; 2] = [Dog("rex"), Animal("cat")];
      zoo[1] = Dog("fido");
      k = Kennel(zoo);
      p = k.pair(move ns);
      io::println(zoo[1].speak() + ", " + p[0] + ", " + p[1] + ", " +
              k.pair(["x", "y"])[1]);
      match names()[1] {
        "bob" { return 7; }
        _ { return 0; }
      }
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 7);
  EXPECT_EQ(r.StdOut, "2 2 -1\nannbob! bob!! 2 3\n"
                      "woof fido, woof rex, bob!, y\n");
  g.expectNoLeaks("TemporariesAndScopesLetGoOfTheirElements");
}

// A field is held in its object, which releases its references when it
// dies; it is read and written in place, also through a call's result
// (`mk().cells[1][1]`), passed by address and named by an `inout` local.
TEST(FixedArray, Fields) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Grid { cells: [[int; 3]; 2]; tags: [Str; 2]; }
    impl Grid {
      fn set(r: int, c: int, v: int) { self.cells[r][c] = v; }
      view fn at(r: int, c: int) -> int { return self.cells[r][c]; }
      fn rename(i: int, s: Str) { self.tags[i] = move s; }
      view fn row(r: int) -> [int; 3] { return self.cells[r]; }
    }
    class Named { names: [Str; 6]; }
    impl Named {
      fn __init__() { self.names = ["a", "b", "c", "d", "e", "f"]; }
    }
    class More extn Named { extra: [Str; 1]; }
    impl More {
      fn __init__() {
        __super__();
        self.extra = ["x"];
      }
    }
    class Box<T> { xs: [T; 2]; }
    fn mk() -> Grid { return Grid([[1, 2, 3], [4, 5, 6]], ["p", "q"]); }
    fn total(xs: view [int; 3]) -> int { return xs[0] + xs[1] + xs[2]; }
    fn clear(ts: inout [Str; 2]) { ts = ["", ts[0].clone()]; }
    fn main() -> int {
      g = Grid([[1, 2, 3], [4, 5, 6]], ["p", "q"]);
      g.set(1, 2, 60);
      g.rename(0, "P" + g.tags[1]);
      io::println(Str(g.at(1, 2)) + " " + g.tags[0] + " " +
              Str(total(g.cells[0])) + " " + Str(g.cells.len()));
      g.cells[1] = [0, 0, 0];
      r = g.row(0);
      g.cells[0] = [7, 8, 9];
      copy = g.tags.clone();
      g.tags = ["new", g.tags[0].clone()];
      io::println(Str(r[0]) + " " + Str(g.cells[0][0]) + " " +
              Str(g.cells[1][2]) + " " + copy[0] + " " + g.tags[1]);
      io::println(mk().tags[1] + " " + Str(mk().cells[1][1]) + " " +
              Str(total(mk().cells[1])) + " " + Str(mk().tags.len()));
      t = mk().tags;
      mk().tags[0] = "lost";
      m = More();
      clear(g.tags);
      inner: inout = g.tags;
      inner[0] = "in";
      b = Box<Str>(["box", t[0].clone()]);
      io::println(t[0] + m.names[5] + m.extra[0] + " " + g.tags[0] + g.tags[1] +
              " " + b.xs[0] + b.xs[1]);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "60 Pq 6 2\n1 7 0 Pq Pq\nq 5 15 2\npfx innew boxp\n");
  g.expectNoLeaks("Fields");
}

// A slice parameter reads and writes the caller's array in place, whatever
// its length: a variable, a literal, a row, a field, or a slice passed on.
TEST(FixedArray, SliceParameters) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Counter { n: int; tags: [Str; 2]; }
    impl Counter {
      fn __init__(xs: view [int]) {
        self.n = xs.len();
        self.tags = ["a", "b"];
      }
      view fn total(xs: view [int]) -> int { return self.n + sum(xs); }
    }
    fn sum(xs: view [int]) -> int {
      t = 0;
      i = 0;
      while i < xs.len() {
        t = t + xs[i];
        i = i + 1;
      }
      return t;
    }
    fn double(xs: inout [int]) {
      i = 0;
      while i < xs.len() {
        xs[i] = xs[i] * 2;
        i = i + 1;
      }
    }
    fn first(ss: view [Str]) -> int { return ss[0].len() + ss.len(); }
    fn rename(ss: inout [Str], s: Str) { ss[ss.len() - 1] = move s; }
    fn count<T>(xs: view [T]) -> int { return xs.len(); }
    fn pass(xs: view [int]) -> int { return sum(xs) + count(xs); }
    fn main() -> int {
      a: [int; 3] = [1, 2, 3];
      b: [int; 5] = [1; 5];
      double(a);
      io::println(Str(sum(a)) + " " + Str(sum(b)) + " " + Str(sum([10, 20])) +
              " " + Str(pass(a)) + " " + Str(count(b)));
      ss: [Str; 2] = ["ab", "c"];
      rename(ss, "zzz");
      io::println(Str(first(ss)) + " " + ss[1] + " " + Str(first(["hello"])));
      c = Counter(b);
      rename(c.tags, "B" + c.tags[1]);
      grid: [[int; 3]; 2] = [[1, 2, 3], [4, 5, 6]];
      io::println(Str(c.total(a)) + " " + Str(c.total([1])) + " " + c.tags[1] +
              " " + Str(sum(grid[1])));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "12 5 30 15 5\n4 zzz 6\n17 6 Bb 15\n");
  g.expectNoLeaks("SliceParameters");
}

// An element can be an optional value: held inline (a zeroed one is None),
// matched, compared with None and printed, also through a slice.
TEST(FixedArray, OptionalElements) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn total(xs: view [int?]) -> int {
      t = 0;
      i = 0;
      while i < xs.len() {
        match xs[i] {
          n: int { t = t + n; }
          None { t = t + 100; }
        }
        i = i + 1;
      }
      return t;
    }
    fn main() -> int {
      os: [int?; 3] = [1, None, 3];
      os[0] = None;
      os[2] = os[2];
      fs: [float?; 2] = [2, None];
      bs: [bool?; 2] = [None, True];
      cs: [char?; 1] = ['x'];
      copy = os;
      copy[1] = 7;
      io::println(Str(total(os)) + " " + Str(total(copy)) + " " +
              Str(total([None, 5])));
      io::println(fs[0]);
      io::println(fs[1]);
      io::println(bs[1]);
      io::println(cs[0]);
      if os[1] == None and copy[1] != None { io::println("eq ok"); }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "203 110 105\n2\nNone\nTrue\nx\neq ok\n");
  g.expectNoLeaks("OptionalElements");
}

// A `_` length is the initializer's: a literal's element count (its first
// element's lengths for a nested `_`) or the length of the array a call
// returns.
TEST(FixedArray, InferredLengths) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class A {
      n: int;
      view fn tag() -> Str { return "A" + Str(self.n); }
    }
    impl A {
      fn __init__(n: int) { self.n = n; }
    }
    class B extn A {
      view fn tag() -> Str { return "B" + Str(self.n); }
    }
    impl B {
      fn __init__(n: int) { __super__(n); }
    }
    fn fill<T is Copyable>(v: T) -> [T; 3] { return [v, v, v]; }
    fn rows() -> [[int; 3]; 2] { return [[1, 2, 3], [4, 5, 6]]; }
    fn main() -> int {
      x: [[int; _]; _] = [[1, 2, 3], [4, 5, 6]];
      y: [A; _] = [B(1), A(2), B(3)];
      z: [float; _] = fill<float>(1.5);
      w: [[int; _]; 2] = rows();
      let v: [char; _] = ['h', 'i'];
      f: [float; _] = [1, 2];
      copy: [[int; _]; _] = [x[1], x[0], [7, 8, 9]];
      io::println(Str(x.len()) + " " + Str(x[1].len()) + " " + Str(x[1][2]) + " " +
              y[0].tag() + y[1].tag() + y[2].tag() + " " + Str(z.len()) +
              Str(z[2]) + " " + Str(w[1][0]) + " " + Str(v[1]) + " " +
              Str(f[0] / 4.0) + " " + Str(copy[0][0]) + Str(copy[2][2]));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2 3 6 B1A2B3 31.5 4 i 0.25 49\n");
  g.expectNoLeaks("InferredLengths");
}

// `[v; n]` is n copies of v: a zero fills the whole array (all 16384 slots
// of the largest), any other value is stored in every slot, and an `int`
// into a `[float; n]` is promoted.
TEST(FixedArray, RepeatLiteralsOfScalars) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn sum(xs: view [int]) -> int {
      t = 0;
      i = 0;
      while i < xs.len() {
        t = t + xs[i];
        i = i + 1;
      }
      return t;
    }
    fn main() -> int {
      zs: [int; 16384] = [0; 16384];
      zs[16383] = 5;
      io::println(Str(zs.len()) + " " + Str(zs[0]) + " " + Str(zs[8191]) + " " +
              Str(sum(zs)));
      x = 3;
      sevens = [x + 4; 6];
      sevens[0] = 0;
      fives = [5; 5];
      io::println(Str(sum(sevens)) + " " + Str(sum(fives)) + " " +
              Str(sum([2; 3])) + " " + Str(sevens.len()));
      fs: [float; 4] = [0; 4];
      fs[1] = 1.5;
      gs = [2.5; 3];
      bs = [True; 5];
      bs[4] = False;
      cs = ['x'; 2];
      zc = ['\0'; 3];
      zb = [False; 2];
      io::println(Str(fs[0] + fs[3]) + " " + Str(fs[1]) + " " + Str(gs[2]) + " " +
              Str(bs[0]) + Str(bs[4]) + " " + Str(cs[0]) + Str(cs[1]) + " " +
              Str(int(zc[2])) + " " + Str(zb[1]));
      grid = [[1; 3]; 2];
      grid[0][0] = 9;
      io::println(Str(grid[0][0]) + " " + Str(grid[1][0]) + " " +
              Str(sum(grid[1])));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "16384 0 0 5\n35 25 6 6\n0 1.5 2.5 TrueFalse xx 0 "
                      "False\n9 1 3\n");
  g.expectNoLeaks("RepeatLiteralsOfScalars");
}

// A Copyable v is evaluated once and copied: a call returning an `int` runs
// once, and a struct holding a `shared` Node puts that one Node in every
// slot (as `[k; 3]` of the `shared` k itself does since #368; the test
// keeps the struct).  Any other v is evaluated for each slot: `[Node(1); 3]`
// makes three Nodes, `[Str(7); 2]` two strings, a nested array a row each, and
// a call returning a `Str` runs once per slot.  A variable or an element that
// is not Copyable is cloned for each (`[s.clone(); 3]`); repeated as it is, it
// is an error.
TEST(FixedArray, RepeatLiteralsOfReferences) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    class Node { v: int; }
    impl Node { fn __init__(v: int) { self.v = v; } }
    struct Ref { n: shared mutable Node; }
    class Counter {
      n: int;
      fn next() -> int {
        self.n = self.n + 1;
        return self.n * 10;
      }
      fn label() -> Str {
        self.n = self.n + 1;
        return Str(self.n);
      }
    }
    fn main() -> int {
      s = "ab";
      ss = [s.clone(); 3];
      ss[1] = "c";
      ts = [Str(7); 2];
      io::println(ss[0] + ss[1] + ss[2] + " " + ts[0] + ts[1] + " " + s);
      nodes = [Node(1); 3];
      nodes[0].v = 42;
      io::println(Str(nodes[0].v) + " " + Str(nodes[1].v) + " " + Str(nodes[2].v));
      k: shared mutable = Node(2);
      refs = [Ref(k); 3];
      refs[0].n.v = 43;
      io::println(Str(refs[1].n.v) + " " + Str(refs[2].n.v) + " " + Str(k.v));
      grid: [[Str; 3]; 3] = [[s + "!"; 3]; 3];
      grid[1][1] = "x";
      grid[2] = [grid[1][1].clone(); 3];
      io::println(grid[0][1] + grid[1][1] + grid[1][0] + grid[2][2]);
      os: [int?; 4] = [None; 4];
      os[2] = 5;
      ps: [float?; 2] = [1; 2];
      io::println(os[0]);
      io::println(os[2]);
      io::println(ps[1]);
      ns: [Node?; 3] = [None; 3];
      ns[1] = mem::replace(nodes[0], Node(0));
      match ns[1] {
        n: view Node { io::println("node " + Str(n.v)); }
        None { io::println("none"); }
      }
      match ns[2] {
        n: view Node { io::println("node " + Str(n.v)); }
        None { io::println("none"); }
      }
      c = Counter(0);
      tens = [c.next(); 4];
      io::println(Str(c.n) + " " + Str(tens[0] + tens[3]));
      labels = [c.label(); 3];
      io::println(Str(c.n) + " " + labels[0] + labels[1] + labels[2]);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "abcab 77 ab\n42 1 1\n43 43 43\nab!xab!x\nNone\n5\n1\n"
                      "node 42\nnone\n1 20\n4 234\n");
  g.expectNoLeaks("RepeatLiteralsOfReferences");
  // A variable's Str and an element's row, repeated as they are.
  for (const char *v : {"s", "grid[1]"}) {
    auto e = compileAndRun(std::string(R"(
      fn main() -> int {
        s = "ab";
        grid: [[Str; 2]; 2] = [["x"; 2]; 2];
        xs = [)") + v + R"(; 3];
        return 0;
      }
    )");
    EXPECT_FALSE(e.CompileOk) << v;
    EXPECT_NE(e.StdErr.find("'[v; n]' evaluates its value for each of its 3 "
                            "elements, and '" +
                            std::string(v) + "' (a '"),
              std::string::npos)
        << e.StdErr;
    EXPECT_NE(e.StdErr.find("') is not Copyable: write a value made for each, "
                            "such as '[" +
                            std::string(v) + ".clone(); 3]'"),
              std::string::npos)
        << e.StdErr;
  }
}

// A struct's or a variant's field may be a fixed-size array (#521), held in
// place: copied, cloned and moved with its struct, its elements places
// (an `inout` argument, an `inout` arm's writes), released with it.
TEST(FixedArray, StructAndVariantFields) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::collections as cl;
    class Node { v: int; }
    struct P { a: [int; 3]; names: [Str; 2]; }
    struct R { nodes: [Node; 2]; n: int; }
    enum Sh { Tri(sides: [int; 3], tags: [Str; 2]), Dot }
    fn bump(n: inout int) { n = n + 1; }
    fn grow(p: inout P) { p.a[2] = p.a[2] * 10; }
    fn main() -> int {
      p = P([1, 2, 3], ["ab", "c"]);
      q = p.clone();
      q.a[0] = 9;
      q.names[1] = "zz";
      bump(p.a[1]);
      grow(p);
      io::println(Str(p.a[0]) + " " + Str(p.a[1]) + " " + Str(p.a[2]) + " " + p.names[1]);
      io::println(Str(q.a[0]) + " " + q.names[1] + " " + Str(q.a == p.a) + " " + Str(q.names.len()));
      r = move q;
      io::println(r.names[0] + r.names[1]);
      ps = cl::List<P>();
      ps.push(move r);
      io::println(ps.at(0).names[1]);
      k = R([Node(1), Node(2)], 3);
      k.nodes[1].v = 20;
      m = move k;
      io::println(Str(m.nodes[0].v + m.nodes[1].v + m.n));
      s = Sh::Tri([3, 4, 5], ["x", "y"]);
      match s { t: inout Tri { t.sides[0] = 30; t.tags[1] = "yy"; } Dot { } }
      match s { t: view Tri { io::println(Str(t.sides[0] + t.sides[2]) + " " + t.tags[1]); } Dot { io::println("dot"); } }
      u = Sh::Dot;
      match u { t: view Tri { io::println(t.tags[0]); } Dot { io::println("dot"); } }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 3 30 c\n9 zz False 2\nabzz\nzz\n24\n35 yy\ndot\n");
  g.expectNoLeaks("StructAndVariantFields");
}

// An array is a tuple's element, an optional's value (a literal, a
// variable, a call or None), a result's value and a type argument: a
// generic class's field, a list's, a map's and a box's element (#521).
TEST(FixedArray, TupleElementsOptionalsAndTypeArguments) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::collections as cl;
    import ::memory as mem;
    class Bad is Raisable { view fn message() -> Str => "bad"; }
    class Holder<T is Copyable> { v: T; view fn get() -> T => self.v; }
    fn id<T>(x: T) -> T { return x; }
    fn pick(c: bool) -> [Str; 2] ! Bad {
      if c { return ["p", "q"]; }
      raise Bad();
    }
    fn mk(n: int) -> [int; 2]? {
      if n > 0 { return [n, n + 1]; }
      return None;
    }
    fn show(o: view [Str; 2]?) {
      match o { v: view [Str; 2] { io::println(v[0] + v[1]); } None { io::println("none"); } }
    }
    fn main() -> int {
      t = (1, ["a", "b"]);
      n, names = move t;
      io::println(Str(n) + names[1]);
      u: ([int; 2], Str) = ([4, 5], "u");
      io::println(Str(u.0[1]) + u.1);
      a = [7, 8];
      o: [int; 2]? = a;
      match o { v: [int; 2] { io::println(v[1]); } None { io::println(0); } }
      match mk(3) { v: [int; 2] { io::println(v[0] + v[1]); } None { io::println(0); } }
      match mk(0) { v: [int; 2] { io::println(v[0]); } None { io::println("none"); } }
      so: [Str; 2]? = ["s", "t"];
      show(so);
      so = None;
      show(so);
      h = Holder([1, 2, 3]);
      io::println(h.get()[2]);
      l = cl::List<[Str; 2]>();
      l.push(["x", "yy"]);
      l.push(["zzz", "w"]);
      io::println(l.at(1)[0] + Str(l.len()));
      m = cl::HashMap<Str, [int; 2]>();
      m.put("k", [10, 11]);
      io::println(m.get("k")[1]);
      let b = mem::Box(["p", "q"]);
      io::println(b.get()[1]);
      io::println(id([6, 7])[0]);
      match pick(True) { v: [Str; 2] { io::println(v[1]); } !e: Bad { io::println(e.message()); } }
      match pick(False) { v: [Str; 2] { io::println(v[1]); } !e: Bad { io::println(e.message()); } }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "1b\n5u\n8\n7\nnone\nst\nnone\n3\nzzz2\n11\nq\n6\nq\nbad\n");
  g.expectNoLeaks("TupleElementsOptionalsAndTypeArguments");
}

// A conditional's arms may be arrays (#541): literals, variables, calls and
// arrays of arrays, into a local, an annotated one and a result.
TEST(FixedArray, Conditionals) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn pick(c: bool, a: [int; 2], b: [int; 2]) -> [int; 2] {
      return if c then a else b;
    }
    fn mk(n: int) -> [int; 2] { return [n, n + 1]; }
    fn main() -> int {
      c = 2;
      k = if c > 1 then [1, 2] else [3, 4];
      io::println(Str(k[0]) + " " + Str(pick(c < 1, [1, 2], [3, 4])[0]));
      j: [int; 2] = if c < 1 then mk(10) else mk(20);
      io::println(j[1]);
      a = ["p", "qq"];
      b = ["rrr", "s"];
      w = if c > 5 then a.clone() else move b;
      io::println(w[0] + a[1]);
      x = if c > 1 then ["m", "n"] else ["o", "p"];
      io::println(x[1]);
      g = if c > 1 then [[1, 2], [3, 4]] else [[0, 0], [0, 0]];
      io::println(g[1][0]);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 3\n21\nrrrqq\nn\n3\n");
  g.expectNoLeaks("Conditionals");
}

// Elements and arms join part by part (#538): a class and a subclass of an
// ancestor of it join to that ancestor inside tuples and arrays, and an arm
// of an array literal widens the other arm's array to the join.
TEST(FixedArray, ClassPartsJoinToTheirAncestor) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Base { view fn name() -> Str => "base"; }
    class Sub extn Base { view fn name() -> Str => "sub"; }
    class Sub2 extn Base { view fn name() -> Str => "sub2"; }
    fn pick(c: bool) -> Str {
      let t = if c then (Base(), 1) else (Sub(), 2);
      return t.0.name();
    }
    fn arms(c: bool) -> Str {
      let a = if c then [Sub(), Sub()] else [Base(), Sub2()];
      let b = if c then [Base(), Sub2()] else [Sub(), Sub()];
      let n = if c then [[Sub()]] else [[Base()]];
      let e = if c then [(Sub(), 1)] else [(Sub2(), 2)];
      x: Sub? = Sub();
      let m = if c then [move x, None] else [Base(), Sub2()];
      return a[1].name() + b[1].name() + n[0][0].name() + e[0].0.name() +
             name(m[1]);
    }
    fn name(b: view Base?) -> Str {
      match b { x: view Base { return x.name(); } None { return "none"; } }
    }
    fn main() -> int {
      let pairs = [(Base(), 1), (Sub(), 2)];
      let rows = [[Base(), Sub()], [Sub(), Sub2()]];
      io::println(pairs[1].0.name() + " " + rows[1][1].name() + " " +
                  pick(False) + " " + pick(True));
      io::println(arms(True) + " " + arms(False));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "sub sub2 sub base\nsubsub2subsubnone sub2subbasesub2sub2\n");
  g.expectNoLeaks("ClassPartsJoinToTheirAncestor");
}

// A conditional typed on its own (an outer conditional's arm typed first, an
// array literal's element) takes the join as its arms would alone.
TEST(FixedArray, AConditionalTakesTheJoinAsItsArmsWould) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Base { view fn name() -> Str => "base"; }
    class Sub extn Base { view fn name() -> Str => "sub"; }
    fn arr(c: bool, d: bool) -> Str {
      let a = if c then (if d then [Sub()] else [Sub()]) else [Base()];
      return a[0].name();
    }
    fn tup(c: bool, d: bool) -> Str {
      let t = if c then (if d then (1, "a") else (2, "b")) else (None, "c");
      match t.0 { v: int { return Str(v) + t.1; } None { return "-" + t.1; } }
    }
    fn nested(c: bool, d: bool) -> Str {
      let a = if c then [if d then [Sub()] else [Sub()]] else [[Base()]];
      return a[0][0].name();
    }
    fn elem(d: bool) -> Str {
      let a = [if d then [Sub()] else [Sub()], [Base()]];
      return a[0][0].name() + a[1][0].name();
    }
    fn optArm(c: bool, d: bool) -> Str {
      let a = if c then (if d then [Sub()] else None) else [Base()];
      match a { v: view [Base; 1] { return v[0].name(); } None { return "-"; } }
    }
    fn ints(c: bool, d: bool) -> Str {
      let a = if c then (if d then [1, 2] else [3, 4]) else [None, 5];
      match a[0] { v: int { return Str(v); } None { return "-"; } }
    }
    fn strs(c: bool, d: bool) -> Str {
      let a = if c then (if d then [("x", 1)] else [("y", 2)]) else [("z", None)];
      match a[0].1 { v: int { return a[0].0 + Str(v); } None { return a[0].0 + "!"; } }
    }
    fn main() -> int {
      for i in 0..4 {
        let c = i < 2;
        let d = i % 2 == 0;
        io::println(arr(c, d) + " " + tup(c, d) + " " + nested(c, d) + " " +
                    elem(d) + " " + optArm(c, d) + " " + ints(c, d) + " " +
                    strs(c, d));
      }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "sub 1a sub subbase sub 1 x1\n"
                      "sub 2b sub subbase - 3 y2\n"
                      "base -c base subbase base - z!\n"
                      "base -c base subbase base - z!\n");
  g.expectNoLeaks("AConditionalTakesTheJoinAsItsArmsWould");
}

// A `view` or `inout` result of an array (#524): part of a `view` or `inout`
// parameter (a struct's field, a row) or of `self`, read and written
// through it, and passed on to a slice.
TEST(FixedArray, BorrowedResults) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    struct Pair { names: [Str; 2]; n: int; }
    fn names(p: view Pair) -> view [Str; 2] { return p.names; }
    fn namesMut(p: inout Pair) -> inout [Str; 2] { return p.names; }
    fn row(m: view [[int; 3]; 2], i: int) -> view [int; 3] { return m[i]; }
    fn rowMut(m: inout [[int; 3]; 2], i: int) -> inout [int; 3] { return m[i]; }
    fn total(xs: view [int; 3]) -> int { return xs[0] + xs[1] + xs[2]; }
    fn fill(xs: inout [int]) { xs[0] = 100; }
    class Grid {
      cells: [int; 3];
      view fn r() -> view [int; 3] { return self.cells; }
      fn w() -> inout [int; 3] { return self.cells; }
    }
    fn main() -> int {
      p = Pair(["ab", "c"], 1);
      n: view = names(p);
      io::println(n[0] + names(p)[1]);
      w: inout = namesMut(p);
      w[1] = "zz";
      io::println(p.names[1]);
      m = [[1, 2, 3], [4, 5, 6]];
      io::println(Str(total(row(m, 1))) + " " + Str(row(m, 0)[2]));
      q: inout = rowMut(m, 0);
      q[1] = 50;
      fill(rowMut(m, 1));
      io::println(Str(m[0][1]) + " " + Str(m[1][0]));
      g = Grid([7, 8, 9]);
      x: inout = g.w();
      x[0] = 70;
      io::println(Str(g.r()[0]) + " " + Str(total(g.r())));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "abc\nzz\n15 3\n50 100\n70 87\n");
  g.expectNoLeaks("BorrowedResults");
}

// A requirement takes a slice and an array and returns an array or a borrow
// of one (#513), called on the class and through a bound.
TEST(FixedArray, TraitRequirements) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    trait Rows {
      view fn sum(xs: view [int]) -> int;
      view fn second(a: [int; 3]) -> int;
      view fn made() -> [int; 3];
      fn put(xs: inout [int]);
      view fn r() -> view [int; 3];
      fn w() -> inout [int; 3];
    }
    class C is Rows {
      cells: [int; 3];
      view fn sum(xs: view [int]) -> int {
        t = 0;
        for i in 0..xs.len() { t = t + xs[i]; }
        return t;
      }
      view fn second(a: [int; 3]) -> int => a[1];
      view fn made() -> [int; 3] => [1, 2, 3];
      fn put(xs: inout [int]) { xs[0] = 42; }
      view fn r() -> view [int; 3] { return self.cells; }
      fn w() -> inout [int; 3] { return self.cells; }
    }
    fn through<T is Rows>(t: inout T) -> int {
      a = t.made();
      t.put(a);
      x: inout = t.w();
      x[2] = 5;
      return t.sum(a) + t.second(t.made()) + t.r()[2];
    }
    fn main() -> int {
      c = C([0, 0, 0]);
      io::println(c.sum(c.made()) + c.second(c.made()));
      io::println(through(c));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "8\n54\n");
  g.expectNoLeaks("TraitRequirements");
}

// A slice's element is an `inout` place (#523): its address in the array the
// caller lent, after the bounds check, for an argument, an `inout` local, an
// `inout` arm and an `inout` result, and a field of one; unique elements
// move between slots by `mem::swap`, `mem::replace` and `mem::take`.
TEST(FixedArray, ASlicesElementIsAnInoutPlace) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    class Node { n: int; }
    struct P { x: int; name: Str; }
    impl P {
      fn grow() { self.x = self.x + 1; self.name = self.name + "!"; }
    }
    fn bump(n: inout int) { n = n + 1; }
    fn twice(xs: inout [int]) {
      xs[0] = xs[0] * 2;
      bump(xs[0]);
      bump(xs[xs.len() - 1]);
    }
    fn first(xs: inout [int]) -> inout int { return xs[0]; }
    fn viaLocal(xs: inout [int]) {
      r: inout = xs[1];
      r = r + 100;
    }
    fn swapEnds(xs: inout [Node]) { mem::swap(xs[0], xs[2]); }
    fn takeFirst(xs: inout [Node?]) -> Node? { return mem::take(xs[0]); }
    fn bumpFirst(xs: inout [Node?]) {
      match xs[0] {
        n: inout Node { n = Node(n.n + 1); }
        _ { }
      }
    }
    fn ps(xs: inout [P]) {
      xs[0].grow();
      bump(xs[1].x);
      old = mem::replace(xs[1].name, "new");
      xs[0].name = xs[0].name + old;
    }
    fn fill(xs: inout [int]) { xs[0] = 9; }
    fn rows(m: inout [[int; 3]]) {
      fill(m[1]);
      bump(m[0][2]);
    }
    fn main() -> int {
      xs = [1, 2, 3];
      twice(xs);
      bump(first(xs));
      viaLocal(xs);
      io::println(Str(xs[0]) + " " + Str(xs[1]) + " " + Str(xs[2]));
      ns = [Node(1), Node(2), Node(3)];
      swapEnds(ns);
      os: [Node?; 2] = [Node(1), None];
      bumpFirst(os);
      let t = takeFirst(os);
      match t { n: view Node { io::print(Str(n.n)); } _ { } }
      match os[0] { n: view Node { io::print(" kept"); } None { io::print(" taken"); } }
      io::println(" " + Str(ns[0].n) + Str(ns[2].n));
      a = [P(1, "a"), P(2, "b")];
      ps(a);
      m = [[1, 2, 3], [4, 5, 6]];
      rows(m);
      io::println(Str(a[0].x) + a[0].name + " " + Str(a[1].x) + a[1].name +
                  " " + Str(m[0][2]) + Str(m[1][0]));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "4 102 4\n2 taken 31\n2a!b 3new 49\n");
  g.expectNoLeaks("ASlicesElementIsAnInoutPlace");
}
