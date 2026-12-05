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
    ! e: A { io::println("A"); }
    ! e: B { io::println("B"); }
    ! e: Cc { io::println("C"); }
  }
}
fn assignOver() {
  w: int ! A | B = 1;
  w = fb(True);
  match w {
    n: int { io::println("n"); }
    e: _ { io::println("assigned " + e.message()); }
  }
  w = fb(False);
  match w {
    n: int { io::println("assigned " + Str(n)); }
    e: _ { }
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
    ! e: Fail { io::println("error " + e.message()); }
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
fn first(xs: Res[2]) -> int { return xs[0].id; }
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
struct Tag { s: shared Node; }
impl Tag { view fn message() -> Str { return "tag " + Str(self.s.v); } }
impl Raisable for Tag;
errors Mixed = Errno | Other;
fn code(k: int) -> int ! Mixed {
  if k == 1 { raise Errno(1); }
  if k == 2 { raise Other(); }
  return 0;
}
fn tagged(n: shared Node) -> int ! Tag { raise Tag(n); }
fn main() -> int {
  match code(1) { n: int { } e: _ { io::println(e.message()); } }
  match code(2) { n: int { } e: _ { io::println(e.message()); } }
  let node: shared = Node(9);
  let t = tagged(node);
  let w: int ! Tag | Other = t;
  match w {
    n: int { }
    ! e: Tag { io::println(e.message()); }
    ! e: Other { }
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
  // A strict subclass's arm tests the class exactly; a borrowing `match`'s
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
    ! a: A { io::println("a"); }
    ! b: B { io::println("b"); }
    e: _ { io::println("one " + e.message()); }
  }
}
fn main() -> int {
  for k in 0..3 {
    match sub(k) {
      n: int { io::println("value " + Str(n)); }
      ! s: Sub { io::println("exact " + s.message()); }
      ! b: Base { io::println("base " + b.message()); }
      ! a: A { }
    }
  }
  let r = three(1);
  borrowOne(r);
  match r {
    n: int { io::println("n"); }
    e: _ { io::println("several " + e.message()); }
  }
  match r {
    n: int { }
    e: _ { io::println("again " + e.message()); }
  }
  return 0;
}
)pkn",
                "Arms"),
            "value 3\nexact Base\nbase Base\nb\nseveral B\nagain B\n");
}

TEST(ErrorResultCodeGen, InoutKeepsWhatWasWritten) {
  // An `inout` parameter keeps the writes made before a raise; an `inout`
  // arm goes back to its subject on a raise and on a failing `try`.
  EXPECT_EQ(run(R"pkn(struct Pt { x: int; y: int; }
enum Shape { Circle(r: int), Square(s: int) }
fn fail(c: bool) -> int ! A { if c { raise A(); } return 1; }
fn bump(n: inout int, c: bool) -> ! A {
  n = n + 1;
  if c { raise A(); }
  n = n + 10;
}
fn edit(s: inout Shape, c: bool) -> int ! A {
  match s {
    sq: inout Square {
      sq.s = 99;
      let n = try fail(c);
      sq.s = 100;
    }
    _ { }
  }
  return 0;
}
fn editRes(r: inout (Pt ! A), c: bool) -> int ! A {
  match r {
    p: inout Pt {
      p.x = 7;
      if c { raise A(); }
      p.y = 8;
    }
    ! e: A { }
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
  match edit(s, True) { k: int { } ! e: A { io::println("edit failed"); } }
  show(s);
  match edit(s, False) { k: int { } ! e: A { } }
  show(s);
  r: Pt ! A = Pt(1, 2);
  match editRes(r, True) { k: int { } ! e: A { io::println("editRes failed"); } }
  match r { p: Pt { io::println(Str(p.x) + " " + Str(p.y)); } ! e: A { } }
  match editRes(r, False) { k: int { } ! e: A { } }
  match r { p: Pt { io::println(Str(p.x) + " " + Str(p.y)); } ! e: A { } }
  return 0;
}
)pkn",
                "Inout"),
            "bumped 11\nkept 12\nedit failed\nsquare 99\nsquare 100\n"
            "editRes failed\n7 2\n7 8\n");
}

