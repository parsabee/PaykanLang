// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: generic classes and functions run end to end through the
// JIT, and every allocation is released (instantiations are ordinary
// classes, so ARC applies to them unchanged).

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

extern "C" {
#include "Runtime.h"
}

using namespace paykan::test;

namespace {

const char *kBox = R"(
  class Box<T> {
    v: T;
    view fn get() -> view T { return self.v; }
    fn set(v: T) { self.v = move v; }
  }

  impl Box<T> {
    fn __init__(v: T) { self.v = move v; }
  }
)";

std::string withMain(const std::string &decls, const std::string &body) {
  return decls + "import ::io; \nfn main() -> int {\n" + body +
         "\n  return 0;\n}\n";
}

} // namespace

TEST(Generics, BoxStrGetSet) {
  LeakGuard g;
  auto r = compileAndRun(withMain(kBox, R"(
    b: Box<Str> = Box<Str>("hello");
    io::println(b.get());
    b.set("world");
    io::println(b.get());
    c = Box<Str>(b.get() + "!");
    io::println(c.get());
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "hello\nworld\nworld!\n");
  g.expectNoLeaks("BoxStrGetSet");
}

TEST(Generics, BoxIntAndBoxStrCoexist) {
  LeakGuard g;
  auto r = compileAndRun(withMain(kBox, R"(
    a: Box<int> = Box<int>(3);
    b: Box<Str> = Box<Str>("s");
    a.set(a.get() * 2);
    io::println(Str<int>(a.get()));
    io::println(b.get());
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6\ns\n");
  g.expectNoLeaks("BoxIntAndBoxStrCoexist");
}

TEST(Generics, PairStrInt) {
  LeakGuard g;
  auto r = compileAndRun(withMain(R"(
    class Pair<K, V> {
      k: K;
      v: V;
      view fn key() -> view K { return self.k; }
      view fn value() -> view V { return self.v; }
      view fn toString() -> Str { return self.k + "=" + Str<int>(self.v); }
    }

    impl Pair<K, V> {
      fn __init__(k: K, v: V) { self.k = move k; self.v = move v; }
    }
  )",
                                  R"(
    p: Pair<Str, int> = Pair<Str, int>("age", 42);
    io::println(p.key() + ":" + Str<int>(p.value()));
    io::println(p.toString());
    io::println(p);
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "age:42\nage=42\nage=42\n");
  g.expectNoLeaks("PairStrInt");
}

// The inner Box moves into the outer one, and is changed through it.
TEST(Generics, BoxOfBoxInt) {
  LeakGuard g;
  auto r = compileAndRun(withMain(kBox, R"(
    inner: Box<int> = Box<int>(5);
    outer: Box<Box<int>> = Box<Box<int>>(move inner);
    io::println(Str<int>(outer.get().get()));
    outer.v.set(9);
    io::println(Str<int>(outer.get().get()));
    fresh = Box<Box<int>>(Box<int>(1));
    io::println(Str<int>(fresh.get().get()));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "5\n9\n1\n");
  g.expectNoLeaks("BoxOfBoxInt");
}

// Stack<T> over a fixed-capacity [T; 4] field and a count, with Str and int
// elements: the methods write and read the field in place (`pop` returns a
// clone, since an element stays its array's), and an element still on the
// stack is released with it.
TEST(Generics, StackOfStrAndInt) {
  LeakGuard g;
  auto r = compileAndRun(withMain(R"(
    class Stack<T> {
      items: [T; 4];
      n: int;
      fn push(v: T) {
        self.items[self.n] = move v;
        self.n = self.n + 1;
      }
      fn pop() -> T {
        self.n = self.n - 1;
        return self.items[self.n].clone();
      }
      view fn size() -> int { return self.n; }
      view fn empty() -> bool { return self.n == 0; }
    }

    impl Stack<T> {
      fn __init__(fill: T) {
        self.items = [fill.clone(), fill.clone(), fill.clone(), move fill];
        self.n = 0;
      }
    }
  )",
                                  R"(
    s: Stack<Str> = Stack<Str>("");
    s.push("a");
    s.push("b");
    s.push("c");
    io::println(Str<int>(s.size()));
    while not s.empty() { io::println(s.pop()); }
    n: Stack<int> = Stack<int>(0);
    n.push(1);
    n.push(2);
    total: int = 0;
    while not n.empty() { total = total + n.pop(); }
    io::println(Str<int>(total));
    s.push("left");               // released with the stack
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3\nc\nb\na\n3\n");
  g.expectNoLeaks("StackOfStrAndInt");
}

TEST(Generics, GenericFirstOnIntAndStrArrays) {
  LeakGuard g;
  auto r = compileAndRun(withMain(R"(
    fn first<T>(xs: view [T]) -> view T { return xs[0]; }
    fn last<T>(xs: view [T]) -> view T { return xs[xs.len() - 1]; }
  )",
                                  R"(
    nums: [int; 3] = [10, 20, 30];
    io::println(Str<int>(first(nums)));
    letters: [Str; 2] = ["x", "y"];
    io::println(first(letters));
    words: [Str; 3] = ["p", "q", "r"];
    io::println(last(words));
    io::println(Str<int>(last<int>([7])));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "10\nx\nr\n7\n");
  g.expectNoLeaks("GenericFirstOnIntAndStrArrays");
}

TEST(Generics, GenericFunctionOverInstantiation) {
  LeakGuard g;
  auto r = compileAndRun(withMain(std::string(kBox) + R"(
    fn unbox<T>(b: Box<T>) -> T { return move b.v; }
    fn rebox<T>(b: Box<T>) -> Box<T> { return Box<T>(move b.v); }
  )",
                                  R"(
    io::println(Str<int>(unbox(Box<int>(4))));
    io::println(unbox(rebox(Box<Str>("z"))));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "4\nz\n");
  g.expectNoLeaks("GenericFunctionOverInstantiation");
}

TEST(Generics, MatchOnInstantiation) {
  LeakGuard g;
  auto r = compileAndRun(withMain(std::string(kBox) + R"(
    fn describe(o: Obj) -> Str {
      match o {
        b: view Box<int> { return "Box<int> holding " + Str<int>(b.v); }
        Box<Str> { return "Box<Str>"; }
        _ { return "other"; }
      }
    }
  )",
                                  R"(
    io::println(describe(Box<int>(3)));
    io::println(describe(Box<Str>("s")));
    io::println(describe("plain"));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Box<int> holding 3\nBox<Str>\nother\n");
  g.expectNoLeaks("MatchOnInstantiation");
}

TEST(Generics, InstantiationTransfer) {
  LeakGuard g;
  auto r = compileAndRun(withMain(std::string(kBox) + R"(
    fn consume(b: Box<Str>) -> Str { return b.get().clone(); }
  )",
                                  R"(
    a: Box<Str> = Box<Str>("moved");
    b: Box<Str> = move a;
    io::println(b.get());
    io::println(consume(move b));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "moved\nmoved\n");
  g.expectNoLeaks("InstantiationTransfer");
}

TEST(Generics, EqualityDispatchesToEquals) {
  LeakGuard g;
  auto r = compileAndRun(withMain(R"(
    class Box<T is Equatable> {
      v: T;
      view fn get() -> view T { return self.v; }
      view fn equals(other: Obj) -> bool {
        match other {
          o: view Box<T> { return o.v == self.v; }
          _ { return False; }
        }
      }
    }

    impl Box<T> {
      fn __init__(v: T) { self.v = move v; }
    }
  )",
                                  R"(
    a: Box<int> = Box<int>(1);
    b: Box<int> = Box<int>(1);
    c: Box<int> = Box<int>(2);
    io::println(Str<bool>(a == b));
    io::println(Str<bool>(a == c));
    io::println(Str<bool>(a != c));
    s: Box<Str> = Box<Str>("x");
    io::println(Str<bool>(s == Box<Str>("x")));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\nFalse\nTrue\nTrue\n");
  g.expectNoLeaks("EqualityDispatchesToEquals");
}

TEST(Generics, ArrayOfInstantiationsAndFieldOfInstantiation) {
  LeakGuard g;
  auto r = compileAndRun(withMain(std::string(kBox) + R"(
    class Holder {
      b: Box<int>;
      view fn get() -> view Box<int> { return self.b; }
    }

    impl Holder {
      fn __init__(n: int) { self.b = Box<int>(n); }
    }
  )",
                                  R"(
    arr: [Box<int>; 3] = [Box<int>(1), Box<int>(2), Box<int>(0)];
    arr[2] = Box<int>(3);
    total: int = 0;
    i: int = 0;
    while i < arr.len() { total = total + arr[i].get(); i = i + 1; }
    io::println(Str<int>(total));
    h: Holder = Holder(40);
    io::println(Str<int>(h.get().get() + 2));
    names: [Box<Str>; 1] = [Box<Str>("n")];
    io::println(names[0].get());
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6\n42\nn\n");
  g.expectNoLeaks("ArrayOfInstantiationsAndFieldOfInstantiation");
}

TEST(Generics, ConstructorInference) {
  LeakGuard g;
  auto r = compileAndRun(withMain(kBox, R"(
    b = Box(5);
    io::println(Str<int>(b.get()));
    s = Box("inferred");
    io::println(s.get());
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "5\ninferred\n");
  g.expectNoLeaks("ConstructorInference");
}

// Instantiations are merged into the class list so that a superclass is
// emitted before its (instantiated) subclass — `__super__(n)` must find
// Base___init__ — and a constructed class before the class constructing it.
TEST(Generics, GenericWithConcreteSuperclassVirtualDispatch) {
  LeakGuard g;
  auto r = compileAndRun(withMain(R"(
    class Base {
      n: int;
      view fn name() -> Str { return "base"; }
    }

    impl Base {
      fn __init__(n: int) { self.n = n; }
    }
    class Wrap<T> extn Base {
      v: T;
      view fn name() -> Str { return "wrap"; }
      view fn get() -> view T { return self.v; }
    }

    impl Wrap<T> {
      fn __init__(v: T, n: int) { __super__(n); self.v = move v; }
    }
  )",
                                  R"(
    w: shared mutable Wrap<Str> = Wrap<Str>("payload", 5);
    b: shared mutable Base = w;
    io::println(b.name() + " " + Str<int>(b.n) + " " + w.get());
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "wrap 5 payload\n");
  g.expectNoLeaks("GenericWithConcreteSuperclassVirtualDispatch");
}

// An exported instantiation crosses the module boundary as a concrete class.
TEST(Generics, ExportedInstantiationAcrossModules) {
  LeakGuard g;
  auto dir = paykan::test::tempDir() / "pkn_cg_generics_exp";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "lib");
  {
    std::ofstream lib(dir / "lib" / "gen.pkn");
    lib << R"(
class Box<T is Copyable> { v: T; fn get() -> T { return self.v; } }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
fn mk() -> Box<int> { return Box<int>(41); }
)";
  }
  auto mainPath = (dir / "main.pkn").string();
  {
    std::ofstream mainFile(mainPath);
    mainFile << R"(
import lib::gen;
fn main() -> int { b = gen::mk(); return b.get() + 1; }
)";
  }
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 42);
  std::filesystem::remove_all(dir);
  g.expectNoLeaks("ExportedInstantiationAcrossModules");
}

// -- Interaction with tuples (#4) and optionals (#5)

TEST(GenericsTypes, TupleFieldLiteralIndexAndDestructuring) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Pair<A, B> {
      p: (A, B);
      fn first() -> A { x, _ = self.p.clone(); return x; }
      fn second() -> B { return self.p.1.clone(); }
      fn swap() -> (B, A) { return (self.p.1.clone(), self.p.0.clone()); }
    }

    impl Pair<A, B> {
      fn __init__(a: A, b: B) { self.p = (move a, move b); }
    }
    fn firstOf<A is Copyable, B>(p: (A, B)) -> A { return p.0; }
    fn dup<T>(x: T) -> (T, T) { return (x.clone(), move x); }
    fn main() -> int {
      q = Pair<Str, int>("a", 1);
      io::println(q.first());
      io::println(Str<int>(q.second()));
      io::println(q.swap());
      r: Pair<int, Str> = Pair<int, Str>(2, "b");
      io::println(r.swap());
      io::println(Str<int>(firstOf((7, "x"))));
      a, b = dup("z");
      io::println(a + b);
      io::println(dup((1, "q")));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "a\n1\n(1, a)\n(b, 2)\n7\nzz\n((1, q), (1, q))\n");
  g.expectNoLeaks("TupleFieldLiteralIndexAndDestructuring");
}

// `get` and `orElse` borrow: the slot keeps its value.
TEST(GenericsTypes, OptionalFieldsAndUnwrapInTemplates) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node { v: int; }
    impl Node { fn __init__(x: int) { self.v = x; } }
    class Slot<T> {
      v: T?;
      fn set(x: T) { self.v = move x; }
      view fn get() -> view T? { return self.v; }
    }

    impl Slot<T> {
      fn __init__() { }
    }
    fn orElse<T>(x: view T?, d: view T) -> view T {
      match x {
        v: view T { return v; }
        None { return d; }
      }
    }
    fn ident<T>(x: T) -> T { return x; }
    fn main() -> int {
      b = Slot<Node>();
      io::println(Str<int>(orElse(b.get(), Node(0)).v));
      b.set(Node(5));
      io::println(Str<int>(orElse(b.get(), Node(0)).v));
      io::println(Str<int>(orElse(None, Node(9)).v));
      s = Slot<Str>();
      io::println(orElse(s.get(), "dflt"));
      n: Node? = None;
      m = ident<Node?>(move n);
      io::println(Str<bool>(m == None));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "0\n5\n9\ndflt\nTrue\n");
  g.expectNoLeaks("OptionalFieldsAndUnwrapInTemplates");
}

// The binding of an arm naming T on a `T?` is a T, as the template's other
// values of type T are: it is compared with a T and put in a `(T, T)`, and
// through `x: inout T` (directly, or passed on to an `inout T` parameter) it
// is assigned a T that goes back to the subject (the functions that make it
// borrow the old value).  So for a string, a struct and a tagged union.
TEST(GenericsTypes, AnArmNamingTBindsAT) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    struct P { s: Str; n: int; }
    enum Sh { E, L(s: Str) }
    class Slot<T> {
      v: T?;
      fn poke(f: (view T) -> T) { match self.v { x: inout T { x = f(x); } None { } } }
      fn pass(f: (view T) -> T) { match self.v { x: inout T { bump(x, move f); } None { } } }
    }
    fn holds<T is Equatable>(x: view T?, d: view T) -> bool {
      match x { v: view T { return v == d; } None { return False; } }
    }
    fn pairWith<T>(x: T?, d: T) -> (T, T)? {
      match move x { v: T { return (move v, move d); } None { return None; } }
    }
    fn bump<T>(p: inout T, f: (view T) -> T) { p = f(p); }
    fn twice(s: view Str) -> Str { return s + s; }
    fn grow(p: view P) -> P { return P(p.s + "+", p.n + 1); }
    fn sh(s: view Sh) -> Sh {
      match s { l: view L { return Sh::L(l.s + "!"); } _ { return Sh::E; } }
    }
    fn main() -> int {
      a = Slot<Str>("a" + "");
      a.poke(twice);
      a.pass(twice);
      e = Slot<P>(P("e" + "", 1));
      e.poke(grow);
      e.pass(grow);
      h = Slot<Sh>(Sh::L("h" + ""));
      h.poke(sh);
      h.pass(sh);
      io::println(a.v.toString() + " " + e.v.toString() + " " + h.v.toString());
      s: Str? = "s" + "";
      n: int? = 1;
      q: P? = P("q" + "", 3);
      io::println(Str(holds<Str>(s, "s")) + " " + Str(holds<int>(n, 2)) + " " +
                  Str(holds<P>(q, P("q", 3))));
      io::println(pairWith<Str>(move s, "t").toString() + " " + pairWith<int>(n, 2).toString() +
                  " " + pairWith<P>(move q, P("r", 4)).toString());
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "aaaa P(s: e++, n: 3) L(s: h!!)\n"
                      "True False True\n"
                      "(s, t) (1, 2) (P(s: q, n: 3), P(s: r, n: 4))\n");
  g.expectNoLeaks("AnArmNamingTBindsAT");
}

TEST(GenericsTypes, ExportedInstantiationNamesWithCommasAndTuples) {
  LeakGuard g;
  auto dir = paykan::test::tempDir() / "pkn_cg_generics_names";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  {
    std::ofstream lib(dir / "lib.pkn");
    lib << R"(
class Pair<A, B> { a: A; b: B; view fn first() -> view A { return self.a; } }
impl Pair<A, B> { fn __init__(a: A, b: B) { self.a = move a; self.b = move b; } }
class Box<T> { v: T; view fn get() -> view T { return self.v; } }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
fn mkPair() -> Pair<Str, int> { return Pair<Str, int>("k", 1); }
fn mkBoxTuple() -> Box<(Str, int)> { return Box<(Str, int)>(("t", 3)); }
)";
  }
  auto mainPath = (dir / "main.pkn").string();
  {
    std::ofstream mainFile(mainPath);
    mainFile << R"(import ::io;
import lib;
fn main() -> int {
  p = lib::mkPair();
  io::println(p.first());
  b = lib::mkBoxTuple();
  return b.get().1;
}
)";
  }
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "k\n");
  EXPECT_EQ(r.ExitCode, 3);
  std::filesystem::remove_all(dir);
  g.expectNoLeaks("ExportedInstantiationNamesWithCommasAndTuples");
}

