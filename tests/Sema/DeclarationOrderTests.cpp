// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: what a program means does not depend on the order it is
// written in.  Every type is named before any is laid out, what each
// implements is recorded before a bound asks (#417), a conformance is
// checked once wherever its blocks are written (#542), and a method of an
// `impl` block infers its result where it is first called (#480).

#include "TestUtils.h"
#include <gtest/gtest.h>
#include <sstream>

using namespace paykan::test;

namespace {

bool has(const std::string &haystack, const std::string &needle) {
  return haystack.find(needle) != std::string::npos;
}

/// The error lines of @p diags, without the file's name.
std::string errorsOf(const std::string &diags) {
  std::istringstream in(diags);
  std::string out;
  for (std::string line; std::getline(in, line);) {
    const size_t at = line.find(": error: ");
    if (at == std::string::npos)
      continue;
    const size_t file = line.rfind(".pkn:", at);
    out += (file == std::string::npos ? line : line.substr(file + 5)) + "\n";
  }
  return out;
}

/// @p program with its `class Holder ...` line left empty, so that every
/// other line keeps its number.
std::string withoutHolder(const std::string &program) {
  const size_t at = program.find("class Holder");
  if (at == std::string::npos)
    return program;
  return program.substr(0, at) + program.substr(program.find('\n', at));
}

struct Case {
  const char *Name;
  const char *Program;
  /// Each error, by its position and text, in order ("" when it compiles).
  const char *Errors;
};

// Each program gives the same errors, all of them and only them, with its
// `class Holder` line and without it: a type that names an instance before
// the instance's argument is declared changes nothing (#417).
const std::vector<Case> kCases = {
    {"a derived clone beside one in the class body",
     R"pkn(import ::io;
class C { n: int; view fn clone() -> C { io::println("written"); return C(5); } }
impl Cloneable for C;
fn main() -> int { let d = C(1).clone(); io::println(Str(d.n)); return 0; }
)pkn",
     "3:1: error: class 'C' already has a method 'clone'\n"},
    {"a derived clone before one in a later block",
     R"pkn(import ::io;
class C { n: int; }
impl Cloneable for C;
impl C { view fn clone() -> C { io::println("written"); return C(5); } }
fn main() -> int { let d = C(1).clone(); io::println(Str(d.n)); return 0; }
)pkn",
     "4:10: error: class 'C' already has a method 'clone'\n"},
    {"a derived clone beside a generic one",
     R"pkn(import ::io;
class C { n: int; }
impl C { view fn clone<U>() -> C { return C(5); } }
impl Cloneable for C;
fn main() -> int { let d = C(1).clone(); io::println(Str(d.n)); return 0; }
)pkn",
     "4:1: error: class 'C' already has a method 'clone'\n"
     "5:28: error: cannot infer type parameter 'U' of 'C.clone' from the "
     "call arguments\n"},
    {"a second clone of an instance, in a block that joins it late",
     R"pkn(import ::io;
class Holder { a: Bx<Late>?; }
class Bx<T> { v: T; w: int; }
impl Cloneable for Bx<T is Cloneable>;
impl Bx<T> { view fn clone() -> Self { return Bx<T>(self.v.clone(), 99); } }
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n); } }
fn main() -> int { let c = Bx<Late>(Late(2), 1).clone(); io::println(Str(c.w)); return 0; }
)pkn",
     "5:14: error: class 'Bx<Late>' already has a method 'clone'\n"},
    {"two bounded clones that both hold",
     R"pkn(class Holder { a: Bx<Late>?; }
class Bx<T> { v: T; w: int; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone(), 1); } }
impl Cloneable for Bx<T is Showable> { view fn clone() -> Self { return Bx<T>(self.v.clone(), 2); } }
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n + 1); } }
fn main() -> int { let a: Bx<Late>? = None; return 0; }
)pkn",
     "4:40: error: class 'Bx<Late>' already has a method 'clone'\n"},
    {"a bounded clone after an unbounded one",
     R"pkn(class Holder { a: Bx<Late>?; }
class Bx<T> { v: T; w: int; }
impl Bx<T> { view fn clone() -> int { return 3; } }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone(), 1); } }
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n + 1); } }
fn main() -> int { let a: Bx<Late>? = None; return 0; }
)pkn",
     "4:41: error: class 'Bx<Late>' already has a method 'clone'\n"},
    {"an __init__ whose bound a struct's field does not meet",
     R"pkn(import ::io;
class Bx<T> { v: T; w: int; }
impl Bx<T is Cloneable> { fn __init__(v: T) { self.v = move v; self.w = 1; } }
class Holder { a: Bx<LateP>?; }
struct LateP { p: Plain; }
class Plain { n: int; }
fn main() -> int { let b = Bx<LateP>(LateP(Plain(1))); io::println(Str(b.w)); return 0; }
)pkn",
     "7:28: error: function 'Bx<LateP>' expects 2 argument(s), got 1 (it has "
     "no '__init__': '__init__' is in 'impl Bx<T is Cloneable>', and 'LateP' "
     "is not 'Cloneable', so it takes v: LateP, w: int)\n"},
    {"an __init__ whose Sendable bound a later class does not meet",
     R"pkn(class Bx<T> { v: T; w: int; }
impl Bx<T is Sendable> { fn __init__(v: T) { self.v = move v; self.w = 1; } }
class Holder { a: Bx<Job>?; }
class Node { key: int; }
class Job { n: shared view Node; }
fn main() -> int { let b = Bx<Job>(Job(Node(1))); return b.w - 1; }
)pkn",
     "6:28: error: function 'Bx<Job>' expects 2 argument(s), got 1 (it has "
     "no '__init__': '__init__' is in 'impl Bx<T is Sendable>', and 'Job' is "
     "not 'Sendable', so it takes v: Job, w: int)\n"},
    {"an __init__ asked for by an enum that holds its own instance",
     R"pkn(class Bx<T> { v: T?; k: int; }
impl Bx<T is Copyable> { fn __init__() { self.v = None; self.k = 1; } }
enum E<T> { A(b: Bx<E<T>>), B(s: Str) }
fn mk() -> E<int> { return E::B("x"); }
fn main() -> int { let e = mk(); let b = Bx<E<int>>(); return b.k - 1; }
)pkn",
     "5:42: error: function 'Bx<E<int>>' expects 2 argument(s), got 0 (it "
     "has no '__init__': '__init__' is in 'impl Bx<T is Copyable>', and "
     "'E<int>' is not 'Copyable', so it takes v: E<int>?, k: int)\n"},
    {"two blocks asked for by a struct that holds its own instance",
     R"pkn(import ::io;
struct Bx<T> { k: int; }
impl Bx<T is Cloneable> { fn __init__() { self.k = 7; } }
impl Bx<T is Cloneable> { fn get() -> int { return self.k; } }
struct W<T> { b: Bx<W<T>>?; p: Plain; }
class Plain { n: int; }
fn main() -> int {
  let w = W<int>(None, Plain(1));
  let b = Bx<W<int>>();
  io::println(Str(b.k));
  io::println(Str(b.get()));
  return 0;
}
)pkn",
     "9:11: error: function 'Bx<W<int>>' expects 1 argument(s), got 0 (it "
     "has no '__init__': '__init__' is in 'impl Bx<T is Cloneable>', and "
     "'W<int>' is not 'Cloneable', so it takes k: int)\n"
     "11:19: error: no method 'get' on type 'Bx<W<int>>': 'get' is in 'impl "
     "Bx<T is Cloneable>', and 'W<int>' is not 'Cloneable'\n"},
    {"a clone whose bound a later struct does not meet",
     R"pkn(class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
class Holder { a: Bx<LateP>?; }
struct LateP { p: Plain; }
class Plain { n: int; }
fn main() -> int { return 0; }
)pkn",
     ""},
    {"a clone whose bound a struct with a __deinit__ does not meet",
     R"pkn(class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
struct Res { n: int; }
impl Res { fn __deinit__() {} }
class Holder { a: Bx<Res>?; }
fn main() -> int { return 0; }
)pkn",
     ""},
    {"a written clone of a struct, whose fields are Cloneable later",
     R"pkn(import ::io;
struct S { b: Bx<Late>; }
impl Cloneable for S { view fn clone() -> Self { return S(self.b.clone()); } }
class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n); } }
fn main() -> int { let t = S(Bx<Late>(Late(1))).clone(); io::println(Str(t.b.v.n)); return 0; }
)pkn",
     "3:1: error: struct 'S' already implements 'Cloneable': each of its "
     "fields is Cloneable, so its 'clone' is built in\n"},
    {"a block that joins late and fails",
     R"pkn(import ::io;
class Holder { a: Bx<Late>?; }
class Bx<T> { v: T; w: int; }
impl Bx<T is Cloneable> { view fn __init__(v: T) { } }
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n + 1); } }
fn main() -> int { let b = Bx<Late>(); io::println(Str(b.w)); let c = Bx<Late>(Late(1), 2); io::println(Str(c.v.n)); return 0; }
)pkn",
     "4:27: error: '__init__' cannot be a 'view fn': it sets up 'self'\n"},
    {"an instance's first failed trait",
     R"pkn(trait A { view fn a() -> int; }
trait B { view fn b() -> int; }
class Holder { x: Bx<int>?; }
class Bx<T> { v: T; }
impl A for Bx<T>;
impl B for Bx<T>;
fn main() -> int { let b = Bx<int>(1); return b.v; }
)pkn",
     "5:1: error: class 'Bx<int>' does not implement 'view fn a() -> int' of "
     "trait 'A'\n"},
    {"a late clone of the wrong type",
     R"pkn(import ::io;
class Holder { a: Bx<LateS>?; }
class Bx<T> { v: T; w: int; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> int { return 1; } }
struct LateS { n: int; }
fn main() -> int { let c = Bx<LateS>(LateS(2), 1).clone(); io::println(Str(c)); return 0; }
)pkn",
     "4:41: error: 'view fn clone() -> int' of class 'Bx<LateS>' does not "
     "match 'view fn clone() -> Bx<LateS>' of trait 'Cloneable'\n"},
    {"a written clone of an instance of Cloneable parts",
     R"pkn(trait B { view fn b() -> int; }
class Holder { s: Sx<Bx<LateS>>?; }
struct Sx<T> { v: T; }
impl Cloneable for Sx<T> { view fn clone() -> Self { return Sx<T>(self.v.clone()); } }
impl B for Sx<T>;
class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
struct LateS { n: int; }
fn main() -> int { let s = Sx<Bx<LateS>>(Bx<LateS>(LateS(1))); return 0; }
)pkn",
     "4:1: error: struct 'Sx<Bx<LateS>>' already implements 'Cloneable': "
     "each of its fields is Cloneable, so its 'clone' is built in\n"},
    {"a trait the instance cannot have, and a body with an error",
     R"pkn(trait Dup { view fn clone() -> Self; }
class Holder { a: Bx<Plain>?; }
class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
impl Dup for Bx<T>;
impl Bx<T> { view fn bad() -> int { return nope; } }
class Plain { n: int; }
fn main() -> int { let b = Bx<Plain>(Plain(1)); let c = Bx<Plain>(Plain(2)); return 0; }
)pkn",
     "5:1: error: class 'Bx<Plain>' does not implement 'view fn clone() -> "
     "Bx<Plain>' of trait 'Dup'\n"},
    {"a refused derived clone below a Cloneable superclass",
     R"pkn(class Base { tag: int; }
impl Cloneable for Base { view fn clone() -> Self { return Base(self.tag); } }
class Sub<T> extn Base { v: T; }
impl Cloneable for Sub<T is Cloneable>;
class Holder { s: Sub<LateS>?; }
struct LateS { p: Plain; }
class Plain { n: int; }
fn main() -> int { let s = Sub<LateS>(1, LateS(Plain(2))); return 0; }
)pkn",
     "3:1: error: class 'Sub<LateS>' inherits 'Cloneable' from 'Base', whose "
     "'clone' makes a 'Base': write a 'clone' of its own (it cannot derive "
     "one: its field 'v' ('LateS') has no clone)\n"},
    {"a late block that fails, and a body of another",
     R"pkn(class Bx<T> { k: int; view fn get() -> int { return 1; } }
impl Bx<T is Cloneable> { view fn get() -> int { return 2; } }
impl Bx<T is Cloneable> { view fn other() -> int { return "s"; } }
class Holder { b: Bx<LateS>?; }
struct LateS { n: int; }
fn main() -> int { return Bx<LateS>(1).other(); }
)pkn",
     "2:27: error: class 'Bx<LateS>' already has a method 'get'\n"},
    {"an instance that fails as it is made, a block of it waiting",
     R"pkn(class Bx<T> { k: int; view fn get() -> int { return 1; } }
impl Bx<T> { view fn get() -> int { return 2; } }
impl Bx<T is Cloneable> { view fn other() -> int { return 3; } }
class Holder { b: Bx<LateS>?; }
struct LateS { n: int; }
fn main() -> int { let b = Bx<LateS>(1); return 0; }
)pkn",
     "2:14: error: class 'Bx<LateS>' already has a method 'get'\n"},
    {"an inferred method of an instance a late block fails",
     R"pkn(trait Named { view fn name() -> int; }
trait Shown { view fn show() -> int; }
class Bx<T> { k: int; }
impl Shown for Bx<T is Cloneable> { view fn show() -> Str { return "x"; } }
impl Named for Bx<T> { view fn name() => self.k + "s"; }
class Holder { b: Bx<LateS>?; }
struct LateS { n: int; }
fn main() -> int { let b = Bx<LateS>(1); return 0; }
)pkn",
     "4:37: error: 'view fn show() -> Str' of class 'Bx<LateS>' does not "
     "match 'view fn show() -> int' of trait 'Shown'\n"},
};

} // namespace

