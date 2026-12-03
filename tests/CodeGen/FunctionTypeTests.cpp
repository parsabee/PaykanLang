// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen / E2E tests for function values (docs/language/14-function-types.md):
// lambdas and their captures (by copy: values copied, references retained),
// named functions as values, calls through variables, fields, elements and
// results, closures stored, returned, passed across modules and matched as
// optionals.  Every runtime test runs under the tracking allocator and
// asserts zero live heap blocks afterwards, so each case checks both the
// observable output and that every closure and every capture is released
// exactly once.

#include "CodeGenTestUtils.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

std::string writeTempFile(const std::filesystem::path &dir,
                          const std::string &relPath,
                          const std::string &content) {
  auto full = dir / relPath;
  std::filesystem::create_directories(full.parent_path());
  std::ofstream ofs(full);
  ofs << content;
  return full.string();
}

} // namespace

TEST(FunctionType, LambdasNamedFunctionsAndCalls) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    fn square(x: int) -> int { return x * x; }
    fn apply(f: view (int) -> int, x: int) -> int { return f(x); }
    fn twice(f: (int) -> int) -> (int) -> int {
      let b: shared = mem::Box<(int) -> int>(move f);   // what a closure may capture
      return fn(x: int) -> int { return b.value()(b.value()(x)); };
    }
    class Button { label: Str; onClick: (Str) -> void; }
    struct Op { name: Str; run: (int, int) -> int; }
    fn main() -> int {
      n = 10;
      s: shared Str = "s";
      add = fn(x: int) -> int { return x + n; };   // captures n
      g = square;
      h = twice(fn(x: int) -> int { return x + n; });
      k: (int) -> int = fn(x: int) -> int { return x; };
      fs: ((int) -> int)[2] = [square, fn(x: int) -> int { return x + n; }];
      b = Button("ok", fn(l: Str) { io::println(l + s); });
      b.onClick("clicked ");
      o = Op("add", fn(a: int, b: int) -> int { return a + b; });
      v = fn(x: view Str, c: inout int) -> bool { c = c + x.len(); return c > 3; };
      m = 0;
      ok = v("abc", m);
      t: ((int) -> int, Str) = (square, "t");
      io::println(Str(apply(g, 3)) + " " + Str(h(1)) + " " + Str(fs[1](2)) + " " +
              Str(o.run(1, 2)) + " " + Str(t.0(4)) + " " + Str(m) + Str(ok));
      n = 20;                                      // the capture is a copy
      return add(1) + k(2);
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "clicked s\n9 21 12 3 16 3False\n");
  EXPECT_EQ(r.ExitCode, 13);
  g.expectNoLeaks("LambdasNamedFunctionsAndCalls");
}