// A `static fn` of a generic class's or struct's `impl` block is the
// instantiation's function: `Box<int>::of(1)`.
TEST(Generics, StaticFnOfAnInstantiation) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Box<T> { __v: T; }
impl Box<T> {
  fn __init__(v: T) { self.__v = move v; }
  view fn get() -> view T { return self.__v; }
  static fn of(v: T) -> Box<T> { return Box<T>(move v); }
  static fn twice(v: T) -> (Box<T>, Box<T>) {
    b = Box<T>(move v);
    c = Box<T>(b.__v.clone());
    return (move b, move c);
  }
}
struct Pair<A, B> { a: A; b: B; }
impl Pair<A, B> {
  static fn make(a: A, b: B) -> Pair<A, B> { return Pair<A, B>(move a, move b); }
  static fn swapped(p: Pair<B, A>) -> Pair<A, B> { return Pair<A, B>(p.b.clone(), p.a.clone()); }
}
fn main() -> int {
  b = Box<int>::of(1);
  s = Box<Str>::of("s");
  t = Box<Str>::twice("t");
  p = Pair<int, Str>::make(2, "p");
  q = Pair<Str, int>::swapped(p.clone());
  n: Box<Pair<int, Str>> = Box<Pair<int, Str>>::of(p.clone());
  io::println(Str(b.get()) + " " + s.get() + " " + t.0.get() + t.1.get() + " " + p.toString() + " " + q.toString() + " " + Str(n.get().a));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "1 s tt Pair<int, Str>(a: 2, b: p) Pair<Str, int>(a: p, b: 2) 2\n");
  g.expectNoLeaks("StaticFnOfAnInstantiation");
}

