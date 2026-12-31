// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen / E2E tests for tuples, values held in place: a copy of one
// (`.clone()`) has references of its own, a move hands them over, and a
// variable's, an element's or a field's are released when it goes.  Every
// runtime test runs under the tracking
// allocator and asserts zero live heap blocks afterwards, so each case checks
// both the observable output and that every reference a tuple holds is
// released exactly once.

#include "CodeGenTestUtils.h"
#include "Names.h"
#include "paykan/pir/PIR.h"
#include <gtest/gtest.h>

extern "C" {
#include "Runtime.h"
}

using namespace paykan::test;

// An inline optional in memory (an `int?[n]` element, a field, a native
// function's PaykanType) is C's `{ bool present; T value; }`: the
// size and alignment the lowering gives the runtime are that struct's.
namespace {
template <typename T> struct OptLayout {
  bool present;
  T value;
};
template <typename T> constexpr bool sameLayout(paykan::pir::Type t) {
  return paykan::pir::storeSize(t) == int64_t(sizeof(OptLayout<T>)) &&
         paykan::pir::storeAlign(t) == int64_t(alignof(OptLayout<T>));
}
} // namespace
static_assert(sameLayout<int64_t>(paykan::pir::Type::OptI64),
              "optional layout ABI drift");
static_assert(sameLayout<double>(paykan::pir::Type::OptF64),
              "optional layout ABI drift");
static_assert(sameLayout<bool>(paykan::pir::Type::OptBool),
              "optional layout ABI drift");
static_assert(sameLayout<int8_t>(paykan::pir::Type::OptChar),
              "optional layout ABI drift");

// Likewise the type kinds a generic native function is passed.
static_assert(int(paykan::names::kNativeKindInt) == int(PAYKAN_KIND_INT),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindFloat) == int(PAYKAN_KIND_FLOAT),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindBool) == int(PAYKAN_KIND_BOOL),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindChar) == int(PAYKAN_KIND_CHAR),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindObject) == int(PAYKAN_KIND_OBJECT),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindOptional) ==
                  int(PAYKAN_KIND_OPTIONAL),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindTuple) == int(PAYKAN_KIND_TUPLE),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindUInt) == int(PAYKAN_KIND_UINT),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindEnum) == int(PAYKAN_KIND_ENUM),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindCustom) == int(PAYKAN_KIND_CUSTOM),
              "native type-kind ABI drift");
static_assert(int(paykan::names::kNativeKindArray) == int(PAYKAN_KIND_ARRAY),
              "native type-kind ABI drift");

// -- Literals, element reads, printing

TEST(Tuple, PrimitiveElementsRoundTrip) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      t = (1, 2.5, True, 'c');
      io::println(Str<int>(t.0));
      io::println(Str<float>(t.1));
      io::println(Str<bool>(t.2));
      io::println(Str<char>(t.3));
      io::println(t);
      return t.0 + 41;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1\n2.5\nTrue\nc\n(1, 2.5, True, c)\n");
  EXPECT_EQ(r.ExitCode, 42);
  g.expectNoLeaks("PrimitiveElementsRoundTrip");
}

TEST(Tuple, StrElements) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      t = (1, "a");
      s: Str = t.1.clone();   // a new owner, of a copy of the element
      x = t.1.clone();        // implicit declaration, same rule
      io::println(s + x + t.1);
      io::println(t);
      u: (Str, Str) = ("p" + "q", move s);   // concat temp and owned var as elements
      io::println(u.0 + u.1);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "aaa\n(1, a)\npqa\n");
  g.expectNoLeaks("StrElements");
}

TEST(Tuple, NestedTuples) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      t = ((1, "x"), (2.5, ("deep", True)));
      io::println(t);
      inner = t.1.clone();
      io::println(inner.1.0);
      io::println(t.0.1);
      io::println(Str<int>(t.0.0 + 1));
      io::println(Str<bool>(t.1.1.1));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "((1, x), (2.5, (deep, True)))\ndeep\nx\n2\nTrue\n");
  g.expectNoLeaks("NestedTuples");
}