// A capture is a copy of a Copyable value: a `shared fn`'s `self` (the same
// object, retained), a function value (its closure shared), a struct, an
// array, a tuple of `shared` references and a `shared` object, each released
// with the closure.  A plain method's `self` and a tuple holding a unique
// object or a `Str` are not Copyable, so capturing them is an error.
TEST(FunctionType, CapturesAreCopiedAndReleased) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node { n: int; view fn toString() -> Str { return "N" + Str(self.n); } }
    struct P { x: int; y: int; }
    struct Named { node: shared Node; label: shared Str; }
    class Counter {
      n: int;
      shared fn make() -> () -> int { return fn() -> int { return self.n + 1; }; }
      shared fn adder() -> (int) -> void { return fn(d: int) { self.n = self.n + d; }; }
    }
    fn makeAdders(base: int) -> ((int) -> int)[2] {
      return [fn(x: int) -> int { return x + base; }, fn(x: int) -> int { return x * base; }];
    }
    fn compose(f: (int) -> int, g: (int) -> int) -> (int) -> int {
      return fn(x: int) -> int { return g(f(x)); };
    }
    fn mapAll(xs: view int[], f: (int) -> int) -> int {
      total = 0;
      i = 0;
      while i < xs.len() { total = total + f(xs[i]); i = i + 1; }   // a copy out of the view
      return total;
    }
    fn describe(n: shared Node) -> (Str) -> Str {
      p = P(1, 2);
      t = (Named(n, "t"), 0);
      xs: int[2] = [3, 4];
      return fn(prefix: Str) -> Str {
        inner = fn() -> int { return p.x + t.0.label.len() + xs[1]; };
        return prefix + n.toString() + Str(inner()) + t.0.node.toString();
      };
    }
    fn main() -> int {
      c: shared mutable = Counter(5);
      get = c.make();                  // captures self: the same object
      add = c.adder();
      add(10);
      io::println(Str(get()) + " " + Str(c.n));
      fs = makeAdders(3);
      io::println(Str(fs[0](1)) + " " + Str(fs[1](2)));
      h = compose(fs[0], fs[1]);
      io::println(Str(h(1)) + " " + Str(mapAll([1, 2, 3], h)));
      d = describe(Node(7));           // a struct, a tuple, an array and an object, captured
      io::println(d(">"));
      opt: (() -> int)? = None;
      opt = move get;
      match opt {
        f: () -> int { io::println("some " + Str(f())); }
        None { io::println("none"); }
      }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "16 15\n4 6\n12 45\n>N76N7\nsome 16\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("CapturesAreCopiedAndReleased");
  auto e = compileAndRun(R"(
    class Node { n: int; }
    class Counter {
      n: int;
      fn make() -> () -> int { return fn() -> int { return self.n + 1; }; }
    }
    fn describe(n: Node) -> () -> int {
      t = (move n, "t");
      return fn() -> int { return t.1.len(); };
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(e.CompileOk);
  for (const char *msg :
       {"cannot capture 'self': a method borrows its receiver, and a function "
        "captures by copy; a 'shared fn' may capture it, or a 'weak' local of "
        "it ('me: weak mutable = self;')",
        "cannot capture 't' (a unique '(Node, Str)'): a function captures by "
        "copy"})
    EXPECT_NE(e.StdErr.find(msg), std::string::npos) << msg << "\n" << e.StdErr;
}

// A captured name is read-only, not a `view`: read, it is a value like any
// other, which the lambda returns, stores and passes on by value, whatever
// it holds (a struct, a tuple, a tagged union holding a reference, here a
// `shared Str`, since a function captures only Copyable values); the copy
// holds the references the capture does.
TEST(FunctionType, CapturedValuesAreReadAsValues) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    struct P { name: shared Str; }
    enum Shape { Circle(r: int), Named(label: shared Str) }
    fn constant<T is Copyable>(x: T) -> () -> T { return fn() -> T { return x; }; }
    fn show(p: P) -> Str { return p.name.clone(); }
    fn describe(s: Shape) -> Str {
      match s { n: Named { return n.label.clone(); } _ { return "circle"; } }
    }
    fn main() -> int {
      p = P("ada" + "!");
      t = (1, P("x" + "y"));
      sh = Shape::Named("sq" + "uare");
      getP = constant(p);
      getT = constant(t);
      getS = constant(sh);
      f = fn() -> Str { local = p; pair = t; return show(local) + pair.1.name + describe(sh); };
      io::println(getP().name + " " + getT().1.name + " " + describe(getS()) + " " + f());
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "ada! xy square ada!xysquare\n");
  g.expectNoLeaks("CapturedValuesAreReadAsValues");
}

TEST(FunctionType, ValuesHeldInPlaceCrossTheCall) {
  // Structs, tuples and fixed-size arrays as parameters (by value, `view`
  // and `inout`) and results of function values, and objects by value and
  // `view`: each passed and returned as a function's are.
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    struct P { x: int; name: Str; }
    class Node { n: int; }
    fn main() -> int {
      byVal = fn(p: P) -> P { return P(p.x + 1, p.name + "!"); };
      byView = fn(p: view P) -> int { return p.x + p.name.len(); };
      byInout = fn(p: inout P) { p.x = p.x * 10; p.name = "changed"; };
      tup = fn(t: (int, Str)) -> (Str, int) { return (t.1.clone(), t.0); };
      arr = fn(a: int[2], s: view Str[]) -> int[2] { return [a[1] + s.len(), a[0]]; };
      objs = fn(n: Node, m: view Node) -> Node { return Node(n.n + m.n); };
      p = P(1, "a");
      q = byVal(p.clone());
      byInout(q);
      t = tup((7, "seven"));
      xs = arr([1, 2], ["x", "y", "z"]);
      nd = objs(Node(1), Node(2));
      io::println(Str(byView(p)) + " " + Str(q.x) + " " + q.name + " " + t.0 + Str(t.1) + " " +
              Str(xs[0]) + Str(xs[1]) + " " + Str(nd.n));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2 20 changed seven7 51 3\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("ValuesHeldInPlaceCrossTheCall");
}

TEST(FunctionType, CallsOfValuesWithReferenceAndMemoryResults) {
  // A call through a function value that is not a name (an element, a
  // tuple's field, another call's result) returning a reference, an object
  // or a value held in memory; a named function in a variable without an
  // annotation, called and moved.
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node { v: int; view fn get() -> int { return self.v; } }
    struct P { x: int; name: Str; }
    fn sq(x: int) -> int { return x * x; }
    fn mkS() -> Str { return "s"; }
    fn mkNode(v: int) -> Node { return Node(v); }
    fn mkP(x: int) -> P { return P(x, "p" + Str(x)); }
    fn mkF() -> (int) -> int { return sq; }
    fn main() -> int {
      fs: (() -> Str)[1] = [mkS];
      a = fs[0]();
      io::println(fs[0]());
      io::println(fs[0]() + "!" + a);
      ns: ((int) -> Node)[1] = [mkNode];
      io::println(Str(ns[0](3).get()) + " " + Str(ns[0](4).v));
      ps: ((int) -> P)[1] = [mkP];
      p = ps[0](7);
      t: ((int) -> Str, int) = (fn(x: int) -> Str { return "t" + Str(x); }, 0);
      io::println(p.name + " " + Str(p.x) + " " + t.0(8) + " " + Str(mkF()(5)) + " " + ps[0](1).name);
      g = sq;
      h = move g;
      g = fn(x: int) -> int { return x + 1; };
      return h(3) + g(3);
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "s\ns!s\n3 4\np7 7 t8 25 p1\n");
  EXPECT_EQ(r.ExitCode, 13);
  g.expectNoLeaks("CallsOfValuesWithReferenceAndMemoryResults");
}

TEST(FunctionType, TheCalleeOutlivesItsArguments) {
  // An argument that rebinds the variable or the field holding the closure
  // being called: the call keeps its own reference to the closure.
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class O { cb: (int) -> int; n: int; }
    fn reset(o: shared mutable O) -> int {
      o.cb = fn(x: int) -> int { return x * 100; };
      o.n = o.n + 1;
      return o.n;
    }
    fn swap(f: inout (int) -> int) -> int {
      f = fn(x: int) -> int { return x - 1; };
      return 10;
    }
    fn main() -> int {
      k = 5;
      o: shared mutable = O(fn(x: int) -> int { return x + k; }, 0);
      a = o.cb(reset(o));              // the closure held before, with 1
      b = o.cb(1);                     // the replacement
      f = fn(x: int) -> int { return x + k; };
      c = f(swap(f));                  // the closure held before, with 10
      d = (f)(swap(f));                // x - 1, with 10
      io::println(Str(a) + " " + Str(b) + " " + Str(c) + " " + Str(d));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6 100 15 9\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("TheCalleeOutlivesItsArguments");
}

TEST(FunctionType, EqualWhenTheCodeAndTheClosureAre) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Box<T> { v: T; view fn get() -> view T { return self.v; } fn set(v: T) { self.v = move v; } }
    implement Box<T> { fn __init__(v: T) { self.v = move v; } }
    fn main() -> int {
      f = fn(x: int) -> int { return x + 1; };
      g = f;                           // the same closure
      h = fn(x: int) -> int { return x + 1; };
      b: mutable = Box(f);
      b.set(h);
      k = b.get() == h;                // a view of a function value: compared, not stored
      fs: ((int) -> int)[2] = [f, h];
      fs[0] = fs[1];
      io::println(Str(f == g) + " " + Str(f == h) + " " + Str(k) + " " + Str(fs[0] == h) + " " + Str(f != g));
      i = 0;
      total = 0;
      while i < 3 {
        mk = fn() -> int { return i * 2; };   // a closure per iteration
        total = total + mk();
        i = i + 1;
      }
      return total + fs[0](1);
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True False True True False\n");
  EXPECT_EQ(r.ExitCode, 8);
  g.expectNoLeaks("EqualWhenTheCodeAndTheClosureAre");
}

TEST(FunctionType, FunctionValuesAreValues) {
  // A function value is its code and its closure, held in place: equal
  // when both are the same, Copyable (copied with its closure shared), a
  // ValueType, and optional with None as no code.  A call through a field
  // keeps its closure while an argument replaces it; the object is `shared
  // mutable`, since a unique one cannot be copied into that argument.
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn square(x: int) -> int { return x * x; }
    fn cube(x: int) -> int { return x * x * x; }
    fn same() -> (int) -> int { return fn(x: int) -> int { return x + 1; }; }
    fn adder(n: int) -> (int) -> int { return fn(x: int) -> int { return x + n; }; }
    fn keep<T is ValueType>(x: T) -> T { return x; }
    fn pick(c: bool) -> ((int) -> int)? { return if c then square else None; }
    fn swapIn(f: inout (int) -> int) { f = cube; }
    fn callView(f: view (int) -> int) -> int { return f(5); }
    struct Pair { f: (int) -> int; g: ((int) -> int)?; }
    class Holder { cb: ((int) -> int)?; }
    class Runner { run: (int) -> int; }
    fn clear(x: shared mutable Runner) -> int { x.run = square; return 2; }
    fn main() -> int {
      a = square;
      b = square;
      io::println(Str(a == b) + " " + Str(a == cube) + " " + Str(same() == same()) +
              " " + Str(adder(1) == adder(1)));
      k = keep(square);
      p = Pair(adder(2), None);
      q = p;
      io::println(Str(k(3)) + " " + Str(q.f(3)) + " " + Str(p.g == None) + " " +
              Str(q.f == p.f));
      h: mutable = Holder(None);
      e = h.cb == None;
      h.cb = adder(10);
      io::println(Str(e) + " " + Str(h.cb != None));
      match h.cb {
        f: (int) -> int { h.cb = None; io::println(Str(f(1)) + " " + Str(h.cb == None)); }
        None { io::println("none"); }
      }
      match pick(False) { f: (int) -> int { io::println("some"); } None { io::println("none"); } }
      match pick(True) { _ { io::println("any"); } }
      match pick(True) { f: (int) -> int { io::println(Str(f(4))); } _ { } }
      run: shared mutable = Runner(adder(10));
      io::println(Str(run.run(clear(run))) + " " + Str(run.run(2)));
      v = square;
      swapIn(v);
      io::println(Str(v(2)) + " " + Str(callView(v)) + " " + Str(v == cube));
      fs: ((int) -> int)[3] = [square, adder(1), cube];
      t = (fs[1], 7);
      return t.0(t.1);
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True False True False\n"
                      "9 5 True True\n"
                      "True True\n"
                      "11 True\n"
                      "none\n"
                      "any\n"
                      "16\n"
                      "12 4\n"
                      "8 125 True\n");
  EXPECT_EQ(r.ExitCode, 8);
  g.expectNoLeaks("FunctionValuesAreValues");
  auto e = compileAndRun(R"(
    fn square(x: int) -> int { return x * x; }
    class Runner { run: (int) -> int; }
    fn clear(x: mutable Runner) -> int { x.run = square; return 2; }
    fn main() -> int {
      run: mutable = Runner(square);
      return run.run(clear(run));
    }
  )");
  EXPECT_FALSE(e.CompileOk);
  EXPECT_NE(
      e.StdErr.find("cannot copy 'run' (a unique 'mutable Runner'); write "
                    "'move run' to transfer it, or declare it 'shared "
                    "mutable Runner'"),
      std::string::npos)
      << e.StdErr;
}

TEST(FunctionType, AcrossModules) {
  LeakGuard g;
  auto tmpDir = paykan::test::tempDir() / "pkn_function_type_module_test";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);
  writeTempFile(tmpDir, "lib/ops.pkn", R"(
import ::memory as mem;
fn square(x: int) -> int { return x * x; }
fn twice(f: (int) -> int) -> (int) -> int {
  let b: shared = mem::Box<(int) -> int>(move f);   // what a closure may capture
  return fn(x: int) -> int { return b.value()(b.value()(x)); };
}
class Button {
  label: Str;
  onClick: (Str) -> Str;
  fn click() -> Str { return self.onClick(self.label.clone()); }
}
struct Op { name: Str; run: (int, int) -> int; }
fn makeCounter(start: int) -> () -> int { return fn() -> int { return start + 1; }; }
fn applyAll(xs: view int[], f: view (int) -> int) -> int {
  t = 0; i = 0;
  while i < xs.len() { t = t + f(xs[i]); i = i + 1; }
  return t;
}
)");
  auto mainPath = writeTempFile(tmpDir, "main.pkn", R"(import ::io;
import lib::ops;
fn plus(a: int, b: int) -> int { return a + b; }
fn main() -> int {
  sq = ops::square;                    // an imported function as a value
  t = ops::twice(ops::square);         // a closure made in the other module
  b: mutable = ops::Button("b", fn(l: Str) -> Str { return l + "!"; });
  c = ops::makeCounter(41);
  o = ops::Op("plus", plus);
  k: (int) -> int = ops::twice(fn(x: int) -> int { return x + 1; });
  io::println(Str(t(3)) + " " + b.click() + " " + Str(c()) + " " + Str(o.run(2, 3)) + " " + Str(k(0)) + " " + Str(ops::applyAll([1, 2], sq)));
  return 0;
}
)");
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "81 b! 42 5 2 5\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("AcrossModules");
  std::filesystem::remove_all(tmpDir);
}

// A function value is Copyable: its clone is a copy, sharing its closure, so
// it is `==` to the original, wherever the value is held (a variable, a
// struct's field, an array's element, a tuple's element, an object's field).
// A clone read in place out of a struct, an array or a tuple once tripped the
// lowering's chain visitor.
TEST(FunctionType, ACloneIsACopyWhereverItIsHeld) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn sq(x: int) -> int { return x * x; }
    struct Pair { f: (int) -> int; n: int; }
    class Holder { f: (int) -> int; }
    fn main() -> int {
      k = 3;
      let add = fn(x: int) -> int { return x + k; };
      let p = Pair(add, 1);
      let fs = [sq, add];
      let t = (add, 2);
      let h = Holder(add);
      let a = add.clone();
      let b = p.f.clone();
      let c = fs[1].clone();
      let d = t.0.clone();
      let e = h.f.clone();
      io::println(Str(a(1)) + " " + Str(b(1)) + " " + Str(c(1)) + " " +
                  Str(d(1)) + " " + Str(e(1)) + " " + Str(fs[0].clone()(5)));
      io::println(Str(a == add) + " " + Str(p.f.clone() == p.f) + " " +
                  Str(fs[1].clone() == add) + " " + Str(e == h.f));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "4 4 4 4 4 25\nTrue True True True\n");
  g.expectNoLeaks("ACloneIsACopyWhereverItIsHeld");
}