// Generic methods and generic `static fn`s (#353): each instantiation is an
// `impl` method of its owner or a function of it, called directly; a
// subclass inherits one, a struct's changes `self`, and an `async` one
// starts a task.
TEST(Generics, MethodsAndStaticFnsWithTypeParametersOfTheirOwn) {
  LeakGuard g;
  auto r = compileAndRun(
      R"pkn(// OK: generic methods and generic `static fn`s (#353).  A method of an
// `impl` block, and a `static fn`, may have type parameters of its own next
// to its type's: written after its name at a call, or inferred.  Each
// instantiation is an `impl` method of its owner (`Box<int>.map<Str>`) or a
// function of it (`Box<int>::withTag<Str>`), called directly; a subclass
// inherits a generic method and nothing overrides it.
// expect-stdout: n=21 2.5 7 seven
// expect-stdout: 8 2.5
// expect-stdout: 2.25 m2
// expect-stdout: 4 12 12
// expect-stdout: 3 5
// expect-stdout: abc 5
import ::io;

class Box<T> {
  v: T;
}

impl Box<T> {
  fn __init__(v: T) { self.v = move v; }

  // `U` is the method's own type parameter; `T` is the class's.
  view fn map<U>(f: (view T) -> U) -> Box<U> {
    return Box<U>(f(self.v));
  }

  // A `static fn` with a type parameter of its own.
  static fn withTag<U>(v: T, tag: U) -> (Box<T>, U) {
    return (Box<T>(move v), move tag);
  }

  // What crosses into the task is the method's own to bound.
  async view fn later<U is Sendable & Showable>(u: U) -> Str {
    return u.toString();
  }
}

class Shape {
  view fn area() -> float;     // virtual: a vtable slot
}

impl Shape {
  // Called directly; a subclass inherits it and cannot override it.
  view fn measured<U>(unit: view U, show: (float, view U) -> Str) -> Str {
    return show(self.area(), unit);
  }
}

class Square extn Shape {
  side: float;
  view fn area() -> float { return self.side * self.side; }
}

// A struct's generic method changes `self` like any method of it.
struct Tally { n: int; }

impl Tally {
  fn add<U>(by: U, weigh: (U) -> int) -> int {
    self.n = self.n + weigh(move by);
    return self.n;
  }
  view fn total<U>(unit: view U) -> view int { return self.n; }

  // A type that is not generic has generic `static fn`s too.
  static fn of<U>(first: U, weigh: (U) -> int) -> Tally {
    return Tally(weigh(move first));
  }
}

fn main() -> int {
  let b = Box<int>(20);
  let s = b.map(fn(n: view int) => "n=" + Str(n + 1));     // U = Str, inferred
  let f = b.map<float>(fn(n: view int) => float(n) / 8.0);  // U written out
  let t = Box<int>::withTag<Str>(7, "seven");               // both lists written
  io::println(s.v + " " + Str(f.v) + " " + Str(t.0.v) + " " + t.1);
  let u = Box<int>::withTag(8, 2.5);                        // U = float, inferred
  io::println(Str(u.0.v) + " " + Str(u.1));

  let q = Square(1.5);
  io::println(q.measured("m2", fn(a: float, unit: view Str) => Str(a) + " " + unit));

  tally = Tally(1);
  let first = tally.add("abc", fn(s: Str) => s.len());
  let second = tally.add<int>(4, fn(n: int) => n * 2);
  io::println(Str(first) + " " + Str(second) + " " + Str(tally.total(1.5)));
  let made = Tally::of<Str>("xyz", fn(s: Str) => s.len());
  let also = Tally::of(2.5, fn(x: float) => int(x * 2.0));
  io::println(Str(made.n) + " " + Str(also.n));

  let frozen: atomic Box<int> = Box<int>(5);
  let text = frozen.later("abc");
  let size = frozen.later<int>(5);
  io::println(await text + " " + await size);
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "n=21 2.5 7 seven\n8 2.5\n2.25 m2\n4 12 12\n3 5\nabc 5\n");
  g.expectNoLeaks("MethodsAndStaticFnsWithTypeParametersOfTheirOwn");
}

// A generic method given a lambda that captures a reference, making values
// of its own type parameter: nothing is left behind.
TEST(Generics, AGenericMethodTakesACapturingLambda) {
  LeakGuard g;
  auto r = compileAndRun(
      R"pkn(// A generic method takes a lambda that captures references, and makes and
// returns values of its own type parameter: every instantiation releases
// what it was given and what it made.
// expect-stdout: (a!, b!) 2 ab 2
import ::io;

class Shelf<T> {
  a: T;
  b: T;
}

impl Shelf<T> {
  // `f` of each item.
  view fn both<U>(f: (view T) -> U) -> (U, U) {
    return (f(self.a), f(self.b));
  }

  // `f` applied to `seed` and each item in turn.
  view fn fold<U>(seed: U, f: (U, view T) -> U) -> U {
    return f(f(move seed, self.a), self.b);
  }

  // A shelf of what `f` makes of each item.
  static fn of<U>(a: U, b: U, f: (U) -> T) -> Shelf<T> {
    return Shelf<T>(f(move a), f(move b));
  }
}

fn main() -> int {
  let shelf = Shelf<Str>("a", "b");
  let mark: shared = "!";
  let marked = shelf.both(fn(s: view Str) => s + mark);
  let count = shelf.fold(0, fn(n: int, s: view Str) => n + s.len());
  let joined = shelf.fold<Str>("", fn(acc: Str, s: view Str) => acc + s);
  let made = Shelf<Str>::of<int>(1, 22, fn(n: int) => Str(n) + mark);
  io::println(marked.toString() + " " + Str(count) + " " + joined + " "
      + Str(made.fold(0, fn(n: int, s: view Str) => n + s.len()) - 3));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "(a!, b!) 2 ab 2\n");
  g.expectNoLeaks("AGenericMethodTakesACapturingLambda");
}

// A `view atomic` parameter of a generic method, `static fn` or function
// borrows a place's cell whether the call's type arguments are written or
// inferred: the callee's change is the caller's.  A by-value one takes the
// cell itself, moved in, and is typed once.
TEST(Generics, AnInferredGenericCallBorrowsAnAtomicPlace) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
class K { n: int; }
impl K {
  view fn bump<U is Showable>(c: view atomic int, by: view U) -> Str { c += 10; return by.toString(); }
  static fn sbump<U is Showable>(c: view atomic int, by: view U) -> Str { c += 100; return by.toString(); }
}
struct S { n: int; }
impl S {
  view fn bump<U is Showable>(c: view atomic int, by: view U) -> Str { c += 10000; return by.toString(); }
}
fn fbump<U is Showable>(c: view atomic int, by: view U) -> Str { c += 1000; return by.toString(); }
fn ftake<U is Showable>(c: atomic int, by: view U) -> Str { c += 1; return by.toString(); }
// A struct's own generic `clone` is the one its call names.
impl S { view fn clone<U>() -> int { return 7; } }
fn main() -> int {
  let k = K(1);
  let s = S(1);
  n: atomic int = 5;
  k.bump<Str>(n, "x");
  k.bump(n, "x");
  K::sbump<Str>(n, "x");
  K::sbump(n, "x");
  fbump<Str>(n, "x");
  fbump(n, "x");
  s.bump<int>(n, 1);
  s.bump(n, 1);
  io::println(Str(n) + " " + Str(s.clone<int>()));
  // One that is moved in is typed once.
  m: atomic int = 1;
  io::println(ftake(move m, "moved") + ftake(move n, "!"));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "22225 7\nmoved!\n");
  g.expectNoLeaks("AnInferredGenericCallBorrowsAnAtomicPlace");
}

// So does a cell of an array, which is never read whole: typed before the
// instance is known, a `view atomic` parameter borrows it, of a generic
// function (and through a second generic call), method and `static fn`,
// with the type parameter coming through an optional or a tuple, and of a
// method of an instance whose type argument is the cell.  A constructor
// owns the cell it is given instead -- a default one's field, an
// `__init__`'s parameter, a struct's, a superclass's field -- from a value
// or moved in.  Each was `'a' is an '[atomic int; 2]': it is read by
// element`.
TEST(Generics, AnInferredGenericCallBorrowsACellOfAnArray) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
class K { n: int; }
impl K {
  view fn bump<U is Showable>(c: view [atomic int; 2], by: view U) -> Str { c[0] += 1; return by.toString(); }
  static fn sbump<U is Showable>(c: view [atomic int; 2], by: view U) -> Str { c[0] += 1; return by.toString(); }
}
struct S { n: int; }
impl S {
  view fn bump<U is Showable>(c: view [atomic int; 2], by: view U) -> Str { c[0] += 1; return by.toString(); }
}
fn fbump<U is Showable>(c: view [atomic int; 2], by: view U) -> Str { c[0] += 1; return by.toString(); }
fn ftake<U is Showable>(c: [atomic int; 2], by: view U) -> Str { c[0] += 1; return by.toString(); }
// Through a second generic call, which borrows it on.
fn twice<U is Showable>(c: view [atomic int; 2], by: view U) -> Str { c[1] += 1; return fbump(c, by); }
// The type parameter from an optional and from a tuple.
fn fromOpt<U>(o: U?, c: view [atomic int; 2]) -> int { c[0] += 1; return 1; }
fn fromPair<U>(p: (U, int), c: view [atomic int; 2]) -> int { c[0] += 1; return p.1; }
fn mark<U is Showable>(tag: view U, c: view [atomic bool; 3]) -> Str { c[1] = True; return tag.toString(); }
// Constructors: a default one's field, an `__init__`'s parameter, a
// struct's, a superclass's field.
class Held<T> { v: T; c: [atomic int; 2]; }
class Took<T> { v: T; }
impl Took<T> { fn __init__(v: T, c: view [atomic int; 2]) { self.v = move v; c[0] += 1; } }
struct Snap<T> { v: T; }
impl Snap<T> { fn __init__(v: T, c: view [atomic int; 2]) { self.v = move v; c[0] += 1; } }
class Base { c: [atomic int; 2]; }
class Kid<T> extn Base { v: T; }
// An instance whose type argument is the cell: its `T` parameter is one.
class Box<T> { v: T; }
impl Box<T> {
  view fn put<U is Showable>(x: view T, by: view U) -> Str { x[0] += 1; return by.toString(); }
}
class Pocket { cells: [atomic int; 2]; }
class Coat { pocket: Pocket; }
fn main() -> int {
  a: [atomic int; 2] = [0; 2];
  let k = K(1);
  let s = S(1);
  io::println(k.bump(a, "k") + K::sbump(a, "K") + s.bump(a, "s") + fbump(a, "f") + twice(a, "t"));
  let o: int? = 3;
  io::println(Str(fromOpt(o, a) + fromPair(("p", 2), a)));
  let held = Held(1, [0; 2]);
  held.c[0] += 1;
  let took = Took("x", a);
  let snap = Snap(2.5, a);
  let kid = Kid([0; 2], 'k');
  kid.c[0] += 1;
  let box = Box<[atomic int; 2]>([0; 2]);
  let coat = Coat(Pocket([0; 2]));
  io::println(took.v + Str(snap.v) + Str(kid.v) + Str(held.v) + box.put(a, "b") + fbump(coat.pocket.cells, "c"));
  // A cell of its own, moved in.
  mv: [atomic int; 2] = [0; 2];
  io::println(ftake(move mv, "moved") + " " + Str(a[0]) + " " + Str(a[1]));
  flags: [atomic bool; 3] = [False; 3];
  io::println(mark("z", flags) + " " + Str(flags[1]));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "kKsft\n3\nx2.5k1bc\nmoved 10 1\nz True\n");
  g.expectNoLeaks("AnInferredGenericCallBorrowsACellOfAnArray");
}