TEST(ErrorResultCodeGen, AnInoutArmWritesBackWhateverItBinds) {
  // An `inout` arm on a result or a set value goes back as its case, whatever
  // it binds: a scalar, enum, `Str`, class or optional success (a
  // reference one `mutable`), a class error replaced (the old object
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
errors MissBad = Miss | Bad;
fn miss(n: int) -> int ! Miss { raise Miss(n); }
fn show(r: view (int ! Miss)) {
  match r {
    n: int { io::println("int " + Str(n)); }
    ! e: Miss { io::println(e.message()); }
  }
}
fn main() -> int {
  r: int ! Miss = 1;
  match r { n: inout int { n = n + 41; } ! e: inout Miss { } }
  show(r);
  r = miss(1);
  match r { n: inout int { } ! e: inout Miss { e = Miss(e.n + 5); } }
  show(r);
  match r { n: int { } ! e: inout Miss { e.n = e.n * 10; } }
  show(r);
  match r { n: int { } ! e: inout Miss { e = Miss(7); r = 3; } }
  show(r);
  b: bool ! Miss = True;
  match b { x: inout bool { x = False; } ! e: Miss { } }
  match b { x: bool { io::println(Str(x)); } ! e: Miss { } }
  f: float ! Miss = 1.5;
  match f { x: inout float { x = x * 2.0; } ! e: Miss { } }
  match f { x: float { io::println(Str(x)); } ! e: Miss { } }
  s: mutable Str ! Miss = "hi";
  match s { x: inout Str { x = x + " there"; } ! e: Miss { } }
  match s { x: Str { io::println(x); } ! e: Miss { } }
  k: mutable K ! Miss = K(1);
  match k { x: inout K { x = K(x.v + 9); } ! e: Miss { } }
  match k { x: K { io::println("K " + Str(x.v)); } ! e: Miss { } }
  o: int? ! Miss = 3;
  match o { x: inout int? { x = None; } ! e: Miss { } }
  match o { x: int? { io::println(Str(x)); } ! e: Miss { } }
  ok: mutable K? ! Miss = None;
  match ok { x: inout K? { x = K(4); } ! e: Miss { } }
  match ok { x: K? { match x { y: K { io::println("K? " + Str(y.v)); } None { } } } ! e: Miss { } }
  su: Suit ! Miss = Suit::Hearts;
  match su { x: inout Suit { x = Suit::Spades; } ! e: Miss { } }
  match su {
    x: Suit { match x { Spades { io::println("spades"); } _ { io::println("hearts"); } } }
    ! e: Miss { }
  }
  v: MissBad = Miss(2);
  match v { m: inout Miss { m = Miss(77); } x: inout Bad { } }
  match v { m: Miss { io::println(m.message()); } x: Bad { } }
  v = Bad(1);
  match v { m: inout Miss { } x: inout Bad { x.n = 8; } }
  io::println(v.message());
  return 0;
}
)pkn",
                "InoutBindings"),
            "int 42\nMiss 6\nMiss 60\nint 3\nFalse\n3\nhi there\n"
            "K 10\nNone\nK? 4\nspades\nMiss 77\nBad 8\n");
}

TEST(ErrorResultCodeGen, AnInoutArmOfANamedSetGoesBackAsItsCase) {
  // A named set's `inout` arm binds a set value, which goes back as the case
  // its tag names; a struct error with a `__deinit__` runs it once, when it
  // is replaced.  A strict subclass's arm, and its base's, write back too.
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
errors GoneDd = Gone | Dd;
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
    ! l: Late { io::println("late " + l.message()); }
    e: _ { io::println(e.message()); }
  }
}
fn main() -> int {
  r = three(1);
  match r { n: int { } ! e: inout GoneDd { e = Dd(9); } ! b: B { } }
  show(r);
  r = three(3);
  match r { n: int { } ! e: inout GoneDd { e = Gone(4); } ! b: B { } }
  show(r);
  r = three(3);
  match r { n: int { } ! e: inout GoneDd { } ! b: B { } }
  show(r);
  r = three(2);
  match r { ! l: inout Late { l = Late(l.n + 20); } n: int { } e: _ { } }
  show(r);
  match r { n: int { } ! g: inout Gone { g = Gone(g.n + 1); } e: _ { } }
  show(r);
  v = noValue(1);
  match v { void { } ! d: inout Dd { d = Dd(d.n + 1); } ! g: Gone { } }
  match v { void { } ! d: inout Dd { d.n = 40; } ! g: Gone { } }
  match v { void { io::println("void"); } ! d: Dd { io::println(d.message()); } ! g: Gone { } }
  return 0;
}
)pkn",
                "InoutSets"),
            "Dd 9\ndeinit Dd 9\ndeinit Dd 3\nGone 4\nDd 3\n"
            "deinit Dd 3\nlate Gone 22\nGone 23\ndeinit Dd 1\nDd 40\n"
            "deinit Dd 40\n");
}