TEST(DeclarationOrder, AnEarlyNameOfAnInstanceChangesNothing) {
  for (const Case &c : kCases)
    for (const bool holder : {true, false}) {
      const std::string program =
          holder ? std::string(c.Program) : withoutHolder(c.Program);
      auto r = semaCheck(program);
      EXPECT_EQ(errorsOf(r.Diagnostics), c.Errors)
          << c.Name << (holder ? "" : " (no Holder)") << "\n"
          << program << r.Diagnostics;
      EXPECT_EQ(r.Ok, *c.Errors == '\0') << c.Name << "\n" << r.Diagnostics;
    }
}

// A field that names an instance whose argument is declared after it, and
// the argument's blocks after that: the bound is answered by the blocks,
// wherever they are, and an instance that holds itself (`W<T>` in
// `Bx<W<T>>`) is whole once it is made.
TEST(DeclarationOrder, ABoundOfAFieldsInstanceIsAnsweredByLaterBlocks) {
  for (const char *program : {
           R"pkn(import ::io;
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
           R"pkn(import ::io;
class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
struct W<T> { b: Bx<W<T>>?; p: Plain; }
class Plain { n: int; }
fn main() -> int { let w = W<int>(None, Plain(1)); io::println("ok"); return 0; }
)pkn",
           R"pkn(import ::io;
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
           R"pkn(import ::io;
class Cx<T> { v: T; }
impl Cx<T is Cloneable> { view fn dup() -> T { return self.v.clone(); } }
struct S { b: Bx<W<int>>?; }
class Bx<T> { v: T?; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(None); } }
class W<T> { s: Cx<S>?; n: T; }
impl Cloneable for W<T is Cloneable> { view fn clone() -> Self { return W<T>(None, self.n.clone()); } }
fn main() -> int { let w = W<int>(None, 1); let d = Cx<S>(S(None)).dup(); io::println("ok"); return 0; }
)pkn",
       }) {
    auto r = semaCheck(program);
    EXPECT_TRUE(r.Ok) << program << r.Diagnostics;
  }
  // What a value holds waits for the blocks of each part: a tuple's
  // elements, an enum's payloads, a fallible's value and error types.
  for (const Case &c : std::vector<Case>{
           {"a tuple's element",
            R"pkn(class Cx<T> { k: int; }
impl Cloneable for Cx<T is Cloneable>;
struct W { t: (Cx<LateS>, int); }
impl Cloneable for W;
struct LateS { n: int; }
fn main() -> int { let w = W((Cx<LateS>(1), 2)); let v = w.clone(); return v.t.1 - 2; }
)pkn",
            "4:1: error: struct 'W' already implements 'Cloneable': each of "
            "its fields is Cloneable, so its 'clone' is built in\n"},
           {"an enum's payload",
            R"pkn(class Cx<T> { k: int; }
impl Equatable for Cx<T is Cloneable>;
enum E { A(c: Cx<LateS>), B }
impl Equatable for E;
struct LateS { n: int; }
fn main() -> int { if E::B == E::B { return 0; } return 1; }
)pkn",
            "2:1: error: class 'Cx<LateS>' already implements 'Equatable' "
            "(through 'Obj')\n"
            "4:1: error: enum 'E' already implements 'Equatable'\n"},
           {"a fallible's value type",
            R"pkn(import ::error as err;
class Cx<T> { k: int; }
impl Cloneable for Cx<T>;
impl !Sendable for Cx<T is Cloneable>;
class Bx<T> { k: int; }
impl Cloneable for Bx<T>;
impl Bx<T is Sendable> { view fn get() -> int { return 4; } }
struct S { c: Cx<S>?; b: Bx<Cx<S> ! err::Status>?; }
fn main() -> int { return Bx<Cx<S> ! err::Status>(1).get() - 4; }
)pkn",
            "9:27: error: no method 'get' on type 'Bx<Cx<S> ! Status>': 'get' "
            "is in 'impl Bx<T is Sendable>', and 'Cx<S> ! Status' is not "
            "'Sendable'\n"},
           {"a bound of a field's instance its argument does not meet",
            R"pkn(trait Named { view fn name() -> int; }
class Holder { g: G<LateS>?; }
struct G<T is Cloneable> { v: T; }
impl Named for G<T> { view fn name() => self.v.p.n + "x"; }
struct LateS { p: Plain; }
class Plain { n: int; }
fn main() -> int { return 0; }
)pkn",
            "2:16: error: 'LateS' does not implement trait 'Cloneable', which "
            "'G' requires of 'T': its field 'p' ('Plain') is not Cloneable\n"},
       }) {
    auto r = semaCheck(c.Program);
    EXPECT_EQ(errorsOf(r.Diagnostics), c.Errors) << c.Name << "\n"
                                                 << r.Diagnostics;
  }
}

