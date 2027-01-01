// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// CodeGen / E2E tests: error results (docs/language/20-errors.md).  A result
// is held as its carrier, a tagged union: `raise` writes the function's
// result and leaves as a `return` does, a failing `try` passes its error up
// after releasing what its statement holds, and `match` switches on the
// tag.  Every program runs with the heap tracked and leaves no block live.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

/// Errors of each kind the programs raise: classes, a struct, a class and
/// its subclass.
const char *kErrors = R"pkn(import ::io;
class A;
impl A { view fn message() -> Str { return "A"; } }
impl Raisable for A;
class B;
impl B { view fn message() -> Str { return "B"; } }
impl Raisable for B;
class Cc;
impl Cc { view fn message() -> Str { return "C"; } }
impl Raisable for Cc;
class Base;
impl Base { view fn message() -> Str { return "Base"; } }
impl Raisable for Base;
class Sub extn Base;
)pkn";

/// Run kErrors and then @p program with the heap tracked: its output, and
/// no block left live.
std::string run(const std::string &program, const char *label) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kErrors) + program);
  EXPECT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  g.expectNoLeaks(label);
  return r.StdOut;
}

} // namespace

TEST(ErrorResultCodeGen, RaiseTryAndMatch) {
  EXPECT_EQ(run(R"pkn(class NotFound { name: Str; }
impl NotFound {
  fn __init__(name: Str) { self.name = move name; }
  view fn message() -> Str { return "not found: " + self.name; }
}
impl Raisable for NotFound;
struct BadPort { port: int; }
impl BadPort { view fn message() -> Str { return "bad port"; } }
impl Raisable for BadPort;
fn find(k: int) -> Str ! NotFound {
  if k < 0 { raise NotFound("neg"); }
  return "found " + Str(k);
}
fn port(p: int) -> int ! BadPort | NotFound {
  if p > 65535 { raise BadPort(p); }
  let s = try find(p - 100);
  io::println(s);
  return p;
}
fn main() -> int {
  match port(180) {
    v: int { io::println("ok " + Str(v)); }
    ! e: BadPort { io::println("badport " + Str(e.port)); }
    ! e: NotFound { io::println(e.message()); }
  }
  match port(80) {
    v: int { io::println("ok " + Str(v)); }
    e: _ { io::println(e.message()); }
  }
  match port(70000) {
    v: int { io::println("ok " + Str(v)); }
    ! e: BadPort { io::println("badport " + Str(e.port)); }
    _ { io::println("other"); }
  }
  return 0;
}
)pkn",
                "RaiseTryAndMatch"),
            "found 80\nok 180\nnot found: neg\nbadport 70000\n");
}

TEST(ErrorResultCodeGen, NoValueResults) {
  // `! E`: the end of the body and `return;` are the success, and so are
  // they in an `async fn`.
  EXPECT_EQ(run(R"pkn(fn nothing() -> ! A { }
fn early(c: bool) -> ! A {
  if c { return; }
  raise A();
}
fn useIt(c: bool) -> ! B | A {
  try early(c);
  io::println("after early");
}
async fn later(c: bool) -> ! A {
  if c { return; }
  raise A();
}
async fn ended() -> ! A { }
fn main() -> int {
  match nothing() { void { io::println("nothing ok"); } ! e: A { } }
  match early(True) { void { io::println("early ok"); } ! e: A { } }
  match early(False) { void { } ! e: A { io::println("early A"); } }
  match useIt(False) { void { } e: _ { io::println("use " + e.message()); } }
  match useIt(True) { void { io::println("use ok"); } e: _ { } }
  match await later(True) { void { io::println("later ok"); } ! e: A { } }
  match await later(False) { void { } ! e: A { io::println("later A"); } }
  match await ended() { void { io::println("ended ok"); } ! e: A { } }
  return 0;
}
)pkn",
                "NoValueResults"),
            "nothing ok\nearly ok\nearly A\nuse A\nafter early\nuse ok\n"
            "later ok\nlater A\nended ok\n");
}

TEST(ErrorResultCodeGen, WideningRemapsTags) {
  // The callee's set is ordered otherwise than the caller's: each error
  // keeps its type through the widening switch, into a new local and by
  // an assignment over a result that holds an error.
  EXPECT_EQ(
      run(R"pkn(fn fb(c: bool) -> int ! B { if c { raise B(); } return 2; }
fn widen(c: bool) -> int ! A | B | Cc {
  let r: int ! A | B = fb(c);
  let w: int ! Cc | B | A = move r;
  return w;
}
fn show(r: int ! A | B | Cc) {
  match r {
    n: int { io::println("value " + Str(n)); }
    ! e: view A { io::println("A"); }
    ! e: view B { io::println("B"); }
    ! e: view Cc { io::println("C"); }
  }
}
fn assignOver() {
  w: int ! A | B = 1;
  w = fb(True);
  match w {
    n: int { io::println("n"); }
    e: view _ { io::println("assigned " + e.message()); }
  }
  w = fb(False);
  match w {
    n: int { io::println("assigned " + Str(n)); }
    e: view _ { }
  }
}
fn main() -> int {
  show(widen(False));
  show(widen(True));
  assignOver();
  return 0;
}
)pkn",
          "WideningRemapsTags"),
      "value 2\nB\nassigned B\nassigned 2\n");
}

TEST(ErrorResultCodeGen, AnArrayLiteralWidensItsResults) {
  // An array literal's results join as a conditional's arms do (#500): each
  // element is rebuilt as the joined type, a subclass error keeps its class,
  // a set's errors keep theirs, and set values join a larger one.
  EXPECT_EQ(run(R"pkn(class Node { v: int; }
fn hb(ok: bool) -> int ! Base { if ok { return 1; } raise Base(); }
fn hs(ok: bool) -> int ! Sub { if ok { return 2; } raise Sub(); }
fn nb(ok: bool) -> shared view Node ! Base { if ok { return Node(3); } raise Base(); }
fn ns(ok: bool) -> shared view Node ! Sub { if ok { return Node(4); } raise Sub(); }
fn vb(ok: bool) -> ! Base { if not ok { raise Base(); } }
fn vs(ok: bool) -> ! Sub { if not ok { raise Sub(); } }
fn ja(ok: bool) -> int ! A { if ok { return 5; } raise A(); }
fn jb(ok: bool) -> int ! B { if ok { return 6; } raise B(); }
fn ba(ok: bool) -> int ! B | A { if ok { return 7; } raise B(); }
fn abc(k: int) -> int ! A | B | Cc {
  if k == 0 { return 8; }
  if k == 1 { raise A(); }
  raise Cc();
}
fn base(r: view int ! Base) {
  match r {
    n: int { io::println(Str(n)); }
    ! s: view Sub { io::println("Sub"); }
    ! e: view Base { io::println("Base"); }
  }
}
fn set(r: view int ! A | B | Cc) {
  match r {
    n: int { io::println(Str(n)); }
    ! e: view A { io::println("A"); }
    ! e: view B { io::println("B"); }
    ! e: view Cc { io::println("C"); }
  }
}
fn main() -> int {
  let xs = [hb(True), hs(False), hs(True), hb(False)];
  for i in 0..4 { base(xs[i]); }
  let nn = [[hs(False), hb(True)], [hb(False), hs(True)]];
  for i in 0..2 { for j in 0..2 { base(nn[i][j]); } }
  let ss = [ns(True), nb(False), ns(False), nb(True)];
  for i in 0..4 {
    match ss[i] {
      n: view Node { io::println(Str(n.v)); }
      ! s: view Sub { io::println("Sub"); }
      ! e: view Base { io::println("Base"); }
    }
  }
  let vv = [vs(False), vb(True), vb(False)];
  for i in 0..3 {
    match vv[i] {
      void { io::println("ok"); }
      ! s: view Sub { io::println("Sub"); }
      ! e: view Base { io::println("Base"); }
    }
  }
  let ws = [ja(False), jb(False), ba(True), abc(2), abc(0)];
  for i in 0..5 { set(ws[i]); }
  match abc(1) {
    n: int { }
    x: _ {
      match ba(False) {
        m: int { }
        y: _ {
          let es = [move y, move x];
          for i in 0..2 {
            match es[i] {
              a: view A { io::println("set A"); }
              b: view B { io::println("set B"); }
              c: view Cc { io::println("set C"); }
            }
          }
        }
      }
    }
  }
  return 0;
}
)pkn",
                "ArrayLiteralWidens"),
            "1\nSub\n2\nBase\nSub\n1\nBase\n2\n4\nBase\nSub\n3\nSub\nok\nBase\n"
            "A\nB\n7\nC\n8\nset B\nset A\n");
}

TEST(ErrorResultCodeGen, AnArrayLiteralJoinsAnErrorBesideASetValue) {
  // An error beside a set value it is a member of joins as a conditional's
  // arms do (#500): each error is rebuilt as a set value of its own class,
  // a heap-holding error included, and the errors before the set value
  // that first joined to their common class find it too.
  EXPECT_EQ(run(R"pkn(class Named { name: Str; }
impl Named {
  fn __init__(name: Str) { self.name = move name; }
  view fn message() -> Str { return "named " + self.name; }
}
impl Raisable for Named;
fn nb(k: int) -> int ! Named | B {
  if k == 0 { return 1; }
  if k == 1 { raise Named("r" + Str(k)); }
  raise B();
}
fn bc(k: int) -> int ! Base | Cc {
  if k == 0 { return 2; }
  if k == 1 { raise Sub(); }
  raise Cc();
}
fn main() -> int {
  match nb(2) {
    n: int { }
    e: _ {
      let es = [Named("one"), move e, Named("two")];
      for i in 0..3 {
        match es[i] {
          x: view Named { io::println(x.message()); }
          b: view B { io::println("B"); }
        }
      }
    }
  }
  match nb(1) {
    n: int { }
    e: _ {
      let es = [Named("p"), B(), move e, B()];
      for i in 0..4 {
        match es[i] {
          x: view Named { io::println(x.message()); }
          b: view B { io::println("B"); }
        }
      }
    }
  }
  match bc(2) {
    n: int { }
    e: _ {
      let es = [Sub(), move e, Base(), Cc()];
      for i in 0..4 {
        match es[i] {
          s: view Sub { io::println("Sub"); }
          b: view Base { io::println("Base"); }
          c: view Cc { io::println("C"); }
        }
      }
    }
  }
  return 0;
}
)pkn",
                "ErrorBesideSetValue"),
            "named one\nB\nnamed two\nnamed p\nB\nnamed r1\nB\nSub\nC\nBase\n"
            "C\n");
}

namespace {

/// What the cleanup tests share: objects and values whose `__deinit__`s
/// print, and a call that fails on request.
const char *kCleanup = R"pkn(class Res { id: int; }
impl Res {
  fn __init__(id: int) { self.id = id; }
  fn __deinit__() { io::println("free " + Str(self.id)); }
}
struct Lease { id: int; }
impl Lease {
  fn __deinit__() { io::println("return " + Str(self.id)); }
}
class Fail { why: Str; }
impl Fail {
  fn __init__(why: Str) { self.why = move why; }
  fn __deinit__() { io::println("fail dies"); }
  view fn message() -> Str { return self.why.clone(); }
}
impl Raisable for Fail;
struct Config { name: Str; port: int; }
enum Pair { Two(a: Res, b: int), Empty }
fn mk(id: int) -> Res { return Res(id); }
fn g(c: bool) -> int ! Fail {
  if c { raise Fail("g failed"); }
  return 7;
}
fn use3(a: Res, n: int, b: Res) -> int { return a.id + n + b.id; }
fn report(r: int ! Fail) {
  match r {
    n: int { io::println("ok " + Str(n)); }
    ! e: view Fail { io::println("error " + e.message()); }
  }
}
)pkn";

std::string runCleanup(const std::string &program, const char *label) {
  return run(std::string(kCleanup) + program, label);
}

} // namespace

TEST(ErrorResultCodeGen, AFailingTryInAnArgumentListReleasesWhatItHolds) {
  // `mk(10)` is held when `g` fails; `mk(20)` never runs.  The error dies
  // once, where it is handled.
  EXPECT_EQ(runCleanup(R"pkn(fn call(c: bool) -> int ! Fail {
  let l = Lease(1);
  let n = use3(mk(10), try g(c), mk(20));
  io::println("use3 " + Str(n));
  return n;
}
fn main() -> int {
  report(call(False));
  io::println("--");
  report(call(True));
  return 0;
}
)pkn",
                       "ArgumentList"),
            "free 20\nfree 10\nuse3 37\nreturn 1\nok 37\n--\nfree 10\n"
            "return 1\nerror g failed\nfail dies\n");
}

TEST(ErrorResultCodeGen, AFailingTryInALiteralOrAVariantReleasesItsElements) {
  EXPECT_EQ(runCleanup(R"pkn(fn literal(c: bool) -> int ! Fail {
  let xs = [mk(30), mk(31), Res(try g(c))];
  io::println("literal " + Str(xs[2].id));
  return 0;
}
fn tuple(c: bool) -> int ! Fail {
  let t = (mk(35), try g(c));
  return t.1;
}
fn variant(c: bool) -> int ! Fail {
  let p = Pair::Two(mk(40), try g(c));
  return 0;
}
fn nested(c: bool) -> int ! Fail {
  let t = [(mk(45), (mk(46), try g(c)))];
  return 0;
}
fn first(xs: [Res; 2]) -> int { return xs[0].id; }
fn argument(c: bool) -> int ! Fail {
  return first([mk(70), Res(try g(c))]);
}
fn main() -> int {
  report(literal(False));
  report(literal(True));
  io::println("--");
  report(tuple(True));
  io::println("--");
  report(variant(True));
  io::println("--");
  report(nested(True));
  io::println("--");
  report(argument(True));
  report(argument(False));
  return 0;
}
)pkn",
                       "LiteralAndVariant"),
            "literal 7\nfree 30\nfree 31\nfree 7\nok 0\nfree 30\nfree 31\n"
            "error g failed\nfail dies\n--\nfree 35\nerror g failed\n"
            "fail dies\n--\nfree 40\nerror g failed\nfail dies\n--\n"
            "free 45\nfree 46\nerror g failed\nfail dies\n--\nfree 70\n"
            "error g failed\nfail dies\nfree 70\nfree 7\nok 70\n");
}

TEST(ErrorResultCodeGen, AFailingTryInADeclarationsOrAReturnsValue) {
  // `let c = Config(name, try g(c));`, `return Config(name, try g(c));`,
  // `raise Wrapped(msg, try where());`: what was built is released, and the
  // result holds the error alone.
  EXPECT_EQ(runCleanup(R"pkn(class Wrapped { msg: Str; at: Res; }
impl Wrapped { view fn message() -> Str { return self.msg.clone(); } }
impl Raisable for Wrapped;
fn where(c: bool) -> Res ! Fail { if c { raise Fail("where failed"); } return Res(5); }
fn config(name: Str, c: bool) -> Config ! Fail {
  let cfg = Config(move name, try g(c));
  return cfg;
}
fn config2(name: Str, c: bool) -> Config ! Fail {
  return Config(move name, try g(c));
}
fn wrapped(c: bool) -> int ! Wrapped | Fail {
  raise Wrapped("wrapped", try where(c));
}
async fn configAsync(c: bool) -> (Res, int) ! Fail {
  return (Res(1), try g(c));
}
async fn wrappedAsync(c: bool) -> int ! Wrapped | Fail {
  raise Wrapped("wrapped async", try where(c));
}
fn main() -> int {
  match config("cfg", True) {
    c: Config { }
    ! e: Fail { io::println("config " + e.message()); }
  }
  match config2("cfg2", True) {
    c: Config { }
    ! e: Fail { io::println("config2 " + e.message()); }
  }
  match config2("cfg3", False) {
    c: Config { io::println("config " + c.name); }
    ! e: Fail { }
  }
  match wrapped(False) { n: int { } e: _ { io::println(e.message()); } }
  match wrapped(True) { n: int { } e: _ { io::println(e.message()); } }
  match await configAsync(True) {
    c: (Res, int) { }
    ! e: Fail { io::println("async " + e.message()); }
  }
  match await wrappedAsync(False) { n: int { } e: _ { io::println(e.message()); } }
  match await wrappedAsync(True) { n: int { } e: _ { io::println(e.message()); } }
  return 0;
}
)pkn",
                       "DeclarationAndReturn"),
            "config g failed\nfail dies\nconfig2 g failed\nfail dies\n"
            "config cfg3\nwrapped\nfree 5\nwhere failed\nfail dies\nfree 1\n"
            "async g failed\nfail dies\nwrapped async\nfree 5\nwhere failed\n"
            "fail dies\n");
}

TEST(ErrorResultCodeGen, ShortCircuitsAndConditionalsReleaseTheirOwnPath) {
  // `c && use3(mk(), try g(), mk())` with `c` false, then a `return`; a
  // conditional with each `c`.
  EXPECT_EQ(runCleanup(R"pkn(fn short(c: bool, d: bool) -> int ! Fail {
  let ok = c and use3(mk(50), try g(d), mk(51)) > 0;
  if not ok { return 0; }
  return 1;
}
fn cond(c: bool, d: bool) -> int ! Fail {
  let n = if c then use3(mk(60), try g(d), mk(61)) else 0;
  return n;
}
fn main() -> int {
  report(short(False, True));
  report(short(True, True));
  report(cond(False, True));
  report(cond(True, True));
  report(cond(True, False));
  return 0;
}
)pkn",
                       "ShortCircuits"),
            "ok 0\nfree 50\nerror g failed\nfail dies\nok 0\nfree 60\n"
            "error g failed\nfail dies\nfree 61\nfree 60\nok 128\n");
}

TEST(ErrorResultCodeGen, ErrorsThatRunADeinit) {
  // A struct error with a `__deinit__` in a set: it runs once, never for a
  // zeroed variant; a Copyable result with a `shared` field widened from a
  // variable keeps its value and its count.
  EXPECT_EQ(run(R"pkn(struct Errno { n: int; }
impl Errno {
  fn __deinit__() { io::println("errno dies " + Str(self.n)); }
  view fn message() -> Str { return "errno " + Str(self.n); }
}
impl Raisable for Errno;
class Other;
impl Other { view fn message() -> Str { return "other"; } }
impl Raisable for Other;
class Node { v: int; }
struct Tag { s: shared view Node; }
impl Tag { view fn message() -> Str { return "tag " + Str(self.s.v); } }
impl Raisable for Tag;
fn code(k: int) -> int ! Errno | Other {
  if k == 1 { raise Errno(1); }
  if k == 2 { raise Other(); }
  return 0;
}
fn tagged(n: shared view Node) -> int ! Tag { raise Tag(n); }
fn main() -> int {
  match code(1) { n: int { } e: _ { io::println(e.message()); } }
  match code(2) { n: int { } e: _ { io::println(e.message()); } }
  let node: shared view = Node(9);
  let t = tagged(node);
  let w: int ! Tag | Other = t;
  match w {
    n: int { }
    ! e: Tag { io::println(e.message()); }
    ! e: view Other { }
  }
  match t {
    n: int { }
    ! e: Tag { io::println("still " + e.message()); }
  }
  return 0;
}
)pkn",
                "Deinit"),
            "errno 1\nerrno dies 1\nother\ntag 9\nstill tag 9\n");
}