TEST(ErrorResultCodeGen, AnInoutArmOnAResultInAnyPlace) {
  // An `inout` arm's subject in an `inout` parameter, a field of a `mutable`
  // parameter or of a `shared mutable` object, an array's element, and a
  // result nested in a result.
  EXPECT_EQ(run(R"pkn(class Miss { n: int; }
impl Miss {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "Miss " + Str(self.n); }
}
impl Raisable for Miss;
class K { v: int; }
impl K { fn __init__(v: int) { self.v = v; } }
class Holder { r: K? ! Miss; arr: (int ! Miss)[2]; }
impl Holder { fn __init__() { self.r = None; self.arr = [1, 2]; } }
fn miss(n: int) -> int ! Miss { raise Miss(n); }
fn missOuter(n: int) -> (int ! Miss) ! B { return miss(n); }
fn show(r: view (int ! Miss)) {
  match r {
    n: int { io::println("int " + Str(n)); }
    ! e: Miss { io::println(e.message()); }
  }
}
fn bump(r: inout (int ! Miss)) {
  match r { n: inout int { n = n * 2; } ! e: inout Miss { e = Miss(e.n * 2); } }
}
fn edit(h: mutable Holder) -> Holder {
  match h.r { k: inout K? { k = K(3); } ! e: Miss { } }
  match h.arr[0] { n: inout int { n = 10; } ! e: Miss { } }
  return h;
}
fn main() -> int {
  q: int ! Miss = 4;
  bump(q);
  show(q);
  q = miss(4);
  bump(q);
  show(q);
  h: mutable Holder = Holder();
  h = edit(move h);
  match h.r { k: K? { match k { x: K { io::println("K " + Str(x.v)); } None { } } } ! e: Miss { } }
  show(h.arr[0]);
  match h.r { k: inout K? { k = None; } ! e: Miss { } }
  match h.r { k: K? { io::println(Str(k == None)); } ! e: Miss { } }
  match h.arr[1] { n: int { } ! e: inout Miss { } }
  sh: shared mutable Holder = Holder();
  match sh.arr[1] { n: inout int { n = 22; } ! e: Miss { } }
  show(sh.arr[1]);
  xs: (int ! Miss)[2] = [miss(5), 6];
  match xs[0] { n: int { } ! e: inout Miss { e = Miss(e.n + 50); } }
  show(xs[0]);
  nr = missOuter(3);
  match nr {
    inner: inout int ! Miss {
      match inner { n: int { } ! e: inout Miss { e = Miss(e.n + 30); } }
    }
    ! b: B { }
  }
  match nr { inner: int ! Miss { show(inner); } ! b: B { } }
  match nr {
    inner: inout int ! Miss { inner = 8; }
    ! b: B { }
  }
  match nr { inner: int ! Miss { show(inner); } ! b: B { } }
  return 0;
}
)pkn",
                "InoutPlaces"),
            "int 8\nMiss 8\nK 3\nint 10\nTrue\nint 22\nMiss 55\n"
            "Miss 33\nint 8\n");
}

TEST(ErrorResultCodeGen, AParallelForChangesAnArrayOfValueResults) {
  // A result whose parts are values is a value: each iteration binds its
  // own element 'inout', and the elements go back as their cases.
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
  xs: (int ! S | T)[4] = [1, mkS(2), 3, mkT(4)];
  zs: (! S)[3] = [okV(), errV(7), okV()];
  parallel for i in 0..4 {
    match xs[i] {
      n: inout int { n = n * 10; }
      ! e: inout S { e = S(e.n + 1000); }
      ! t: inout T { t.k = t.k + 100; }
    }
  }
  parallel for i in 0..3 {
    match zs[i] {
      void { }
      ! e: inout S { e.n = e.n * 3; }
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
  // An `inout` arm's binding goes back when the arm leaves early: by a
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
    x: Str { io::println("Str " + x); }
    ! e: Miss { io::println(e.message()); }
  }
}
fn viaRaise(r: inout (Str ! Miss), c: bool) -> ! B {
  match r {
    x: inout Str { x = x + "+r"; if c { raise B(); } x = x + "!"; }
    ! e: inout Miss { e = Miss(e.n + 1); if c { raise B(); } }
  }
}
fn viaTry(r: inout (Str ! Miss), c: bool) -> int ! B {
  match r {
    x: inout Str { x = x + "+t"; let k = try fail(c); x = x + Str(k); }
    ! e: inout Miss { e = Miss(e.n + 10); let k = try fail(c); }
  }
  return 0;
}
fn viaReturn(r: inout (Str ! Miss), c: bool) -> int {
  match r {
    x: inout Str { x = x + "+ret"; if c { return 1; } x = x + "?"; }
    ! e: inout Miss { e = Miss(e.n + 100); if c { return 1; } }
  }
  return 0;
}
fn reraise(r: inout (int ! Miss)) -> ! Miss {
  match r {
    n: inout int { n = 5; }
    ! e: inout Miss { e = Miss(e.n + 1000); raise Miss(e.n); }
  }
}
fn missI(n: int) -> int ! Miss { raise Miss(n); }
fn main() -> int {
  s: mutable Str ! Miss = "s";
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
    match s { x: inout Str { } ! e: inout Miss { e = Miss(e.n + 1); if i == 1 { break; } } }
    i = i + 1;
  }
  show(s);
  i = 0;
  while i < 3 {
    i = i + 1;
    match s { x: inout Str { } ! e: inout Miss { e = Miss(e.n * 2); if i < 3 { continue; } } }
  }
  show(s);
  q = missI(7);
  match reraise(q) { void { } ! e: Miss { io::println("reraised " + e.message()); } }
  match q { k: int { } ! e: Miss { io::println("kept " + e.message()); } }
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
errors FileErrors = A | B;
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
    ! e: A { io::println("error A"); }
  }
}
fn main() -> int {
  let h = Holder(fa(True));
  show(h.r);
  let p = Pair(fs(False), 2);
  match p.r { s: Str { io::println(s); } e: _ { } }
  let s = Slot::Full(fa(False));
  match s { f: Full { show(f.r); } Empty { } }
  let t = (fa(True), fs(True));
  show(t.0);
  let arr = [fa(False), fa(True)];
  show(arr[0]);
  show(arr[1]);
  let o: (int ! A)? = fa(False);
  match o { r: int ! A { show(r); } _ { } }
  let fe: FileErrors? = B();
  match fe { e: FileErrors { io::println("opt " + e.message()); } _ { } }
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
  es = cl::List<FileErrors>();
  es.push(A());
  es.push(B());
  match es.at(1) { e: _ { io::println("list " + e.message()); } }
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
    v: Str { io::println("loaded " + v); }
    e: _ { io::println("failed " + e.message()); }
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
    v: T { return v.toString(); }
    e: _ { return e.message(); }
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
  let m: mutable = Counter(1);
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
  match o { v: (int, Str) { io::println(v.1); } None { io::println("none"); } }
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
  // `try r` of a Copyable result and `try move r` of a move-only one, whose
  // success is a reference: the `try` holds the one it gives, which its
  // reader takes or lets go of.
  EXPECT_EQ(run(R"pkn(class W { n: int; }
impl W { view fn get() -> int { return self.n; } }
fn sw(k: int) -> shared W ! A {
  if k == 1 { raise A(); }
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
fn g(k: int) -> int ! A {
  let r = sw(k);
  let w = try r;
  let n = (try r).get();
  let u = uw(k);
  let v = try move u;
  let s = us(k);
  return w.get() + n + v.get() + (try move s).len();
}
fn main() -> int {
  for k in 0..3 {
    match g(k) { v: int { io::println(v); } ! a: A { io::println("A"); } }
  }
  return 0;
}
)pkn",
                "TryOfAPlace"),
            "2\nA\n8\n");
}