// A parameter `[atomic T; 2]` given a cell of an array takes T from the
// cell's element type, as `first<int>(a)` writes it, of a function (one
// that gives the cell back, one whose other argument agrees), a method, a
// `static fn`, a class's field and a struct's `__init__`; in `Str(first(a))`
// too, where T is the cell's, not the `Str` the call flows into, and after a
// literal, which takes the call's type (`3 == first(b)` of a cell of `u8`).
// It was `'a' is an '[atomic int; 2]': it is read by element`.  An array value
// gives no T, as before: the other side gives it (`first(vals) == 4`,
// `fill(vals, 1)`), and the parameter makes a new cell of the value.
TEST(Generics, AnInferredCallTakesTheElementTypeOfACellOfAnArray) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
fn first<T>(c: view [atomic T; 2]) -> T { return c[0]; }
fn wrap<T>(c: [atomic T; 2]) -> [atomic T; 2] { return move c; }
fn fill<T>(c: view [atomic T; 2], v: T) -> T { c[1] = v; return c[0]; }
class K { n: int; }
impl K {
  view fn at<T>(c: view [atomic T; 3], i: int) -> T { return c[i]; }
  static fn last<T>(c: view [atomic T; 2]) -> T { return c[1]; }
}
class Ring<T> { slots: [atomic T; 2]; }
impl Ring<T> { view fn at(i: int) -> T { return self.slots[i]; } }
struct Snap<T> { v: T; }
impl Snap<T> { fn __init__(c: view [atomic T; 2]) { self.v = c[1]; } }
fn main() -> int {
  a: [atomic int; 2] = [8, 9];
  wr: [atomic int; 2] = [7, 8];
  w = wrap(move wr);
  w[0] += 1;
  let r = Ring(move w);
  r.slots[1] += 1;
  flags: [atomic bool; 3] = [False, True, False];
  io::println(Str(first(a)) + " " + Str(K::last(a)) + " " + Str(r.at(1)) + " " + Str(K(1).at(flags, 1)) + " " + Str(Snap(a).v));
  b: [atomic u8; 2] = [3, 4];
  io::println(Str(fill(a, 5)) + " " + Str(a[1]) + " " + Str(3 == first(b)));
  vals: [int; 2] = [4, 6];
  io::println(Str(first(vals) == 4) + " " + Str(fill(vals, 1)) + " " + Str(vals[1]));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "8 9 9 True 9\n8 5 True\nTrue 4 6\n");
  g.expectNoLeaks("AnInferredCallTakesTheElementTypeOfACellOfAnArray");
}