TEST(ErrorResultCodeGen, ArmsOfAResult) {
  // A strict subclass's arm tests the error's class; a borrowing `match`'s
  // `e: _` takes one error, or several.
  EXPECT_EQ(run(R"pkn(fn sub(k: int) -> int ! Base | A {
  if k == 1 { raise Sub(); }
  if k == 2 { raise Base(); }
  return 3;
}
fn three(k: int) -> int ! A | B | Cc {
  if k == 0 { raise A(); }
  if k == 1 { raise B(); }
  return 1;
}
fn borrowOne(r: view int ! A | B | Cc) {
  match r {
    n: int { io::println("n"); }
    ! a: view A { io::println("a"); }
    ! b: view B { io::println("b"); }
    e: view _ { io::println("one " + e.message()); }
  }
}
fn main() -> int {
  for k in 0..3 {
    match sub(k) {
      n: int { io::println("value " + Str(n)); }
      ! s: Sub { io::println("sub " + s.message()); }
      ! b: Base { io::println("base " + b.message()); }
      ! a: A { }
    }
  }
  let r = three(1);
  borrowOne(r);
  match r {
    n: int { io::println("n"); }
    e: view _ { io::println("several " + e.message()); }
  }
  match r {
    n: int { }
    e: view _ { io::println("again " + e.message()); }
  }
  return 0;
}
)pkn",
                "Arms"),
            "value 3\nsub Base\nbase Base\nb\nseveral B\nagain B\n");
}

TEST(ErrorResultCodeGen, ASubclassArmTakesTheErrorsOfItsSubclasses) {
  // A strict subclass's arm takes an error of its class or of a subclass
  // of it, the first arm that does, and may name an abstract class (#471).
  EXPECT_EQ(run(R"pkn(class Leaf extn Sub;
fn name(s: view Sub) -> Str {
  match s {
    l: view Leaf { return "Leaf"; }
    _ { return "Sub"; }
  }
}
class Shaped extn Base { view fn kind() -> Str; }
class Round extn Shaped { view fn kind() -> Str { return "round"; } }
fn fail(k: int) -> int ! Base {
  if k == 0 { raise Leaf(); }
  if k == 1 { raise Sub(); }
  if k == 2 { raise Round(); }
  if k == 3 { raise Base(); }
  return k;
}
fn main() -> int {
  for k in 0..5 {
    match fail(k) {
      n: int { io::println("value " + Str(n)); }
      ! s: Sub { io::println("sub " + name(s)); }
      ! r: Shaped { io::println("shaped " + r.kind()); }
      e: _ { io::println("rest " + e.message()); }
    }
  }
  return 0;
}
)pkn",
                "SubclassArms"),
            "sub Leaf\nsub Sub\nshaped round\nrest Base\nvalue 4\n");
}

TEST(ErrorResultCodeGen, ASuperclassArmTakesSeveralErrors) {
  // A '!' arm naming a superclass of members takes each of them, after
  // the class tests above it, and binds the object as the superclass: a
  // borrow of the result, or the object itself on `match move` (#471).
  EXPECT_EQ(run(R"pkn(class Animal { view fn message() -> Str; }
impl Raisable for Animal;
class Dog extn Animal { view fn message() -> Str { return "dog"; } }
class Lab extn Dog { view fn message() -> Str { return "lab"; } }
class Cat extn Animal { view fn message() -> Str { return "cat"; } }
fn pick(k: int) -> int ! Dog | Cat | A {
  if k == 0 { raise Dog(); }
  if k == 1 { raise Cat(); }
  if k == 2 { raise A(); }
  if k == 3 { raise Lab(); }
  return k;
}
fn keep(k: int) -> Animal? {
  let r = pick(k);
  match move r {
    n: int { return None; }
    ! a: Animal { return a; }
    _ { return None; }
  }
}
fn inner(k: int) -> Str {
  match pick(k) {
    n: int { return "value"; }
    e: _ {
      match e {
        d: view Dog { return "set dog " + d.message(); }
        a: view Animal { return "set animal " + a.message(); }
        _ { return "set rest"; }
      }
    }
  }
}
fn main() -> int {
  for k in 0..5 {
    let r = pick(k);
    match r {
      n: int { io::println("value " + Str(n)); }
      ! l: view Lab { io::println("lab"); }
      ! a: view Animal { io::println("animal " + a.message()); }
      e: view _ { io::println("rest " + e.message()); }
    }
    match keep(k) {
      a: Animal { io::println("kept " + a.message()); }
      None { }
    }
    io::println(inner(k));
  }
  return 0;
}
)pkn",
                "SuperclassArms"),
            "animal dog\nkept dog\nset dog dog\n"
            "animal cat\nkept cat\nset animal cat\n"
            "rest A\nset rest\n"
            "lab\nkept lab\nset dog lab\n"
            "value 4\nvalue\n");
}

TEST(ErrorResultCodeGen, ArmsOfASetValue) {
  // No arm on a set value (an `e: _` holding several errors) is marked: a
  // strict subclass's arm tests the error's class, an inner match on an
  // `e: _` reads the same on one error and on several, and an instance at
  // a set type takes the arms as written.
  EXPECT_EQ(run(R"pkn(fn pick(k: int) -> ! A | B | Base {
  if k == 0 { raise A(); }
  if k == 1 { raise B(); }
  if k == 2 { raise Sub(); }
  raise Base();
}
fn show(k: int) {
  match pick(k) {
    void { }
    e: _ {
      match e {
        s: view Sub { io::println("sub " + s.message()); }
        b: view B { io::println("b"); }
        x: view _ { io::println("rest " + x.message()); }
      }
    }
  }
}
fn generic<T>(t: T) -> int {
  match t {
    b: view B { return 1; }
    _ { return 2; }
  }
}
fn viaGeneric(k: int) -> int {
  match pick(k) {
    void { return 0; }
    e: _ { return generic(move e); }
  }
}
fn inner<R>(r: R) -> int {
  match r {
    n: int { return n; }
    ! a: view A { return 10; }
    e: view _ {
      match e {
        b: view B { return 20; }
        _ { return 30; }
      }
    }
  }
}
fn two(k: int) -> int ! A | B {
  if k == 1 { raise B(); }
  return k;
}
fn three(k: int) -> int ! A | B | Cc {
  if k == 1 { raise B(); }
  if k == 2 { raise Cc(); }
  return k;
}
fn main() -> int {
  for k in 0..4 {
    show(k);
  }
  match pick(1) {
    void { }
    ! a: A { }
    e: _ {
      match e {
        b: view B { io::println("left " + b.message()); }
        _ { }
      }
    }
  }
  io::println(Str(viaGeneric(1)) + Str(viaGeneric(0)));
  io::println(Str(inner(two(1))) + " " + Str(inner(three(1))) + " " +
              Str(inner(three(2))) + " " + Str(inner(two(5))));
  return 0;
}
)pkn",
                "SetArms"),
            "rest A\nb\nsub Base\nrest Base\nleft B\n12\n20 20 30 5\n");
}

TEST(ErrorResultCodeGen, InoutKeepsWhatWasWritten) {
  // An `edit` parameter keeps the writes made before a raise; an `edit`
  // arm goes back to its subject on a raise and on a failing `try`.
  EXPECT_EQ(run(R"pkn(struct Pt { x: int; y: int; }
enum Shape { Circle(r: int), Square(s: int) }
fn fail(c: bool) -> int ! A { if c { raise A(); } return 1; }
fn bump(n: edit int, c: bool) -> ! A {
  n = n + 1;
  if c { raise A(); }
  n = n + 10;
}
fn reshape(s: edit Shape, c: bool) -> int ! A {
  match s {
    sq: edit Square {
      sq.s = 99;
      let n = try fail(c);
      sq.s = 100;
    }
    _ { }
  }
  return 0;
}
fn editRes(r: edit (Pt ! A), c: bool) -> int ! A {
  match r {
    p: edit Pt {
      p.x = 7;
      if c { raise A(); }
      p.y = 8;
    }
    ! e: view A { }
  }
  return 0;
}
fn show(s: view Shape) {
  match s { q: Square { io::println("square " + Str(q.s)); } _ { } }
}
fn main() -> int {
  n: int = 0;
  match bump(n, False) { void { io::println("bumped " + Str(n)); } ! e: A { } }
  match bump(n, True) { void { } ! e: A { io::println("kept " + Str(n)); } }
  s: Shape = Shape::Square(1);
  match reshape(s, True) { k: int { } ! e: A { io::println("reshape failed"); } }
  show(s);
  match reshape(s, False) { k: int { } ! e: A { } }
  show(s);
  r: Pt ! A = Pt(1, 2);
  match editRes(r, True) { k: int { } ! e: A { io::println("editRes failed"); } }
  match r { p: Pt { io::println(Str(p.x) + " " + Str(p.y)); } ! e: view A { } }
  match editRes(r, False) { k: int { } ! e: A { } }
  match r { p: Pt { io::println(Str(p.x) + " " + Str(p.y)); } ! e: view A { } }
  return 0;
}
)pkn",
                "Inout"),
            "bumped 11\nkept 12\nreshape failed\nsquare 99\nsquare 100\n"
            "editRes failed\n7 2\n7 8\n");
}

TEST(ErrorResultCodeGen, AnInoutArmWritesBackWhateverItBinds) {
  // An `edit` arm on a result or a set value goes back as its case,
  // whatever it binds: a scalar, enum, `Str`, class or optional success (a
  // reference one unique), a class error replaced (the old object
  // released, the new one retained) or changed, a struct error; an
  // assignment of the subject after the binding's last use stays.
  EXPECT_EQ(run(R"pkn(class Miss { n: int; }
impl Miss {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "Miss " + Str(self.n); }
}
impl Raisable for Miss;
struct Bad { n: int; }
impl Bad { view fn message() -> Str { return "Bad " + Str(self.n); } }
impl Raisable for Bad;
class K { v: int; }
impl K { fn __init__(v: int) { self.v = v; } }
enum Suit { Hearts, Spades }
fn miss(n: int) -> int ! Miss { raise Miss(n); }
fn missBad() -> ! Miss | Bad { raise Miss(2); }
fn show(r: view (int ! Miss)) {
  match r {
    n: int { io::println("int " + Str(n)); }
    ! e: view Miss { io::println(e.message()); }
  }
}
fn main() -> int {
  r: int ! Miss = 1;
  match r { n: edit int { n = n + 41; } ! e: edit Miss { } }
  show(r);
  r = miss(1);
  match r { n: edit int { } ! e: edit Miss { e = Miss(e.n + 5); } }
  show(r);
  match r { n: int { } ! e: edit Miss { e.n = e.n * 10; } }
  show(r);
  match r { n: int { } ! e: edit Miss { e = Miss(7); r = 3; } }
  show(r);
  b: bool ! Miss = True;
  match b { x: edit bool { x = False; } ! e: view Miss { } }
  match b { x: view bool { io::println(Str(x)); } ! e: view Miss { } }
  f: float ! Miss = 1.5;
  match f { x: edit float { x = x * 2.0; } ! e: view Miss { } }
  match f { x: view float { io::println(Str(x)); } ! e: view Miss { } }
  s: Str ! Miss = "hi";
  match s { x: edit Str { x = x + " there"; } ! e: view Miss { } }
  match s { x: view Str { io::println(x); } ! e: view Miss { } }
  k: K ! Miss = K(1);
  match k { x: edit K { x = K(x.v + 9); } ! e: view Miss { } }
  match k { x: view K { io::println("K " + Str(x.v)); } ! e: view Miss { } }
  o: int? ! Miss = 3;
  match o { x: edit int? { x = None; } ! e: view Miss { } }
  match o { x: view int? { io::println(Str(x)); } ! e: view Miss { } }
  ok: K? ! Miss = None;
  match ok { x: edit K? { x = K(4); } ! e: view Miss { } }
  match ok { x: view K? { match x { y: view K { io::println("K? " + Str(y.v)); } None { } } } ! e: view Miss { } }
  su: Suit ! Miss = Suit::Hearts;
  match su { x: edit Suit { x = Suit::Spades; } ! e: view Miss { } }
  match su {
    x: Suit { match x { Spades { io::println("spades"); } _ { io::println("hearts"); } } }
    ! e: view Miss { }
  }
  match missBad() {
    void { }
    e: _ {
      v = move e;
      match v { m: edit Miss { m = Miss(77); } x: edit Bad { } }
      match v { m: view Miss { io::println(m.message()); } x: Bad { } }
      v = Bad(1);
      match v { m: edit Miss { } x: edit Bad { x.n = 8; } }
      io::println(v.message());
    }
  }
  return 0;
}
)pkn",
                "InoutBindings"),
            "int 42\nMiss 6\nMiss 60\nint 3\nFalse\n3\nhi there\n"
            "K 10\nNone\nK? 4\nspades\nMiss 77\nBad 8\n");
}

TEST(ErrorResultCodeGen, AnInoutErrorArmGoesBackAsItsCase) {
  // An error's `edit` arm goes back as the case its tag names: a strict
  // subclass's arm, and its base's; a struct error with a `__deinit__` runs
  // it once, when it is replaced.
  EXPECT_EQ(run(R"pkn(class Gone { n: int; }
impl Gone {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "Gone " + Str(self.n); }
}
impl Raisable for Gone;
class Late extn Gone;
impl Late { fn __init__(n: int) { __super__(n); } }
struct Dd { n: int; }
impl Dd {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "Dd " + Str(self.n); }
  fn __deinit__() { io::println("deinit Dd " + Str(self.n)); }
}
impl Raisable for Dd;
fn three(k: int) -> int ! Gone | B | Dd {
  if k == 1 { raise Gone(1); }
  if k == 2 { raise Late(2); }
  if k == 3 { raise Dd(3); }
  return 0;
}
fn noValue(k: int) -> ! Gone | Dd {
  if k == 1 { raise Dd(k); }
}
fn show(r: view (int ! Gone | B | Dd)) {
  match r {
    n: int { io::println("int " + Str(n)); }
    ! l: view Late { io::println("late " + l.message()); }
    e: view _ { io::println(e.message()); }
  }
}
fn main() -> int {
  r = three(3);
  match r { n: view int { } ! g: edit Gone { } ! d: edit Dd { } ! b: view B { } }
  show(r);
  r = three(2);
  match r { ! l: edit Late { l = Late(l.n + 20); } n: int { } e: view _ { } }
  show(r);
  match r { n: int { } ! g: edit Gone { g = Gone(g.n + 1); } e: view _ { } }
  show(r);
  v = noValue(1);
  match v { void { } ! d: edit Dd { d = Dd(d.n + 1); } ! g: view Gone { } }
  match v { void { } ! d: edit Dd { d.n = 40; } ! g: view Gone { } }
  match v { void { io::println("void"); } ! d: view Dd { io::println(d.message()); } ! g: view Gone { } }
  return 0;
}
)pkn",
                "InoutSets"),
            "Dd 3\ndeinit Dd 3\nlate Gone 22\nGone 23\ndeinit Dd 1\nDd 40\n"
            "deinit Dd 40\n");
}

TEST(ErrorResultCodeGen, AnInoutArmOnAResultInAnyPlace) {
  // An `edit` arm's subject in an `edit` parameter, a field of a by-value
  // parameter or of a `shared` object, an array's element, and a
  // result nested in a result.
  EXPECT_EQ(run(R"pkn(class Miss { n: int; }
impl Miss {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "Miss " + Str(self.n); }
}
impl Raisable for Miss;
class K { v: int; }
impl K { fn __init__(v: int) { self.v = v; } }
class Holder { r: K? ! Miss; arr: [int ! Miss; 2]; }
impl Holder { fn __init__() { self.r = None; self.arr = [1, 2]; } }
fn miss(n: int) -> int ! Miss { raise Miss(n); }
fn missOuter(n: int) -> (int ! Miss) ! B { return miss(n); }
fn show(r: view (int ! Miss)) {
  match r {
    n: int { io::println("int " + Str(n)); }
    ! e: view Miss { io::println(e.message()); }
  }
}
fn bump(r: edit (int ! Miss)) {
  match r { n: edit int { n = n * 2; } ! e: edit Miss { e = Miss(e.n * 2); } }
}
fn rework(h: Holder) -> Holder {
  match h.r { k: edit K? { k = K(3); } ! e: view Miss { } }
  match h.arr[0] { n: edit int { n = 10; } ! e: view Miss { } }
  return h;
}
fn main() -> int {
  q: int ! Miss = 4;
  bump(q);
  show(q);
  q = miss(4);
  bump(q);
  show(q);
  h: Holder = Holder();
  h = rework(move h);
  match h.r { k: view K? { match k { x: view K { io::println("K " + Str(x.v)); } None { } } } ! e: view Miss { } }
  show(h.arr[0]);
  match h.r { k: edit K? { k = None; } ! e: view Miss { } }
  match h.r { k: view K? { io::println(Str(k == None)); } ! e: view Miss { } }
  match h.arr[1] { n: int { } ! e: edit Miss { } }
  sh: shared Holder = Holder();
  match sh.arr[1] { n: edit int { n = 22; } ! e: view Miss { } }
  show(sh.arr[1]);
  xs: [int ! Miss; 2] = [miss(5), 6];
  match xs[0] { n: int { } ! e: edit Miss { e = Miss(e.n + 50); } }
  show(xs[0]);
  nr = missOuter(3);
  match nr {
    inner: edit int ! Miss {
      match inner { n: int { } ! e: edit Miss { e = Miss(e.n + 30); } }
    }
    ! b: view B { }
  }
  match nr { inner: view int ! Miss { show(inner); } ! b: view B { } }
  match nr {
    inner: edit int ! Miss { inner = 8; }
    ! b: view B { }
  }
  match nr { inner: view int ! Miss { show(inner); } ! b: view B { } }
  return 0;
}
)pkn",
                "InoutPlaces"),
            "int 8\nMiss 8\nK 3\nint 10\nTrue\nint 22\nMiss 55\n"
            "Miss 33\nint 8\n");
}