TEST(Tuple, TupleInArray) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      pairs: [(int, Str); 3] = [(1, "one"), (2, "two"), (3, "three")];
      io::println(pairs[2].1);
      io::println(pairs[0]);
      io::println(Str<int>(pairs.len()));
      p = pairs[1].clone();    // element copied to a new owner
      io::println(p.1);
      pairs[0] = (10, "ten");  // releases the old element's references
      io::println(pairs[0]);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "three\n(1, one)\n3\ntwo\n(10, ten)\n");
  g.expectNoLeaks("TupleInArray");
}

// -- Multiple return and destructuring

TEST(Tuple, MultipleReturnAndDestructuring) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn divmod(a: int, b: int) -> (int, int) {
      return (a / b, a % b);
    }
    fn named() -> (Str, int) {
      return ("seven", 7);
    }
    fn main() -> int {
      q, r = divmod(7, 2);
      io::println(Str<int>(q) + " " + Str<int>(r));
      name, n = named();
      io::println(name);
      _, only = named();
      io::println(Str<int>(only));
      first: Str, _ = named();
      io::println(first);
      q, r = divmod(9, 4);         // re-assign existing q, r
      io::println(Str<int>(q) + " " + Str<int>(r));
      f: float, _ = (1, 2);        // int -> float into an annotated target
      io::println(Str<float>(f));
      return q + r + n;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3 1\nseven\n7\nseven\n2 1\n1\n");
  EXPECT_EQ(r.ExitCode, 10);
  g.expectNoLeaks("MultipleReturnAndDestructuring");
}

TEST(Tuple, DestructureReassignsRefVariables) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      s: Str = "old";
      w: Str = "w" + "x";
      s, w = ("new", "abc");          // both old boxes released
      io::println(s);
      io::println(Str<int>(w.len()));
      o: Obj? = None;
      o, s = ("boxed", "again");      // a None variable takes a reference
      io::println(o);
      io::println(s);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "new\n3\nboxed\nagain\n");
  g.expectNoLeaks("DestructureReassignsRefVariables");
}

TEST(Tuple, DestructureFromVariableAndLiteralKeepsSource) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      t = ("a", "b");
      x, y = t.clone();        // t stays alive and usable
      io::println(x + y + t.0);
      a, b = ("lit", "eral");  // temporary released after extraction
      io::println(a + b);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "aba\nliteral\n");
  g.expectNoLeaks("DestructureFromVariableAndLiteralKeepsSource");
}

// -- Ownership: temporaries, copies, parameters

TEST(Tuple, CallRootedIndexTearsDownTemporary) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn mk() -> (Str, int) { return ("tmp", 3); }
    fn main() -> int {
      io::println(mk().0);              // ref element retained, temporary released
      io::println(Str<int>(mk().1));      // primitive element copied out
      n: int = mk().0.len();        // element used as a receiver
      io::println(Str<int>(n));
      s = mk().0;                   // element bound to a new owner
      io::println(s);
      io::println(("x", "y").1);        // literal receiver
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "tmp\n3\n3\ntmp\ny\n");
  g.expectNoLeaks("CallRootedIndexTearsDownTemporary");
}

TEST(Tuple, TupleCopiedAndPassed) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn take(p: (Str, int)) -> Str { return p.0.clone(); }
    fn main() -> int {
      t = ("moved", 1);
      u = move t;
      io::println(u.0);
      io::println(take(u.clone()));   // the callee's own copy, released there
      v = ("again", 2);
      w: (Str, int) = v.clone();
      v = ("revived", 3);
      io::println(w.0 + v.0);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "moved\nmoved\nagainrevived\n");
  g.expectNoLeaks("TupleCopiedAndPassed");
}

TEST(Tuple, PassedToFunctionsAndReturnedThrough) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn swap(p: (int, Str)) -> (Str, int) { return (p.1.clone(), p.0); }
    fn same(p: (int, Str)) -> (int, Str) { return p; }
    fn main() -> int {
      t = (1, "one");
      s, n = swap(t.clone());
      io::println(s + Str<int>(n));
      u = same(t.clone());
      io::println(u);
      io::println(same((2, "two")));
      x, y = swap(same(move t));
      io::println(x);
      return n;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "one1\n(1, one)\n(2, two)\none\n");
  EXPECT_EQ(r.ExitCode, 1);
  g.expectNoLeaks("PassedToFunctionsAndReturnedThrough");
}

