// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: types that opt out of a built-in trait (#482,
// docs/language/06-traits.md, "Opting out").  A `!Copyable` struct, enum
// or generic instance moves through calls, containers and optionals, its
// clone is its own value, and nothing is left behind.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

// A move-only struct of plain fields, a tagged union and a generic
// instance: moved into and out of functions, a list and an optional, and
// cloned on purpose.
TEST(OptOut, AMoveOnlyValueMovesAndClones) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
import ::collections as cl;
struct Fd is Cloneable & !Copyable { raw: int; name: Str; }
struct Slot<T> is !Copyable { v: T; }
enum Token is !Copyable { Empty, Num(n: int) }
struct Secret is !Showable & !Equatable { key: int; }
struct Outer { s: Secret; n: int; }
fn give(f: Fd) -> Fd { return move f; }
fn peek(f: view Fd) -> int { return f.raw; }
fn read(t: Token) -> int {
  match t {
    k: Num { return k.n; }
    Empty { return 0; }
  }
}
fn main() -> int {
  f = Fd(1, "a");
  f = give(move f);
  let c = f.clone();
  xs = cl::List<Fd>();
  xs.push(move f);
  xs.push(c.clone());
  let o: Fd? = c.clone();
  let s = Slot<Str>("slot");
  let t = move s;
  let tok = Token::Num(3);
  let out = Outer(Secret(9), 2);
  io::println(Str(xs.len()) + " " + Str(peek(c)) + " " + xs.at(1).name + " " +
              t.v + " " + Str(read(move tok)) + " " + Str(out.s.key + out.n) +
              " " + Str(o != None));
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2 1 a slot 3 11 True\n");
  g.expectNoLeaks("AMoveOnlyValueMovesAndClones");
}