TEST(ErrorResultCodeGen, AParallelForChangesAnArrayOfValueResults) {
  // A result whose parts are values is a value: each iteration binds its
  // own element 'edit', and the elements go back as their cases.
  EXPECT_EQ(run(R"pkn(struct S { n: int; }
impl S { view fn message() -> Str { return "S" + Str(self.n); } }
impl Raisable for S;
struct T { k: int; }
impl T { view fn message() -> Str { return "T" + Str(self.k); } }
impl Raisable for T;
fn mkS(n: int) -> int ! S | T { raise S(n); }
fn mkT(k: int) -> int ! S | T { raise T(k); }
fn errV(n: int) -> ! S { raise S(n); }
fn okV() -> ! S { }
fn main() -> int {
  xs: [int ! S | T; 4] = [1, mkS(2), 3, mkT(4)];
  zs: [! S; 3] = [okV(), errV(7), okV()];
  parallel for i in 0..4 {
    match xs[i] {
      n: edit int { n = n * 10; }
      ! e: edit S { e = S(e.n + 1000); }
      ! t: edit T { t.k = t.k + 100; }
    }
  }
  parallel for i in 0..3 {
    match zs[i] {
      void { }
      ! e: edit S { e.n = e.n * 3; }
    }
  }
  total = 0;
  parallel for i in 0..4 {
    match xs[i] {
      n: int { total += n; }
      ! e: S { total += e.n; }
      ! t: T { total += t.k; }
    }
  }
  for i in 0..4 {
    match xs[i] {
      n: int { io::println(Str(n)); }
      e: _ { io::println(e.message()); }
    }
  }
  match zs[1] {
    void { io::println("ok"); }
    ! e: S { io::println(e.message()); }
  }
  io::println(Str(total));
  return 0;
}
)pkn",
                "parallel for over value results"),
            "10\nS1002\n30\nT104\nS21\n1146\n");
}

TEST(ErrorResultCodeGen, AnInoutArmGoesBackOnEveryWayOut) {
  // An `edit` arm's binding goes back when the arm leaves early: by a
  // `raise`, a failing `try`, a `return`, a `break` or a `continue`.
  EXPECT_EQ(run(R"pkn(class Miss { n: int; }
impl Miss {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "Miss " + Str(self.n); }
}
impl Raisable for Miss;
fn fail(c: bool) -> int ! B { if c { raise B(); } return 1; }
fn missS(n: int) -> Str ! Miss { raise Miss(n); }
fn show(r: view (Str ! Miss)) {
  match r {
    x: view Str { io::println("Str " + x); }
    ! e: view Miss { io::println(e.message()); }
  }
}
fn viaRaise(r: edit (Str ! Miss), c: bool) -> ! B {
  match r {
    x: edit Str { x = x + "+r"; if c { raise B(); } x = x + "!"; }
    ! e: edit Miss { e = Miss(e.n + 1); if c { raise B(); } }
  }
}
fn viaTry(r: edit (Str ! Miss), c: bool) -> int ! B {
  match r {
    x: edit Str { x = x + "+t"; let k = try fail(c); x = x + Str(k); }
    ! e: edit Miss { e = Miss(e.n + 10); let k = try fail(c); }
  }
  return 0;
}
fn viaReturn(r: edit (Str ! Miss), c: bool) -> int {
  match r {
    x: edit Str { x = x + "+ret"; if c { return 1; } x = x + "?"; }
    ! e: edit Miss { e = Miss(e.n + 100); if c { return 1; } }
  }
  return 0;
}
fn reraise(r: edit (int ! Miss)) -> ! Miss {
  match r {
    n: edit int { n = 5; }
    ! e: edit Miss { e = Miss(e.n + 1000); raise Miss(e.n); }
  }
}
fn missI(n: int) -> int ! Miss { raise Miss(n); }
fn main() -> int {
  s: Str ! Miss = "s";
  match viaRaise(s, True) { void { } ! b: B { io::println("raised"); } }
  show(s);
  match viaRaise(s, False) { void { } ! b: B { } }
  show(s);
  match viaTry(s, True) { k: int { } ! b: B { io::println("tried"); } }
  show(s);
  match viaTry(s, False) { k: int { } ! b: B { } }
  show(s);
  n = viaReturn(s, True);
  show(s);
  n = viaReturn(s, False);
  show(s);
  s = missS(1);
  match viaRaise(s, True) { void { } ! b: B { io::println("raised"); } }
  show(s);
  match viaTry(s, True) { k: int { } ! b: B { io::println("tried"); } }
  show(s);
  n = viaReturn(s, True);
  show(s);
  i = 0;
  while i < 3 {
    match s { x: edit Str { } ! e: edit Miss { e = Miss(e.n + 1); if i == 1 { break; } } }
    i = i + 1;
  }
  show(s);
  i = 0;
  while i < 3 {
    i = i + 1;
    match s { x: edit Str { } ! e: edit Miss { e = Miss(e.n * 2); if i < 3 { continue; } } }
  }
  show(s);
  q = missI(7);
  match reraise(q) { void { } ! e: Miss { io::println("reraised " + e.message()); } }
  match q { k: view int { } ! e: view Miss { io::println("kept " + e.message()); } }
  return 0;
}
)pkn",
                "InoutExits"),
            "raised\nStr s+r\nStr s+r+r!\ntried\nStr s+r+r!+t\n"
            "Str s+r+r!+t+t1\nStr s+r+r!+t+t1+ret\n"
            "Str s+r+r!+t+t1+ret+ret?\nraised\nMiss 2\ntried\n"
            "Miss 12\nMiss 112\nMiss 114\nMiss 912\n"
            "reraised Miss 1007\nkept Miss 1007\n");
}

TEST(ErrorResultCodeGen, ResultsAsValues) {
  // In class, struct and variant fields, a tuple, an array, an optional, a
  // nested result, an optional set value, `cl::List`, `mem::Buffer`.
  EXPECT_EQ(run(R"pkn(import ::collections as cl;
import ::memory as mem;
fn fa(c: bool) -> int ! A { if c { raise A(); } return 1; }
fn fs(c: bool) -> Str ! A | B { if c { raise B(); } return "s"; }
fn nested(c: int) -> (int ! A) ! B {
  if c == 0 { raise B(); }
  return fa(c == 1);
}
class Holder { r: int ! A; }
struct Pair { r: Str ! A | B; n: int; }
enum Slot { Full(r: int ! A), Empty }
fn show(r: view int ! A) {
  match r {
    n: int { io::println("value " + Str(n)); }
    ! e: view A { io::println("error A"); }
  }
}
fn ab(c: bool) -> ! A | B { if c { raise B(); } raise A(); }
fn opt<T>(x: T) -> T? { return move x; }
fn showOpt<T>(o: T?) {
  match move o { x: T { io::println("opt " + x.message()); } None { } }
}
fn keep<T>(x: T) -> cl::List<T> {
  l = cl::List<T>();
  l.push(move x);
  return l;
}
fn main() -> int {
  let h = Holder(fa(True));
  show(h.r);
  let p = Pair(fs(False), 2);
  match p.r { s: view Str { io::println(s); } e: view _ { } }
  let s = Slot::Full(fa(False));
  match s { f: view Full { show(f.r); } Empty { } }
  let t = (fa(True), fs(True));
  show(t.0);
  let arr = [fa(False), fa(True)];
  show(arr[0]);
  show(arr[1]);
  let o: (int ! A)? = fa(False);
  match o { r: view int ! A { show(r); } _ { } }
  match ab(False) {
    void { }
    e: _ {
      fe = opt(move e);
      fe = B();
      showOpt(move fe);
    }
  }
  for c in 0..3 {
    match nested(c) {
      r: int ! A { show(r); }
      ! e: B { io::println("outer B"); }
    }
  }
  xs = cl::List<int ! A>();
  xs.push(fa(False));
  xs.push(fa(True));
  show(xs.at(0));
  let popped = xs.pop();
  show(popped);
  match ab(False) {
    void { }
    e: _ {
      es = keep(move e);
      es.push(B());
      match es.at(1) { x: view _ { io::println("list " + x.message()); } }
    }
  }
  buf = mem::Buffer<int ! A>();
  let st = buf.push(fa(True));
  show(buf.at(0));
  return 0;
}
)pkn",
                "Values"),
            "error A\ns\nvalue 1\nerror A\nvalue 1\nerror A\nvalue 1\nopt B\n"
            "outer B\nerror A\nvalue 1\nvalue 1\nerror A\nlist B\nerror A\n");
}

TEST(ErrorResultCodeGen, ComparedInATemplateAndCloned) {
  // `cl::List<int ! E>`'s `indexOf` compares results (Sema lets an
  // instance's `T` be compared); a Copyable result is cloned.
  EXPECT_EQ(run(R"pkn(import ::collections as cl;
struct Bad { n: int; }
impl Bad { view fn message() -> Str { return "bad " + Str(self.n); } }
impl Raisable for Bad;
fn f(k: int) -> int ! Bad { if k < 0 { raise Bad(k); } return k; }
fn main() -> int {
  xs = cl::List<int ! Bad>();
  xs.push(f(1));
  xs.push(f(-2));
  match xs.indexOf(f(-2)) { i: unsigned { io::println("at " + Str(i)); } _ { } }
  match xs.indexOf(f(5)) { i: unsigned { } _ { io::println("none"); } }
  let r = f(-7);
  let c = r.clone();
  match c { n: int { } ! e: Bad { io::println(e.message()); } }
  return 0;
}
)pkn",
                "Compared"),
            "at 1\nnone\nbad -7\n");
}

TEST(ErrorResultCodeGen, AsyncResults) {
  EXPECT_EQ(run(R"pkn(async fn later(c: bool) -> int ! A {
  if c { raise A(); }
  return 5;
}
async fn twice(c: bool) -> int ! A | B {
  let n = try await later(c);
  return n * 2;
}
fn main() -> int {
  match await twice(False) { n: int { io::println(Str(n)); } e: _ { } }
  match await twice(True) { n: int { } e: _ { io::println(e.message()); } }
  return 0;
}
)pkn",
                "Async"),
            "10\nA\n");
}

TEST(ErrorResultCodeGen, ErrorsIntoASetOfTheirBase) {
  // A subclass raised into a set holding its base, and raised on again.
  EXPECT_EQ(run(R"pkn(fn sub() -> int ! Base | A { raise Sub(); }
fn reraise() -> int ! A | Base {
  match sub() {
    n: int { return n; }
    e: _ { raise e; }
  }
}
fn main() -> int {
  match reraise() {
    n: int { }
    ! s: Sub { io::println("still a Sub"); }
    ! e: Base { }
    ! e: A { }
  }
  return 0;
}
)pkn",
                "Base"),
            "still a Sub\n");
}

TEST(ErrorResultCodeGen, ACallThroughABoundConvertsTheImplementationsResult) {
  // A call through a bound: an implementation with no set, one with a smaller
  // set, one raising a subclass of the requirement's member.
  EXPECT_EQ(run(R"pkn(trait Source { view fn read() -> Str ! A | Base; }
class F;
impl Source for F { view fn read() -> Str { return "f"; } }
class G;
impl Source for G { view fn read() -> Str ! A { raise A(); } }
class H;
impl Source for H { view fn read() -> Str ! Sub { raise Sub(); } }
fn load<S is Source>(s: S) -> Str ! A | Base {
  match s.read() {
    v: Str { io::println("value " + v); }
    ! b: Base { io::println("base"); }
    e: _ { io::println("other " + e.message()); }
  }
  let x = try s.read();
  return x;
}
fn show(r: Str ! A | Base) {
  match r {
    v: view Str { io::println("loaded " + v); }
    e: view _ { io::println("failed " + e.message()); }
  }
}
fn main() -> int {
  show(load(F()));
  show(load(G()));
  show(load(H()));
  return 0;
}
)pkn",
                "Bound"),
            "value f\nloaded f\nother A\nfailed A\nbase\nfailed Base\n");
}

TEST(ErrorResultCodeGen, AConcreteReceiverCallsItsOwnMethodInAnInstance) {
  // Only a receiver the template writes as the bounded parameter goes
  // through the bound.  One written with its class calls its own method,
  // whose result is narrower than the trait's, also where its class is the
  // type argument: `F`'s `Str` is printed as it is, and two arms cover
  // `G`'s `Str ! A` and `H`'s `Str ! Sub`, at `S = F`, `G` and `H`.
  EXPECT_EQ(run(R"pkn(trait Source { view fn read() -> Str ! A | Base; }
class F;
impl Source for F { view fn read() -> Str { return "f"; } }
class G;
impl Source for G { view fn read() -> Str ! A { raise A(); } }
class H;
impl Source for H { view fn read() -> Str ! Sub { raise Sub(); } }
fn twice<S is Source>(s: S, f: F, g: G, h: H) {
  io::println(f.read());
  match g.read() {
    v: Str { io::println("g value " + v); }
    ! a: A { io::println("g " + a.message()); }
  }
  match h.read() {
    v: Str { io::println("h value " + v); }
    ! x: Sub { io::println("h sub " + x.message()); }
  }
  match s.read() {
    v: Str { io::println("s value " + v); }
    ! b: Base { io::println("s base"); }
    e: _ { io::println("s other " + e.message()); }
  }
}
fn main() -> int {
  twice(F(), F(), G(), H());
  twice(G(), F(), G(), H());
  twice(H(), F(), G(), H());
  return 0;
}
)pkn",
                "OwnMethod"),
            "f\ng A\nh sub Base\ns value f\n"
            "f\ng A\nh sub Base\ns other A\n"
            "f\ng A\nh sub Base\ns base\n");
}

TEST(ErrorResultCodeGen, GenericSuccessTypes) {
  EXPECT_EQ(
      run(R"pkn(fn port(c: bool) -> int ! A { if c { raise A(); } return 80; }
fn id<T>(x: T) -> T { return x; }
fn generic<T>(x: T, c: bool) -> T ! A {
  if c { raise A(); }
  let y = try port(False);
  return id(move x);
}
fn main() -> int {
  match generic("g", False) { s: Str { io::println(s); } ! e: A { } }
  match generic(3, True) { s: int { } ! e: A { io::println("gA"); } }
  return 0;
}
)pkn",
          "Generic"),
      "g\ngA\n");
}

TEST(ErrorResultCodeGen, ATypeParameterArmTakesAnOptionalValueWhole) {
  // A template's `v: T` arm on a `T ! A`, with an optional for T: the arm
  // names the optional, the result's value, and binds it as it is (an arm
  // on an optional subject takes only the optional's present value).
  EXPECT_EQ(run(R"pkn(fn shown<T is Showable>(r: view T ! A) -> Str {
  match r {
    v: view T { return v.toString(); }
    e: view _ { return e.message(); }
  }
}
fn taken<T is Showable>(r: T ! A) -> Str {
  match move r {
    v: T { return v.toString(); }
    ! e: A { return e.message(); }
  }
}
fn some(c: bool) -> Str? ! A { if c { raise A(); } return "x"; }
fn none() -> int? ! A { return None; }
fn main() -> int {
  io::println(shown(some(False)) + " " + shown(some(True)) + " "
      + shown(none()) + " " + taken(some(False)) + " " + taken(none()));
  return 0;
}
)pkn",
                "OptionalTypeParameterArm"),
            "x A None x None\n");
}

TEST(ErrorResultCodeGen, AFailingTryLetsGoOfAnOwnedLeftOperand) {
  // The string a concatenation's left operand made is released when the
  // right operand's `try` fails.
  EXPECT_EQ(run(R"pkn(class Res { id: int; }
impl Res {
  fn __deinit__() { io::println("free " + Str(self.id)); }
  view fn name() -> Str { return "res" + Str(self.id); }
}
fn g(c: bool) -> int ! A { if c { raise A(); } return 7; }
fn s(c: bool) -> Str ! A { if c { raise A(); } return "s"; }
fn concat(c: bool, n: int) -> Str ! A {
  let m = Str(n) + Str(try g(c));
  return m;
}
fn concat2(c: bool) -> Str ! A {
  return Res(3).name() + try s(c);
}
fn main() -> int {
  match concat(True, 5) { v: Str { } ! e: A { io::println("concat A"); } }
  match concat(False, 5) { v: Str { io::println(v); } ! e: A { } }
  match concat2(True) { v: Str { } ! e: A { io::println("concat2 A"); } }
  match concat2(False) { v: Str { io::println(v); } ! e: A { } }
  return 0;
}
)pkn",
                "LeftOperand"),
            "concat A\n57\nfree 3\nconcat2 A\nfree 3\nres3s\n");
}

TEST(ErrorResultCodeGen, MethodsStaticFunctionsAndLambdas) {
  EXPECT_EQ(
      run(R"pkn(fn fa(c: bool) -> int ! A { if c { raise A(); } return 1; }
class Counter { n: int; }
impl Counter {
  view fn get(c: bool) -> int ! A {
    let k = try fa(c);
    return self.n + k;
  }
  fn set(c: bool) -> ! A {
    self.n = 5;
    if c { raise A(); }
    self.n = 6;
  }
  static fn make(c: bool) -> Counter ! A { return Counter(try fa(c)); }
}
struct Pt { x: int; }
impl Pt {
  view fn twice(c: bool) -> int ! A { return self.x * 2 + try fa(c); }
}
fn apply(f: (int) -> int ! A, x: int) -> int ! A { return try f(x); }
fn main() -> int {
  let b = Counter(10);
  match b.get(False) { n: int { io::println(Str(n)); } ! e: A { } }
  match b.get(True) { n: int { } ! e: A { io::println("get A"); } }
  let m = Counter(1);
  match m.set(True) { void { } ! e: A { io::println("set A " + Str(m.n)); } }
  match Counter::make(False) { x: Counter { io::println("made " + Str(x.n)); } ! e: A { } }
  let p = Pt(4);
  match p.twice(False) { n: int { io::println(Str(n)); } ! e: A { } }
  let f = fn(x: int) -> int ! A {
    if x < 0 { raise A(); }
    return x + try fa(False);
  };
  match apply(f, 2) { n: int { io::println("lambda " + Str(n)); } ! e: A { } }
  match apply(f, -1) { n: int { } ! e: A { io::println("lambda A"); } }
  return 0;
}
)pkn",
          "Methods"),
      "11\nget A\nset A 5\nmade 1\n9\nlambda 3\nlambda A\n");
}