// -- Tuples in classes

TEST(Tuple, TupleFieldInClass) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Holder {
      pair: (int, Str);
      fn get() -> (int, Str) { return self.pair.clone(); }
      fn first() -> int { return self.pair.0; }
      fn second() -> Str { return self.pair.1.clone(); }
      fn reset() { self.pair = (0, "zero"); }
    }

    impl Holder {
      fn __init__(p: (int, Str)) { self.pair = move p; }
    }
    fn main() -> int {
      h: Holder = Holder((9, "nine"));
      a, b = h.get();
      io::println(Str<int>(a) + b);
      io::println(h.pair);
      io::println(h.pair.1 + Str<int>(h.first()));
      io::println(h.second());
      h.reset();              // old references released by the store
      io::println(h.pair);
      h.pair = (5, "five");   // field assignment from a literal
      io::println(h.get().1);     // call-rooted element read
      return h.first();
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "9nine\n(9, nine)\nnine9\nnine\n(0, zero)\nfive\n");
  EXPECT_EQ(r.ExitCode, 5);
  g.expectNoLeaks("TupleFieldInClass");
}

// The `shared mutable` Point is held in a struct's field, which the tuple holds
// (a tuple element can be `shared mutable` itself since #368; the test keeps
// the struct, and so its printing).
TEST(Tuple, ClassInstanceElements) {
  LeakGuard g;
  // Delimited raw string: the Paykan source contains `")"`.
  auto r = compileAndRun(R"pkn(import ::io;
    class Point {
      x: int;
      y: int;
      view fn toString() -> Str {
        return "P(" + Str<int>(self.x) + "," + Str<int>(self.y) + ")";
      }
    }

    impl Point {
      fn __init__(x: int, y: int) { self.x = x; self.y = y; }
    }
    struct PointRef { p: shared mutable Point; }
    fn main() -> int {
      t: (Str, PointRef) = ("origin", PointRef(Point(0, 0)));
      io::println(t);
      io::println(t.1.p.toString());
      io::println(Str<int>(t.1.p.x));
      p: shared mutable Point = t.1.p;
      p.x = 7;                  // shared object: visible through the tuple
      io::println(Str<int>(t.1.p.x));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "(origin, PointRef(p: P(0,0)))\nP(0,0)\n0\n7\n");
  g.expectNoLeaks("ClassInstanceElements");
}

// -- Equality and toString

TEST(Tuple, EqualityIsElementWise) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Thing;
    impl Thing { fn __init__() {} }
    fn main() -> int {
      a = (1, "s");
      b = (1, "s");
      c = (2, "s");
      io::println(Str<bool>(a == b));         // content-equal Str elements
      io::println(Str<bool>(a != b));
      io::println(Str<bool>(a == c));
      io::println(Str<bool>((1, 2) == (1, 2)));   // two temporaries
      n = ((1, "x"), 2.5);
      m = ((1, "x"), 2.5);
      io::println(Str<bool>(n == m));          // nested tuples compare deeply
      p = (Thing(), 1);
      w = (Thing(), 1);
      io::println(Str<bool>(p == p));          // the same Thing: identity equals
      io::println(Str<bool>(p == w));          // distinct Things
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\nFalse\nFalse\nTrue\nTrue\nTrue\nFalse\n");
  g.expectNoLeaks("EqualityIsElementWise");
}

TEST(Tuple, ToStringAndPrint) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn show(t: (int, Str?)) { io::println(t); }
    fn main() -> int {
      t = (1, "a");
      s: Str = t.toString();
      io::println(s + "!");
      io::print(t);
      io::println(" " + t.toString() + " " + t.toString());
      show((2, None));
      show(move t);
      io::println(("q", 'z').toString());
      io::printerrln((3, "e"));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "(1, a)!\n(1, a) (1, a) (1, a)\n(2, None)\n(1, a)\n(q, z)\n");
  EXPECT_NE(r.StdErr.find("(3, e)\n"), std::string::npos) << r.StdErr;
  g.expectNoLeaks("ToStringAndPrint");
}