TEST(ErrorResultCodeGen, ATupleLiteralConvertsItsElements) {
  // Into a tuple of results: a value as the success, a result widened, an
  // error into a set value, `None` into a `T? ! E`, a nested literal.
  EXPECT_EQ(run(R"pkn(errors AB = A | B;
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
    ! a: A { return "a"; }
  }
}
fn two(k: int) -> (Str ! A | B, Str) { return (src(k), "s" + Str(k)); }
fn main() -> int {
  for k in 0..2 {
    let t: (Str ! A | B, int) = (src(k), k);
    let x: (AB, Str) = (B(), "set");
    let o: (int? ! A, (Str ! A | B, int)) = (None, ("in", 1));
    let q = two(k);
    a, b = move t;
    io::println(show(move a));
    g, h = move x;
    match g { aa: A { } bb: B { io::println(bb.message()); } }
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
    v: P? { match v { p: P { io::println(p.t); } None { io::println("none"); } } }
    ! a: A { io::println("A"); }
  }
}
fn showq(r: (P ! A)?) {
  match r {
    v: P ! A { match v { p: P { io::println(p.t); } ! a: A { io::println("A"); } } }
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
    v: (int, Str)? { match v { u: (int, Str) { io::println(u.1); } None { } } }
    ! a: A { }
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
  match r { v: int { io::println("returned " + Str(v)); } ! e: Bad { io::println("raised " + e.message()); } }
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
errors BC = SB | SC;
fn param(x: SB) -> ! SB { raise x; }
fn local() -> int ! SB { let x = SB("local"); raise x; }
fn setValue() -> int ! A | SB | SC { let x: BC = SB("set"); raise x; }
fn setParam(x: BC) -> D ! A | BC { raise x; }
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
  match r { d: D { io::println("ok " + d.s); } e: _ { io::println("caught " + e.message()); } }
}
fn main() -> int {
  match param(SB("param")) { void { } ! e: SB { io::println("caught " + e.tag); } }
  match local() { v: int { } ! e: SB { io::println("caught " + e.tag); } }
  match setValue() { v: int { } e: _ { io::println("caught " + e.message()); } }
  show(setParam(SC("set param")));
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
    o: (bool ! Cc)? { match o { None { io::println("none"); } x: bool ! Cc { match x { v: bool { io::println(v); } _ { io::println("C"); } } } } }
    _ { io::println("A"); }
  }
}
fn showT(r: ((int, Str) ! Cc)? ! A) {
  match r {
    o: ((int, Str) ! Cc)? { match o { None { io::println("none"); } x: (int, Str) ! Cc { match x { t: (int, Str) { io::println(Str(t.0) + " " + t.1); } _ { io::println("C"); } } } } }
    _ { io::println("A"); }
  }
}
fn showS(r: (Str ! Cc | D)? ! A) {
  match r {
    o: (Str ! Cc | D)? { match o { None { io::println("none"); } x: Str ! Cc | D { match x { s: Str { io::println(s); } e: _ { io::println(e.message()); } } } } }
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
  match h.r { o: (bool ! Cc)? { io::println("field set"); } _ { } }
  match h.t { o: ((int, Str) ! Cc)? { match o { None { } x: (int, Str) ! Cc { match x { u: (int, Str) { io::println(u.1); } _ { } } } } } _ { } }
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
  match move z { o: (bool ! Cc)? { match o { None { } r: bool ! Cc { match r { v: bool { io::println(v); } _ { } } } } } _ { } }
  h = H(fa(), None);
  h.r = 7;
  h.o = True;
  match h.r { v: int { io::println(v); } _ { } }
  k: mutable = K("a");
  k.r = "b" + Str(1);
  match k.r { s: Str { io::println(s); } _ { } }
  arr = [fa(), fa()];
  arr[1] = 9;
  match arr[1] { v: int { io::println(v); } _ { } }
  s: Str ! A = "q";
  s = "w" + Str(2);
  match s { v: Str { io::println(v); } _ { } }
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
      c: Ce { return self.code == c.code; }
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
      k: K { return self.v == k.v; }
      _ { return False; }
    }
  }
}
impl K { fn __init__(v: int) { self.v = v; } }
struct P { n: int; }
impl P { view fn message() -> Str { return "P" + Str(self.n); } }
impl Raisable for P;
fn pi(n: int) -> int ! P { if n < 0 { raise P(0 - n); } return n; }
errors DC = D | Ce;
fn di(n: int) -> int ! D { if n < 0 { raise D(0 - n); } return n; }
fn ks(n: int) -> K ! Ce { if n < 0 { raise Ce(0 - n); } return K(n); }
fn ss(n: int) -> Str ! DC {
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
fn dc(n: int) -> DC { if n < 0 { return D(0 - n); } return Ce(n); }
struct Holder { r: int ! D; s: Str ! DC; }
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
  x = dc(-1);
  y = dc(-1);
  io::println(b(x == y) + b(dc(3) == dc(3)) + b(dc(3) != dc(-3)) + b(x == dc(4)));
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
  match k1 { k: K { io::println(Str(k.v)); } ! e: Ce { } }
  match s1 { t: Str { io::println(t); } e: _ { } }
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
            "drop D3\n"
            "TTTF\n"
            "drop D2\n"
            "TTF\n"
            "TF\n"
            "1\n"
            "TFT2\n"
            "TFT\n"
            "TT\n"
            "5\n"
            "s1\n"
            "drop D1\n"
            "drop D1\n");
}