TEST(ErrorResultCodeGen, TryGivesAValueHeldInMemory) {
  // A struct, a tuple, a payload enum, a `T? ! E` (its optional inside the
  // result), a nested result and a struct with a `__deinit__`, taken out
  // by `try` into a `let`, an assignment, an argument, a constructor, a
  // field read and a `match`, from a call and from a task.
  EXPECT_EQ(run(R"pkn(struct P { s: int; t: Str; }
struct D { n: int; }
impl D { fn __deinit__() { io::println("drop D" + Str(self.n)); } }
enum K { V(s: Str), N }
class H { p: P; }
fn mk(k: int) -> P ! A {
  if k < 0 { raise A(); }
  return P(k, "p" + Str(k));
}
fn mt() -> (int, Str) ! A { return (1, "two"); }
fn me() -> K ! A { return K::V("k"); }
fn mo(k: int) -> (int, Str)? ! A {
  if k == 0 { return None; }
  return (k, "o");
}
fn nn() -> (int ! B) ! A { return 7; }
fn md(k: int) -> D ! A { return D(k); }
fn use(p: P) -> int { return p.s; }
async fn amk(k: int) -> P ! A { return P(k, "a"); }
fn g(k: int) -> int ! A {
  let c = try mk(1);
  d = P(0, "x");
  d = try mk(2);
  let u = try mt();
  io::println(c.t + d.t + u.1 + (try mk(3)).t);
  match try me() { v: V { io::println(v.s); } N { } }
  let o = try mo(k);
  match o { v: view (int, Str) { io::println(v.1); } None { io::println("none"); } }
  match try nn() { v: int { io::println(v); } ! b: B { } }
  let h = H(try mk(4));
  let p = try await amk(5);
  let e = try md(6);
  io::println("held D" + Str(e.n));
  return use(try mk(k)) + h.p.s + p.s + (try mk(k - 1)).s;
}
fn main() -> int {
  for k in 0..2 {
    match g(k) { v: int { io::println(v); } ! a: A { io::println("A"); } }
  }
  return 0;
}
)pkn",
                "TryInMemory"),
            "p1p2twop3\nk\nnone\n7\nheld D6\ndrop D6\nA\n"
            "p1p2twop3\nk\no\n7\nheld D6\ndrop D6\n10\n");
}

TEST(ErrorResultCodeGen, AResultPassedByValueMovesIntoItsParameter) {
  // A struct with a `__deinit__` as a result's error or success, passed to
  // a parameter, a struct's field, a class's field and an `__init__`: it
  // runs once, when its last holder goes.
  EXPECT_EQ(run(R"pkn(struct C { s: Str; }
impl C {
  view fn message() -> Str { return "C" + self.s; }
  fn __deinit__() { io::println("drop C" + self.s); }
}
impl Raisable for C;
fn mk(k: int) -> Str ! A | C {
  if k == 1 { raise A(); }
  if k == 3 { raise C(Str(k)); }
  return "v";
}
fn ok() -> C ! A { return C("ok"); }
fn take(r: Str ! A | C) { io::println("in take"); }
fn takeOk(r: C ! A) { io::println("in takeOk"); }
struct SH { r: Str ! A | C; }
class H1 { r: Str ! A | C; }
class H2 { r: Str ! A | C; }
impl H2 { fn __init__(r: Str ! A | C) { self.r = move r; } }
fn main() -> int {
  take(mk(3));
  takeOk(ok());
  io::println("-- holders");
  let s = SH(mk(3));
  let h1 = H1(mk(3));
  let h2 = H2(mk(3));
  io::println("-- end");
  return 0;
}
)pkn",
                "ByValue"),
            "in take\ndrop C3\nin takeOk\ndrop Cok\n-- holders\n-- end\n"
            "drop C3\ndrop C3\ndrop C3\n");
}

TEST(ErrorResultCodeGen, TryOfAPlaceGivesItsReference) {
  // `try r` of a Copyable result (a `shared` value and a struct error) and
  // `try move r` of a move-only one, whose success is a reference: the
  // `try` holds the one it gives, which its reader takes or lets go of.
  EXPECT_EQ(run(R"pkn(class W { n: int; }
impl W { view fn get() -> int { return self.n; } }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
fn sw(k: int) -> shared view W ! D {
  if k == 1 { raise D(1); }
  return W(k);
}
fn uw(k: int) -> W ! A {
  if k == 1 { raise A(); }
  return W(k);
}
fn us(k: int) -> Str ! A {
  if k == 1 { raise A(); }
  return "s" + Str(k);
}
fn gs(k: int) -> int ! D {
  let r = sw(k);
  let w = try r;
  let n = (try r).get();
  return w.get() + n;
}
fn g(k: int) -> int ! A {
  let u = uw(k);
  let v = try move u;
  let s = us(k);
  return v.get() + (try move s).len();
}
fn main() -> int {
  for k in 0..3 {
    match gs(k) { v: int { io::println(v); } ! d: D { io::println("D"); } }
    match g(k) { v: int { io::println(v); } ! a: A { io::println("A"); } }
  }
  return 0;
}
)pkn",
                "TryOfAPlace"),
            "0\n2\nD\nA\n4\n4\n");
}

TEST(ErrorResultCodeGen, ATupleLiteralConvertsItsElements) {
  // Into a tuple of results: a value as the success, a result widened, an
  // error into a set value, `None` into a `T? ! E`, a nested literal.
  EXPECT_EQ(run(R"pkn(fn ab() -> ! A | B { raise A(); }
fn setPair<T>(x: T) {
  let y: (T, Str) = (B(), "set");
  g, h = move y;
  match g { aa: view A { } bb: view B { io::println(bb.message()); } }
}
fn src(k: int) -> Str ! A {
  if k == 1 { raise A(); }
  return "ok" + Str(k);
}
fn show(r: Str ! A | B) -> Str {
  match move r { s: Str { return s; } e: _ { return e.message(); } }
}
fn showo(r: int? ! A) -> Str {
  match r {
    v: int? { match v { n: int { return Str(n); } None { return "none"; } } }
    ! a: view A { return "a"; }
  }
}
fn two(k: int) -> (Str ! A | B, Str) { return (src(k), "s" + Str(k)); }
fn main() -> int {
  for k in 0..2 {
    let t: (Str ! A | B, int) = (src(k), k);
    let o: (int? ! A, (Str ! A | B, int)) = (None, ("in", 1));
    let q = two(k);
    a, b = move t;
    io::println(show(move a));
    match ab() { void { } e: _ { setPair(move e); } }
    i, j = move o;
    io::println(showo(move i));
    n, z = move j;
    io::println(show(move n));
    r, s = move q;
    io::println(show(move r) + s);
  }
  return 0;
}
)pkn",
                "TupleLiteral"),
            "ok0\nB\nnone\nin\nok0s0\nA\nB\nnone\nin\nAs1\n");
}

TEST(ErrorResultCodeGen, AnOptionalSuccessIsInsideItsResult) {
  // A tuple or a struct into `T? ! E` is the result's success, an optional
  // holding it; into `(T ! E)?` it is the optional's value, a result.
  EXPECT_EQ(run(R"pkn(struct P { s: int; t: Str; }
fn show(r: P? ! A) {
  match r {
    v: view P? { match v { p: view P { io::println(p.t); } None { io::println("none"); } } }
    ! a: view A { io::println("A"); }
  }
}
fn showq(r: (P ! A)?) {
  match r {
    v: view P ! A { match v { p: view P { io::println(p.t); } ! a: view A { io::println("A"); } } }
    None { io::println("none"); }
  }
}
fn mo() -> P? ! A { return P(1, "returned"); }
fn mq() -> (P ! A)? { return P(2, "returned q"); }
fn main() -> int {
  show(mo());
  showq(mq());
  show(P(3, "argument"));
  showq(P(4, "argument q"));
  let r: P? ! A = P(5, "declared");
  show(move r);
  t: (int, Str)? ! A = (6, "tuple");
  match t {
    v: view (int, Str)? { match v { u: view (int, Str) { io::println(u.1); } None { } } }
    ! a: view A { }
  }
  return 0;
}
)pkn",
                "OptionalSuccess"),
            "returned\nreturned q\nargument\nargument q\ndeclared\ntuple\n");
}

TEST(ErrorResultCodeGen, ATryInAWhileConditionLeaves) {
  // A `try` in a `while` condition may leave the function: the condition is
  // the body's first step, so its failure edge returns, a short circuit
  // that reaches it included, and a `continue` runs it again.
  EXPECT_EQ(run(R"pkn(class Bad { n: int; }
impl Bad { view fn message() -> Str { return "Bad " + Str(self.n); } }
impl Raisable for Bad;
struct T { s: Str; }
impl T { fn __deinit__() { io::println("drop " + self.s); } }
fn check(n: int) -> bool ! Bad {
  io::println("check " + Str(n));
  if n >= 2 { raise Bad(n); }
  return True;
}
fn limit(n: int) -> int ! Bad { if n > 3 { raise Bad(n); } return 3; }
fn shortCircuit() -> int ! Bad {
  n = 0;
  while n < 2 or try check(n) { n = n + 1; if n > 5 { break; } }
  return n;
}
fn whole(k: int) -> int ! Bad {
  let held = T("held");
  n = 0;
  while try check(n + k) {
    n = n + 1;
    if n == 1 { continue; }
    let inner = T("inner " + Str(n));
  }
  return n;
}
fn operand(k: int) -> int ! Bad {
  n = 0;
  while n < try limit(n + k) { n = n + 1; }
  return n;
}
fn conditional(k: int) -> int ! Bad {
  n = 0;
  while (if n > 5 then False else try check(k)) { n = n + 1; if n == 3 { break; } }
  return n;
}
fn show(r: int ! Bad) {
  match r { v: view int { io::println("returned " + Str(v)); } ! e: view Bad { io::println("raised " + e.message()); } }
}
fn main() -> int {
  show(shortCircuit());
  show(whole(0));
  show(operand(0));
  show(operand(2));
  show(conditional(0));
  show(conditional(2));
  return 0;
}
)pkn",
                "WhileTry"),
            "check 2\nraised Bad 2\ncheck 0\ncheck 1\ndrop inner 2\n"
            "check 2\ndrop held\nraised Bad 2\nreturned 3\n"
            "raised Bad 4\ncheck 0\ncheck 0\ncheck 0\nreturned 3\n"
            "check 2\nraised Bad 2\n");
}

TEST(ErrorResultCodeGen, AVariableRaisedLeavesWithItsBytes) {
  // A local, a by-value parameter or a binding raised, or returned widened
  // into a larger set, moves into the result: its `__deinit__` runs once,
  // after the handler, not as the raiser's scope ends.
  EXPECT_EQ(run(R"pkn(struct SB { tag: Str; }
impl SB {
  view fn message() -> Str { return "SB " + self.tag; }
  fn __deinit__() { io::println("drop SB " + self.tag); }
}
impl Raisable for SB;
struct SC { tag: Str; }
impl SC {
  view fn message() -> Str { return "SC " + self.tag; }
  fn __deinit__() { io::println("drop SC " + self.tag); }
}
impl Raisable for SC;
struct D { s: Str; }
impl D { fn __deinit__() { io::println("drop D " + self.s); } }
fn param(x: SB) -> ! SB { raise x; }
fn local() -> int ! SB { let x = SB("local"); raise x; }
fn bc() -> ! SB | SC { raise SB("set"); }
fn setValue() -> int ! A | SB | SC {
  match bc() { void { return 0; } e: _ { let x = move e; raise x; } }
}
fn sc() -> ! SB | SC { raise SC("set param"); }
fn setParam<T>(x: T) -> D ! A | SB | SC { raise x; }
fn f(i: int) -> D ! SB | SC {
  if i == 1 { raise SB("f" + Str(i)); }
  if i == 2 { raise SC("f" + Str(i)); }
  return D("ok" + Str(i));
}
fn wildcard(i: int) -> D ! A | SB | SC { match f(i) { d: D { return d; } e: _ { raise e; } } }
fn oneArm(i: int) -> D ! SB | SC { match f(i) { d: D { return d; } ! e: SB { raise e; } ! e: SC { raise e; } } }
fn widened(i: int) -> D ! A | SB | SC { let r = f(i); return r; }
async fn later(i: int) -> D ! A | SB | SC { let r = await af(i); return r; }
async fn af(i: int) -> D ! SB | SC { if i == 1 { let x = SB("async"); raise x; } return D("async ok"); }
fn show(r: D ! A | SB | SC) {
  match r { d: view D { io::println("ok " + d.s); } e: view _ { io::println("caught " + e.message()); } }
}
fn main() -> int {
  match param(SB("param")) { void { } ! e: SB { io::println("caught " + e.tag); } }
  match local() { v: int { } ! e: SB { io::println("caught " + e.tag); } }
  match setValue() { v: int { } e: _ { io::println("caught " + e.message()); } }
  match sc() { void { } e: _ { show(setParam(move e)); } }
  for i in 0..3 {
    show(wildcard(i));
    match oneArm(i) { d: D { io::println("ok " + d.s); } e: _ { io::println("caught " + e.message()); } }
    show(widened(i));
  }
  show(await later(1));
  show(await later(0));
  return 0;
}
)pkn",
                "RaisedVariable"),
            "caught param\ndrop SB param\ncaught local\n"
            "drop SB local\ncaught SB set\ndrop SB set\n"
            "caught SC set param\ndrop SC set param\nok ok0\n"
            "drop D ok0\nok ok0\ndrop D ok0\nok ok0\ndrop D ok0\n"
            "caught SB f1\ndrop SB f1\ncaught SB f1\ndrop SB f1\n"
            "caught SB f1\ndrop SB f1\ncaught SC f2\ndrop SC f2\n"
            "caught SC f2\ndrop SC f2\ncaught SC f2\ndrop SC f2\n"
            "caught SB async\ndrop SB async\nok async ok\n"
            "drop D async ok\n");
}

TEST(ErrorResultCodeGen, AValueConvertsThroughAnOptionalResult) {
  // A value into `(T ! E)? ! F` goes through three conversions: the inner
  // result, its optional, then the outer success.  So does a result of
  // another success, widened into the optional's (`Str ! D` into `(Str ! Cc
  // | D)? ! A`), and a tuple literal's element.
  EXPECT_EQ(run(R"pkn(struct D { s: Str; }
impl D {
  view fn message() -> Str { return "D " + self.s; }
  fn __deinit__() { io::println("drop " + self.s); }
}
impl Raisable for D;
fn showB(r: (bool ! Cc)? ! A) {
  match r {
    o: view (bool ! Cc)? { match o { None { io::println("none"); } x: view bool ! Cc { match x { v: bool { io::println(v); } _ { io::println("C"); } } } } }
    _ { io::println("A"); }
  }
}
fn showT(r: ((int, Str) ! Cc)? ! A) {
  match r {
    o: view ((int, Str) ! Cc)? { match o { None { io::println("none"); } x: view (int, Str) ! Cc { match x { t: view (int, Str) { io::println(Str(t.0) + " " + t.1); } _ { io::println("C"); } } } } }
    _ { io::println("A"); }
  }
}
fn showS(r: (Str ! Cc | D)? ! A) {
  match r {
    o: view (Str ! Cc | D)? { match o { None { io::println("none"); } x: view Str ! Cc | D { match x { s: view Str { io::println(s); } e: view _ { io::println(e.message()); } } } } }
    _ { io::println("A"); }
  }
}
fn mkB() -> (bool ! Cc)? ! A { return True; }
fn mkT() -> ((int, Str) ! Cc)? ! A { return (3, "returned " + Str(3)); }
fn mkD(k: int) -> Str ! D { if k == 1 { raise D("d" + Str(k)); } return "str " + Str(k); }
fn mkS(k: int) -> (Str ! Cc | D)? ! A { let r = mkD(k); return r; }
struct H { r: (bool ! Cc)? ! A; t: ((int, Str) ! Cc)? ! A; }
fn main() -> int {
  showB(mkB());
  showB(False);
  let b: (bool ! Cc)? ! A = True;
  showB(move b);
  c: (bool ! Cc)? ! A = None;
  c = False;
  showB(move c);
  showT(mkT());
  showT((4, "argument " + Str(4)));
  let h = H(True, (5, "field " + Str(5)));
  match h.r { o: view (bool ! Cc)? { io::println("field set"); } _ { } }
  match h.t { o: view ((int, Str) ! Cc)? { match o { None { } x: view (int, Str) ! Cc { match x { u: view (int, Str) { io::println(u.1); } _ { } } } } } _ { } }
  let t: ((bool ! Cc)?, int) = (True, 1);
  x, y = move t;
  match move x { None { } q: bool ! Cc { match q { v: bool { io::println("element " + Str(v)); } _ { } } } }
  let four: ((bool ! Cc)? ! A)? = False;
  match move four { None { } r: (bool ! Cc)? ! A { showB(move r); } }
  for k in 0..2 {
    showS(mkD(k));
    showS(mkS(k));
  }
  return 0;
}
)pkn",
                "OptionalResult"),
            "True\nFalse\nTrue\nFalse\n3 returned 3\n4 argument 4\n"
            "field set\nfield 5\nelement True\nFalse\nstr 0\nstr 0\n"
            "D d1\ndrop d1\nD d1\ndrop d1\n");
}

// A `None` beside a result is the result's optional (#551): a conditional's
// arm and an array literal's element.
TEST(ErrorResultCodeGen, ANoneBesideAResultIsItsOptional) {
  EXPECT_EQ(run(R"pkn(class Node { v: int; }
fn fa(k: int) -> int ! A { if k < 0 { raise A(); } return k; }
fn mopt(k: int) -> Node? ! A { if k > 0 { return Node(k); } return None; }
fn show(r: view (int ! A)?) -> Str {
  match r {
    v: view int ! A { match v { x: int { return Str(x); } ! e: view A { return e.message(); } } }
    None { return "none"; }
  }
}
fn showN(r: view (Node? ! A)?) -> Str {
  match r {
    v: view Node? ! A {
      match v {
        n: view Node? { match n { m: view Node { return Str(m.v); } None { return "nil"; } } }
        ! e: view A { return e.message(); }
      }
    }
    None { return "none"; }
  }
}
fn main() -> int {
  let x = if True then None else fa(1);
  let y = if False then None else fa(2);
  let z = if False then None else fa(-1);
  let xs = [None, fa(3)];
  r: (int ! A)? = if False then None else fa(4);
  let ns = [mopt(5), None, mopt(0)];
  io::println(show(x) + " " + show(y) + " " + show(z) + " " + show(xs[0]) +
              " " + show(xs[1]) + " " + show(r));
  io::println(showN(ns[0]) + " " + showN(ns[1]) + " " + showN(ns[2]));
  return 0;
}
)pkn",
                "NoneBesideAResult"),
            "none 2 A none 3 4\n5 none nil\n");
}

