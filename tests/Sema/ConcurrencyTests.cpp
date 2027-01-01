// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: the concurrency prototype's checks (docs/design/concurrency.md;
// src/Sema/SemaConcurrency.cpp and the visitors in Sema.cpp that call it):
// `async fn` and `await`, the send check, `Copyable`, `parallel for`
// bodies, `atomic` places and `mutex` cells.  The programs of
// samples/concurrency are the map; each diagnostic's text is the compiler's.

#include "TestUtils.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>
#include <vector>

using namespace paykan::test;

namespace {

/// Write @p content to @p dir / @p name; its path.
std::string writeModule(const std::filesystem::path &dir,
                        const std::string &name, const std::string &content) {
  std::filesystem::create_directories(dir);
  std::ofstream(dir / name) << content;
  return (dir / name).string();
}

/// Sema over the file @p path, importing from its directory.
SemaResult semaCheckPath(const std::string &path) {
  paykan::parser::ParserDriver drv(testFrontend());
  if (drv.parseFile(path) != 0)
    return {false, "parse error", 1};
  std::ostringstream os;
  paykan::sema::DiagEngine diag(os);
  diag.setSourceInfo(drv.getCurrentFile(), &drv.getSourceLines());
  paykan::sema::Sema sema(drv.getASTContext(), diag,
                          std::filesystem::path(path).parent_path().string(),
                          drv.getFrontendName());
  auto ctx = sema.run(drv.getRoot());
  return {ctx.Ok, os.str(), ctx.ErrorCount};
}

/// Expect @p r to have failed with each of @p diags (`line:col: error: ...`).
void expectErrors(const SemaResult &r,
                  std::initializer_list<const char *> diags) {
  EXPECT_FALSE(r.Ok);
  for (const char *diag : diags)
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
}

/// Expect no diagnostic at any of @p lines (`:N:`): the accepted statements
/// beside the rejected ones.
void expectCleanLines(const SemaResult &r,
                      std::initializer_list<const char *> lines) {
  for (const char *line : lines)
    EXPECT_EQ(r.Diagnostics.find(std::string(".pkn") + line), std::string::npos)
        << line << "\n"
        << r.Diagnostics;
}

/// The warnings in @p r.
size_t countWarnings(const SemaResult &r) {
  size_t n = 0;
  for (size_t at = r.Diagnostics.find("warning: "); at != std::string::npos;
       at = r.Diagnostics.find("warning: ", at + 1))
    ++n;
  return n;
}

} // namespace

// -- `async fn` and `await`

// A call of an `async fn` is a `future T` of its result, and `await` of the
// future is the `T`: a number, bool, char, a reference or nothing.  The
// future may be awaited where it is called or later, in an `async fn` or
// not: the design keeps `await` to async code, which the prototype does not
// check (the samples' `fn main` awaits), so `sync` is clean here.
TEST(Concurrency, AsyncFnCallsAreTasks) {
  auto r = semaCheck(R"(class Job { name: Str; }
async fn fib(n: int) -> int {
  if n < 2 { return n; }
  let a = fib(n - 1);
  let b = fib(n - 2);
  return (await a) + (await b);
}
async fn nothing() { }
async fn give() -> Job { return Job("j"); }
async fn flag() -> bool { return True; }
async fn letter() -> char { return 'c'; }
async fn name(s: Str) -> int { return s.len(); }
fn sync() -> int {
  let t = fib(1);
  let k: int = await t;
  let v = nothing();
  await v;
  let j = await give();
  let b: bool = await flag();
  let c: char = await letter();
  let n = await name("lit");
  return k + n + j.name.len() + (if b and c == 'c' then 1 else 0);
}
async fn main() -> int { return sync(); })");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
}

// What an `async fn` cannot be: its result crosses back to the awaiter (the
// send check, so no `shared` one) and is a number, bool, char, a reference
// or nothing (no tuple, no optional in the prototype); its parameters are
// by value (the task outlives the call) and not a value held in memory (a
// struct, a function value: the task would read the caller's frame).  The
// call is a `future T`, and `await` takes nothing else; a future of nothing
// yields no value.
TEST(Concurrency, AsyncFnRules) {
  auto r = semaCheck(R"(class Job { name: Str; }
struct Point { x: int; y: int; }
async fn fib(n: int) -> int { return n; }
async fn nothing() { }
async fn giveShared() -> shared Job { return Job("x"); }
async fn plot(p: Point) -> int { return p.x; }
async fn call(f: () -> int) -> int { return f(); }
async fn byInout(n: inout int) -> int { return n; }
async fn byView(n: view int) -> int { return n; }
async fn pair() -> (int, int) { return (1, 2); }
async fn maybe() -> int? { return None; }
fn main() -> int {
  let s: Str = fib(2);
  let w = await 3;
  let v = await nothing();
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 6u) << r.Diagnostics;
  const std::string outlives = "': a task outlives the call that starts it";
  expectErrors(
      r, {":5:1: error: the result of 'async fn' 'giveShared' (a 'shared Job') "
          "cannot cross to the task's awaiter: a 'shared' reference is aliased "
          "on its own thread",
          (":8:18: error: parameter 'n' of 'async fn' 'byInout' cannot be "
           "'inout" +
           outlives)
              .c_str(),
          (":9:17: error: parameter 'n' of 'async fn' 'byView' cannot be "
           "'view" +
           outlives)
              .c_str(),
          ":13:3: error: initializer of type 'future int' does not match "
          "declared type 'Str' for variable 's'",
          ":14:11: error: 'await' takes a future (the result of calling an "
          "'async fn'), not an 'int'",
          ":15:3: error: variable 'v' cannot have type 'void' (the expression "
          "produces no value)"});
}

// An async method: its colour is its slot's, `__init__` has none, and its
// receiver crosses to the task.  What it lends is lent while the caller
// waits, so the call is awaited where it is written unless the receiver is
// a handle.
TEST(Concurrency, AsyncMethodRules) {
  auto r = semaCheck(R"(class C {
  n: int;
  async view fn get() -> int { return self.n; }
  view fn plain() -> int { return self.n; }
}
impl C {
  fn __init__(n: int) { self.n = n; }
  async fn __nope() -> int { return 1; }
}
class D extn C {
  view fn get() -> int { return 1; }
  async view fn plain() -> int { return 1; }
}
impl D { fn __init__(n: int) { __super__(n); } }
class E;
impl E { async fn __init__() { } }
class F {
  s: shared C;
  async view fn get() -> int { return 1; }
}
async fn run(f: F) -> int {
  let c = C(1);
  let t = c.get();
  let a = await t;
  let b = await c.get();
  let g = await f.get();
  return a + b + g;
}
fn main() -> int {
  let h: atomic = C(4);
  let u = h.get();
  parallel for i in 0..2 { let x = h.get(); }
  return await u;
}
)");
  EXPECT_EQ(r.ErrorCount, 6u) << r.Diagnostics;
  expectErrors(
      r,
      {":11:3: error: override of 'get' must be an 'async fn', like the "
       "method it overrides",
       ":12:3: error: override of 'plain' cannot be an 'async fn': the "
       "method it overrides is not",
       ":16:10: error: '__init__' cannot be 'async': constructing gives the "
       "object at once",
       ":23:11: error: 'c.get()' lends 'c' to the task it starts: 'await' it "
       "where it is called",
       ":26:17: error: the receiver of 'async fn' 'get' ('f', an 'F') cannot "
       "cross to its task: field 's' is 'shared C': a 'shared' reference is "
       "aliased on its own thread",
       ":32:36: error: a task cannot be started in a 'parallel for' body"});
  expectCleanLines(r, {":25:", ":31:"});
}