TEST(ErrorResultCodeGen, AComparisonBorrowsItsOperands) {
  // Results whose forms differ compare (`mutable`, `shared`, plain), in a
  // generic instance, through `view` and `inout` parameters, a `let` and a
  // lambda; a move-only result compared is used afterwards.
  EXPECT_EQ(run(R"pkn(class Ce {
  code: int;
  view fn equals(other: Obj) -> bool {
    match other {
      c: Ce { return self.code == c.code; }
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
      k: K { return self.v == k.v; }
      _ { return False; }
    }
  }
}
impl K { fn __init__(v: int) { self.v = v; } }
fn ks(n: int) -> K ! Ce { if n < 0 { raise Ce(0 - n); } return K(n); }
fn same<T>(a: view T, b: view T) -> bool { return a == b; }
fn eqv(a: view (K ! Ce), b: view (K ! Ce)) -> bool { return a == b; }
fn eqi(a: inout (K ! Ce), b: K ! Ce) -> bool { return a != b; }
fn tf(x: bool) -> Str { if x { return "T"; } return "F"; }
fn main() -> int {
  // Forms that differ compare: a 'mutable', a 'shared' and a plain result.
  m: mutable K ! Ce = K(1);
  k = ks(1);
  sh: shared K ! Ce = K(1);
  let l = ks(-1);
  io::println(tf(m == k) + tf(sh == k) + tf(m == sh) + tf(m != ks(2)) + tf(sh == l));
  // In a generic instance, through 'view' and 'inout' parameters, a 'let'
  // and a lambda.
  io::println(tf(same(m, k)) + tf(same(k, l)) + tf(eqv(k, ks(1))) + tf(eqv(l, k)) +
              tf(eqi(m, ks(2))) + tf(eqi(m, ks(1))) + tf(l == ks(-1)) + tf(l == ks(-2)));
  f = fn(a: view (K ! Ce)) => a == ks(1);
  io::println(tf(f(k)) + tf(f(l)));
  // Each operand is still there afterwards.
  match k { x: K { io::println(Str(x.v)); } ! e: Ce { } }
  match move l { x: K { } ! e: Ce { io::println(e.message()); } }
  match m { x: K { io::println(Str(x.v)); } ! e: Ce { } }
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
  // with its binding, `inout` ones written back as their own case.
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
    v: N { io::println("value " + v.message()); }
    ! e: N { io::println("error " + e.message()); }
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
    inner: N ! N { show(inner); }
    ! e: N { io::println("outer " + e.message()); }
  }
}
fn stored(r: err::Status ! err::Status) {
  match r {
    s: err::Status { io::println("stored " + s.message()); }
    ! e: err::Status {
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
  r: mutable N ! N = N(5);
  match r {
    v: inout N { v = N(v.n + 1); }
    ! e: inout N { e = N(e.n + 100); }
  }
  show(r);
  q: mutable N ! N = N(0);
  match make(1) {
    v: N { q = move v; }
    e: _ { match move e { ! n: N { q = N(n.n); } _ { } } }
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
  r: mutable N ! N = fail();
  match r {
    v: inout N { v = N(v.n + 1); }
    ! e: inout N { e = N(e.n + 100); }
  }
  match r {
    v: N { io::println("value " + v.message()); }
    ! e: N { io::println("error " + e.message()); }
  }
  return 0;
}
)pkn",
                "inout error arm"),
            "error N101\n");
}