TEST(ErrorResultCodeGen, AValueAssignedToAResultVariable) {
  // A value assigned to a variable, a field or an element of a result type
  // is converted, as an initializer is.
  EXPECT_EQ(run(R"pkn(struct H { r: int ! A; o: (bool ! Cc)? ! A; }
class K { r: Str ! A; }
fn fa() -> int ! A { raise A(); }
fn main() -> int {
  x: int ! A = 1;
  x = 2;
  match x { v: int { io::println(v); } _ { } }
  x = fa();
  match x { v: int { io::println(v); } _ { io::println("A"); } }
  y: (bool ! Cc)? = None;
  y = True;
  match move y { None { } r: bool ! Cc { match r { v: bool { io::println(v); } _ { } } } }
  z: (bool ! Cc)? ! A = None;
  z = False;
  match move z { o: (bool ! Cc)? { match o { None { } r: view bool ! Cc { match r { v: bool { io::println(v); } _ { } } } } } _ { } }
  h = H(fa(), None);
  h.r = 7;
  h.o = True;
  match h.r { v: int { io::println(v); } _ { } }
  k = K("a");
  k.r = "b" + Str(1);
  match k.r { s: view Str { io::println(s); } _ { } }
  arr = [fa(), fa()];
  arr[1] = 9;
  match arr[1] { v: int { io::println(v); } _ { } }
  s: Str ! A = "q";
  s = "w" + Str(2);
  match s { v: view Str { io::println(v); } _ { } }
  return 0;
}
)pkn",
                "AssignedResult"),
            "2\nA\nTrue\nFalse\n7\nb1\n9\nw2\n");
}

TEST(ErrorResultCodeGen, AListOfNestedResultsCompares) {
  // `List.indexOf` compares its elements: a nested result, and an optional
  // one, compare by case and value at every level.
  EXPECT_EQ(run(R"pkn(import ::collections as cl;
struct E { n: int; }
impl E { view fn message() -> Str { return "E"; } }
impl Raisable for E;
struct F { n: int; }
impl F { view fn message() -> Str { return "F"; } }
impl Raisable for F;
fn inner(k: int) -> int ! F { if k < 0 { raise F(k); } return k; }
fn nested(k: int) -> (int ! F) ! E { if k > 100 { raise E(k); } return inner(k); }
fn opt(k: int) -> (Str ! F)? ! E {
  if k > 100 { raise E(k); }
  if k == 0 { return None; }
  let r: Str ! F = "s" + Str(k);
  return r;
}
fn at(i: unsigned?) -> Str { match i { n: unsigned { return Str(n); } None { return "-"; } } }
fn main() -> int {
  xs = cl::List<(int ! F) ! E>();
  xs.push(nested(1));
  xs.push(nested(-2));
  xs.push(nested(200));
  xs.push(nested(3));
  io::println(at(xs.indexOf(nested(3))) + " " + at(xs.indexOf(nested(-2))) + " " +
              at(xs.indexOf(nested(200))) + " " + at(xs.indexOf(nested(-5))) + " " +
              at(xs.indexOf(nested(201))));
  ys = cl::List<(Str ! F)? ! E>();
  ys.push(opt(0));
  ys.push(opt(5));
  ys.push(opt(300));
  io::println(at(ys.indexOf(opt(5))) + " " + at(ys.indexOf(opt(0))) + " " +
              at(ys.indexOf(opt(300))) + " " + at(ys.indexOf(opt(6))) + " " +
              at(ys.indexOf(opt(301))));
  return 0;
}
)pkn",
                "NestedList"),
            "3 1 2 - -\n1 0 2 - -\n");
}

TEST(ErrorResultCodeGen, ResultsCompareAsTaggedUnions) {
  // `==` and `!=` compare two results of one type, or two set values, as
  // tagged unions in any code: the same case, then equal values by the
  // type's own `==` (a struct's fields, a class's `equals`, an optional's
  // or a nested result's rule in turn).  Every operand is a borrow: the
  // temporaries are dropped once each (a struct error's `__deinit__`), and
  // a compared variable is still there.
  EXPECT_EQ(run(R"pkn(import ::collections as cl;
struct D { n: int; }
impl D {
  view fn message() -> Str { return "D" + Str(self.n); }
  fn __deinit__() { io::println("drop D" + Str(self.n)); }
}
impl Raisable for D;
class Ce {
  code: int;
  view fn equals(other: Obj) -> bool {
    match other {
      c: view Ce { return self.code == c.code; }
      _ { return False; }
    }
  }
}
impl Ce {
  fn __init__(code: int) { self.code = code; }
  view fn message() -> Str { return "Ce" + Str(self.code); }
}
impl Raisable for Ce;
class K {
  v: int;
  view fn equals(other: Obj) -> bool {
    match other {
      k: view K { return self.v == k.v; }
      _ { return False; }
    }
  }
}
impl K { fn __init__(v: int) { self.v = v; } }
struct P { n: int; }
impl P { view fn message() -> Str { return "P" + Str(self.n); } }
impl Raisable for P;
fn pi(n: int) -> int ! P { if n < 0 { raise P(0 - n); } return n; }
fn di(n: int) -> int ! D { if n < 0 { raise D(0 - n); } return n; }
fn ks(n: int) -> K ! Ce { if n < 0 { raise Ce(0 - n); } return K(n); }
fn ss(n: int) -> Str ! D | Ce {
  if n < 0 { raise D(0 - n); }
  if n > 100 { raise Ce(n); }
  return "s" + Str(n);
}
fn os(n: int) -> int? ! D {
  if n < 0 { raise D(0 - n); }
  if n == 0 { return None; }
  return n;
}
fn nest(n: int) -> (int ! Ce) ! D {
  if n < 0 { raise D(0 - n); }
  return n;
}
fn nest2(n: int) -> (int ! Ce) ! D {
  if n < 0 { raise D(0 - n); }
  if n > 100 { return mkCe(n); }
  return n;
}
fn mkCe(n: int) -> int ! Ce { raise Ce(n); }
fn vv(n: int) -> ! D { if n < 0 { raise D(0 - n); } }
fn dc(n: int) -> ! D | Ce { if n < 0 { raise D(0 - n); } raise Ce(n); }
fn sameError(i: int, j: int) -> bool {
  match dc(i) {
    void { return False; }
    e: _ {
      match dc(j) {
        void { return False; }
        f: _ { return e == f; }
      }
    }
  }
}
struct Holder { r: int ! D; s: Str ! D | Ce; }
fn fa(k: int) -> int ! A { if k < 0 { raise A(); } return k; }
fn b(x: bool) -> Str { if x { return "T"; } return "F"; }
fn main() -> int {
  // int ! D: success and struct error with a __deinit__.
  io::println(b(di(1) == di(1)) + b(di(1) == di(2)) + b(di(-3) == di(-3)) +
              b(di(-3) == di(-4)) + b(di(1) != di(-1)));
  // class success and class error
  k1 = ks(5);
  k2 = ks(5);
  io::println(b(k1 == k2) + b(k1 != ks(6)) + b(ks(-2) == ks(-2)) +
              b(ks(-2) == ks(-3)) + b(k1 == ks(-5)));
  io::println(Str(k1 == k2));
  // Str ! D | Ce
  s1 = ss(1);
  io::println(b(s1 == ss(1)) + b(s1 == ss(2)) + b(ss(-1) == ss(-1)) +
              b(ss(101) == ss(101)) + b(ss(-101) == ss(101)));
  // optional success
  io::println(b(os(0) == os(0)) + b(os(0) == os(1)) + b(os(1) == os(1)) +
              b(os(-1) == os(-1)));
  // nested results
  io::println(b(nest(1) == nest(1)) + b(nest2(101) == nest2(101)) +
              b(nest2(101) == nest(1)) + b(nest(-1) == nest(-1)) +
              b(nest2(101) == nest2(102)));
  // ! D
  io::println(b(vv(1) == vv(2)) + b(vv(-1) == vv(-1)) + b(vv(1) != vv(-1)));
  // set values
  io::println(b(sameError(-1, -1)) + b(sameError(3, 3)) +
              b(not sameError(3, -3)) + b(sameError(-1, 4)));
  // fields and list elements
  h = Holder(di(2), ss(2));
  io::println(b(h.r == di(2)) + b(h.s == ss(2)) + b(h.s == ss(-2)));
  xs = cl::List<int ! P>();
  xs.push(pi(1));
  xs.push(pi(-2));
  xs.push(pi(3));
  io::println(b(xs.at(1) == pi(-2)) + b(xs.at(0) == xs.at(2)));
  match xs.indexOf(pi(-2)) { i: unsigned { io::println(Str(i)); } None { io::println("none"); } }
  io::println(b(xs.contains(pi(3))) + b(xs.contains(pi(-3))) + b(xs.remove(pi(-2))) +
              Str(xs.len()));
  // a class error without an 'equals' of its own compares by identity
  ra = fa(-1);
  io::println(b(ra == ra) + b(fa(-1) == fa(-1)) + b(fa(-1) != fa(1)));
  // still usable after comparison (borrowed, not moved)
  io::println(b(k1 == k1) + b(s1 == s1));
  match k1 { k: view K { io::println(Str(k.v)); } ! e: view Ce { } }
  match s1 { t: view Str { io::println(t); } e: view _ { } }
  return 0;
}
)pkn",
                "EqTagged"),
            "drop D3\n"
            "drop D3\n"
            "drop D4\n"
            "drop D3\n"
            "drop D1\n"
            "TFTFT\n"
            "TTTFF\n"
            "True\n"
            "drop D1\n"
            "drop D1\n"
            "drop D101\n"
            "TFTTF\n"
            "drop D1\n"
            "drop D1\n"
            "TFTT\n"
            "drop D1\n"
            "drop D1\n"
            "TTFTF\n"
            "drop D1\n"
            "drop D1\n"
            "drop D1\n"
            "TTT\n"
            "drop D1\n"
            "drop D1\n"
            "drop D3\n"
            "drop D1\n"
            "TTTF\n"
            "drop D2\n"
            "TTF\n"
            "TF\n"
            "1\n"
            "TFT2\n"
            "TFT\n"
            "TT\n"
            "5\n"
            "s1\n");
}

TEST(ErrorResultCodeGen, AComparisonBorrowsItsOperands) {
  // Results whose forms differ compare (unique, `shared view`), in a
  // generic instance, through `view` and `edit` parameters, a `let` and a
  // lambda; a move-only result compared is used afterwards.
  EXPECT_EQ(run(R"pkn(class Ce {
  code: int;
  view fn equals(other: Obj) -> bool {
    match other {
      c: view Ce { return self.code == c.code; }
      _ { return False; }
    }
  }
}
impl Ce {
  fn __init__(code: int) { self.code = code; }
  view fn message() -> Str { return "Ce" + Str(self.code); }
}
impl Raisable for Ce;
class K {
  v: int;
  view fn equals(other: Obj) -> bool {
    match other {
      k: view K { return self.v == k.v; }
      _ { return False; }
    }
  }
}
impl K { fn __init__(v: int) { self.v = v; } }
fn ks(n: int) -> K ! Ce { if n < 0 { raise Ce(0 - n); } return K(n); }
fn same<T is Equatable>(a: view T, b: view T) -> bool { return a == b; }
fn eqv(a: view (K ! Ce), b: view (K ! Ce)) -> bool { return a == b; }
fn eqi(a: edit (K ! Ce), b: K ! Ce) -> bool { return a != b; }
fn tf(x: bool) -> Str { if x { return "T"; } return "F"; }
fn main() -> int {
  // Forms that differ compare: unique and 'shared view' results.
  m: K ! Ce = K(1);
  k = ks(1);
  sh: shared view K ! Ce = K(1);
  let l = ks(-1);
  io::println(tf(m == k) + tf(sh == k) + tf(m == sh) + tf(m != ks(2)) + tf(sh == l));
  // In a generic instance, through 'view' and 'edit' parameters, a 'let'
  // and a lambda.
  io::println(tf(same(m, k)) + tf(same(k, l)) + tf(eqv(k, ks(1))) + tf(eqv(l, k)) +
              tf(eqi(m, ks(2))) + tf(eqi(m, ks(1))) + tf(l == ks(-1)) + tf(l == ks(-2)));
  f = fn(a: view (K ! Ce)) => a == ks(1);
  io::println(tf(f(k)) + tf(f(l)));
  // Each operand is still there afterwards.
  match k { x: view K { io::println(Str(x.v)); } ! e: view Ce { } }
  match move l { x: K { } ! e: Ce { io::println(e.message()); } }
  match m { x: view K { io::println(Str(x.v)); } ! e: view Ce { } }
  return 0;
}
)pkn",
                "EqForms"),
            "TTTTF\n"
            "TFTFTFTF\n"
            "TF\n"
            "1\n"
            "Ce1\n"
            "1\n");
}

TEST(ErrorResultCodeGen, ATryInAComparisonLetsGoOfTheLeftOperand) {
  // A failing `try` in an operand of `==` leaves after the left operand's
  // temporary is let go.
  EXPECT_EQ(run(R"pkn(struct D { n: int; }
impl D {
  view fn message() -> Str { return "D" + Str(self.n); }
  fn __deinit__() { io::println("drop D" + Str(self.n)); }
}
impl Raisable for D;
struct F { n: int; }
impl F { view fn message() -> Str { return "F"; } }
impl Raisable for F;
fn ss(n: int) -> Str ! D { if n < 0 { raise D(0 - n); } return "s" + Str(n); }
fn inner(n: int) -> (Str ! D) ! F { if n < 0 { raise F(n); } return ss(n); }
fn t(n: int) -> bool ! F { return ss(1) == try inner(n); }
fn u(n: int) -> bool ! F { return (try inner(n)) == ss(-7); }
fn w(n: int) -> bool ! F {
  a = ss(-5);
  return a != try inner(n);
}
fn main() -> int {
  match t(1) { x: bool { io::println(Str(x)); } ! e: F { io::println("F"); } }
  match t(-1) { x: bool { io::println(Str(x)); } ! e: F { io::println("F"); } }
  match u(-1) { x: bool { io::println(Str(x)); } ! e: F { io::println("F"); } }
  match u(2) { x: bool { io::println(Str(x)); } ! e: F { io::println("F"); } }
  match w(-1) { x: bool { io::println(Str(x)); } ! e: F { io::println("F"); } }
  match w(3) { x: bool { io::println(Str(x)); } ! e: F { io::println("F"); } }
  return 0;
}
)pkn",
                "EqTry"),
            "True\n"
            "F\n"
            "F\n"
            "drop D7\n"
            "False\n"
            "drop D5\n"
            "F\n"
            "drop D5\n"
            "True\n");
}

TEST(ErrorResultCodeGen, AnErrorArmTakesTheErrorOfAValueThatIsOne) {
  // `A ! A`: an unmarked arm takes the value, a `!` arm the error, each
  // with its binding, `edit` ones written back as their own case.
  EXPECT_EQ(run(R"pkn(import ::error as err;
import ::memory as mem;
class N { n: int; }
impl N {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "N" + Str(self.n); }
}
impl Raisable for N;
fn make(k: int) -> N ! N | B {
  if k == 1 { raise N(10); }
  if k == 2 { raise B(); }
  return N(k);
}
fn show(r: view N ! N) {
  match r {
    v: view N { io::println("value " + v.message()); }
    ! e: view N { io::println("error " + e.message()); }
  }
}
fn pass(r: N ! N) -> int ! N {
  match move r {
    v: N { return v.n; }
    ! e: N { raise e; }
  }
}
fn nested(r: view (N ! N) ! N) {
  match r {
    inner: view N ! N { show(inner); }
    ! e: view N { io::println("outer " + e.message()); }
  }
}
fn stored(r: err::Status ! err::Status) {
  match r {
    s: view err::Status { io::println("stored " + s.message()); }
    ! e: view err::Status {
      io::println("failed " + Str(e.code == err::Code::OutOfRange));
    }
  }
}
fn main() -> int {
  for k in 0..3 {
    match make(k) {
      v: N { io::println("v " + v.message()); }
      ! e: N { io::println("e " + e.message()); }
      ! B { io::println("b"); }
    }
  }
  r: N ! N = N(5);
  match r {
    v: edit N { v = N(v.n + 1); }
    ! e: edit N { e = N(e.n + 100); }
  }
  show(r);
  q: N ! N = N(0);
  match make(1) {
    v: N { q = move v; }
    e: _ { match move e { n: N { q = N(n.n); } _ { } } }
  }
  match pass(N(3)) {
    n: int { io::println("passed " + Str(n)); }
    ! e: N { io::println("raised " + e.message()); }
  }
  w: (N ! N) ! N = N(7);
  nested(w);
  b = mem::Buffer<err::Status>();
  match b.push(err::Status(err::Code::Other, "kept")) { _ { } }
  stored(b.copy(0));
  stored(b.copy(1));
  return 0;
}
)pkn",
                "error arm"),
            "v N0\ne N10\nb\nvalue N6\npassed 3\nvalue N7\nstored kept\n"
            "failed True\n");
}

TEST(ErrorResultCodeGen, AnErrorArmOnAnInoutErrorOfAValueThatIsOne) {
  // The error side of an `A ! A` written back through a `!` arm.
  EXPECT_EQ(run(R"pkn(class N { n: int; }
impl N {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "N" + Str(self.n); }
}
impl Raisable for N;
fn fail() -> N ! N { raise N(1); }
fn main() -> int {
  r: N ! N = fail();
  match r {
    v: edit N { v = N(v.n + 1); }
    ! e: edit N { e = N(e.n + 100); }
  }
  match r {
    v: view N { io::println("value " + v.message()); }
    ! e: view N { io::println("error " + e.message()); }
  }
  return 0;
}
)pkn",
                "edit error arm"),
            "error N101\n");
}

TEST(ErrorResultCodeGen, AMarkedArmTestsTheClassOfAnErrorThatIsTheValuesType) {
  // On a `Sub ! Base`, `v: Sub` takes the value and `! s: Sub` a raised
  // `Sub`, which went in as a `Base`; on a `T ! A | B` whose `T` is an
  // `A | B`, `! e: T` takes either error.
  EXPECT_EQ(run(R"pkn(fn mk(k: int) -> Sub ! Base {
  if k == 0 { return Sub(); }
  if k == 1 { raise Sub(); }
  raise Base();
}
fn pick<T>(x: T, k: int) -> T ! A | B {
  if k == 0 { raise A(); }
  raise B();
}
fn both<T>(x: T, k: int) {
  match pick(move x, k) {
    v: T { io::println("value " + v.message()); }
    ! e: T { io::println("error " + e.message()); }
  }
}
fn ab() -> ! A | B { raise A(); }
fn main() -> int {
  for k in 0..3 {
    match mk(k) {
      v: Sub { io::println("value"); }
      ! s: Sub { io::println("error Sub"); }
      ! b: Base { io::println("error " + b.message()); }
    }
  }
  for k in 0..2 {
    match ab() { void { } e: _ { both(move e, k); } }
  }
  return 0;
}
)pkn",
                "marked subclass arm"),
            "value\nerror Sub\nerror Base\nerror A\nerror B\n");
}