// A value held in memory goes to a task and comes back: a parameter and a
// result of an `async fn`, under the send check.
TEST(Concurrency, AsyncFnTakesAndReturnsValuesInMemory) {
  auto r = semaCheck(R"(struct Point { x: int; y: int; }
async fn plot(p: Point, t: (int, Str), xs: [int; 3]) -> Point { return p; }
async fn pair() -> (int, Str) { return (1, "a"); }
async fn maybe() -> int? { return None; }
async fn call(f: () -> int) -> int { return f(); }
async fn run() -> int {
  let p = await plot(Point(1, 2), (1, "s"), [1, 2, 3]);
  let q = await pair();
  let m = await maybe();
  let c = await call(fn() -> int { return 1; });
  return p.x + q.0;
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  expectErrors(r, {":10:22: error: cannot send"});
}

// What cannot be a task, or is not one where it stands: an inferred result,
// a function value of an `async fn`, a method the compiler calls itself, a
// call whose task nobody holds, and a task awaited on one path of a
// condition.  A conditional receiver is each of its branches.
TEST(Concurrency, AsyncFnLimits) {
  auto r = semaCheck(R"(class C {
  n: int;
  async view fn get() -> int { return self.n; }
}
impl C { fn __init__(n: int) { self.n = n; } }
struct S { n: int; }
impl S { async view fn clone() -> S { return S(1); } }
async fn inferred() => 1;
async fn f() -> int { return 1; }
fn main() -> int {
  let g = f;
  f();
  let t = f();
  let a = True and await t == 1;
  let u = f();
  let b = if True then await u else 2;
  let h: atomic = C(1);
  c = C(2);
  let v = (if True then h else c).get();
  return 0;
}
)");
  expectErrors(
      r, {":7:10: error: 'clone' cannot be 'async': the compiler calls it, and "
          "waits for no task",
          ":8:1: error: the result type of 'async fn' 'inferred' is not "
          "inferred",
          ":11:11: error: async function 'f' is not a value: call it",
          ":12:3: error: this future is never awaited",
          ":14:20: error: future 't' would be awaited on some paths only",
          ":16:24: error: future 'u' would be awaited on some paths only",
          ":19:11: error: '(if ... then h else c).get()' lends"});
}

// A `move` inside an argument writes what it moves, as a direct one does.
TEST(Concurrency, AMoveInsideAnArgumentConflictsWithTheReceiver) {
  auto r = semaCheck(R"(struct S { name: Str; }
impl S { view fn eat(o: S) -> int { return 1; } }
fn id(s: S) -> S { return s; }
fn main() -> int {
  s = S("a");
  return s.eat(id(move s));
}
)");
  expectErrors(r, {":6:16: error: 's' is the receiver of 'view fn eat'; it "
                   "cannot also be moved in argument 1"});
}

// A `move` inside an argument that Sema refused (an element leaves by
// `mem::take`) is reported once, and the checks of the calls around it go
// on; two moves of one variable in one argument are a use after a move, not
// a conflict of the argument with itself.
TEST(Concurrency, ARefusedMoveInsideAnArgument) {
  auto r = semaCheck(R"(struct S { name: Str; }
fn id(s: S) -> S { return s; }
fn two(a: S, b: S) -> S { return a; }
fn main() -> int {
  xs = [S("x"), S("y")];
  let i = id(id(move xs[0]));
  a = S("a");
  let j = id(two(move a, move a));
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  expectErrors(r, {":6:17: error: cannot move 'xs[0]': an element leaves by "
                   "'mem::replace' (or 'mem::take', where it is optional)",
                   ":8:31: error: 'a' was moved at 8:18"});
}

// A trait's async requirement is met by an async method of its colour; a
// method of the other colour is named as written.  A requirement's
// parameters and result are by value, like every `async fn`'s, its result
// is what the future owns (no future, no `atomic` or `mutex` handle), and
// none is a `shared fn`.  A type argument that makes a method's result such
// a handle is the method's error.
TEST(Concurrency, AsyncRequirements) {
  auto r = semaCheck(R"(class Node { v: int; }
trait AGen<T> { async fn agen() -> T; }
trait Maker { async view fn make() -> Node; }
trait Count { async view fn count() -> int; }
class B { h: int; }
impl AGen<Node> for B {
  async fn agen() -> Node { return Node(self.h); }
}
impl Maker for B {
  async view fn make() -> Node { return Node(1); }
}
impl Count for B {
  view fn count() -> int { return 1; }
}
trait Bad {
  async view fn peek(x: view Node) -> int;
  async fn poke() -> view Node;
  async shared fn keep() -> int;
  async fn frozen() -> atomic Node;
  async fn later() -> future int;
}
class K { n: int; }
impl K { async shared fn keep() -> int { return 1; } }
class C { h: atomic Node; }
impl AGen<atomic Node> for C {
  async fn agen() -> atomic Node { return self.h; }
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 8u) << r.Diagnostics;
  expectErrors(
      r,
      {":13:3: error: 'view fn count() -> int' of class 'B' does not match "
       "'async view fn count() -> int' of trait 'Count'",
       ":16:22: error: parameter 'x' of 'async fn' 'peek' cannot be 'view': a "
       "task outlives the call that starts it",
       ":17:3: error: an 'async fn' returns a value: its result cannot be "
       "'view' or 'inout'",
       ":18:3: error: 'keep' cannot be both 'async' and a 'shared fn': a "
       "'shared' receiver is aliased on its own thread, and cannot cross to "
       "the task",
       ":19:3: error: the result of 'async fn' 'frozen' (an 'atomic Node') is "
       "a handle every thread holds, and a future owns its value: return a "
       "'Node', and make it 'atomic' once it is awaited",
       ":20:3: error: 'async fn' 'later' cannot return a future ('future "
       "int'): a call of it is the future of what it returns; await the inner "
       "future in the task and return its value ('-> int')",
       ":23:10: error: 'keep' cannot be both 'async' and a 'shared fn'",
       ":26:3: error: the result of 'async fn' 'agen' (an 'atomic Node') is a "
       "handle every thread holds, and a future owns its value: return a "
       "'Node', and make it 'atomic' once it is awaited"});
  expectCleanLines(r, {":6:", ":7:", ":9:", ":10:"});
}

// A task is spent on every path: `await move t` and `move t` in an operand
// that runs on some paths only are refused as `await t` is, once.  What is
// awaited there and is no task says so.  A lambda's body is no operand of
// the expression it is written in.
TEST(Concurrency, ATaskIsSpentOnEveryPath) {
  auto r = semaCheck(R"(async fn work(x: int) -> int { return x + 1; }
fn apply(f: (int) -> int, x: int) -> int { return f(x); }
fn main() -> int {
  let c = False;
  let t = work(1);
  let b = if c then await move t else 2;
  let u = work(2);
  let d = c and await move u == 3;
  let v = work(3);
  let w = if c then move v else work(4);
  let n = 3;
  let e = if c then await n else 2;
  let ok = c and apply(fn(x: int) -> int { let k = work(x); return await k; },
                      2) == 3;
  return await w;
}
)");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  expectErrors(
      r,
      {":6:21: error: future 't' would be awaited on some paths only: "
       "'await' it before the condition",
       ":8:17: error: future 'u' would be awaited on some paths only",
       ":10:21: error: future 'v' would be moved on some paths only: move it "
       "before the condition",
       ":12:21: error: 'await' takes a future (the result of calling an "
       "'async fn'), not an 'int'"});
  expectCleanLines(r, {":13:", ":14:"});
}

// A discard `_ = await t;` spends the task: awaiting it counts, so the task
// is not abandoned when the function leaves (e.g. before a `raise`).
TEST(Concurrency, DiscardOfAnAwaitSpendsTheTask) {
  auto r = semaCheck(R"(async fn count() -> int { return 1; }
async fn f() -> int {
  let t = count();
  _ = await t;
  return 0;
}
async fn main() -> int { return await f(); }
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// Discarding a task without awaiting does not spend it: the discard is the
// expression statement's error, and the handle is still not awaited where
// it ends.  A call's task discarded is the error alone.  The error is at
// the expression, not at the discard's `_` or `let`.
TEST(Concurrency, DiscardOfABareTaskIsStillNeverAwaited) {
  auto r = semaCheck(R"(async fn count() -> int { return 1; }
async fn f() -> int {
  let t = count();
  _ = t;
  return 0;
}
async fn g() -> int {
  let _ = count();
  return 0;
}
async fn main() -> int { return await f() + await g(); }
)");
  EXPECT_FALSE(r.Ok);
  for (const char *diag :
       {":4:7: error: this future is never awaited: 'await' it\n",
        ":5:3: error: future 't' is not awaited before this 'return'",
        ":8:11: error: this future is never awaited: 'await' it\n"})
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  // The advice, taken literally, compiles.
  auto fixed = semaCheck(R"(async fn count() -> int { return 1; }
async fn f() -> int {
  let t = count();
  _ = await t;
  return 0;
}
async fn g() -> int {
  let _ = await count();
  await count();
  return 0;
}
async fn main() -> int { return await f() + await g(); }
)");
  EXPECT_TRUE(fixed.Ok) << fixed.Diagnostics;
}

// What the call of an async method says: an `await` of something else than
// the call names the call, a unique argument copied is copied into a task,
// and a `mutable` result stays `mutable` through the `await`.
TEST(Concurrency, AsyncMethodCalls) {
  auto r = semaCheck(R"(class Node { v: int; }
class C {
  n: int;
  async view fn dup() -> C { return C(self.n); }
  async view fn eat(o: Node) -> int { return o.v + self.n; }
  async view fn made() -> Node { return Node(self.n); }
}
fn main() -> int {
  let u = C(2);
  let n = await u.dup().n;
  let nd = Node(1);
  let a = await u.eat(nd);
  m = await u.made();
  m.v = 3;
  let k = (await u.dup()).n;
  return n + a + k;
}
)");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  expectErrors(
      r, {":10:17: error: 'u.dup()' lends 'u' to the task it starts: 'await' "
          "the call itself, '(await u.dup())'",
          ":12:23: error: cannot copy 'nd' (a unique 'Node') into a task: "
          "write 'move nd' to transfer it"});
  expectCleanLines(r, {":13:", ":14:", ":15:"});
}

// A unique result's `mutable` is no part of a task's type: tasks of a `mutable
// Node` and of a `Node` are one type in a variable, a conditional, an override
// and a requirement, and an `await` where the call is written keeps the
// `mutable`.  `hash`, `clone` and `toString` are the compiler's to call only
// with the parameters it calls them with.
TEST(Concurrency, ATasksTypeAndTheNamesTheCompilerCalls) {
  auto r = semaCheck(R"(class Node { id: int; }
async fn fresh(id: int) -> Node { return Node(id); }
async fn plain(id: int) -> Node { return Node(id); }
trait AMaker { async view fn amake() -> Node; }
class Base {
  k: int;
  async view fn amake() -> Node { return Node(self.k); }
  view fn hash(salt: int) -> int { return salt; }
  async view fn clone(depth: int) -> Base { return Base(self.k); }
  async view fn toString() -> Str { return "b"; }
}
impl Base { fn __init__(k: int) { self.k = k; } }
class Der extn Base {
  async view fn amake() -> Node { return Node(2); }
}
impl Der { fn __init__() { __super__(0); } }
class F {
  n: int;
  async view fn amake() -> Node { return Node(4); }
}
impl AMaker for F;
fn main() -> int {
  let t = fresh(1);
  let a = await t;
  let t2: future Node = plain(2);
  let b = await t2;
  let u = if a.id > 0 then fresh(3) else plain(4);
  let c = await u;
  m = await fresh(5);
  m.id = 6;
  let d = Der();
  n = await d.amake();
  n.id = 7;
  return a.id + b.id + c.id + (await d.clone(1)).k;
}
)");
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  expectErrors(r, {":10:3: error: 'toString' cannot be 'async': the compiler "
                   "calls it, and waits for no task"});
}

// A `while` loop's condition runs before every iteration: a future awaited
// or a value moved there is spent in the loop, once.
TEST(Concurrency, AWhileConditionRunsEveryIteration) {
  auto r = semaCheck(R"(class Job { n: int; }
async fn f(x: int) -> int { return x + 1; }
fn eat(j: Job) -> int { return j.n; }
fn main() -> int {
  let t = f(10);
  n = 0;
  while await t > 5 and n < 2 { n += 1; }
  let j = Job(1);
  while eat(move j) > 0 and n < 4 { n += 1; }
  while await f(n) < 9 { n += 1; }
  return n;
}
)");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  expectErrors(r, {":7:9: error: 't' is awaited in the loop at 7:3, and the "
                   "next iteration finds it spent: declare the future in the "
                   "loop's body",
                   ":9:13: error: 'j' is moved in the loop at 9:3 and not "
                   "assigned again before the next iteration"});
  expectCleanLines(r, {":10:", ":11:"});
}

// An `inout` borrow is live across an `await` only when it names storage
// the waiting frame owns: an owned path, or its own `inout` parameter.
// Reached through `self`, a `shared` reference or a `match` arm's subject
// in such storage, another task may change it while this one waits.  A
// borrow whose last use is in what is awaited is over before the wait.
TEST(Concurrency, AnInoutBorrowAcrossAnAwait) {
  auto r = semaCheck(R"(class Counter { n: int; }
struct Pair { a: int; b: int; }
class Holder { p: Pair; c: Counter; }
async fn tick(k: int) -> int { return k; }
impl Counter {
  async fn add(k: int) -> int {
    c: inout = self.n;
    let e = await tick(10);
    c = c + k;
    return e;
  }
  async fn after(k: int) -> int {
    let e = await tick(10);
    c: inout = self.n;
    c = c + k;
    return e;
  }
}
impl Holder {
  async fn arm() -> int {
    match self.c {
      k: inout Counter {
        let e = await tick(1);
        k.n = k.n + e;
      }
    }
    return 0;
  }
}
async fn owned(k: int) -> int {
  p = Pair(1, 2);
  a: inout = p.a;
  let e = await tick(k);
  a = a + e;
  return p.a;
}
async fn viaShared(s: shared mutable Counter) -> int {
  x: inout = s.n;
  let r = await tick(x);
  y: inout = s.n;
  y = y + await tick(1);
  z: inout = s.n;
  w: inout = z;
  let q = await tick(2);
  w = w + q;
  return r;
}
fn param(c: inout Counter, h: shared mutable Holder) -> int {
  n: inout = c.n;
  let e = await tick(1);
  n = n + e;
  q: inout = h.p.a;
  let f = await tick(2);
  let g = await tick(3);
  q = q + f + g;
  return n;
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  expectErrors(
      r,
      {":7:16: error: 'self.n' is reached through 'self'; it cannot be "
       "borrowed 'inout' across an 'await': another task may change it there",
       ":8:13: note: 'c' is used after this 'await'",
       ":21:11: error: 'self.c' is reached through 'self'; it cannot be "
       "borrowed 'inout' across an 'await'",
       ":40:14: error: 's.n' is reached through 'shared mutable' reference "
       "'s'; "
       "it cannot be borrowed 'inout' across an 'await'",
       ":43:14: error: 'z' is reached through 'shared mutable' reference 's'; "
       "it "
       "cannot be borrowed 'inout' across an 'await'",
       ":52:14: error: 'h.p.a' is reached through 'shared mutable' reference "
       "'h'; it cannot be borrowed 'inout' across an 'await'"});
  expectCleanLines(r, {":14:", ":31:", ":38:", ":49:", ":54:"});
}

// A struct's async method is given its receiver's storage, which its task
// uses while the caller waits.  Storage the frame owns, the frame's own
// `inout` parameter and a frozen object's are lent in place.  Any other is
// not borrowed by a method that changes `self`, and a `view fn` is lent a
// copy, which a value that is not Copyable has none of.
TEST(Concurrency, AStructLentToAnAwaitedCall) {
  auto r = semaCheck(R"(struct Pair { a: int; b: int; }
impl Pair {
  async view fn sum() -> int { return self.a + self.b; }
  async fn bump() -> int { self.a = self.a + 1; return self.a; }
  async view fn twice() -> int { return 2 * await self.sum(); }
  async fn grow() -> int { return await self.bump() + await self.sum(); }
}
struct Named { name: Str; n: int; }
impl Named {
  async view fn size() -> int { return self.name.len() + self.n; }
}
class Holder { p: Pair; nm: Named; }
impl Holder {
  async fn work() -> int {
    let s = await self.p.sum();
    let a = await self.p.bump();
    let b = await self.nm.size();
    return s + a + b;
  }
}
fn viaView(h: view Holder) -> int { return await h.p.sum(); }
fn viaInout(p: inout Pair, q: view Pair, n: view Named) -> int {
  return await p.bump() + await p.sum() + await q.sum() + await n.size();
}
fn frozen(h: atomic Holder) -> int {
  return await h.p.sum() + await h.nm.size();
}
fn main() -> int {
  h = Holder(Pair(1, 2), Named("ab", 3));
  p = Pair(3, 4);
  return await h.nm.size() + await h.p.bump() + await p.grow();
}
)");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  expectErrors(
      r,
      {":16:19: error: 'self.p' is reached through 'self'; it cannot be "
       "borrowed 'inout' across an 'await': another task may change it there",
       ":17:19: error: 'self.nm' is reached through 'self' and is not "
       "Copyable; it cannot be lent to an awaited call: another task may "
       "change it there",
       ":23:65: error: 'n' is reached through 'view' parameter 'n' and is "
       "not Copyable; it cannot be lent to an awaited call"});
  expectCleanLines(r, {":5:", ":6:", ":15:", ":21:", ":26:", ":31:"});
}

// How a borrowed place is reached is told from the place as written: what
// a part is taken of, down to a call's borrowed result and everything that
// call borrowed, and a place rooted in no variable too.  The slot a place
// names is where the place is, whatever reference it holds.
TEST(Concurrency, HowABorrowedPlaceIsReached) {
  auto r = semaCheck(R"(class Counter { n: int; }
class Holder { c: Counter; d: Counter; sh: shared mutable Counter; }
class Outer { h: Holder; }
impl Outer { fn slot() -> inout Holder { return self.h; } }
impl Holder { fn get() -> shared mutable Counter { return self.sh; } }
async fn tick(k: int) -> int { return k; }
fn pick(a: inout int, b: inout int, first: bool) -> inout int {
  return if first then a else b;
}
fn viaResult(c: shared mutable Counter) -> int {
  o = Outer(Holder(Counter(1), Counter(2), c));
  x: inout = o.slot().sh.n;
  let e = await tick(1);
  x = x + e;
  return e;
}
impl Holder {
  fn viaCall(k: int) -> int {
    x: inout = self.get().n;
    let e = await tick(10);
    x = x + e + k;
    return e;
  }
  fn viaCond(k: int) -> int {
    x: inout = (if k > 0 then self.c else self.d).n;
    let e = await tick(10);
    x = x + e;
    return e;
  }
}
fn twoSources(s: shared mutable Counter) -> int {
  own = 0;
  p: inout = pick(s.n, own, True);
  q: inout = p;
  let e = await tick(1);
  q = q + e;
  return own;
}
fn ownSlots(s: shared mutable Counter) -> int {
  x: inout = s;
  let e = await tick(7);
  x = Counter(e);
  h = Holder(Counter(1), Counter(2), Counter(3));
  y: inout = h.sh;
  let f = await tick(9);
  y = Counter(f);
  return s.n + h.sh.n;
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  expectErrors(
      r, {":12:14: error: 'o.slot().sh.n' is reached through 'shared mutable' "
          "reference 'o.slot().sh'; it cannot be borrowed 'inout' across an "
          "'await'",
          ":19:16: error: 'self.get().n' is reached through 'shared mutable' "
          "reference 'self.get()'; it cannot be borrowed 'inout' across an "
          "'await'",
          ":25:16: error: '(if ... then self.c else self.d).n' is reached "
          "through 'self'; it cannot be borrowed 'inout' across an 'await'",
          ":34:14: error: 'p' is reached through 'shared mutable' reference "
          "'s'; it "
          "cannot be borrowed 'inout' across an 'await'"});
  expectCleanLines(r, {":41:", ":45:"});
}

// A borrow is live across a wait only where it is used after it: not when
// its uses are before the `await` in its statement or its branch, in what
// an earlier `await` of the statement awaited, or in the branch not taken.
// A loop around the wait runs again, so a use anywhere in it comes after.
TEST(Concurrency, ABorrowsUsesAfterAWait) {
  auto r = semaCheck(R"(class Counter { n: int; }
async fn tick(k: int) -> int { return k; }
fn incr(x: inout int) -> int { x = x + 1; return x; }
impl Counter {
  async fn two(k: int) -> int {
    c: inout = self.n;
    let r = await tick(c) + await tick(1);
    return r;
  }
  async fn before(k: int) -> int {
    c: inout = self.n;
    if k > 0 { c = c + 1; let e = await tick(1); }
    return 0;
  }
  async fn other(k: int) -> int {
    c: inout = self.n;
    if k > 0 { let e = await tick(1); } else { c = c + 1; }
    return 0;
  }
  async fn last(k: int) -> int {
    c: inout = self.n;
    if k > 0 { c = c + 1; return await tick(1); }
    return 0;
  }
  async fn loop() -> int {
    c: inout = self.n;
    for i in 0..3 {
      let e = await tick(incr(c));
    }
    return 0;
  }
  async fn after(k: int) -> int {
    c: inout = self.n;
    if k > 0 { let e = await tick(1); c = c + e; }
    return 0;
  }
  async fn target(k: int) -> int {
    c: inout = self.n;
    c = k + await tick(1);
    return 0;
  }
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  expectErrors(r, {":26:16: error: 'self.n' is reached through 'self'",
                   ":28:15: note: 'c' is used after this 'await'",
                   ":33:16: error: 'self.n' is reached through 'self'",
                   ":34:24: note: 'c' is used after this 'await'",
                   ":38:16: error: 'self.n' is reached through 'self'",
                   ":39:13: note: 'c' is used after this 'await'"});
  expectCleanLines(r, {":6:", ":11:", ":16:", ":21:"});
}

// What a struct's `view fn` is lent in place: storage nothing writes, a
// frozen object's or a `shared` one's, every way to it; and a struct
// method's own `self`, which its caller checked or copied.
TEST(Concurrency, WhatAnAwaitedViewFnIsLentInPlace) {
  auto r = semaCheck(R"(struct Named { name: Str; n: int; }
impl Named {
  async view fn size() -> int { return self.name.len() + self.n; }
  async view fn twice() -> int { return 2 * await self.size(); }
}
class Holder { nm: Named; }
fn pick(a: view Named, b: view Named, first: bool) -> view Named {
  return if first then a else b;
}
fn imm(h: shared Holder) -> int { return await h.nm.size(); }
fn frozen(f: atomic Holder) -> int { return await f.nm.size(); }
fn both(f: atomic Holder, g: shared Holder) -> int {
  return await pick(f.nm, g.nm, False).size();
}
fn one(f: atomic Holder, s: shared mutable Holder) -> int {
  return await pick(f.nm, s.nm, False).size();
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  expectErrors(r,
               {":16:16: error: 'pick(...)' is reached through 'shared "
                "mutable' reference 's' and is not Copyable; it cannot be lent "
                "to an awaited call: another task may change it there"});
  expectCleanLines(r, {":4:", ":10:", ":11:", ":13:"});
}

// An `inout` arm's binding is a copy that goes back to the subject after
// its last use, or on the way out of the arm: an `await` anywhere before
// that is across the borrow, whatever the binding does after it.  One
// after the last use is not.
TEST(Concurrency, AnInoutArmIsWrittenBackAfterAWait) {
  auto r = semaCheck(
      R"(enum Account { Closed, Open(owner: int, balance: int) }
class Counter { n: int; }
class Bank { a: Account; c: Counter?; }
async fn tick(k: int) -> int { return k; }
impl Bank {
  async fn inOperand() -> int {
    match self.a {
      o: inout Open { let e = await tick(o.balance); }
      Closed { }
    }
    return 0;
  }
  async fn before(k: int) -> int {
    match self.a {
      o: inout Open { if k > 0 { o.balance += 5; let e = await tick(1); } }
      Closed { }
    }
    return 0;
  }
  async fn onReturn(k: int) -> int {
    match self.a {
      o: inout Open { if k > 0 { o.balance += 5; return await tick(1); } }
      Closed { }
    }
    return 0;
  }
  async fn classRef() -> int {
    match self.c {
      k: inout Counter { let e = await tick(k.n); }
      None { }
    }
    return 0;
  }
  async fn after() -> int {
    match self.a {
      o: inout Open { o.balance += 5; let e = await tick(1); }
      Closed { }
    }
    return 0;
  }
}
fn owned(k: int) -> int {
  a = Account::Open(1, 10);
  match a {
    o: inout Open { let e = await tick(o.balance); o.balance += e; }
    Closed { }
  }
  return k;
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  expectErrors(r, {":7:11: error: 'self.a' is reached through 'self'",
                   ":8:31: note: 'o' is used after this 'await'",
                   ":14:11: error: 'self.a' is reached through 'self'",
                   ":21:11: error: 'self.a' is reached through 'self'",
                   ":28:11: error: 'self.c' is reached through 'self'"});
  expectCleanLines(r, {":35:", ":44:"});
}

// What runs after a wait is what the path reaches: not what follows a
// `return`, nor what follows a `break` or a `continue` in the loop the
// borrow is declared in; a declaration of the borrow's name hides it; and
// a number read on the left of an operator, or in a condition, was read
// before the wait on the right, or in the branch.  `[v; n]` runs `v` again
// as a loop does, and a place that waits is used after its own `await`.
TEST(Concurrency, WhatRunsAfterAWait) {
  auto r = semaCheck(R"(class Counter { n: int; arr: [int; 3]; }
async fn tick(k: int) -> int { return k; }
async fn mk(k: int) -> Counter { return Counter(k, [0, 0, 0]); }
fn incr(x: inout int) -> int { x = x + 1; return x; }
impl Counter {
  async fn leaves(k: int) -> int {
    c: inout = self.n;
    if c > 100 { return await tick(c); }
    c = c + k;
    return 0;
  }
  async fn each(k: int) -> int {
    for i in 0..3 {
      c: inout = self.n;
      if c > 100 { let e = await tick(c); continue; }
      if c > 50 { let e = await tick(c); break; }
      c = c + k;
    }
    return 0;
  }
  async fn hidden(k: int) -> int {
    c: inout = self.n;
    if k > 0 { c = c + 1; let e = await tick(1); c: int = 5; return c + e; }
    return 0;
  }
  async fn left() -> int {
    c: inout = self.n;
    return c + await tick(1);
  }
  async fn cond() -> int {
    c: inout = self.n;
    return if c > 0 then await tick(1) else 0;
  }
  async fn range() -> int {
    c: inout = self.n;
    t = 0;
    for i in 0..await tick(c) { t = t + 1; }
    return t;
  }
  async fn outer(k: int) -> int {
    c: inout = self.n;
    for i in 0..3 {
      if i > k { let e = await tick(1); continue; }
      c = c + 1;
    }
    return 0;
  }
  async fn broken(k: int) -> int {
    c: inout = self.n;
    for i in 0..3 {
      if i > k { let e = await tick(1); break; }
    }
    c = c + 1;
    return 0;
  }
  async fn rep() -> int {
    c: inout = self.n;
    let v = [await mk(incr(c)); 3];
    return v[2].n;
  }
  async fn place() -> int {
    x: inout = self.arr[await tick(1)];
    x = x + 5;
    return x;
  }
  async fn target(k: int) -> int {
    c: inout = self.n;
    c = c + await tick(k);
    return 0;
  }
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  expectErrors(r, {":41:16: error: 'self.n' is reached through 'self'",
                   ":43:26: note: 'c' is used after this 'await'",
                   ":49:16: error: 'self.n' is reached through 'self'",
                   ":51:26: note: 'c' is used after this 'await'",
                   ":57:16: error: 'self.n' is reached through 'self'",
                   ":58:14: note: 'c' is used after this 'await'",
                   ":62:16: error: 'self.arr[...]' is reached through 'self'",
                   ":62:25: note: 'x' is used after this 'await'",
                   ":67:16: error: 'self.n' is reached through 'self'",
                   ":68:13: note: 'c' is used after this 'await'"});
  expectCleanLines(r, {":7:", ":14:", ":22:", ":27:", ":31:", ":35:"});
}

// A `view` local, and an arm's binding of a move-only part, view what they
// were made of: one of the function's own storage is lent in place to an
// awaited call, as the storage itself is.
TEST(Concurrency, AViewOfTheFramesOwnStorageIsLentInPlace) {
  auto r = semaCheck(R"(struct Named { name: Str; n: int; }
impl Named {
  async view fn size() -> int { return self.name.len() + self.n; }
}
class Holder { nm: Named; on: Named?; }
fn viaMatch() -> int {
  o: Named? = Named("ab", 3);
  match o {
    n: view Named { return await n.size(); }
    None { return 0; }
  }
  return 1;
}
fn viaViewLocal() -> int {
  n = Named("ab", 3);
  v: view = n;
  return await v.size();
}
fn notOwned(h: shared mutable Holder) -> int {
  v: view = h.nm;
  return await v.size();
}
fn notOwnedArm(h: shared mutable Holder) -> int {
  match h.on {
    n: view Named { return await n.size(); }
    None { return 0; }
  }
  return 1;
}
fn main() -> int { return viaMatch() + viaViewLocal(); }
)");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  expectErrors(r, {":21:16: error: 'v' is reached through 'shared mutable' "
                   "reference 'h' and is not Copyable; it cannot be lent to "
                   "an awaited call",
                   ":25:34: error: 'n' is reached through 'shared mutable' "
                   "reference 'h' and is not Copyable"});
  expectCleanLines(r, {":9:", ":17:"});
}

// -- The send check

// At an async call's arguments: a unique reference (a `Str` too) read from
// a place crosses only by `move`; a `shared` one never crosses, moved or
// not; what a class holds must cross as well, and the error names the
// field's path: a `shared` or `weak` field, a function value, an `Obj`.
// An optional of a reference is one.  No task starts in a `parallel for`.
TEST(Concurrency, SendCheckAtAnAsyncCall) {
  auto r = semaCheck(R"(class Cache { hits: int; }
class Job { name: Str; cache: shared Cache; }
class Holder { job: Job; }
class Fun { f: () -> int; }
class Any { o: Obj; }
class Weak { w: weak Cache?; }
class Node { id: int; }
async fn consume(n: Node) -> int { return n.id; }
async fn name(s: Str) -> int { return s.len(); }
async fn run(j: Job) -> int { return 1; }
async fn hold(h: Holder) -> int { return 1; }
async fn fun(f: Fun) -> int { return 1; }
async fn any(a: Any) -> int { return 1; }
async fn wk(w: Weak) -> int { return 1; }
async fn opt(n: Node?) -> int { return 1; }
fn main() -> int {
  let a = Node(1);
  let t1 = consume(a);
  let str = "s";
  let t2 = name(str);
  let s: shared Node = Node(2);
  let t3 = consume(s);
  let s2: shared Node = Node(3);
  let t4 = consume(move s2);
  let j = Job("j", Cache(0));
  let t5 = run(move j);
  let h = Holder(Job("h", Cache(1)));
  let t6 = hold(move h);
  let f = Fun(fn() => 3);
  let t7 = fun(move f);
  let an = Any(Node(4));
  let t8 = any(move an);
  let c: shared = Cache(2);
  let w = Weak(c);
  let t9 = wk(move w);
  let o = Node(5);
  let t10 = opt(o);
  parallel for i in 0..4 { let t = consume(Node(i)); }
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 11u) << r.Diagnostics;
  const std::string shared =
      "': a 'shared' reference is aliased on its own thread";
  expectErrors(
      r,
      {":18:20: error: cannot copy 'a' (a unique 'Node') into a task: write "
       "'move a' to transfer it",
       ":20:17: error: cannot copy 'str' (a unique 'Str') into a task: write "
       "'move str' to transfer it",
       (":22:20: error: 's' is 'shared Node': it never crosses to a task (a "
        "'shared' reference is aliased on its own thread)"),
       (":24:20: error: 's2' is 'shared Node': it never crosses to a task (a "
        "'shared' reference is aliased on its own thread)"),
       (":26:16: error: cannot send 'j' (a 'Job'): field 'cache' is 'shared "
        "Cache" +
        shared)
           .c_str(),
       (":28:17: error: cannot send 'h' (a 'Holder'): field 'job.cache' is "
        "'shared Cache" +
        shared)
           .c_str(),
       ":30:16: error: cannot send 'f' (a 'Fun'): field 'f' is a function "
       "value, whose captures are not known",
       ":32:16: error: cannot send 'an' (an 'Any'): field 'o' is an 'Obj', "
       "which may be any class",
       ":35:15: error: cannot send 'w' (a 'Weak'): field 'w' is 'weak': a "
       "'weak' reference watches an object of its own thread",
       ":37:17: error: cannot copy 'o' (a unique 'Node') into a task: write "
       "'move o' to transfer it",
       ":38:36: error: a task cannot be started in a 'parallel for' body"});
}

// What crosses: a moved unique reference, a temporary (`move` before one
// does nothing), a class whose reference field is a handle, and the
// handles of an `atomic` object and a `mutex` cell, each copied into any
// number of tasks, and a `Str` temporary.  A cell is no handle: it crosses
// once, moved, or as the task's own from a value.
TEST(Concurrency, HandlesAndTemporariesCrossToATask) {
  auto r = semaCheck(R"(class Cache { hits: atomic int; }
class Job { name: Str; cache: atomic Cache; }
class Node { id: int; }
class Counts { total: int; }
async fn consume(n: Node) -> int { return n.id; }
async fn run(j: Job, x: int) -> int { j.cache.hits += 1; return j.name.len() + x; }
async fn cell(c: atomic int) -> int { return c; }
async fn frozen(n: atomic Node) -> int { return n.id; }
async fn guarded(c: mutex Counts) -> int { lock c as v: inout { v.total += 1; } return 1; }
async fn opt(n: Node?) -> int { return 1; }
async fn name(s: Str) -> int { return s.len(); }
fn main() -> int {
  let b = Node(2);
  let t1 = consume(move b);
  let t2 = consume(Node(3));
  let t3 = consume(move Node(4));
  let shared_cache: atomic Cache = Cache(0);
  let t4 = run(Job("job", shared_cache), 3);
  k: atomic int = 0;
  let t5 = cell(move k);
  let t6 = cell(2);
  let fr: atomic Node = Node(5);
  let t7 = frozen(fr);
  let t8 = frozen(fr);
  let lk: mutex Counts = Counts(0);
  let t9 = guarded(lk);
  let t10 = guarded(lk);
  let o = Node(6);
  let t11 = opt(move o);
  let t12 = name("lit");
  let t13 = name(Str(7));
  return await t1 + await t2 + await t3 + await t4 + await t5 + await t6
      + await t7 + await t8 + await t9 + await t10 + await t11 + await t12
      + await t13 + shared_cache.hits;
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
}

// At a conversion to `atomic` or `mutex`, the object is frozen
// or made a cell with everything it holds, so the send check runs on its
// fields, named by path.  A unique value converts, moved or a temporary,
// `mutable` or not.
TEST(Concurrency, SendCheckAtAConversionToAtomicSharedOrMutex) {
  auto r = semaCheck(R"(class Cache { hits: int; }
class Job { name: Str; cache: shared Cache; }
class Holder { job: Job; }
class Fun { f: () -> int; }
class Any { o: Obj; }
class Node { id: int; }
fn main() -> int {
  let k: atomic Holder = Holder(Job("k", Cache(2)));
  let l: mutex Holder = Holder(Job("l", Cache(3)));
  let m: mutex Fun = Fun(fn() => 1);
  let a: atomic Any = Any(Node(0));
  let n = Node(1);
  let f: atomic Node = move n;
  let g: mutex Node = Node(2);
  let h: atomic Node = Node(3);
  let c: Node = Node(4);
  let v: atomic Node = move c;
  return f.id + h.id + v.id;
})");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  const std::string shared =
      "field 'job.cache' is 'shared Cache': a 'shared' reference is aliased "
      "on its own thread";
  expectErrors(
      r, {(":8:3: error: cannot make 'Holder(...)' (a 'Holder') 'atomic"
           "': " +
           shared)
              .c_str(),
          (":9:3: error: cannot make 'Holder(...)' (a 'Holder') 'mutex': " +
           shared)
              .c_str(),
          ":10:3: error: cannot make 'Fun(...)' (a 'Fun') 'mutex': field "
          "'f' is a function value, whose captures are not known",
          ":11:3: error: cannot make 'Any(...)' (an 'Any') 'atomic': field "
          "'o' is an 'Obj', which may be any class"});
  expectCleanLines(r, {":12:", ":13:", ":14:", ":15:", ":16:", ":17:"});
}

// -- `Copyable`

// `Copyable` is structural: numbers, `bool`, `char`, an `atomic` handle's
// value, a function value (its copies share its closure), and an enum,
// tuple or struct of Copyable parts (a struct's `shared` field counts) meet
// a `T is Copyable` bound, and so does a `shared` reference, which binds `T`
// to its form (#368, tests/Sema/QualifiedPartTests.cpp).  A unique class, a
// `Str`, and a struct holding a unique reference do not, with the reason;
// and `impl Copyable for X` is an error.
TEST(Concurrency, CopyableIsAStructuralBound) {
  auto ok = semaCheck(R"(class Node { id: int; }
struct Point { x: int; y: int; }
struct Alias { s: shared Node; n: int; }
enum Color { Red, Green }
fn twice<T is Copyable>(x: T) -> (T, T) { return (x, x); }
fn main() -> int {
  let a = twice(1);
  let b = twice(Point(1, 2));
  let c = twice(Alias(Node(3), 1));
  let d = twice((1, 2.5));
  let e = twice(Color::Red);
  let f = twice(1.5);
  let m: atomic int = 1;
  let g = twice(m);
  let h = twice(True);
  let i = twice('c');
  let k = twice(fn() => 1);
  return a.0 + b.1.x + c.0.n + c.1.s.id;
})");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  EXPECT_EQ(ok.ErrorCount, 0u) << ok.Diagnostics;

  auto r = semaCheck(R"(class Node { id: int; }
class Named { tag: Str; n: int; }
struct Pair { left: Node; n: int; }
fn twice<T is Copyable>(x: T) -> (T, T) { return (x, x); }
impl Copyable for Named;
fn main() -> int {
  let d = twice(Named("d", 2));
  let e = twice(Pair(Node(2), 1));
  let g = twice("s");
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  const std::string needs =
      "' does not implement trait 'Copyable', which 'twice' requires of 'T': ";
  const std::string moveOnly =
      "a unique reference, a 'Str' or a future is move-only";
  // NOLINTBEGIN(bugprone-suspicious-missing-comma)
  expectErrors(r, {":5:1: error: 'Copyable' is built in: a type is Copyable by "
                   "what it "
                   "holds, and cannot be implemented",
                   (":7:11: error: 'Named" + needs + moveOnly).c_str(),
                   (":8:11: error: 'Pair" + needs +
                    "it holds move-only field 'left' ('Node')")
                       .c_str(),
                   (":9:11: error: 'Str" + needs + moveOnly).c_str()});
  // NOLINTEND(bugprone-suspicious-missing-comma)
}

// -- `parallel for`

// A body reads the enclosing function's values, arrays of values, `atomic`
// variables and handles (an `atomic` object's fields, a `mutex`
// cell under a `lock`), declares what it likes, changes an outer number by
// a reduction (`+=`, `-=`, `*=`, under an `if`, a `match` or an inner loop
// too), bumps an atomic, and writes an `inout` or outer array at the loop's
// variable.
TEST(Concurrency, ParallelForBodies) {
  auto r = semaCheck(R"(class Config { lo: int; hi: int; }
class Counts { total: int; }
class Stats { served: atomic int; }
enum Color { Red, Green }
struct Point { x: int; y: int; }
fn dot(xs: view [float], ys: view [float]) -> float {
  s = 0.0;
  parallel for i in 0..xs.len() { s += xs[i] * ys[i]; }
  return s;
}
fn saxpy(a: float, xs: view [float], ys: inout [float]) {
  parallel for i in 0..xs.len() { ys[i] = a * xs[i] + ys[i]; }
}
fn main() -> int {
  let n = 100;
  let k = 2;
  let flag = True;
  let c = Color::Red;
  xs = [0.0; 100];
  ys = [0.0; 100];
  hits: atomic int = 0;
  let cfg: atomic Config = Config(0, 50);
  let counts: mutex Counts = Counts(0);
  let st: atomic Stats = Stats(0);
  total = 0;
  prod = 1;
  parallel for i in 0..n {
    let local = Point(i, i);
    let node = Config(i, i);
    total += i * k + local.x + node.lo;
    prod *= 1;
    if i % 10 == 0 { hits += 1; }
    if flag and i > cfg.lo and i < cfg.hi { st.served += 1; }
    if i == n - 1 { lock counts as v: inout { v.total += 1; } }
    ys[i] = xs[i] + 1.0;
    match c { Red { total -= 1; } _ { } }
    for j in 0..3 { total += j; }
  }
  saxpy(2.0, xs, ys);
  return int(dot(xs, ys)) + total + prod;
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
}

// What a body may not do: read a reference of the enclosing function (an
// object, an array of objects, a `Str`); assign an outer variable other
// than by a reduction (`=` of a value, `/=`; `x = x + e` and `x = x - e`
// are the reductions the parser spells `+=` and `-=`); write an outer array
// at any index but the loop's variable; `break`, `return`, `await`, or
// start a task.  A `continue` ends the iteration, and a loop in the body has
// its own `break`.
TEST(Concurrency, ParallelForBodyRejects) {
  auto r = semaCheck(R"(class Node { id: int; }
async fn consume(n: int) -> int { return n; }
fn main() -> int {
  let nodes = [Node(4)];
  let one = Node(1);
  let s = "str";
  total = 0;
  parallel for i in 0..1 {
    total = nodes[i].id;
    total = one.id;
    total = s.len();
  }
  parallel for i in 0..4 {
    total = 5;
    total += 1;
    total /= 2;
    total = total + i;
    total = total - 2;
  }
  let xs = [0.0; 4];
  ys = [0.0; 4];
  parallel for i in 0..4 {
    ys[3 - i] = xs[i];
    ys[0] = xs[i];
    ys[i] = xs[i];
  }
  parallel for i in 0..4 { break; }
  parallel for i in 0..4 { continue; }
  parallel for i in 0..4 { return 1; }
  parallel for i in 0..4 { let t = consume(i); }
  let t = consume(1);
  parallel for i in 0..4 { let r = await t; }
  parallel for i in 0..4 { for j in 0..2 { break; } }
  return total;
})");
  // The eleven rejections, and nothing of the future `t` of line 31 that
  // the body may not await (line 32): the refused `await` is the error.
  EXPECT_EQ(r.ErrorCount, 11u) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find(":34:3:"), std::string::npos) << r.Diagnostics;
  const std::string read =
      "cannot be used in a 'parallel for' body: an iteration uses only "
      "values, arrays of values and 'atomic' variables of the enclosing "
      "function";
  const std::string assign =
      ": error: cannot assign to 'total' in a 'parallel for' body: a variable "
      "of the enclosing function changes only by a reduction ('total += e', "
      "'total -= e', 'total *= e') or, if 'atomic', by its operations";
  const std::string atIndex =
      ": error: 'ys' is written in a 'parallel for' body at an index other "
      "than the loop's variable 'i': two iterations could write one element";
  expectErrors(
      r, {(":9:13: error: 'nodes' (a '[Node; 1]') " + read).c_str(),
          (":10:13: error: 'one' (a 'Node') " + read).c_str(),
          (":11:13: error: 's' (a 'Str') " + read).c_str(),
          (":14:5" + assign).c_str(), (":16:5" + assign).c_str(),
          (":23:8" + atIndex).c_str(), (":24:8" + atIndex).c_str(),
          ":27:28: error: 'break' cannot be used in a 'parallel for' body",
          ":29:28: error: 'return' cannot leave a 'parallel for' body",
          ":30:36: error: a task cannot be started in a 'parallel for' body",
          ":32:36: error: 'await' cannot be used in a 'parallel for' body"});
  expectCleanLines(r, {":15:", ":17:", ":18:", ":25:", ":28:", ":33:"});
}

// `continue` ends an iteration, and a loop in the body has its own `break`
// and `continue`, in a lambda too.
TEST(Concurrency, ParallelForContinueAndItsInnerLoops) {
  auto r = semaCheck(R"(fn main() -> int {
  s = 0;
  parallel for i in 0..4 {
    if i == 1 { continue; }
    for j in 0..3 {
      if j == 1 { continue; }
      if j == 2 { break; }
      s += 1;
    }
    n = 0;
    while True {
      n += 1;
      if n > 2 { break; }
    }
    let f = fn(x: int) -> int {
      for k in 0..x { if k == 1 { break; } }
      return x;
    };
    parallel for k in 0..2 { if k == 0 { continue; } }
  }
  return s;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A body calls what is par-safe: its own functions, to a fixed point over
// recursion; `::math`; `Str` and buffers; constructors; methods the compiler
// can resolve (a struct's, an `impl` block's, of a generic class; in a
// program, of a class with every override known).
TEST(Concurrency, ParallelForCallsParSafeFunctions) {
  auto r = semaCheck(R"(import ::math as m;
import ::memory as mem;
struct P { x: int; }
impl P { view fn twice() -> int { return self.x * 2; } }
class C { n: int; view fn get() -> int { return self.n; } }
impl C {
  fn __init__(n: int) { self.n = n; }
  view fn direct() -> int { return self.n; }
}
class D extn C { view fn get() -> int { return self.n + 1; } }
impl D { fn __init__(n: int) { __super__(n); } }
fn fib(n: int) -> int {
  if n < 2 { return n; }
  return fib(n - 1) + fib(n - 2);
}
fn even(n: int) -> bool {
  if n == 0 { return True; }
  return odd(n - 1);
}
fn odd(n: int) -> bool {
  if n == 0 { return False; }
  return even(n - 1);
}
fn same<T>(x: T) -> T { return x; }
fn main() -> int {
  parallel for i in 0..4 {
    let a = m::sqrt(float(i)) + m::pow(2.0, float(i));
    let b = fib(i) + same<int>(i) + P(i).twice();
    let c: C = D(i);
    let d = c.get() + c.direct();
    let e = Str(i) + "x";
    if even(i) and e == "1x" { continue; }
    let o = mem::Box<int>(i);
    let v = o.value();
  }
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// What a body cannot call: printing, directly or down a chain of calls and
// through a recursion; a function value, wherever it is held; a native
// outside the list; an override that prints.
TEST(Concurrency, ParallelForRefusesCallsThatAreNotParSafe) {
  auto r = semaCheck(R"(import ::io;
fn log(x: int) { io::println(Str(x)); }
fn deep(x: int) { log(x); }
fn apply(x: int) -> int {
  let g = fn(y: int) -> int { return y; };
  return g(x);
}
class H { cb: (int) -> int; }
impl H { fn __init__() { self.cb = fn(x: int) -> int { return x; }; } }
class Base { view fn m() -> int { return 1; } }
impl Base { fn __init__() { } }
class Over extn Base { view fn m() -> int { io::println("o"); return 2; } }
impl Over { fn __init__() { __super__(); } }
native fn sysAbs(x: int) -> int = "abs";
fn ring(x: int) -> int {
  if x > 0 { return back(x); }
  return 0;
}
fn back(x: int) -> int {
  io::println("b");
  return ring(x - 1);
}
fn quiet(x: int) -> int { return x; }
fn main() -> int {
  parallel for i in 0..2 {
    io::println("hi");
    deep(i);
    let a = apply(i);
    let f = fn(x: int) -> int { return x; };
    let b = f(i);
    let h = H();
    let c = h.cb(i);
    let o: Base = Base();
    let d = o.m();
    let e = sysAbs(i);
    let r = ring(i);
    let q = quiet(i);
    parallel for j in 0..2 { log(j); }
  }
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 9u) << r.Diagnostics;
  const std::string prefix = ": error: a 'parallel for' body cannot call ";
  const std::string println =
      "'::io::println<Str>', which calls '::io::_println', which is not "
      "par-safe";
  expectErrors(
      r,
      {(":26:5" + prefix + println).c_str(),
       (":27:5" + prefix + "'deep', which calls 'log', which calls " + println)
           .c_str(),
       (":28:13" + prefix + "'apply', which calls a function value").c_str(),
       (":30:13" + prefix + "a function value").c_str(),
       (":32:13" + prefix + "a function value").c_str(),
       (":34:13" + prefix + "'Over.m', which calls " + println).c_str(),
       (":35:13" + prefix +
        "'sysAbs', which is a native function outside the par-safe list")
           .c_str(),
       (":36:13" + prefix + "'ring', which calls 'back', which calls " +
        println)
           .c_str(),
       (":38:30" + prefix + "'log', which calls " + println).c_str()});
  expectCleanLines(r, {":29:", ":31:", ":33:", ":37:"});
}

// A module that others may import does not know what is derived from its
// classes: a virtual call cannot be resolved, one on an instance of a
// `final` generic class and an `impl` block's can; one on an instance of
// another generic class cannot either, as `class D extn G<int>` derives from
// it.  A lambda's body is judged only where it is called; its own `parallel
// for` is checked.
TEST(Concurrency, ParallelForInAModuleThatMayBeImported) {
  auto r = semaCheck(R"(import ::io;
class C { view fn m() -> int { return 1; } }
impl C {
  fn __init__() { }
  view fn direct() -> int { return 2; }
}
final class G<T> { view fn m() -> int { return 1; } }
impl G<T> { fn __init__() { } }
class H<T> { view fn m() -> int { return 1; } }
impl H<T> { fn __init__() { } }
fn f() {
  parallel for i in 0..2 {
    let o = C();
    let a = o.direct();
    let b = o.m();
    let c = o == o;
    let t = Str(o);
    let g = G<int>();
    let h = g.m();
    let w = fn(x: int) -> int { io::println("in a lambda"); return x; };
    let k = H<int>().m();
  }
  let v = fn(x: int) -> int {
    parallel for i in 0..x { io::println("in its loop"); }
    return x;
  };
}
)");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  const std::string may = "', which a class derived from 'C' may override";
  const std::string prefix = ": error: a 'parallel for' body cannot call '";
  expectErrors(
      r, {(":15:13" + prefix + "C.m" + may).c_str(),
          (":16:13" + prefix + "C.equals" + may).c_str(),
          (":17:13" + prefix + "C.toString" + may).c_str(),
          (":21:13" + prefix +
           "H<int>.m', which a class derived from 'H<int>' may override")
              .c_str(),
          (":24:30" + prefix +
           "::io::println<Str>', which calls '::io::_println', which is not "
           "par-safe")
              .c_str()});
  expectCleanLines(r, {":14:", ":18:", ":19:", ":20:"});
}

// `==` on a struct is its own `equals` when it writes one (Equatable), else
// the runtime's, field by field: what the check follows is that method, or
// its fields' objects.
TEST(Concurrency, ParallelForFollowsWhatEqualityRuns) {
  auto hidden = semaCheck(R"(import ::io;
class C {
  view fn equals(other: Obj) -> bool {
    io::println("from the body");
    return True;
  }
}
struct S { c: C; }
struct T { c: C; }
impl Equatable for T { view fn equals(q: view T) -> bool { return True; } }
fn main() -> int {
  parallel for i in 0..2 {
    let a = S(C()) == S(C());
    let t = (S(C()), 1) != (S(C()), 1);
    let b = T(C()) == T(C()) and (T(C()), 1) == (T(C()), 1);
  }
  return 0;
}
)");
  EXPECT_EQ(hidden.ErrorCount, 2u) << hidden.Diagnostics;
  expectErrors(hidden, {":13:13: error: a 'parallel for' body cannot call "
                        "'C.equals'",
                        ":14:13: error: a 'parallel for' body cannot call "
                        "'C.equals'"});
  auto declared = semaCheck(R"(import ::io;
struct S { x: int; }
impl Equatable for S {
  view fn equals(q: view S) -> bool {
    io::println("run by ==");
    return False;
  }
}
enum E { A, B }
impl Showable for E {
  view fn toString() -> Str {
    io::println("run by Str");
    return "e";
  }
}
fn main() -> int {
  parallel for i in 0..2 {
    let a = S(1) == S(1);
    let b = (S(1), 2) == (S(1), 2);
    let c = Str(E::A);
  }
  return 0;
}
)");
  EXPECT_EQ(declared.ErrorCount, 3u) << declared.Diagnostics;
  expectErrors(declared, {":18:13: error: a 'parallel for' body cannot call "
                          "'S.equals', which calls '::io::println<Str>'",
                          ":19:13: error: a 'parallel for' body cannot call "
                          "'S.equals'",
                          ":20:13: error: a 'parallel for' body cannot call "
                          "'E.toString'"});
}

// An enum's methods (#578) are followed as a struct's are: the body the
// call runs, whatever the receiver is, and its `static fn`s with it.
TEST(Concurrency, ParallelForFollowsAnEnumsMethods) {
  auto r = semaCheck(R"(import ::io;
enum Tag { A, B }
impl Tag {
  view fn shout() -> int { io::println("hi"); return 1; }
  view fn quiet() -> int { return 2; }
  static fn made() -> int { io::println("made"); return 3; }
}
enum Shape { Circle(r: int), Rect(w: int, h: int) }
impl Shape {
  view fn loud() -> int { io::println("loud"); return 4; }
}
fn main() -> int {
  let tags = [Tag::A, Tag::B];
  let s = Shape::Circle(1);
  sums: [int; 2] = [0, 0];
  parallel for i in 0..2 {
    sums[i] = tags[i].quiet();
    sums[i] = tags[i].shout();
    sums[i] = Tag::A.shout();
    sums[i] = Tag::made();
    sums[i] = s.loud();
  }
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  const std::string tail =
      "', which calls '::io::println<Str>', which calls '::io::_println', "
      "which is not par-safe";
  const std::string prefix = ": error: a 'parallel for' body cannot call '";
  expectErrors(r, {(":18:15" + prefix + "Tag.shout" + tail).c_str(),
                   (":19:15" + prefix + "Tag.shout" + tail).c_str(),
                   (":20:15" + prefix + "Tag::made" + tail).c_str(),
                   (":21:15" + prefix + "Shape.loud" + tail).c_str()});
  expectCleanLines(r, {":17:"});
}

// A reduction is mentioned nowhere else in its body, and takes one kind of
// operation, also in the loops around the one it is written in.
TEST(Concurrency, ParallelForReductionsAreOnlyAccumulated) {
  auto r = semaCheck(R"(fn main() -> int {
  s = 0;
  parallel for i in 0..4 {
    if s > 10 { continue; }
    s += 1;
  }
  t = 0;
  parallel for i in 0..4 {
    t += t;
  }
  u = 1;
  parallel for i in 0..4 {
    u += 1;
    u *= 2;
  }
  v = 0;
  parallel for i in 0..4 {
    let a = v;
    parallel for j in 0..4 { v += 1; }
  }
  w = 1;
  parallel for i in 0..4 {
    w *= 2;
    parallel for j in 0..4 { w += 1; }
  }
  return s + t + u + v + w;
}
)");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  const std::string read =
      "is a reduction of this 'parallel for' and cannot be read in its body: "
      "an iteration sees only part of it";
  const std::string other =
      "is a reduction of this 'parallel for' by another operation: '+=' and "
      "'-=' combine with each other, '*=' with itself";
  expectErrors(r, {(":4:8: error: 's' " + read).c_str(),
                   (":9:10: error: 't' " + read).c_str(),
                   (":14:5: error: 'u' " + other).c_str(),
                   (":18:13: error: 'v' " + read).c_str(),
                   (":24:30: error: 'w' " + other).c_str()});
  auto fine = semaCheck(R"(fn main() -> int {
  p = 1;
  parallel for i in 0..4 { p = p * 2; }
  s = 0;
  parallel for i in 0..4 {
    s += i;
    s -= 1;
    x = 0;
    parallel for j in 0..4 {
      s += j;
      x += j;
    }
    let y = x;
  }
  return s;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// A function whose result is inferred has its body checked where it is
// first used: as a body of its own, whatever loop or lock that is in; and a
// lambda's own loop is its own, in a `lock` block too.
TEST(Concurrency, ABodyCheckedAtItsFirstUseIsItsOwn) {
  auto r = semaCheck(R"(class C { x: int; }
fn sq(x) => x * x;
fn same<T is Copyable>(x: T) => x;
fn twice(x) => x + x;
fn main() -> int {
  s = 0;
  parallel for i in 0..4 { s += sq(i) + same(i); }
  let c: mutex = C(0);
  parallel for i in 0..2 {
    lock c as v: inout {
      v.x = twice(1);
      let f = fn(x: int) -> int {
        for k in 0..x { if k == 1 { break; } else { continue; } }
        return x;
      };
    }
  }
  return s;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A `continue` before it means a statement does not run on every iteration.
TEST(Concurrency, ParallelForAtomicWarningComesBeforeAContinue) {
  auto skipped = semaCheck(R"(fn main() -> int {
  hits: atomic int = 0;
  parallel for i in 0..10 {
    if i % 10 != 0 { continue; }
    hits += 1;
  }
  return 0;
}
)");
  EXPECT_TRUE(skipped.Ok) << skipped.Diagnostics;
  EXPECT_EQ(skipped.Diagnostics.find("warning:"), std::string::npos)
      << skipped.Diagnostics;
  auto every = semaCheck(R"(fn main() -> int {
  hits: atomic int = 0;
  parallel for i in 0..10 {
    hits += 1;
    if i % 10 != 0 { continue; }
  }
  return 0;
}
)");
  EXPECT_TRUE(every.Ok) << every.Diagnostics;
  EXPECT_NE(every.Diagnostics.find(":4:5: warning: 'hits' changes on every "
                                   "iteration"),
            std::string::npos)
      << every.Diagnostics;
}

// An instantiation of a generic `async fn` is `async`.
TEST(Concurrency, AGenericAsyncFunctionStartsATask) {
  auto r = semaCheck(R"(async fn t<T is Copyable>(x: T) -> int { return 1; }
fn main() -> int {
  parallel for i in 0..2 {
    let a = t(i);
  }
  return 0;
}
)");
  expectErrors(r, {":4:13: error: a task cannot be started in a 'parallel "
                   "for' body"});
}

// What the enclosing function holds changes only by a reduction, or in an
// array through a subscript that is the variable of each loop it is outside
// of: not through a field, an `inout` argument or local, a struct's changing
// method, a destructuring or a `move`.
TEST(Concurrency, ParallelForRefusesWritesToWhatTheFunctionHolds) {
  auto r = semaCheck(R"(struct P { x: int; }
impl P { fn bump() { self.x = self.x + 1; } }
fn nudge(v: inout int) { v += 1; }
fn fill(v: inout [int]) { v[0] = 1; }
fn main() -> int {
  p = P(0);
  x = 0;
  ys = [0; 4];
  ps = [P(0), P(0)];
  a = 0;
  b = 0;
  parallel for i in 0..2 {
    p.x += 1;
    nudge(x);
    r: inout = x;
    nudge(ys[0]);
    fill(ys);
    p.bump();
    ps[0].x = 1;
    a, b = (i, i);
    let m = move p;
  }
  return 0;
}
)");
  const std::string only =
      "in a 'parallel for' body: what the enclosing function holds changes "
      "only by a reduction of a variable, or at the loop's variable in an "
      "array";
  const std::string index = "in a 'parallel for' body at an index other than "
                            "the loop's variable 'i': two iterations could "
                            "write one element";
  EXPECT_EQ(r.ErrorCount, 10u) << r.Diagnostics;
  expectErrors(r,
               {(":13:5: error: 'p' is written " + only).c_str(),
                (":14:11: error: 'x' is passed 'inout' " + only).c_str(),
                (":15:5: error: 'x' is bound 'inout' " + only).c_str(),
                (":16:14: error: 'ys' is passed 'inout' " + index).c_str(),
                (":17:10: error: 'ys' is passed 'inout' " + only).c_str(),
                (":18:5: error: 'p' is changed by 'bump' " + only).c_str(),
                (":19:8: error: 'ps' is written " + index).c_str(),
                ":20:5: error: cannot assign to 'a' in a 'parallel for' body",
                ":20:8: error: cannot assign to 'b' in a 'parallel for' body",
                (":21:13: error: 'p' is moved " + only).c_str()});
}

// The index is the loop's variable itself, not a name like it, and of each
// loop the array is outside of; an array it writes is read at that place
// only.  `y[i][j]` and `y[j][i]` both name one element per iteration.
TEST(Concurrency, ParallelForArrayWritesAreAtEachLoopsVariable) {
  auto r = semaCheck(R"(fn main() -> int {
  ys = [0; 8];
  parallel for i in 0..2 {
    parallel for j in 0..8 { ys[j] = 1; }
  }
  parallel for i in 0..2 {
    for i in 0..8 { ys[i] = 1; }
  }
  parallel for i in 1..8 {
    ys[i] = ys[i - 1] + 1;
  }
  v = [0; 8];
  parallel for i in 0..8 {
    w: inout = v;
    w[0] = 1;
  }
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  const std::string index =
      "'ys' is written in a 'parallel for' body at an index other than the "
      "loop's variable 'i': two iterations could write one element";
  expectErrors(r, {(":4:33: error: " + index).c_str(),
                   (":7:24: error: " + index).c_str(),
                   ":10:13: error: 'ys' is written in a 'parallel for' body "
                   "and cannot be read there except at the place written",
                   ":14:5: error: 'v' is bound 'inout'"});
  auto fine = semaCheck(R"(struct P { x: int; }
impl P { fn bump() { self.x = self.x + 1; } }
fn nudge(v: inout int) { v += 1; }
fn main() -> int {
  ys = [0; 4];
  ps = [P(0), P(0), P(0), P(0)];
  parallel for i in 0..4 {
    nudge(ys[i]);
    ps[i].bump();
    ps[i].x = ps[i].x + 1;
    r: inout = ys[i];
    r += 1;
    q = P(0);
    q.x += 1;
    q.bump();
    let n = ys.len();
    ys[i] = ys[i] * 2;
    ys[i] += 1;
  }
  y = [[0; 4]; 4];
  z = [[0; 4]; 4];
  parallel for i in 0..4 {
    parallel for j in 0..4 {
      y[i][j] = i * j;
      z[j][i] = y[i][j] * 0 + z[j][i];
    }
  }
  return y[3][3];
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// A reduction changes its variable all the same: not a `let`, a loop's
// variable, a `view` or a lambda's capture.
TEST(Concurrency, ParallelForReductionIsAnAssignment) {
  auto r = semaCheck(R"(fn f(v: view int) -> int {
  parallel for i in 0..2 { v += 1; }
  return v;
}
fn main() -> int {
  let s = 0;
  parallel for i in 0..2 { s += 1; }
  for k in 0..2 { parallel for i in 0..2 { k += 1; } }
  q = 0;
  let g = fn() -> int {
    parallel for i in 0..2 { q += 1; }
    return 1;
  };
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  expectErrors(r, {":2:28: error: cannot assign to 'view' parameter 'v'",
                   ":7:28: error: 's' is declared with 'let'",
                   ":8:44: error: 'k' is the variable of a 'for' loop",
                   ":11:30: error: cannot assign to 'q': the function "
                   "captures it by copy"});
}

// A derived `clone` runs the clones of the fields.
TEST(Concurrency, ParallelForFollowsADerivedClone) {
  auto r = semaCheck(R"(import ::io;
class Inner { n: int; }
impl Cloneable for Inner {
  view fn clone() -> Inner {
    io::println("clone");
    return Inner(self.n);
  }
}
class Outer { x: Inner; }
impl Cloneable for Outer;
class Plain { x: int; }
impl Cloneable for Plain;
fn main() -> int {
  parallel for i in 0..2 {
    let a = Plain(i).clone();
    let b = Outer(Inner(i)).clone();
  }
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  expectErrors(r, {":16:13: error: a 'parallel for' body cannot call "
                   "'Outer.clone', which calls 'Inner.clone'"});
}

// The clone of an enum or a result runs the clones of its parts, and an
// enum's written one, as a struct's does.  A result held `shared` runs its
// errors' clones, which are unique, and not its value's, which is the same
// object in the clone.
TEST(Concurrency, ParallelForFollowsTheCloneOfAnEnumOrAResult) {
  auto r = semaCheck(R"(import ::io;
class Inner { n: int; }
impl Cloneable for Inner {
  view fn clone() -> Inner {
    io::println("clone");
    return Inner(self.n);
  }
}
struct Bad is Raisable { i: Inner; }
impl Bad { view fn message() -> Str => "bad"; }
enum E { A(i: Inner), B }
class Node { k: int; }
enum W { A(n: Node), B }
impl Cloneable for W {
  view fn clone() -> W {
    io::println("w");
    return W::B;
  }
}
enum P { A(n: int), S(s: Str) }
fn mk(i: int) -> Inner ! Bad { return Inner(i); }
fn sh(i: int) -> shared Inner ! Bad { return Inner(i); }
class Tag is Raisable { n: int; }
impl Tag { view fn message() -> Str => "tag"; }
impl Cloneable for Tag {
  view fn clone() -> Tag {
    io::println("tag");
    return Tag(self.n);
  }
}
fn st(i: int) -> shared Inner ! Tag { return Inner(i); }
class Plain is Cloneable & Raisable { n: int; }
impl Plain { view fn message() -> Str => "plain"; }
fn sp(i: int) -> shared Inner ! Plain { return Inner(i); }
fn main() -> int {
  parallel for i in 0..2 {
    let t = st(i);
    let u = t.clone();
    let v = sp(i);
    let w = v.clone();
    let a = E::A(Inner(i)).clone();
    let b = W::A(Node(i)).clone();
    let c = mk(i).clone();
    let s = sh(i);
    let d = s.clone();
    let p = P::S("x").clone();
  }
  return 0;
}
)");
  const char *calls = "which calls '::io::println<Str>', which calls "
                      "'::io::_println', which is not par-safe";
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  for (const char *at : {":38:13: error: a 'parallel for' body cannot call "
                         "'Tag.clone', ",
                         ":41:13: error: a 'parallel for' body cannot call "
                         "'Inner.clone', ",
                         ":42:13: error: a 'parallel for' body cannot call "
                         "'W.clone', ",
                         ":43:13: error: a 'parallel for' body cannot call "
                         "'Inner.clone', ",
                         ":45:13: error: a 'parallel for' body cannot call "
                         "'Inner.clone', "})
    EXPECT_NE(r.Diagnostics.find(std::string(at) + calls), std::string::npos)
        << at << "\n"
        << r.Diagnostics;
}

// Every `native fn` of `::math` is one a body can call.
TEST(Concurrency, ParallelForCanCallAllOfMath) {
  for (const char *symbol :
       {"sqrt", "pow", "atan2", "fmod", "remainder", "lgamma", "tgamma"})
    EXPECT_TRUE(paykan::sema::isParSafeNative(symbol)) << symbol;
  for (const char *symbol : {"abs", "Paykan_print", "Paykan_println",
                             "Paykan_io_read", "Paykan_io_write", "getenv"})
    EXPECT_FALSE(paykan::sema::isParSafeNative(symbol)) << symbol;
}

// An `atomic` variable of the enclosing function (an `atomic`
// object's field too) changed by a statement of the body itself changes on
// every iteration, which bounces its cache line between cores: a warning,
// not an error, and none for a change under an `if`, a `match` or an inner
// loop, or of an atomic the body declares.
TEST(Concurrency, AnAtomicChangedEveryIterationWarns) {
  auto r = semaCheck(R"(class Stats { served: atomic int; }
fn main() -> int {
  hits: atomic int = 0;
  let st: atomic Stats = Stats(0);
  parallel for i in 0..100 {
    hits += 1;
    st.served += 1;
    hits = 3;
  }
  parallel for i in 0..100 {
    if i % 10 == 0 { hits += 1; st.served += 1; }
    mine: atomic int = 0;
    mine += 1;
    match i { 3 { hits += 1; } _ { } }
    for j in 0..2 { hits += 1; }
  }
  hits += 1;
  return hits;
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
  const std::string every =
      "' changes on every iteration of the 'parallel for': each atomic "
      "operation moves its cache line between cores, at many times a "
      "reduction's cost; ";
  const std::string counts = every + "count in a reduction (a plain "
                                     "variable of the enclosing function, "
                                     "'+='), or change it less often";
  // A store has no reduction to stand in for it.
  const std::string stores = every + "change it less often";
  for (const std::string &diag :
       {":6:5: warning: 'hits" + counts, ":7:5: warning: 'st.served" + counts,
        ":8:5: warning: 'hits" + stores})
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
  EXPECT_EQ(countWarnings(r), 3u) << r.Diagnostics;
}

// A `parallel for` body reaches the cells of the enclosing function's
// values where they stand, as it does an `atomic` variable: a struct's, a
// tuple's, an optional's and those of an array of them, beside their plain
// parts, which it reads, and those of a buffer of cells.  A cell at the
// loop's variable is each iteration's own, so only one changed on every
// iteration at another index, or none, is reported.  A value with a part of
// another kind (a `Str`) is still refused, and so are copying an element,
// writing one at another index, reading one another iteration writes, and
// writing or moving the tuple.
TEST(Concurrency, AParallelForReachesTheCellsOfValues) {
  auto r = semaCheck(R"(import ::memory as mem;
struct Counter { hits: atomic int; id: int; }
struct Grid { cells: [atomic int; 4]; scale: int; }
fn bump(c: view atomic int) { c += 1; }
fn sumIds(cs: view [Counter]) -> int {
  s = 0;
  parallel for i in 0..cs.len() { cs[i].hits += 1; s += cs[i].id; }
  return s;
}
fn main() -> int {
  cs = [Counter(0, 10), Counter(5, 20), Counter(9, 30)];
  c: atomic int = 3;
  t = (move c, 4);
  ts: [(atomic int, int); 2] = [(1, 2), (3, 4)];
  g = Grid([0, 0, 0, 0], 2);
  o: Counter? = Counter(1, 2);
  xs = mem::Buffer<atomic int>();
  total = 0;
  parallel for i in 0..3 {
    cs[i].id = cs[i].id + i;
    cs[i].hits += cs[i].id;
    bump(cs[i].hits);
    g.cells[i] += g.scale;
    t.0 += t.1;
    total += ts[1].1;
  }
  parallel for i in 0..3 {
    cs[0].hits += 1;
    ts[i % 2].0 += ts[1 - i % 2].1;
    if i == 0 { t.0 += 1; }
    match o { v: view Counter { v.hits += 1; } None { } }
    bump(xs.at(unsigned(i)));
  }
  parallel for i in 0..3 {
    let old = mem::replace(cs[i], Counter(7, 7));
  }
  gs = [[Counter(0, 1), Counter(0, 2)], [Counter(0, 3), Counter(0, 4)]];
  parallel for i in 0..3 {
    bump(gs[i % 2][1].hits);
    let i = 1;
    cs[i].hits += 1;
  }
  return total + cs[0].hits + ts[0].0 + g.cells[1];
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  const std::string every =
      "' changes on every iteration of the 'parallel for': each atomic "
      "operation moves its cache line between cores, at many times a "
      "reduction's cost; ";
  // The last is at a local named like the loop's variable, the same cell
  // on every iteration.
  for (const std::string &diag :
       {":24:5: warning: 't.0" + every + "count in a reduction",
        ":28:5: warning: 'cs[0].hits" + every + "count in a reduction",
        ":29:5: warning: 'ts[...].0" + every + "count in a reduction",
        ":41:5: warning: 'cs[i].hits" + every + "count in a reduction"})
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
  EXPECT_EQ(countWarnings(r), 4u) << r.Diagnostics;

  auto bad = semaCheck(R"(struct Named { hits: atomic int; name: Str; }
struct Counter { hits: atomic int; id: int; }
fn main() -> int {
  ns = [Named(0, "a"), Named(1, "b")];
  cs = [Counter(0, 1), Counter(1, 2)];
  nt = (Named(0, "a"), 1);
  c: atomic int = 3;
  t = (move c, 4);
  parallel for i in 0..2 {
    ns[i].hits += 1;
    nt.1 += 0;
  }
  parallel for i in 0..2 {
    let k = cs[i];
  }
  parallel for i in 0..2 {
    cs[1 - i].id = 5;
  }
  parallel for i in 0..2 {
    cs[i].id = 5;
    if i == 0 { cs[0].hits += 1; }
  }
  parallel for i in 0..2 {
    t.1 = 5;
    let u = move t;
  }
  return 0;
})");
  EXPECT_EQ(bad.ErrorCount, 7u) << bad.Diagnostics;
  expectErrors(
      bad,
      {":10:5: error: 'ns' (a '[Named; 2]') cannot be used in a 'parallel for' "
       "body: an iteration uses only values, arrays of values and 'atomic' "
       "variables of the enclosing function",
       ":11:5: error: 'nt' (a '(Named, int)') cannot be used in a 'parallel "
       "for' body",
       ":14:5: error: cannot copy 'cs[i]': 'Counter' holds move-only field "
       "'hits' ('atomic int')",
       ":17:8: error: 'cs' is written in a 'parallel for' body at an index "
       "other than the loop's variable 'i': two iterations could write one "
       "element",
       ":21:17: error: 'cs' is written in a 'parallel for' body and cannot be "
       "read there except at the place written",
       ":24:5: error: cannot assign to element '.1' of type '(atomic int, "
       "int)': tuples are immutable",
       ":25:13: error: 't' is moved in a 'parallel for' body: what the "
       "enclosing function holds changes only by a reduction of a variable, "
       "or at the loop's variable in an array"});
}

// A cell a tuple's element or a struct's field holds is reached by its
// operations, as a variable's or a class field's is: `t.0 += e` is its add,
// so `t.0 = t.0 * 2` reads and writes it separately, and it is no variable
// to write (`inout`, `compareExchange`'s first argument), its slot holding
// the cell, not the number; a `view` of the number reads it.  A store reads
// a cell through a tuple's element too (`d = ps[d].1`).
TEST(Concurrency, ACellOfATupleOrAStructIsReachedByItsOperations) {
  auto r = semaCheck(R"(struct Counter { hits: atomic int; id: int; }
fn see(n: view int) -> int { return n; }
fn main() -> int {
  c: atomic int = 0;
  t = (move c, 2);
  s = Counter(1, 2);
  p = (Counter(3, 4), 5);
  t.0 += t.1;
  t.0 -= 1;
  s.hits += s.id;
  p.0.hits += p.1;
  return see(s.hits) + see(t.0) + see(p.0.hits);
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(struct Counter { hits: atomic int; id: int; }
fn set(n: inout int) { n = 9; }
fn main() -> int {
  c: atomic int = 0;
  t = (move c, 2);
  s = Counter(1, 2);
  p = (Counter(3, 4), 5);
  d: atomic int = 0;
  t.0 = t.0 * 2;
  p.0.hits = p.0.hits + 1 + 1;
  set(s.hits);
  set(p.0.hits);
  let a = d.compareExchange(s.hits, 5);
  let b = d.compareExchange(t.0, 5);
  ps: [(int, int); 2] = [(1, 2), (3, 4)];
  d = ps[d].1;
  return 0;
})");
  EXPECT_EQ(bad.ErrorCount, 7u) << bad.Diagnostics;
  expectErrors(
      bad,
      {":9:3: error: 't.0' is 'atomic': this operator reads and writes it "
       "separately",
       ":10:3: error: 'p.0.hits' is 'atomic': 'p.0.hits = ...' reads and "
       "writes it separately",
       ":11:7: error: 's.hits' is 'atomic': it has no address and cannot be "
       "passed to 'inout' parameter 'n'",
       ":12:7: error: 'p.0.hits' is 'atomic': it has no address",
       ":13:29: error: 'compareExchange' writes the value it found into its "
       "first argument: it is a variable of type 'int', not a value",
       ":14:29: error: 'compareExchange' writes the value it found",
       ":16:3: error: 'd' is 'atomic': 'd = ...' reads and writes it "
       "separately"});
}

// -- `atomic`

// An `atomic` place holds any number type, `bool` or `char`, as a variable
// or a class field: a read is its value, `=` a store, `+=` and `-=` one
// operation, `exchange(v)` gives the old value and `compareExchange(e, d)`
// a `bool`.  A copy of the place (`let m = n`, an argument, a result,
// `self.f = p` in `__init__`) is a handle to the same cell, so a handle
// passes to an `atomic` parameter and comes back from an `atomic` result;
// any other value makes a new cell.  The `atomic` fields of an
// `atomic` object still change, in a task or a parallel body.
TEST(Concurrency, AtomicPlaces) {
  auto r = semaCheck(
      R"(class Stats { name: Str; served: atomic int; bytes: atomic float; done: atomic bool; }
impl Stats {
  fn __init__(name: Str, served: atomic int) {
    self.name = move name; self.served = served; self.bytes = 0.0; self.done = False;
  }
}
class Box { n: atomic int; }
async fn record(st: atomic Stats, id: int, n: int) -> int {
  for i in 0..n { st.served += 1; st.bytes += 0.5; }
  return id;
}
fn bump(c: view atomic int, by: int) { c += by; }
fn fresh(v: int) -> atomic int { return v; }
fn same(c: atomic int) -> atomic int { return move c; }
fn main() -> int {
  a: atomic i8 = 120;
  a += 10;
  u: atomic u8 = 250;
  u -= 10;
  f: atomic f32 = 1.5;
  f += 0.25;
  b: atomic bool = False;
  let was: bool = b.exchange(True);
  c: atomic char = 'a';
  let old: char = c.exchange('b');
  n: atomic int = 5;
  e0 = 5;
  let swapped: bool = n.compareExchange(e0, 9);
  m = move n;
  m += 1;
  bump(m, 10);
  k = fresh(3);
  k += 1;
  k2 = same(move k);
  k2 -= 1;
  let st: atomic Stats = Stats("s", 1);
  let t1 = record(st, 1, 10);
  let ids = await t1;
  st.done = True;
  bump(st.served, 1);
  let v: int = st.served;
  let box = Box(0);
  box.n += 1;
  let hn: int = box.n;
  let sum = m + k2 + v + hn;
  e1 = 9;
  e2 = 2;
  let r = m.compareExchange(e1, 1) and st.served.compareExchange(e2, 0);
  return sum + ids + (if was or old == 'a' or swapped or r then 1 else 0);
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
}

// A cell is the storage it names: a copy would be a second cell holding
// the value of the first, which counts nothing, so every read of a cell
// place into an owning slot is refused and named with its two ways out --
// `move` for the cell, the number's type for its value.  A borrow reaches
// it where it stands, and a call's new cell is owned already.
TEST(Concurrency, ACellMovesAndIsNeverCopied) {
  auto r = semaCheck(R"(class Box { n: atomic int; }
fn take(c: atomic int) -> int { return c; }
fn bump(c: view atomic int) { c += 1; }
fn fresh(v: int) -> atomic int { return v; }
fn main() -> int {
  n: atomic int = 5;
  m = n;
  take(n);
  let box = Box(0);
  h = box.n;
  bump(n);
  let v: int = n;
  k = fresh(3);
  g = move n;
  return v + take(move g) + take(fresh(1)) + k;
})");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  const std::string ways = "; write 'move n' to transfer it, 'n.clone()' to "
                           "copy it or 'let v: int = n' to take its value";
  expectErrors(
      r, {(":7:3: error: cannot copy 'n' (an 'atomic int')" + ways).c_str(),
          (":8:8: error: cannot copy 'n' (an 'atomic int')" + ways).c_str(),
          ":10:3: error: cannot copy 'box.n' (an 'atomic int'); write 'move "
          "box.n' to take it (which ends 'box'), or write 'box.n.clone()' to "
          "copy it or 'let v: int = box.n' to take its value"});
  // A borrow, a snapshot, a call's new cell and a `move` are every way a
  // cell reaches another name.
  expectCleanLines(r, {":11:", ":12:", ":13:", ":14:", ":15:"});
}

// `let` stops at the cell, as it stops at a class's reference: it fixes
// which cell the name holds -- which nothing changes either way, a later `=`
// being a store -- and `=`, `+=`, `-=`, `exchange` and `compareExchange`
// write what the cell holds.  So they all go through a `let` name, a `let`
// array's elements included, and a `view` borrow that bumps a cell takes a
// `let` one.  A cell field of a `let` object is the object's own and changes
// too, and no `let` cell warns: a counter declared `let` still counts.
TEST(Concurrency, ALetStopsAtTheCell) {
  auto r = semaCheck(R"(class Stats { served: atomic int; }
fn bump(c: view atomic int) { c += 1; }
fn main() -> int {
  let n: atomic int = 1;
  n = 2;
  n += 1;
  n -= 1;
  was = n.exchange(3);
  e = 3; let ok = n.compareExchange(e, 4);
  bump(n);
  let a: [atomic int; 2] = [0; 2];
  a[0] += 1;
  a[1] = 4;
  let w2 = a[1].exchange(6);
  let st = Stats(0);
  st.served += 1;
  let old = st.served.exchange(5);
  let d: atomic int = fresh(2);
  d += 1;
  let k: int = n;
  return n + was + a[0] + st.served + old + d + w2 + k;
}
fn fresh(v: int) -> atomic int { return v; })");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
  EXPECT_EQ(countWarnings(r), 0u) << r.Diagnostics;
}

// An `atomic` field holds an object whose own `atomic` fields are written
// and nothing else of it, whatever root it is reached through: a `mutable`
// holder does not make the rest of the object writable, as a `shared
// mutable` field's holder does.  Its cells are written through any root.
TEST(Concurrency, AnAtomicFieldWritesItsCellsThroughAnyRoot) {
  auto r = semaCheck(R"(class Cache {
  hits: atomic int;
  n: int;
  fn setn(v: int) { self.n = v; }
  view fn read() -> int { return self.n; }
}
class Job { cache: atomic Cache; other: atomic Cache; }
fn main() -> int {
  let c: atomic = Cache(0, 1);
  let f: atomic = Cache(0, 1);
  j = Job(c, f);
  j.cache.hits += 1;
  let seen = j.cache.read();
  j.cache.n = 42;
  j.cache.setn(7);
  j.other.hits += 1;
  let ro = j.other.read();
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  const std::string cells =
      ": error: field 'cache' is an 'atomic Cache', which changes its "
      "'atomic' fields and nothing else; ";
  expectErrors(r, {(":14:3" + cells + "cannot assign to 'j.cache.n'").c_str(),
                   (":15:3" + cells + "'setn' is not a 'view fn'").c_str()});
  // A cell is written through either root, and a `view fn` reads either.
  expectCleanLines(r, {":12:", ":13:", ":16:", ":17:"});
}

// What an `atomic` place refuses: a `Str` (or any reference) inside, a
// struct field (a struct is copied whole), an assignment whose right side
// reads the place (`x = x * 2`, through a call, a conditional, the place
// itself: it would read and write the cell separately), a compound operator
// other than `+=` and `-=`, and a value of another type stored or added.
// `x = x + 1` is `x += 1`, a store of another cell's value is a store.
// An `atomic fn` says in its signature that it writes its object's `atomic`
// fields and nothing else, so an `atomic` receiver calls it wherever the
// class comes from, where a plain `fn` of the same class is refused.  The
// fact lives in the module's interface: it used to be read out of the
// method's body, which an importer has not, so the marker is what carries
// it across an import.
TEST(Concurrency, AnAtomicReceiverCallsAnAtomicFnOfAnImportedClass) {
  auto dir = tempDir() / "atomic_fn_modules";
  std::filesystem::remove_all(dir);
  writeModule(dir, "meter.pkn",
              "class Meter { ticks: atomic int; n: int; }\n"
              "impl Meter {\n"
              "  atomic fn tick() -> int { self.ticks += 1; "
              "return self.ticks; }\n"
              "  view fn read() -> int { return self.ticks; }\n"
              "  fn setn(v: int) { self.n = v; }\n"
              "}\n");
  auto r = semaCheckPath(writeModule(dir, "main.pkn", R"(import meter;
fn audit(x: atomic meter::Meter) -> int {
  x.tick();
  x.setn(1);
  return x.read();
}
fn main() -> int {
  let m: atomic = meter::Meter(0, 0);
  m.tick();
  m.setn(1);
  return audit(m) + m.read();
})"));
  const std::string plain =
      " is an 'atomic Meter', which changes its 'atomic' fields and nothing "
      "else; 'setn' is not a 'view fn'";
  expectErrors(r, {(":4:3: error: 'x'" + plain).c_str(),
                   (":10:3: error: 'm'" + plain).c_str()});
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  // The `atomic fn` and the `view fn` are both called on an `atomic`.
  expectCleanLines(r, {":3:", ":5:", ":9:", ":11:"});
  std::filesystem::remove_all(dir);
}

// A `view fn` writes nothing of its object, its cells included: the marker
// for writing them is `atomic fn`, and the two are never both.  An
// initializer, an override that does not match, a free function and a
// struct's method cannot be one.
TEST(Concurrency, AnAtomicFnIsWhereACellOfSelfIsWritten) {
  auto view = semaCheck(R"(class Stats {
  served: atomic int;
  view fn bump() { self.served += 1; }
})");
  expectErrors(view, {":3:20: error: 'self.served' is a cell of a 'view fn''s "
                      "object, and a 'view fn' writes nothing of it: declare "
                      "an 'atomic fn' to write its object's 'atomic' fields"});

  // An element of a cell array and a cell part of a tuple are the object's
  // cells too, stored to, added to or exchanged; reading and cloning them
  // write nothing.
  auto parts = semaCheck(R"(class Stats {
  hits: [atomic int; 3];
  pair: (atomic int, int);
  view fn peek() -> int { return self.hits[1] + self.pair.0; }
  view fn a() { self.hits[0] = 1; }
  view fn b() { self.hits[1] += 2; }
  view fn c() -> int { return self.hits[2].exchange(5); }
  view fn d() -> bool { e = 0; return self.hits[2].compareExchange(e, 5); }
  view fn f() -> int { return self.pair.0.exchange(3); }
  view fn g() -> [atomic int; 3] { return self.hits.clone(); }
  atomic fn h() -> int {
    self.hits[0] += 1;
    return self.hits[2].exchange(4) + self.pair.0.exchange(1);
  }
})");
  const std::string ofView = "' is a cell of a 'view fn''s object, and a "
                             "'view fn' writes nothing of it: declare an "
                             "'atomic fn' to write its object's 'atomic' "
                             "fields";
  expectErrors(parts, {(":5:17: error: 'self.hits[0]" + ofView).c_str(),
                       (":6:17: error: 'self.hits[1]" + ofView).c_str(),
                       (":7:31: error: 'self.hits[2]" + ofView).c_str(),
                       (":8:39: error: 'self.hits[2]" + ofView).c_str(),
                       (":9:31: error: 'self.pair.0" + ofView).c_str()});
  EXPECT_EQ(parts.ErrorCount, 5u) << parts.Diagnostics;
  expectCleanLines(parts, {":4:", ":10:", ":12:", ":13:"});

  auto both = semaCheck(R"(class Stats {
  served: atomic int;
  atomic view fn bump() { self.served += 1; }
})");
  expectErrors(both, {"error: a method is an 'atomic fn' or a 'view fn', not "
                      "both: a 'view fn' writes nothing, its object's "
                      "'atomic' fields included"});

  auto free = semaCheck(R"(atomic fn tick() -> int { return 1; }
fn main() -> int { return tick(); })");
  expectErrors(free, {"error: only a method can be an 'atomic fn': 'tick' is "
                      "a free function, with no 'self'"});

  auto init = semaCheck(R"(class Stats { served: atomic int; }
impl Stats { atomic fn __init__() { self.served = 0; } })");
  expectErrors(init, {"error: '__init__' cannot be an 'atomic fn': it sets up "
                      "every field of 'self', not its 'atomic' ones alone"});

  auto strct = semaCheck(R"(struct Pair { a: int; }
impl Pair { atomic fn bump() { self.a = 1; } })");
  expectErrors(strct, {"error: a struct's method cannot be an 'atomic fn': "
                       "its 'self' is the receiver's storage, a value, which "
                       "is never frozen"});

  auto over = semaCheck(R"(class Base {
  served: atomic int;
  atomic fn bump() { self.served += 1; }
}
class Sub extn Base {
  fn bump() { self.served += 1; }
})");
  expectErrors(over, {"error: override of 'bump' must be an 'atomic fn', like "
                      "the method it overrides (a call of either takes its "
                      "receiver as the overridden method says)"});
}

// A method calls on its object only what needs no more of it than it has:
// a `view fn` writes nothing of it, an `atomic fn` its cells alone, and
// only a `shared fn` or a `shared view fn` hands it on, each as its own
// form.  So a `view fn` calls `view fn`s, an `atomic fn` `view fn`s and
// `atomic fn`s, a plain `fn` those and plain ones, a `shared fn` all but a
// `shared view fn` (a `shared mutable` reference is never a `shared` one),
// and a `shared view fn` `view fn`s and `shared view fn`s.
TEST(Concurrency, AMethodCallsOnItsObjectWhatItsKindAllows) {
  auto r = semaCheck(R"(class C {
  n: atomic int;
  fn p() { }
  view fn v() { }
  atomic fn a() { self.n += 1; }
  shared fn s() { }
  shared view fn sv() { }
  fn p1() { self.p(); self.v(); self.a(); }
  fn p2() { self.s(); }
  fn p3() { self.sv(); }
  view fn v1() { self.v(); }
  view fn v2() { self.p(); }
  view fn v3() { self.a(); }
  view fn v4() { self.s(); }
  view fn v5() { self.sv(); }
  atomic fn a1() { self.v(); self.a(); }
  atomic fn a2() { self.p(); }
  atomic fn a3() { self.s(); }
  atomic fn a4() { self.sv(); }
  shared fn s1() { self.p(); self.v(); self.a(); self.s(); }
  shared fn s2() { self.sv(); }
  shared view fn w1() { self.v(); self.sv(); }
  shared view fn w2() { self.p(); }
  shared view fn w3() { self.a(); }
  shared view fn w4() { self.s(); }
})");
  const std::string shared = "' is a 'shared fn', which takes its receiver "
                             "as a 'shared mutable C'; 'self' is ";
  const std::string sharedView = "' is a 'shared view fn', which takes its "
                                 "receiver as a 'shared C'; 'self' is ";
  const std::string cells = "', its 'atomic' fields included; 'a' is an "
                            "'atomic fn'";
  const std::string atomicSelf = "error: 'self' is an 'atomic C', which "
                                 "changes its 'atomic' fields and nothing "
                                 "else; 'p' is not a 'view fn'";
  expectErrors(
      r, {(":9:13: error: 's" + shared +
           "borrowed in 'p2': make it a 'shared "
           "fn' too")
              .c_str(),
          (":10:13: error: 'sv" + sharedView +
           "borrowed in 'p3': make it a 'shared view fn' too")
              .c_str(),
          ":12:18: error: 'self' is read-only in 'view fn v2'; 'p' is not a "
          "'view fn'",
          (":13:18: error: 'self' is read-only in 'view fn v3" + cells).c_str(),
          (":14:18: error: 's" + shared +
           "borrowed in 'v4': make it a 'shared "
           "fn' too")
              .c_str(),
          (":15:18: error: 'sv" + sharedView +
           "borrowed in 'v5': make it a 'shared view fn' too")
              .c_str(),
          (":17:20: " + atomicSelf).c_str(),
          (":18:20: error: 's" + shared +
           "borrowed in 'a3': make it a 'shared "
           "fn' too")
              .c_str(),
          (":19:20: error: 'sv" + sharedView +
           "borrowed in 'a4': make it a 'shared view fn' too")
              .c_str(),
          (":21:20: error: 'sv" + sharedView + "a 'shared mutable C' here")
              .c_str(),
          ":23:25: error: 'self' is read-only in 'view fn w2'; 'p' is not a "
          "'view fn'",
          (":24:25: error: 'self' is read-only in 'view fn w3" + cells).c_str(),
          ":25:25: error: 's' is a 'shared fn', which takes its receiver as a "
          "'shared mutable C'; 'self' is a 'shared C' here"});
  EXPECT_EQ(r.ErrorCount, 13u) << r.Diagnostics;
  // What each kind calls is accepted, all on one line.
  expectCleanLines(r, {":8:", ":11:", ":16:", ":20:", ":22:"});
}

// A `view fn` writes none of its object's cells by a call either: no
// `atomic fn` on the object or a part of it (through a conditional too),
// and no cell, or value holding cells, lent to a `view` parameter, whose
// operations write it.  A number made into a new cell is none of the
// object's, a call inferring its `T` takes the number, and another
// object's cells are its own; an `atomic fn` lends its object's.
TEST(Concurrency, AViewFnWritesNoCellOfItsObjectByACall) {
  auto r = semaCheck(R"(struct P { c: atomic int; }
fn add(c: view atomic int) { c += 1; }
fn total(a: view [atomic int]) -> int { return a[0]; }
fn whole(p: view P) -> int { return p.c; }
fn slot(s: view atomic int?) -> int { return 0; }
fn show<T>(x: view T) -> int { return 1; }
class Node {
  n: atomic int;
  atomic fn up() { self.n += 1; }
}
class Stats {
  one: atomic int;
  k: int;
  hits: [atomic int; 2];
  p: P;
  oc: atomic int?;
  child: Node;
  atomic fn up() { self.one += 1; }
  view fn a(o: view Stats, c: bool) { (if c then self else o).up(); }
  view fn b() { self.child.up(); }
  view fn c(f: (view atomic int) -> void) { f(self.one); }
  view fn d() -> int { add(self.hits[1]); return total(self.hits); }
  view fn e() -> int { return whole(self.p) + slot(self.oc); }
  view fn f(o: view Stats, n: Node) { add(self.k); o.up(); add(o.one); n.up(); }
  view fn g() -> int { return show(self.one) + self.one + self.hits[0]; }
  atomic fn h() -> int { add(self.one); self.child.up(); return total(self.hits) + whole(self.p); }
})");
  const std::string lent = " of a 'view fn''s object, and a 'view fn' "
                           "writes nothing of it: 'view' parameter ";
  const std::string upOf = "', its 'atomic' fields included; 'up' is an "
                           "'atomic fn'";
  expectErrors(
      r, {(":19:39: error: 'self' is read-only in 'view fn a" + upOf).c_str(),
          (":20:17: error: 'self' is read-only in 'view fn b" + upOf).c_str(),
          (":21:47: error: 'self.one' is a cell" + lent +
           "'1' of 'f' can write it; declare an 'atomic fn' to lend it")
              .c_str(),
          (":22:28: error: 'self.hits[1]' is a cell" + lent +
           "'c' of 'add' can write it; declare an 'atomic fn' to lend it")
              .c_str(),
          (":22:56: error: 'self.hits' holds cells" + lent +
           "'a' of 'total' can write them; declare an 'atomic fn' to lend them")
              .c_str(),
          (":23:37: error: 'self.p' holds cells" + lent +
           "'p' of 'whole' can write them; declare an 'atomic fn' to lend them")
              .c_str(),
          (":23:52: error: 'self.oc' is a cell" + lent +
           "'s' of 'slot' can write it; declare an 'atomic fn' to lend it")
              .c_str()});
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  expectCleanLines(r, {":24:", ":25:", ":26:"});

  // A tuple and a variant hold their cells in their own storage too.
  auto parts = semaCheck(R"(enum Slot { Empty, Held(c: atomic int) }
fn tp(t: view (atomic int, int)) -> int { return t.1; }
fn sp(s: view Slot) -> int { return 0; }
class Stats {
  pair: (atomic int, int);
  slot: Slot;
  view fn a() -> int { return tp(self.pair) + sp(self.slot); }
})");
  expectErrors(parts,
               {(":7:34: error: 'self.pair' holds cells" + lent +
                 "'t' of 'tp' can write them; declare an 'atomic fn' to lend "
                 "them")
                    .c_str(),
                (":7:50: error: 'self.slot' holds cells" + lent +
                 "'s' of 'sp' can write them; declare an 'atomic fn' to lend "
                 "them")
                    .c_str()});
  EXPECT_EQ(parts.ErrorCount, 2u) << parts.Diagnostics;
}

TEST(Concurrency, AtomicRules) {
  auto r = semaCheck(R"(class Box { n: atomic int; }
struct P { c: atomic int; }
fn double(n: int) -> int { return n * 2; }
fn main() -> int {
  hits: atomic int = 0;
  hits = hits * 2 + 1;
  hits *= 2;
  hits /= 2;
  let s: atomic Str = "a";
  let b = Box(0);
  b.n = 2 * b.n;
  b.n = double(b.n);
  b.n = b.n;
  hits = double(hits);
  hits = if hits > 0 then 1 else 2;
  hits = hits;
  hits += 1.5;
  hits = 1.5;
  hits -= 1.5;
  b.n = b.n + 1;
  hits = hits + 1;
  hits = b.n;
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 12u) << r.Diagnostics;
  const std::string separately =
      "' is 'atomic': this operator reads and writes it separately; its "
      "atomic operations are '+=', '-=', 'exchange' and 'compareExchange'";
  const std::string hitsReads =
      ": error: 'hits' is 'atomic': 'hits = ...' reads and writes it "
      "separately; write 'hits += e', or use 'exchange' or 'compareExchange'";
  const std::string bnReads =
      ": error: 'b.n' is 'atomic': 'b.n = ...' reads and writes it "
      "separately; write 'b.n += e', or use 'exchange' or 'compareExchange'";
  // NOLINTBEGIN(bugprone-suspicious-missing-comma)
  expectErrors(r,
               {(":6:3" + hitsReads).c_str(),
                (":7:3: error: 'hits" + separately).c_str(),
                (":8:3: error: 'hits" + separately).c_str(),
                (":11:3" + bnReads).c_str(), (":12:3" + bnReads).c_str(),
                (":13:3" + bnReads).c_str(), (":14:3" + hitsReads).c_str(),
                (":15:3" + hitsReads).c_str(), (":16:3" + hitsReads).c_str(),
                ":17:3: error: cannot add a 'float' to 'hits', an 'atomic int'",
                ":18:3: error: cannot store a 'float' in 'hits', an 'atomic "
                "int'",
                ":19:3: error: cannot add a 'float' to 'hits', an 'atomic "
                "int'"});
  // NOLINTEND(bugprone-suspicious-missing-comma)
  expectCleanLines(r, {":2:", ":9:", ":20:", ":21:", ":22:"});
}

// `+=` and `-=` add, so a cell has them where the number it holds does: a
// `bool` or a `char` has no arithmetic in a cell either, and its operations
// are named without them.  A variable, a field and an element are one
// check.
TEST(Concurrency, ACellHasTheArithmeticOfWhatItHolds) {
  auto r = semaCheck(R"(class Box { flag: atomic bool; }
fn main() -> int {
  seen: [atomic bool; 4] = [False; 4];
  seen[0] += True;
  let b = Box(False);
  b.flag += True;
  c: atomic char = 'a';
  c -= 'b';
  c *= 'b';
  n: atomic int = 1;
  n += 5;
  n -= 2;
  f: atomic f32 = 1.5;
  f += 0.25;
  b.flag = True;
  let was = c.exchange('q');
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  const std::string noArith =
      " has no arithmetic, so neither '+=' nor '-='; its atomic operations "
      "are '=', 'exchange' and 'compareExchange'";
  // NOLINTBEGIN(bugprone-suspicious-missing-comma)
  expectErrors(
      r,
      {(":4:3: error: 'seen[0]' is an 'atomic bool': 'bool'" + noArith).c_str(),
       (":6:3: error: 'b.flag' is an 'atomic bool': 'bool'" + noArith).c_str(),
       (":8:3: error: 'c' is an 'atomic char': 'char'" + noArith).c_str(),
       ":9:3: error: 'c' is 'atomic': this operator reads and writes it "
       "separately; its atomic operations are '=', 'exchange' and "
       "'compareExchange'"});
  // NOLINTEND(bugprone-suspicious-missing-comma)
  // A number keeps its arithmetic, and a store and `exchange` are every
  // cell's.
  expectCleanLines(r, {":11:", ":12:", ":14:", ":15:", ":16:"});
}

// `exchange` and `compareExchange` are the only methods of an atomic place:
// `exchange` takes one argument and gives the old value, `compareExchange`
// takes two and gives a `bool`, each argument of the cell's type.
TEST(Concurrency, ExchangeAndCompareExchange) {
  auto r = semaCheck(R"(class Box { n: atomic int; }
fn main() -> int {
  hits: atomic int = 0;
  let b = Box(0);
  ei = 1; ef = 1.0;
  let x = hits.load();
  b.n.compareExchange(1);
  b.n.exchange(1, 2);
  let r: int = hits.compareExchange(ei, 2);
  let e: bool = hits.exchange(5);
  let t = hits.exchange("s");
  let u = hits.compareExchange(ei, True);
  f: atomic float = 1.0;
  let w: bool = f.compareExchange(ef, 2.0);
  let lit = hits.compareExchange(1, 2);
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 8u) << r.Diagnostics;
  expectErrors(
      r, {":6:11: error: 'atomic int' has no method 'load': an atomic place "
          "has 'exchange(v)', 'compareExchange(expected, desired)' and "
          "'clone()'",
          ":7:3: error: method 'compareExchange' expects 2 argument(s), got 1",
          ":8:3: error: method 'exchange' expects 1 argument(s), got 2",
          ":9:3: error: initializer of type 'bool' does not match declared "
          "type 'int' for variable 'r'",
          ":10:3: error: initializer of type 'int' does not match declared "
          "type 'bool' for variable 'e'",
          ":11:25: error: argument 1 of 'exchange' has type 'Str', expected "
          "'int'",
          ":12:36: error: argument 2 of 'compareExchange' has type 'bool', "
          "expected 'int'",
          ":15:34: error: 'compareExchange' writes the value it found into "
          "its first argument"});
  expectCleanLines(r, {":13:", ":14:"});
}

// An enum whose variants have no fields is a cell's contents: `=`,
// `exchange`, `compareExchange`, `==`, a snapshot by its type and a `view fn`
// (on a cell a call returns too) are the cell's, and a method that writes
// `self`, `+=` and a store of what the cell is read for are not.  An enum
// with fields is no contents, in an array of cells and an optional too, and
// a store to an `atomic bool` of what it reads offers no `+=`.
TEST(Concurrency, AnEnumWithoutFieldsIsACellsContents) {
  auto r = semaCheck(R"(enum Tag { Idle, Busy }
impl Tag {
  view fn num() -> int { match self { Idle { return 1; } Busy { return 2; } } }
  fn flip() { match self { Idle { self = Tag::Busy; } Busy { self = Tag::Idle; } } }
}
enum Shape { Dot, Circle(r: int) }
class Job { state: atomic Tag; }
fn mk() -> Job { return Job(Tag::Busy); }
fn main() -> int {
  t: atomic Tag = Tag::Idle;
  t = Tag::Busy;
  let was = t.exchange(Tag::Idle);
  e = Tag::Idle;
  let ok = t.compareExchange(e, Tag::Busy);
  let n = t.num() + mk().state.num();
  let snap: Tag = t;
  let same = t == Tag::Busy;
  t.flip();
  t += Tag::Busy;
  t = if t == Tag::Idle then Tag::Busy else Tag::Idle;
  j = Job(Tag::Idle);
  j.state.flip();
  let s: atomic Shape = Shape::Dot;
  let a: [atomic Shape; 2] = [Shape::Dot; 2];
  let o: atomic Shape? = None;
  let c: atomic Tag = t;
  b: atomic bool = False;
  b = not b;
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 9u) << r.Diagnostics;
  const std::string written =
      "', which changes by '=', 'exchange' and 'compareExchange' only, and "
      "'flip' is not a 'view fn'";
  const std::string contents =
      "error: 'atomic' holds a number, a 'bool', a 'char' or an enum whose "
      "variants have no fields, not '";
  const std::string fields = "': its variant 'Circle' has fields";
  // NOLINTBEGIN(bugprone-suspicious-missing-comma)
  expectErrors(
      r,
      {(":18:3: error: 't' is an 'atomic Tag" + written).c_str(),
       ":19:3: error: 't' is an 'atomic Tag': 'Tag' has no arithmetic, so "
       "neither '+=' nor '-='; its atomic operations are '=', 'exchange' and "
       "'compareExchange'",
       ":20:3: error: 't' is 'atomic': 't = ...' reads and writes it "
       "separately; use 'exchange' or 'compareExchange'",
       (":22:3: error: 'j.state' is an 'atomic Tag" + written).c_str(),
       (":23:3: " + contents + "Shape" + fields).c_str(),
       (":24:3: " + contents + "Shape" + fields).c_str(),
       (":25:3: " + contents + "Shape" + fields).c_str(),
       ":26:3: error: cannot copy 't' (an 'atomic Tag'); write 'move t' to "
       "transfer it, 't.clone()' to copy it or 'let v: Tag = t' to take its "
       "value",
       ":28:3: error: 'b' is 'atomic': 'b = ...' reads and writes it "
       "separately; use 'exchange' or 'compareExchange'"});
  // NOLINTEND(bugprone-suspicious-missing-comma)
  expectCleanLines(r, {":10:", ":11:", ":12:", ":13:", ":14:", ":15:", ":16:",
                       ":17:", ":21:", ":27:"});
}

// -- `mutex`

// A `mutex` cell is made where a unique object flows into a `mutex`
// slot (a variable, a parameter, a field, a result); its handle copies
// into tasks, variables and parallel bodies, and its contents are reached
// in a `lock` block: `inout` to change them, `view` to read.
TEST(Concurrency, MutexCells) {
  auto r = semaCheck(R"(class Counts { hits: [int; 16]; total: int; }
class Holder { cell: mutex Counts; }
async fn record(counts: mutex Counts, id: int, n: int) -> int {
  for i in 0..n {
    lock counts as c: inout { c.hits[(id + i) % 16] += 1; c.total += 1; }
  }
  return id;
}
fn total(counts: mutex Counts) -> int {
  sum = 0;
  lock counts as v: view { for i in 0..16 { sum += v.hits[i]; } sum += v.total; }
  return sum;
}
fn make() -> mutex Counts { return Counts([0; 16], 0); }
fn main() -> int {
  let counts: mutex Counts = Counts([0; 16], 0);
  let a = record(counts, 1, 10);
  let b = record(counts, 2, 10);
  let ids = await a + await b;
  let h = Holder(make());
  lock h.cell as c: inout { c.total = 1; }
  let other = counts;
  parallel for i in 0..4 { lock other as c: inout { c.total += 1; } }
  return total(counts) + total(h.cell) + ids;
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
}

// What `mutex` refuses: reaching the contents outside a `lock` block (a
// field read, an element, a compound assignment, an element write), a
// borrow of the cell by a `view` or `inout` parameter, the handle in a
// unique slot; inside a `lock` block, a write through a `view` binding,
// `await`, another `lock`, a `parallel for`, `return`, `break` and
// `continue`; a `lock` of what is not a `mutex`; and a `mutex` of a value
// (the prototype locks objects).
TEST(Concurrency, MutexRules) {
  auto r = semaCheck(R"(class Counts { hits: [int; 16]; total: int; }
async fn ping(n: int) -> int { return n; }
fn look(c: view Counts) -> int { return c.total; }
fn change(c: inout Counts) { c.total = 1; }
fn take(c: Counts) -> int { return c.total; }
fn main() -> int {
  let counts: mutex Counts = Counts([0; 16], 0);
  let t = counts.total;
  let h = counts.hits[0];
  counts.total += 1;
  counts.hits[0] = 1;
  look(counts);
  change(counts);
  take(counts);
  lock counts as c: view {
    c.total = 5;
    c.hits[0] = 1;
    let p = ping(1);
    let r = await p;
    lock counts as d: inout { }
    parallel for i in 0..4 { }
    return 1;
  }
  for i in 0..2 { lock counts as c: inout { break; } }
  for i in 0..2 { lock counts as c: inout { continue; } }
  let n = 3;
  lock n as m: inout { }
  let k: mutex int = 1;
  let o = Counts([0; 16], 0);
  lock o as m: inout { }
  return 0;
})");
  EXPECT_EQ(r.ErrorCount, 18u) << r.Diagnostics;
  const std::string reach = ": error: 'counts' is a 'mutex Counts': reach its "
                            "contents in 'lock counts as "
                            "c: view { }' (or 'inout')";
  const std::string borrowed = ": error: 'counts' is a 'mutex Counts': a "
                               "cell's contents are reached in a "
                               "'lock' block, not borrowed by '";
  const std::string notMutex =
      "' is not a 'mutex': a 'lock' block takes a 'mutex' variable, field or "
      "parameter";
  expectErrors(
      r, {(":8:11" + reach).c_str(), (":9:11" + reach).c_str(),
          (":10:3" + reach).c_str(), (":11:3" + reach).c_str(),
          (":12:8" + borrowed + "view' parameter 'c' of 'look'").c_str(),
          (":13:10" + borrowed + "inout' parameter 'c' of 'change'").c_str(),
          ":14:8: error: cannot store a 'mutex Counts' in parameter 1 of "
          "'take', a unique reference: a 'mutex' cell is stored only "
          "as 'mutex'",
          ":16:5: error: 'c' is a 'view' local; cannot assign to its field "
          "'total'",
          ":17:5: error: 'c' is a 'view' local; cannot assign to its elements",
          ":19:13: error: 'await' cannot be used in a 'lock' block: the task "
          "would wait while it holds the lock",
          ":20:5: error: a 'lock' block cannot hold another 'lock'",
          ":21:14: error: a 'parallel for' cannot run in a 'lock' block",
          ":22:5: error: 'return' cannot leave a 'lock' block",
          ":24:45: error: 'break' cannot leave a 'lock' block",
          ":25:45: error: 'continue' cannot leave a 'lock' block",
          (":27:8: error: 'n" + notMutex).c_str(),
          ":28:3: error: 'mutex' holds an object, not 'int': share it as "
          "'atomic int'",
          (":30:8: error: 'o" + notMutex).c_str()});
}

// -- Heap buffers of the enclosing function

// A `mem::Buffer<T>` of numbers that the enclosing function owns is used
// in a body as an `inout` array is: read at any index (`at`, `get`,
// `len`), written at the loop's variable only (`set`, the index the
// variable or a conversion of it), and never reshaped, since `grow`,
// `reserve` and the rest could move its storage under the other
// iterations.
TEST(Concurrency, ParallelForReadsAndWritesABufferOfTheEnclosingFunction) {
  auto r = semaCheck(R"(import ::memory as mem;
fn main() -> int {
  xs = mem::Buffer<float>();
  ys = mem::Buffer<int>();
  let g = xs.grow(16);
  let h = ys.grow(16);
  s = 0.0;
  parallel for i in 0..16 {
    let u = unsigned<int>(i);
    s += xs.at(u) + xs.at(unsigned<int>(i + 1) % 16) + float<unsigned>(xs.len());
    let a = xs.set(unsigned<int>(i), xs.at(u) + 1.0);
    let b = ys.set(unsigned<int>(i), ys.get(unsigned<int>(15 - i)));
  }
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Concurrency, ParallelForWritesABufferAtTheLoopsVariableOnly) {
  auto r = semaCheck(R"(import ::memory as mem;
fn main() -> int {
  ys = mem::Buffer<float>();
  let g = ys.grow(16);
  parallel for i in 0..16 {
    let a = ys.set(unsigned<int>(i + 1), 1.0);
    let b = ys.set(unsigned<int>(15), 1.0);
    let c = ys.reserve(32);
    let d = ys.grow(1);
    let e = ys.set(unsigned<int>(i), 2.0);
  }
  return 0;
}
)");
  expectErrors(r, {"6:20: error: 'ys' is written in a 'parallel for' body at "
                   "an index other than the loop's variable 'i': two "
                   "iterations could write one element",
                   "7:20: error: 'ys' is written in a 'parallel for' body at "
                   "an index other than the loop's variable 'i'",
                   "8:13: error: 'ys' (a 'Buffer<float>' of the enclosing "
                   "function) is read ('at', 'get', 'len') and written at the "
                   "loop's variable ('set') in a 'parallel for' body; "
                   "'reserve' could move its storage under the other "
                   "iterations",
                   "9:13: error: 'ys' (a 'Buffer<float>' of the enclosing "
                   "function) is read ('at', 'get', 'len') and written at the "
                   "loop's variable ('set') in a 'parallel for' body; 'grow' "
                   "could move its storage under the other iterations"});
  expectCleanLines(r, {":10:"});
}

// A buffer of references stays out of a body, as the references do: its
// elements would be counted from several threads.
TEST(Concurrency, ParallelForRejectsABufferOfReferences) {
  auto r = semaCheck(R"(import ::memory as mem;
class Node { w: int; }
fn main() -> int {
  ns = mem::Buffer<Node>();
  let g = ns.grow(4);
  total = 0;
  parallel for i in 0..4 {
    total += ns.at(unsigned<int>(i)).w;
  }
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("'ns' (a 'Buffer<Node>') cannot be used in a "
                               "'parallel for' body"),
            std::string::npos)
      << r.Diagnostics;
}

// Only `::memory`'s `Buffer` is one: a program's own of the shape, and a
// module's, are structs holding an object, which an iteration does not use.
TEST(Concurrency, ParallelForTakesOnlyTheMemoryModulesBuffer) {
  const std::string decls = "class Thing { n: int; }\n"
                            "struct Buffer<T> { __data: Obj; }\n"
                            "impl Buffer<T> { view fn at(i: unsigned) -> int "
                            "{ return 0; } }\n";
  auto r = semaCheck(decls + R"(fn main() -> int {
  let b = Buffer<int>(Thing(1));
  parallel for i in 0..4 {
    let x = b.at(unsigned(i));
  }
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("'b' (a 'Buffer<int>') cannot be used in a "
                               "'parallel for' body"),
            std::string::npos)
      << r.Diagnostics;
  auto dir = tempDir() / "module_buffer";
  std::filesystem::remove_all(dir);
  writeModule(dir, "buf.pkn",
              decls + "fn mk() -> Buffer<int> => Buffer<int>(Thing(1));\n");
  auto m = semaCheckPath(writeModule(dir, "main.pkn", R"(import buf;
fn main() -> int {
  let b = buf::mk();
  parallel for i in 0..4 {
    let x = b.at(unsigned(i));
  }
  return 0;
}
)"));
  EXPECT_EQ(m.ErrorCount, 1u) << m.Diagnostics;
  EXPECT_NE(m.Diagnostics.find("'b' (a 'Buffer<int>') cannot be used in a "
                               "'parallel for' body"),
            std::string::npos)
      << m.Diagnostics;
  std::filesystem::remove_all(dir);
}

// -- The copy rule on borrowed results and conditionals (#368)

TEST(Concurrency, APartOfAnInoutResultIsAPlace) {
  auto r = semaCheck(R"(
class N { v: int; }
class W { n: N; }
fn f(w: inout W) -> inout W { return w; }
fn g(w: inout W) -> int {
  let x = f(w).n;
  return x.v;
}
fn main() -> int { return 0; }
)");
  expectErrors(r, {":6:3: error: cannot copy 'f(...).n' (a unique 'N')"});
}

TEST(Concurrency, ASharedMethodsReceiverIsNoTemporaryWhenBorrowed) {
  auto r = semaCheck(R"(
import ::collections as cl;
class C { v: int; }
impl C { shared view fn share() -> shared C { return self; } }
class W { c: C; }
fn f(w: inout W) -> inout W { return w; }
fn fromView(l: view cl::List<C>) -> int {
  let s = l.at(0).share();
  return s.v;
}
fn fromInout(w: inout W) -> int {
  let s = f(w).c.share();
  return s.v;
}
fn fromConditional(a: C, b: C, p: bool) -> int {
  let s = (if p then a else b).share();
  return s.v;
}
fn main() -> int { return 0; }
)");
  expectErrors(r,
               {":8:11: error: 'share' is a 'shared view fn', which takes its "
                "receiver as a 'shared C'; 'l.at(...)' is a 'C'",
                ":12:11: error: 'share' is a 'shared view fn', which takes its "
                "receiver as a 'shared C'; 'f(...).c' is a 'C'",
                "'a' is a 'C'", "'b' is a 'C'"});
}

TEST(Concurrency, ASharedMethodOnATemporaryOrASharedBranchIsAccepted) {
  auto r = semaCheck(R"(
class C { v: int; }
impl C { shared view fn share() -> shared C { return self; } }
fn g(a: shared C, b: shared C, p: bool) -> int {
  let s = (if p then a else b).share();
  let t = C(1).share();
  return s.v + t.v;
}
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Concurrency, AFieldIsNotMovedOutThroughAHandle) {
  auto r = semaCheck(R"(
class N { v: int; }
class H { n: N; }
fn f(h: shared mutable H) -> N { return move h.n; }
fn main() -> int { return 0; }
)");
  expectErrors(r,
               {":4:41: error: cannot move 'h.n': 'h' is a 'shared mutable H', "
                "which other references reach; write 'mem::replace(h.n, "
                "v)'"});
}

TEST(Concurrency, APartOfAConditionalIsAPartOfItsBranches) {
  auto r = semaCheck(R"(
class N { v: int; }
class W { c: N; }
impl N { shared view fn share() -> shared N { return self; } }
fn f(w: inout W) -> inout W { return w; }
fn copied(a: W, b: W, p: bool) -> int {
  s = (if p then a else b).c;
  return s.v;
}
fn fromInout(a: inout W, b: inout W, p: bool) -> int {
  let s = (if p then f(a) else f(b)).c;
  return s.v;
}
fn shared1(a: W, b: W, p: bool) -> int {
  let s = (if p then a else b).c.share();
  return s.v;
}
fn main() -> int { return 0; }
)");
  expectErrors(r, {":7:3: error: cannot copy", ":11:3: error: cannot copy",
                   ":15:11: error: 'share' is a 'shared view fn'"});
}

TEST(Concurrency, APartOfAConditionalOfTemporariesIsNoPlace) {
  auto r = semaCheck(R"(
class N { v: int; }
class W { c: N; }
fn mk() -> W { return W(N(1)); }
fn g(p: bool) -> int {
  s = (if p then mk() else mk()).c;
  return s.v;
}
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Concurrency, AViewResultLendsTheFormOfWhatItWasGiven) {
  auto r = semaCheck(R"(
class C { v: int; }
impl C { shared view fn share() -> shared C { return self; } }
fn pick<T>(x: view T) -> view T { return x; }
fn main() -> int {
  a: shared C = C(1);
  let s = pick(a).share();
  return s.v;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Concurrency, AViewResultOfAUniqueArgumentLendsNoShare) {
  auto r = semaCheck(R"(
class C { v: int; }
impl C { shared view fn share() -> shared C { return self; } }
fn pick<T>(x: view T) -> view T { return x; }
fn main() -> int {
  a: C = C(1);
  let s = pick(a).share();
  return s.v;
}
)");
  expectErrors(r, {":7:11: error: 'share' is a 'shared view fn'"});
}

TEST(Concurrency, AnArityErrorInACallOfAMoveOutMethodIsAnErrorAlone) {
  auto r = semaCheck(R"(
class N { v: int; }
class K { v: int; }
impl K { fn t(a: inout N) -> N { return N(1); } }
fn main() -> int {
  k: K = K(1);
  a: [N; 1] = [N(1)];
  let x = k.t(a[0], 1);
  return 0;
}
)");
  expectErrors(r, {"method 't' expects 1 argument(s), got 2"});
}

TEST(Concurrency, APartPastATemporaryHandleIsAPlace) {
  auto r = semaCheck(R"(
class N { v: int; }
impl N { shared view fn me() -> shared N { return self; } }
class H { n: N; }
struct P { n: N; }
class B { p: P; }
fn id(h: shared mutable H) -> shared mutable H { return h; }
fn same(b: shared B) -> shared B { return b; }
fn f(x: P) -> int { return x.n.v; }
fn copied(h: shared mutable H) -> int {
  x: N = id(h).n;
  return x.v;
}
fn shared1(h: shared mutable H) -> int {
  let s = id(h).n.me();
  return s.v;
}
fn byValue(b: shared B) -> int { return f(same(b).p); }
fn main() -> int { return 0; }
)");
  expectErrors(r, {":11:3: error: cannot copy", ":15:11: error: 'me' is a",
                   "error: cannot copy 'same(...).p'"});
}

TEST(Concurrency, AUniqueTemporarysPartIsNoPlace) {
  auto r = semaCheck(R"(
class N { v: int; }
class H { n: N; }
fn mk() -> H { return H(N(1)); }
fn g() -> int {
  x: N = mk().n;
  return x.v;
}
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Concurrency, AViewResultThatMayBeInsideAnArgumentLendsNothing) {
  auto r = semaCheck(R"(
class C { v: int; }
impl C { shared view fn me() -> shared C { return self; } }
class Holder { c: C; }
fn first(l: view Holder, x: view C) -> view C { return l.c; }
fn main() -> int {
  hh = Holder(C(1));
  s: shared C = C(2);
  let k = first(hh, s).me();
  return k.v;
}
)");
  expectErrors(r, {":9:11: error: 'me' is a 'shared view fn'"});
}

// -- arrays of cells (#368): `[atomic int; n]` is n cells, each element a
// cell of its own, as a struct's field is

TEST(Concurrency, AnArrayOfCellsIsUsedByElement) {
  auto r = semaCheck(R"(class C { hits: [atomic int; 2]; }
impl C { fn __init__() { self.hits = [0, 0]; } }
fn total(a: view [atomic int; 2]) -> int { return a[0] + a[1]; }
fn main() -> int {
  a: [atomic int; 2] = [1, 2];
  a[0] = 5;
  a[1] += 1;
  a[1] -= 1;
  let old = a[0].exchange(9);
  e = 9;
  let ok = a[0].compareExchange(e, 1);
  x: int = a[1];
  let c = C();
  c.hits[1] += 1;
  let sum = total(a) + total(c.hits);
  m = move a;
  m[0] += 1;
  return old + x + sum + m[0];
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// An element's cell stands where it is, as a field's does: it is not lent
// by address, a copy of it is refused, and an array of cells is no array of
// the numbers they hold.  The array itself is a value: it is assigned
// whole, a new cell for each element.
TEST(Concurrency, AnArrayOfCellsKeepsEachCellWhereItStands) {
  auto r = semaCheck(R"(fn bump(b: inout bool) { b = True; }
fn cell(b: atomic bool) { }
class C { a: [atomic bool; 4]; }
fn main() -> int {
  seen: [atomic bool; 4] = [False; 4];
  let all: [bool; 4] = seen;
  seen = [True; 4];
  bump(seen[3]);
  cell(seen[3]);
  h = seen[3];
  let n = seen.exchange(True);
  return 0;
}
fn f(c: C) { c.a = [True; 4]; }
)");
  expectErrors(
      r,
      {":6:3: error: initializer of type '[atomic bool; 4]' does not match "
       "declared type '[bool; 4]' for variable 'all'",
       ":8:8: error: 'seen[3]' is 'atomic': it has no address and cannot be "
       "passed to 'inout' parameter 'b'",
       ":9:8: error: cannot copy 'seen[3]' (an 'atomic bool'); an element "
       "stays its container's: write 'seen[3].clone()' to copy it or 'let v: "
       "bool = seen[3]' to take its value",
       ":10:3: error: cannot copy 'seen[3]' (an 'atomic bool'); an element "
       "stays its container's",
       ":11:11: error: '[atomic bool; 4]' has no method 'exchange' with these "
       "arguments"});
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  expectCleanLines(r, {":7:", ":14:"});
}

// An array of handles, `[mutex Node; 2]` or `[atomic Node; 2]`, holds a
// handle in each element: its contents are reached in a `lock` block of the
// element, a frozen object's `atomic` fields are written through it, an
// element is assigned a new handle, and the iterations of a `parallel for`
// reach each element where it stands, as they do a handle variable.  The
// element is what a variable of its type would be, so what it refuses is
// refused, and `atomic mem::Box<[int; 4]>` shares an array whole.
TEST(Concurrency, AnArrayOfHandlesHoldsAHandleInEachElement) {
  auto r = semaCheck(R"(import ::memory as mem;
class Node { v: int; n: atomic int; }
fn look(ms: view [mutex Node]) -> int {
  t = 0;
  lock ms[1] as m: view { t = m.v; }
  return t;
}
fn main() -> int {
  ms: [mutex Node; 2] = [Node(1, 0), Node(2, 0)];
  lock ms[0] as m: inout { m.v += 10; }
  ms[1] = Node(5, 0);
  parallel for i in 0..4 {
    lock ms[i % 2] as m: inout { m.v += 1; }
  }
  fs: [atomic Node; 2] = [Node(1, 0), Node(2, 0)];
  fs[0].n += 1;
  fs[1] = Node(9, 0);
  parallel for i in 0..10 {
    if i % 5 == 0 { fs[1].n += 2; }
  }
  let b: atomic mem::Box<[int; 4]> = mem::Box<[int; 4]>([1, 2, 3, 4]);
  return look(ms) + fs[0].v + b.value()[2];
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(class Node { v: int; n: atomic int; }
struct P { x: int; }
fn main() -> int {
  ms: [mutex Node; 2] = [Node(1, 0), Node(2, 0)];
  let a = ms[0].v;
  fs: [atomic Node; 2] = [Node(1, 0), Node(2, 0)];
  fs[1].v = 3;
  bad: [mutex int; 2] = [1, 2];
  bp: [atomic P; 2] = [P(1), P(2)];
  n: Node = Node(3, 0);
  ms[0] = n;
  return 0;
})");
  EXPECT_EQ(bad.ErrorCount, 5u) << bad.Diagnostics;
  expectErrors(
      bad,
      {":5:11: error: 'ms[0]' is a 'mutex Node': reach its contents in 'lock "
       "ms[0] as c: view { }' (or 'inout')",
       ":7:3: error: element 'fs[1]' is an 'atomic Node', which changes its "
       "'atomic' fields and nothing else; cannot assign to 'fs[1].v'",
       ":8:3: error: 'mutex' holds an object, not 'int': share it as 'atomic "
       "int'",
       ":9:3: error: 'atomic' qualifies a reference; 'P' is a value",
       ":11:3: error: cannot store a 'Node' in an element of 'ms', a 'mutex' "
       "cell: a reference becomes a 'mutex' only by 'move'"});
}

// Numbers make the cells of an array of cells where one is wanted: a
// literal, `[v; 3]` (a cell for each slot), an array of numbers by value, a
// literal holding a moved cell and a number, and an optional of the array.
// Numbers of another type, an array of another length and a cell of another
// type are the mismatches they are elsewhere, and a slice takes an array of
// exactly its element type, as any slice does.
TEST(Concurrency, NumbersMakeTheCellsOfAnArrayOfCells) {
  auto r = semaCheck(R"(fn take(a: [atomic int; 3]) -> int { return a[0]; }
fn look(a: view [atomic int]) -> int { return a[0]; }
fn main() -> int {
  v = 7;
  r: [atomic int; 3] = [v; 3];
  xs: [int; 3] = [1, 2, 3];
  let n = take(xs) + take([4, 5, 6]) + look(r);
  c: atomic int = 1;
  m = [move c, 5];
  m[1] += 1;
  o: [atomic u8; 2]? = [1, 2];
  p: [u8; 2]? = [1, 2];
  return n + r[0] + m[0];
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(fn take(a: [atomic int; 3]) -> int { return a[0]; }
fn look(a: view [atomic int]) -> int { return a[0]; }
fn main() -> int {
  fs: [float; 3] = [1, 2, 3];
  ys: [int; 2] = [1, 2];
  let a = take(fs);
  let b = take(ys);
  xs: [int; 3] = [1, 2, 3];
  let d = look(xs);
  c: atomic int = 1;
  e: atomic float = 1.0;
  m = [move c, move e];
  zs: [atomic int; 2] = [1.5, 2];
  return 0;
})");
  EXPECT_EQ(bad.ErrorCount, 5u) << bad.Diagnostics;
  expectErrors(
      bad,
      {":6:16: error: argument 1 of 'take' has type '[float; 3]', expected "
       "'[atomic int; 3]'",
       ":7:16: error: argument 1 of 'take' has type '[int; 2]', expected "
       "'[atomic int; 3]'",
       ":9:16: error: argument 1 of 'look' has type '[int; 3]', expected "
       "'[atomic int]' (a slice takes a fixed-size array of exactly its "
       "element type)",
       ":12:16: error: array literal has inconsistent element types: 'atomic "
       "int' and 'atomic float'",
       ":13:26: error: array literal element of type 'float' does not match "
       "the element type 'atomic int' of '[atomic int; 2]'"});
}

// A call whose type arguments are inferred takes an array of cells as the
// call with its type arguments written does: lent to a `view [atomic int;
// 2]` parameter, moved into a `T` of an owner instantiated with it, and a
// copy of it into a `T` refused, as any move-only value's is.  `show` names
// the trait the array lacks, and an array of another length is the
// argument's mismatch.
TEST(Concurrency, AnInferredCallTakesAnArrayOfCellsAsItsWrittenFormDoes) {
  auto r = semaCheck(
      R"(fn total<T>(tag: T, c: view [atomic int; 2]) -> int { return c[0] + c[1]; }
fn id<T>(x: T) -> T { return x; }
fn show<T is Showable>(x: view T) -> Str { return x.toString(); }
fn three<T>(tag: T, c: view [atomic int; 3]) -> int { return c[2]; }
class Box<T> { v: T; }
impl Box<T> {
  view fn put<U>(x: T, u: U) -> int { return 1; }
  view fn take<U>(x: U) -> int { return 1; }
}
fn main() -> int {
  a: [atomic int; 2] = [1, 2];
  a2: [atomic int; 2] = [3, 4];
  let b = Box<[atomic int; 2]>(move a2);
  let n = total("t", a) + total(1, a) + b.put(move a, 1);
  c: [atomic int; 2] = [1, 2];
  let z = id(c);
  let s = show(c);
  let m = b.take(c);
  let k = three(1, c);
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  expectErrors(
      r, {":16:14: error: cannot copy 'c': '[atomic int; 2]' holds move-only "
          "elements ('atomic int'); write 'move c' to transfer it, or "
          "'c.clone()' to copy it",
          ":17:11: error: '[atomic int; 2]' does not implement trait "
          "'Showable', which 'show' requires of 'T'",
          ":18:18: error: cannot copy 'c': '[atomic int; 2]' holds move-only "
          "elements ('atomic int')",
          ":19:20: error: argument 2 of 'three<int>' has type '[atomic "
          "int; 2]', expected '[atomic int; 3]'"});
  expectCleanLines(r, {":13:", ":14:"});
}

// A parameter `[atomic T; 3]` given an array of cells takes T from the
// number its cells hold: a cell of another length is the argument's
// mismatch, as `three<int>(a)` gives it, and another argument that makes T
// something else a conflict of the inference.  The T of `Str(first(a))` is
// the cell's, not the `Str` the call flows into.  Neither a cell of one
// value nor an array value, of which the parameter makes a new cell, gives
// T to an `[atomic T; 2]`, as before.
TEST(Concurrency, AnArrayOfCellsParameterTakesItsTFromTheCells) {
  auto r = semaCheck(R"(fn first<T>(c: view [atomic T; 2]) -> T { return c[0]; }
fn three<T>(c: view [atomic T; 3]) -> T { return c[0]; }
fn fill<T>(c: view [atomic T; 2], v: T) -> int { c[0] = v; return 1; }
fn main() -> int {
  a: [atomic int; 2] = [7, 8];
  n: atomic int = 3;
  vals: [int; 2] = [7, 8];
  let x = three(a);
  let y = fill(a, 1.5);
  let z = first(n);
  let w = first(vals);
  let s = Str(first(a)) + Str(fill(a, 2));
  return 0;
}
)");
  // An array value gives T as a cell does (#435): `first(vals)` is
  // `first<int>`, which makes a new cell of it.
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  expectErrors(
      r,
      {":8:17: error: argument 1 of 'three<int>' has type '[atomic int; 2]', "
       "expected '[atomic int; 3]'",
       ":9:11: error: cannot infer type parameter 'T' of 'fill': deduced "
       "as both 'int' and 'float'",
       ":10:11: error: cannot infer type parameter 'T' of 'first' from the "
       "call arguments"});
  expectCleanLines(r, {":11:", ":12:"});
}

// A call that takes its T from an array of cells, through an `[atomic T;
// 2]` parameter, is typed after the other operand of `==` or `!=`, as
// when nothing gave it T, so a left operand that needs the other's type
// has none to take, as before.  The left one runs first, so a use on the
// right of what it moved is an error, whichever is typed first: the moves
// are checked in the order the operands run (MovesInRunOrder).
TEST(Concurrency, ACallTakingItsTFromACellIsCheckedAfterTheLeftOperand) {
  auto r = semaCheck(R"(enum Maybe<T> { Just(value: T), Nothing }
class H { cells: [atomic int; 2]; }
fn first<T>(c: [atomic T; 2]) -> T { return c[1]; }
fn firstM<T>(c: [atomic T; 2]) -> Maybe<T> { return Maybe::Just(c[1]); }
fn conv<U>(h: H) -> U { return h.cells[0]; }
fn convC<U>(c: [atomic int; 2]) -> U { return c[0]; }
fn eat(h: H) -> int { return h.cells[0]; }
fn eatC(c: [atomic int; 2]) -> int { return c[0]; }
fn main() -> int {
  h = H([1, 2]);
  let p = conv(move h) == first(h.cells);
  g = H([1, 2]);
  let q = Maybe::Just(eat(move g)) != firstM(g.cells);
  a: [atomic int; 2] = [1, 2];
  let r = convC(move a) == first(a);
  b: [atomic int; 2] = [1, 2];
  let s = Maybe::Just(eatC(move b)) != firstM(b);
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 6u) << r.Diagnostics;
  expectErrors(
      r, {":11:11: error: cannot infer type parameter 'U' of 'conv' from the "
          "call arguments",
          ":11:33: error: 'h' was moved at 11:16; it cannot be used after the "
          "move",
          ":13:46: error: 'g' was moved at 13:27; it cannot be used after the "
          "move",
          ":15:11: error: cannot infer type parameter 'U' of 'convC' from the "
          "call arguments",
          ":15:34: error: 'a' was moved at 15:17; it cannot be used after the "
          "move",
          ":17:47: error: 'b' was moved at 17:28; it cannot be used after the "
          "move"});
}

// `let` stops at the cell, not at a plain array, whose elements are part of
// the value the declaration fixes.
TEST(Concurrency, ALetPlainArrayIsStillFixedByItsLet) {
  auto r = semaCheck(R"(fn main() -> int {
  let p: [int; 2] = [1, 2];
  let a: [atomic int; 2] = [1, 2];
  p[0] = 5;
  a[0] = 5;
  return p[0] + a[0];
}
)");
  expectErrors(r, {":4:3: error: 'p' is declared with 'let'; its elements are "
                   "part of its value and cannot be assigned"});
  expectCleanLines(r, {":5:"});
}

TEST(Concurrency, CompareExchangeTakesAVariableOfTheCellsType) {
  auto r = semaCheck(R"(class B { e: int; }
fn main() -> int {
  n: atomic int = 1;
  let a = n.compareExchange(1, 2);
  let b = n.compareExchange(1 + 1, 2);
  let k = 1;
  let c = n.compareExchange(k, 2);
  m: B = B(1);
  let d = n.compareExchange(m.e, 2);
  e = 1;
  let f = n.compareExchange(e, 2);
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  expectErrors(r, {":4:29: error: 'compareExchange' writes the value it found",
                   ":5:29: error: 'compareExchange' writes the value it found",
                   ":7:29: error:"});
  expectCleanLines(r, {":9:", ":11:"});
}

// -- A cell's contents are reached in a `lock` block only (#368)

TEST(Concurrency, ACellsContentsAreNotBorrowedOrReadPastIt) {
  auto r = semaCheck(R"(class N { v: int; }
class A { inner: mutex N; }
class W { c: mutex N; }
fn nested(a: mutex A) -> int {
  x = 0;
  lock a.inner as v: view { x = v.v; }
  return x;
}
fn viewOf(l: mutex N) -> int { v: view N = l; return v.v; }
fn inoutOf(l: mutex N) -> int { v: inout N = l; v.v = 1; return 0; }
fn result(w: view W) -> view N { return w.c; }
fn eq(a: mutex Str, b: mutex Str) -> bool { return a == b; }
fn add(a: mutex Str) -> Str { return a + "x"; }
fn text(a: mutex Str) -> Str { return Str(a); }
fn none() -> int {
  o: mutex N? = None;
  x = 0;
  lock o as v: view { x = 1; }
  return x;
}
fn main() -> int { return 0; }
)");
  expectErrors(r, {":6:8: error: 'a' is a 'mutex A'",
                   ":9:32: error: 'l' is a 'mutex N'",
                   ":10:33: error: 'l' is a 'mutex N'",
                   ":11:34: error: 'w.c' is a 'mutex N'",
                   ":12:52: error: 'a' is a 'mutex Str'",
                   ":13:38: error: 'a' is a 'mutex Str'",
                   ":14:39: error: 'a' is a 'mutex Str'",
                   ":18:8: error: 'o' may be None: 'match' it"});
}

// Two handles do not compare: no operator takes a mutex (#527).
TEST(Concurrency, TwoHandlesOfCellsDoNotCompare) {
  auto r = semaCheck(R"(class N { v: int; }
fn eq(a: mutex N, b: mutex N) -> bool { return a == b; }
fn main() -> int { return 0; }
)");
  expectErrors(r, {":2:48: error: 'a' is a 'mutex N'"});
}

TEST(Concurrency, ALockOperandIsItselfAndNothingElse) {
  auto r = semaCheck(R"(class N { v: int; }
fn pick(x: int, a: mutex N) -> mutex N { return a; }
fn main() -> int {
  c: mutex N = N(1);
  let n = N(2);
  lock pick(c.v, c) as v: view { }
  lock (if False then c else n) as w: view { }
  return 0;
}
)");
  expectErrors(
      r, {":6:13: error: 'c' is a 'mutex N'", "is not a 'mutex': a 'lock'"});
}

TEST(Concurrency, ACellKeepsTheClassItWasMadeWith) {
  auto r = semaCheck(R"(class B { v: int; }
class D extn B { y: int; }
fn main() -> int {
  d: mutex D = D(1, 2);
  o: mutex Obj = d;
  b: mutex B = d;
  return 0;
}
)");
  expectErrors(r, {":5:18: error: a 'mutex' keeps the class it was made "
                   "with: cannot store 'D' in 'Obj'",
                   ":6:16: error: a 'mutex' keeps the class"});
}

TEST(Concurrency, AnAtomicPlaceIsNoExpectedOfCompareExchange) {
  auto r = semaCheck(R"(class C { m: atomic int; }
fn f(c: C) {
  n: atomic int = 5;
  m: atomic int = 5;
  a: [atomic int; 1] = [5];
  n.compareExchange(m, 7);
  n.compareExchange(c.m, 7);
  n.compareExchange(a[0], 7);
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
}

TEST(Concurrency, AnAtomicCellIsNotLentByAddress) {
  auto r = semaCheck(R"(fn w(a: inout atomic int) -> int { return a; }
fn main() -> int { return 0; }
)");
  expectErrors(r,
               {"parameter 'a' is 'inout': an 'atomic' cell is never lent by "
                "address; borrow it with 'view', which its operations go "
                "through"});
}

// An array of cells is a value, lent by address as any other: the callee
// changes an element's cell where it stands or assigns the array whole.
TEST(Concurrency, AnArrayOfCellsIsLentByAddress) {
  auto r = semaCheck(R"(fn w(a: inout [atomic int; 2]) -> int {
  a[0] += 1;
  a = [5, 6];
  return a[1];
}
fn main() -> int {
  a: [atomic int; 2] = [1, 2];
  return w(a) + a[0];
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A lambda's parameter and a function type's follow a function's (#493):
// an `inout` cell is refused where it is written, and a `view` one is not.
TEST(Concurrency, ALambdaOrAFunctionTypeLendsNoCellByAddress) {
  auto r = semaCheck(R"(fn apply(op: (inout atomic int) -> void) { }
fn main() -> int {
  let g = fn(c: inout atomic int) { c += 1; };
  h: (inout atomic int?) -> void = None;
  let k = fn(c: view atomic int) { c += 1; };
  m: (view atomic int) -> void = k;
  return 0;
}
)");
  const std::string why = " is 'inout': an 'atomic' cell is never lent by "
                          "address; borrow it with 'view', which its "
                          "operations go through";
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  expectErrors(r, {(":1:10: error: parameter 'op' parameter 1" + why).c_str(),
                   (":3:14: error: parameter 'c'" + why).c_str(),
                   (":4:3: error: variable 'h' parameter 1" + why).c_str()});
}

// A capture is a copy, and a cell does not copy: it is named by its own
// message, not by the move-only one, which would call it a value that moves.
TEST(Concurrency, ACellIsNotCaptured) {
  auto r = semaCheck(R"(fn main() -> int {
  n: atomic int = 1;
  a: [atomic int; 2] = [0; 2];
  f = fn() { n += 1; };
  g = fn() -> int { return a[0]; };
  return 0;
}
)");
  expectErrors(
      r, {":4:14: error: cannot capture 'n' (an 'atomic int' cell): a function "
          "captures by copy; take it as a 'view atomic int' parameter instead",
          ":5:28: error: cannot capture 'a' (an '[atomic int; 2]', an array "
          "of cells): a function captures by copy; take it as a 'view [atomic "
          "int; 2]' "
          "parameter instead"});
}

TEST(Concurrency, ADerivedClassThatCannotCrossKeepsItsBaseFromCrossing) {
  auto r = semaCheck(R"(class K { v: int; }
class Base { v: int; }
class D extn Base { w: weak K?; }
fn f(b: Base) { let r: atomic Base = move b; }
fn main() -> int { return 0; }
)");
  expectErrors(r, {"(of class 'D', derived from 'Base')"});
}

// Of the classes derived from one that is sent, the first declared that
// cannot cross is named, with its field, whatever order a hash table keeps
// the classes in (#431): each naming here puts another name first.  The
// same holds for a `Sendable` bound and for an importer's class derived
// from a class its module sends.
TEST(Concurrency, TheFirstDeclaredDerivedClassThatCannotCrossIsNamed) {
  const std::vector<std::string> names = {"Zed", "Beta", "Gamma", "Delta"};
  for (size_t first = 0; first < names.size(); ++first) {
    std::string classes;
    for (size_t i = 0; i < names.size(); ++i) {
      const std::string &n = names[(first + i) % names.size()];
      classes.append("class ").append(n).append(" extn Base { f");
      classes.append(n).append(": shared In; }\n");
    }
    const std::string &n = names[first];
    std::string why = "field 'f";
    why.append(n).append("' is 'shared In': a 'shared' reference is aliased "
                         "on its own thread (of class '");
    why.append(n).append("', derived from ");
    auto sent =
        semaCheck("class In { v: int; }\nclass Base { n: int; }\n" + classes +
                  "fn share(b: Base) -> atomic Base { return "
                  "move b; }\n"
                  "fn main() -> int {\n  let x = share(Base(1));\n"
                  "  return 0;\n}\n");
    EXPECT_NE(sent.Diagnostics.find(
                  ":7:36: error: cannot make 'b' (a 'Base') 'atomic': " + why +
                  "'Base')"),
              std::string::npos)
        << sent.Diagnostics;
    auto bound =
        semaCheck("class In { v: int; }\nclass Base { n: int; }\n" + classes +
                  "fn need<T is Sendable>(x: T) -> int { return 1; }\n"
                  "fn main() -> int { return need(Base(1)); }\n");
    EXPECT_NE(bound.Diagnostics.find(
                  "'Base' does not implement trait 'Sendable', which 'need' "
                  "requires of 'T': " +
                  why + "'Base')"),
              std::string::npos)
        << bound.Diagnostics;
    std::string derived = classes;
    for (size_t at = derived.find("extn Base"); at != std::string::npos;
         at = derived.find("extn Base", at))
      derived.replace(at, 9, "extn Mid");
    auto imported = semaCheckBeside(
        {{"lib.pkn", "class Base { n: int; }\n"
                     "fn share(b: Base) -> atomic Base { return move "
                     "b; }\n"}},
        "import lib;\nclass In { v: int; }\nclass Mid extn lib::Base;\n" +
            derived + "fn main() -> int { return 0; }\n");
    EXPECT_NE(imported.Diagnostics.find(
                  ":3:1: error: class 'Mid' extends 'Base', which is sent to "
                  "another thread: " +
                  why + "'Mid')"),
              std::string::npos)
        << imported.Diagnostics;
  }
}

// A class derived through others is named as derived from the class sent,
// and a field of the class itself is named before any derived class's.
TEST(Concurrency, ADerivedClassIsNamedOfTheClassSent) {
  auto r = semaCheck(R"(class In { v: int; }
class C0 { n: int; }
class C1 extn C0 { m: int; }
class C2 extn C1 { a: shared In; }
fn share(b: C0) -> atomic C0 { return move b; }
class Base { s: shared In; }
class D extn Base { d: shared In; }
fn send(b: Base) -> atomic Base { return move b; }
fn main() -> int { return 0; }
)");
  expectErrors(r, {":5:32: error: cannot make 'b' (a 'C0') 'atomic': "
                   "field 'a' is 'shared In': a 'shared' reference is aliased "
                   "on its own thread (of class 'C2', derived from 'C0')\n",
                   ":8:35: error: cannot make 'b' (a 'Base') 'atomic': "
                   "field 's' is 'shared In': a 'shared' reference is aliased "
                   "on its own thread\n"});
}

// A class on the way is not walked again as a class derived from one
// reached through its fields: a value whose class holds its base's type
// is named by its own field, and so is a derived class that holds its own
// type.
TEST(Concurrency, AClassOnTheWayIsNotWalkedAgainAsADerivedClass) {
  auto r = semaCheck(R"(class In { v: int; }
class A;
class B extn A { a: A?; s: shared In; }
fn share(b: B) -> atomic B { return move b; }
class P;
class Q extn P { r: Q?; s: shared In; }
fn send(p: P) -> atomic P { return move p; }
fn main() -> int { return 0; }
)");
  expectErrors(r, {":4:30: error: cannot make 'b' (a 'B') 'atomic': "
                   "field 's' is 'shared In': a 'shared' reference is aliased "
                   "on its own thread\n",
                   ":7:29: error: cannot make 'p' (a 'P') 'atomic': "
                   "field 's' is 'shared In': a 'shared' reference is aliased "
                   "on its own thread (of class 'Q', derived from 'P')\n"});
}

// The derived classes go in the order of declaration: a subclass declared
// before its superclass, an instance of a generic class where it is first
// named, and an imported module's classes in the order it declares them.
TEST(Concurrency, DerivedClassesGoInTheOrderOfDeclaration) {
  auto later = semaCheck(R"(class In { v: int; }
class Base { n: int; }
class Zed extn Mid { a: shared In; }
class Beta extn Base { b: shared In; }
class Mid extn Base { m: shared In; }
fn share(b: Base) -> atomic Base { return move b; }
fn main() -> int { return 0; }
)");
  expectErrors(later, {":6:36: error: cannot make 'b' (a 'Base') 'atomic"
                       "': field 'a' is 'shared In': a 'shared' "
                       "reference is aliased on its own thread (of class "
                       "'Zed', derived from 'Base')\n"});
  auto instance = semaCheck(R"(class In { v: int; }
class Base { n: int; }
class Holder<T> extn Base { t: T; }
fn make() -> int { let h = Holder<shared In>(1, In(2)); return 0; }
class Zed extn Base { a: shared In; }
fn share(b: Base) -> atomic Base { return move b; }
fn main() -> int { return make(); }
)");
  expectErrors(instance,
               {":6:36: error: cannot make 'b' (a 'Base') 'atomic': "
                "field 't' is 'shared In': a 'shared' reference is aliased on "
                "its own thread (of class 'Holder<shared In>', derived from "
                "'Base')\n"});
  auto imported = semaCheckBeside(
      {{"lib.pkn", "class In { v: int; }\nclass Base { n: int; }\n"
                   "class Zed extn Base { a: shared In; }\n"
                   "class Beta extn Base { b: shared In; }\n"}},
      "import lib;\n"
      "fn share(b: lib::Base) -> atomic lib::Base { return move b; }\n"
      "fn main() -> int { return 0; }\n");
  EXPECT_NE(imported.Diagnostics.find(
                ":2:46: error: cannot make 'b' (a 'Base') 'atomic': "
                "field 'a' is 'shared In': a 'shared' reference is aliased on "
                "its own thread (of class 'Zed', derived from 'Base')"),
            std::string::npos)
      << imported.Diagnostics;
}

// An error of a result, or of a set value, is sent as its class, and so
// is each class derived from it: the first declared that cannot cross is
// named as derived from the error, whatever order the members are written
// in and whatever classes lie between.
TEST(Concurrency, TheFirstDeclaredClassDerivedFromAnErrorIsNamed) {
  const std::string errors = R"(class In { v: int; }
class A is Raisable;
impl A { view fn message() -> Str { return "a"; } }
class B is Raisable;
impl B { view fn message() -> Str { return "b"; } }
class Cc is Raisable;
impl Cc { view fn message() -> Str { return "c"; } }
)";
  const std::string zed = "field 'z' is 'shared In': a 'shared' reference is "
                          "aliased on its own thread (of class 'Zed', derived "
                          "from 'B')";
  for (const std::string set : {"A | B", "B | A"}) {
    std::string src = errors;
    src += "class Zed extn B { z: shared In; }\n"
           "class Beta extn B { b: shared In; }\n"
           "async fn f(n: int) -> int ! ";
    src += set;
    src += " {\n  if n > 0 { raise A(); }\n  return 1;\n}\n"
           "fn main() -> int { return 0; }\n";
    auto r = semaCheck(src);
    expectErrors(r, {(":10:1: error: the result of 'async fn' 'f' (an 'int ! "
                      "A | B') cannot cross to the task's awaiter: " +
                      zed + "\n")
                         .c_str()});
  }
  auto deep = semaCheck(errors + R"(class C1 extn B { m: int; }
class C2 extn C1 { a: shared In; }
fn need<T is Sendable>(x: T) -> int { return 1; }
fn g(n: int) -> int ! A | B {
  if n > 0 { raise A(); }
  return 1;
}
fn main() -> int { return need(g(1)); }
)");
  expectErrors(deep, {":15:27: error: 'int ! A | B' does not implement trait "
                      "'Sendable', which 'need' requires of 'T': field 'a' is "
                      "'shared In': a 'shared' reference is aliased on its "
                      "own thread (of class 'C2', derived from 'B')\n"});
  auto left = semaCheck(errors + R"(class Zed extn B { z: shared In; }
class Beta extn B { b: shared In; }
fn need<T is Sendable>(x: T) -> int { return 1; }
fn g(n: int) -> int ! A | B | Cc {
  if n > 0 { raise A(); }
  return 1;
}
fn main() -> int {
  match g(1) {
    v: int { return v; }
    ! a: A { return 2; }
    e: _ { return need(move e); }
  }
}
)");
  expectErrors(left, {(":19:19: error: 'B | Cc' does not implement trait "
                       "'Sendable', which 'need' requires of 'T': " +
                       zed + "\n")
                          .c_str()});
}

// A cell reached through several fields is the one the object holds: its
// operations work on it there, and a `view` borrows it where it stands.
TEST(Concurrency, AnAtomicPlaceIsReachedThroughSeveralFields) {
  auto r = semaCheck(R"(class P { a: [atomic int; 2]; n: atomic int; }
class Q { p: P; }
fn bump(c: view atomic int) { c += 1; }
fn set(a: view [atomic int; 2]) { a[0] = 1; }
fn f(q: Q) {
  q.p.a[1] += 4;
  bump(q.p.n);
  set(q.p.a);
}
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Concurrency, AnAtomicPlaceHasNoAddress) {
  auto r = semaCheck(R"(class C { n: atomic int; }
fn bump(x: inout int) { x += 1; }
fn f(c: C) {
  a: atomic int = 1;
  bump(a);
  bump(c.n);
  x: inout = a;
}
fn main() -> int { return 0; }
)");
  expectErrors(r, {"'a' is 'atomic': it has no address and cannot be passed",
                   "'c.n' is 'atomic': it has no address and cannot be passed",
                   "'a' is 'atomic': it has no address and cannot be named"});
}

TEST(Concurrency, AnAtomicVariableIsNotWrittenAfterAMoveOrInALambda) {
  auto r = semaCheck(R"(fn i(x: atomic int) -> int { return x; }
fn moved() -> int {
  a: atomic int = 1;
  b: atomic int = move a;
  a = 3;
  return b;
}
fn self() {
  a: atomic int = 1;
  a += i(move a);
}
fn captured() {
  a: atomic int = 1;
  f = fn() { a += 1; };
}
fn main() -> int { return 0; }
)");
  expectErrors(r, {":5:3: error: 'a' was moved", ":10:3: error: 'a' was moved",
                   ":14:14: error: cannot capture 'a'"});
}

TEST(Concurrency, ExpectedIsNotWrittenFromAParallelBody) {
  auto r = semaCheck(R"(fn main() -> int {
  n: atomic int = 5;
  e = 0;
  parallel for i in 0..100 { n.compareExchange(e, i); }
  return e;
}
)");
  expectErrors(r, {"'e' is written by 'compareExchange' in a 'parallel for'"});
}

TEST(Concurrency, AVariableAPlainBindingReadsIsNotMovedInTheArm) {
  auto r = semaCheck(R"(class In { v: int; }
class O { o: In?; }
async fn run(i: O) -> int { return 1; }
fn f(n: O) -> int {
  match n.o {
    x: view In { let t = run(move n); return x.v + await t; }
    None { return 0; }
  }
}
fn g(e: In?) -> In? {
  match move e {
    x: In { return move x; }
    None { return None; }
  }
}
fn main() -> int { return 0; }
)");
  expectErrors(r, {":6:30: error: 'n' is read by a 'match' binding"});
  expectCleanLines(r, {":12:"});
}

TEST(Concurrency, AConditionalOfCellsKeepsEachBranchsClass) {
  auto r = semaCheck(R"(class N { v: int; }
class D extn N { s: int; }
fn f(p: bool, a: mutex N, d: mutex D) -> int {
  let c: mutex N = if p then a else d;
  lock (if p then a else d) as y: inout { }
  return 0;
}
fn main() -> int { return 0; }
)");
  expectErrors(r,
               {":4:37: error: a 'mutex' keeps the class", "is not a 'mutex'"});
}

// A future owns its value: an `async fn` returns no handle every thread
// holds, and the future itself is no cell.
TEST(Concurrency, AFutureOwnsItsValueAndHasNoForm) {
  auto r = semaCheck(R"(class N { v: int; }
async fn lk() -> mutex N { return N(2); }
async fn at() -> atomic N { return N(2); }
async fn cell() -> atomic int { return 2; }
async fn mk() -> N { return N(2); }
fn main() -> int {
  lock mk() as y: view { }
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  expectErrors(
      r, {":2:1: error: the result of 'async fn' 'lk' (a 'mutex N') is a "
          "handle every thread holds, and a future owns its value: return an "
          "'N', and make it 'mutex' once it is awaited",
          ":3:1: error: the result of 'async fn' 'at' (an 'atomic N') is a "
          "handle every thread holds, and a future owns its value: return an "
          "'N', and make it 'atomic' once it is awaited",
          ":4:1: error: the result of 'async fn' 'cell' (an 'atomic int') is "
          "a handle every thread holds, and a future owns its value: return "
          "an 'int', and make it 'atomic' once it is awaited",
          ":7:8: error: 'mk()' is not a 'mutex'"});
}

TEST(Concurrency, ADerivedClassThatCannotCrossIsFoundOnceAllInstancesExist) {
  auto r = semaCheck(R"(class In { v: int; }
class Base { n: int; }
class D<T> extn Base { c: T; }
fn share(b: Base) -> atomic Base { return move b; }
fn main() -> int {
  s: shared In = In(1);
  let f = share(D<shared In>(1, s));
  return 0;
}
)");
  // At the instance's template, with where the instance was asked for.
  expectErrors(
      r, {":3:1: error: class 'D<shared In>' extends 'Base', which is sent to "
          "another thread: field 'c' is 'shared In': a 'shared' reference is "
          "aliased on its own thread",
          ":7:17: note: in instantiation of 'D<shared In>' requested here"});
}

// Such classes are reported in source order, whatever order the classes
// sent are found in, and each of its nearest ancestor that is sent
// (`D3<shared In>` is sent as a `B3` and as a `B2`).
TEST(Concurrency, DerivedClassesThatCannotCrossAreReportedInSourceOrder) {
  auto r = semaCheck(R"(class In { v: int; }
class B1 { n: int; }
class B2 { n: int; }
class B3 extn B2;
class D1<T> extn B1 { c: T; }
class D3<T> extn B3 { c: T; }
class D2<T> extn B2 { c: T; }
fn share1(b: B1) -> atomic B1 { return move b; }
fn share2(b: B2) -> atomic B2 { return move b; }
fn share3(b: B3) -> atomic B3 { return move b; }
fn main() -> int {
  s: shared In = In(1);
  let f = share1(D1<shared In>(1, s));
  let g = share2(D2<shared In>(2, s));
  let h = share3(D3<shared In>(3, s));
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  size_t previous = 0;
  for (const char *at : {":4:1: error: class 'B3' extends 'B2', ",
                         ":5:1: error: class 'D1<shared In>' extends 'B1', ",
                         ":6:1: error: class 'D3<shared In>' extends 'B3', ",
                         ":7:1: error: class 'D2<shared In>' extends 'B2', "}) {
    const size_t found = r.Diagnostics.find(at);
    ASSERT_NE(found, std::string::npos) << at << "\n" << r.Diagnostics;
    EXPECT_LT(previous, found) << at << "\n" << r.Diagnostics;
    previous = found;
  }
}

TEST(Concurrency, ALoopOrALambdaInsideALockBlockIsTheBlocksOwn) {
  auto r = semaCheck(R"(class N { v: int; }
fn main() -> int {
  let c: mutex N = N(1);
  lock c as v: inout {
    for i in 0..3 { if i == 1 { break; } else { continue; } }
    let f = fn() -> int { return 2; };
  }
  parallel for i in 0..4 { let g = fn() -> int { return 1; }; }
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A future is held by a `let` local, a parameter or a result: it is
// returned, handed on (by `move`, to a parameter or a variable), and its
// `await;` makes the variable its value, which it is read as from there on
// (written too, where the value is an object).  An expression's `await`
// copies a Copyable value and moves any other; a future of a result or an
// optional awaits into it; a lambda reads an awaited future as its value.
TEST(Concurrency, AFutureIsALocalAParameterOrAResult) {
  auto r = semaCheck(R"(class Node { id: int; }
class Gone is Raisable { view fn message() -> Str { return "g"; } }
async fn count(n: int) -> int { return n * 2; }
async fn make(id: int) -> Node { return Node(id); }
async fn word(n: int) -> Str { return "w" + Str(n); }
async fn tryIt(n: int) -> int ! Gone { if n > 0 { return n; } raise Gone(); }
async fn maybe(n: int) -> Node? { if n > 0 { return Node(n); } return None; }
fn start(id: int) -> future Node { return make(id); }
fn relay(t: future Node) -> future Node { return t; }
fn hand(t: future Node) -> future Node { let u = move t; return u; }
fn label(t: future Node) -> int {
  await t;
  t.id += 1;
  return t.id;
}
fn main() -> int {
  let a: future int = count(1);
  let b: future = make(2);
  let c = start(3);
  await a;
  let a2 = a + 1;
  let n = label(move b) + label(relay(move c)) + label(hand(start(4)));
  let w = word(5);
  let s = await w;
  let k = count(6);
  let k2 = await k;
  let k3 = k + k2;
  let r: future int ! Gone = tryIt(7);
  await r;
  let r2: int ! Gone = move r;
  let m: future Node? = maybe(8);
  await m;
  let m2: Node? = move m;
  let h = count(9);
  await h;
  let f = fn() -> int { return h + 1; };
  for i in 0..3 {
    let t = count(i);
    await t;
  }
  return a2 + n + s.len() + k3 + f();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// What a future is not: a field or a variant's (a future is no part of a
// value), bare where nothing infers it, of a future, an `async fn`'s
// result, borrowed, of a form other places share, or assigned.  A copy is
// refused, and the copy's variable is not reported again as unawaited.
TEST(Concurrency, WhereAFutureIsRefused) {
  auto r = semaCheck(R"(class Node { id: int; }
async fn count(n: int) -> int { return n * 2; }
async fn make(id: int) -> Node { return Node(id); }
class Holder { t: future int; }
enum Slot { Empty, Full(t: future int) }
fn bare(t: future) -> int { return 0; }
fn nested(t: future future int) -> int { return 0; }
async fn wrapped() -> future int { return count(1); }
fn borrow(t: view future int) -> int { return 0; }
fn edit(t: inout future int) -> int { return 0; }
fn locked(t: future mutex Node) -> int { await t; return 0; }
fn cell(t: future atomic int) -> int { await t; return 0; }
fn reassign(t: future int) -> int {
  t = count(2);
  await t;
  return t;
}
fn main() -> int {
  let x: future f32 = count(1);
  let y = make(1);
  let z = y;
  return 0;
}
)");
  expectErrors(
      r,
      {":4:16: error: field 't' in class 'Holder' cannot be a future: a future "
       "is held by a variable, a parameter or a result",
       ":5:25: error: field 't' in variant 'Full' of enum 'Slot' cannot be a "
       "future: a future is held by a variable, a parameter or a result",
       ":6:9: error: 'future' needs a type here ('future T'); only a variable "
       "declaration infers it",
       ":7:11: error: a future cannot hold a future: 'future int' is awaited "
       "in the task, and its value returned",
       ":8:1: error: 'async fn' 'wrapped' cannot return a future ('future "
       "int'): a call of it is the future of what it returns; await the inner "
       "future in the task and return its value ('-> int')",
       ":9:11: error: a future has one owner: parameter 't' takes it by value "
       "('future T'), not 'view'",
       ":10:9: error: a future has one owner: parameter 't' takes it by value "
       "('future T'), not 'inout'",
       ":11:11: error: a future owns its value, and a 'mutex Node' is a "
       "handle every thread holds: write 'future Node', and make it 'mutex' "
       "once it is awaited",
       ":12:9: error: a future owns its value, and an 'atomic int' is a "
       "handle every thread holds: write 'future int', and make it 'atomic' "
       "once it is awaited",
       ":14:3: error: 't' is a future, which nothing assigns: its 'await' "
       "makes it its value",
       ":19:3: error: initializer of type 'future int' does not match "
       "declared type 'future f32' for variable 'x'",
       ":21:3: error: cannot copy 'y' (a 'future Node'); write 'move y' to "
       "transfer it"});
  EXPECT_EQ(r.ErrorCount, 12u) << r.Diagnostics;
}

TEST(Concurrency, ATaskIsHeldByAVariable) {
  auto r = semaCheck(R"(async fn ping(n: int) -> int { return n; }
fn pass<T>(t: T) -> T { return move t; }
fn main() -> int {
  let p = (ping(1), ping(2));
  let q = pass(ping(1));
  return 0;
}
)");
  expectErrors(r, {"a tuple cannot hold a future",
                   "cannot be a future: a future is held by a variable, a "
                   "parameter or a result"});
}

// A struct, a variant and a tuple hold a cell: the cell is the place's own,
// reached where it stands and written there, a `let` on the value stopping
// at it as it stops at a class's reference.
TEST(Concurrency, AValueHoldsACell) {
  auto r = semaCheck(R"(struct Stats { served: atomic int; name: Str; }
enum Work { Idle, Running(left: atomic int) }
fn bump(c: view atomic int) { c += 1; }
fn main() -> int {
  let s = Stats(2, "a");
  s.served += 1;
  s.served = 5;
  bump(s.served);
  let was = s.served.exchange(2);
  let v: int = s.served;
  t: (atomic int, int) = (7, 3);
  t.0 += 1;
  bump(t.0);
  w: Work = Work::Running(1);
  match w { r: view Running { bump(r.left); } Idle { } }
  return v + was + t.1;
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A cell is move-only, so the value holding one is: a struct, a variant or a
// tuple with a cell field moves, and `clone` gives the copy new cells
// holding what the old ones hold now.
TEST(Concurrency, AValueWithACellMovesAndClones) {
  auto r = semaCheck(R"(struct Stats { served: atomic int; }
fn take(s: Stats) -> int { return 0; }
fn main() -> int {
  let s = Stats(2);
  let _ = s.clone();
  let _ = s.served.clone();
  take(move s);
  p: (atomic int, int) = (1, 2);
  let _ = p.clone();
  return 0;
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(struct Stats { served: atomic int; }
fn take(s: Stats) -> int { return 0; }
fn keep<T is Copyable>(x: T) -> T { return x; }
fn main() -> int {
  s: Stats = Stats(2);
  let d = s;
  take(s);
  let _ = keep<Stats>(move s);
  return 0;
})");
  expectErrors(
      bad,
      {":6:3: error: cannot copy 's': 'Stats' holds move-only field 'served' "
       "('atomic int'); write 'move s' to transfer it, or 's.clone()' to copy "
       "it",
       ":7:8: error: cannot copy 's': 'Stats' holds move-only field 'served' "
       "('atomic int')",
       ":8:11: error: 'Stats' does not implement trait 'Copyable', which "
       "'keep' requires of 'T': it holds move-only field 'served' ('atomic "
       "int')"});
}

// A fixed array holds values with cells, each element's cells its own; the
// array moves and clones as the values do, and an element's cell is lent
// where it stands.  An array or a tuple literal's element takes a place's
// cell as a variable does: `(move c, 1)` and `[move c, 5]` hold it (and a
// new cell of 5), `(c, 1)` and `[c, d]` would copy it, and a tuple of
// numbers reads the number.
TEST(Concurrency, AnArrayHoldsValuesWithCells) {
  auto r = semaCheck(R"(import ::memory as mem;
struct Counter { hits: atomic int; name: Str; }
fn bump(c: view atomic int) { c += 1; }
fn total(cs: view [Counter; 2]) -> int { return cs[0].hits + cs[1].hits; }
fn main() -> int {
  cs = [Counter(0, "a"), Counter(5, "b")];
  cs[0].hits += 10;
  bump(cs[1].hits);
  ts: [(atomic int, int); 2] = [(1, 2), (3, 4)];
  ts[1].0 += 5;
  bump(ts[0].0);
  ws: [([atomic int; 2], int); 2] = [([1, 2], 3), ([4, 5], 6)];
  ws[1].0[1] += 10;
  grid: [[(atomic int, Str); 2]; 2] = [[(1, "a"), (2, "b")], [(3, "c"), (4, "d")]];
  old = mem::replace(cs[1], Counter(50, "new"));
  ds = cs.clone();
  es = move cs;
  c: atomic int = 5;
  t = (move c, 1);
  let was = t.0.exchange(3);
  a: [atomic int; 2] = [1, 2];
  u = (move a, "a");
  u.0[1] += 5;
  v: (int, int) = (t.0, 2);
  e: atomic int = 1;
  ns: [int; 2] = [e, 2];
  ms = [int(e), 3];
  return total(es) + ts[1].0 + grid[1][0].0 + old.hits + ds[0].hits + was +
         v.0 + ns[0] + ms[0];
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(struct Counter { hits: atomic int; name: Str; }
fn mk() -> atomic int { return 1; }
fn main() -> int {
  cs = [Counter(0, "a"), Counter(5, "b")];
  ds = cs;
  ts: [(atomic int, int); 2] = [(1, 2), (3, 4)];
  let x = ts[0].0;
  let y = move ts[1].0;
  t3: (atomic int, int, Str) = (1, 2, "x");
  let z = move t3.0;
  c: atomic int = 1;
  d: atomic int = 2;
  xs = [c, d];
  ys = [move c, 5];
  zs = [mk(), mk()];
  a1: [atomic int; 2] = [1, 2];
  bs = [move a1];
  p = (d, 1);
  o: atomic int? = d;
  return 0;
})");
  EXPECT_EQ(bad.ErrorCount, 8u) << bad.Diagnostics;
  expectErrors(
      bad,
      {":5:3: error: cannot copy 'cs': '[Counter; 2]' holds move-only field "
       "'hits' ('atomic int'); write 'move cs' to transfer it, or "
       "'cs.clone()' to copy it",
       ":7:3: error: cannot copy 'ts[0].0' (an 'atomic int'): an element "
       "leaves its tuple only with the others; take the tuple out of its "
       "array by 'mem::replace', or write 'ts[0].0.clone()' to copy it or "
       "'let v: int = ts[0].0' to take its value",
       ":8:11: error: cannot move 'ts[1].0': an element leaves its tuple only "
       "with the others; take the tuple out of its array by 'mem::replace'",
       ":10:11: error: cannot move 't3.0': an element leaves its tuple only "
       "with the others; destructure it ('a, b, c = move t3;')",
       ":13:9: error: cannot copy 'c' (an 'atomic int'); write 'move c' to "
       "transfer it, 'c.clone()' to copy it or 'let v: int = c' to take its "
       "value",
       ":13:12: error: cannot copy 'd' (an 'atomic int'); write 'move d' to "
       "transfer it",
       ":18:8: error: cannot copy 'd' (an 'atomic int'); write 'move d' to "
       "transfer it",
       ":19:3: error: cannot copy 'd' (an 'atomic int'); write 'move d' to "
       "transfer it"});
  expectCleanLines(bad, {":14:", ":15:", ":17:"});
}

// `atomic int?` is the optional of a cell, written or reached through a
// generic's `T?`: it is matched, cloned and moved as the cell it holds, and
// named as that cell when it is copied (no `shared` makes a cell Copyable).
TEST(Concurrency, AnOptionalCellIsTheCellItHolds) {
  auto r = semaCheck(R"(fn none<T>() -> T? { return None; }
fn take(o: atomic int?) -> int { return 0; }
fn main() -> int {
  v: atomic int? = 5;
  g = none<atomic int>();
  let _ = v.clone();
  match v { y: view atomic int { y += 1; } None { } }
  match g { y: view atomic int { } None { } }
  take(move v);
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(fn take(o: atomic int?) -> int { return 0; }
fn lent(o: inout atomic int?) -> int { return 0; }
fn main() -> int {
  v: atomic int? = 5;
  let c = v;
  let _ = fn() { take(move v); };
  match v { y: atomic int { } None { } }
  return 0;
}
)");
  expectErrors(
      bad,
      {":2:1: error: parameter 'o' is 'inout': an 'atomic' cell is never lent "
       "by address; borrow it with 'view', which its operations go through",
       ":5:3: error: cannot copy 'v' (an 'atomic int?'); write 'move v' to "
       "transfer it, or 'v.clone()' to copy it",
       ":6:28: error: cannot capture 'v' (an 'atomic int?' cell): a function "
       "captures by copy; take it as a 'view atomic int?' parameter instead",
       ":7:13: error: 'y' binds part of 'v', which the 'match' reads: write "
       "'y: "
       "view atomic int' to read it, or 'y: inout atomic int' to change it"});
}

// A generic call infers its type arguments from arguments typed before its
// parameters are known, where a cell says what it is by the argument: `move
// c` hands the cell over, so a type parameter it fills is the cell, and a
// place that is not moved reads the number, as it does in any other value.
// Base inferred the number from a moved cell, so `Buffer<atomic int>` stored
// one where its own type said a reference was, and crashed on destroy.
TEST(Concurrency, AMovedCellIsInferredAsTheCell) {
  auto r = semaCheck(R"(import ::memory as mem;
fn keep<T>(v: T) -> T { return v; }
fn read(c: view atomic int) -> int { return c; }
fn value<T>(v: T, n: int) -> int { return n; }
fn main() -> int {
  c: atomic int = 5;
  d: atomic int = 6;
  let k = keep(move c);
  let n: int = read(k);
  let _ = mem::Buffer<atomic int>();
  return n + value("x", move d);
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // The number a place that is not moved reads is what `T` becomes, and an
  // array of cells, which is move-only, is refused there as any move-only
  // value is; moved, it is the array, as a cell of one value is (#435).
  auto num = semaCheck(R"(fn keep<T>(v: T) -> T { return v; }
fn main() -> int {
  c: atomic int = 5;
  let n: int = keep(c);
  return n;
})");
  EXPECT_TRUE(num.Ok) << num.Diagnostics;
  auto bad = semaCheck(R"(fn keep<T>(v: T) -> T { return v; }
fn main() -> int {
  a: [atomic int; 2] = [0; 2];
  let _ = keep(a);
  b: [atomic int; 2] = [0; 2];
  let k: [atomic int; 2] = keep(move b);
  return k[1];
})");
  EXPECT_EQ(bad.ErrorCount, 1u) << bad.Diagnostics;
  expectErrors(bad, {":4:16: error: cannot copy 'a': '[atomic int; 2]' holds "
                     "move-only elements ('atomic int'); write 'move a' to "
                     "transfer it"});
}

// An inferred call is refused where its written form is (#435): a cell a
// place names is never copied into a T the slot or another argument makes
// the cell's type, an array of cells is never copied, a number gives an
// `atomic T` nothing, an `int` against an array's elements is the
// documented conflict (a literal takes their type), `Str(...)` gives a call
// in it no T, and a cell that is no place goes to a value parameter as it
// does in any call.
TEST(Concurrency, AnInferredCallIsRefusedAsItsWrittenFormIs) {
  auto r = semaCheck(R"(class Bx<T> { v: T; }
fn freshArr(v: int) -> [atomic int; 2] { return [v; 2]; }
fn two<T>(x: T, y: T) -> int { return 1; }
fn id<T>(x: T) -> T { return x; }
fn firstM<T>(c: atomic T) -> T { return c; }
fn fill<T>(c: [atomic T; 2], v: T) -> T { c[0] += v; return c[0]; }
fn firstV<T>(x: view [T]) -> T { return x[0]; }
fn none<T>() -> T? { return None; }
fn freshN() -> atomic int { return 5; }
fn addTo<U>(x: U, y: int) -> int { return y + 1; }
struct O { k: int; }
impl O { view fn addM<U>(x: U, y: int) -> int { return y + 1; } }
fn main() -> int {
  a: [atomic int; 2] = [0; 2];
  n: atomic int = 0;
  b1: Bx<[atomic int; 2]> = Bx(a);
  b2: Bx<atomic int> = Bx(n);
  let e = two(freshArr(1), a);
  let w = id(a);
  let v = id(n);
  let x = firstM(5);
  fv: [f32; 2] = [1, 2];
  let y = fill(fv, int(5));
  let s = Str(firstV(5));
  let t = Str(none());
  let u = addTo(1, freshN());
  o = O(1);
  let w2 = o.addM(1, freshN());
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 10u) << r.Diagnostics;
  expectErrors(
      r, {":16:32: error: cannot copy 'a': '[atomic int; 2]' holds move-only "
          "elements ('atomic int'); write 'move a' to transfer it",
          ":17:27: error: cannot copy 'n' (an 'atomic int'); write 'move n' to "
          "transfer it",
          ":18:28: error: cannot copy 'a': '[atomic int; 2]' holds move-only "
          "elements ('atomic int'); write 'move a' to transfer it",
          ":19:14: error: cannot copy 'a': '[atomic int; 2]' holds move-only "
          "elements ('atomic int')",
          ":21:11: error: cannot infer type parameter 'T' of 'firstM' from the "
          "call arguments",
          ":23:11: error: cannot infer type parameter 'T' of 'fill': deduced "
          "as both 'f32' and 'int'",
          ":24:15: error: cannot infer type parameter 'T' of 'firstV' from the "
          "call arguments",
          ":25:15: error: cannot infer type parameter 'T' of 'none' from the "
          "call arguments",
          ":26:20: error: argument 2 of 'addTo<int>' has type 'atomic int', "
          "expected 'int'",
          ":28:22: error: argument 2 of 'addM<int>' has type 'atomic int', "
          "expected 'int'"});
  expectCleanLines(r, {":20:"});
}

// A call whose T only a cell gives is typed before the other operand of
// `==` or `!=`, or the other arm of a conditional, as its written form is
// (#436): the literal or the call beside it takes its type.
TEST(Concurrency, ACallTakingItsTFromACellIsTypedFirst) {
  auto r = semaCheck(R"(class Bx<T> { v: T; }
struct P { x: int; }
impl P {
  static fn sf<T>(c: view [atomic T; 2]) -> T { return c[0]; }
  view fn m<T>(c: view [atomic T; 2]) -> T { return c[1]; }
}
fn first<T>(c: view [atomic T; 2]) -> T { return c[0]; }
fn g<T>(b: view Bx<[atomic T; 2]>) -> T { return b.v[0]; }
fn one<T>(c: view atomic T) -> T { return c; }
fn zero<T>() -> T { x: T = 0; return x; }
fn main() -> int {
  b: [atomic u8; 2] = [3, 4];
  i: [atomic i32; 2] = [7, 8];
  n: atomic u8 = 9;
  bx: Bx<[atomic u8; 2]> = Bx<[atomic u8; 2]>([1, 2]);
  p = P(1);
  let t = True;
  let r1 = first(b) == 3;
  let r2 = first(b) != 3;
  let r3 = zero() == first(b);
  let r4 = if t then zero() else first(b);
  let r5 = P::sf(i) != 7;
  let r6 = p.m(i) == 8;
  let r7 = g(bx) == 3;
  let r8 = one(n) == 9;
  let r9 = if t then zero() else one(n);
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A cell is borrowed where it stands, so a call that takes an object's
// cell `view` cannot also take the object `inout`: the borrow of the part
// and the one of the whole conflict, where a handle's copy did not.
TEST(Concurrency, ACellAndItsObjectConflict) {
  auto r = semaCheck(R"(class C { n: atomic int; }
fn held(c: view atomic int, o: inout C) -> int { return 1; }
fn both(c: view atomic int, o: view C) -> int { return 1; }
fn main() -> int {
  o: C = C(1);
  held(o.n, o);
  both(o.n, o);
  return 0;
})");
  expectErrors(r, {":6:13: error: 'o' contains 'o.n', passed to 'view' "
                   "parameter 'c'; it cannot also be passed to 'inout' "
                   "parameter 'o'"});
  expectCleanLines(r, {":7:"});
}

// A cell is move-only, so a `Copyable` bound refuses it and says why.
TEST(Concurrency, ACellDoesNotMeetCopyable) {
  auto r = semaCheck(R"(fn keep<T is Copyable>(x: T) -> T { return x; }
fn main() -> int {
  n: atomic int = 1;
  let k = keep<atomic int>(move n);
  return 0;
}
)");
  expectErrors(r, {":4:11: error: 'atomic int' does not implement trait "
                   "'Copyable', which 'keep' requires of 'T': an 'atomic' cell "
                   "is move-only: it is the storage it names, so a copy would "
                   "be a second cell"});
}

// A task handle is spent by `await` or `move`, and a borrow does neither: a
// `view` or `inout` local cannot name one.  A borrow of a call's own task
// would be the task's only name, and nothing could await it.
TEST(Concurrency, ABorrowCannotNameATask) {
  auto r = semaCheck(R"(async fn f(n: int) -> int { return n + 1; }
async fn main() -> int {
  let t = f(1);
  v: view = t;
  let u = f(2);
  x: inout = u;
  w: view = f(3);
  let k = fn() -> int { z: view = f(4); return 0; };
  return (await t) + (await u) + k();
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  const std::string why = "' cannot name a future: a future has one owner, "
                          "which awaits it or hands it on, and a borrow does "
                          "neither\n";
  expectErrors(r, {(":4:3: error: 'view' local 'v" + why).c_str(),
                   (":6:3: error: 'inout' local 'x" + why).c_str(),
                   (":7:3: error: 'view' local 'w" + why).c_str(),
                   (":8:25: error: 'view' local 'z" + why).c_str()});
  // The futures themselves are awaited: nothing more is said of them.
  EXPECT_EQ(r.Diagnostics.find("awaited"), std::string::npos) << r.Diagnostics;
}

// A `lock` block calls nothing that may wait (docs/design/concurrency.md,
// "`mutex` and `lock` blocks"): a function that takes a lock, runs a
// `parallel for`, awaits a task or blocks on input, itself or through the
// functions it calls.  The first of these is the one that never returned:
// `bump` takes the lock its caller holds.
TEST(Concurrency, ALockBlockCallsNothingThatWaits) {
  auto r = semaCheck(R"(import ::io;
class Counts { total: int; }
fn bump(c: mutex Counts) { lock c as v: inout { v.total += 1; } }
fn outer(c: mutex Counts) { bump(c); }
fn outer2(c: mutex Counts) { outer(c); }
fn deep4(c: mutex Counts) { outer2(c); }
fn deep5(c: mutex Counts) { deep4(c); }
fn deep6(c: mutex Counts) { deep5(c); }
fn sum(n: int) -> int { t = 0; parallel for i in 0..n { t += i; } return t; }
async fn work(n: int) -> int { return n + 1; }
fn waitFor(n: int) -> int { return await work(n); }
fn ask() -> int { input = io::stdin(); let s = input.readln(); return 1; }
fn plain(n: int) -> int { return n * 2; }
fn again(c: mutex Counts, n: int) -> int {
  lock c as v: inout { if n > 0 { v.total += again(c, n - 1); } }
  return n;
}
fn main() -> int {
  counts: mutex Counts = Counts(0);
  r = 0;
  lock counts as c: inout {
    c.total += plain(1);
    io::println(c.total);
    bump(counts);
    outer(counts);
    outer2(counts);
    deep6(counts);
    r = sum(4);
    r = waitFor(1);
    r = ask();
    r = again(counts, 1);
  }
  lock counts as c: view { r = plain(c.total); }
  return r;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 9u) << r.Diagnostics;
  const std::string cannot = "; a 'lock' block cannot call it\n";
  expectErrors(
      r,
      {// A function's own `lock` block is a `lock` block too.
       (":15:46: error: 'again' may wait (it takes a lock)" + cannot).c_str(),
       (":24:5: error: 'bump' may wait (it takes a lock)" + cannot).c_str(),
       (":25:5: error: 'outer' may wait (it takes a lock, through 'bump')" +
        cannot)
           .c_str(),
       (":26:5: error: 'outer2' may wait (it takes a lock, through 'outer' "
        "and 'bump')" +
        cannot)
           .c_str(),
       (":27:5: error: 'deep6' may wait (it takes a lock, through 'deep5', "
        "'deep4', 'outer2' and 2 more)" +
        cannot)
           .c_str(),
       (":28:9: error: 'sum' may wait (it runs a 'parallel for')" + cannot)
           .c_str(),
       (":29:9: error: 'waitFor' may wait (it awaits a task)" + cannot).c_str(),
       // Another module's function: its interface says that it may.
       (":30:9: error: 'ask' may wait (it calls 'File.readln', which may "
        "wait)" +
        cannot)
           .c_str(),
       (":31:9: error: 'again' may wait (it takes a lock)" + cannot).c_str()});
  // Printing, and a function that waits for nothing, are a block's to call.
  expectCleanLines(r, {":22:", ":23:", ":33:"});
}

// A `lock` block calls only what the compiler can resolve: a function value
// may run anything, and so may a method that a class the compiler does not
// know may override.  A program's main module knows every class derived
// from its own, and follows each override.
TEST(Concurrency, ALockBlockCallsOnlyWhatItCanResolve) {
  auto r = semaCheck(R"(class Counts { total: int; }
class Tool { step: (int) -> int; }
class Base { n: int; view fn size() -> int { return self.n; } }
class Wide extn Base { c: mutex Counts; view fn size() -> int { k = 0; lock self.c as v: view { k = v.total; } return k; } }
final class Leaf { n: int; view fn size() -> int { return self.n; } }
fn pick() -> (int) -> int { return fn(x: int) -> int { return x; }; }
fn callIt(f: (int) -> int) -> int { return f(2); }
fn viaTool(t: view Tool) -> int { return t.step(3); }
fn twice(f: (int) -> int) -> int { return callIt(f); }
fn main() -> int {
  counts: mutex Counts = Counts(0);
  let f = fn(x: int) -> int { return x + 1; };
  let t = Tool(f);
  let b: Base = Base(1);
  let leaf = Leaf(2);
  r = 0;
  lock counts as c: inout {
    r = f(1);
    r = t.step(1);
    r = pick()(1);
    r = callIt(f);
    r = viaTool(t);
    r = twice(f);
    r = b.size();
    r = leaf.size();
    let g = fn(x: int) -> int { return f(x); };
  }
  return r;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  const std::string may = " may run code that takes a lock";
  const std::string only =
      "; a 'lock' block calls only functions it can resolve\n";
  expectErrors(
      r, {(":18:9: error: 'f'" + may + only).c_str(),
          (":19:9: error: 't.step'" + may + only).c_str(),
          (":20:9: error: a function value" + may + only).c_str(),
          (":21:9: error: 'callIt'" + may +
           " (it calls 'f', a function value)" + only)
              .c_str(),
          (":22:9: error: 'viaTool'" + may +
           " (it calls 't.step', a function value)" + only)
              .c_str(),
          (":23:9: error: 'twice'" + may +
           " (it calls 'f', a function value, through 'callIt')" + only)
              .c_str(),
          // `b` may be a `Wide`, whose `size` takes a lock.
          (std::string(":24:9: error: 'Wide.size' may wait (it takes a lock)") +
           "; a 'lock' block cannot call it\n")
              .c_str()});
  // A `final` class's method is the one called; a lambda made in the block
  // runs when it is called.
  expectCleanLines(r, {":25:", ":26:"});

  // A module that others import does not know the classes they derive,
  // from an instance of a generic class too, unless it is `final`.
  auto open = semaCheck(R"(class Counts { total: int; }
class Base { n: int; view fn size() -> int { return self.n; } }
final class Leaf { n: int; view fn size() -> int { return self.n; } }
final class Box<T> { v: T; view fn get() -> int { return 1; } }
fn measure(c: mutex Counts, b: view Base, l: view Leaf, x: view Box<int>) -> int {
  r = 0;
  lock c as v: inout {
    r = b.size();
    r = l.size();
    r = x.get();
    v.total = r;
  }
  return r;
}
fn relay(b: view Base) -> int { return b.size(); }
fn held(c: mutex Counts, b: view Base) -> int {
  r = 0;
  lock c as v: inout { r = relay(b); }
  return r;
}
)");
  EXPECT_EQ(open.ErrorCount, 2u) << open.Diagnostics;
  expectErrors(
      open, {(":8:9: error: 'Base.size'" + may +
              " (a class derived from 'Base' may override it; a 'final class "
              "Base' has none)" +
              only)
                 .c_str(),
             (":18:28: error: 'relay'" + may +
              " (it calls 'Base.size', which a class derived from 'Base' may "
              "override; a 'final class Base' has none)" +
              only)
                 .c_str()});
  auto generic = semaCheck(R"(class Counts { total: int; }
class Box<T> { v: T; view fn get() -> int { return 1; } }
fn measure(c: mutex Counts, x: view Box<int>) -> int {
  r = 0;
  lock c as v: inout { r = x.get(); }
  return r;
}
)");
  EXPECT_EQ(generic.ErrorCount, 1u) << generic.Diagnostics;
  expectErrors(generic,
               {(":5:28: error: 'Box<int>.get'" + may +
                 " (a class derived from 'Box<int>' may override it; a "
                 "'final class Box' has none)" +
                 only)
                    .c_str()});
}

// What a `lock` block runs without writing a call is its to answer for too:
// a constructor, `==` (an `equals`), a text (a `toString`) and a `clone`.
// A generic function's block is checked by instance.  What a block lets go
// of is not followed: an object it makes is no call of its `__deinit__`
// (it may as well keep the object), which is held to a block's rule itself.
TEST(Concurrency, ALockBlocksHiddenCallsAreItsCalls) {
  auto r = semaCheck(R"(import ::io;
class Counts { total: int; }
class Gate {
  c: mutex Counts; n: int;
  view fn equals(other: Obj) -> bool { return self.pass() == 1; }
  view fn toString() -> Str { return Str(self.pass()); }
}
impl Gate {
  fn __init__(n: int) { self.c = Counts(n); self.n = n; lock self.c as v: inout { v.total = n; } }
  view fn pass() -> int { lock self.c as v: inout { v.total += 1; } return 1; }
  view fn peek() -> int { return self.n; }
}
impl Cloneable for Gate { view fn clone() -> Self { let g = Gate(self.pass()); return g; } }
class Loud { n: int; c: mutex Counts; }
impl Loud {
  fn __init__(n: int) { self.n = n; self.c = Counts(n); }
  fn __deinit__() { io::println(self.n); }
}
struct Meter { c: mutex Counts; }
impl Meter {
  view fn tick() -> int { lock self.c as v: inout { v.total += 1; } return 1; }
  view fn read() -> int { return 3; }
}
class Box<T> { v: T; view fn get() -> int { return 1; } }
fn fresh<T>(c: mutex Counts, x: view T) -> int { lock c as v: inout { v.total += 1; } return 1; }
async fn work(n: int) -> int { return n; }
fn quiet(n: int) -> int { let k = fn() -> int { return await work(1); }; return n; }
fn main() -> int {
  counts: mutex Counts = Counts(0);
  let g = Gate(1);
  let h = Gate(2);
  let m = Meter(Counts(3));
  let b = Box<int>(5);
  r = 0;
  lock counts as c: inout {
    r = g.pass();
    r = g.peek();
    let made = Gate(3);
    if g == h { r = 1; }
    io::println(g);
    let s = Str(g);
    let copy = g.clone();
    let loud = Loud(1);
    r = m.tick();
    r = m.read();
    r = b.get();
    r = fresh(counts, 1);
    r = quiet(1);
  }
  return r;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 8u) << r.Diagnostics;
  const std::string cannot = "; a 'lock' block cannot call it\n";
  expectErrors(
      r, {(":36:9: error: 'Gate.pass' may wait (it takes a lock)" + cannot)
              .c_str(),
          (":38:16: error: 'Gate' may wait (it takes a lock)" + cannot).c_str(),
          (":39:8: error: 'Gate.equals' may wait (it takes a lock, through "
           "'Gate.pass')" +
           cannot)
              .c_str(),
          (":40:5: error: '::io::println<Gate>' may wait (it takes a lock, "
           "through 'Gate.toString' and 'Gate.pass')" +
           cannot)
              .c_str(),
          (":41:13: error: 'Gate.toString' may wait (it takes a lock, through "
           "'Gate.pass')" +
           cannot)
              .c_str(),
          (":42:16: error: 'Gate.clone' may wait (it takes a lock, through "
           "'Gate')" +
           cannot)
              .c_str(),

          (":44:9: error: 'Meter.tick' may wait (it takes a lock)" + cannot)
              .c_str(),
          (":47:9: error: 'fresh<int>' may wait (it takes a lock)" + cannot)
              .c_str()});
  // A method that takes no lock; an object with a `__deinit__`, made in
  // the block; a function whose lambda awaits, which runs when the lambda
  // is called.
  expectCleanLines(r, {":37:", ":43:", ":45:", ":46:", ":48:"});
}

// A future started in a `lock` block never leaves it: a future is bound by
// `let`, and the block neither awaits nor returns.  Each is reported as
// never awaited, whatever its task's body does.
TEST(Concurrency, AFutureStartedInALockBlockNeverLeavesIt) {
  auto r = semaCheck(R"(import ::io;
class Counts { total: int; }
class Job { c: mutex Counts; n: int; }
impl Job {
  async view fn go() -> int { lock self.c as v: inout { v.total += 1; } return 1; }
  async view fn idle() -> int { return self.n; }
}
async fn bump(c: mutex Counts) -> int { lock c as v: inout { v.total += 1; } return 1; }
async fn quiet(n: int) -> int { return n + 1; }
async fn main() -> int {
  counts: mutex Counts = Counts(0);
  let j: atomic = Job(counts, 1);
  let t = quiet(0);
  n = await t;
  lock counts as c: inout {
    let u = bump(counts);
    c.total += 10;
  }
  lock counts as c: inout { let u = quiet(1); }
  lock counts as c: inout { let u = j.go(); }
  lock counts as c: inout { let u = j.idle(); }
  io::println(n);
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  const std::string never = ": error: future 'u' is never awaited: every path "
                            "awaits a future (or moves it) before its scope "
                            "ends\n";
  expectErrors(r, {(":16:5" + never).c_str(), (":19:29" + never).c_str(),
                   (":20:29" + never).c_str(), (":21:29" + never).c_str()});
}

// A `lock` block starts no task whose body waits: a task may run where it
// is started (the C backend runs it so), and its body is then the block's,
// taking the lock the block holds.  A function, a method and an override
// are followed as a call is; a task that waits for nothing is started.  A
// future that leaves the block does so as an argument, here of a function
// that awaits it, which the block cannot call either.
// An `await` refused where it is written (a `lock` block, a `parallel
// for` body) is the one error: its future is read as its value after it,
// never as a future that has no value yet or was never awaited.
TEST(Concurrency, ARefusedAwaitIsTheOneError) {
  auto r = semaCheck(R"(class Counts { total: int; }
class Node { id: int; }
async fn quiet(n: int) -> int { return n + 1; }
async fn mk(n: int) -> Node { return Node(n); }
fn main() -> int {
  let counts: mutex Counts = Counts(0);
  lock counts as c: inout {
    let u = quiet(1);
    await u;
    c.total = u;
    let w = mk(1);
    let n = await w;
    c.total += n.id + w.id;
  }
  total = 0;
  parallel for i in 0..4 {
    let t = quiet(i);
    await t;
    total += t;
  }
  return total;
}
)");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  const std::string inLock = "error: 'await' cannot be used in a 'lock' "
                             "block: the task would wait while it holds the "
                             "lock";
  expectErrors(r, {(":9:5: " + inLock).c_str(), (":12:13: " + inLock).c_str(),
                   ":17:13: error: a task cannot be started in a 'parallel "
                   "for' body",
                   ":18:5: error: 'await' cannot be used in a 'parallel for' "
                   "body"});
}

TEST(Concurrency, ALockBlockStartsNoTaskThatWaits) {
  auto r = semaCheck(R"(class Counts { total: int; }
class Job { c: mutex Counts; n: int; }
impl Job {
  async view fn go() -> int { lock self.c as v: inout { v.total += 1; } return 1; }
  async view fn idle() -> int { return self.n; }
}
class Base { n: int; async view fn step() -> int { return self.n; } }
class Slow extn Base { c: mutex Counts; async view fn step() -> int { lock self.c as v: view { } return 2; } }
async fn bump(c: mutex Counts) -> int { lock c as v: inout { v.total += 1; } return 1; }
async fn quiet(n: int) -> int { return n + 1; }
async fn relay(n: int) -> int { return await quiet(n); }
fn spend(t: future int) -> int { await t; return t; }
async fn main() -> int {
  counts: mutex Counts = Counts(0);
  let j: atomic = Job(counts, 1);
  let b: atomic Base = Base(1);
  lock counts as c: inout {
    c.total += spend(bump(counts));
  }
  lock counts as c: inout { c.total += spend(quiet(1)); }
  lock counts as c: inout { c.total += spend(j.go()); }
  lock counts as c: inout { c.total += spend(j.idle()); }
  lock counts as c: inout { c.total += spend(b.step()); }
  lock counts as c: inout { c.total += spend(relay(1)); }
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  // Each block's call of `spend` too, which awaits.
  EXPECT_EQ(r.ErrorCount, 10u) << r.Diagnostics;
  const std::string start =
      "; a 'lock' block cannot start it (a task may run where it is started)\n";
  const std::string spends = ":20:40: error: 'spend' may wait (it awaits a "
                             "task); a 'lock' block cannot call it";
  expectErrors(
      r,
      {(":18:22: error: 'bump' may wait (it takes a lock)" + start).c_str(),
       (":21:46: error: 'Job.go' may wait (it takes a lock)" + start).c_str(),
       // `b` may be a `Slow`.
       (":23:46: error: 'Slow.step' may wait (it takes a lock)" + start)
           .c_str(),
       (":24:46: error: 'relay' may wait (it awaits a task)" + start).c_str(),
       spends.c_str()});
  // What `quiet` and `idle` start waits for nothing.
  for (const char *line : {":20:46:", ":22:46:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << r.Diagnostics;
}

// The note under a `lock` block's error names the instance the block is in:
// a generic method's own, of a generic class too (not the class's).  And
// the advice to close a class comes after the calls the error goes
// through, and is not given for a class the module itself derives from.
TEST(Concurrency, ALockBlocksErrorNamesItsInstanceAndAdvisesWhatCanBeDone) {
  auto note = semaCheck(R"(class Counts { total: int; }
final class Gate { c: mutex Counts; }
impl Hashable for Gate {
  view fn hash() -> int { r = 0; lock self.c as v: inout { r = v.total; } return r; }
}
class GBox<T> { v: T; c: mutex Counts; }
impl GBox<T> {
  view fn via<U is Hashable>(x: view U) -> int {
    r = 0;
    lock self.c as k: inout { r = x.hash(); }
    return r;
  }
}
fn main() -> int {
  counts: mutex Counts = Counts(0);
  let a = GBox<int>(1, counts);
  let g = Gate(counts);
  r = a.via(2);
  r += a.via(g);
  return r;
}
)");
  EXPECT_EQ(note.ErrorCount, 1u) << note.Diagnostics;
  expectErrors(note,
               {":10:35: error: 'Gate.hash' may wait (it takes a lock); a "
                "'lock' block cannot call it\n",
                ":19:8: note: in instantiation of 'GBox<int>.via<Gate>' "
                "requested here\n"});
  EXPECT_EQ(note.Diagnostics.find("in instantiation of 'GBox<int>' "),
            std::string::npos)
      << note.Diagnostics;

  // A module that others import.
  auto advice = semaCheck(R"(class Counts { total: int; }
class Node { n: int;
  view fn size() -> int { return self.n; }
}
class Shape { n: int;
  view fn area() -> int { return self.n; }
}
final class Square extn Shape {
  view fn area() -> int { return self.n * self.n; }
}
fn sizeOf(x: view Node) -> int { return x.size(); }
fn twice(x: view Node) -> int { return sizeOf(x) * 2; }
fn tally(c: mutex Counts, x: view Node, s: view Shape) {
  lock c as v: inout { v.total += twice(x); }
  lock c as v: inout { v.total += s.area(); }
}
)");
  EXPECT_EQ(advice.ErrorCount, 2u) << advice.Diagnostics;
  expectErrors(
      advice,
      {":14:35: error: 'twice' may run code that takes a lock (it calls "
       "'Node.size', which a class derived from 'Node' may override, through "
       "'sizeOf'; a 'final class Node' has none); a 'lock' block calls only "
       "functions it can resolve\n",
       // `Shape` cannot be closed: the module derives `Square` from it.
       ":15:35: error: 'Shape.area' may run code that takes a lock (a class "
       "derived from 'Shape' may override it); a 'lock' block calls only "
       "functions it can resolve\n"});
}

// A buffer's one field is the runtime's buffer object, which the buffer's
// methods alone reach: the `==` and the text of a list, and of a value
// holding one, run nothing of the program's in a `lock` block.  A struct
// of the program's that has a buffer's name and shape is none: it holds
// whatever object it is given, whose `equals` may take a lock.
TEST(Concurrency, AListIsComparedAndPrintedInALockBlock) {
  auto fake = semaCheck(R"(import ::io;
class Counts { total: int; }
class Sneaky { c: mutex Counts;
  view fn equals(o: Obj) -> bool { lock self.c as v: inout { v.total += 1; } return 1 == 1; }
}
struct Buffer<T> { __data: Obj; }
impl Buffer<T> { view fn at(i: unsigned) -> int { return 0; } }
fn main() -> int {
  counts: mutex Counts = Counts(0);
  let a = Buffer<int>(Sneaky(counts));
  let b = Buffer<int>(Sneaky(counts));
  lock counts as c: inout {
    if a == b { c.total += 1; }
  }
  return 0;
}
)");
  EXPECT_EQ(fake.ErrorCount, 1u) << fake.Diagnostics;
  expectErrors(fake, {":13:8: error: 'Obj.equals' may run code that takes a "
                      "lock (a class derived from 'Obj' may override it); a "
                      "'lock' block calls only functions it can resolve\n"});

  auto r = semaCheck(R"(import ::io;
import ::collections as cl;
struct Batch { ids: cl::List<int>; }
class Jobs { done: cl::List<int>; todo: cl::List<int>; last: Batch; }
fn main() -> int {
  jobs: mutex Jobs = Jobs(cl::List<int>(), cl::List<int>(), Batch(cl::List<int>()));
  lock jobs as j: view {
    if j.done == j.todo { io::println("nothing left"); }
    io::println(j.todo);
    io::println(j.last);
    io::println(j.last == j.last);
  }
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A `__deinit__` runs where its object is let go of, inside a `lock` block
// too, by no call the block writes: its body is held to a block's rule.
// It takes no lock, runs no `parallel for`, and calls only what waits for
// nothing and what the compiler can resolve; of a class and of a struct.
TEST(Concurrency, ADeinitIsHeldToALockBlocksRule) {
  auto r = semaCheck(R"(import ::io;
class Counts { total: int; }
fn bump(c: mutex Counts) { lock c as v: inout { v.total += 1; } }
fn record(c: mutex Counts) { bump(c); }
fn quiet(n: int) -> int { return n + 1; }
class A { c: mutex Counts;
  fn __deinit__() { lock self.c as v: inout { v.total += 1; } }
}
class B { c: mutex Counts;
  fn __deinit__() { record(self.c); }
}
class C { n: int;
  fn __deinit__() { t = 0; parallel for i in 0..4 { t += i; } io::println(t); }
}
class D { f: (int) -> int;
  fn __deinit__() { io::println(self.f(1)); }
}
class E { n: int;
  fn __deinit__() {
    io::println(quiet(self.n));
    let g = fn(c: mutex Counts) { lock c as v: inout { v.total += 1; } };
  }
}
struct F { c: mutex Counts; }
impl F {
  fn __deinit__() { bump(self.c); }
}
class G { n: atomic int;
  fn __deinit__() { self.n += 1; }
}
class H { n: int;
  fn __deinit__() { input = io::stdin(); let line = input.readln(); }
}
class Base { n: int;
  view fn size() -> int { return self.n; }
  fn __deinit__() { io::println(self.size()); }
}
class Slow extn Base { c: mutex Counts;
  view fn size() -> int { r = 0; lock self.c as v: view { r = v.total; } return r; }
}
class GBox<T> { v: T; c: mutex Counts; }
impl GBox<T> {
  fn __deinit__() { bump(self.c); }
}
fn main() -> int {
  counts: mutex Counts = Counts(0);
  let a = A(counts);
  let b = B(counts);
  let c = C(1);
  let d = D(fn(n: int) -> int { return n; });
  let e = E(1);
  let f = F(counts);
  let g = G(0);
  let h = H(1);
  let s = Slow(1, counts);
  let x = GBox<int>(1, counts);
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 8u) << r.Diagnostics;
  const std::string may = " (it may run in a 'lock' block)\n";
  expectErrors(
      r,
      {":7:21: error: a '__deinit__' cannot take a lock: it may run in a "
       "'lock' block\n",
       (":10:21: error: 'record' may wait (it takes a lock, through 'bump'); "
        "a '__deinit__' cannot call it" +
        may)
           .c_str(),
       ":13:37: error: a '__deinit__' cannot run a 'parallel for': it may "
       "run in a 'lock' block\n",
       (":16:33: error: 'self.f' may run code that takes a lock; a "
        "'__deinit__' calls only functions it can resolve" +
        may)
           .c_str(),
       (":26:21: error: 'bump' may wait (it takes a lock); a '__deinit__' "
        "cannot call it" +
        may)
           .c_str(),
       (":32:53: error: 'File.readln' may wait; a '__deinit__' cannot call "
        "it" +
        may)
           .c_str(),
       // A `Base` being destroyed may be a `Slow`.
       (":36:33: error: 'Slow.size' may wait (it takes a lock); a "
        "'__deinit__' cannot call it" +
        may)
           .c_str(),
       // A generic class's, in the instance.
       (":43:21: error: 'bump' may wait (it takes a lock); a '__deinit__' "
        "cannot call it" +
        may)
           .c_str(),
       ":56:11: note: in instantiation of 'GBox<int>' requested here\n"});
  // A lambda that takes a lock, which runs when it is called; an `atomic`
  // cell's count.
  expectCleanLines(r, {":19:", ":20:", ":21:", ":29:"});

  // In a module that others import, a class's `__deinit__` calls no method
  // an importer's class may override, a `toString` or an `equals` it does
  // not declare too: one of an `impl` block, or of a `final` class.
  auto lib = semaCheck(R"(import ::io;
class Shape { n: int;
  view fn area() -> int { return self.n; }
  fn __deinit__() { io::println(self.area()); }
}
impl Shape { view fn side() -> int { return self.n; } }
class Plain { n: int;
  fn __deinit__() { io::println(self.side()); }
}
impl Plain { view fn side() -> int { return self.n; } }
final class Leaf { n: int;
  view fn area() -> int { return self.n; }
  fn __deinit__() { io::println(self.area()); io::println(self); }
}
class Bare { n: int; other: Bare?;
  fn __deinit__() {
    io::println(self);
    match self.other { o: view Bare { if self == o { io::println("same"); } } None { } }
  }
}
)");
  EXPECT_EQ(lib.ErrorCount, 3u) << lib.Diagnostics;
  const std::string only = "; a '__deinit__' calls only functions it can "
                           "resolve (it may run in a 'lock' block)\n";
  expectErrors(
      lib,
      {(":4:33: error: 'Shape.area' may run code that takes a lock (a class "
        "derived from 'Shape' may override it; a 'final class Shape' has "
        "none)" +
        only)
           .c_str(),
       (":17:5: error: '::io::println<Bare>' may run code that takes a lock "
        "(it calls 'Bare.toString', which a class derived from 'Bare' may "
        "override; a 'final class Bare' has none)" +
        only)
           .c_str(),
       (":18:42: error: 'Bare.equals' may run code that takes a lock (a class "
        "derived from 'Bare' may override it; a 'final class Bare' has none)" +
        only)
           .c_str()});

  // What a block lets go of then waits for nothing: an object moved into
  // it, made in it, or assigned over in its cell.  A `__deinit__` compares
  // and prints a list, whose buffer object is the runtime's.  A free
  // function of the name is no deinitializer.
  auto ok = semaCheck(R"(import ::io;
import ::collections as cl;
class Counts { total: int; }
fn __deinit__(c: mutex Counts) { lock c as v: inout { v.total += 1; } }
class Job { done: cl::List<int>; todo: cl::List<int>;
  fn __deinit__() {
    if self.done == self.todo { io::println("nothing left"); }
    io::println(self.todo);
  }
}
class Res { name: Str;
  fn __deinit__() { io::println("closing " + self.name); }
}
class Slot { held: Res; }
fn main() -> int {
  slot: mutex Slot = Slot(Res("a"));
  r = Res("b");
  lock slot as s: inout {
    let mine = move r;
    let made = Res("c");
    s.held = Res("d");
  }
  counts: mutex Counts = Counts(0);
  __deinit__(counts);
  let j = Job(cl::List<int>(), cl::List<int>());
  return 0;
}
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
}

// A generic type's `__deinit__` reached through the fields of other
// templates' instances: its error names each instantiation on the way, as
// an error in the type's signature does, where it named the innermost
// alone (its body is checked after the instantiations it was asked for
// in).  A class's and a struct's, asked for from a body and from a field
// of a class that is not generic.
TEST(Concurrency, ADeinitsErrorNotesEveryInstantiation) {
  // The errors and notes, one per line, without the file's name and the
  // source shown under each.
  auto summary = [](const std::string &diags) {
    std::istringstream in(diags);
    std::string out;
    for (std::string line; std::getline(in, line);)
      if (line.find(": error: ") != std::string::npos ||
          line.find(": note: ") != std::string::npos)
        out += line.substr(line.find(".pkn:") + 4) + "\n";
    return out;
  };
  auto r = semaCheck(R"(class Counts { total: int; }
fn bump(c: mutex Counts) { lock c as v: inout { v.total += 1; } }
class Inner<T> { v: T; c: mutex Counts; }
impl Inner<T> {
  fn __deinit__() { lock self.c as v: inout { v.total += 1; } }
}
struct SInner<T> { v: T; c: mutex Counts; }
impl SInner<T> {
  fn __deinit__() { bump(self.c); }
}
class Mid<T> { i: Inner<T>?; s: SInner<T>?; }
class Outer<T> { m: Mid<T>?; }
fn main() -> int {
  let o = Outer<int>(None);
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  const std::string chain =
      ":12:18: note: in instantiation of 'Mid<int>' requested here\n"
      ":14:11: note: in instantiation of 'Outer<int>' requested here\n";
  EXPECT_EQ(summary(r.Diagnostics),
            ":9:21: error: 'bump' may wait (it takes a lock); a '__deinit__' "
            "cannot call it (it may run in a 'lock' block)\n"
            ":11:30: note: in instantiation of 'SInner<int>' requested "
            "here\n" +
                chain +
                ":5:21: error: a '__deinit__' cannot take a lock: it may run "
                "in a 'lock' block\n"
                ":11:16: note: in instantiation of 'Inner<int>' requested "
                "here\n" +
                chain)
      << r.Diagnostics;

  // An instance a field of a class asked for before the bodies are
  // checked, a struct's on the way.
  auto early = semaCheck(R"(class Counts { total: int; }
class Inner<T> { v: T; c: mutex Counts; }
impl Inner<T> {
  fn __deinit__() { lock self.c as v: inout { v.total += 1; } }
}
class Mid<T> { i: Inner<T>?; }
struct Outer<T> { m: Mid<T>?; }
class Holder { o: Outer<int>?; }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(early.Ok);
  EXPECT_EQ(summary(early.Diagnostics),
            ":4:21: error: a '__deinit__' cannot take a lock: it may run in a "
            "'lock' block\n"
            ":6:16: note: in instantiation of 'Inner<int>' requested here\n"
            ":7:19: note: in instantiation of 'Mid<int>' requested here\n"
            ":8:16: note: in instantiation of 'Outer<int>' requested here\n")
      << early.Diagnostics;
}

// The lock and `parallel for` rules' errors in a body whose result is
// inferred note the instantiations it was first used in, as its other
// errors do: `S<int>`, which a field asks for before the bodies are
// checked, has an inferred `static fn go` that `u1<int>` and `u0<int>`
// call first.  (They noted `S<int>` alone: the instance's entry for them
// was written again from its request's frames after its first use had
// written it.)
TEST(Concurrency, ARulesErrorInAnInferredBodyNotesItsUses) {
  auto summary = [](const std::string &diags) {
    std::istringstream in(diags);
    std::string out;
    for (std::string line; std::getline(in, line);)
      if (line.find(": error: ") != std::string::npos ||
          line.find(": note: ") != std::string::npos)
        out += line.substr(line.find(".pkn:") + 4) + "\n";
    return out;
  };
  auto program = [](const std::string &inLambda) {
    return "import ::io;\n"
           "class Counts { total: int; }\n"
           "fn bump(c: mutex Counts) { lock c as v: inout { v.total += 1; } }\n"
           "fn log(i: int) { io::println(i); }\n"
           "struct S<T> { v: int; }\n"
           "impl S<T> { static fn go(c: mutex Counts) => (fn() -> int { " +
           inLambda +
           " return 1; })(); }\n"
           "class Holder { s: S<int>?; }\n"
           "fn u1<T>(c: mutex Counts) => S<T>::go(c);\n"
           "fn u0<T>(c: mutex Counts) => u1<T>(c);\n"
           "fn main() -> int { counts: mutex Counts = Counts(0); return "
           "u0<int>(counts); }\n";
  };
  const std::string notes =
      ":7:16: note: in instantiation of 'S<int>' requested here\n"
      ":9:30: note: in instantiation of 'u1<int>' requested here\n"
      ":10:61: note: in instantiation of 'u0<int>' requested here\n";
  auto lock = semaCheck(program("lock c as v: inout { bump(c); }"));
  EXPECT_FALSE(lock.Ok);
  EXPECT_EQ(summary(lock.Diagnostics),
            ":6:82: error: 'bump' may wait (it takes a lock); a 'lock' block "
            "cannot call it\n" +
                notes)
      << lock.Diagnostics;
  auto parallel = semaCheck(program("parallel for i in 0..4 { log(i); }"));
  EXPECT_FALSE(parallel.Ok);
  EXPECT_EQ(summary(parallel.Diagnostics),
            ":6:86: error: a 'parallel for' body cannot call 'log', which "
            "calls '::io::println<int>', which calls '::io::_println', which "
            "is not par-safe\n" +
                notes)
      << parallel.Diagnostics;
}

// A result's form is its value's (#554): a `mutex` or `atomic` result is a
// handle a `parallel for` body may read, but its errors are values each
// iteration copies, so they are plain ones, as anywhere else.  An error
// holding a `shared Node` had its count changed from the pool's threads.
TEST(Concurrency, AParallelBodyReadsAResultWithPlainErrors) {
  auto r = semaCheck(R"(
class Node { id: int; }
struct E is Raisable { s: shared Node; }
impl E { view fn message() -> Str => "E"; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
fn fail(s: shared Node) -> Node ! E { raise E(s); }
fn both(s: shared Node) -> Node ! E | D { raise D(3); }
fn plain() -> Node ! D { raise D(7); }
struct C is Raisable { hits: atomic int; }
impl C { view fn message() -> Str => "C"; }
fn cell() -> Node ! C { raise C(0); }
fn main() -> int {
  let s: shared Node = Node(1);
  let z: atomic Node ! E = fail(s);
  let m: mutex Node ! E = fail(s);
  let y: atomic Node ! E | D = both(s);
  let d: atomic Node ! D = plain();
  let c: mutex Node ! D = plain();
  let k: atomic Node ! C = cell();
  total: atomic int = 0;
  parallel for i in 0..4 {
    match z { n: view Node { } ! e: view E { total += e.s.id; } }
    match m { n: view Node { } ! e: view E { } }
    match y { n: view Node { } ! e: view E { } ! e: view D { } }
    match d { n: view Node { } ! e: view D { total += e.code; } }
    match c { n: view Node { } ! e: view D { total += e.code; } }
    match k { n: view Node { } ! e: view C { total += e.hits; } }
  }
  return total;
}
)");
  const std::string why = " cannot be used in a 'parallel for' body: its "
                          "error 'E' is no value of plain parts: its field "
                          "'s' is a 'shared Node'";
  // An error holding a cell is copied too, though a value's cells are
  // reached where they stand.
  expectErrors(
      r, {(":23:11: error: 'z' (an 'atomic Node ! E')" + why).c_str(),
          (":24:11: error: 'm' (a 'mutex Node ! E')" + why).c_str(),
          (":25:11: error: 'y' (an 'atomic Node ! D | E')" + why).c_str(),
          ":28:11: error: 'k' (an 'atomic Node ! C') cannot be used in a "
          "'parallel for' body: its error 'C' is no value of plain parts: its "
          "field 'hits' is an 'atomic int'"});
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
}