// Blocks that wait on each other, through a struct that holds the very
// instances they are for, join together: the most that hold with all of
// them joined, decided again as each one drops out, and a block that opts
// out of a trait is decided first, as it may take away what another's
// bound asks.
TEST(DeclarationOrder, BlocksThatWaitOnEachOtherAreDecidedTogether) {
  for (const Case &c : std::vector<Case>{
           {"one that drops out on its own, and one that holds through it",
            R"pkn(class Bx<T> { k: int; }
impl Cloneable for Bx<T is Cloneable>;
class Cx<T> { k: int; }
impl Cloneable for Cx<T is Cloneable & Copyable>;
struct S { b: Bx<S>?; c: Cx<S>?; }
fn main() -> int { let b = Bx<S>(1); let c = b.clone(); return c.k - 1; }
)pkn",
            "6:46: error: no method 'clone' on type 'Bx<S>': 'clone' is in "
            "'impl Cloneable for Bx<T is Cloneable>', and 'S' is not "
            "'Cloneable'\n"},
           {"two that join one instance, the first failing",
            R"pkn(trait Named { view fn name() -> int; }
trait Shown { view fn show() -> int; }
struct S { b: Bx<S>?; }
class Bx<T> { k: int; }
impl Shown for Bx<T is Sendable> { view fn show() -> Str { return "a"; } }
impl Named for Bx<T is Sendable> { view fn name() -> Str { return "b"; } }
fn main() -> int { return 0; }
)pkn",
            "5:36: error: 'view fn show() -> Str' of class 'Bx<S>' does not "
            "match 'view fn show() -> int' of trait 'Shown'\n"},
           {"an opt-out and a bound it fails",
            R"pkn(class Bx<T> { k: int; }
impl Cloneable for Bx<T>;
impl !Sendable for Bx<T is Cloneable>;
class Cx<T> { k: int; }
impl Cloneable for Cx<T>;
impl Cx<T is Sendable> { view fn get() -> int { return 5; } }
struct S { b: Bx<S>?; c: Cx<S>?; }
fn main() -> int { return Cx<S>(1).get() - 5; }
)pkn",
            "8:27: error: no method 'get' on type 'Cx<S>': 'get' is in 'impl "
            "Cx<T is Sendable>', and 'S' is not 'Sendable'\n"},
           {"an opt-out whose bound another of them meets",
            R"pkn(class Bx<T> { k: int; }
impl Cloneable for Bx<T>;
impl !Sendable for Bx<T is Cloneable>;
class Cx<T> { k: int; }
impl Cloneable for Cx<T is Cloneable>;
impl Cx<T is Sendable> { view fn get() -> int { return 5; } }
struct S { b: Bx<S>?; c: Cx<S>?; }
fn need<T is Sendable>(x: T) -> int { return 1; }
fn main() -> int { let s = S(None, None); let t = s.clone(); return Cx<S>(1).get() + need(move s) - 6; }
)pkn",
            "9:69: error: no method 'get' on type 'Cx<S>': 'get' is in 'impl "
            "Cx<T is Sendable>', and 'S' is not 'Sendable'\n"
            "9:86: error: 'S' does not implement trait 'Sendable', which "
            "'need' requires of 'T': field 'b' is 'Bx<S>', which its module "
            "keeps on the thread that made it ('!Sendable')\n"},
           {"an opt-out whose bound fails",
            R"pkn(class Bx<T> { k: int; }
impl Cloneable for Bx<T>;
impl !Sendable for Bx<T is Cloneable>;
class Cx<T> { k: int; }
impl Cx<T is Sendable> { view fn get() -> int { return 5; } }
struct S { b: Bx<S>?; c: Cx<S>?; }
fn main() -> int { return Cx<S>(1).get() - 5; }
)pkn",
            ""},
       }) {
    auto r = semaCheck(c.Program);
    EXPECT_EQ(errorsOf(r.Diagnostics), c.Errors) << c.Name << "\n"
                                                 << r.Diagnostics;
  }
}

