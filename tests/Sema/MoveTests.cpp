// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: `move` (docs/design/concurrency.md, "Copies and `move`" and
// "Use after move"; the prototype's move analysis in
// src/Sema/SemaConcurrency.cpp, checkMove / checkPartialMove /
// checkNotMoved / joinMoves / checkLoopIteration).  A forward "maybe
// moved" set runs over each body: `move x` ends x, a branch that moves on
// one path leaves x "may have been moved", a loop checks every iteration's
// end, an assignment revives, and `move x.f` moves a unique field out of an
// owned variable and ends it.  The programs are samples/concurrency/
// 08_moves.pkn and errors/err_moves.pkn taken apart.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

/// Expect @p r to have failed with each of @p diags (`line:col: error: ...`).
void expectErrors(const SemaResult &r,
                  std::initializer_list<const char *> diags) {
  EXPECT_FALSE(r.Ok);
  for (const char *diag : diags)
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
}

} // namespace

// `move x` ends x: every later use is an error naming the move, at the use
// (a read, a field write and an `edit` argument of a variable, a
// `view` of it, a second move, a read after `y = move x`).  A `let` local
// and a by-value parameter move like a plain variable; `return move j` and
// a move into a call's argument are fine.
TEST(Move, UseAfterMove) {
  auto r = semaCheck(R"(class Job {
  name: Str;
}
fn keep(j: Job) -> int { return j.name.len(); }
fn grab(j: edit Job) -> int { j = Job("g"); return 0; }
fn pass(j: Job) -> Job { return move j; }
fn param(j: Job) -> int { n = keep(move j); return n + keep(j); }
fn main() -> int {
  let a = Job("a");
  n = keep(move a);
  n = n + a.name.len();
  b = Job("b");
  keep(move b);
  b.name = "x";
  c = Job("c");
  keep(move c);
  grab(c);
  d = Job("d");
  keep(move d);
  v: view Job = d;
  e = Job("e");
  keep(move e);
  keep(move e);
  f = Job("f");
  g = move f;
  n = n + keep(f) + keep(move g);
  h = Job("h");
  n = n + keep(pass(move h)) + param(Job("p"));
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  expectErrors(
      r, {":7:61: error: 'j' was moved at 7:36; it cannot be used after the "
          "move",
          ":11:11: error: 'a' was moved at 10:12; it cannot be used after the "
          "move",
          ":14:3: error: 'b' was moved at 13:8; it cannot be used after the "
          "move",
          ":17:8: error: 'c' was moved at 16:8; it cannot be used after the "
          "move",
          ":20:17: error: 'd' was moved at 19:8; it cannot be used after the "
          "move",
          ":23:13: error: 'e' was moved at 22:8; it cannot be used after the "
          "move",
          ":26:16: error: 'f' was moved at 25:7; it cannot be used after the "
          "move"});
}

// An `if` joins the branches that reach what follows it: a move on one
// path (the then branch, the else branch, an `elif` chain's first branch, a
// nested `if`, which is the one named) leaves the variable "may have been
// moved", with the `if` and the move's location; a move on every path
// leaves it moved, at the first path's move.  A branch that assigns the
// variable again after its move, or ends with a `return`, moves nothing
// past the `if`.
TEST(Move, AMoveOnOnePathOfAnIf) {
  auto r = semaCheck(R"(class Job {
  name: Str;
}
fn keep(j: Job) -> int { return j.name.len(); }
fn main() -> int {
  n = 0;
  a = Job("a");
  if n > 3 { keep(move a); }
  n = n + keep(a);
  b = Job("b");
  if n > 3 { n = 1; } else { keep(move b); }
  n = n + keep(b);
  c = Job("c");
  if n > 3 { keep(move c); } else { keep(move c); }
  n = n + keep(c);
  d = Job("d");
  if n > 3 { if n > 4 { keep(move d); } }
  n = n + keep(d);
  e = Job("e");
  if n > 3 { keep(move e); } elif n > 1 { n = 2; }
  n = n + keep(e);
  f = Job("f");
  if n > 3 { keep(move f); f = Job("ff"); } else { keep(move f); return n; }
  n = n + keep(move f);
  g = Job("g");
  if n > 3 { keep(move g); return n; }
  n = n + keep(move g);
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  expectErrors(
      r, {":9:16: error: 'a' may have been moved (by the 'if' at 8:3, at "
          "8:19); it cannot be used after a move",
          ":12:16: error: 'b' may have been moved (by the 'if' at 11:3, at "
          "11:35); it cannot be used after a move",
          ":15:16: error: 'c' was moved at 14:19; it cannot be used after the "
          "move",
          ":18:16: error: 'd' may have been moved (by the 'if' at 17:14, at "
          "17:30); it cannot be used after a move",
          ":21:16: error: 'e' may have been moved (by the 'if' at 20:3, at "
          "20:19); it cannot be used after a move"});
  for (const char *line : {":24:", ":27:"})
    EXPECT_EQ(r.Diagnostics.find(std::string(".pkn") + line), std::string::npos)
        << line << "\n"
        << r.Diagnostics;
}

// A `match` joins its arms the same way: a move in one arm leaves the
// variable "may have been moved (by the 'match' ...)", a move in every arm
// leaves it moved.  A match no arm of which takes the subject (an optional
// matched without `None`) falls through as it came, one more path.  An arm
// that returns, or assigns the variable again, moves nothing past the
// match.
TEST(Move, AMoveOnOnePathOfAMatch) {
  auto r = semaCheck(R"(class Job {
  name: Str;
}
fn keep(j: Job) -> int { return j.name.len(); }
fn main() -> int {
  n = 0;
  o: Job? = Job("o");
  a = Job("a");
  match n { 3 { keep(move a); } _ { } }
  n = n + keep(a);
  b = Job("b");
  match n { 3 { keep(move b); } _ { keep(move b); } }
  n = n + keep(b);
  c = Job("c");
  match o { x: view Job { keep(move c); } }
  n = n + keep(c);
  d = Job("d");
  match o { x: view Job { keep(move d); return n; } None { } }
  n = n + keep(move d);
  e = Job("e");
  match n { 3 { keep(move e); e = Job("ee"); } _ { } }
  n = n + keep(move e);
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  expectErrors(
      r, {":10:16: error: 'a' may have been moved (by the 'match' at 9:3, at "
          "9:22); it cannot be used after a move",
          ":13:16: error: 'b' was moved at 12:22; it cannot be used after the "
          "move",
          ":16:16: error: 'c' may have been moved (by the 'match' at 15:3, "
          "at 15:32); it cannot be used after a move"});
  for (const char *line : {":19:", ":22:"})
    EXPECT_EQ(r.Diagnostics.find(std::string(".pkn") + line), std::string::npos)
        << line << "\n"
        << r.Diagnostics;
}

// One arm of a conditional runs, so each is checked from the moves after
// the condition, whichever is typed first (the true arm after the false
// one where it takes its type from it), and what follows joins them as
// after an `if` statement (#436): nested, inside `==`, both arms moving.
// A move in the condition ends the variable for both arms, and one both
// arms make is a move after the conditional.
TEST(Move, AMoveOnOneArmOfAConditional) {
  auto r = semaCheck(R"(class Job { n: int; }
enum Pair<A, B> { Left(a: A), Right(b: B) }
fn consume(j: Job) -> int { return j.n; }
fn peek(j: view Job) -> int { return j.n; }
fn left(j: view Job) -> Pair<int, Str> { return Pair::Left(j.n); }
fn leftMove(j: Job) -> Pair<int, Str> { return Pair::Left(j.n); }
fn main() -> int {
  c = True;
  d = False;
  a = Job(1);
  w = if c then consume(move a) else peek(a);
  b = Job(2);
  x = if c then peek(b) else consume(move b);
  e = Job(3);
  y = if c then Pair::Left(peek(e)) else leftMove(move e);
  f = Job(4);
  z = if c then Pair::Left(consume(move f)) else left(f);
  g = Job(5);
  r = (if c then consume(move g) else peek(g)) == 1;
  h = Job(6);
  s = if c then (if d then consume(move h) else peek(h)) else peek(h);
  i = Job(7);
  t = if c then consume(move i) else consume(move i) + 1;
  j = Job(8);
  u = if c then consume(move j) else 0;
  let k1 = peek(j);
  k = Job(9);
  v = if consume(move k) > 0 then peek(k) else 0;
  l = Job(10);
  q = if c then consume(move l) else consume(move l);
  let k2 = peek(l);
  m = Job(11);
  p = if c then Pair::Left(peek(m)) else leftMove(move m);
  let k3 = peek(m);
  return w + x;
})");
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  expectErrors(
      r, {":26:17: error: 'j' may have been moved (by the 'if' at 25:7, at "
          "25:25); it cannot be used after a move",
          ":28:40: error: 'k' was moved at 28:18; it cannot be used after the "
          "move",
          ":31:17: error: 'l' was moved at 30:25; it cannot be used after the "
          "move",
          ":34:17: error: 'm' may have been moved (by the 'if' at 33:7, at "
          "33:51); it cannot be used after a move"});
}

// A loop checks every iteration's end, the body's end and each `continue`:
// a variable of the enclosing function that the body moves is assigned
// again before it, or the move is an error naming the loop (and the
// `continue`).  A `while` condition reads the variable before the body
// moves it.  Assigning again on every path is fine, a `continue` before
// the move too.  Nested loops each check their own iteration, so a move in
// the inner one is reported for both.  The body's own variables are
// declared anew each iteration: a move of one is fine, and a later use in
// the same iteration is a plain use after move.
TEST(Move, ALoopChecksEveryIterationsEnd) {
  auto r = semaCheck(R"(class Job {
  name: Str;
}
fn keep(j: Job) -> int { return j.name.len(); }
fn main() -> int {
  n = 0;
  let a = Job("a");
  for i in 0..2 { n = n + keep(move a); }
  b = Job("b");
  for i in 0..3 { n = n + keep(move b); b = Job("bb"); }
  n = n + keep(move b);
  c = Job("c");
  while c.name.len() > 0 { keep(move c); }
  d = Job("d");
  while n < 100 {
    if n > 0 { keep(move d); continue; }
    d = Job("dd");
    break;
  }
  e = Job("e");
  for i in 0..3 {
    if i == 0 { continue; }
    keep(move e);
    e = Job("ee");
  }
  n = n + keep(move e);
  f = Job("f");
  for i in 0..3 {
    keep(move f);
    if i == 1 { f = Job("f1"); continue; }
    f = Job("f2");
  }
  n = n + keep(move f);
  g = Job("g");
  for i in 0..2 { for k in 0..2 { keep(move g); } }
  for i in 0..2 { h = Job("h"); n = n + keep(move h); }
  for i in 0..2 { let k = Job("k"); n = n + keep(move k); n = n + keep(k); }
  m = Job("m");
  while n < 100 { n = n + 1; while n < 50 { keep(move m); m = Job("mm"); } }
  n = n + keep(move m);
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 6u) << r.Diagnostics;
  expectErrors(
      r, {":8:32: error: 'a' is moved in the loop at 8:3 and not assigned "
          "again before the next iteration",
          ":13:33: error: 'c' is moved in the loop at 13:3 and not assigned "
          "again before the next iteration",
          ":16:21: error: 'd' is moved in the loop at 15:3 and not assigned "
          "again before the next iteration (the 'continue' at 16:30)",
          ":35:40: error: 'g' is moved in the loop at 35:19 and not assigned "
          "again before the next iteration",
          ":35:40: error: 'g' is moved in the loop at 35:3 and not assigned "
          "again before the next iteration",
          ":37:72: error: 'k' was moved at 37:50; it cannot be used after the "
          "move"});
  for (const char *line :
       {":10:", ":11:", ":23:", ":26:", ":29:", ":33:", ":36:", ":39:", ":40:"})
    EXPECT_EQ(r.Diagnostics.find(std::string(".pkn") + line), std::string::npos)
        << line << "\n"
        << r.Diagnostics;
}

// What follows a loop joins no iteration at all, the last one's end and
// each `break`: a `break` after a move leaves the variable "may have been
// moved (by the 'loop' ...)", until an assignment revives it.  A `return`
// after a move leaves the loop with nothing to join, and a `break` ends its
// iteration without the iteration's check (a `continue` beside it still
// gets one).
TEST(Move, AfterALoop) {
  auto r = semaCheck(R"(class Job {
  name: Str;
}
fn keep(j: Job) -> int { return j.name.len(); }
fn main() -> int {
  n = 0;
  a = Job("a");
  while True {
    keep(move a);
    break;
  }
  n = n + keep(a);
  a = Job("aa");
  n = n + keep(move a);
  b = Job("b");
  while n < 100 {
    if n > 50 { keep(move b); break; }
    n = n + 1;
  }
  n = n + keep(b);
  c = Job("c");
  for i in 0..3 {
    if i == 1 { keep(move c); return n; }
  }
  n = n + keep(move c);
  d = Job("d");
  for i in 0..3 {
    if i == 1 { keep(move d); break; }
    if i == 2 { keep(move d); continue; }
  }
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  expectErrors(
      r, {":12:16: error: 'a' may have been moved (by the loop at 8:3, at "
          "9:10); it cannot be used after a move",
          ":20:16: error: 'b' may have been moved (by the loop at 16:3, at "
          "17:22); it cannot be used after a move",
          ":29:22: error: 'd' is moved in the loop at 27:3 and not assigned "
          "again before the next iteration (the 'continue' at 29:31)"});
  for (const char *line : {":14:", ":25:", ":28:"})
    EXPECT_EQ(r.Diagnostics.find(std::string(".pkn") + line), std::string::npos)
        << line << "\n"
        << r.Diagnostics;
}

// An assignment revives a moved variable, after the move or inside the
// branch that moved it.  A `let` local moves but cannot be assigned again,
// so it stays moved.
TEST(Move, AnAssignmentRevives) {
  auto r = semaCheck(R"(class Job {
  name: Str;
}
fn keep(j: Job) -> int { return j.name.len(); }
fn main() -> int {
  a = Job("a");
  n = keep(move a);
  a = Job("aa");
  n = n + keep(move a);
  b = Job("b");
  if n > 3 { keep(move b); b = Job("bb"); }
  n = n + keep(move b);
  let c = Job("c");
  n = n + keep(move c);
  c = Job("cc");
  n = n + keep(c);
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  expectErrors(
      r, {":15:3: error: 'c' is declared with 'let' and cannot be reassigned",
          ":16:16: error: 'c' was moved at 14:16; it cannot be used after the "
          "move"});
  for (const char *line : {":9:", ":12:"})
    EXPECT_EQ(r.Diagnostics.find(std::string(".pkn") + line), std::string::npos)
        << line << "\n"
        << r.Diagnostics;
}

// `move` takes an owned variable: not `self`, a `view` or `edit`
// parameter, a `weak` variable, a variable a function captures by copy (a
// `shared` one: a unique one cannot be captured at all), a variable a `view`
// local reads (a move is a write), an array element or a tuple's member.  A
// `for` variable (an integer) is read as it is, a temporary (a constructor,
// a call) is owned already and `move` before it does nothing, and a lambda's
// own local moves like any other.
TEST(Move, WhatMoveRefuses) {
  auto r = semaCheck(R"(class Job {
  name: Str;
  fn me() -> int { return keep(move self); }
}
fn keep(j: Job) -> int { return j.name.len(); }
fn keepN(n: int) -> int { return n; }
fn viewed(j: view Job) -> int { return keep(move j); }
fn lent(j: edit Job) -> int { return keep(move j); }
fn main() -> int {
  n = 0;
  a: shared view = Job("a");
  w: weak view Job? = a;
  n = n + keep(move w);
  f = fn() -> int { n2 = a.name.len(); return n2 + keep(move a); };
  n = n + f();
  b = Job("b");
  v: view Job = b;
  n = n + keep(move b);
  n = n + v.name.len();
  xs = [Job("x")];
  n = n + keep(move xs[0]);
  t = (Job("t"), 1);
  n = n + keep(move t.0);
  for i in 0..2 { n = n + keepN(move i); }
  n = n + keep(move Job("t")) + keep(move keep2());
  g = fn() -> int { let own = Job("own"); return keep(move own); };
  return n + g();
}
fn keep2() -> Job { return Job("k"); })");
  EXPECT_EQ(r.ErrorCount, 8u) << r.Diagnostics;
  expectErrors(
      r, {":3:32: error: cannot move 'self': a method borrows its receiver",
          ":7:45: error: cannot move 'j': it is a 'view' borrow, and what it "
          "names stays with its owner",
          ":8:43: error: cannot move 'j': it is an 'edit' borrow, and what it "
          "names stays with its owner",
          ":13:16: error: cannot move 'w': a 'weak' variable holds no strong "
          "reference",
          ":14:57: error: cannot move 'a': the function captures it by copy",
          ":18:16: error: 'b' is viewed by 'view' local 'v' until 'v' is last "
          "used; it cannot be moved",
          ":21:16: error: cannot move 'xs[0]': an element leaves by "
          "'mem::replace' (or 'mem::take', where it is optional)",
          // (A tuple's element is no place to exchange.)
          ":23:16: error: cannot move 't.0': an element leaves its tuple only "
          "with the others; destructure it ('a, b = move t;')"});
  for (const char *line : {":24:", ":25:", ":26:"})
    EXPECT_EQ(r.Diagnostics.find(std::string(".pkn") + line), std::string::npos)
        << line << "\n"
        << r.Diagnostics;
}

// A move is a write for exclusivity: in one call it cannot share storage
// with what the call borrows, a `view` argument before it (the variable, or
// a field of it), the receiver of a method (a `view fn`'s too; the receiver
// of a plain method is a writable variable, as the call needs), or an `edit`
// argument, which the prototype's message counts the move as.  A move
// before a `view` of the same variable is a use after the move.  Another
// variable beside it is fine.
TEST(Move, AMoveBesideABorrowInOneCall) {
  auto r = semaCheck(R"(class Job {
  name: Str;
  fn take(j: Job) -> int { return j.name.len(); }
  view fn peek(j: Job) -> int { return j.name.len(); }
}
class Holder {
  job: Job;
}
fn keep(j: Job) -> int { return j.name.len(); }
fn look(j: view Job, k: Job) -> int { return j.name.len() + k.name.len(); }
fn look2(k: Job, j: view Job) -> int { return j.name.len() + k.name.len(); }
fn grab(a: edit Job, b: Job) -> int { a = Job("g"); return b.name.len(); }
fn lookH(h: view Holder, k: Holder) -> int { return 0; }
fn lookJ(j: view Job, k: Holder) -> int { return 0; }
fn main() -> int {
  n = 0;
  let a = Job("a");
  n = n + look(a, move a);
  let b = Holder(Job("b"));
  n = n + lookH(b, move b);
  let c = Holder(Job("c"));
  n = n + lookJ(c.job, move c);
  let d: Job = Job("d");
  n = n + d.take(move d);
  let e = Job("e");
  n = n + e.peek(move e);
  f = Job("f");
  n = n + grab(f, move f);
  let g = Job("g");
  n = n + look2(move g, g);
  h = Job("h");
  i = Job("i");
  n = n + look(h, move i);
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  // The receiver conflicts name the parameter moved into; the prototype
  // leaves a method's parameter name out of them, so only their start is
  // checked.
  expectErrors(
      r, {":18:19: error: 'a' is passed to 'view' parameter 'j'; it cannot "
          "also be moved into parameter 'k'",
          ":20:20: error: 'b' is passed to 'view' parameter 'h'; it cannot "
          "also be moved into parameter 'k'",
          ":22:24: error: 'c' contains 'c.job', passed to 'view' parameter "
          "'j'; it cannot also be moved into parameter 'k'",
          ":24:18: error: 'd' is the receiver of 'take' (not a 'view fn'); it "
          "cannot also be moved into parameter",
          ":26:18: error: 'e' is the receiver of 'view fn peek'; it cannot "
          "also be moved into parameter",
          ":28:19: error: 'f' is passed to 'edit' parameter 'a'; it cannot "
          "also be moved into parameter 'b'",
          ":30:25: error: 'g' was moved at 30:17; it cannot be used after the "
          "move"});
  EXPECT_EQ(r.Diagnostics.find(".pkn:33:"), std::string::npos) << r.Diagnostics;
}

// The left operand of `==` or `!=` runs first, though one that takes its
// type from the right one (a tuple literal, a generic enum's variant or a
// generic function's call without type arguments) is typed after it
// (docs/language/02-basics.md, "Evaluation order").  A move on the left
// ends the variable for the right: with `!=`, in a conditional, before a
// second move (reported at the right's), in an outer comparison typed out
// of order too, and once for an argument a generic call types again (one
// that gives an `atomic` place's handle).  A move on the right comes after
// what the left read.
TEST(Move, EqualityChecksItsOperandsInTheOrderTheyRun) {
  // An imported generic function whose `E` comes from the other operand.
  const std::string result =
      std::string(kResultModule) +
      "fn ok<T, E>(value: T) -> Result<T, E> { return Result::Ok(move value); "
      "}\n";
  auto r = semaCheckBeside({{"result.pkn", result}}, R"(import result as res;
import ::error as err;
class Job {
  n: int;
}
enum Pair<A, B> { Left(a: A), Right(b: B) }
fn consume(j: Job) -> int { return j.n; }
fn peek(j: view Job) -> int { return j.n; }
fn tup(j: view Job) -> (int, int) { return (j.n, 1); }
fn tupMove(j: Job) -> (int, int) { return (j.n, 1); }
fn left(j: view Job) -> Pair<int, Str> { return Pair::Left(j.n); }
fn leftMove(j: Job) -> Pair<int, Str> { return Pair::Left(j.n); }
fn okOf(j: view Job) -> res::Result<int, err::Status> { return res::ok(j.n); }
fn okMove(j: Job) -> res::Result<int, err::Status> { return res::ok(j.n); }
fn yes(b: bool) -> (bool, int) { return (b, 1); }
fn main() -> int {
  a = Job(1);
  x = (consume(move a), 1) == tup(a);
  b = Job(2);
  x = Pair::Left(consume(move b)) != left(b);
  c = Job(3);
  x = res::ok(consume(move c)) == okOf(c);
  d = Job(4);
  x = (if x then (consume(move d), 1) else (0, 1)) == tup(d);
  e = Job(5);
  x = (consume(move e), 1) == tupMove(move e);
  f = Job(6);
  g = Job(7);
  x = ((consume(move f), 1) == tup(g), 2) == yes(peek(f) > 0);
  h = Job(8);
  x = (peek(h), 1) == tupMove(move h);
  i = Job(9);
  x = Pair::Left(i.n) != leftMove(move i);
  j = Job(10);
  x = res::ok(peek(j)) == okMove(move j);
  k = Job(11);
  x = ((peek(k), 1) == tup(k), 2) == yes(consume(move k) > 0);
  l = H(12);
  x = (keep(move l) > 0, 1) == yes(bumpG(l.count, 1) > 0);
  return 0;
}
class H {
  count: atomic int;
}
fn keep(h: H) -> int { return 1; }
fn bumpG<T>(c: atomic int, x: T) -> int { c += 1; return c; }
)");
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  expectErrors(
      r, {":18:35: error: 'a' was moved at 18:16; it cannot be used after the "
          "move",
          ":20:43: error: 'b' was moved at 20:26; it cannot be used after the "
          "move",
          ":22:40: error: 'c' was moved at 22:23; it cannot be used after the "
          "move",
          // One arm moves it (#436).
          ":24:59: error: 'd' may have been moved (by the 'if' at 24:8, at "
          "24:27); it cannot be used after a move",
          ":26:44: error: 'e' was moved at 26:16; it cannot be used after the "
          "move",
          ":29:55: error: 'f' was moved at 29:17; it cannot be used after the "
          "move",
          ":39:42: error: 'l' was moved at 39:13; it cannot be used after the "
          "move"});
}

// The right operand of such a comparison, typed first, is checked as it
// runs, after the left one's moves.  A use there after a move of the left
// is one after that move, though the right moved the variable before it
// too (that move is a use after the left's), for an `await` and in a
// comparison on the right of another one as well; and it is no more than a
// use after a move: the right's type is not checked against it (`tupN(d)`
// takes an `int`) and no copy of it either.
TEST(Move, EqualityChecksItsRightOperandAfterTheLeftOnesMoves) {
  auto r = semaCheck(R"(enum Pair<A, B> { Left(a: A), Right(b: B) }
class Job {
  n: int;
}
async fn fib(n: int) -> int { return n; }
fn consume(j: Job) -> int { return j.n; }
fn peek(j: view Job) -> int { return j.n; }
fn tupN(n: int) -> (int, int) { return (n, 1); }
fn leftN(n: int) -> Pair<int, Str> { return Pair::Left(n); }
fn yes(b: bool) -> (bool, int) { return (b, 1); }
fn main() -> int {
  a = Job(1);
  x = (consume(move a), 1) == tupN(consume(move a) + peek(a));
  b = Job(2);
  x = (peek(b) > 0, 1) == yes(Pair::Left(consume(move b)) == leftN(peek(b)));
  c = Job(3);
  x = (consume(move c) > 0, 1) == yes(Pair::Left(consume(move c)) == leftN(peek(c)));
  d = Job(4);
  x = (consume(move d), 1) == tupN(d);
  let t = fib(5);
  x = (await t, 1) == tupN(await t + await t);
  let u = fib(6);
  x = (await u > 0, 1) == yes(Pair::Left(await u) == leftN(await u));
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 10u) << r.Diagnostics;
  expectErrors(
      r, {":13:49: error: 'a' was moved at 13:16; it cannot be used after the "
          "move",
          ":13:59: error: 'a' was moved at 13:16; it cannot be used after the "
          "move",
          ":15:73: error: 'b' was moved at 15:50; it cannot be used after the "
          "move",
          ":17:63: error: 'c' was moved at 17:16; it cannot be used after the "
          "move",
          ":17:81: error: 'c' was moved at 17:16; it cannot be used after the "
          "move",
          ":19:36: error: 'd' was moved at 19:16; it cannot be used after the "
          "move",
          ":21:28: error: 't' was awaited at 21:8: it is its value now, an "
          "'int', which is read as 't'",
          ":21:38: error: 't' was awaited at 21:8: it is its value now, an "
          "'int', which is read as 't'",
          ":23:42: error: 'u' was awaited at 23:8: it is its value now, an "
          "'int', which is read as 'u'",
          ":23:60: error: 'u' was awaited at 23:8: it is its value now, an "
          "'int', which is read as 'u'"});
}

// `move x.f` moves a unique reference field out of an owned variable (a
// plain or `let` local, a by-value parameter) and ends the variable: a
// class's or a struct's field, through unique links (`e.inner.job`), a
// `Str`, an optional or an object of its own.  The variable revives by an
// assignment, after the move or in the branch that moved.
TEST(Move, PartialMoves) {
  auto r = semaCheck(R"(class Job {
  name: Str;
}
class Inner {
  job: Job;
}
class Holder {
  job: Job;
  tag: Str;
  maybe: Job?;
  inner: Inner;
  n: int;
}
struct Pair {
  left: Job;
  inner: Inner;
  n: int;
}
fn keep(j: Job) -> int { return j.name.len(); }
fn keepS(s: Str) -> int { return s.len(); }
fn keepO(j: Job?) -> int { return 0; }
fn keepI(i: Inner) -> int { return i.job.name.len(); }
fn make() -> Holder { return Holder(Job("j"), "t", Job("m"), Inner(Job("i")), 1); }
fn fromParam(h: Holder) -> int { return keep(move h.job); }
fn main() -> int {
  n = 0;
  let a = make();
  n = n + keep(move a.job);
  b = make();
  n = n + keepS(move b.tag);
  c = make();
  n = n + keepO(move c.maybe);
  d = make();
  n = n + keepI(move d.inner);
  e = make();
  n = n + keep(move e.inner.job);
  let p = Pair(Job("l"), Inner(Job("i")), 1);
  n = n + keep(move p.left);
  q = Pair(Job("l"), Inner(Job("i")), 1);
  n = n + keep(move q.inner.job);
  f = make();
  n = n + keep(move f.job);
  f = make();
  n = n + keep(move f.job);
  g = make();
  if n > 3 { keep(move g.job); g = make(); }
  n = n + g.n;
  return n + fromParam(make());
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
}

// What `move x.f` refuses: the variable is used after it (the field left,
// the holder ended); a `shared`, frozen (`atomic`) or `weak` field
// is not a unique part of the variable (anywhere on the chain), and a field
// of `self`, of a `view` or `edit` parameter, of a captured (`shared`) or
// `weak` variable, or of a temporary is not a field of an owned variable, with
// the `mem::replace` hint where a variable roots it.  A `view` local reading
// the variable blocks the move as it blocks any write.  A value field (an `int`
// of a class or a struct) is not refused: it moves as a copy.
TEST(Move, PartialMovesRefused) {
  auto r = semaCheck(R"(class Job {
  name: Str;
}
class Inner {
  job: Job;
  other: shared view Job;
}
class Holder {
  job: Job;
  other: shared view Job;
  fixed: atomic Job;
  back: weak view Job?;
  n: int;
  inner: Inner;
  fn take() -> int { return keep(move self.job); }
}
struct Pair {
  left: Job;
  n: int;
}
fn keep(j: Job) -> int { return j.name.len(); }
fn keepO(j: Job?) -> int { return 0; }
fn make() -> Holder { return Holder(Job("j"), Job("o"), Job("f"), None, 1, Inner(Job("i"), Job("io"))); }
fn fromView(h: view Holder) -> int { return keep(move h.job); }
fn fromInout(h: edit Holder) -> int { return keep(move h.job); }
fn main() -> int {
  n = 0;
  let a = make();
  n = n + keep(move a.job);
  n = n + a.n;
  b = make();
  n = n + keep(move b.other);
  c = make();
  n = n + keep(move c.fixed);
  d = make();
  n = n + keepO(move d.back);
  e = make();
  n = n + move e.n;
  f = make();
  n = n + keep(move f.inner.other);
  p = Pair(Job("l"), 1);
  n = n + move p.n;
  g = make();
  v: view Holder = g;
  n = n + keep(move g.job);
  n = n + v.n;
  h: shared view = make();
  k = fn() -> int { n2 = h.n; return n2 + keep(move h.job); };
  n = n + k();
  w: weak view Holder? = h;
  n = n + keep(move w.job);
  return n + keep(move make().job);
})");
  EXPECT_EQ(r.ErrorCount, 12u) << r.Diagnostics;
  for (const std::string &diag :
       {std::string(":15:34: error: cannot move 'self.job': 'move' takes a "
                    "variable, or a field of one it owns; write "
                    "'mem::replace(self.job, v)'"),
        // What the root is decides the advice: only an 'edit' borrow is
        // changed through.
        std::string(":24:50: error: cannot move 'h.job': 'h' is a 'view' "
                    "borrow, which changes nothing\n"),
        std::string(":25:51: error: cannot move 'h.job': 'h' is an 'edit' "
                    "borrow, and what it names stays whole; write "
                    "'mem::replace(h.job, v)'"),
        std::string(":30:11: error: 'a' was moved at 29:16; it cannot be used "
                    "after the move"),
        std::string(":32:16: error: cannot move 'b.other': it is 'shared view "
                    "Job', not a unique part of 'b'"),
        std::string(":34:16: error: cannot move 'c.fixed': it is 'atomic"
                    " Job', not a unique part of 'c'"),
        std::string(":36:17: error: cannot move 'd.back': it is a 'weak' "
                    "field, which owns nothing"),
        std::string(":40:16: error: cannot move 'f.inner.other': it is "
                    "'shared view Job', not a unique part of 'f'"),
        std::string(":45:16: error: 'g' is viewed by 'view' local 'v' until "
                    "'v' is last used; it cannot be moved out of"),
        std::string(":48:48: error: cannot move 'h.job': 'h' is not an "
                    "owned variable of this function\n"),
        std::string(":51:16: error: cannot move 'w.job': 'w' is a 'weak' "
                    "reference, which owns nothing\n"),
        std::string(":52:19: error: cannot move 'make().job': 'move' takes a "
                    "variable, or a field of one it owns")})
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
  // The hint names a variable to replace in; a temporary gets none.
  EXPECT_EQ(r.Diagnostics.find("mem::replace(make().job"), std::string::npos)
      << r.Diagnostics;
  // The value fields move as copies.
  for (const char *line : {".pkn:38:", ".pkn:42:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// A variable that shadows another is a variable of its own: its moves and
// awaits are its own, and the one it shadows keeps its state.  A `match`
// arm's binding (of a call's result, so the arm owns it), a `lock` block's
// binding and a block's local named like a
// variable moved or awaited before are live; moving the shadowing one
// leaves the outer one as it was; after the shadow's scope the outer one
// is moved still (both branches of an `if` declaring their own was a
// use after move that passed); and a loop that moves an outer variable and
// then declares its own of that name does not assign the outer one again.
TEST(Move, AShadowingVariableIsAVariableOfItsOwn) {
  auto r = semaCheck(R"(class Job {
  name: Str;
}
class Account {
  balance: int;
}
async fn run(j: Job) -> int { return j.name.len(); }
fn keep(j: Job) -> int { return j.name.len(); }
fn main() -> int {
  let a = run(Job("a"));
  n = await a;
  let opt = fn() -> Job? { return Job("o"); };
  match opt() {
    a: Job { n = n + keep(move a); }
    None { }
  }
  let acct: mutex = Account(1);
  lock acct as a: view { n = n + a.balance; }
  let b = Job("b");
  n = n + keep(move b);
  if n > 0 { let b = Job("bb"); n = n + keep(move b); }
  let c = Job("c");
  match opt() {
    c: Job { n = n + keep(move c); }
    None { }
  }
  n = n + keep(move c);
  let d = Job("d");
  n = n + keep(move d);
  if n > 0 { let d = Job("d1"); n = n + keep(move d); } else { let d = Job("d2"); }
  n = n + keep(d);
  e = Job("e");
  for i in 0..2 {
    match opt() {
      e: Job { n = n + keep(move e); }
      None { }
    }
  }
  n = n + keep(move e);
  f = Job("f");
  for i in 0..2 {
    n = n + keep(move f);
    let f = Job("ff");
    n = n + keep(move f);
  }
  return n;
})");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  expectErrors(
      r, {":31:16: error: 'd' was moved at 29:16; it cannot be used after the "
          "move",
          ":42:18: error: 'f' is moved in the loop at 41:3 and not assigned "
          "again before the next iteration"});
}

// `mem::replace(x.f, v)` is advised only where it compiles as written: for
// a field of the borrow or the handle itself, not along a longer path (which
// may cross a link nothing is written through), and not of a `view fn`'s
// `self`.  A tuple's element is no place to exchange: it leaves with the
// others.
TEST(Move, TheAdviceOfARefusedPartialMoveCompiles) {
  auto r = semaCheck(R"(class Node { key: int; }
class Inner { n: Node; }
class Holder { f: Node; sh: shared view Inner; t: (Node, int); }
impl Holder {
  fn take() -> int { return keep(move self.f); }
  view fn peek() -> int { return keep(move self.f); }
  fn deep() -> int { return keep(move self.sh.n); }
}
fn keep(n: Node) -> int { return n.key; }
fn a(h: edit Holder) -> int { return keep(move h.f); }
fn b(h: edit Holder) -> int { return keep(move h.sh.n); }
fn c(h: shared Holder) -> int { return keep(move h.f); }
fn d(h: shared Holder) -> int { return keep(move h.sh.n); }
fn e(h: edit Holder) -> int { return keep(move h.t.0); }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 8u) << r.Diagnostics;
  const std::string self = ": error: cannot move 'self.f': 'move' takes a "
                           "variable, or a field of one it owns";
  for (const std::string &diag :
       {":5:34" + self + "; write 'mem::replace(self.f, v)'\n",
        ":6:39" + self + "\n",
        std::string(":7:34: error: cannot move 'self.sh.n': 'move' takes a "
                    "variable, or a field of one it owns\n"),
        std::string(":10:43: error: cannot move 'h.f': 'h' is an 'edit' "
                    "borrow, and what it names stays whole; write "
                    "'mem::replace(h.f, v)'\n"),
        std::string(":11:43: error: cannot move 'h.sh.n': 'h' is an 'edit' "
                    "borrow, and what it names stays whole\n"),
        std::string(":12:45: error: cannot move 'h.f': 'h' is a 'shared "
                    "Holder', which other references reach; write "
                    "'mem::replace(h.f, v)'\n"),
        std::string(":13:45: error: cannot move 'h.sh.n': 'h' is a 'shared "
                    "Holder', which other references reach\n"),
        std::string(":14:43: error: cannot move 'h.t.0': an element leaves "
                    "its tuple only with the others; destructure it ('a, b = "
                    "move h.t;')\n")})
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
  // What the messages advise is accepted.
  auto ok = semaCheck(R"(import ::memory as mem;
class Node { key: int; }
class Holder { f: Node; t: (Node, int); }
impl Holder {
  fn take() -> int { return keep(mem::replace(self.f, Node(0))); }
}
fn keep(n: Node) -> int { return n.key; }
fn a(h: edit Holder) -> int { return keep(mem::replace(h.f, Node(0))); }
fn c(h: shared Holder) -> int { return keep(mem::replace(h.f, Node(0))); }
fn main() -> int {
  t = (Node(1), 2);
  n, k = move t;
  let h = Holder(Node(3), (Node(4), 5));
  return keep(move n) + k + keep(move h.f);
}
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
}

// A capture is a use of the variable where the lambda is written, so a
// lambda written after a move of it captures nothing: the error is the one
// a read in its place gets, for a move before it, a move on one path of an
// `if`, a Copyable value, and in the right operand of a comparison the left
// one moves in (typed first, checked in the order they run).  The capture
// is recorded in the body the lambda is written in, not in the lambda's
// own, whose moves are its own.
TEST(Move, ALambdaCapturesNothingMovedWhereItIsWritten) {
  auto r = semaCheck(R"(class Job {
  n: int;
}
struct P {
  n: int;
}
fn keep(j: shared view Job) -> int { return j.n; }
fn takeP(p: P) -> int { return p.n; }
fn apply(f: () -> int) -> int { return f(); }
fn tupN(n: int) -> (int, int) { return (n, 1); }
fn main() -> int {
  s: shared view Job = Job(7);
  n = keep(move s);
  f = fn() -> int { return s.n; };
  s1: shared view Job = Job(7);
  c = 1 > 0;
  if c { keep(move s1); }
  f1 = fn() -> int { return s1.n; };
  p = P(1);
  n2 = takeP(move p);
  m2 = apply(fn() -> int { return p.n; });
  s3: shared view Job = Job(7);
  x3 = (keep(move s3), 1) == tupN(apply(fn() -> int { return s3.n; }));
  s4: shared view Job = Job(7);
  y4 = keep(move s4) + apply(fn() -> int { return s4.n; });
  return n + n2 + m2 + y4;
}
)");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  expectErrors(
      r, {":14:28: error: 's' was moved at 13:12; it cannot be used after the "
          "move",
          ":18:29: error: 's1' may have been moved (by the 'if' at 17:3, at "
          "17:15); it cannot be used after a move",
          ":21:35: error: 'p' was moved at 20:14; it cannot be used after the "
          "move",
          ":23:62: error: 's3' was moved at 23:14; it cannot be used after the "
          "move",
          ":25:51: error: 's4' was moved at 25:13; it cannot be used after the "
          "move"});

  // A capture made before the move, a parameter named like the moved
  // variable (no capture), and what the lambda's own body moves.
  auto fine = semaCheck(R"(class Job {
  n: int;
}
fn keep(j: shared view Job) -> int { return j.n; }
fn main() -> int {
  s: shared view Job = Job(7);
  f = fn() -> int { return s.n; };
  n = keep(move s);
  t: shared view Job = Job(3);
  m = keep(move t);
  g = fn(t: int) -> int { return t + 1; };
  h = fn() -> int { u: shared view Job = Job(5); return keep(move u); };
  return n + f() + m + g(1) + h();
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;

  // A capture that cannot be made at all keeps its own error, moved or not.
  auto unique = semaCheck(R"(class Job {
  n: int;
}
fn eat(j: Job) -> int { return j.n; }
fn main() -> int {
  a = Job(1);
  n = eat(move a);
  f = fn() -> int { return a.n; };
  return n + f();
}
)");
  expectErrors(unique,
               {":8:28: error: cannot capture 'a' (a unique 'Job'): a function "
                "captures by copy"});
  EXPECT_EQ(unique.Diagnostics.find("was moved"), std::string::npos)
      << unique.Diagnostics;
}

// A call through a function value reads the variable, so it is checked
// after a move of it as every other read is, in a plain statement and in
// the right operand of a comparison. A function value is copied, so the
// call would run; the variable is spent all the same.
TEST(Move, ACallThroughAFunctionValueIsCheckedAfterItsMove) {
  auto r = semaCheck(R"(fn takeF(f: () -> int) -> int { return f(); }
fn tupN(n: int) -> (int, int) { return (n, 1); }
fn main() -> int {
  k = 5;
  f = fn() -> int { return k; };
  x = takeF(move f);
  g = fn() -> int { return 1; };
  z = (takeF(move g), 1) == tupN(g());
  return x + f();
}
)");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  expectErrors(
      r, {":8:34: error: 'g' was moved at 8:14; it cannot be used after the "
          "move",
          ":9:14: error: 'f' was moved at 6:13; it cannot be used after the "
          "move"});

  // A call of one that was not moved, a call before the move, and a call of
  // the parameter inside the function that took it.
  auto fine = semaCheck(R"(fn takeF(f: () -> int) -> int { return f(); }
fn main() -> int {
  k = fn() -> int { return 2; };
  return k() + takeF(move k);
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}