TEST(ErrorResultCodeGen, AResultArmIsTakenWhereItIsTheValue) {
  // An arm naming a result is legal only where it is the value: the inner
  // result of a nested one, the `int ! B` an `e: _` narrows to, an
  // optional result's, an instance's `T`.  Each is taken.
  EXPECT_EQ(run(R"pkn(fn ib(k: int) -> int ! B {
  if k == 0 { return 5; }
  raise B();
}
fn nested(k: int) -> (int ! B) ! A {
  if k == 2 { raise A(); }
  return ib(k);
}
fn flat(k: int) -> int ! A | B {
  if k == 0 { return 1; }
  if k == 1 { raise A(); }
  raise B();
}
fn inner(r: view int ! B) -> Str {
  match r {
    n: int { return "value " + Str(n); }
    ! b: view B { return "inner " + b.message(); }
  }
}
fn side<T>(r: T ! A) -> Str {
  match r {
    v: view T { return "value"; }
    ! a: view A { return "error"; }
  }
}
fn main() -> int {
  for k in 0..3 {
    match nested(k) {
      r: int ! B { io::println("nested " + inner(r)); }
      ! a: A { io::println("outer " + a.message()); }
    }
    match flat(k) {
      ! a: A { io::println("flat A"); }
      e: _ {
        match e {
          n: int { io::println("narrowed " + Str(n)); }
          ! b: view B { io::println("narrowed " + b.message()); }
        }
      }
    }
    o: (int ! B)? = None;
    if k < 2 { o = ib(k); }
    match o {
      r: view int ! B { io::println("optional " + inner(r)); }
      None { io::println("optional none"); }
    }
    io::println(side(nested(k)));
  }
  return 0;
}
)pkn",
                "result arms"),
            "nested value 5\nnarrowed 1\noptional value 5\nvalue\n"
            "nested inner B\nflat A\noptional inner B\nvalue\n"
            "outer A\nnarrowed B\noptional none\nerror\n");
}

TEST(ErrorResultCodeGen, AnInstancesArmKeepsItsTemplatesSide) {
  // With `T = N`, `v: T` still takes the value and `e: N` the error.
  EXPECT_EQ(run(R"pkn(class N { n: int; }
impl N {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "N" + Str(self.n); }
}
impl Raisable for N;
fn make(fail: bool) -> N ! N {
  if fail { raise N(2); }
  return N(1);
}
fn param<T>(r: T ! N) -> Str {
  match r {
    v: view T { return "value"; }
    ! e: view N { return "error " + e.message(); }
  }
}
fn rest<T>(r: T ! N) -> Str {
  match r {
    ! e: view N { return "error " + e.message(); }
    _ { return "value"; }
  }
}
fn concrete<T>(x: T, fail: bool) -> Str {
  match make(fail) {
    a: N { return "value " + a.message(); }
    _ { return "error"; }
  }
}
class Holder<T> {
  r: T ! N;
  fn side() -> Str {
    match self.r {
      ! e: view N { return "error"; }
      _ { return "value"; }
    }
  }
}
impl Holder<T> {
  fn __init__(r: T ! N) { self.r = move r; }
}
fn main() -> int {
  io::println(param(make(False)) + ", " + param(make(True)) + ", " +
              param<int>(3));
  io::println(rest(make(False)) + ", " + rest(make(True)));
  io::println(concrete(1, False) + ", " + concrete(1, True));
  io::println(Holder(make(False)).side() + ", " + Holder(make(True)).side());
  return 0;
}
)pkn",
                "instance arms"),
            "value, error N2, value\nvalue, error N2\nvalue N1, error\n"
            "value, error\n");
}

TEST(ErrorResultCodeGen, AnInstancesSubclassArmKeepsItsTemplatesSide) {
  // At `T = Sub`, on a `Sub ! Base`, each arm takes the side it is
  // written with: `! s: Sub` the class test of a raised `Sub`, an unmarked
  // `Sub` or `T` arm the value, as at `T = int`.
  EXPECT_EQ(run(R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  if k == 1 { raise Sub(); }
  raise Base();
}
fn sb(k: int) -> Sub ! Base {
  if k == 0 { return Sub(); }
  if k == 1 { raise Sub(); }
  raise Base();
}
fn param<T>(r: T ! Base) -> Str {
  match r {
    ! s: view Sub { return "error Sub"; }
    _ { return "rest"; }
  }
}
fn concrete<T>(x: T, k: int) -> Str {
  match sb(k) {
    s: Sub { return "value"; }
    ! e: Sub { return "error Sub"; }
    ! b: Base { return "error Base"; }
  }
}
fn otherParam<T>(t: T, k: int) -> Str {
  match mk(move t, k) {
    v: T { return "value"; }
    ! s: Sub { return "error Sub"; }
    _ { return "rest"; }
  }
}
class Holder<T> {
  r: T ! Base;
  fn side() -> Str {
    match self.r {
      ! s: view Sub { return "error Sub"; }
      _ { return "rest"; }
    }
  }
}
impl Holder<T> {
  fn __init__(r: T ! Base) { self.r = move r; }
}
fn main() -> int {
  for k in 0..3 {
    io::println(param(mk(1, k)) + ", " + param(sb(k)) + "; " +
                concrete(1, k) + ", " + concrete(Sub(), k) + "; " +
                otherParam(1, k) + ", " + otherParam(Sub(), k) + "; " +
                Holder(mk(1, k)).side() + ", " + Holder(sb(k)).side());
  }
  return 0;
}
)pkn",
                "instance subclass arms"),
            "rest, rest; value, value; value, value; rest, rest\n"
            "error Sub, error Sub; error Sub, error Sub; error Sub, error "
            "Sub; error Sub, error Sub\n"
            "rest, rest; error Base, error Base; rest, rest; rest, rest\n");
}

TEST(ErrorResultCodeGen, AValueWrittenAsItsParameterCallsThroughTheBound) {
  // At `S = G`, a value the template writes as `S` has the trait's `Str !
  // A | Base`, into which `G`'s `Str ! A` converts: a parameter, an
  // element or a field written `S`, an arm's binding, an inferred local,
  // an element of a tuple literal's local, a destructured element, a
  // conditional of two, a template's result made from one.  One written
  // `G` has `G`'s own (a borrow takes exactly its type).
  EXPECT_EQ(run(R"pkn(trait Source { view fn read(k: int) -> Str ! A | Base; }
class G;
impl Source for G {
  view fn read(k: int) -> Str ! A {
    if k == 1 { raise A(); }
    return "g";
  }
}
fn wide(r: view Str ! A | Base) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "wide A"; }
    ! b: view Base { return "wide Base"; }
  }
}
fn narrow(r: view Str ! A) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "own A"; }
  }
}
fn id<U>(u: U) -> U { return u; }
class Hold<S is Source> {
  t: S;
  g: G;
  view fn both(k: int) -> Str {
    return wide(self.t.read(k)) + ", " + narrow(self.g.read(k));
  }
}
impl Hold<S> { fn __init__(t: S) { self.t = move t; self.g = G(); } }
fn through<S is Source>(s: S, p: (G, S), o: S?, w: S, t: S, q: (G, S),
                        u: S, x: S, y: S, k: int) -> Str {
  out = wide(s.read(k)) + ", " + wide(p.1.read(k)) + ", " +
        narrow(p.0.read(k));
  match o {
    v: view S { out = out + ", " + wide(v.read(k)); }
    None { }
  }
  v = move w;
  out = out + ", " + wide(v.read(k));
  l = (G(), move t);
  out = out + ", " + wide(l.1.read(k)) + ", " + narrow(l.0.read(k));
  a, b = move q;
  out = out + ", " + wide(b.read(k)) + ", " + narrow(a.read(k));
  out = out + ", " + wide((if k >= 0 then move u else move x).read(k));
  return out + ", " + wide(id(move y).read(k));
}
fn main() -> int {
  for k in 0..2 {
    io::println(through(G(), (G(), G()), G(), G(), G(), (G(), G()), G(), G(),
                        G(), k));
    io::println(Hold(G()).both(k));
  }
  return 0;
}
)pkn",
                "receivers through a bound"),
            "value g, value g, value g, value g, value g, value g, value g, "
            "value g, value g, value g, value g\n"
            "value g, value g\n"
            "wide A, wide A, own A, wide A, wide A, wide A, own A, wide A, "
            "own A, wide A, wide A\n"
            "wide A, own A\n");
}

TEST(ErrorResultCodeGen, AnArrayElementAndAWildcardCallThroughTheBound) {
  // At `S = G`, an array literal's element, nested, of tuples or of a copy,
  // a tuple literal's destructured element, and an `e: _` holding exactly
  // the value of a result written `S ! A` (also on a `match move`, and
  // nested) have the trait's `Str ! A | Base`, into which `G`'s `Str ! A`
  // converts; an array of `G` and the value of a `G ! A` have `G`'s own.
  EXPECT_EQ(run(R"pkn(trait Source { view fn read(k: int) -> Str ! A | Base; }
class G;
impl Source for G {
  view fn read(k: int) -> Str ! A {
    if k == 1 { raise A(); }
    return "g";
  }
}
fn wide(r: view Str ! A | Base) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "wide A"; }
    ! b: view Base { return "wide Base"; }
  }
}
fn narrow(r: view Str ! A) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "own A"; }
  }
}
fn through<S is Source>(a1: S, a2: S, a3: S, a4: S, r: S ! A, rm: S ! A | B,
                        g: G, rg: G ! A, k: int) -> Str {
  xs = [move a1];
  out = wide(xs[0].read(k));
  ys = [[move a2]];
  out = out + ", " + wide(ys[0][0].read(k));
  zs = [(move a3, 0)];
  ws = move zs;
  out = out + ", " + wide(ws[0].0.read(k));
  d, d2 = (move a4, 0);
  out = out + ", " + wide(d.read(k));
  match r {
    ! ea: view A { }
    e: view _ { out = out + ", " + wide(e.read(k)); }
  }
  match move rm {
    ! ea: A { }
    e: _ {
      match e {
        ! eb: view B { }
        e3: view _ { out = out + ", " + wide(e3.read(k)); }
      }
    }
  }
  gs = [move g];
  out = out + ", " + narrow(gs[0].read(k));
  match rg {
    ! ea: view A { }
    e: view _ { out = out + ", " + narrow(e.read(k)); }
  }
  return out;
}
fn main() -> int {
  for k in 0..2 {
    io::println(through(G(), G(), G(), G(), G(), G(), G(), G(), k));
  }
  return 0;
}
)pkn",
                "array elements and wildcards through a bound"),
            "value g, value g, value g, value g, value g, value g, value g, "
            "value g\n"
            "wide A, wide A, wide A, wide A, wide A, wide A, own A, own A\n");
}

TEST(ErrorResultCodeGen, AValueACallMakesCallsThroughTheBound) {
  // At `S = G`, a value a call makes from one written `S` has the trait's
  // `Str ! A | Base`, into which `G`'s `Str ! A` converts: a `try` of a
  // result written `S ! A`, a template's result with the type argument
  // written `S` or by its inferred result, a lambda's result written `S`
  // or inferred, a generic method's and a generic `static fn`'s, an
  // `e: _` on a template's result made from a result written `S ! A`, a
  // requirement's result written `Self`, and `clone()` with `S is
  // Cloneable`.  A lambda's result written `G` has `G`'s own.
  EXPECT_EQ(run(R"pkn(trait Source { view fn read(k: int) -> Str ! A | Base; }
trait Dup { view fn dup() -> Self; }
class G;
impl Source for G {
  view fn read(k: int) -> Str ! A {
    if k == 1 { raise A(); }
    return "g";
  }
}
impl Dup for G { view fn dup() -> G { return G(); } }
impl Cloneable for G { view fn clone() -> G { return G(); } }
class Hd;
impl Hd {
  view fn idm<U>(u: U) -> U { return u; }
  static fn sid<U>(u: U) -> U { return u; }
}
fn id<U>(u: U) -> U { return u; }
fn idi<U>(u: U) => u;
fn wrap<U>(u: U) -> U ! A { return u; }
fn wide(r: view Str ! A | Base) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "wide A"; }
    ! b: view Base { return "wide Base"; }
  }
}
fn narrow(r: view Str ! A) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "own A"; }
  }
}
fn made<S is Source & Dup & Cloneable>(r: S ! A, a1: S, a2: S, a3: S, a4: S,
                                       a5: S, a6: S, a7: S, r2: S ! A,
                                       k: int) -> Str ! A {
  t = try move r;
  out = wide(t.read(k)) + ", " + wide((try wrap(move a1)).read(k));
  out = out + ", " + wide(id<S>(move a2).read(k));
  out = out + ", " + wide(idi(move a3).read(k));
  f = fn(z: S) -> S { return z; };
  h = fn(z: S) => z;
  out = out + ", " + wide(f(move a4).read(k)) + ", " + wide(h(move a5).read(k));
  out = out + ", " + wide(Hd().idm(move a6).read(k));
  out = out + ", " + wide(Hd::sid(move a7).read(k));
  match id(move r2) {
    ! ea: A { }
    e: _ {
      out = out + ", " + wide(e.read(k)) + ", " + wide(e.dup().read(k));
      out = out + ", " + wide(e.clone().read(k));
    }
  }
  m = fn(z: G) -> G { return z; };
  return out + ", " + narrow(m(G()).read(k));
}
fn main() -> int {
  for k in 0..2 {
    match made(G(), G(), G(), G(), G(), G(), G(), G(), G(), k) {
      s: Str { io::println(s); }
      ! a: A { io::println("A"); }
    }
  }
  return 0;
}
)pkn",
                "values calls make through a bound"),
            "value g, value g, value g, value g, value g, value g, value g, "
            "value g, value g, value g, value g, value g\n"
            "wide A, wide A, wide A, wide A, wide A, wide A, wide A, wide A, "
            "wide A, wide A, wide A, own A\n");
}

TEST(ErrorResultCodeGen, AGenericClassValueCallsThroughTheBound) {
  // At `S = G`, a field and a method's result written `T` of a `Bx<S>`
  // (a parameter, a constructor's result), a struct's, and a
  // `cl::List<S>`'s element have the trait's `Str ! A | Base`; the same of
  // a `Bx<G>` has `G`'s own.
  EXPECT_EQ(run(R"pkn(import ::collections as cl;
trait Source { view fn read(k: int) -> Str ! A | Base; }
class G;
impl Source for G {
  view fn read(k: int) -> Str ! A {
    if k == 1 { raise A(); }
    return "g";
  }
}
class Bx<T> { v: T; }
impl Bx<T> {
  fn __init__(v: T) { self.v = move v; }
  view fn get() -> view T { return self.v; }
}
struct Pr<T> { a: T; b: int; }
impl Pr<T> { view fn first() -> view T { return self.a; } }
fn wide(r: view Str ! A | Base) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "wide A"; }
    ! b: view Base { return "wide Base"; }
  }
}
fn narrow(r: view Str ! A) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "own A"; }
  }
}
fn held<S is Source>(bx: Bx<S>, a1: S, a2: S, a3: S, bg: Bx<G>,
                     k: int) -> Str {
  out = wide(bx.v.read(k)) + ", " + wide(bx.get().read(k));
  bb = Bx(move a1);
  out = out + ", " + wide(bb.get().read(k));
  pr = Pr(move a2, 1);
  out = out + ", " + wide(pr.first().read(k));
  xs = cl::List<S>();
  xs.push(move a3);
  out = out + ", " + wide(xs.at(0).read(k));
  return out + ", " + narrow(bg.v.read(k)) + ", " + narrow(bg.get().read(k));
}
fn main() -> int {
  for k in 0..2 {
    io::println(held(Bx(G()), G(), G(), G(), Bx(G()), k));
  }
  return 0;
}
)pkn",
                "a generic class's values through a bound"),
            "value g, value g, value g, value g, value g, value g, value g\n"
            "wide A, wide A, wide A, wide A, wide A, own A, own A\n");
}

TEST(ErrorResultCodeGen, MoreFormsCallThroughTheBound) {
  // At `S = G`, these have the trait's `Str ! A | Base`: a parameter of
  // an `impl` block that names the class's parameter otherwise, the field
  // of a constructor's result inferred through a block whose names are
  // shifted, and `clone()` under a block's own bound.  A method's result
  // written `T` on a `Bk(G())`, whose type arguments are not known, has
  // `G`'s own `Str ! A`.  A part taken in place of a value that is no
  // variable, and the success of a call a `try` covers, as a receiver,
  // have the trait's.
  EXPECT_EQ(run(R"pkn(trait Source { view fn read(k: int) -> Str ! A | Base; }
class G;
impl Source for G {
  view fn read(k: int) -> Str ! A {
    if k == 1 { raise A(); }
    return "g";
  }
}
impl Cloneable for G { view fn clone() -> G { return G(); } }
fn wide(r: view Str ! A | Base) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "wide A"; }
    ! b: view Base { return "wide Base"; }
  }
}
class Bx<T is Source> { v: T; }
impl Bx<U> {
  fn __init__(v: U) { self.v = move v; }
  view fn r1(x: U, k: int) -> Str { return wide(x.read(k)); }
}
impl Bx<T is Cloneable> {
  view fn r2(k: int) -> Str {
    x = self.v.clone();
    return wide(x.read(k));
  }
}
class P<X, Y> { a: X; b: Y; }
impl P<Y, Z> { fn __init__(a: Y, b: Z) { self.a = move a; self.b = move b; } }
fn shifted<S is Source, T is Source>(s: S, t: T, k: int) -> Str {
  p = P(move s, move t);
  return wide(p.b.read(k)) + ", " + wide(p.a.read(k));
}
fn narrow(r: view Str ! A) -> Str {
  match r {
    v: view Str { return "value " + v; }
    ! a: view A { return "own A"; }
  }
}
class Bk<T> { v: T; }
impl Bk<T> {
  fn __init__(v: T) { self.v = move v; }
  view fn pick(x: T) -> T { return move x; }
}
fn unknown<S is Source>(s: S, k: int) -> Str {
  b = Bk(G());
  return narrow(b.pick(move s).read(k));
}
trait Dup { view fn dup() -> Self; }
impl Dup for G { view fn dup() -> G { return G(); } }
fn id<U>(u: U) -> U { return move u; }
fn wrap<U>(u: U) -> U ! A { return move u; }
class Bm<T> { v: T; }
impl Bm<T> {
  fn __init__(v: T) { self.v = move v; }
  view fn me() -> view Self { return self; }
  view fn get() -> view T { return self.v; }
}
fn inplace<S is Source>(s1: S, s2: S, s3: S, s4: S, s5: S, b: Bm<(S, int)>,
                        k: int) -> Str {
  out = wide((move s1, 0).0.read(k)) + ", " + wide([move s2][0].read(k));
  out = out + ", " + wide(id((move s3, 1)).0.read(k));
  out = out + ", " + wide(Bm(move s4).v.read(k));
  a = Bm(move s5);
  return out + ", " + wide(a.me().v.read(k)) + ", " + wide(b.get().0.read(k));
}
fn covered<S is Source & Dup>(s: S, k: int) -> Str ! A {
  c = try wrap(move s).dup();
  return wide(c.read(k));
}
fn main() -> int {
  for k in 0..2 {
    line = Bx(G()).r1(G(), k) + ", " + Bx(G()).r2(k) + ", " +
           shifted(G(), G(), k) + ", " + unknown(G(), k) + ", " +
           inplace(G(), G(), G(), G(), G(), Bm((G(), 0)), k);
    match covered(G(), k) {
      v: Str { line = line + ", " + v; }
      ! e: A { line = line + ", A"; }
    }
    io::println(line);
  }
  return 0;
}
)pkn",
                "more forms through a bound"),
            "value g, value g, value g, value g, value g, value g, value g, "
            "value g, value g, value g, value g, value g\n"
            "wide A, wide A, wide A, wide A, own A, wide A, wide A, wide A, "
            "wide A, wide A, wide A, wide A\n");
}