TEST(Tuple, EnumElementsAndScopes) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    enum Color { Red, Green }
    fn main() -> int {
      i: int = 0;
      while i < 3 {
        t = (Color::Green, "g" + Str<int>(i));   // fresh tuple each iteration
        if t.0 == Color::Green { io::println(t.1); }
        i = i + 1;
      }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "g0\ng1\ng2\n");
  g.expectNoLeaks("EnumElementsAndScopes");
}

// #71: literals take their destination's element types.  A `None` tuple
// element is the null box of its `T?` element (so `match` sees None, not a
// boxed `None` object), and array literals of tuples mixing `int` and `int?`
// take the declared element type, in every typed sink.
TEST(Tuple, LiteralsTakeTheDestinationsOptionalElementTypes) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node { v: int; }
    impl Node { fn __init__(v: int) { self.v = v; } }
    class Holder {
      t: [(Str, int?); 3];
      fn put(xs: [(Str, int?); 3]) { self.t = move xs; }
    }

    impl Holder {
      fn __init__() { self.t = [("", None), ("", None), ("", None)]; }
    }
    fn which(n: view Node?) -> Str { match n { x: view Node { return "node"; } None { return "none"; } } }
    fn val(n: int?) -> Str { match n { x: int { return Str<int>(x); } None { return "none"; } } }
    fn count(xs: view [(Str, int?)]) -> int { return xs.len(); }
    fn mk() -> [(Node?, int); 2] { return [(None, 1), (Node(2), 2)]; }
    fn main() -> int {
      b: (Node?, int) = (None, 1);
      a: (int?, Str) = (None, "a");
      io::println(which(b.0) + " " + val(a.0));
      ps = mk();
      io::println(which(ps[0].0) + " " + which(ps[1].0));
      nb: int? = None;
      tbl: [(Str, int?); 3] = [("a", 1), ("b", nb), ("c", None)];
      io::println(val(tbl[0].1) + " " + val(tbl[1].1) + " " + val(tbl[2].1));
      h = Holder();
      h.put([("m", 4), ("n", nb), ("q", 6)]);
      h.t[1] = ("o", 5);
      h.t[2] = ("p", None);
      io::println(val(h.t[0].1) + " " + val(h.t[1].1) + " " + val(h.t[2].1));
      nodes: [Node?; 2] = [None, Node(1)];
      io::println(which(nodes[0]) + " " + which(nodes[1]));
      return count([("x", 1), ("y", nb), ("z", None)]);
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 3);
  EXPECT_EQ(r.StdOut, "none none\nnone node\n1 none none\n4 5 none\n"
                      "none node\n");
  g.expectNoLeaks("LiteralsTakeTheDestinationsOptionalElementTypes");
}

// -- NaN and self-comparison (#111)

// Tuple equality is element-wise even when both sides are the same variable,
// so a tuple holding a NaN (directly, nested, or in a `float?` element) is
// unequal to itself, like the NaN.  `float?` behaves the same.  Without a NaN
// a tuple still equals itself.
TEST(Tuple, NaNElementMakesATupleUnequalToItself) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      nan: float = 0.0 / 0.0;
      t = (1, nan);
      u = (1, nan);
      alias = t;
      io::println(Str(t == t) + " " + Str(t != t));
      io::println(Str(t == u) + " " + Str(alias == t));
      n = ((1, nan), "x");
      o: (int, float?) = (1, nan);
      io::println(Str(n == n) + " " + Str(o == o));
      x: float? = nan;
      io::println(Str(x == x) + " " + Str(x != x));
      ok = (1, 2.5, "s", (2, 'c'));
      y: float? = 2.5;
      io::println(Str(ok == ok) + " " + Str(ok != ok) + " " + Str(y == y));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "False True\nFalse False\nFalse False\n"
                      "False True\nTrue False True\n");
  g.expectNoLeaks("NaNElementMakesATupleUnequalToItself");
}

// -- Value semantics: tuples held in place

namespace {
// A class element that shows which object it is.
const char *const kNode = R"(
  class Node {
    v: int;
    view fn toString() -> Str { return "N" + Str<int>(self.v); }
  }
  impl Node { fn __init__(v: int) { self.v = v; } }
)";
} // namespace