// A class whose superclass is an instance of a template whose argument is
// declared after the class: the template's blocks join the superclass when
// the argument is whole, and the subclass takes what they give, its
// vtable, its default `__init__` and its own `clone` question.
TEST(DeclarationOrder, ASubclassOfALateInstanceHasItsBlocks) {
  // Its `clone` makes a `Bx<S>`: the subclass needs one of its own.
  auto inherit = semaCheck(R"pkn(class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
class Sub extn Bx<S> { k: int; }
struct S { n: int; }
fn main() -> int { let c = Sub(S(1), 2).clone(); return c.v.n; }
)pkn");
  EXPECT_EQ(errorsOf(inherit.Diagnostics),
            "3:1: error: class 'Sub' inherits 'Cloneable' from 'Bx<S>', whose "
            "'clone' makes a 'Bx<S>': declare it 'class Sub extn Bx<S> is "
            "Cloneable' to derive its own, or write a 'clone' of its own\n")
      << inherit.Diagnostics;
  for (const char *program : {
           // Its own, derived, below a subclass that is Cloneable too.
           R"pkn(class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
class Sub extn Bx<S> is Cloneable { k: int; }
class Sub2 extn Sub { j: int; }
impl Cloneable for Sub2;
struct S { n: int; }
fn main() -> int { let c = Sub2(S(1), 2, 3).clone(); return c.v.n + c.k + c.j - 6; }
)pkn",
           // A plain block's method and a trait's.
           R"pkn(class Bx<T> { v: T; }
impl Bx<T is Cloneable> { view fn twice() -> int { return 2; } }
impl Showable for Bx<T is Cloneable> { view fn toString() -> Str { return "bx"; } }
class Sub extn Bx<S> { k: int; }
struct S { n: int; }
fn main() -> int { let s = Sub(S(1), 2); return s.twice() + s.toString().len() - 4; }
)pkn",
           // The superclass's `__init__`: the subclasses' default ones
           // take what it takes, and one of their own calls it.
           R"pkn(class Bx<T> { v: T; w: int; }
impl Bx<T is Cloneable> { fn __init__(v: T) { self.v = move v; self.w = 7; } }
class Sub extn Bx<S> { k: int; }
class Sub2 extn Sub { j: int; }
class Own extn Bx<S> { q: int; }
impl Own { fn __init__(v: S) { __super__(move v); self.q = 9; } }
struct S { n: int; }
fn main() -> int { let s = Sub2(S(1), 2, 3); let o = Own(S(4)); return s.w + s.k + s.j + o.w + o.q - 28; }
)pkn",
           // And no `__init__` when the argument is not Cloneable.
           R"pkn(class Bx<T> { v: T; w: int; }