// The left operand of `==` and `!=`, and the first arm of a conditional,
// are typed before a call that takes its T from an `[atomic T; 2]` (a cell's,
// or the other side's), as when nothing could give it T.  A read of `h`
// here runs before the call's argument moves it, or the arm that moves it
// does not run.  A conditional's arms see each other's moves in the order
// they are typed: typed the other way round, the first arm's read would be
// a use after the move.  The moves in the operands of `==` and `!=` are
// checked in the order the operands run, whichever is typed first
// (MovesInRunOrder).
TEST(Generics, ACallTakingItsTFromACellIsTypedAfterTheOtherOperand) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
enum Maybe<T> { Just(value: T), Nothing }
class H { vals: [int; 2]; }
fn peek(h: view H) -> int { return h.vals[0]; }
fn takeArr(h: H) -> [int; 2] { return h.vals; }
fn firstM<T>(c: [atomic T; 2]) -> Maybe<T> { return Maybe::Just(c[0]); }
fn peekC(c: view [atomic int; 2]) -> int { return c[0]; }
fn main() -> int {
  h = H([1, 2]);
  let p = Maybe::Just(peek(h)) == firstM(takeArr(move h));
  g = H([3, 4]);
  let q = Maybe::Just(peek(g)) != firstM(takeArr(move g));
  k = H([5, 6]);
  let c = True;
  let t = if c then Maybe::Just(peek(k)) else firstM(takeArr(move k));
  a: [atomic int; 2] = [7, 8];
  let s = Maybe::Just(peekC(a)) == firstM(move a);
  b: [atomic int; 2] = [9, 9];
  let u = if c then Maybe::Just(peekC(b)) else firstM(move b);
  io::println(Str(p) + " " + Str(q) + " " + Str(t == Maybe::Just(5)) + " " + Str(s) + " " + Str(u == Maybe::Just(9)));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True False True True True\n");
  g.expectNoLeaks("ACallTakingItsTFromACellIsTypedAfterTheOtherOperand");
}