// An array of tuples holds each one's elements in place: a read copies one
// out (retaining its references), a store releases the old element's.  Each
// `shared mutable` Node is held in a struct's field (a tuple element can be
// `shared mutable` itself since #368; the test keeps the struct).
TEST(Tuple, ArrayOfTuplesWithReferenceElements) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"(import ::io;
    struct NodeRef { n: shared mutable Node; }
    fn main() -> int {
      xs: [(Str, NodeRef); 3] = [("a", NodeRef(Node(1))), ("b", NodeRef(Node(2))),
                               ("c", NodeRef(Node(3)))];
      io::println(xs[1]);
      io::println(xs[2].0 + Str<int>(xs[2].1.n.v));
      t = xs[1].clone();             // a copy: survives the store below
      xs[1] = ("y", xs[0].1);        // the element read before the store
      xs[0] = ("z" + "z", NodeRef(Node(26)));
      io::println(t);
      io::println(xs[0]);
      io::println(xs[1]);
      n: shared mutable Node = xs[1].1.n;
      n.v = 7;                       // the Node is shared, not copied
      io::println(xs[1]);
      i: int = 0;
      s = "";
      while i < 3 { s = s + xs[i].0; i = i + 1; }
      io::println(s);
      return xs[2].1.n.v;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "(b, NodeRef(n: N2))\nc3\n(b, NodeRef(n: N2))\n"
                      "(zz, NodeRef(n: N26))\n(y, NodeRef(n: N1))\n"
                      "(y, NodeRef(n: N7))\nzzyc\n");
  EXPECT_EQ(r.ExitCode, 3);
  g.expectNoLeaks("ArrayOfTuplesWithReferenceElements");
}

// `[v; n]` copies the tuple into every element, retaining its Str each time.
TEST(Tuple, RepeatedTupleArrayLiteral) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      xs: [(int, Str); 3] = [(0, "k"); 3];
      xs[1] = (1, xs[1].1 + "!");
      io::println(xs[0]);
      io::println(xs[1]);
      io::println(xs[2]);
      ys = [(0, "k" + "v"); 4];
      io::println(Str<int>(ys.len()) + ys[3].1 + ys[0].1);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "(0, k)\n(1, k!)\n(0, k)\n4kvkv\n");
  g.expectNoLeaks("RepeatedTupleArrayLiteral");
}

// A tuple field is assigned, read and taken out (`mem::replace`) like any
// value; its references go when the object dies (here at scope end, from a
// function's result, and from an array of objects).
TEST(Tuple, TupleFieldIsReleasedWithItsObject) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"(import ::io;
    import ::memory as mem;
    class Holder {
      t: (Str, Node?);
      n: int;
    }
    impl Holder { fn __init__(s: Str) { self.t = (move s, Node(1)); self.n = 0; } }
    fn make(s: Str) -> Holder {
      h = Holder(s + "!");
      h.t = (h.t.0 + "?", None);
      return h;
    }
    fn main() -> int {
      h = Holder("a");
      io::println(h.t);
      h.t = ("b", Node(2));
      io::println(h.t);
      c = mem::replace<(Str, Node?)>(h.t, ("c", None));
      io::println(c);
      io::println(h.t);
      m = make("m");
      io::println(m.t);
      hs: [Holder; 2] = [Holder("p"), Holder("q")];
      io::println(hs[1].t.0);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "(a, N1)\n(b, N2)\n(b, N2)\n(c, None)\n(m!?, None)\nq\n");
  g.expectNoLeaks("TupleFieldIsReleasedWithItsObject");
}