TEST(ErrorResultCodeGen, AnErrorMovedOutOfAMatchOrATupleIsRaised) {
  // The advice for a borrow returned into a result, applied: `match move`
  // owns the subject's error and raises it, and destructuring takes an
  // element out of a tuple to raise it.  Each error dies once, where it is
  // handled; the value beside it dies where the tuple is taken apart.
  EXPECT_EQ(run(R"pkn(class Note is Raisable { text: Str; }
impl Note { view fn message() -> Str => self.text.clone(); }
fn make(fail: bool) -> int ! Note {
  if fail { raise Note("from make"); }
  return 1;
}
fn pass(r: int ! Note) -> int ! Note {
  match move r { n: int { return n + 1; } ! e: Note { raise e; } }
}
fn local(fail: bool) -> int ! Note | A {
  r = make(fail);
  match move r { n: int { return n + 2; } e: _ { raise e; } }
}
fn first(p: (Note, Str)) -> int ! Note { e, _ = move p; raise e; }
fn second(c: bool) -> int ! Note {
  p = (1, Note("from a tuple"), "beside");
  if c {
    _, e, _ = move p;
    raise e;
  }
  return p.0;
}
fn show(r: int ! Note | A) {
  match r {
    n: int { io::println("value " + Str(n)); }
    e: view _ { io::println("error " + e.message()); }
  }
}
fn main() -> int {
  show(pass(make(False)));
  show(pass(make(True)));
  show(local(False));
  show(local(True));
  show(first((Note("first"), "s")));
  show(second(True));
  show(second(False));
  return 0;
}
)pkn",
                "moved out"),
            "value 2\nerror from make\nvalue 3\nerror from make\n"
            "error first\nerror from a tuple\nvalue 1\n");
}

TEST(ErrorResultCodeGen, AResultWithASharedValueIsCopiedNotMoved) {
  // `shared view Node ! D` is Copyable: the callee's copy is another owner of
  // the `Node`, retained, and the caller's value stays as it was.  So for a
  // `mutex` value (a handle), an optional of a result, a lambda, a function
  // value, a `view fn` of a class and of a struct, a struct's field, a
  // tuple's element, an array of structs, a capture and a repeated element.
  EXPECT_EQ(run(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct H { r: shared view Node ! D; }
class K { view fn take(x: shared view Node ! D) { } }
struct SK { a: int; }
impl SK { view fn take(x: shared view Node ! D) { } }
fn take(x: shared view Node ! D) { }
fn takeM(x: mutex Node ! D) { }
fn takeO(o: (shared view Node ! D)?) { }
fn takeH(h: H) { }
fn takeT(t: (shared view Node ! D, int)) { }
fn takeA(a: [H; 2]) { }
fn show(x: shared view Node ! D) {
  match x { n: shared view Node { io::print(Str(n.id) + " "); } ! e: D { } }
}
fn main() -> int {
  x: shared view Node ! D = Node(1);
  take(x);
  show(x);
  m: mutex Node ! D = Node(2);
  takeM(m);
  match m {
    n: mutex Node { lock n as v: view { io::print(Str(v.id) + " "); } }
    ! e: D { }
  }
  o: (shared view Node ! D)? = Node(3);
  takeO(o);
  match o { r: shared view Node ! D { show(r); } None { io::print("None "); } }
  let f = fn(y: shared view Node ! D) { };
  f(x);
  let g: (shared view Node ! D) -> void = take;
  g(x);
  K().take(x);
  SK(0).take(x);
  show(x);
  let h = H(Node(4));
  takeH(h);
  show(h.r);
  let t: (shared view Node ! D, int) = (Node(5), 0);
  takeT(t);
  show(t.0);
  let a = [H(Node(6)), H(Node(7))];
  takeA(a);
  show(a[1].r);
  let c = fn() { take(x); };
  c();
  let r = [x; 3];
  show(x);
  io::println("");
  return 0;
}
)pkn",
                "shared value copied"),
            "1 2 3 1 4 5 7 1 \n");
}

TEST(ErrorResultCodeGen, AResultWithAMutexValueMovesIntoATask) {
  // The task takes the handle to the cell, in a function and in a class's
  // and a struct's method, and writes under its lock; the cell dies once.
  EXPECT_EQ(run(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
async fn bump(x: mutex Node ! D) -> int {
  r = 0;
  match x {
    n: mutex Node { lock n as v: edit { v.id += 1; r = v.id; } }
    ! e: D { }
  }
  return r;
}
class K { async view fn get(x: mutex Node ! D) -> int { return 5; } }
struct SK { a: int; }
impl SK { async view fn get(x: mutex Node ! D) -> int { return 6; } }
async fn main() -> int {
  x: mutex Node ! D = Node(7);
  io::println(Str(await bump(move x)));
  y: mutex Node ! D = Node(1);
  io::println(Str(await K().get(move y)));
  z: mutex Node ! D = Node(2);
  io::println(Str(await SK(1).get(move z)));
  return 0;
}
)pkn",
                "mutex value into a task"),
            "8\n5\n6\n");
}

TEST(ErrorResultCodeGen, AResultWithASharedValueClonesAsItsCopy) {
  // `r.clone()` of a Copyable result held `shared` is the copy: another
  // owner of the `Node`, held as `r` is (so `take(y)` copies `y`), an
  // error's copy, an optional's and a field's too.
  EXPECT_EQ(run(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D" + Str(self.code); }
struct H { r: shared view Node ! D; }
fn take(x: shared view Node ! D) { }
fn show(x: view Node ! D) {
  match x {
    n: view Node { io::print(Str(n.id) + " "); }
    ! e: D { io::print(e.message() + " "); }
  }
}
fn fail() -> shared view Node ! D { raise D(4); }
fn main() -> int {
  x: shared view Node ! D = Node(1);
  y = x.clone();
  take(y);
  show(x);
  show(y);
  e: shared view Node ! D = fail();
  f = e.clone();
  show(f);
  o: (shared view Node ! D)? = Node(2);
  p = o.clone();
  match p { r: shared view Node ! D { show(r); } None { io::print("None "); } }
  h = H(Node(3));
  z = h.r.clone();
  show(z);
  show(h.r);
  io::println("");
  return 0;
}
)pkn",
                "shared value cloned"),
            "1 1 D4 2 3 3 \n");
}

TEST(ErrorResultCodeGen, AResultClonesItsValueOrItsError) {
  // `r.clone()` of a result clones the case it holds: its value, by the
  // value's clone, or its error, a class's by its class and a struct's as
  // its fields are; a set value clones its error, and a template's `T` and
  // a struct's field clone as one.  The clone and the original change apart.
  EXPECT_EQ(run(R"pkn(class Node is Cloneable { k: int; }
class Tag is Cloneable & Raisable { k: int; }
impl Tag { view fn message() -> Str => "Tag" + Str(self.k); }
struct Gone is Raisable { what: Str; }
impl Gone { view fn message() -> Str => "Gone:" + self.what; }
fn mk(i: int) -> Node ! Tag | Gone {
  if i == 0 { raise Tag(7); }
  if i == 1 { raise Gone("g"); }
  return Node(i);
}
fn show(r: view Node ! Tag | Gone) -> Str {
  match r {
    n: view Node { return Str(n.k); }
    e: view _ { return e.message(); }
  }
}
fn bump(r: edit Node ! Tag | Gone) {
  match r { n: edit Node { n.k = n.k * 10; } ! t: edit Tag { t.k = 0; } ! g: edit Gone { g.what = "x"; } }
}
struct H { r: Node ! Tag | Gone; }
fn twice<T is Cloneable>(x: view T) -> (T, T) { return (x.clone(), x.clone()); }
fn main() -> int {
  a = mk(5);
  b = a.clone();
  bump(b);
  t = mk(0);
  u = t.clone();
  bump(u);
  g = mk(1);
  w = g.clone();
  bump(w);
  io::println(show(a) + " " + show(b) + " " + show(t) + " " + show(u) + " " +
              show(g) + " " + show(w));
  h = H(mk(2));
  k = h.clone();
  bump(k.r);
  io::println(show(h.r) + " " + show(k.r));
  match mk(1) {
    n: Node { }
    e: _ { f = e.clone(); io::println(f.message()); }
  }
  s: Str ! Tag = "str";
  c = s.clone();
  match c { v: view Str { io::println(v.clone()); } ! e: view Tag { } }
  x, y = move twice(mk(0));
  io::println(show(x) + " " + show(y));
  return 0;
}
)pkn",
                "result cloned"),
            "5 50 Tag7 Tag0 Gone:g Gone:x\n2 20\nGone:g\nstr\nTag7 Tag7\n");
}

TEST(ErrorResultCodeGen, AResultHeldSharedClonesItsErrorsAndSharesItsValue) {
  // A result held `shared` is held so by its clone: its value is the same
  // `Node` (each dies once), and its error is cloned, a `Status` and a
  // class's object (two die) -- a local's, an optional's, a struct field's,
  // a struct's clone of its field and a class's derived one.  An enum's
  // `shared` field is the same object too.
  EXPECT_EQ(run(R"pkn(import ::error as err;
class Node { k: int; }
impl Node { fn __deinit__() { io::println("drop " + Str(self.k)); } }
struct H { r: shared view Node ! err::Status; }
class C is Cloneable { r: shared view Node ! err::Status; }
fn mk(i: int) -> Node ! err::Status {
  if i > 0 { return Node(i); }
  raise err::Status(err::Code::NotFound, "gone " + Str(i));
}
fn show(r: view Node ! err::Status) -> Str {
  match r { n: view Node { return Str(n.k); } ! s: view err::Status { return s.message(); } }
}
fn local(i: int) {
  x: shared view Node ! err::Status = mk(i);
  y = x.clone();
  io::println(show(y) + " " + show(x));
}
fn optional() {
  o: (shared view Node ! err::Status)? = mk(2);
  p = o.clone();
  match p { r: shared view Node ! err::Status { io::println(show(r)); } None { } }
}
class Oops is Cloneable & Raisable { k: int; }
impl Oops {
  view fn message() -> Str => "oops " + Str(self.k);
  fn __deinit__() { io::println("drop oops " + Str(self.k)); }
}
fn bad(i: int) -> Node ! Oops { raise Oops(i); }
fn errs() {
  z: shared view Node ! Oops = bad(6);
  w = z.clone();
  match w { n: shared view Node { } ! o: view Oops { io::print(o.message() + " "); } }
  match z { n: shared view Node { } ! o: view Oops { io::println(o.message()); } }
}
enum Ref { R(n: shared view Node), Z }
fn fields() {
  h = H(mk(3));
  g = h.r.clone();
  k = h.clone();
  c = C(mk(4));
  d = c.clone();
  io::println(show(g) + " " + show(d.r) + " " + show(k.r));
}
fn refs() {
  x = Ref::R(Node(5));
  y = x.clone();
  match y { r: view R { io::println("ref " + Str(r.n.k)); } Z { } }
}
fn main() -> int {
  local(1);
  local(0);
  optional();
  fields();
  refs();
  errs();
  return 0;
}
)pkn",
                "shared result cloned"),
            "1 1\ndrop 1\ngone 0 gone 0\n2\ndrop 2\n3 4 3\ndrop 4\ndrop 3\n"
            "ref 5\ndrop 5\noops 6 oops 6\ndrop oops 6\ndrop oops 6\n");
}

TEST(ErrorResultCodeGen, AResultHeldAsAHandleCopiesAsItselfOnItsThread) {
  // A result held `atomic` or `mutex` copies as itself on its own
  // thread: into a by-value parameter, a local and out of a frozen
  // object's field, each a new owner of the value.  A struct holding one
  // moves, and each object dies once.
  EXPECT_EQ(run(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct H { r: atomic Node ! D; }
class C { r: atomic Node ! D; }
fn takeS(x: atomic Node ! D) -> int {
  match x { n: atomic Node { return n.id; } ! e: D { return 0; } }
}
fn takeM(x: mutex Node ! D) -> int {
  r = 0;
  match x {
    n: mutex Node { lock n as v: edit { v.id += 1; r = v.id; } }
    ! e: D { }
  }
  return r;
}
fn takeH(h: H) -> int { return takeS(h.r); }
fn main() -> int {
  a: Node ! D = Node(1);
  s: atomic Node ! D = move a;
  t = s;
  io::println(Str(takeS(s) + takeS(s) + takeS(t)));
  m: mutex Node ! D = Node(4);
  takeM(m);
  io::println(Str(takeM(m)));
  u: Node ! D = Node(7);
  c: atomic C = C(move u);
  io::println(Str(takeS(c.r) + takeS(c.r)));
  h = H(Node(9));
  io::println(Str(takeH(move h)));
  return 0;
}
)pkn",
                "handle result copied on its thread"),
            "3\n6\n14\n9\n");
}

TEST(ErrorResultCodeGen, AResultStoredAsACellOrFrozenMakesItsValueSo) {
  // A unique value in a result stored as `mutex` is made a cell there, and
  // one stored as `atomic` is frozen, as a plain one is (#494):
  // through a variable, an assignment, a parameter, a method's and a
  // lambda's, a return (of a call and of a local), a class's field (by its
  // constructor and assigned), a struct's, a variant's, an optional of the
  // result, a conditional and a `move`.  An error stays as it is.
  EXPECT_EQ(run(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D" + Str(self.code); }
class H { f: mutex Node ! D; }
struct P { f: atomic Node ! D; }
enum S { Full(f: mutex Node ! D), Empty }
fn bump(m: mutex Node ! D) -> int {
  r = -1;
  match m {
    v: mutex Node { lock v as n: edit { n.id += 1; r = n.id; } }
    ! e: D { }
  }
  return r;
}
class K { view fn take(m: mutex Node ! D) -> int => bump(move m); }
fn make(i: int) -> Node ! D { return Node(i); }
fn fail() -> Node ! D { raise D(4); }
fn read(a: atomic Node ! D) -> int {
  match a { v: atomic Node { return v.id; } ! e: D { return -1; } }
}
fn retM(i: int) -> mutex Node ! D { return make(i); }
fn retLocal(i: int) -> mutex Node ! D {
  let a = make(i);
  return a;
}
fn retA(i: int) -> atomic Node ! D { return make(i); }
fn show(m: mutex Node ! D) {
  match m {
    v: mutex Node { lock v as n: view { io::print(Str(n.id) + " "); } }
    ! e: D { io::print(e.message() + " "); }
  }
}
fn main() -> int {
  let m: mutex Node ! D = make(1);
  show(move m);
  m2: mutex Node ! D = make(2);
  m2 = make(3);
  show(move m2);
  io::print(Str(bump(make(4))) + " ");
  let k = K();
  io::print(Str(k.take(make(5))) + " ");
  show(retM(7));
  show(retLocal(8));
  io::print(Str(read(retA(9))) + " ");
  let h: H = H(make(10));
  io::print(Str(bump(h.f)) + " ");
  h.f = make(11);
  io::print(Str(bump(h.f)) + " ");
  p: P = P(make(13));
  io::print(Str(read(p.f)) + " ");
  let b: S = S::Full(make(14));
  match b { f: Full { show(f.f); } Empty { } }
  let o: (mutex Node ! D)? = make(15);
  match move o { n: mutex Node ! D { show(move n); } None { } }
  let f = fn(z: mutex Node ! D) { show(move z); };
  f(make(16));
  let c: mutex Node ! D =
      if k.take(make(0)) > 0 then make(17) else make(0);
  show(move c);
  let a = make(18);
  let ma: mutex Node ! D = move a;
  show(move ma);
  let me: mutex Node ! D = fail();
  show(move me);
  let at: atomic Node ! D = make(19);
  io::println(Str(read(move at)));
  return 0;
}
)pkn",
                "result made a cell or frozen"),
            "1 3 5 6 7 8 9 11 12 13 14 15 16 17 18 D4 19\n");
}

TEST(ErrorResultCodeGen,
     AResultWithSeveralErrorsStoredAsACellOrFrozenMakesItsValueSo) {
  // With several errors after `!`, in either order, the value is made a
  // cell or frozen where it is stored, also when the store widens the
  // errors (a `Node ! D` into a `mutex Node ! D | E`): through a variable,
  // an assignment, a parameter, a return (of a call and of a local), a
  // `try` that widens, a nested result, an optional of the result and an
  // error path (#494).  The cell is written by two tasks and the frozen
  // object, cloned too, read by two.
  EXPECT_EQ(run(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D" + Str(self.code); }
struct E is Raisable { code: int; }
impl E { view fn message() -> Str => "E" + Str(self.code); }
struct F is Raisable { code: int; }
impl F { view fn message() -> Str => "F" + Str(self.code); }
fn make(i: int) -> Node ! D { return Node(i); }
fn makeE(i: int, fail: bool) -> Node ! E {
  if fail { raise E(i); }
  return Node(i);
}
fn makeDE(i: int) -> Node ! D | E { return Node(i); }
fn show(m: mutex Node ! D | E) {
  match m {
    v: mutex Node {
      lock v as n: edit { n.id += 100; io::print(Str(n.id) + " "); }
    }
    ! d: D { io::print(d.message() + " "); }
    e: _ { io::print(e.message() + " "); }
  }
}
fn read(a: atomic Node ! E | D) -> int {
  match a { v: atomic Node { return v.id; } e: _ { return -1; } }
}
fn retW(i: int) -> mutex Node ! D | E { return make(i); }
fn retWL(i: int) -> mutex Node ! E | D {
  let a = makeE(i, False);
  return a;
}
fn retA(i: int) -> atomic Node ! D | E { return makeE(i, False); }
fn tw(i: int) -> mutex Node ! D | E | F {
  let a = try makeDE(i);
  return a;
}
fn twr(i: int) -> (mutex Node ! D | E) ! F { return makeDE(i); }
async fn rd(x: atomic Node ! E | D) -> int => read(move x);
async fn bump(x: mutex Node ! D | E) -> int {
  r = 0;
  match x {
    n: mutex Node { lock n as v: edit { v.id += 1; r = v.id; } }
    e: view _ { }
  }
  return r;
}
fn main() -> int {
  let m: mutex Node ! D | E = make(1);
  show(move m);
  let m2: mutex Node ! D | E = makeE(2, False);
  show(move m2);
  let m3: mutex Node ! D | E = makeE(3, True);
  show(move m3);
  show(make(4));
  show(retW(5));
  show(retWL(6));
  io::print(Str(read(retA(7))) + " ");
  let at: atomic Node ! E | D = make(8);
  io::print(Str(read(move at)) + " ");
  match tw(9) {
    v: mutex Node { lock v as n: view { io::print(Str(n.id) + " "); } }
    e: _ { }
  }
  match twr(10) {
    r: mutex Node ! D | E { show(move r); }
    ! f: F { }
  }
  let o: (mutex Node ! E | D)? = make(11);
  match move o { n: mutex Node ! E | D { show(move n); } None { } }
  m4: mutex Node ! D | E = makeDE(12);
  m4 = makeE(13, False);
  show(move m4);
  let a: atomic Node ! E | D = make(5);
  let t1 = rd(a);
  let t2 = rd(a.clone());
  let c: mutex Node ! D | E = make(0);
  let t3 = bump(c);
  let t4 = bump(c);
  io::println(Str(await t1 + await t2) + " " + Str(await t3 + await t4));
  return 0;
}
)pkn",
                "several errors made a cell or frozen"),
            "101 102 E3 104 105 106 7 8 9 110 111 113 10 3\n");
}