impl Bx<T is Cloneable> { fn __init__(v: T) { self.v = move v; self.w = 7; } }
class Sub extn Bx<S> { k: int; }
class Plain { n: int; }
struct S { p: Plain; }
fn main() -> int { let s = Sub(S(Plain(1)), 2, 3); return s.k - 3; }
)pkn",
       }) {
    auto r = semaCheck(program);
    EXPECT_TRUE(r.Ok) << program << r.Diagnostics;
  }
  // A trait the subclass says it implements is met by the method a block
  // of its superclass gives it, once the block is decided.
  auto meets = semaCheck(R"pkn(trait Named { view fn name() -> int; }
class Cx<T> { k: int; }
impl Cx<T is Cloneable> { view fn name() -> int { return 3; } }
class Sub extn Cx<LateS>;
impl Named for Sub;
struct LateS { n: int; }
fn show<T is Named>(x: T) -> int => x.name();
fn main() -> int { return show(Sub(1)) - 3; }
)pkn");
  EXPECT_TRUE(meets.Ok) << meets.Diagnostics;
  auto misses = semaCheck(R"pkn(trait Named { view fn name() -> int; }
class Cx<T> { k: int; }
impl Cx<T is Cloneable> { view fn name() -> int { return 3; } }
class Sub extn Cx<LateS>;
impl Named for Sub;
struct LateS { p: Plain; }
class Plain { n: int; }
fn main() -> int { return 0; }
)pkn");
  EXPECT_EQ(errorsOf(misses.Diagnostics),
            "5:1: error: class 'Sub' does not implement 'view fn name() -> "
            "int' of trait 'Named'\n")
      << misses.Diagnostics;
}