// A method of an `impl` block and a `static fn` may leave out a parameter's
// type, which gives them a type parameter of their own (#481), in a generic
// type's block too: each call instantiates them for its arguments.
TEST(Generics, ImplMethodsTakeUntypedParameters) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
struct V { n: int; }
impl V {
  view fn scaled(k) -> int => self.n * int(k);
  static fn twice(x) => x + x;
}
class Box<T> { v: T; }
impl Box<T> {
  fn __init__(v: T) { self.v = move v; }
  view fn tag(label) -> Str => Str(label) + ":" + Str(self.v);
  static fn pair(a, b) => (move a, move b);
}
fn main() -> int {
  io::println(V(3).scaled(2.0) + V::twice(4));
  b = Box<int>(5);
  io::println(b.tag(1.5) + " " + b.tag("x"));
  p = Box<int>::pair(1, "two");
  io::println(Str(p.0) + p.1);
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "14\n1.5:5 x:5\n1two\n");
  g.expectNoLeaks("ImplMethodsTakeUntypedParameters");
}

// A literal argument has the type the other arguments give its parameter,
// so it holds that type's value and its arithmetic is that type's: a `u8`
// put by `mem::replace` wraps, a tuple literal's elements are the tuple's,
// and a literal for an `atomic T` is the cell's contents.
TEST(Generics, ALiteralArgumentHasTheOtherArgumentsType) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
import ::memory as mem;
fn keep<T>(a: T, b: T) -> T { return b; }
fn k<T>(c: atomic T, t: T) -> T { return c + t; }
fn main() -> int {
  xs: [u8; 2] = [1, 2];
  let old = mem::replace(xs[0], 255);
  io::println(Str(old) + " " + Str(xs[0] + 1));
  ps: [(u8, i16); 1] = [(1, 2)];
  let op = mem::replace(ps[0], (7, -8));
  io::println(Str(op.0) + " " + Str(ps[0].0 + 250) + " " + Str(ps[0].1));
  x: u8 = 1;
  io::println(Str(keep(x, 200) + 100) + " " + Str(keep(250, x) + 255));
  p: (i8, f32) = (1, 2.5);
  let q = keep(p, (127, 0.1));
  io::println(Str(q.0 + 1) + " " + Str(q.1));
  io::println(Str(k(255, x)));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 0\n1 1 -8\n44 0\n-128 0.1\n0\n");
  g.expectNoLeaks("ALiteralArgumentHasTheOtherArgumentsType");
}

// A literal in a tuple beside other elements has the type the rest gives
// its part, so its arithmetic is that type's: the other arguments', the
// tuple's own elements', an array of such tuples' and a part's that names
// no type parameter (of a tuple or an array of literals alone too); the
// rest of the tuple is evaluated once.
TEST(Generics, ALiteralInATupleArgumentHasTheRestsType) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
fn keep<T>(a: T, b: T) -> T { return b; }
fn both<T is Copyable>(p: (T, T)) -> T { return p.1; }
fn last<T is Copyable>(xs: view [T], y: T) -> T { return xs[xs.len() - 1]; }
fn k<T>(a: T, b: u8) -> u8 { return b; }
fn put<U>(xs: view [u8], u: U) -> u8 { return xs[xs.len() - 1]; }
fn first<U>(p: (u8, U)) -> u8 { return p.0; }
fn next() -> i32 { io::println("next"); return 4; }
fn main() -> int {
  x: i32 = 3;
  y: u8 = 250;
  p: (i32, u8) = (1, 2);
  let a = keep(p, (next(), 255));
  io::println(Str(a.0) + " " + Str(a.1 + 1));
  io::println(Str(both((y, 10)) + 246));
  q: (i8, (u8, i16)) = (1, (2, 3));
  let c = keep(q, (i8(127), (255, -32768)));
  io::println(Str(c.0 + 1) + " " + Str(c.1.0 + 1) + " " + Str(c.1.1 - 1));
  let t = last([(x, 5), (x, 255)], p);
  io::println(Str(t.1 + 1));
  io::println(Str(k(1, 255) + 1));
  io::println(Str(put([1, 255], 0) + 1) + " " + Str(put([254; 3], 0) + 2) +
              " " + Str(first((255, 9)) + 1));
  c8: atomic u8 = 1;
  ct: (atomic u8, u8) = (1, 2);
  let w8 = keep(move c8, 255);
  let w = keep(move ct, (250, y));
  ca: [atomic u8; 2] = [1, 2];
  let wa = keep(move ca, [255, 254]);
  w8 += 1;
  w.0 += 6;
  wa[1] += 2;
  io::println(Str(w8) + " " + Str(w.0) + " " + Str(w.1 + 6) + " " + Str(wa[1]));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "next\n4 0\n0\n-128 0 32767\n0\n0\n0 0 0\n0 0 0 0\n");
  g.expectNoLeaks("ALiteralInATupleArgumentHasTheRestsType");
}