TEST(ErrorResultCodeGen, AMarkedArmTestsTheClassOfAnErrorThatIsTheValuesType) {
  // On a `Sub ! Base`, `v: Sub` takes the value and `! s: Sub` a raised
  // `Sub`, which went in as a `Base`; on an `AB ! A | B`, `! e: AB` takes
  // either error.
  EXPECT_EQ(run(R"pkn(errors AB = A | B;
fn mk(k: int) -> Sub ! Base {
  if k == 0 { return Sub(); }
  if k == 1 { raise Sub(); }
  raise Base();
}
fn pick(k: int) -> AB ! A | B {
  if k == 0 { raise A(); }
  raise B();
}
fn main() -> int {
  for k in 0..3 {
    match mk(k) {
      v: Sub { io::println("value"); }
      ! s: Sub { io::println("error Sub"); }
      ! b: Base { io::println("error " + b.message()); }
    }
  }
  for k in 0..2 {
    match pick(k) {
      v: AB { io::println("value " + v.message()); }
      ! e: AB { io::println("error " + e.message()); }
    }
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
    ! b: B { return "inner " + b.message(); }
  }
}
fn side<T>(r: T ! A) -> Str {
  match r {
    v: T { return "value"; }
    ! a: A { return "error"; }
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
          ! b: B { io::println("narrowed " + b.message()); }
        }
      }
    }
    o: (int ! B)? = None;
    if k < 2 { o = ib(k); }
    match o {
      r: int ! B { io::println("optional " + inner(r)); }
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
    v: T { return "value"; }
    ! e: N { return "error " + e.message(); }
  }
}
fn rest<T>(r: T ! N) -> Str {
  match r {
    ! e: N { return "error " + e.message(); }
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
      ! e: N { return "error"; }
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

TEST(ErrorResultCodeGen, AnInstanceReadsTheTypesItsTemplateWrites) {
  // A subject no type argument reaches is the same in the template, which
  // has `N ! N` too: its unmarked `N` arm takes the value in every
  // instance, `T = N` included, as it does outside a template.  An element
  // written with `T` is the error.
  EXPECT_EQ(run(R"pkn(import ::error as err;
import ::memory as mem;
class N { n: int; }
impl N {
  fn __init__(n: int) { self.n = n; }
  view fn message() -> Str { return "N" + Str(self.n); }
}
impl Raisable for N;
fn make(fail: bool) -> N ! N {
  if fail { raise N(2); }
  return N(1);
}
class Holder<T> {
  r: N ! N;
  t: T;
  view fn get(fail: bool) -> N ! N { return make(fail); }
}
fn kept<T>(x: T) -> Str {
  b = mem::Buffer<err::Status>();
  match b.push(err::Status(err::Code::NotFound, "kept")) { _ { } }
  match b.copy(0) {
    s: err::Status { return "value " + s.message(); }
    e: _ { return "rest " + e.message(); }
  }
}
fn plain() -> Str {
  b = mem::Buffer<err::Status>();
  match b.push(err::Status(err::Code::NotFound, "kept")) { _ { } }
  match b.copy(0) {
    s: err::Status { return "value " + s.message(); }
    e: _ { return "rest " + e.message(); }
  }
}
fn held<T>(h: view Holder<T>, fail: bool) -> Str {
  match h.get(fail) {
    v: N { return "value " + v.message(); }
    e: _ { return "rest " + e.message(); }
  }
}
fn field<T>(h: view Holder<T>) -> Str {
  match h.r {
    v: N { return "value " + v.message(); }
    e: _ { return "rest " + e.message(); }
  }
}
fn first<T>(p: view (N ! N, T)) -> Str {
  match p.0 {
    v: N { return "value " + v.message(); }
    e: _ { return "rest " + e.message(); }
  }
}
fn written<T>(p: view (T ! N, int)) -> Str {
  match p.0 {
    v: T { return "value"; }
    ! e: N { return "error " + e.message(); }
  }
}
fn main() -> int {
  io::println(plain() + ", " + kept(1) + ", " + kept(N(5)));
  h = Holder(make(False), 1);
  g = Holder(make(True), N(5));
  io::println(held(h, False) + ", " + held(g, True) + ", " + field(h) + ", " +
              field(g));
  io::println(first((make(False), 1)) + ", " + first((make(True), 2)));
  q: (N ! N, int) = (make(True), 1);
  io::println(written(q));
  return 0;
}
)pkn",
                "instance types"),
            "value kept, value kept, value kept\n"
            "value N1, rest N2, value N1, rest N2\n"
            "value N1, rest N2\nerror N2\n");
}

TEST(ErrorResultCodeGen, AnInstancesSubclassArmKeepsItsTemplatesSide) {
  // At `T = Sub`, on a `Sub ! Base`, an unmarked `Sub` arm takes the side
  // its template gives it: the exact test of a raised `Sub` where the
  // template writes `r: T ! Base`, the value where it writes `Sub ! Base`,
  // and the same as at `T = int` where an arm `v: T` takes the value.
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
    ! s: Sub { return "error Sub"; }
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
      ! s: Sub { return "error Sub"; }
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

TEST(ErrorResultCodeGen, AnInstanceReadsEverySubjectItsTemplateWrites) {
  // At `T = int` and at `T = Sub`, an unmarked `Sub` arm takes the same
  // side: the value of a subject whose type no type argument reaches (an
  // `e: _` binding, a function value's call, a call through a bound, a
  // tuple literal's element), and the exact test of a raised `Sub` where
  // the template writes the value with `T` (a bound's `Self`, a function
  // value, a nested result's binding).
  EXPECT_EQ(run(R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  if k == 1 { raise Sub(); }
  raise Base();
}
fn sb(k: int) -> Sub ! Base { return mk(Sub(), k); }
fn sb3(k: int) -> Sub ! Base | B { return sb(k); }
trait Mk {
  view fn mk(k: int) -> Sub ! Base;
  view fn again(k: int) -> Self ! Base;
}
class M is Mk;
impl M {
  view fn mk(k: int) -> Sub ! Base { return sb(k); }
  view fn again(k: int) -> M ! Base { return mk(M(), k); }
}
impl Mk for Sub;
impl Sub {
  view fn mk(k: int) -> Sub ! Base { return sb(k); }
  view fn again(k: int) -> Sub ! Base { return sb(k); }
}
fn fixed<T is Mk>(t: T, k: int) -> Str {
  out = "";
  match sb3(k) {
    ! b: B { out = "B"; }
    e: _ {
      match e {
        s: Sub { out = "value"; }
        ! x: Base { out = "error " + x.message(); }
      }
    }
  }
  f = sb;
  match f(k) {
    s: Sub { out = out + " value"; }
    ! x: Base { out = out + " error"; }
  }
  match t.mk(k) {
    s: Sub { out = out + " value"; }
    ! x: Base { out = out + " error"; }
  }
  p = (sb(k), 1);
  match p.0 {
    s: Sub { return out + " value"; }
    ! x: Base { return out + " error"; }
  }
}
fn written<T is Mk>(t: T, f: (int) -> T ! Base, k: int) -> Str {
  out = "";
  match t.again(k) {
    ! s: Sub { out = "Sub"; }
    _ { out = "rest"; }
  }
  match f(k) {
    ! s: Sub { out = out + " Sub"; }
    _ { out = out + " rest"; }
  }
  match wrap(mk(move t, k)) {
    v: T ! Base {
      match v {
        ! s: Sub { return out + " Sub"; }
        _ { return out + " rest"; }
      }
    }
    ! b: B { return out + " B"; }
  }
}
fn wrap<T>(r: T ! Base) -> (T ! Base) ! B { return move r; }
fn mm(k: int) -> M ! Base { return mk(M(), k); }
fn main() -> int {
  for k in 0..3 {
    io::println(fixed(M(), k) + " / " + fixed(Sub(), k) + "; " +
                written(M(), mm, k) + " / " + written(Sub(), sb, k));
  }
  return 0;
}
)pkn",
                "instance subjects"),
            "value value value value / value value value value; "
            "rest rest rest / rest rest rest\n"
            "error Base error error error / error Base error error error; "
            "Sub Sub Sub / Sub Sub Sub\n"
            "error Base error error error / error Base error error error; "
            "rest rest rest / rest rest rest\n");
  // A receiver written with the bounded argument's class (a parameter, an
  // annotated local, a field of `self`) calls that class's own method, so
  // an unmarked `Sub` arm on it takes the value at `T = Sub` as at `T = M`;
  // so does a template's call whose arguments are as written, and a
  // lambda whose result is inferred.  A raised `Sub` goes to `_` in both.
  EXPECT_EQ(run(R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  if k == 1 { raise Sub(); }
  raise Base();
}
fn sb(k: int) -> Sub ! Base { return mk(Sub(), k); }
trait Again { view fn again(k: int) -> Self ! Base; }
class M is Again;
impl M { view fn again(k: int) -> M ! Base { return mk(M(), k); } }
impl Again for Sub;
impl Sub { view fn again(k: int) -> Sub ! Base { return sb(k); } }
class Hold<T is Again> {
  t: T;
  s: Sub;
  view fn side(k: int) -> Str {
    match self.s.again(k) {
      x: Sub { return "Sub"; }
      _ { return "rest"; }
    }
  }
}
impl Hold<T> { fn __init__(t: T) { self.t = move t; self.s = Sub(); } }
fn concrete<T is Again>(t: T, s: Sub, k: int) -> Str {
  out = "";
  match s.again(k) {
    x: Sub { out = "Sub"; }
    _ { out = "rest"; }
  }
  a: Sub = Sub();
  match a.again(k) {
    x: Sub { out = out + " Sub"; }
    _ { out = out + " rest"; }
  }
  match mk(Sub(), k) {
    x: Sub { out = out + " Sub"; }
    _ { out = out + " rest"; }
  }
  f = fn(j: int) => sb(j);
  match f(k) {
    x: Sub { out = out + " Sub"; }
    _ { out = out + " rest"; }
  }
  return out + " " + Hold(move t).side(k);
}
fn main() -> int {
  for k in 0..3 {
    io::println(concrete(M(), Sub(), k) + " / " + concrete(Sub(), Sub(), k));
  }
  return 0;
}
)pkn",
                "concrete receivers"),
            "Sub Sub Sub Sub Sub / Sub Sub Sub Sub Sub\n"
            "rest rest rest rest rest / rest rest rest rest rest\n"
            "rest rest rest rest rest / rest rest rest rest rest\n");
  // A call goes through the bound only on a receiver the template writes
  // as the bounded parameter.  An element written `Sub` of a parameter
  // written with `T` (`p.0`, `q.0.0`), a template's call with written type
  // arguments and `self` of a class that is no template call their own
  // method at `T = Sub` as at `T = M`: the arm takes the value.  An element
  // written `T`, a template's result made from a `T` and an inferred local
  // of one go through the bound in both: the arm takes a raised `Sub`.
  EXPECT_EQ(run(R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  if k == 1 { raise Sub(); }
  raise Base();
}
fn sb(k: int) -> Sub ! Base { return mk(Sub(), k); }
fn id<U>(u: U) -> U { return u; }
trait Again { view fn again(k: int) -> Self ! Base; }
class M is Again;
impl M { view fn again(k: int) -> M ! Base { return mk(M(), k); } }
impl Again for Sub;
impl Sub { view fn again(k: int) -> Sub ! Base { return sb(k); } }
class Own extn Base is Again {
  view fn again(k: int) -> Own ! Base { return mk(Own(), k); }
}
impl Own {
  view fn side<T is Again>(t: T, k: int) -> Str {
    match self.again(k) {
      x: Own { return "Own"; }
      _ { return "rest"; }
    }
  }
}
class Hold<T is Again> {
  t: T;
  view fn side(k: int) -> Str {
    match self.t.again(k) {
      ! x: Sub { return "Sub"; }
      _ { return "rest"; }
    }
  }
}
impl Hold<T> { fn __init__(t: T) { self.t = move t; } }
fn fixed<T is Again>(p: (Sub, T), q: ((Sub, int), T), k: int) -> Str {
  out = "";
  match p.0.again(k) {
    x: Sub { out = "Sub"; }
    _ { out = "rest"; }
  }
  match q.0.0.again(k) {
    x: Sub { out = out + " Sub"; }
    _ { out = out + " rest"; }
  }
  match id<Sub>(Sub()).again(k) {
    x: Sub { return out + " Sub"; }
    _ { return out + " rest"; }
  }
}
fn param<T is Again>(p: (Sub, T), t: T, w: T, k: int) -> Str {
  out = "";
  match p.1.again(k) {
    ! x: Sub { out = "Sub"; }
    _ { out = "rest"; }
  }
  match id(move t).again(k) {
    ! x: Sub { out = out + " Sub"; }
    _ { out = out + " rest"; }
  }
  v = move w;
  match v.again(k) {
    ! x: Sub { return out + " Sub"; }
    _ { return out + " rest"; }
  }
}
fn main() -> int {
  for k in 0..3 {
    io::println(fixed((Sub(), M()), ((Sub(), 1), M()), k) + " " +
                Own().side(M(), k) + " / " +
                fixed((Sub(), Sub()), ((Sub(), 1), Sub()), k) + " " +
                Own().side(Own(), k));
    io::println(param((Sub(), M()), M(), M(), k) + " " + Hold(M()).side(k) +
                " / " + param((Sub(), Sub()), Sub(), Sub(), k) + " " +
                Hold(Sub()).side(k));
  }
  return 0;
}
)pkn",
                "receivers through a bound"),
            "Sub Sub Sub Own / Sub Sub Sub Own\n"
            "rest rest rest rest / rest rest rest rest\n"
            "rest rest rest rest / rest rest rest rest\n"
            "Sub Sub Sub Sub / Sub Sub Sub Sub\n"
            "rest rest rest rest / rest rest rest rest\n"
            "rest rest rest rest / rest rest rest rest\n");
  // So does a value that holds one or is one of two: an arm's binding
  // written `T`, an element written `T` of a tuple literal's local, a
  // conditional of two, a destructured element.  The local's element
  // written `Sub` calls its own method: the arm takes the value.
  EXPECT_EQ(run(R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  if k == 1 { raise Sub(); }
  raise Base();
}
fn sb(k: int) -> Sub ! Base { return mk(Sub(), k); }
trait Again { view fn again(k: int) -> Self ! Base; }
class M is Again;
impl M { view fn again(k: int) -> M ! Base { return mk(M(), k); } }
impl Again for Sub;
impl Sub { view fn again(k: int) -> Sub ! Base { return sb(k); } }
fn held<T is Again>(o: T?, t: T, u: T, w: T, k: int) -> Str {
  out = "";
  match o {
    v: T {
      match v.again(k) {
        ! x: Sub { out = "Sub"; }
        _ { out = "rest"; }
      }
    }
    None { out = "None"; }
  }
  p = (Sub(), move t);
  match p.1.again(k) {
    ! x: Sub { out = out + " Sub"; }
    _ { out = out + " rest"; }
  }
  match p.0.again(k) {
    x: Sub { out = out + " Sub"; }
    _ { out = out + " rest"; }
  }
  match (if k >= 0 then move u else move w).again(k) {
    ! x: Sub { return out + " Sub"; }
    _ { return out + " rest"; }
  }
}
fn split<T is Again>(q: (Sub, T), k: int) -> Str {
  a, b = move q;
  match b.again(k) {
    ! x: Sub { return "Sub"; }
    _ { return "rest"; }
  }
}
fn main() -> int {
  for k in 0..3 {
    io::println(held(M(), M(), M(), M(), k) + " " + split((Sub(), M()), k) +
                " / " + held(Sub(), Sub(), Sub(), Sub(), k) + " " +
                split((Sub(), Sub()), k));
  }
  return 0;
}
)pkn",
                "values that hold a parameter's"),
            "rest rest Sub rest rest / rest rest Sub rest rest\n"
            "Sub Sub rest Sub Sub / Sub Sub rest Sub Sub\n"
            "rest rest rest rest rest / rest rest rest rest rest\n");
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
    e: _ { io::println("error " + e.message()); }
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