// The slots of a subclass of an instance a block joined late are its
// superclass's as they are now, in their order, the ones it does not
// override the same methods: a subclass declared before its superclass
// too, which takes its slots after it.
TEST(DeclarationOrder, ASubclassTakesTheSlotsItsSuperclassHasNow) {
  auto [parseOk, driver] = parse(R"pkn(class Bx<T> { k: int; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.k); } }
impl Showable for Bx<T is Cloneable> { view fn toString() -> Str { return "bx"; } }
class C2 extn C1 { view fn two() -> int { return 2; } }
impl Cloneable for C2;
class C1 extn Bx<LateS> { view fn one() -> int { return 1; } }
impl Cloneable for C1;
struct LateS { n: int; }
fn main() -> int { return 0; }
)pkn");
  ASSERT_TRUE(parseOk);
  std::ostringstream diags;
  paykan::sema::DiagEngine diag(diags);
  diag.setSourceInfo(driver->getCurrentFile(), &driver->getSourceLines());
  paykan::sema::Sema sema(driver->getASTContext(), diag, "",
                          driver->getFrontendName());
  ASSERT_TRUE(sema.run(driver->getRoot()).Ok) << diags.str();
  const paykan::ast::ASTContext &ctx = driver->getASTContext();
  for (const char *name : {"C1", "C2"}) {
    const paykan::ast::ClassType *ct = ctx.lookupClassType(name);
    ASSERT_NE(ct, nullptr) << name;
    const std::vector<paykan::ast::MethodDecl *> &super =
        ct->getSuperClass()->getVTable();
    const std::vector<paykan::ast::MethodDecl *> &own = ct->getVTable();
    ASSERT_GT(own.size(), super.size()) << name;
    for (size_t i = 0; i < super.size(); ++i) {
      EXPECT_EQ(own[i]->getName(), super[i]->getName()) << name << " " << i;
      if (own[i]->getName() != "clone") {
        EXPECT_EQ(own[i], super[i]) << name << " " << own[i]->getName();
      }
    }
  }
}

// A conformance a superclass's block gives is a subclass's, whichever of
// their blocks comes first: a second one is reported (#542).
TEST(DeclarationOrder, AnInheritedConformanceIsSaidOnceInEitherOrder) {
  for (const char *blocks : {"impl Src for X4;\nimpl Src for X5;\n",
                             "impl Src for X5;\nimpl Src for X4;\n"}) {
    const std::string program =
        std::string("trait Src { view fn read() -> int; }\n"
                    "class X { view fn read() -> int => 1; }\n"
                    "class X4 extn X;\n"
                    "class X5 extn X4;\n") +
        blocks + "fn main() -> int { return 0; }\n";
    auto r = semaCheck(program);
    EXPECT_EQ(r.ErrorCount, 1u) << program << r.Diagnostics;
    EXPECT_TRUE(has(r.Diagnostics, "error: class 'X5' already implements "
                                   "'Src' (through 'X4')"))
        << program << r.Diagnostics;
  }
  // A type's own two blocks of one trait: the second is the one reported.
  auto twice = semaCheck(R"pkn(trait Named { view fn name() -> int; }
class C { n: int; }
impl Named for C { view fn name() -> int { return 1; } }
impl Named for C { view fn name() -> int { return 2; } }
fn main() -> int { return 0; }
)pkn");
  EXPECT_EQ(errorsOf(twice.Diagnostics),
            "4:20: error: class 'C' already has a method 'name'\n"
            "4:1: error: class 'C' already implements 'Named'\n")
      << twice.Diagnostics;
}