// What a program does is what it says, wherever its declarations are: an
// instance a field names before its argument is declared has the blocks
// the argument's later ones let it have (#417), a conformance is a
// subclass's whichever block says it first (#542), and a method of an
// `impl` block infers its result where it is first called (#480).
TEST(Generics, AProgramRunsAsWrittenWhateverItsOrder) {
  struct Run {
    const char *Program;
    const char *Out;
  };
  const std::vector<Run> runs = {
      {R"pkn(import ::io;
trait Dup { view fn clone() -> Self; }
class Holder { a: Bx<Late>?; }
class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
impl Dup for Bx<T>;
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n + 1); } }
fn dup<T is Dup>(x: view T) -> T { return x.clone(); }
fn main() -> int { let b = dup(Bx<Late>(Late(1))); io::println(Str(b.v.n)); return 0; }
)pkn",
       "2\n"},
      {R"pkn(import ::io;
trait Dup { view fn clone() -> Self; }
class Bx<T> { v: T?; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(None); } }
impl Dup for Bx<T>;
class W<T> { b: Bx<W<T>>?; n: T; }
impl Cloneable for W<T is Cloneable> { view fn clone() -> Self { return W<T>(None, self.n.clone()); } }
fn dup<T is Dup>(x: view T) -> T { return x.clone(); }
fn main() -> int { let w = W<int>(None, 3); let b = dup(Bx<W<int>>(None)); io::println(Str(w.n)); return 0; }
)pkn",
       "3\n"},
      {R"pkn(import ::io;
class Holder { c: Cx<S>?; }
class Cx<T> { v: T; }
impl Cx<T is Cloneable> { view fn dup() -> T { return self.v.clone(); } }
struct S { b: Bx<Late>; }
class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n + 1); } }
fn main() -> int { let d = Cx<S>(S(Bx<Late>(Late(1)))).dup(); io::println(Str(d.b.v.n)); return 0; }
)pkn",
       "2\n"},
      {R"pkn(import ::io;
class Bx<T> { v: T?; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { io::println("bx clone"); return Bx<T>(None); } }
struct W<T> { b: Bx<W<T>>?; n: T; }
fn main() -> int {
  let w = W<int>(Bx<W<int>>(None), 3).clone();
  io::println(Str(w.n));
  return 0;
}
)pkn",
       "bx clone\n3\n"},
      {R"pkn(import ::io;
class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { io::println("bx clone"); return Bx<T>(self.v.clone()); } }
class Sub extn Bx<S> is Cloneable { k: int; }
class Sub2 extn Sub { j: int; }
impl Cloneable for Sub2;
struct S { n: int; }
fn main() -> int {
  let c = Sub2(S(1), 2, 3).clone();
  io::println(Str(c.v.n) + " " + Str(c.k) + " " + Str(c.j));
  let b: Bx<S> = move c;
  let d = b.clone();
  io::println(Str(d.v.n));
  return 0;
}
)pkn",
       "1 2 3\n1\n"},
      {R"pkn(import ::io;
class Bx<T> { v: T; w: int; }
impl Bx<T is Cloneable> { fn __init__(v: T) { self.v = move v; self.w = 7; } }
class Sub extn Bx<S> { k: int; }
class Sub2 extn Sub { j: int; }
class Own extn Bx<S> { q: int; }
impl Own { fn __init__(v: S) { __super__(move v); self.q = 9; } }
struct S { n: int; }
fn main() -> int {
  let s = Sub2(S(1), 2, 3);
  let o = Own(S(4));
  io::println(Str(s.w) + " " + Str(s.k) + " " + Str(s.j) + " " + Str(o.w) + " " + Str(o.q));
  return 0;
}
)pkn",
       "7 2 3 7 9\n"},
      {R"pkn(import ::io;
class Bx<T> { v: T; }
impl Bx<T is Cloneable> { view fn twice() -> int { return 2; } }
impl Showable for Bx<T is Cloneable> { view fn toString() -> Str { return "bx"; } }
class Sub extn Bx<S> { k: int; }
struct S { n: int; }
fn main() -> int { let s = Sub(S(1), 2); io::println(s.toString()); io::println(Str(s.twice())); return 0; }
)pkn",
       "bx\n2\n"},
      {R"pkn(import ::io;
trait Src { view fn read() -> int; }
class X { view fn read() -> int => 1; }
class X4 extn X;
class X5 extn X4;
impl Src for X4;
fn get<T is Src>(s: T) -> int => s.read();
fn main() -> int { io::println(get(X5()) + get(X4())); return 0; }
)pkn",
       "2\n"},
      {R"pkn(import ::io;
trait Named { view fn name() -> int; }
struct V is Named { n: int; }
impl V { view fn name() => self.n + twice(); view fn twice() => 2 * self.n; }
impl Showable for V { view fn toString() => "V(" + self.n.toString() + ")"; }
class C is Named { n: int; }
impl C { view fn name() => self.n; }
struct G<T> { v: T; }
impl Named for G<T> { view fn name() => 1; }
impl G<T is Copyable> { view fn get() => self.v; view fn both() => (self.get(), self.v); }
class B<T> { v: T; }
impl B<T is Copyable> { view fn get() => self.v; view fn twice() => (self.get(), self.get()); }
struct H { n: int; }
impl H { view fn map<U>(f: (int) -> U) => f(self.n); }
enum E { A, B }
impl E { view fn code() => 7; }
fn twice() -> int => 2;
fn show<T is Named>(x: T) -> int => x.name();
fn main() -> int {
  io::println(V(1).name());
  io::println(V(3));
  io::println(C(2).name());
  io::println(G(5).get());
  io::println(G(2.5).both().0);
  io::println(B(7).twice().1);
  io::println(H(5).map(fn(x: int) => x * 3));
  io::println(E::A.code());
  io::println(show(V(4)) + show(G(3)));
  return 0;
}
)pkn",
       "3\nV(3)\n2\n5\n2.5\n7\n15\n7\n7\n"},
      {R"pkn(import ::io;
class Bx<T> { k: int; }
impl Bx<T is Cloneable> { view fn get() -> int { return 7; } }
class Sub extn Bx<S>;
class S { n: int; }
impl Cloneable for S { view fn clone() -> Self { return S(self.n); } }
fn main() -> int { io::println(Str(Sub(1).get())); return 0; }
)pkn",
       "7\n"},
      {R"pkn(import ::io;
trait Named { view fn name() -> int; }
class Cx<T> { k: int; }
impl Cx<T is Cloneable> { view fn name() -> int { return 3; } }
class Sub extn Cx<LateS>;
impl Named for Sub;
struct LateS { n: int; }
fn show<T is Named>(x: T) -> int => x.name();
fn main() -> int { io::println(Str(show(Sub(1)))); return 0; }
)pkn",
       "3\n"},
      {R"pkn(import ::io;
class Base { tag: int; view fn clone() -> Self; }
class Sub<T> extn Base { v: T; }
impl Cloneable for Sub<T is Cloneable> { view fn clone() -> Self { return Sub<T>(self.tag, self.v.clone()); } }
class Holder { s: Sub<LateS>?; }
struct LateS { n: int; }
fn main() -> int { let s = Sub<LateS>(1, LateS(2)); let t = s.clone(); io::println(Str(t.v.n)); return 0; }
)pkn",
       "2\n"},
      {R"pkn(import ::io;
class Bx<T> { k: int; }
impl Showable for Bx<T is Cloneable> { view fn toString() -> Str { return "bx " + Str(self.k); } }
class C2 extn C1 { view fn two() -> int { return 2; } }
class C1 extn Bx<LateS> { view fn one() -> int { return 1; } }
struct LateS { n: int; }
fn main() -> int {
  let a: Bx<LateS> = C2(3);
  io::println(a.toString());
  let b: C1 = C2(4);
  io::println(b);
  io::println(Str(b.one()));
  return 0;
}
)pkn",
       "bx 3\nbx 4\n1\n"},
      {R"pkn(import ::io;
class Bx<T> { k: int; }
impl Showable for Bx<T is Cloneable> { view fn toString() -> Str { return "bx " + Str(self.k); } }
class Sub extn Bx<LateS> { view fn tag() -> int { return 9; } }
struct LateS { n: int; }
fn main() -> int { let a: Bx<LateS> = Sub(3); io::println(a.toString()); io::println(Sub(4)); io::println(Str(Sub(5).tag())); return 0; }
)pkn",
       "bx 3\nbx 4\n9\n"},
      {R"pkn(import ::io;
class Bx<T> { k: int; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { io::println("bx"); return Bx<T>(self.k); } }
class Sub extn Bx<LateS> { view fn tag() -> int { return 9; } }
impl Cloneable for Sub { view fn clone() -> Self { io::println("sub"); return Sub(self.k); } }
struct LateS { n: int; }
fn main() -> int { let a: Bx<LateS> = Sub(3); let c = a.clone(); io::println(Str(c.k)); let s = Sub(4); io::println(Str(s.tag())); return 0; }
)pkn",
       "sub\n3\n9\n"},
      {R"pkn(import ::io;
class Bx<T> { k: int; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { io::println("bx"); return Bx<T>(self.k); } }
class C2 extn C1 { view fn two() -> int { return 2; } }
impl Cloneable for C2 { view fn clone() -> Self { io::println("c2"); return C2(self.k); } }
class C1 extn Bx<LateS> { view fn one() -> int { return 1; } }
impl Cloneable for C1 { view fn clone() -> Self { io::println("c1"); return C1(self.k); } }
struct LateS { n: int; }
fn main() -> int {
  let a: Bx<LateS> = C2(3);
  let c = a.clone();
  let b: C1 = C2(4);
  io::println(Str(c.k + b.one()));
  let d = b.clone();
  io::println(Str(d.k));
  return 0;
}
)pkn",
       "c2\n4\nc2\n4\n"},
      {R"pkn(import ::io;
class Bx<T> { k: int; }
impl Cloneable for Bx<T>;
impl !Sendable for Bx<T is Cloneable>;
class Cx<T> { k: int; }
impl Cx<T is Sendable> { view fn get() -> int { return 5; } }
struct S { b: Bx<S>?; c: Cx<S>?; }
fn main() -> int { io::println(Str(Cx<S>(1).get())); return 0; }
)pkn",
       "5\n"},
  };
  for (const Run &run : runs) {
    LeakGuard g;
    auto r = compileAndRun(run.Program);
    ASSERT_TRUE(r.CompileOk) << run.Program << r.StdErr;
    EXPECT_EQ(r.StdOut, run.Out) << run.Program;
    g.expectNoLeaks("AProgramRunsAsWrittenWhateverItsOrder");
  }
}