TEST(ErrorResultCodeGen, ADestructuredOrBorrowedResultKeepsItsValuesForm) {
  // A destructuring stores a `shared` result's value in a `shared` result
  // and a unique one's in a unique one; a `view` borrows a result held
  // `shared` or `atomic`, and an `edit` a unique one (#494).  The
  // `shared` object is never written, and each object dies once.
  EXPECT_EQ(run(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
fn r(s: shared view Node) -> shared view Node ! D { return s; }
fn make(i: int) -> Node ! D { return Node(i); }
fn peek(x: view Node ! D) -> int {
  match x { n: view Node { return n.id; } ! e: D { return -1; } }
}
fn setTo(x: edit Node ! D, i: int) { x = make(i); }
fn main() -> int {
  let s: shared view Node = Node(1);
  a: shared view Node ! D = make(0);
  k = 0;
  let t = (r(s), 2);
  a, k = move t;
  b: Node ! D = make(0);
  let u = (make(3), 4);
  b, k = move u;
  match b { n: edit Node { n.id += 10; } ! e: D { } }
  io::print(Str(peek(b)) + " ");
  g: atomic Node ! D = make(5);
  setTo(b, 6);
  io::println(Str(peek(a)) + " " + Str(k) + " " + Str(peek(b)) + " " +
              Str(peek(g)) + " " + Str(s.id));
  return 0;
}
)pkn",
                "result destructured or borrowed"),
            "13 1 4 6 5 1\n");
}

TEST(ErrorResultCodeGen, AResultMadeACellOrFrozenIsCopiedAcrossThreads) {
  // Made a cell or frozen where it is stored (#494), a result's value is
  // copied as a handle into tasks and `parallel for` bodies: by itself, by
  // its clone (an `atomic` one's), in a struct and out of a frozen
  // object's field.  The writes are made under the cell's lock, and every
  // count is atomic.
  EXPECT_EQ(run(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct H { r: atomic Node ! D; }
class C { r: atomic Node ! D; }
fn make(i: int) -> Node ! D { return Node(i); }
fn idOf(x: atomic Node ! D) -> int {
  match x { n: atomic Node { return n.id; } ! e: D { return 0; } }
}
async fn bump(x: mutex Node ! D) -> int {
  for i in 0..100 {
    match x { n: mutex Node { lock n as v: edit { v.id += 1; } } ! e: D { } }
  }
  return 0;
}
async fn read(x: atomic Node ! D) -> int {
  s = 0;
  for i in 0..100 { s += idOf(x); }
  return s;
}
async fn readH(h: H) -> int { return idOf(h.r); }
async fn readC(c: atomic C) -> int {
  s = 0;
  for i in 0..100 { s += idOf(c.r); }
  return s;
}
fn main() -> int {
  m: mutex Node ! D = make(0);
  let t1 = bump(m);
  let t2 = bump(m);
  let d1 = await t1;
  let d2 = await t2;
  match m { n: mutex Node { lock n as v: view { io::println(Str(v.id)); } } ! e: D { } }
  s: atomic Node ! D = make(1);
  let t3 = read(s);
  let t4 = read(s.clone());
  h = H(make(2));
  let t5 = readH(h);
  let t6 = readH(h);
  c: atomic C = C(make(3));
  let t7 = readC(c);
  io::println(Str(await t3 + await t4 + await t5 + await t6 + await t7));
  total = 0;
  parallel for i in 0..1000 {
    y = s;
    total += idOf(y) + idOf(s.clone());
  }
  io::println(Str(total));
  return 0;
}
)pkn",
                "result copied across threads"),
            "200\n504\n2000\n");
}

TEST(ErrorResultCodeGen, AVariableReturnedIntoACellOrFrozenResultLeaves) {
  // A local or a by-value parameter a `return` hands on into a `mutex` or
  // an `atomic` result leaves with its bytes (#494): through a
  // conditional's branch (of two locals, or of a local and a call), and as
  // the value an optional or an outer result wraps, from a function and a
  // lambda; an `async fn`'s value, which its future owns, is frozen once it
  // is awaited.  The freeze finds one owner, and the cell holds the only
  // reference.
  EXPECT_EQ(run(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
fn make(i: int) -> Node ! D { return Node(i); }
fn idA(a: atomic Node ! D) -> int {
  match a { v: atomic Node { return v.id; } ! e: D { return -1; } }
}
fn idM(m: mutex Node ! D) -> int {
  r = -1;
  match m { v: mutex Node { lock v as n: view { r = n.id; } } ! e: D { } }
  return r;
}
fn pick(c: int) -> atomic Node ! D {
  x = make(1);
  y = make(2);
  return if c > 0 then x else y;
}
fn mix(c: int) -> atomic Node ! D {
  x = make(3);
  return if c > 0 then x else make(4);
}
fn opt(c: int, p: Node ! D) -> (atomic Node ! D)? {
  x = make(5);
  if c > 0 { return p; }
  return x;
}
fn outer(c: int) -> (atomic Node ! D) ! D {
  x = make(7);
  if c > 0 { return x; }
  return if c == 0 then x else make(8);
}
fn pickM(c: int) -> (mutex Node ! D)? {
  x = make(9);
  y = make(10);
  return if c > 0 then x else y;
}
async fn later(c: int) -> (Node ! D)? {
  x = make(11);
  y = make(12);
  return if c > 0 then x else y;
}
fn main() -> int {
  io::print(Str(idA(pick(1))) + " " + Str(idA(pick(0))) + " ");
  io::print(Str(idA(mix(1))) + " " + Str(idA(mix(0))) + " ");
  match opt(1, make(6)) { v: atomic Node ! D { io::print(Str(idA(v)) + " "); } None { } }
  match opt(0, make(6)) { v: atomic Node ! D { io::print(Str(idA(v)) + " "); } None { } }
  match outer(1) { v: atomic Node ! D { io::print(Str(idA(v)) + " "); } ! e: D { } }
  match outer(-1) { v: atomic Node ! D { io::print(Str(idA(v)) + " "); } ! e: D { } }
  match pickM(0) { v: mutex Node ! D { io::print(Str(idM(v)) + " "); } None { } }
  let f = fn(c: int) -> (atomic Node ! D) ! D {
    x = make(13);
    return x;
  };
  match f(1) { v: atomic Node ! D { io::print(Str(idA(v)) + " "); } ! e: D { } }
  match await later(0) { v: Node ! D { io::println(Str(idA(move v))); } None { } }
  return 0;
}
)pkn",
                "variable returned into a made result"),
            "1 2 3 4 6 5 7 8 10 13 12\n");
}

TEST(ErrorResultCodeGen, AResultWithASharedValueAndAUniqueErrorMoves) {
  // `shared view Node ! Status` holds the error's message uniquely: it moves,
  // out of a field and a tuple too, and each object dies once.
  EXPECT_EQ(run(R"pkn(import ::error as err;
class Node { id: int; }
struct H { r: shared view Node ! err::Status; }
fn show(r: shared view Node ! err::Status) {
  match r {
    n: shared view Node { io::println(Str(n.id)); }
    ! e: view err::Status { io::println(e.message()); }
  }
}
fn take(h: H) { show(move h.r); }
fn takeT(t: (shared view Node ! err::Status, int)) {
  a, _ = move t;
  show(move a);
}
fn fail() -> shared view Node ! err::Status {
  raise err::Status(err::Code::NotFound, "gone");
}
fn main() -> int {
  x: shared view Node ! err::Status = Node(1);
  show(move x);
  let h = H(Node(2));
  take(move h);
  let t: (shared view Node ! err::Status, int) = (Node(3), 0);
  takeT(move t);
  take(H(fail()));
  return 0;
}
)pkn",
                "unique error moved"),
            "1\n2\n3\ngone\n");
}

TEST(ErrorResultCodeGen, AResultWithSeveralErrorsAndASharedValueIsCopied) {
  // With several errors in any order, `shared view Node ! D | E` copies as one
  // with one error does: into a parameter, a `mutex` one, an optional, a
  // field, a tuple's element, a capture, a clone and a `try` that widens,
  // its error side too; the caller's value stays.  One unique error among
  // them (`Status`) moves it, and each object dies once.
  EXPECT_EQ(run(R"pkn(import ::error as err;
class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct E is Raisable { code: int; }
impl E { view fn message() -> Str => "E"; }
struct H { r: shared view Node ! E | D; }
fn show(x: shared view Node ! D | E) {
  match x {
    n: shared view Node { io::print(Str(n.id) + " "); }
    ! d: D { io::print("D "); }
    e: _ { io::print("rest "); }
  }
}
fn take(x: shared view Node ! D | E) { }
fn takeM(x: mutex Node ! E | D) { }
fn takeO(o: (shared view Node ! D | E)?) { }
fn takeH(h: H) { }
fn takeT(t: (shared view Node ! D | E, int)) { }
fn wide(x: shared view Node ! D | E) -> shared view Node ! E | err::Status | D {
  let n = try x;
  return n;
}
fn fail() -> shared view Node ! D | E { raise E(9); }
fn showS(r: shared view Node ! D | err::Status) {
  match r {
    n: shared view Node { io::print(Str(n.id) + " "); }
    ! e: view err::Status { io::print(e.message() + " "); }
    ! d: D { io::print("D "); }
  }
}
fn moveH(r: shared view Node ! D | err::Status) { showS(move r); }
fn gone() -> shared view Node ! D | err::Status {
  raise err::Status(err::Code::NotFound, "gone");
}
fn main() -> int {
  x: shared view Node ! D | E = Node(1);
  take(x);
  show(x);
  m: mutex Node ! D | E = Node(2);
  takeM(m);
  match m {
    n: mutex Node { lock n as v: view { io::print(Str(v.id) + " "); } }
    e: view _ { }
  }
  o: (shared view Node ! E | D)? = Node(3);
  takeO(o);
  match o { r: shared view Node ! D | E { show(r); } None { io::print("None "); } }
  let h = H(Node(4));
  takeH(h);
  show(h.r);
  let t: (shared view Node ! D | E, int) = (Node(5), 0);
  takeT(t);
  show(t.0);
  let c = fn() { take(x); };
  c();
  let y = x.clone();
  show(y);
  match wide(x) { n: shared view Node { io::print(Str(n.id) + " "); } e: _ { } }
  show(x);
  let f = fail();
  take(f);
  show(f);
  showS(gone());
  s: shared view Node ! D | err::Status = Node(6);
  moveH(move s);
  io::println("");
  return 0;
}
)pkn",
                "several errors copied"),
            "1 2 3 4 5 1 1 1 rest gone 6 \n");
}

TEST(ErrorResultCodeGen, AQualifierOverAResultIsItsValues) {
  // A `shared view` result given to a generic function, inferred or written
  // (`id<T>` with T = `shared view K ! A | B`), an array of them returned and a
  // variable's lone `shared view`: the arms read the object the caller holds,
  // and a `shared` one is written through.  Each object dies once.
  EXPECT_EQ(run(R"pkn(class K { v: int; }
fn r(s: shared view K, fail: bool) -> shared view K ! A | B {
  if fail { raise B(); }
  return s;
}
fn rm(s: shared K) -> shared K ! A { return s; }
fn id<T>(x: T) -> T { return x; }
fn many(s: shared view K) -> [shared view K ! A | B; 2] {
  return [r(s, False), r(s, True)];
}
fn show(x: shared view K ! A | B) {
  match x {
    k: view K { io::println("value " + Str(k.v)); }
    e: view _ { io::println("error " + e.message()); }
  }
}
fn main() -> int {
  let s: shared view K = K(1);
  show(id(r(s, False)));
  show(id<shared view K ! A | B>(r(s, True)));
  let w: shared K = K(2);
  match id(rm(w)) {
    k: K { k.v = 3; }
    ! e: A { }
  }
  let y: shared view = r(s, False);
  show(move y);
  let a = many(s);
  match a[1] {
    k: view K { }
    e: view _ { io::println("element " + e.message()); }
  }
  io::println(Str(s.v) + " " + Str(w.v));
  return 0;
}
)pkn",
                "AQualifierOverAResultIsItsValues"),
            "value 1\nerror B\nvalue 1\nelement B\n1 3\n");
}

// A set whose member is a type parameter bounded `is Raisable` (docs/
// language/20-errors.md): each instance carries the error its argument
// names, a `try` passes it up, and a generic class holds the result.
TEST(ErrorResultCodeGen, AGenericErrorSetCarriesEachInstancesError) {
  EXPECT_EQ(run(R"pkn(fn pick<E is Raisable>(r: int ! E, d: int) -> int {
  match r {
    v: int { return v; }
    ! e: view E { io::println(e.message()); return d; }
  }
}
fn fa(k: int) -> int ! A { if k < 0 { raise A(); } return k; }
fn fb(k: int) -> int ! B { if k < 0 { raise B(); } return k; }
fn chain<E is Raisable>(r: int ! E) -> int ! E { let v = try move r; return v * 2; }
struct Bad { code: int; }
impl Bad { view fn message() -> Str { return "bad " + Str(self.code); } }
impl Raisable for Bad;
fn fbad(k: int) -> int ! Bad { if k < 0 { raise Bad(4); } return k; }
class Hold<E is Raisable> { r: int ! E; }
impl Hold<E is Raisable> {
  view fn take(d: int) -> int {
    match self.r {
      v: int { return v; }
      ! e: E { io::println("held " + e.message()); return d; }
    }
  }
}
fn main() -> int {
  io::println(Str(pick(fa(5), 1)));
  io::println(Str(pick(fa(-1), 1)));
  io::println(Str(pick(fb(-1), 2)));
  match chain(fa(3)) {
    n: int { io::println(Str(n)); }
    ! e: A { io::println("no"); }
  }
  io::println(Str(Hold(fbad(-1)).take(9)));
  io::println(Str(Hold(fbad(2)).take(9)));
  return 0;
}
)pkn",
                "generic error set"),
            "5\nA\n1\nB\n2\n6\nheld bad 4\n9\n2\n");
}

// A set value's `message()` called through a part of what holds it (#525):
// a field of a struct and of a class, the field of a field, a tuple's
// element, an array's element, and a field read in a generic function,
// with and without a bound.  Each is the member's message.
TEST(ErrorResultCodeGen, ASetValuesMessageThroughAPartIsItsMembers) {
  EXPECT_EQ(run(R"pkn(struct W<T> { v: T; }
struct Two<T> { w: W<T>; }
class H<T> { v: T; }
fn show<T is Raisable>(w: view W<T>) -> Str => w.v.message();
fn showAny<T>(w: view W<T>) -> Str => w.v.message();
fn f(c: bool) -> int ! A | B {
  if c { raise A(); }
  raise B();
}
fn each(c: bool) {
  match f(c) {
    n: int { io::println(n); }
    e: _ {
      let w = W(move e);
      io::println(w.v.message() + show(w) + showAny(w));
    }
  }
  match f(c) {
    n: int { io::println(n); }
    e: _ { io::println(H(move e).v.message()); }
  }
  match f(c) {
    n: int { io::println(n); }
    e: _ {
      let t = Two(W(move e));
      io::println(t.w.v.message());
    }
  }
  match f(c) {
    n: int { io::println(n); }
    e: _ {
      let p = (move e, 1);
      io::println(p.0.message() + Str(p.1));
    }
  }
  match f(c) {
    n: int { io::println(n); }
    e: _ {
      let xs = [move e];
      io::println(xs[0].message() + Str(xs[0].message().len()));
    }
  }
}
fn main() -> int {
  each(False);
  each(True);
  return 0;
}
)pkn",
                "set value message"),
            "BBB\nB\nB\nB1\nB1\nAAA\nA\nA\nA1\nA1\n");
}

// A `try` around a conditional covers the call in each arm, into a result
// slot too: a failing arm leaves the function, whose later `return` never
// runs, as a `try` of the call alone does.  Passed to a parameter that is a
// result, the arms' calls go as they are, as a call alone does, through a
// nested conditional too, and to one that is not, they are covered.
TEST(ErrorResultCodeGen, ATryCoversTheArmsOfAConditional) {
  EXPECT_EQ(run(R"pkn(
fn f(n: int) -> int ! A {
  if n < 0 { raise A(); }
  return n;
}
fn one(c: bool) -> int ! A {
  let r: int ! A = try f(if c then 1 else -1);
  return 7;
}
fn arms(c: bool) -> int ! A {
  let r: int ! A = try (if c then f(1) else f(-1));
  return 7;
}
fn plain(c: bool) -> int ! A {
  let r = try (if c then f(1) else f(-1));
  return r + 7;
}
fn keep(r: int ! A) -> int ! A { return 5; }
fn use(n: int) -> int { return n; }
fn passed(c: bool) -> int ! A {
  let a = try keep(f(-1));
  let b = try keep(if c then f(1) else f(-1));
  let d = try keep(if c then f(1) else if c then f(2) else f(-1));
  return a + b + d;
}
fn covered(c: bool) -> int ! A {
  let n = try use(if c then f(1) else f(-1));
  return n + 7;
}
fn show(r: int ! A) {
  match move r {
    v: int { io::println(v); }
    ! e: A { io::println(e.message()); }
  }
}
fn main() -> int {
  show(one(True));
  show(one(False));
  show(arms(True));
  show(arms(False));
  show(plain(True));
  show(plain(False));
  show(passed(False));
  show(covered(True));
  show(covered(False));
  return 0;
}
)pkn",
                "try of a conditional"),
            "7\nA\n7\nA\n8\nA\n15\n8\nA\n");
}