// The advice for a type with no `clone` names a block a program can write:
// an instance's template's, with the bound its argument does not meet, in
// the module that declares it (#417).
TEST(DeclarationOrder, CloneAdviceNamesABlockThatCanBeWritten) {
  auto unmet = semaCheck(R"pkn(struct Bx<T> { v: T; }
impl Bx<T> { fn __deinit__() {} }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
class Plain { n: int; }
fn main() -> int { let b = Bx<Plain>(Plain(1)); let c = b.clone(); return 0; }
)pkn");
  EXPECT_EQ(errorsOf(unmet.Diagnostics),
            "5:57: error: 'Bx<Plain>' is not Cloneable: 'clone' is in 'impl "
            "Cloneable for Bx<T is Cloneable>', and 'Plain' is not "
            "'Cloneable'\n")
      << unmet.Diagnostics;
  auto none = semaCheck(R"pkn(struct Bx<T> { v: T; }
impl Bx<T> { fn __deinit__() {} }
fn main() -> int { let b = Bx<int>(1); let c = b.clone(); return 0; }
)pkn");
  EXPECT_TRUE(has(none.Diagnostics,
                  "error: 'Bx<int>' is not Cloneable: a struct with a "
                  "'__deinit__' is Cloneable only with an 'impl Cloneable for "
                  "Bx<T>' block\n"))
      << none.Diagnostics;
  auto derive = semaCheck(R"pkn(class Base { tag: int; }
impl Cloneable for Base { view fn clone() -> Self { return Base(self.tag); } }
class Sub<T> extn Base { v: T; }
impl Cloneable for Sub<T>;
class Plain { n: int; }
fn main() -> int { let s = Sub<Plain>(1, Plain(2)); return s.v.n - 2; }
)pkn");
  EXPECT_EQ(errorsOf(derive.Diagnostics),
            "4:1: error: 'impl Cloneable for Sub<T>;' cannot derive 'clone' "
            "for 'Sub<Plain>': its field 'v' ('Plain') has no clone: a class "
            "is Cloneable only when declared so: declare it 'class Plain is "
            "Cloneable'; write the 'clone' instead\n")
      << derive.Diagnostics;
  // Another module's type is that module's to declare so.
  auto foreign =
      semaCheckBeside({{"lib.pkn", "class Bx<T> { v: T; }\n"
                                   "struct Sx<T> { v: T; }\n"
                                   "impl Sx<T> { fn __deinit__() {} }\n"}},
                      R"pkn(import lib;
class Shelf { k: lib::Bx<int>; }
impl Cloneable for Shelf;
fn main() -> int { let s = lib::Sx<int>(1); let c = s.clone(); return 0; }
)pkn");
  EXPECT_TRUE(has(foreign.Diagnostics,
                  "error: 'impl Cloneable for Shelf;' cannot derive 'clone': "
                  "its field 'k' ('Bx<int>') has no clone: a class is "
                  "Cloneable only when declared so, in its module ('lib'); "
                  "write the 'clone' instead\n"))
      << foreign.Diagnostics;
  EXPECT_TRUE(has(foreign.Diagnostics,
                  "error: 'Sx<int>' is not Cloneable: a struct with a "
                  "'__deinit__' is Cloneable only with an 'impl Cloneable for "
                  "Sx<T>' block in module 'lib'\n"))
      << foreign.Diagnostics;
  EXPECT_EQ(foreign.ErrorCount, 2u) << foreign.Diagnostics;
  // Followed, each compiles.
  for (const char *program : {
           R"pkn(struct Bx<T> { v: T; }
impl Bx<T> { fn __deinit__() {} }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
class Plain is Cloneable { n: int; }
fn main() -> int { let b = Bx<Plain>(Plain(1)); let c = b.clone(); return 0; }
)pkn",
           R"pkn(struct Bx<T> { v: T; }
impl Bx<T> { fn __deinit__() {} }
impl Cloneable for Bx<T is Copyable> { view fn clone() -> Self { return Bx<T>(self.v); } }
fn main() -> int { let b = Bx<int>(1); let c = b.clone(); return c.v - 1; }
)pkn",
           R"pkn(class Base { tag: int; }
impl Cloneable for Base { view fn clone() -> Self { return Base(self.tag); } }
class Sub<T> extn Base { v: T; }
impl Cloneable for Sub<T>;
class Plain is Cloneable { n: int; }
fn main() -> int { let s = Sub<Plain>(1, Plain(2)); return s.v.n - 2; }
)pkn",
       }) {
    auto r = semaCheck(program);
    EXPECT_TRUE(r.Ok) << program << r.Diagnostics;
  }
  auto followed =
      semaCheckBeside({{"lib.pkn", "class Bx<T> is Cloneable { v: T; }\n"}},
                      R"pkn(import lib;
class Shelf { k: lib::Bx<int>; }
impl Cloneable for Shelf;
fn main() -> int { let s = Shelf(lib::Bx<int>(3)).clone(); return s.k.v - 3; }
)pkn");
  EXPECT_TRUE(followed.Ok) << followed.Diagnostics;
}

