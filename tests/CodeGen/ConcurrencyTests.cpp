// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen / E2E tests for the concurrency prototype
// (docs/design/concurrency.md, samples/concurrency/README.md): tasks
// (`async fn`, `await`), `parallel for`, `atomic` and `mutex` cells,
// `atomic` objects, `move` and the qualifiers at run time.  Each
// test compiles and runs a small program through the mlir backend's JIT, which
// loads MLIR's async runtime and LLVM's OpenMP runtime when a program uses
// them, and checks its exact output.
//
// Two things decide which tests check the heap:
//
// * An `atomic` cell, a `mutex` cell and a frozen (`atomic`)
//   object are immortal in the prototype: their counts are PAYKAN_REF_MAX
//   and they are never freed (the samples README, "What is not").  A
//   program that makes one leaks it by design, so those tests run without
//   a LeakGuard and say so.
// * The tracking allocator's counters are plain integers shared by every
//   thread (src/Runtime/Heap.c).  A test that does check the heap keeps
//   the threads from allocating at once: a task that runs beside another
//   touches no object or Str, and a task that does is awaited before the
//   next such task starts.  A parallel body touches values only.
//
// The programs are deterministic: tasks run on a pool, so a program prints
// only after awaiting, and reductions fold in chunk order whatever the
// thread count.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

// -- Tasks

// A call of an `async fn` starts a task and returns at once; `await` gives
// its result.  Three tasks run before any is awaited, a task awaits a task
// of its own, twenty tasks are started and awaited in a loop, an awaited
// call is an operand, and `async fn main` returns the exit code.  No task
// body allocates, so only main's thread touches the heap.
TEST(Concurrency, TasksAreStartedThenAwaited) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    async fn add(a: int, b: int) -> int { return a + b; }
    async fn square(n: int) -> int {
      let t = add(n, n);
      let d = await t;
      return d * n / 2;
    }
    async fn count(upto: int) -> int {
      s = 0;
      for i in 0..upto { s += i; }
      return s;
    }
    async fn main() -> int {
      let t = add(2, 3);
      io::println("add " + Str(await t));
      let a = square(3);
      let b = square(4);
      let c = square(5);
      io::println(Str(await a) + " " + Str(await b) + " " + Str(await c));
      total = 0;
      for i in 0..20 {
        let k = count(i);
        total += await k;
      }
      io::println("total " + Str(total));
      io::println("inline " + Str(await add(10, 20)));
      return await add(1, 2);
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "add 5\n9 16 25\ntotal 1140\ninline 30\n");
  EXPECT_EQ(r.ExitCode, 3);
  g.expectNoLeaks("TasksAreStartedThenAwaited");
}

// A task returns a reference it made, takes one by `move` and hands it
// back, and releases one it was given at its end.  Each task is awaited
// before the next starts, so one thread at a time touches the heap, and the
// object made on a worker is freed by main with nothing left over.
TEST(Concurrency, ATaskReturnsAReference) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Job { name: Str; n: int; }
    async fn mk(n: int) -> Job { return Job("job" + Str(n), n); }
    async fn pass(j: Job) -> Job { return j; }
    async fn weigh(j: Job) -> int { return j.n * 2; }
    fn main() -> int {
      let t = mk(7);
      let job = await t;
      io::println(job.name + " " + Str(job.n));
      let p = pass(move job);
      let back = await p;
      io::println(back.name);
      let w = weigh(move back);
      io::println(Str(await w));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "job7 7\njob7\n14\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("ATaskReturnsAReference");
}

// -- parallel for

// The reductions: a sum, a product, two in one loop (an int and a float),
// `-=` over an inclusive range, and a dot product over `view` arrays.  Each
// chunk accumulates its own partial and the partials fold in chunk order,
// so the float sum is the same on every run.
TEST(Concurrency, ParallelForReductions) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn dot(xs: view [int], ys: view [int]) -> int {
      s = 0;
      parallel for i in 0..xs.len() { s += xs[i] * ys[i]; }
      return s;
    }
    fn main() -> int {
      s = 0;
      parallel for i in 0..10000 { s += i; }
      io::println("sum " + Str(s));
      p = 1;
      parallel for i in 1..20 { p *= i; }
      io::println("product " + Str(p));
      a = 0;
      b = 0.0;
      parallel for i in 0..5000 { a += i % 3; b += 0.5; }
      io::println("two " + Str(a) + " " + Str(b));
      d = 100;
      parallel for i in 0..=10 { d -= i; }
      io::println("minus " + Str(d));
      xs = [0; 6000];
      ys = [0; 6000];
      for i in 0..6000 { xs[i] = i; ys[i] = 2; }
      io::println("dot " + Str(dot(xs, ys)));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "sum 49995000\n"
                      "product 121645100408832000\n"
                      "two 4999 2500\n"
                      "minus 45\n"
                      "dot 35994000\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("ParallelForReductions");
}

// An array is written at the loop's index only: through an `inout`
// parameter, and a local array of the caller's own.  Every element is
// written by exactly one iteration, so the loop needs no reduction.
// `continue` ends one iteration, on every path: in order on the calling
// thread, and in chunks whose threads each have their own exit flag.  What
// the iteration holds is let go of.  A loop in the body has its own `break`
// and `continue`.
TEST(Concurrency, ParallelForContinue) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      few = 0;
      parallel for i in 0..100 {
        if i % 2 == 0 { continue; }
        few += i;
      }
      many = 0;
      parallel for i in 0..100000 {
        if i % 3 == 0 { continue; }
        many += 1;
      }
      owned = 0;
      parallel for i in 0..20000 {
        let s = Str(i);
        if i % 2 == 0 { continue; }
        owned += s.len() - s.len() + 1;
      }
      inner = 0;
      parallel for i in 0..20000 {
        j = 0;
        while True {
          j += 1;
          if j == 2 { continue; }
          if j > 4 { break; }
          inner += 1;
        }
        for k in 0..3 {
          if k == 1 { continue; }
          inner += 1;
        }
        if i % 2 == 0 { continue; }
        inner += 1;
      }
      nested = 0;
      parallel for i in 0..64 {
        if i % 4 != 0 { continue; }
        parallel for j in 0..64 {
          if j % 2 == 0 { continue; }
          nested += 1;
        }
      }
      after = 0;
      for i in 0..4 {
        if i == 2 { continue; }
        after += 1;
      }
      io::println(Str(few) + " " + Str(many) + " " + Str(owned) + " "
                  + Str(inner) + " " + Str(nested) + " " + Str(after));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2500 66666 10000 110000 512 3\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("ParallelForContinue");
}

// A reduction written in a nested loop is a reduction of each loop it is
// outside of: the inner loop's fold is a chunk's partial, not the variable.
TEST(Concurrency, ParallelForNestedReductionIsFoldedOnce) {
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      s = 0;
      parallel for i in 0..2000 {
        parallel for j in 0..100 {
          s += 1;
        }
      }
      io::println(Str(s));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "200000\n");
}