// Copies of nested tuples share the Nodes they hold.  Each `shared mutable`
// Node is held in a struct's field (a tuple element can be `shared mutable`
// itself since #368; the test keeps the struct).
TEST(Tuple, NestedTuplesHoldingReferences) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"(import ::io;
    struct NodeRef { n: shared mutable Node; }
    fn main() -> int {
      t: ((Str, NodeRef), (NodeRef, Str, int)) =
          (("in", NodeRef(Node(1))), (NodeRef(Node(2)), "out", 3));
      u = t.clone();
      inner = t.1.clone();
      io::println(t);
      io::println(inner);
      io::println(Str<bool>(t == u));    // the same Nodes
      w = (("in", NodeRef(Node(1))), (NodeRef(Node(2)), "out", 3));
      io::println(Str<bool>(t == w));    // other Nodes: identity equals
      n: shared mutable Node = t.0.1.n;
      n.v = 5;
      io::println(u.0);
      return inner.2;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "((in, NodeRef(n: N1)), (NodeRef(n: N2), out, 3))\n"
                      "(NodeRef(n: N2), out, 3)\nTrue\nFalse\n"
                      "(in, NodeRef(n: N5))\n");
  EXPECT_EQ(r.ExitCode, 3);
  g.expectNoLeaks("NestedTuplesHoldingReferences");
}

TEST(Tuple, TernaryYieldsATuple) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn pick(c: bool, a: (Str, int), b: (Str, int)) -> (Str, int) {
      return if c then a else b;
    }
    fn main() -> int {
      a = ("a" + "1", 1);
      b = ("b" + "2", 2);
      c = (if a.1 > 1 then a else b).clone();
      io::println(c);
      d: (Str, int) = (if a.1 < 2 then a else ("lit", 0)).clone();
      io::println(d);
      io::println(pick(True, a.clone(), move b));
      io::println(pick(False, a.clone(), ("x", 9)));
      io::println(if a.1 == 1 then (1, "one") else (2, "two"));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "(b2, 2)\n(a1, 1)\n(a1, 1)\n(x, 9)\n(1, one)\n");
  g.expectNoLeaks("TernaryYieldsATuple");
}

// Destructuring assigns existing variables (releasing what they held) and
// declares new ones; a target may itself be a tuple.
TEST(Tuple, DestructuringIntoExistingAndNewVariables) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn mk(n: int) -> (Str, (int, Str)) {
      return ("k" + Str<int>(n), (n, "v" + Str<int>(n)));
    }
    fn main() -> int {
      inner: (int, Str) = (0, "zero");
      k: Str = "old";
      k, inner = mk(1);              // both existing
      io::println(k);
      io::println(inner);
      k2, inner2 = mk(2);            // both new
      io::println(k2 + " " + inner2.1);
      _, inner = mk(3);
      io::println(inner);
      s, i: (int, Str) = (inner.1.clone(), move inner);
      io::println(s + Str<int>(i.0));
      return inner2.0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "k1\n(1, v1)\nk2 v2\n(3, v3)\nv33\n");
  EXPECT_EQ(r.ExitCode, 2);
  g.expectNoLeaks("DestructuringIntoExistingAndNewVariables");
}

// The literal on the right is built before any target is assigned.
TEST(Tuple, SwapThroughATupleLiteral) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      a = "a" + "1";
      b = "b" + "2";
      a, b = (move b, move a);
      io::println(a + b);
      p = ("x", "y");
      p = (p.1.clone(), p.0.clone());
      io::println(p);
      t = (1, "one");
      u = (2, "two");
      t, u = (move u, move t);
      io::println(Str<int>(t.0) + t.1 + Str<int>(u.0) + u.1);
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "b2a1\n(y, x)\n2two1one\n");
  g.expectNoLeaks("SwapThroughATupleLiteral");
}

TEST(Tuple, GenericClassOfATuple) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Box<T> {
      item: T;
      view fn get() -> view T { return self.item; }
      fn put(v: T) { self.item = move v; }
    }
    impl Box<T> { fn __init__(v: T) { self.item = move v; } }
    fn main() -> int {
      b = Box<(Str, int)>(("a" + "b", 1));
      io::println(b.get());
      io::println(b.get().0);
      b.put(("c", 2));
      t: (Str, int) = b.item.clone();
      b.put(("d", 3));
      io::println(t);
      io::println(b.item);
      return b.get().1;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "(ab, 1)\nab\n(c, 2)\n(d, 3)\n");
  EXPECT_EQ(r.ExitCode, 3);
  g.expectNoLeaks("GenericClassOfATuple");
}