// A method of an `impl` block written `=> expression` without a result
// type takes its expression's (#480), as a free function and a `static fn`
// do: before or after its callers, through a bound, in an instance, as a
// generic method's instance, and checked against a trait's requirement as
// a written result is.
TEST(DeclarationOrder, AnImplBlocksMethodInfersItsResult) {
  auto r = semaCheck(R"pkn(trait Named { view fn name() -> int; }
struct V is Named { n: int; }
impl V { view fn name() => self.n + twice(); view fn twice() => 2 * self.n; }
impl Showable for V { view fn toString() => "V(" + self.n.toString() + ")"; }
class C is Named { n: int; }
impl C { view fn name() => self.n; }
struct G<T> { v: T; }
impl Named for G<T> { view fn name() => 1; }
impl G<T is Copyable> { view fn get() => self.v; view fn both() => (self.get(), self.v); }
struct H { n: int; }
impl H { view fn map<U>(f: (int) -> U) => f(self.n); }
enum E { A, B }
impl E { view fn code() => 7; }
fn twice() -> int => 2;
fn show<T is Named>(x: T) -> int => x.name();
fn early() => V(1).name() + E::A.code();
fn main() -> int {
  let s: Str = V(3).toString();
  let f: float = G(2.5).both().0;
  let n: int = early() + C(2).name() + show(V(4)) + show(G(3)) + G(5).get() +
               H(5).map(fn(x: int) => x * 3);
  return n - 39;
}
)pkn");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  auto bad = semaCheck(R"pkn(trait Named { view fn name() -> int; }
struct V { n: int; }
impl Named for V { view fn name() => "s"; }
struct W is Named { n: int; }
impl W { view fn name() => 2.5; }
enum E is Named { A }
impl E { view fn name() => "e"; }
struct R { n: int; }
impl R { view fn a() => self.b(); view fn b() => self.a(); view fn c() => self.c(); fn go() => self.n.toString().len(); fn say() => go(); }
fn go() {}
class K { n: int; view fn get() => self.n; }
struct G<T> { v: T; }
impl Named for G<T> { view fn name() => "g"; }
fn show<T is Named>(x: T) -> int => x.name();
fn main() -> int { let a = R(1).a(); return show(G(3)); }
)pkn");
  EXPECT_EQ(
      errorsOf(bad.Diagnostics),
      "11:19: error: the result type of method 'get' is not inferred: write "
      "it, 'fn get(...) -> T => ...'\n"
      "6:11: error: 'E' is 'Named' but its 'view fn name() -> Str' does not "
      "match 'view fn name() -> int'\n"
      "3:20: error: 'view fn name() -> Str' of struct 'V' does not match "
      "'view fn name() -> int' of trait 'Named'\n"
      "5:10: error: 'view fn name() -> float' of struct 'W' does not match "
      "'view fn name() -> int' of trait 'Named'\n"
      "9:50: error: the result type of 'a' is inferred from its expression, "
      "which uses 'a' itself: write the result type, 'fn a(...) -> T => ...'\n"
      "9:75: error: the result type of 'c' is inferred from its expression, "
      "which uses 'c' itself: write the result type, 'fn c(...) -> T => ...'\n"
      "9:133: error: the result of 'say' is the value of its expression, "
      "which has none (its type is 'void'): write its body in braces, 'fn "
      "say(...) { ...; }'\n"
      "13:23: error: 'view fn name() -> Str' of struct 'G<int>' does not "
      "match 'view fn name() -> int' of trait 'Named'\n"
      "14:37: error: return value of type 'Str' does not match function "
      "return type 'int'\n")
      << bad.Diagnostics;

  // A `view fn`'s part of `self` is returned as a `view`: the advice says
  // to write the result, with the expression's type where it is known.
  auto view = semaCheck(R"pkn(struct S { s: Str; }
impl S { view fn get() => self.s; }
struct G<T> { v: T; }
impl G<T> { view fn get() => self.v; }
fn main() -> int { let n = S("a").get().len() + G<Str>("b").get().len(); return 0; }
)pkn");
  EXPECT_TRUE(has(view.Diagnostics,
                  "2:27: error: 'self' is read-only in 'view fn get', so part "
                  "of it can only be returned as a 'view': write its result "
                  "type, '-> view Str'\n"))
      << view.Diagnostics;
  EXPECT_TRUE(has(view.Diagnostics,
                  "4:30: error: 'self' is read-only in 'view fn get', so part "
                  "of it can only be returned as a 'view': write its result "
                  "type, with 'view' before it\n"))
      << view.Diagnostics;

  // A body that fails is its one error: no comparison with a trait, and an
  // instance's notes its request.
  auto fails = semaCheck(R"pkn(trait Named { view fn name() -> int; }
struct V { n: int; }
impl Named for V { view fn name() => self.n + "x"; }
struct G<T> { v: T; }
impl Named for G<T> { view fn name() => self.v + "x"; }
fn show<T is Named>(x: T) -> int => x.name();
fn main() -> int { return show(G(3)); }
)pkn");
  EXPECT_EQ(errorsOf(fails.Diagnostics),
            "3:38: error: operator '+' is not defined for types 'int' and "
            "'Str' (convert the 'int' with 'Str(...)')\n"
            "5:41: error: operator '+' is not defined for types 'int' and "
            "'Str' (convert the 'int' with 'Str(...)')\n")
      << fails.Diagnostics;
  EXPECT_TRUE(has(fails.Diagnostics,
                  "7:32: note: in instantiation of 'G<int>' requested here"))
      << fails.Diagnostics;

  // The result's form is the expression's: a `shared` field gives a
  // `shared` result.
  auto shared = semaCheck(R"pkn(class Node { n: int; }
struct S { p: shared view Node; }
impl S { fn share() => self.p; }
fn take(n: Node) -> int { return n.n; }
fn main() -> int { let a: shared view Node = Node(1); s = S(a); return take(s.share()) - 1; }
)pkn");
  EXPECT_EQ(errorsOf(shared.Diagnostics),
            "5:77: error: cannot store a 'shared view Node' in parameter 1 of "
            "'take', a unique reference: a 'shared view' reference is stored "
            "only as 'shared view'\n")
      << shared.Diagnostics;
}

// An inferred result is the module's surface as a written one is: a public
// method of a public type gives no private type.
TEST(DeclarationOrder, AnInferredMethodResultIsAModulesSurface) {
  auto r = semaCheckModule(R"pkn(struct _Hid { n: int; }
struct Pub { n: int; }
impl Pub { view fn hid() => _Hid(self.n); view fn _own() => _Hid(self.n); }
)pkn");
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_TRUE(has(r.Diagnostics,
                  "3:12: error: method 'hid' of 'Pub' is public but its "
                  "result names the private type '_Hid'; make the method "
                  "private or the type public"))
      << r.Diagnostics;
  auto beside = semaCheckBeside(
      {{"lib.pkn", "struct V { n: int; }\n"
                   "impl V { view fn double() => self.n * 2; }\n"
                   "struct G<T> { v: T; }\n"
                   "impl G<T is Copyable> { view fn get() => self.v; }\n"}},
      R"pkn(import lib;
fn main() -> int { let d: int = lib::V(4).double(); let g: float = lib::G(2.5).get(); return d - 8; }
)pkn");
  EXPECT_TRUE(beside.Ok) << beside.Diagnostics;
}