// A conditional block bounded by a trait of the program's own (#478) gives
// its methods, statics and trait to the instances that meet the bound, an
// instance named before the bound's block and one whose argument meets it
// by a conditional block of its own.
TEST(Generics, AConditionalBlockBoundedByAProgramsTraitRuns) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
trait Named { view fn name() -> Str; }
trait Conv<U> { view fn conv() -> U; }
class Holder { b: Box<Dog>; }
class Kennel {
  b: Box<Wrap<Dog>>;
  view fn greet() -> Str { return self.b.greet(); }
}
fn hiWrapped(b: view Box<Wrap<Dog>>) -> Str { return b.greet(); }
class Box<T> { v: T; }
impl Box<T is Named> {
  view fn greet() -> Str { return "hi " + self.v.name(); }
  static fn named(t: T) -> Box<T> { return Box<T>(move t); }
}
impl Box<T is Conv<int>> { view fn num() -> int { return self.v.conv() + 1; } }
impl Box<T is Conv<T>> { view fn back() -> T { return self.v.conv(); } }
impl Box<T is Named & Copyable> {
  view fn twice() -> Str { return self.greet() + self.greet(); }
}
impl Showable for Box<T is Named> {
  view fn toString() -> Str { return "Box(" + self.v.name() + ")";
}
}
struct Dog {
  v : int; }
impl Named for Dog {
  view fn name() -> Str { return "dog" + Str(self.v); }
}
impl Conv<int> for Dog {
  view fn conv() -> int { return self.v; }
}
struct Pt { x: int; }
impl Conv<Pt> for Pt { view fn conv() -> Pt { return Pt(self.x * 10); } }
class Wrap<T> {
  w : T; }
impl Named for Wrap<T is Named> {
  view fn name() -> Str { return "wrapped " + self.w.name(); }
}
fn use<T is Named>(b : view Box<T>) -> Str { return b.greet(); }
fn main() -> int {
  let h = Holder(Box(Dog(1)));
  io::println(h.b.greet() + ", " + Box<Dog>::named(Dog(2)).twice());
  io::println(Str(Box(Dog(4)).num()) + " " + Str(Box(Pt(5)).back().x));
  io::println(Box(Wrap(Wrap(Dog(3)))).greet() + ", " + use(Box(Dog(6))));
  io::println(Str(Box(Dog(7))) + " " + Str(Box(Wrap(Dog(8)))));
  io::println(Kennel(Box(Wrap(Dog(9)))).greet() + ", " +
              hiWrapped(Box(Wrap(Dog(10)))));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "hi dog1, hi dog2hi dog2\n5 50\nhi wrapped wrapped dog3, "
            "hi dog6\nBox(dog7) Box(wrapped dog8)\nhi wrapped dog9, hi "
            "wrapped dog10\n");
  g.expectNoLeaks("AConditionalBlockBoundedByAProgramsTraitRuns");
}

// A `static fn` of a generic type, called with the type's arguments left to
// the call (#479), runs as the instance's: inferred from its arguments, from
// the slot its result flows into, and with a generic one's own.
TEST(Generics, AStaticFnInfersItsTypesArgumentsAndRuns) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
class Node { v: int; }
struct G<T> { v: T; }
impl G<T> {
  static fn mk(t: T) -> G<T> { return G<T>(move t); }
  static fn empty() -> G<T>? { return None; }
  static fn with<U>(t: T, u: U) -> (T, U) { return (move t, move u); }
  static fn of(xs: view [T]) -> int { return xs.len(); }
  static fn pair(a: T, b: T) -> (T, T) { return (move a, move b); }
  static fn cv<U>(t: view T) -> U? { return None; }
}
class B<T> { v: T; }
impl B<T> { static fn mk(t: T) -> B<T> { return B<T>(move t); } }
enum M<T> { Just(v: T), Nothing }
impl M<T> { static fn wrap(t: T) -> M<T> { return M<T>::Just(move t); } }
fn main() -> int {
  let a = G::mk(3);
  let n = G::mk(Node(4));
  let b = B::mk("s");
  let e: G<int>? = G::empty();
  let w = G::with(1, "u");
  let f = G::with<float>("t", 2);
  io::println(Str(a.v) + " " + Str(n.v.v) + " " + b.v + " " + Str(e) + " " +
              w.1 + " " + f.0 + Str(f.1) + " " + Str(G::of(["x", "y"])));
  io::println(Str(M::wrap(2.5)) + " " + Str(G::mk(G::mk(7)).v.v));
  let k: u8 = 250;
  let p = G::pair(k, 5);
  io::println(Str(p.0 + p.1) + " " + Str(G::cv<Str>(3)));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3 4 s None u t2 2\nJust(v: 2.5) 7\n255 None\n");
  g.expectNoLeaks("AStaticFnInfersItsTypesArgumentsAndRuns");
}