// `-> view T` with T a tuple: a view of plain values is copied out, one
// holding references is read in place.
TEST(Tuple, GenericViewResultOfATupleType) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn first<T>(xs: view [T]) -> view T { return xs[0]; }
    fn same<T>(x: view T) -> view T { return x; }
    fn main() -> int {
      nums: [(int, float); 3] = [(1, 1.5), (2, 2.5), (3, 3.5)];
      g = first(nums);
      io::println(g);
      strs: [(Str, int); 2] = [("p", 1), ("q", 2)];
      io::println(first(strs));
      io::println(Str<int>(first(strs).1) + first(strs).0);
      io::println(same(("s", 5)));
      return g.0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "(1, 1.5)\n(p, 1)\n1p\n(s, 5)\n");
  EXPECT_EQ(r.ExitCode, 1);
  g.expectNoLeaks("GenericViewResultOfATupleType");
}

TEST(Tuple, ShowBoundSatisfiedByATuple) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn show<T is Showable>(x: view T) -> Str { return "<" + x.toString() + ">"; }
    fn main() -> int {
      io::println(show((1, "x")));
      t: ((int, float), Str?) = ((1, 2.5), None);
      io::println(show(t));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "<(1, x)>\n<((1, 2.5), None)>\n");
  g.expectNoLeaks("ShowBoundSatisfiedByATuple");
}

// An `inout` tuple parameter is the caller's variable; a by-value one is the
// callee's own copy.
TEST(Tuple, InoutTupleParameter) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn bump(p: inout (int, Str)) { p = (p.0 + 1, p.1 + "+"); }
    fn local(p: (int, Str)) -> int { p = (p.0 + 10, "x"); return p.0; }
    fn main() -> int {
      p = (1, "v");
      bump(p);
      bump(p);
      io::println(p);
      io::println(Str<int>(local(p.clone())));
      io::println(p);
      return p.0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "(3, v++)\n13\n(3, v++)\n");
  EXPECT_EQ(r.ExitCode, 3);
  g.expectNoLeaks("InoutTupleParameter");
}

// Elements and arms join part by part (#538, #551): a `None` part beside a
// `T` part is a `T?` part, a literal's element taking it as its type.
TEST(Tuple, PartsJoinIntoOptionals) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Base { view fn name() -> Str => "base"; }
    fn sh(t: view (int?, Str)) -> Str {
      match t.0 { v: int { return Str(v) + t.1; } None { return "none" + t.1; } }
    }
    fn shb(t: view (Base?, int)) -> Str {
      match t.0 { v: view Base { return v.name() + Str(t.1); } None { return "none" + Str(t.1); } }
    }
    fn f(c: bool) -> Str {
      nb: int? = None;
      let a = if c then (1, "a") else (move nb, "b");
      let b = if c then (None, "c") else (5, "d");
      let xs = [(None, 1), (Base(), 2)];
      let ys = [(7, "e"), (None, "f")];
      let zs = if c then [(None, 1)] else [(Base(), 3)];
      return sh(a) + sh(b) + shb(xs[0]) + shb(xs[1]) + sh(ys[0]) + sh(ys[1]) +
             shb(zs[0]);
    }
    fn main() -> int { io::println(f(True)); io::println(f(False)); return 0; }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1anonecnone1base27enonefnone1\n"
                      "noneb5dnone1base27enonefbase3\n");
  g.expectNoLeaks("PartsJoinIntoOptionals");
}

TEST(Tuple, ReturnedFromAMethod) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Counter {
      n: int;
      name: Str;
      fn state() -> (Str, int) { return (self.name.clone(), self.n); }
      fn next() -> (int, Str) {
        self.n = self.n + 1;
        return (self.n, self.name + Str<int>(self.n));
      }
    }
    impl Counter { fn __init__(name: Str) { self.n = 0; self.name = move name; } }
    fn main() -> int {
      c = Counter("c");
      i, s = c.next();
      io::println(Str<int>(i) + s);
      io::println(c.next());
      io::println(c.state());
      io::println(c.next().1);
      return c.state().1;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1c1\n(2, c2)\n(c, 2)\nc3\n");
  EXPECT_EQ(r.ExitCode, 3);
  g.expectNoLeaks("ReturnedFromAMethod");
}