// The partials of a loop with a reduction are stack space of the function,
// not of each time round the loop around it.
TEST(Concurrency, ParallelForInALoopKeepsItsPartialsOnce) {
  auto r = compileAndRun(R"(import ::io;
    fn f(i: int) -> int { return i; }
    fn main() -> int {
      r = 0;
      for j in 0..100000 {
        s = 0;
        parallel for i in 0..3 { s += f(i); }
        r += s;
      }
      io::println(Str(r));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "300000\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// Code after a `continue` is dead, and may open statements of its own.
TEST(Concurrency, DeadCodeAfterAContinueIsDiscarded) {
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      parallel for i in 0..1 {
        continue;
        if i == 1 {
          continue;
          if i == 2 { }
          while i == 3 { }
          parallel for j in 0..2 { }
        } else { }
      }
      io::println("done");
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "done\n");
}

TEST(Concurrency, AGenericAsyncFunctionIsAwaited) {
  auto r = compileAndRun(R"(import ::io;
    async fn t<T is Copyable>(x: T) -> T { return x; }
    async fn m() -> int {
      let h = t(7);
      return await h;
    }
    fn main() -> int {
      let h = m();
      io::println(Str(await h));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "7\n");
}

// The folds wrap as the type's own operations do, whatever the chunks'
// partials added up to; a reduction on an `inout` writes through it.
TEST(Concurrency, ParallelForReductionsKeepTheirType) {
  auto r = compileAndRun(R"(import ::io;
    fn f(s: inout int) { parallel for i in 0..4 { s += i; } }
    fn g(s: inout float, t: inout u8) {
      parallel for i in 0..4 { s += 0.5; t += 100; }
    }
    fn main() -> int {
      s: u8 = 200;
      parallel for i in 0..100 { s += 1; }
      a: u8 = 0;
      parallel for i in 0..10000 { if i % 2 == 0 { continue; } a += 1; }
      b: i32 = 2147483647;
      parallel for i in 0..2 { b += 1; }
      c: i8 = -100;
      parallel for i in 0..100 { c -= 1; }
      d: u8 = 3;
      parallel for i in 0..3 { d *= 7; }
      n: u8 = 0;
      parallel for i in 0..3000 { parallel for j in 0..3 { n += 1; } }
      io::println(Str(s) + " " + Str(a) + " " + Str(b) + " " + Str(c) + " "
                  + Str(d) + " " + Str(n));
      t = 10;
      f(t);
      k = 1;
      r: inout = k;
      parallel for i in 0..10 { r += 1; }
      x = 0.0;
      y: u8 = 0;
      g(x, y);
      io::println(Str(t) + " " + Str(k) + " " + Str(x) + " " + Str(y));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "44 136 -2147483647 56 5 40\n16 11 2 144\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// A lambda in dead code builds a function of its own while the dead
// statement around it is still open.
TEST(Concurrency, ALambdaInDeadCodeLeavesItsStatementOpen) {
  auto r = compileAndRun(R"(fn f() -> int {
      return 1;
      if True {
        let g = fn(x: int) -> int { return x; };
      }
      return 0;
    }
    fn main() -> int {
      parallel for i in 0..3 {
        continue;
        if i == 1 {
          let g = fn() -> int { return 1; };
        }
      }
      return f();
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 1);
}

// Borrows across an `await`: an `inout` local of the function's own storage
// keeps its update, a struct's method that changes `self` is given storage
// the caller owns, a `view fn` of a field of `self` or of a `view`
// parameter reads a copy lent to it, and a read in use across a wait holds
// what it read.
TEST(Concurrency, BorrowsAcrossAnAwait) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    struct Pair { a: int; b: int; }
    impl Pair {
      async view fn sum() -> int { return self.a + self.b; }
      async fn bump() -> int { self.a = self.a + 1; return self.a; }
      async fn grow() -> int { return await self.bump() + await self.sum(); }
    }
    struct Named { name: Str; n: int; }
    impl Named {
      async view fn size() -> int { return self.name.len() + self.n; }
    }
    class Holder { p: Pair; nm: Named; label: Str; }
    impl Holder {
      async view fn work() -> int {
        let s = await self.p.sum();
        return s + self.label.len();
      }
    }
    async fn tick(k: int) -> int { return k; }
    fn use(a: view Str, n: int) -> int { return a.len() + n; }
    fn viaView(h: view Holder) -> int { return await h.p.sum(); }
    fn viaInout(p: inout Pair, q: view Pair) -> int {
      n: inout = p.b;
      let e = await tick(10);
      n = n + e;
      return await p.bump() + await p.sum() + await q.sum();
    }
    fn held(h: shared mutable Holder) -> int {
      let t = tick(2);
      return use(h.label, await t);
    }
    fn frozen(h: atomic Holder) -> int {
      return await h.p.sum() + await h.nm.size();
    }
    fn main() -> int {
      h = Holder(Pair(1, 2), Named("ab", 3), "lbl");
      let w = await h.work();
      p = Pair(3, 4);
      let g = await p.grow();
      let own = await h.nm.size() + await h.p.bump();
      io::println(Str(w) + " " + Str(g) + " " + Str(viaView(h)) + " " +
                  Str(viaInout(p, Pair(1, 1))) + " " + Str(own));
      s: shared mutable = Holder(Pair(0, 0), Named("n", 0), "shared");
      let f: atomic = Holder(Pair(5, 6), Named("xyz", 1), "f");
      io::println(Str(held(s)) + " " + Str(frozen(f)));
      return 0;
    })");
  EXPECT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0);
  EXPECT_EQ(r.StdOut, "6 12 4 26 7\n8 15\n");
}

// The program's own `async fn main` has no function that starts it but
// the entry point: a call of it in the program starts its task, whichever
// of the two is declared first.
TEST(Concurrency, ACallOfAsyncMainStartsItsTask) {
  for (const char *src : {R"(import ::io;
    async fn main() -> int {
      io::println("main");
      return await again(1);
    }
    async fn again(n: int) -> int {
      if n > 0 { return 0; }
      return await main();
    })",
                          R"(import ::io;
    async fn again(n: int) -> int {
      if n > 0 { return 0; }
      return await main();
    }
    async fn main() -> int {
      io::println("main");
      return await again(1);
    })"}) {
    auto r = compileAndRun(src);
    EXPECT_TRUE(r.CompileOk) << r.StdErr;
    EXPECT_EQ(r.ExitCode, 0);
    EXPECT_EQ(r.StdOut, "main\n");
  }
}

// An async method: of a class, dispatched virtually; of a struct; `static`;
// the receiver of a handle awaited later.  A value held in memory goes in
// and comes back on the heap.  Every object and block is let go of.
TEST(Concurrency, AsyncMethodsAndValuesInMemory) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class C {
      n: int;
      async view fn get(k: int) -> int { return self.n + k; }
    }
    impl C {
      fn __init__(n: int) { self.n = n; }
      async view fn twice() -> int { return 2 * await self.get(0); }
    }
    class D extn C {
      async view fn get(k: int) -> int { return self.n * 10 + k; }
    }
    impl D { fn __init__(n: int) { __super__(n); } }
    class S { n: int; }
    impl S { static async fn seven() -> int { return 7; } }
    class N { v: int; }
    struct P { x: int; y: int; }
    impl P { async view fn sum() -> int { return self.x + self.y; } }
    struct H { n: N; k: int; }
    async fn mk(a: int) -> (int, Str) { return (a, "one"); }
    async fn point(a: int) -> P { return P(a, a * 2); }
    async fn opt(a: int) -> int? { if a > 0 { return a; } return None; }
    async fn take(p: P, t: (int, Str), xs: [int; 3]) -> int {
      return p.x + t.0 + xs[2] + t.1.len();
    }
    async fn pass(h: H) -> H { return h; }
    async fn run() -> int {
      let c = C(5);
      let a = await c.get(1);
      let b = await c.twice();
      let d: C = D(2);
      let e = await d.get(3);
      let p = P(3, 4);
      let f = await p.sum();
      let t = await mk(7);
      let q = await point(8);
      let z = await take(P(1, 2), (3, "four"), [1, 2, 3]);
      let s = await S::seven();
      let h = await pass(H(N(4), 1));
      let m = H(N(5), 2);
      let n = await pass(move m);
      io::println(Str(a) + " " + Str(b) + " " + Str(e) + " " + Str(f) + " "
                  + Str(t.0) + t.1 + " " + Str(q.y) + " " + Str(z) + " "
                  + Str(s) + " " + Str(h.n.v + n.n.v));
      match await opt(1) {
        v: int { io::println(Str(v)); }
        None { io::println("none"); }
      }
      match await opt(0) {
        v: int { io::println(Str(v)); }
        None { io::println("none"); }
      }
      return 0;
    }
    fn main() -> int {
      let t = run();
      await t;
      let h: atomic = C(4);
      let u = h.get(1);
      let v = h.get(2);
      io::println(Str(await u + await v));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6 10 23 7 7one 16 11 7 9\n1\nnone\n11\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("AsyncMethodsAndValuesInMemory");
}

// A receiver lent to a task, and a temporary it holds, last until the await;
// a part read from an awaited value is its own.  Each slot of an async body
// lives in its coroutine's frame, also one used only after the last await.
TEST(Concurrency, AwaitedTemporariesAndSlotsAcrossAwaits) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class N { v: int; }
    impl N { fn __init__(v: int) { self.v = v; } }
    struct S { n: N; }
    impl S { async view fn rd() -> int { return self.n.v; } }
    struct T { s: Str; }
    impl T { async view fn rd() -> int { return self.s.len(); } }
    class C {
      n: int;
      async view fn b() -> int { return self.n; }
      async view fn a() -> int { return await self.b(); }
      async view fn pair() -> (int, int) { return (1, self.n); }
    }
    struct P { s: Str; }
    async fn mk() -> P { return P("v" + Str(1)); }
    async fn tup() -> (int, N) { return (1, N(5)); }
    fn makeT() -> T { return T("a" + Str(1)); }
    async fn rec(n: int) -> (int, int) {
      if n < 2 { return (n, 1); }
      let x = await rec(n - 1);
      return (x.0 + 1, x.1);
    }
    async fn slot(c: C) -> int {
      let p = await c.pair();
      return p.1;
    }
    async fn opt(n: int?) -> (int, int) {
      match n {
        a: int { return (a, 1); }
        None { return (0, 0); }
      }
    }
    async fn one() -> int { return 1; }
    async fn arm(c: bool) -> int {
      r = 0;
      match c {
        True { r = await one(); }
        _ { }
      }
      return r;
    }
    fn main() -> int {
      io::println((await mk()).s);
      io::println(Str((await tup()).1.v));
      io::println(Str(await S(N(5)).rd()));
      io::println(Str(await T("a" + Str(1)).rd()));
      io::println(Str(await makeT().rd()));
      s = 0;
      for i in 0..20000 { s += await C(1).a(); }
      io::println(Str(s));
      io::println(Str((await rec(3)).0));
      io::println(Str(await slot(C(3))));
      io::println(Str((await opt(2)).0));
      io::println(Str(await arm(True)));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "v1\n5\n5\n2\n2\n20000\n3\n3\n2\n1\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("AwaitedTemporariesAndSlotsAcrossAwaits");
}

// `await t;` makes a future its value in place: a number, an object, a
// struct (in memory), a tuple, an enum with a payload, a `Str`, optionals,
// a result; awaited on both branches of an `if`; and an expression's
// `await` that copies (a number) or moves (an object) the value on.  Each
// value is released once, with its variable.
TEST(Concurrency, AFutureIsAwaitedInPlace) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Node { n: int; }
struct Span { a: int; b: int; }
struct Named { who: Str; n: int; }
enum Shape { Dot, Line(len: int), Tag(name: Str) }
class Gone is Raisable {
  why: Str;
  view fn message() -> Str { return self.why.clone(); }
}
async fn count(n: int) -> int { return n * 2; }
async fn mk(n: int) -> Node { return Node(n); }
async fn span(n: int) -> Span { return Span(n, 2 * n); }
async fn named(n: int) -> Named { return Named("w" + Str(n), n); }
async fn pair(n: int) -> (int, Str) { return (n, "p" + Str(n)); }
async fn shape(n: int) -> Shape { return Shape::Tag("s" + Str(n)); }
async fn word(n: int) -> Str { return "x" + Str(n); }
async fn maybe(n: int) -> int? { if n > 0 { return n; } return None; }
async fn smaybe(n: int) -> Str? { if n > 0 { return "m" + Str(n); } return None; }
async fn fail(n: int) -> Str ! Gone {
  if n > 0 { return "ok" + Str(n); }
  raise Gone("no");
}
fn take(f: future int) -> int {
  await f;
  return f + 1;
}
fn give(n: int) -> future Node { return mk(n); }
fn main() -> int {
  let a = count(1);
  await a;
  io::println(Str(a));
  let b = mk(2);
  await b;
  io::println(Str(b.n));
  let c = span(3);
  await c;
  io::println(Str(c.a + c.b));
  let d = named(4);
  await d;
  io::println(d.who + Str(d.n));
  let e = pair(5);
  await e;
  io::println(e.1 + Str(e.0));
  let f = shape(6);
  await f;
  match f {
    t: view Tag { io::println(t.name); }
    _ { io::println("?"); }
  }
  let g = word(7);
  await g;
  io::println(g);
  let h = maybe(8);
  await h;
  io::println(Str(h));
  let i = smaybe(9);
  await i;
  io::println(Str(i));
  let j = fail(10);
  await j;
  match j {
    s: view Str { io::println(s); }
    ! x: view Gone { io::println(x.message()); }
  }
  let k = count(11);
  let k2 = await k;
  io::println(Str(k + k2));
  io::println(Str(take(count(12))));
  let l = give(13);
  await l;
  io::println(Str(l.n));
  let m = count(14);
  if 1 > 0 { await m; } else { await m; }
  io::println(Str(m));
  let n = mk(15);
  let n2 = await n;
  io::println(Str(n2.n));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "2\n2\n9\nw44\np55\ns6\nx7\n8\nm9\nok10\n44\n25\n13\n28\n15\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("AFutureIsAwaitedInPlace");
}

// A future is passed (to a function, an `async fn`, a method, a lambda),
// returned, moved to another variable and read by a lambda once awaited;
// one declared in a loop's body is new each iteration.  An expression's
// `await` of a Copyable struct copies it, of a move-only one moves it.
TEST(Concurrency, AFutureIsPassedReturnedAndCaptured) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Node { n: int; }
struct Span { a: int; b: int; }
async fn count(n: int) -> int { return n * 2; }
async fn mk(n: int) -> Node { return Node(n); }
async fn span(n: int) -> Span { return Span(n, 2 * n); }
async fn word(n: int) -> Str { return "w" + Str(n); }
struct Named { who: Str; n: int; }
async fn named(n: int) -> Named { return Named("n" + Str(n), n); }
fn hand(t: future Node) -> future Node { let u = move t; return u; }
async fn wrap(f: future int) -> int {
  await f;
  return f + 100;
}
class Box2 {
  k: int;
  view fn add(f: future int) -> int { await f; return f + self.k; }
}
fn pass(f: future Node) -> future Node { return f; }
fn later(f: future Span) -> int {
  let s = await f;
  return s.a + f.b;
}
fn main() -> int {
  sum = 0;
  for i in 0..3 {
    let t = count(i);
    await t;
    sum = sum + t;
  }
  io::println(Str(sum));
  let w = wrap(count(5));
  io::println(Str(await w));
  let b = Box2(7);
  io::println(Str(b.add(count(1))));
  let p = pass(mk(9));
  await p;
  io::println(Str(p.n));
  let u = mk(3);
  let v = move u;
  await v;
  io::println(Str(v.n));
  io::println(Str(later(span(4))));
  let f = fn(g: future int) -> int { await g; return g * 3; };
  io::println(Str(f(count(2))));
  let c = count(6);
  await c;
  let h = fn() -> int { return c + 1; };
  io::println(Str(h()));
  let s = span(1);
  await s;
  let s2 = s;
  io::println(Str(s2.a + s.b));
  words = 0;
  for i in 0..3 {
    let w = word(i);
    await w;
    words = words + w.len();
  }
  io::println(Str(words));
  let d = named(5);
  let d2 = await d;
  io::println(d2.who + Str(d2.n));
  let e = hand(mk(8));
  await e;
  e.n += 1;
  io::println(Str(e.n));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6\n110\n9\n9\n3\n12\n12\n13\n3\n6\nn55\n9\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("AFutureIsPassedReturnedAndCaptured");
}

TEST(Concurrency, ParallelForWritesAnInoutArrayAtTheLoopsIndex) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn saxpy(a: float, xs: view [float], ys: inout [float]) {
      parallel for i in 0..xs.len() { ys[i] = a * xs[i] + ys[i]; }
    }
    fn main() -> int {
      xs = [0.0; 5000];
      ys = [1.0; 5000];
      for i in 0..5000 { xs[i] = float(i); }
      saxpy(2.0, xs, ys);
      io::println(Str(ys[0]) + " " + Str(ys[1]) + " " + Str(ys[4999]));
      zs = [0; 8192];
      parallel for i in 0..8192 { zs[i] = i * 2; }
      io::println(Str(zs[0]) + " " + Str(zs[4095]) + " " + Str(zs[8191]));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 3 9999\n0 8190 16382\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("ParallelForWritesAnInoutArrayAtTheLoopsIndex");
}

// The trip counts the lowering treats differently: zero iterations run no
// chunk; a light body (no call, no loop) under 4096 iterations runs inline
// on the calling thread, where a fork cannot pay (benchmarks/README.md);
// over 4096 it forks; a body with a loop of its own is heavy and forks at
// any count.  The result is the same on every path.
TEST(Concurrency, ParallelForTripCounts) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      z = 0;
      parallel for i in 0..0 { z += 1; }
      io::println("none " + Str(z));
      n = 0;
      parallel for i in 0..100 { n += 1; }
      io::println("inline " + Str(n));
      m = 0;
      parallel for i in 0..5000 { m += 1; }
      io::println("forked " + Str(m));
      h = 0;
      parallel for i in 0..64 {
        k = 0;
        for j in 0..i { k += j; }
        h += k;
      }
      io::println("heavy " + Str(h));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "none 0\ninline 100\nforked 5000\nheavy 41664\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("ParallelForTripCounts");
}

// -- atomic

// A cell of every kind: `int`, `i8` (wrapping on `+=` and `-=` like i8
// arithmetic), `u8`, `float`, `f32`, `bool` and `char`; a read is a load,
// `=` a store, `+=` and `-=` one atomic add.  The cells are immortal, so
// the program leaks them by design and the heap is not checked.
TEST(Concurrency, AtomicCellsOfEveryType) {
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      n: atomic int = 5;
      n += 10;
      n -= 3;
      i: atomic i8 = 120;
      i += 10;
      u: atomic u8 = 250;
      u += 10;
      f: atomic float = 1.5;
      f += 0.25;
      f -= 1.0;
      g: atomic f32 = 0.5;
      g += 0.25;
      b: atomic bool = False;
      b = True;
      c: atomic char = 'a';
      c = 'z';
      io::println(Str(n) + " " + Str(i) + " " + Str(u) + " " + Str(f) + " "
          + Str(g) + " " + Str(b) + " " + Str(c));
      i -= 5;
      u -= 10;
      io::println(Str(i) + " " + Str(u));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "12 -126 4 0.75 0.75 True z\n125 250\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// `exchange` returns the value found; `compareExchange(expected, desired)`
// stores and returns True only when the cell holds `expected`.  On an int,
// a float, a bool and a char.  Cells are immortal: no heap check.
TEST(Concurrency, AtomicExchangeAndCompareExchange) {
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      n: atomic int = 5;
      let old = n.exchange(100);
      e = 100;
      let ok = n.compareExchange(e, 7);
      let no = n.compareExchange(e, 8);
      io::println(Str(old) + " " + Str(ok) + " " + Str(no) + " " + Str(n));
      f: atomic float = 2.0;
      let fo = f.exchange(0.5);
      fe = 0.5;
      let fok = f.compareExchange(fe, 4.0);
      io::println(Str(fo) + " " + Str(f) + " " + Str(fok));
      b: atomic bool = False;
      let was = b.exchange(True);
      io::println(Str(was) + " " + Str(b));
      c: atomic char = 'a';
      ce = 'a';
      let cok = c.compareExchange(ce, 'b');
      let cno = c.compareExchange(ce, 'c');
      let wc = c.exchange('q');
      io::println(Str(c) + " " + Str(cok) + " " + Str(cno) + " " + Str(wc));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "5 True False 7\n2 4 True\nFalse True\nq True False b\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// A cell is the storage it names: `m = move n` carries that storage over,
// so `m` goes on from the 5 the cell held and `n` is ended; a `view`
// reaches a field's cell where it stands; `k = fresh(3)` takes the new cell
// a call returns; and a declaration typed with the number (`x: int = n`)
// takes the value, which goes on alone.  Cells are immortal: no heap check.
TEST(Concurrency, ACellMovesAndItsNumberIsTakenByType) {
  auto r = compileAndRun(R"(import ::io;
    class Stats { served: atomic int; }
    fn fresh(v: int) -> atomic int { return v; }
    fn bump(c: view atomic int, by: int) { c += by; }
    fn main() -> int {
      n: atomic int = 5;
      x: int = n;
      m = move n;
      m += 1;
      st = Stats(0);
      bump(st.served, 2);
      k = fresh(3);
      k += 1;
      x += 10;
      io::println(Str(m) + " " + Str(st.served) + " " + Str(k) + " " + Str(x));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6 2 4 15\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// A cell of an enum whose variants have no fields holds a variant: `=`,
// `exchange` and `compareExchange` (which writes the variant it found into
// `expected`), a `match`, a snapshot by type, a borrow by `view`, a move and
// a new cell from a call.  The enum's `view fn` reads the cell's variant on
// every receiver: a variable, a field (through a method's `view` result and
// of an object a call returns, whose number cell exchanges there too), a
// struct's field and its clone's, an element of an array of cells, a
// tuple's element and an optional's cell.  A container holds such cells, and
// a frozen object's cell and an array of cells are stored to from the
// threads of a `parallel for`.  (The `Str` fields and the containers check
// the heap.)
TEST(Concurrency, AnEnumCellHoldsAVariant) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::collections as cl;
    enum Tag { Idle, Busy, Done }
    impl Tag { view fn num() -> int { match self { Idle { return 1; } Busy { return 2; } Done { return 3; } } } }
    class Job { name: Str; state: atomic Tag; n: atomic int; view fn cell() -> view atomic Tag { return self.state; } }
    struct Slot { s: atomic Tag; }
    fn set(c: view atomic Tag, t: Tag) { c = t; }
    fn fresh() -> atomic Tag { return Tag::Busy; }
    fn mk() -> Job { return Job("m", Tag::Done, 3); }
    fn main() -> int {
      t: atomic Tag = Tag::Idle;
      t = Tag::Busy;
      let old = t.exchange(Tag::Done);
      expected = Tag::Done;
      let won = t.compareExchange(expected, Tag::Idle);
      let lost = t.compareExchange(expected, Tag::Busy);
      io::println(Str(old) + " " + Str(won) + " " + Str(lost) + " " + Str(expected) + " " + Str(t) + " " + Str(t == Tag::Idle));
      match t { Idle { io::print("idle "); } _ { io::print("other "); } }
      set(t, Tag::Done);
      let snap: Tag = t;
      set(t, Tag::Busy);
      io::println(Str(snap) + " " + Str(t.num()));
      j = Job("j", Tag::Idle, 0);
      set(j.cell(), Tag::Busy);
      let sl = Slot(Tag::Done);
      let c2 = sl.clone();
      set(sl.s, Tag::Idle);
      let arr: [atomic Tag; 3] = [Tag::Busy; 3];
      arr[1] = Tag::Done;
      let was = arr[1].exchange(Tag::Idle);
      let ct: (atomic Tag, int) = (Tag::Busy, 1);
      io::println(Str(j.state.num()) + Str(sl.s.num()) + Str(c2.s.num()) + Str(arr[1].num()) + Str(ct.0.num()) + " " + Str(was) + " " + Str(mk().state.num()) + " " + Str(mk().n.exchange(5)));
      m = move t;
      f = fresh();
      o: atomic Tag? = Tag::Busy;
      match o { v: view atomic Tag { set(v, Tag::Done); } None { } }
      match o { v: view atomic Tag { io::println(Str(m) + " " + Str(f) + " " + Str(v.num())); } None { } }
      l = cl::List<atomic Tag>();
      l.push(Tag::Busy);
      set(l.at(0), Tag::Done);
      hm = cl::HashMap<Str, atomic Tag>();
      hm.put("a", Tag::Idle);
      let frozen: atomic Job = Job("s", Tag::Idle, 0);
      phases: [atomic Tag; 4] = [Tag::Idle; 4];
      parallel for i in 0..4000 {
        if i == 42 { frozen.state = Tag::Done; }
        if i % 1000 == 0 { phases[i / 1000] = Tag::Busy; }
      }
      io::println(Str(l.at(0)) + " " + Str(hm.at("a").num()) + " " + Str(frozen.state) + " " + Str(phases[0]) + Str(phases[3]));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "Busy True False Idle Idle True\nidle Done 2\n21312 Done 3 "
            "3\nBusy Busy 3\nDone 1 Done BusyBusy\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("AnEnumCellHoldsAVariant");
}

// A struct, a variant, a tuple and an optional each hold a cell: the cell is
// the place's own, bumped where it stands, and the clone of the value holding
// it (an enum's too) gets a new cell with what the old one holds now, so the
// two part ways.
// The struct moves with its cells; an absent optional cell clones to None.
// (The struct's `name` is a `Str`, so the heap is checked.)
TEST(Concurrency, ValuesHoldCellsAndCloneToNewOnes) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    struct Stats { served: atomic int; name: Str; }
    enum Work { Idle, Running(left: atomic int) }
    fn bump(c: view atomic int, by: int) { c += by; }
    fn slot(s: view atomic int?) -> int {
      match s { v: view atomic int { return v; } None { return -1; } }
    }
    fn main() -> int {
      s = Stats(2, "a");
      let c = s.clone();
      bump(s.served, 3);
      t: (atomic int, int) = (7, 3);
      bump(t.0, 1);
      let u = t.clone();
      bump(t.0, 10);
      w: Work = Work::Running(1);
      match w { r: view Running { bump(r.left, 4); } Idle { } }
      let x = w.clone();
      match w { r: view Running { bump(r.left, 20); } Idle { } }
      k: atomic int? = 6;
      let j = k.clone();
      match k { v: view atomic int { bump(v, 1); } None { } }
      e: atomic int? = None;
      let f = e.clone();
      let moved = move s;
      io::println(Str(moved.served) + " " + Str(c.served) + " " + moved.name);
      io::println(Str(t.0) + " " + Str(u.0) + " " + Str(t.1));
      match w { r: view Running { io::print(Str(r.left)); } Idle { } }
      match x { r: view Running { io::println(" " + Str(r.left)); } Idle { } }
      io::println(Str(slot(k)) + " " + Str(slot(j)) + " " + Str(slot(f)));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "5 2 a\n18 8 3\n25 5\n7 6 -1\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("ValuesHoldCellsAndCloneToNewOnes");
}

// A container holds cells: its slots are the cells themselves, moved in and
// borrowed where they stand, and `get`, which clones, hands out a new cell
// of its own.  (The buffer's `_set<T>` takes the cell the `move` hands over,
// as the buffer's own type says its slots hold: base inferred the number
// there and stored one where a reference was, crashing on destroy.)
TEST(Concurrency, ContainersHoldCells) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::collections as cl;
    import ::memory as mem;
    import ::io;
    fn bump(c: view atomic int, by: int) { c += by; }
    fn main() -> int {
      b: mem::Buffer<atomic int> = mem::Buffer<atomic int>();
      match b.grow(2) { _ { } }
      match b.set(0, 7) { _ { } }
      bump(b.at(0), 1);
      xs: cl::List<atomic int> = cl::List<atomic int>();
      xs.push(1);
      xs.push(2);
      bump(xs.at(1), 3);
      m: cl::HashMap<Str, atomic int> = cl::HashMap<Str, atomic int>();
      m.put("a", 10);
      let got = m.get("a");
      bump(got, 5);
      io::println(Str(b.at(0)) + " " + Str(xs.at(0)) + " " + Str(xs.at(1)));
      io::println(Str(m.at("a")) + " " + Str(got) + " " + Str(m.len()));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "8 1 5\n10 15 1\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("ContainersHoldCells");
}

// A `view` borrows a cell where it stands, so a function writes and reads
// the caller's own; a value returned into an `atomic` result is a new cell.
// The handle that copies is the frozen object's, not a cell's: an `atomic`
// field of one changes from two tasks at once and from a parallel body.
// Cells and the frozen object are immortal: no heap check.
TEST(Concurrency, AViewBorrowsACellAndAFrozenObjectsFieldChanges) {
  auto r = compileAndRun(R"(import ::io;
    class Stats { name: Str; served: atomic int; }
    fn bump(c: view atomic int, by: int) { c += by; }
    fn read(c: view atomic int) -> int { return c; }
    fn fresh(v: int) -> atomic int { return v; }
    async fn hit(st: atomic Stats, n: int) -> int {
      for i in 0..n { st.served += 1; }
      return n;
    }
    fn main() -> int {
      a: atomic int = 1;
      a += 100;
      bump(a, 5);
      io::println(Str(a) + " " + Str(read(a)));
      k = fresh(3);
      k += 1;
      io::println(Str(k) + " " + Str(a));
      let st: atomic Stats = Stats("s", 0);
      let t1 = hit(st, 500);
      let t2 = hit(st, 500);
      let n = await t1 + await t2;
      st.served += 1;
      bump(st.served, -2);
      io::println(st.name + " " + Str(st.served) + " " + Str(n));
      parallel for i in 0..1000 { if i % 10 == 0 { st.served += 1; } }
      io::println(Str(st.served));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "106 106\n4 106\ns 999 1000\n1099\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// -- mutex

// A unique value flowing into a `mutex` slot becomes a cell; its contents
// are reached only in a `lock` block, `inout` to change them and `view` to
// read them.  The handle copies into two tasks, which bump the counts under
// the lock, so every increment lands.  The cell is immortal: no heap check.
TEST(Concurrency, MutexCellIsReachedInLockBlocks) {
  auto r = compileAndRun(R"(import ::io;
    class Counts { hits: [int; 4]; total: int; }
    async fn record(counts: mutex Counts, id: int, n: int) -> int {
      for i in 0..n {
        lock counts as c: inout {
          c.hits[(id + i) % 4] += 1;
          c.total += 1;
        }
      }
      return id;
    }
    fn main() -> int {
      let counts: mutex Counts = Counts([0; 4], 0);
      lock counts as c: inout { c.total = 10; c.hits[1] = 2; }
      lock counts as v: view {
        io::println(Str(v.total) + " " + Str(v.hits[1]));
      }
      let a = record(counts, 1, 300);
      let b = record(counts, 2, 300);
      let ids = await a + await b;
      sum = 0;
      lock counts as v: view {
        for i in 0..4 { sum += v.hits[i]; }
        io::println(Str(v.total) + " " + Str(sum) + " " + Str(ids));
      }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "10 2\n610 602 3\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// A mutex holds an object: a struct is locked in a `mem::Box`, its value
// changed through the box's `get()` in an `inout` block.  The cell is
// immortal: no heap check.
TEST(Concurrency, AStructIsLockedInABox) {
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    struct P { x: int; s: Str; }
    async fn bump(c: mutex mem::Box<P>, n: int) -> int {
      for i in 0..n {
        lock c as b: inout { b.get().x += 1; }
      }
      return n;
    }
    fn main() -> int {
      let c: mutex mem::Box<P> = mem::Box<P>(P(0, "p"));
      let a = bump(c, 300);
      let b = bump(c, 300);
      let n = await a + await b;
      lock c as v: view {
        io::println(v.value().s + " " + Str(v.value().x) + " " + Str(n));
      }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "p 600 600\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// -- atomic

// A unique object flowing into an `atomic` slot is frozen with
// everything it holds (here a Str, an object and an array); the handle
// copies into three tasks, which read the graph with no count, and main
// reads it after them.  The frozen object is immortal: no heap check.
TEST(Concurrency, AtomicSharedObjectIsReadByTasks) {
  auto r = compileAndRun(R"(import ::io;
    class Limits { lo: int; hi: int; }
    class Config { name: Str; limits: Limits; weights: [float; 4]; }
    async fn score(cfg: atomic Config, x: int) -> int {
      if x < cfg.limits.lo or x > cfg.limits.hi { return 0; }
      return x * cfg.name.len() + int(cfg.weights[x % 4]);
    }
    fn main() -> int {
      let cfg: atomic Config =
          Config("demo", Limits(0, 100), [1.0, 2.0, 3.0, 4.0]);
      let a = score(cfg, 7);
      let b = score(cfg, 8);
      let c = score(cfg, 500);
      io::println(Str(await a) + " " + Str(await b) + " " + Str(await c));
      io::println(cfg.name + " " + Str(cfg.limits.lo) + ".."
          + Str(cfg.limits.hi));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "32 33 0\ndemo 0..100\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// A unique object stored in an `atomic` field is frozen at the
// store, with what it holds, and one stored in a `mutex` field becomes
// a cell there: in `__init__` and in a later assignment through a `mutable`
// reference, as in a variable or a parameter.  Tasks read the frozen field
// and lock the cell; a `lock` block takes the field itself (`lock
// self.account`, `lock b.account`).  The field stores once kept the object
// as it was: a frozen field's object was counted from every thread and
// freed with its holder, and a `mutex` field held no cell.  The heap is
// tracked (no task allocates): the three frozen items and the cell (its
// mutex block and the account) are what stays live.
TEST(Concurrency, AFieldStoreFreezesOrMakesACell) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Item { v: int; child: Item?; }
    class Account { balance: int; }
    class Bank {
      catalog: atomic Item;
      account: mutex Account;
      view fn deposit(n: int) -> int {
        total = 0;
        lock self.account as a: inout { a.balance += n; total = a.balance; }
        return total;
      }
    }
    impl Bank {
      fn __init__() {
        self.catalog = Item(1, Item(2, None));
        self.account = Account(10);
      }
    }
    async fn read(c: atomic Item) -> int {
      match c.child {
        ch: view Item { return c.v + ch.v; }
        None { return c.v; }
      }
    }
    async fn work(acct: mutex Account, n: int) -> int {
      for i in 0..n { lock acct as a: inout { a.balance += 1; } }
      return n;
    }
    fn main() -> int {
      let b = Bank();
      let r0 = read(b.catalog);
      let r1 = read(b.catalog);
      let w0 = work(b.account, 500);
      let w1 = work(b.account, 500);
      let k = await r0 + await r1 + await w0 + await w1;
      b.catalog = Item(4, None);
      total = b.deposit(5);
      lock b.account as v: view { total += v.balance; }
      io::println(Str(k) + " " + Str(total) + " " + Str(b.catalog.v));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1006 2030 4\n");
  EXPECT_EQ(r.ExitCode, 0);
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A buffer is a struct, a value, and takes no qualifier; boxed, the box is
// frozen with the buffer and its elements, and a parallel body reads it
// through the box's `value()`: the prototype's way to data larger than a
// fixed-size array.  The body calls, so it is heavy and forks at 1000
// iterations.  The frozen box is immortal: no heap check.
TEST(Concurrency, AtomicSharedBoxedBufferIsReadInAParallelFor) {
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    fn main() -> int {
      buf = mem::Buffer<float>();
      let grown = buf.grow(unsigned(1000));
      for i in 0..1000 { let e = buf.set(unsigned(i), float(i)); }
      let xs: atomic mem::Box<mem::Buffer<float>> = mem::Box(move buf);
      s = 0.0;
      parallel for i in 0..1000 { s += xs.value().at(unsigned(i)); }
      io::println(Str(s) + " " + Str(xs.value().len()) + " "
          + Str(xs.value().at(unsigned(999))));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "499500 1000 999\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// -- move

// A moved object is released exactly once, where it went: a `weak` local of
// its name (a `shared` string the Job alone holds: a `weak` reference names
// a `shared` object) reads None once the callee has released the argument,
// and the caller's ended variable releases nothing.  A partial move `move
// h.job` takes the field out and ends the holder, whose teardown leaves the
// field alone; the object goes when its new owner does.  A struct value
// moves into a parameter and a unique field moves out of one.  Zero live
// blocks says nothing was released twice or never.
TEST(Concurrency, MovesReleaseTheObjectOnce) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Job { name: shared Str; }
    class Holder { job: Job; tag: Str; }
    struct Pair { left: Job; n: int; }
    fn show(w: view Str?) -> Str {
      match w { s: view Str { return s.clone(); } None { return "gone"; } }
    }
    fn keep(j: Job) -> int { return j.name.len(); }
    fn take(p: Pair) -> int { return p.left.name.len() + p.n; }
    fn main() -> int {
      let a = Job("abc");
      wa: weak = a.name;
      let n = keep(move a);
      io::println(Str(n) + " " + show(wa));
      let h = Holder(Job("inner"), "t");
      wj: weak = h.job.name;
      if True {
        let inner = move h.job;
        io::println(inner.name + " " + show(wj));
      }
      io::println(show(wj));
      let p = Pair(Job("left"), 1);
      io::println(Str(take(move p)));
      let r = Pair(Job("xy"), 2);
      wr: weak = r.left.name;
      let l = move r.left;
      io::println(l.name + " " + show(wr));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3 gone\ninner inner\ngone\n5\nxy xy\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("MovesReleaseTheObjectOnce");
}

// -- Qualifiers

// A `shared` reference aliases on its thread: a change through one name
// shows through the other, and the two compare equal.  A `const` object
// is read through a `view` local, a `view` parameter and a `view fn`, and
// converts into `shared`.
TEST(Concurrency, QualifiersAtRunTime) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node {
      id: int;
      name: Str;
      view fn label() -> Str { return self.name + Str(self.id); }
    }
    fn describe(n: view Node) -> Str { return n.name + " #" + Str(n.id); }
    fn main() -> int {
      let s: shared mutable Node = Node(2, "s");
      let t = s;
      t.id = 22;
      s.name = "ss";
      io::println(describe(s) + " " + describe(t) + " " + Str(s == t));
      let a = Node(1, "a");
      let c: Node = move a;
      v: view Node = c;
      io::println(describe(c) + " " + v.label() + " " + c.label());
      let d: shared Node = move c;
      io::println(describe(d));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "ss #22 ss #22 True\na #1 a1 a1\na #1\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("QualifiersAtRunTime");
}

// A buffer of the enclosing function is written at the loop's variable and
// read beside the write in one statement, on every thread: the reads are
// loads and the write a call, and nothing counts the buffer's object, whose
// count is plain (a snapshot of the struct would race on it).
TEST(Concurrency, ParallelForWritesABufferOfTheEnclosingFunction) {
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    fn main() -> int {
      let n = 200000;
      xs = mem::Buffer<float>();
      ys = mem::Buffer<float>();
      let gx = xs.grow(unsigned(n));
      let gy = ys.grow(unsigned(n));
      for i in 0..n { let e = xs.set(unsigned(i), float(i % 10)); }
      for r in 0..4 {
        parallel for i in 0..n {
          let u = unsigned(i);
          let e = ys.set(unsigned(i), 2.0 * xs.at(u) + ys.at(u) + float(ys.len() - unsigned(n)));
        }
      }
      s = 0.0;
      parallel for i in 0..n { s += ys.at(unsigned(i)); }
      io::println(Str(int(s)) + " " + Str(ys.at(unsigned(n - 1))));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  // Each pass adds 2 * xs[i]: 8 * sum(i % 10) = 8 * 4.5 * n.
  EXPECT_EQ(r.StdOut, "7200000 72\n");
}

// -- Counted cells, arrays of cells and compareExchange's write-back (#368)

// A cell has one owner, which frees it: the one the `move`s carry over to
// the field of a class, and the frozen object's and the `mutex` cell's own
// last handle.
TEST(Concurrency, CellsAndFrozenValuesAreFreedByTheirOwner) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Item { v: int; child: Item?; name: Str; }
    class Count { n: atomic int; }
    fn bump(c: view atomic int) { c += 1; }
    fn same(c: atomic int) -> atomic int { return move c; }
    async fn read(c: atomic Item) -> int { return c.v; }
    async fn add(l: mutex Item, n: int) -> int {
      for i in 0..n { lock l as a: inout { a.v += 1; } }
      return n;
    }
    fn main() -> int {
      a: atomic int = 1;
      bump(a);
      h = same(move a);
      h += 1;
      let c = Count(move h);
      c.n += 1;
      let f: atomic Item = Item(1, Item(2, None, "in"), "out");
      let t = read(f);
      let u = read(f);
      l: mutex Item = Item(10, None, "cell");
      let w = add(l, 100);
      n = await t + await u + await w;
      lock l as v: view { n += v.v; }
      io::println(Str(c.n) + " " + Str(n));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "4 212\n");
  EXPECT_EQ(r.ExitCode, 0);
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A cell reaches every thread inside a frozen object, whose handle copies:
// three tasks bump the one cell, every increment lands, and the object is
// freed by its last handle.
TEST(Concurrency, ACellInAFrozenObjectIsCountedExactly) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Count { n: atomic int; }
    async fn work(c: atomic Count, n: int) -> int {
      for i in 0..n { c.n += 1; }
      return n;
    }
    fn main() -> int {
      let c: atomic Count = Count(0);
      let a = work(c, 2000);
      let b = work(c, 2000);
      let d = work(c, 2000);
      let t = await a + await b + await d;
      io::println(Str(c.n) + " " + Str(t));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6000 6000\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

TEST(Concurrency, CompareExchangeWritesTheValueFound) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class B { e: int; }
    fn main() -> int {
      n: atomic int = 5;
      e = 4;
      let no = n.compareExchange(e, 9);
      let ok = n.compareExchange(e, 9);
      f: atomic f32 = 1.5;
      fe: f32 = 2.5;
      let fno = f.compareExchange(fe, 0.5);
      c: atomic char = 'x';
      ce = 'y';
      let cno = c.compareExchange(ce, 'z');
      t: atomic bool = True;
      be = False;
      let bno = t.compareExchange(be, False);
      m: B = B(0);
      let fieldNo = n.compareExchange(m.e, 1);
      io::println(Str(no) + " " + Str(e) + " " + Str(ok) + " " + Str(n) + " "
          + Str(fno) + " " + Str(fe) + " " + Str(cno) + " " + Str(ce) + " "
          + Str(bno) + " " + Str(be) + " " + Str(fieldNo) + " " + Str(m.e));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "False 5 True 9 False 1.5 False x False True False 9\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

TEST(Concurrency, AnArrayOfCellsWorksFromEveryThread) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Hits { a: [atomic int; 3]; }
    impl Hits { fn __init__() { self.a = [0; 3]; } }
    fn total(a: view [atomic int; 3]) -> int { return a[0] + a[1] + a[2]; }
    fn main() -> int {
      a: [atomic int; 3] = [1, 2, 3];
      parallel for i in 0..3000 { a[i % 3] += 1; }
      a[0] -= 1;
      let was = a[1].exchange(7);
      e = 7;
      let ok = a[1].compareExchange(e, 8);
      let h = Hits();
      h.a[2] += 5;
      f: [atomic float; 2] = [0.5; 2];
      f[1] += 1.0;
      b: [atomic bool; 2] = [False; 2];
      b[1] = True;
      x: float = f[1];
      y: bool = b[1];
      io::println(Str(was) + " " + Str(ok) + " " + Str(total(a)) + " "
          + Str(total(h.a)) + " " + Str(x) + " " + Str(y) + " " + Str(a.len()));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1002 True 2011 5 1.5 True 3\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// Each element of an `[atomic T; n]` is a cell of its own, as a struct's
// field is: written, exchanged and lent where it stands (to a `view atomic
// int`, a generic `view atomic T`, and as a slice `view [atomic int]`), in
// a variable, a class's field, a struct's, a nested array and an array
// moved out of cells (`[move c, move d]`).  A clone's cells are new ones,
// `[0; 4]` makes four, an `inout` array is assigned whole, and the threads
// of a `parallel for` write the cells of a variable and of a frozen
// object's field.
TEST(Concurrency, AnArrayOfCellsHoldsACellForEachElement) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn bump(c: view atomic int) { c += 1; }
    fn total(a: view [atomic int; 3]) -> int { return a[0] + a[1] + a[2]; }
    fn sum(a: view [atomic int]) -> int {
      s = 0;
      for i in 0..a.len() { s += a[i]; }
      return s;
    }
    fn first<T>(c: view [atomic T; 2]) -> T { return c[0]; }
    fn bumpT<T>(c: view atomic T, v: T) { c += v; }
    fn reset(a: inout [atomic int; 2]) { a[0] += 1; a = [50, 60]; }
    class Hits { h: [atomic int; 2]; }
    struct G { cells: [atomic int; 2]; k: int; }
    class Shared { hits: [atomic int; 4]; }
    fn main() -> int {
      let a: [atomic int; 3] = [1, 2, 3];
      bump(a[1]);
      a[2] += 10;
      a[0] = 5;
      let old = a[1].exchange(7);
      e = 7;
      let ok = a[1].compareExchange(e, 8);
      io::println(Str(total(a)) + " " + Str(sum(a)) + " " + Str(old) + " " + Str(ok) + " " + Str(a[1]));
      let z: [atomic int; 4] = [0; 4];
      z[0] += 1;
      let h = Hits([3, 4]);
      h.h[1] += 1;
      bump(h.h[0]);
      g = G([1, 1], 2);
      g.cells[0] += g.k;
      let f: [atomic float; 2] = [0.5; 2];
      f[1] += 1.0;
      let b: [atomic bool; 2] = [False; 2];
      let was = b[0].exchange(True);
      io::println(Str(z[0]) + Str(z[1]) + " " + Str(h.h[0] + h.h[1]) + " " + Str(g.cells[0]) + " "
          + Str(f[0] + f[1]) + " " + Str(was) + " " + Str(b[0]));
      let c2 = a.clone();
      a[0] = 100;
      let n: [[atomic int; 2]; 2] = [[1, 2], [3, 4]];
      n[1][0] += 5;
      bump(n[0][1]);
      r: [atomic int; 2] = [1, 2];
      reset(r);
      io::println(Str(c2[0]) + " " + Str(a[0]) + " " + Str(n[1][0] + n[0][1]) + " " + Str(r[0] + r[1]));
      c: atomic int = 4;
      d: atomic int = 5;
      arr = [move c, move d];
      arr[0] += 1;
      bumpT(arr[1], 10);
      let moved = move arr;
      let p: [atomic int; 8] = [0; 8];
      parallel for i in 0..8 { p[i] += i; }
      let s: atomic Shared = Shared([0; 4]);
      parallel for t in 0..4 {
        for j in 0..25 { s.hits[(t + j) % 4] += 1; }
      }
      io::println(Str(first(moved)) + " " + Str(moved[1]) + " " + Str(sum(p)) + " "
          + Str(s.hits[0] + s.hits[1] + s.hits[2] + s.hits[3]) + " " + Str(moved.len()));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "26 26 3 True 8\n10 9 3 2 False True\n5 100 11 110\n"
                      "5 15 28 100 2\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// Numbers make the cells of an array of cells: an `[int; 3]` given to an
// `[atomic int; 3]` parameter, by value or `view`, directly, through a
// function value and through a class's field of one, leaves the numbers as
// they were; `[v; 3]` makes three cells of one evaluation, a literal of a
// moved cell and a number holds the cell and a new one, and an optional
// array of cells, written or a template's `T?`, holds its own.
TEST(Concurrency, NumbersMakeTheCellsOfAnArrayOfCells) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class O { cb: ([atomic int; 3]) -> int; }
    class Opt<T> { v: T?; }
    fn total(a: [atomic int; 3]) -> int {
      a[1] = 100;
      return a[0] + a[1] + a[2];
    }
    fn look(a: view [atomic int; 3]) -> int { return a[0] + a[2]; }
    fn apply(f: ([atomic int; 3]) -> int) -> int {
      xs: [int; 3] = [1, 2, 3];
      let n = f(xs);
      return n + xs[1];
    }
    fn mk(v: int) -> [atomic int; 2] { return [v; 2]; }
    fn main() -> int {
      xs: [int; 3] = [4, 5, 6];
      io::println(Str(total(xs)) + " " + Str(look(xs)) + " " + Str(xs[1]));
      let f = fn(a: [atomic int; 3]) -> int => a[0] + a[2];
      o = O(total);
      ys: [int; 3] = [1, 2, 3];
      io::println(Str(f([1, 2, 3])) + " " + Str(f(xs)) + " " + Str(apply(total)) + " "
          + Str(o.cb(ys)) + " " + Str(ys[1]) + " " + Str(o.cb([0, 0, 0])));
      v = 7;
      let rep: [atomic int; 3] = [v; 3];
      rep[0] += 1;
      c: atomic int = 9;
      let mixed = [move c, 5];
      mixed[1] += 1;
      let two = mk(4);
      two[0] = 1;
      io::println(Str(rep[0]) + " " + Str(rep[1]) + " " + Str(mixed[0]) + " " + Str(mixed[1]) + " "
          + Str(two[0] + two[1]));
      let maybe: [atomic u8; 2]? = [1, 2];
      match maybe { m: view [atomic u8; 2] { m[1] += 3; } None { } }
      let held = Opt<[atomic u8; 2]>([5, 6]);
      match held.v { m: view [atomic u8; 2] { io::println(Str(m[0] + m[1])); } None { } }
      match maybe { m: view [atomic u8; 2] { io::println(Str(m[1])); } None { } }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "110 10 5\n4 10 106 104 2 100\n8 7 9 6 5\n11\n5\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// An array of handles holds a handle in each element: a `[mutex Node; 2]`
// locked by element, from the threads of a `parallel for` too, an element
// given a new mutex, a `[atomic Node; 2]` whose frozen objects' cells the
// threads write, and an array shared whole in an `atomic mem::Box`.
TEST(Concurrency, AnArrayOfHandlesIsUsedFromEveryThread) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    class Node { v: int; n: atomic int; }
    fn peek(b: view mem::Box<[int; 4]>) -> int { return b.value()[2]; }
    fn main() -> int {
      ms: [mutex Node; 2] = [Node(1, 0), Node(2, 0)];
      lock ms[0] as m: inout { m.v += 10; }
      ms[1] = Node(5, 0);
      parallel for i in 0..4 {
        lock ms[i % 2] as m: inout { m.v += 1; }
      }
      a = 0;
      lock ms[0] as m: view { a = m.v; }
      lock ms[1] as m: view { a = a * 100 + m.v; }
      fs: [atomic Node; 2] = [Node(1, 0), Node(2, 0)];
      fs[0].n += 1;
      fs[1] = Node(9, 0);
      parallel for i in 0..10 {
        if i % 5 == 0 { fs[1].n += 2; }
      }
      let b: atomic mem::Box<[int; 4]> = mem::Box<[int; 4]>([1, 2, 3, 4]);
      io::println(Str(a) + " " + Str(fs[0].v + fs[0].n) + " " + Str(fs[1].v) + " " + Str(fs[1].n) + " " + Str(peek(b)));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1307 2 9 4 3\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

TEST(Concurrency, AHoldOfAPartOfAFrozenValueKeepsItAlive) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class K { v: int; }
    class C { name: Str; opt: K?; }
    class H { cfg: atomic C; }
    fn mk() -> atomic C { return C("a" + Str(1), K(4)); }
    fn look(n: view Str, h: shared mutable H) -> int {
      h.cfg = C("r", None);
      return n.len();
    }
    fn main() -> int {
      io::println(mk().name);
      let h: shared mutable H = H(C("o" + Str(2), None));
      io::println(Str(look(h.cfg.name, h)));
      r: atomic C = C("s", K(1));
      // The arm holds the reference the read copied, so the cell is set
      // again while the arm still has what it held.
      match r.opt {
        k: view K { r = C("t", None); io::println(Str(k.v)); }
        None { }
      }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "a1\n2\n1\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

TEST(Concurrency, ALockBlockHoldsItsCell) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class K { v: int; }
    class C { l: mutex K; }
    fn mk() -> mutex K { return K(7); }
    fn main() -> int {
      c: mutex K = K(1);
      lock c as v: inout {
        c = K(2);
        v.v = 5;
        io::println(Str(v.v));
      }
      lock mk() as v: view { io::println(Str(v.v)); }
      lock C(K(1)).l as v: view { io::println(Str(v.v)); }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "5\n7\n1\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

TEST(Concurrency, AnOperationHoldsItsCellWhileLaterOperandsRun) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class C { n: atomic int; a: [atomic int; 2]; }
    impl C { fn __init__(v: int) { self.n = v; self.a = [v, v]; } }
    fn rep(o: inout C) -> int { o = C(2); return 0; }
    fn mk() -> [atomic int; 3] { return [7, 8, 9]; }
    fn main() -> int {
      o: C = C(1);
      let x = o.n.exchange(rep(o));
      p: C = C(3);
      let y: int = p.a[rep(p)];
      q: C = C(5);
      q.a[0] = rep(q);
      io::println(Str(x) + " " + Str(y) + " " + Str(mk()[1]));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 3 8\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A cell moves, and a tuple holding one moves with it; a lambda borrows a
// cell by `view`, as a function does.
TEST(Concurrency, ACellMovesAndSoDoesATupleHoldingOne) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn fresh(v: int) -> atomic int { return v; }
    fn take(t: (atomic int, int)) -> int { return t.1; }
    fn bump(c: view atomic int) { c += 1; }
    fn main() -> int {
      t = (fresh(1), 2);
      let k = take(move t);
      a: atomic int = 1;
      b: atomic int = move a;
      b += 1;
      f = fn(x: view atomic int) { x += 1; };
      n: atomic int = 1;
      f(n);
      bump(n);
      io::println(Str(k) + " " + Str(b) + " " + Str(n));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2 2 3\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A fixed array holds values with cells: a struct with a cell field and a
// tuple with a cell or an array of cells, each element's cells its own, the
// array moved, lent, cloned (new cells), returned and nested, an element
// replaced, assigned and repeated (a new cell for each).  With and without
// the passes the driver runs.
TEST(Concurrency, AnArrayHoldsValuesWithCells) {
  const std::string source = R"(import ::io;
    import ::memory as mem;
    struct Counter { hits: atomic int; name: Str; }
    struct W { c: [atomic int; 2]; k: int; }
    fn total(cs: view [Counter; 2]) -> int { return cs[0].hits + cs[1].hits; }
    fn bumpAll(cs: inout [Counter; 2]) { for i in 0..2 { cs[i].hits += 100; } }
    fn make(n: int) -> [Counter; 2] {
      return [Counter(n, "m0"), Counter(n + 1, "m1")];
    }
    fn main() -> int {
      cs = make(1);
      io::println(total(cs));
      bumpAll(cs);
      io::println(total(cs));
      ds = move cs;
      io::println(Str(ds[1].hits) + ds[1].name);
      es = ds.clone();
      es[0].hits += 1;
      io::println(Str(ds[0].hits) + " " + Str(es[0].hits));
      old = mem::replace(es[1], Counter(50, "new"));
      io::println(Str(old.hits) + old.name + " " + Str(es[1].hits) + es[1].name);
      es[0] = Counter(9, "nine");
      io::println(Str(es[0].hits) + es[0].name);
      grid: [[(atomic int, Str); 2]; 2] = [[(1, "a"), (2, "b")], [(3, "c"), (4, "d")]];
      grid[1][0].0 += 30;
      io::println(Str(grid[1][0].0) + grid[1][1].1);
      reps = [Counter(3, "r"); 3];
      reps[2].hits += 1;
      io::println(Str(reps[0].hits) + " " + Str(reps[2].hits));
      ws: [([atomic int; 2], int); 2] = [([1, 2], 3), ([4, 5], 6)];
      ws[1].0[1] += 10;
      io::println(Str(ws[1].0[1]) + " " + Str(ws[0].1));
      vs = [W([1, 2], 3), W([4, 5], 6)];
      vs[1].c[1] += 10;
      io::println(Str(vs[1].c[1]) + " " + Str(vs[0].k));
      return 0;
    }
  )";
  for (bool passes : {false, true}) {
    LeakGuard g;
    paykan::pir::Statistics stats;
    auto r =
        passes ? compilePassesAndRun(source, stats) : compileAndRun(source);
    ASSERT_TRUE(r.CompileOk) << r.StdErr;
    EXPECT_EQ(r.StdOut, "3\n203\n102m1\n101 102\n102m1 50new\n9nine\n33d\n"
                        "3 4\n15 3\n15 3\n")
        << passes;
    EXPECT_EQ(liveBlocksAfterRun(), 0) << passes;
  }
}

// A generic call infers its T from a cell an array's element holds, lent
// where it stands (`put(ts[1].0, 30)` writes the array's own cell), and a
// tuple literal holds a moved cell, plain or of an array, which a tuple of
// numbers reads instead.
TEST(Concurrency, ACellInAnElementOrATupleLiteralIsTheCellItself) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn put<T>(c: view atomic T, v: T) -> T { return c.exchange(v); }
    fn putAll<T>(c: view [atomic T; 2], v: T) -> T { return c[1].exchange(v); }
    fn take(t: (atomic int, int)) -> int { return t.0 + t.1; }
    struct S { k: atomic int; }
    fn main() -> int {
      ts: [(atomic int, int); 2] = [(1, 2), (3, 4)];
      let a = put(ts[1].0, 30);
      ss = [S(5), S(6)];
      let b = put(ss[0].k, 50);
      ws: [([atomic int; 2], int); 2] = [([1, 2], 3), ([4, 5], 6)];
      let c = putAll(ws[0].0, 20);
      io::println(Str(a) + " " + Str(ts[1].0) + " " + Str(b) + " " +
                  Str(ss[0].k) + " " + Str(c) + " " + Str(ws[0].0[1]));
      n: atomic int = 5;
      t = (move n, 1);
      let was = t.0.exchange(3);
      m: [atomic int; 2] = [1, 2];
      u = (move m, "a");
      u.0[1] += 5;
      v: (int, int) = (t.0, 2);
      io::println(Str(was) + " " + Str(t.0) + " " + Str(u.0[1]) + " " +
                  Str(v.0) + " " + Str(take(move t)));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3 30 5 50 2 20\n5 3 7 3 4\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A `parallel for` body on the pool (a call in it, and 10000 iterations)
// changes the cells of the enclosing function's values where they stand,
// from every thread at once: a struct's in an array, a tuple's, a struct's
// array cell, a tuple's in an array and a buffer's, so every operation
// counts.  A body that writes a plain field at the loop's variable reads its
// element's cell beside it.  With and without the passes the driver runs.
TEST(Concurrency, AParallelForReachesTheCellsOfValues) {
  const std::string source = R"(import ::io;
    import ::error as err;
    import ::memory as mem;
    struct Counter { hits: atomic int; id: int; }
    struct Grid { cells: [atomic int; 4]; scale: int; }
    fn bump(c: view atomic int) { c += 1; }
    fn fill(xs: inout mem::Buffer<atomic int>) -> ! err::Status {
      try xs.grow(3);
      for i in 0..3 { try xs.set(unsigned(i), 0); }
    }
    fn main() -> int {
      cs = [Counter(0, 1), Counter(0, 2), Counter(0, 3), Counter(0, 4)];
      c: atomic int = 0;
      t = (move c, 2);
      g = Grid([0, 0, 0, 0], 3);
      ts: [(atomic int, int); 2] = [(0, 5), (0, 7)];
      xs = mem::Buffer<atomic int>();
      match fill(xs) { void { } e: _ { return 1; } }
      parallel for i in 0..10000 {
        cs[i % 4].hits += cs[i % 4].id;
        bump(cs[0].hits);
        if i % 2 == 0 { t.0 += t.1; }
        g.cells[i % 4] += g.scale;
        ts[i % 2].0 += ts[1 - i % 2].1;
        bump(xs.at(unsigned(i % 3)));
      }
      io::println(Str(cs[0].hits) + " " + Str(cs[1].hits) + " " +
                  Str(cs[2].hits) + " " + Str(cs[3].hits));
      io::println(Str(t.0) + " " + Str(g.cells[0] + g.cells[3]) + " " +
                  Str(ts[0].0) + " " + Str(ts[1].0));
      io::println(Str(xs.at(0)) + " " + Str(xs.at(1)) + " " + Str(xs.at(2)));
      parallel for i in 0..4 {
        cs[i].id = i * 10;
        bump(cs[i].hits);
      }
      io::println(Str(cs[0].id) + " " + Str(cs[3].id) + " " +
                  Str(cs[0].hits) + " " + Str(cs[3].hits));
      gs = [[Counter(0, 0), Counter(0, 0)], [Counter(0, 0), Counter(0, 0)]];
      parallel for i in 0..10000 {
        gs[i % 2][i % 3 % 2].hits += 1;
      }
      io::println(Str(gs[0][0].hits) + " " + Str(gs[0][1].hits) + " " +
                  Str(gs[1][0].hits) + " " + Str(gs[1][1].hits));
      return 0;
    }
  )";
  for (bool passes : {false, true}) {
    LeakGuard g;
    paykan::pir::Statistics stats;
    auto r =
        passes ? compilePassesAndRun(source, stats) : compileAndRun(source);
    ASSERT_TRUE(r.CompileOk) << r.StdErr;
    EXPECT_EQ(r.StdOut, "12500 5000 7500 10000\n10000 15000 35000 25000\n"
                        "3334 3333 3333\n0 30 12501 10001\n"
                        "3334 1666 3333 1667\n")
        << passes;
    EXPECT_EQ(liveBlocksAfterRun(), 0) << passes;
  }
}

TEST(Concurrency, APlainArrayFlowsIntoAnAtomicSlotAsANewCell) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class C { a: [atomic int; 2]; }
    class P { a: [atomic int; 2]; }
    impl P { fn __init__(x: [int; 2]) { self.a = x; } }
    fn take(a: view [atomic int; 3]) -> int { return a[0]; }
    fn mk() -> [atomic int; 3] { io::println("made"); return [7, 8, 9]; }
    fn main() -> int {
      c = C([1, 2]);
      o = P([3, 4]);
      io::println(Str(c.a[0] + take([5, 6, 7]) + o.a[1]));
      io::println(Str(o.a.len()) + " " + Str(mk().len()));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "10\nmade\n2 3\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A plain array passed to an `[atomic T; n]` parameter through a function
// value becomes a new cell, as it does in a direct call (#492): through a
// lambda, a parameter of function type and a field of function type, a
// literal and a variable, whose elements the callee's write to its cell
// leaves as they were.  With and without the passes the driver runs.
TEST(Concurrency, APlainArrayPassedThroughAFunctionValueBecomesANewCell) {
  const std::string source = R"(import ::io;
    class O { cb: ([atomic int; 3]) -> int; }
    fn total(a: [atomic int; 3]) -> int {
      a[1] = 100;
      return a[0] + a[1] + a[2];
    }
    fn apply(f: ([atomic int; 3]) -> int) -> int {
      xs: [int; 3] = [1, 2, 3];
      let n = f(xs);
      return n + xs[1];
    }
    fn main() -> int {
      let f = fn(a: [atomic int; 3]) -> int => a[0] + a[2];
      io::println(Str(f([1, 2, 3])));
      xs: [int; 3] = [4, 5, 6];
      io::println(Str(f(xs)) + " " + Str(xs[0]));
      io::println(Str(apply(total)));
      o = O(total);
      ys: [int; 3] = [1, 2, 3];
      io::println(Str(o.cb(ys)) + " " + Str(ys[1]));
      io::println(Str(o.cb([0, 0, 0])));
      return 0;
    }
  )";
  for (bool passes : {false, true}) {
    LeakGuard g;
    paykan::pir::Statistics stats;
    auto r =
        passes ? compilePassesAndRun(source, stats) : compileAndRun(source);
    ASSERT_TRUE(r.CompileOk) << r.StdErr;
    EXPECT_EQ(r.StdOut, "4\n10 4\n106\n104 2\n100\n") << passes;
    EXPECT_EQ(liveBlocksAfterRun(), 0) << passes;
  }
}

TEST(Concurrency, ACompoundAssignmentOfAnElementIsOneOperation) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn f() -> int { io::println("f"); return 1; }
    fn main() -> int {
      hits: [atomic int; 3] = [0; 3];
      parallel for i in 0..300000 { hits[i % 3] += 1; }
      a: [atomic int; 2] = [1, 2];
      a[f()] += 10;
      u: atomic u8 = 255;
      u += 1;
      e: u8 = u;
      let ok = u.compareExchange(e, 7);
      s: [atomic i8; 1] = [127];
      s[0] += 1;
      x: i8 = s[0];
      io::println(Str(hits[0] + hits[1] + hits[2]) + " " + Str(a[1]) + " "
          + Str(ok) + " " + Str(x));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "f\n300000 12 True -128\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

TEST(Concurrency, AVariableReturnedIntoAFrozenResultMoves) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class C { id: int; }
    fn f() -> atomic C { let c = C(1); return c; }
    fn g(c: C) -> atomic C { return c; }
    fn main() -> int {
      io::println(Str(f().id + g(C(2)).id));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

TEST(Concurrency, CompareExchangeHoldsWhatExpectedIsIn) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class B { e: int; }
    class W { b: B; c: B?; }
    fn rep(w: shared mutable W) -> int {
      w.b = B(7);
      w.c = B(9);
      return 1;
    }
    fn main() -> int {
      n: atomic int = 5;
      w: shared mutable W = W(B(0), None);
      n.compareExchange(w.b.e, rep(w));
      match w.c {
        c: view B { io::println(Str(c.e)); }
        None { }
      }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "9\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A cell borrowed from an object the same call also views, and a cell
// taken out of a field, each leave the heap clean.  (The cell is no longer
// a handle, so taking it `view` while the object goes `inout` is the
// borrow checker's conflict, not a copy: ACellAndItsObjectConflict.)
TEST(Concurrency, ACellReadFromAViewedObjectLeaksNothing) {
  LeakGuard g;
  auto r = compileAndRun(R"(class C { n: atomic int; }
    fn f(c: view atomic int, o: view C) -> int { return 1; }
    fn main() -> int {
      o: C = C(1);
      f(o.n, o);
      p = C(1);
      h: atomic int = move p.n;
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A cell field of a tuple's or an array's element is lent where it is, as a
// variable's is: the callee's writes reach it (#434).
TEST(Concurrency, ACellOfAnElementIsLentWhereItIs) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class G { n: atomic int; }
    class H { cells: [atomic int; 2]; }
    fn bumpS(c: view atomic int) -> int { c += 10; return c; }
    fn take(c: view [atomic int; 2]) -> int { c[0] += 10; return c[0]; }
    fn main() -> int {
      t = (G(1), 3);
      gs: [shared G; 2] = [G(1), G(2)];
      g = G(5);
      let x1 = bumpS(g.n);
      let x2 = bumpS(t.0.n);
      let x3 = bumpS(gs[1].n);
      io::println(Str(g.n) + " " + Str(t.0.n) + " " + Str(gs[1].n));
      u = (H([1, 2]), 3);
      hs: [shared H; 2] = [H([1, 2]), H([3, 4])];
      h = H([5, 6]);
      let y = take(h.cells) + take(u.0.cells) + take(hs[1].cells);
      io::println(Str(h.cells[0]) + " " + Str(u.0.cells[0]) + " " +
                  Str(hs[1].cells[0]) + " " + Str(y));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "15 11 12\n15 11 13 39\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A literal given for a cell is what the cell holds, of its type: an array
// of `u8`, `i16`, `f32` or `bool` elements, or one number, for an optional
// cell too (#434).  A conversion with its source type written reads a
// cell.
TEST(Concurrency, ALiteralForACellIsWhatItHolds) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Bx<T> { v: T; }
    class Opt<T> { v: T?; }
    class Hc { c: [atomic u8; 4]; }
    fn take(c: [atomic u8; 4]) -> int { return int(c[3]) + 1; }
    fn takeS(c: atomic u8) -> int { return int(c); }
    fn fresh() -> [atomic u8; 4] { return [9; 4]; }
    fn main() -> int {
      let h = Hc([1; 4]);
      let n = take([0; 4]) + takeS(5);
      let b = Bx<[atomic u8; 4]>(fresh());
      let d = Bx<[atomic u8; 4]>([2; 4]);
      let e: [atomic i16; 2] = [1, 2];
      let f = Bx<[atomic f32; 2]>([1, 2]);
      let k = Bx<[atomic bool; 2]>([True, False]);
      let s = Bx<atomic u8>(200);
      io::println(Str(n) + " " + Str(h.c[0]) + " " + Str(b.v[1]) + " " +
                  Str(d.v[2]) + " " + Str(e[1]) + " " + Str(f.v[1]) + " " +
                  Str(k.v[0]) + " " + Str(s.v));
      o = Opt<atomic u8>(201);
      q = Opt<[atomic u8; 2]>([1, 2]);
      match o.v { x: view atomic u8 { io::println(Str(x)); } None { } }
      match q.v { y: view [atomic u8; 2] { io::println(Str(y[1])); } None { } }
      c: atomic u8 = 5;
      io::println(Str(int<u8>(c) + 1) + " " + Str<u8>(c));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6 1 9 2 2 2 True 200\n201\n2\n6 5\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

// A swap with a `shared mutable` place through a parameter of the plain
// type is checked where the value arrives (#547): with nothing else
// holding the object it runs (the panics are in tests/Stdlib/panics), and
// one between two `shared mutable` places needs no check.
TEST(Concurrency, ASwapWithASharedPlaceRunsWhenItIsTheOnlyHolder) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    class Node { id: int; }
    fn sw(a: inout Node, b: inout Node) { mem::swap(a, b); }
    fn main() -> int {
      q: shared mutable Node = Node(1);
      n = Node(2);
      mem::swap<Node>(q, n);
      p: shared mutable Node = Node(5);
      m = Node(6);
      sw(p, m);
      r: shared mutable Node = Node(3);
      let t = r;
      s: shared mutable Node = Node(4);
      mem::swap(r, s);
      io::println(Str(q.id) + " " + Str(n.id) + " " + Str(p.id) + " " +
                  Str(m.id) + " " + Str(r.id) + " " + Str(s.id) + " " +
                  Str(t.id));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2 1 6 5 4 3 3\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

TEST(Concurrency, ACompoundAssignmentWhoseIndexTakesAnArgumentCompiles) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn f(n: int) -> int { io::println("f"); return n; }
    fn main() -> int {
      a: [atomic int; 2] = [1, 2];
      a[f(1)] += 1;
      io::println(Str(a[1]));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "f\n3\n");
  EXPECT_EQ(liveBlocksAfterRun(), 0);
}

TEST(Concurrency, NoneIsNotCountedAcrossThreads) {
  auto r = compileAndRun(R"(import ::io;
    async fn reader() -> int {
      match io::open("/dev/null", io::Mode::Read) {
        f: io::File { for j in 0..200000 { let r = f.readln(); } }
        e: _ { }
      }
      return 0;
    }
    async fn run() -> int {
      let a = reader();
      let b = reader();
      let c = reader();
      let d = reader();
      return await a + await b + await c + await d;
    }
    fn main() -> int {
      let t = run();
      await t;
      io::println("done");
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "done\n");
  EXPECT_EQ(r.ExitCode, 0);
}

// A tuple's element and a function type's parameter or result take a cell
// and a frozen object (#522): a tuple holds the cell its copies share,
// reached in a `lock` block, a fresh object in a tuple literal becomes a
// new cell where a slot, a conditional's join or an array literal's holds
// one, and a function value of such a type is called as the function is.
TEST(Concurrency, ATupleOrAFunctionTypeHoldsACell) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::collections as cl;
    class Node { v: int; }
    fn read(n: mutex Node) -> int {
      r = 0;
      lock n as x: view { r = x.v; }
      return r;
    }
    fn bump(n: mutex Node) { lock n as x: inout { x.v = x.v + 1; } }
    fn readA(n: atomic Node) -> int { return n.v; }
    fn mk() -> mutex Node { return Node(5); }
    fn apply(f: (mutex Node) -> int, n: mutex Node) -> int { return f(n); }
    fn first(t: (mutex Node, int)) -> int { return read(t.0) + t.1; }
    fn pair() -> (mutex Node, int) { return (Node(40), 2); }
    fn rd(t: view (mutex Node, int)) -> int {
      r = 0;
      lock t.0 as x: view { r = x.v; }
      return r;
    }
    async fn work(t: (mutex Node, int)) -> int {
      lock t.0 as x: inout { x.v = x.v + t.1; }
      return t.1;
    }
    async fn workA(t: (atomic Node, int)) -> int { return t.0.v + t.1; }
    fn pick(c: bool, a: mutex Node) -> (mutex Node, int) {
      return if c then (Node(7), 1) else (a, 2);
    }
    fn main() -> int {
      let t: (mutex Node, int) = (Node(1), 2);
      let u: (atomic Node, int) = (Node(3), 4);
      let f: (mutex Node) -> int = read;
      let g: () -> mutex Node = mk;
      let h: (atomic Node) -> int = readA;
      a: mutex Node = Node(7);
      let w = (a, 1);
      bump(w.0);
      bump(a);
      lock t.0 as x: inout { x.v = 10; }
      io::println(Str(read(t.0)) + " " + Str(f(t.0)) + " " + Str(read(g())) +
                  " " + Str(h(u.0)) + " " + Str(apply(read, a)) + " " +
                  Str(read(w.0)) + " " + Str(first(t)) + " " +
                  Str(first(pair())) + " " + Str(rd(t)));
      m, n = t;
      bump(m);
      let c = t;
      bump(c.0);
      io::println(Str(read(t.0)) + " " + Str(n));
      let k1 = work(w);
      let k2 = work(w);
      let ka = workA(u);
      io::println(Str(await k1) + Str(await k2) + " " + Str(read(a)) + " " +
                  Str(await ka));
      rows = [(a, 1), (Node(2), 2)];
      lock rows[1].0 as x: inout { x.v = 20; }
      let p = pick(True, a);
      let q = pick(False, a);
      bump(q.0);
      xs = cl::List<(mutex Node, int)>();
      xs.push((Node(8), 1));
      io::println(Str(read(rows[0].0)) + " " + Str(read(rows[1].0)) + " " +
                  Str(read(p.0)) + " " + Str(read(a)) + " " +
                  Str(read(xs.get(0).0)));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "10 10 5 3 9 9 12 42 10\n12 2\n11 11 7\n12 20 7 12 8\n");
  g.expectNoLeaks("ATupleOrAFunctionTypeHoldsACell");
}

// A struct holding a mutex compares and shows only by its own blocks, which
// reach the cell in a `lock` block; an `atomic` part compares and shows as
// its object.
TEST(Concurrency, WhatHoldsACellComparesByItsOwnBlocks) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node {
      v: int;
      view fn toString() -> Str { return "N" + Str(self.v); }
    }
    struct S { m: mutex Node; n: int; }
    impl Equatable for S {
      view fn equals(other: view Self) -> bool { return self.n == other.n; }
    }
    impl Showable for S {
      view fn toString() -> Str {
        r = 0;
        lock self.m as x: view { r = x.v; }
        return "S" + Str(r) + "/" + Str(self.n);
      }
    }
    struct A { a: atomic Node; n: int; }
    fn same<T is Equatable>(a: view T, b: view T) -> bool { return a == b; }
    fn main() -> int {
      m: mutex Node = Node(1);
      s = S(m, 2);
      u = S(Node(5), 2);
      v = S(Node(1), 3);
      lock m as x: inout { x.v = 7; }
      a = A(Node(4), 6);
      t: (atomic Node, int) = (Node(8), 9);
      io::println(Str(s == u) + " " + Str(s != v) + " " + Str(same(s, v)) +
                  " " + Str(s) + " " + Str(u));
      io::println(Str(a == a) + " " + Str(a) + " " + Str(t == t) + " " +
                  Str(t));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True True False S7/2 S5/2\nTrue A(a: N4, n: 6) True "
                      "(N8, 9)\n");
  g.expectNoLeaks("WhatHoldsACellComparesByItsOwnBlocks");
}
