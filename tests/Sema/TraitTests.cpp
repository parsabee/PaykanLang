// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: traits (#216).  `impl Trait for A` must give A every method the
// trait requires, with its signature (a method A already has counts); a
// class implements what its superclasses do, and every class implements the
// builtin `Showable` through `Obj`.  A trait is not a type.  A type parameter's
// bounds are checked where the template is instantiated.

#include "TestUtils.h"
#include <gtest/gtest.h>
#include <sstream>

using namespace paykan::test;

namespace {

void expectAll(const SemaResult &r, std::initializer_list<const char *> diags) {
  for (const char *d : diags)
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
}

size_t countOf(const std::string &haystack, const std::string &needle) {
  size_t n = 0;
  for (size_t at = haystack.find(needle); at != std::string::npos;
       at = haystack.find(needle, at + needle.size()))
    ++n;
  return n;
}

/// The errors and notes of @p diags, one per line, from the position on.
std::string errorsAndNotes(const std::string &diags) {
  std::istringstream in(diags);
  std::string out;
  for (std::string line; std::getline(in, line);)
    if (line.find(": error: ") != std::string::npos ||
        line.find(": note: ") != std::string::npos)
      out += line.substr(line.find(".pkn:") + 4) + "\n";
  return out;
}

} // namespace

// Requirements met by the `impl` block and by the class body, a generic
// trait, and `Self` (in a trait, an `impl` block and a class body).
TEST(Traits, ConformingProgramChecks) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
trait Into<T> { view fn into() -> T; }
trait Same { view fn same(other: view Self) -> bool; }
class A {
  n: int;
  view fn name() -> Str { return "A"; }
  view fn twin() -> Self { return A(0); }
}

impl A {
  fn __init__(n: int) { self.n = n; }
}
impl Named for A;
impl Into<int> for A { view fn into() -> int { return self.n; } }
impl Same for A {
  view fn same(other: view Self) -> bool { return self.n == other.n; }
}
class B extn A;
impl B { fn __init__() { __super__(1); } }
fn main() -> int {
  b = B();
  return b.into() + b.name().len() + b.twin().into() + Str(b.same(b)).len();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0) << r.Diagnostics;
}

// `Sendable` (#378) is what the send check finds nothing against: a value,
// a unique object or an aggregate of Sendable parts, a frozen object and a
// cell; not a `shared` reference, a function value or an `Obj`, nor what
// holds one.  It is structural: no block implements it, and a type opts out
// of it (#482); no type opts out of a trait it only has by saying so.
TEST(Traits, SendableIsWhatCrosses) {
  auto r = semaCheck(R"(import ::collections as cl;
class Node { v: int; }
class Cache { hits: int; }
class Job { name: Str; cache: shared view Cache; }
struct Pair { a: int; n: Node; }
struct Mine { id: int; }
fn need<T is Sendable>(x: T) -> int { return 1; }
impl Sendable for Node;
impl !Sendable for Mine;
impl !Hashable for Mine;
fn main() -> int {
  let f: atomic = Node(3);
  let s: shared view = Node(5);
  let o: Obj = Node(6);
  let opt: Node? = Node(7);
  let ok = need(Node(1)) + need(1) + need("s") + need(f) +
           need(Pair(1, Node(1))) + need((1, "a")) +
           need(cl::List<Node>()) + need(move opt);
  let a = need(s);
  let b = need(Job("j", Cache(0)));
  let c = need(fn() => 3);
  let d = need(move o);
  let e = need(cl::List<shared view Node>());
  let g = need((1, s));
  return ok;
}
)");
  EXPECT_EQ(r.ErrorCount, 8) << r.Diagnostics;
  expectAll(
      r,
      {":8:1: error: 'Sendable' is built in: a type is Sendable by what it "
       "holds, and cannot be implemented (a class whose 'shared' links stay "
       "inside it cannot say so yet)",
       ":10:1: error: struct 'Mine' cannot opt out of 'Hashable': a type "
       "implements it only by saying so, so there is nothing to opt out of",
       ":19:11: error: 'shared view Node' does not implement trait 'Sendable', "
       "which 'need' requires of 'T': a 'shared' reference is aliased on its "
       "own thread",
       ":20:11: error: 'Job' does not implement trait 'Sendable', which "
       "'need' requires of 'T': field 'cache' is 'shared view Cache': a "
       "'shared' "
       "reference is aliased on its own thread",
       ":21:11: error: '() -> int' does not implement trait 'Sendable', which "
       "'need' requires of 'T': it is a function value, whose captures are not "
       "known",
       ":22:11: error: 'Obj' does not implement trait 'Sendable', which 'need' "
       "requires of 'T': it is an 'Obj', which may be any class",
       ":23:11: error: 'List<shared view Node>' does not implement trait "
       "'Sendable', which 'need' requires of 'T': field '__items' holds "
       "'shared view Node'",
       ":24:11: error: '(int, shared view Node)' does not implement trait "
       "'Sendable', which 'need' requires of 'T': element '.1' is 'shared view "
       "Node'"});
}

// A template is checked once against its bounds (#373): what it sends, makes
// `atomic` or `mutex`, returns from an `async fn` or gives to a
// template that needs it is a `T is Sendable`, the template's or its `impl`
// block's.
TEST(Traits, ATemplateSendsWhatItsBoundsSay) {
  auto r = semaCheck(R"(import ::collections as cl;
fn need<T is Sendable>(x: view T) -> int { return 1; }
async fn total<T is Sendable>(xs: cl::List<T>) -> int { return xs.len(); }
fn publish<T is Sendable>(x: T) -> atomic T { return move x; }
async fn eat<T>(x: T) -> int { return 1; }
async fn back<T>(x: T) -> T { return move x; }
fn relay<T>(x: T) -> int { return await eat(move x); }
fn freeze<T>(x: T) -> int { let f: atomic T = move x; return 1; }
fn cell<T>(x: T) -> int { let c: mutex T = move x; return 1; }
fn ask<T>(x: view T) -> int { return need(x); }
fn list<T>(xs: cl::List<T>) -> int { return await total(move xs); }
fn fine<T is Sendable>(x: T) -> int { return await eat(move x) + need(1); }
struct Box<T> { v: T; }
impl Box<T is Sendable> {
  fn send(x: T) -> int { return await eat(move x); }
}
impl Box<U> {
  fn leak(x: U) -> int { return await eat(move x); }
}
fn main() -> int { return fine(1); }
)");
  EXPECT_EQ(r.ErrorCount, 7) << r.Diagnostics;
  expectAll(
      r,
      {":6:1: error: 'T' is not 'Sendable': declare 'T is Sendable' to "
       "return it from an 'async fn'",
       ":7:45: error: 'T' is not 'Sendable': declare 'T is Sendable' to send "
       "it to a task",
       ":8:29: error: 'T' is not 'Sendable': declare 'T is Sendable' to make "
       "it 'atomic'",
       ":9:27: error: 'T' is not 'Sendable': declare 'T is Sendable' to make "
       "it 'mutex'",
       ":10:38: error: 'T' is not 'Sendable': declare 'T is Sendable' for "
       "'need', which needs it",
       ":11:51: error: 'T' is not 'Sendable': declare 'T is Sendable' for "
       "'total', which needs it",
       ":18:43: error: 'U' is not 'Sendable': declare 'U is Sendable' to send "
       "it to a task"});
}

// A generic type's async method returns its `T` in every instance, so an
// instance whose argument does not cross is refused with the block that
// lets the others have the method: a conditional `impl` bounded `Sendable`.
TEST(Traits, AnAsyncMethodOfTheSendableInstances) {
  auto bad = semaCheck(R"(class Node { id: int; }
class Cell<T is Copyable> {
  v: T;
  async view fn later() -> T { return self.v; }
}
impl Cell<T> { fn __init__(v: T) { self.v = v; } }
fn main() -> int {
  let n: shared view Node = Node(4);
  let b = Cell<shared view Node>(n);
  return b.v.id;
}
)");
  EXPECT_EQ(bad.ErrorCount, 1) << bad.Diagnostics;
  expectAll(
      bad,
      {":4:3: error: the result of 'async fn' 'later' (a 'shared view Node') "
       "cannot cross to the task's awaiter: a 'shared' reference is "
       "aliased on its own thread; put the method in an 'impl Cell<...>' "
       "block that bounds the parameter 'Sendable', which only the "
       "instances that meet the bound have"});
  auto good = semaCheck(R"(class Node { id: int; }
class Cell<T is Copyable> {
  v: T;
  view fn now() -> T { return self.v; }
}
impl Cell<T> { fn __init__(v: T) { self.v = v; } }
impl Cell<T is Sendable> {
  async view fn later() -> T { return self.v; }
}
fn main() -> int {
  let n: shared view Node = Node(4);
  let b = Cell<shared view Node>(n);
  let i = Cell<int>(3);
  return b.now().id + await i.later() - 7;
}
)");
  EXPECT_TRUE(good.Ok) << good.Diagnostics;
}

// An async method's result is send-checked against what its type holds,
// which is known once the module's classes are: the order of the
// declarations does not matter.  The hint is for an instance a bound would
// keep the method from.
TEST(Traits, AnAsyncMethodsResultIsCheckedOnceTypesAreWhole) {
  auto r = semaCheck(R"(class Node { v: int; }
class A { n: int; async view fn mk() -> Job { return Job(Node(self.n)); } }
class Job { s: shared view Node; }
struct Cell<T> { n: int; }
impl Cell<T is Sendable> { async view fn bad() -> Obj? { return None; } }
struct Wrap<T> { v: T; }
impl Wrap<T> { async view fn get() -> T { return self.v; } }
class Late { c: Cell<int>?; w: Wrap<shared view Node>?; }
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 3) << r.Diagnostics;
  expectAll(
      r,
      {":2:19: error: the result of 'async fn' 'mk' (a 'Job') cannot "
       "cross to the task's awaiter: field 's' is 'shared view Node'",
       ":5:28: error: the result of 'async fn' 'bad' (an 'Obj?') cannot cross "
       "to the task's awaiter: it is an 'Obj', which may be any class\n",
       ":7:16: error: the result of 'async fn' 'get' (a 'shared view Node') "
       "cannot "
       "cross to the task's awaiter: a 'shared' reference is aliased on its "
       "own thread; put the method in an 'impl Wrap<...>' block"});
}

// Asking whether a type is Sendable sends nothing: a class a bound was
// asked about is not one the program sends, and its subclasses are not
// checked as if it were.  A type that holds itself is judged once.
TEST(Traits, AskingWhetherATypeIsSendableSendsNothing) {
  auto r = semaCheck(R"(class Node { v: int; }
class Base { s: shared view Node; }
class Der extn Base { k: int; }
struct Box<T> { v: T; }
impl Box<T is Sendable> { view fn f() -> int { return 1; } }
class Many<T> { one: T?; }
struct Rec { kids: Many<Rec>; n: int; }
enum Tree { Leaf, Fork(kids: Many<Tree>) }
fn need<T is Sendable>(x: view T) -> int { return 1; }
fn main() -> int {
  let b: Box<Base>? = None;
  let r = Rec(Many<Rec>(None), 1);
  return need(r) + need(Tree::Leaf) - 2;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// What an `impl TRAIT for` block of a template may not say is an error at
// the block, whether or not the template is ever instantiated.
TEST(Traits, ATemplatesImplBlockIsCheckedWhereItIsWritten) {
  auto r = semaCheck(R"(struct Box<T> { v: T; }
impl !Sendable for Box<T>;
class Cell<T> { n: int; }
impl !Hashable for Cell<T>;
struct B<T> { v: T; }
impl Sendable for B<T>;
impl Copyable for B<T>;
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 3) << r.Diagnostics;
  expectAll(r, {":4:1: error: class 'Cell<T>' cannot opt out of 'Hashable': "
                "a type implements it only by saying so, so there is nothing "
                "to opt out of",
                ":6:1: error: 'Sendable' is built in",
                ":7:1: error: 'Copyable' is built in"});
}

// A template that copies its `T` into a task needs `T is Copyable`, as one
// that copies it anywhere else does.
TEST(Traits, ATemplateThatCopiesIntoATask) {
  auto r = semaCheck(R"(async fn eat<U>(y: U) -> int { return 1; }
fn pass<T>(x: T) -> int { return await eat(x); }
fn main() -> int { return pass(1) - 1; }
)");
  EXPECT_EQ(r.ErrorCount, 1) << r.Diagnostics;
  expectAll(r, {":2:44: error: 'T' is not 'Copyable': declare 'T is Copyable' "
                "to copy it into a task"});
}

// `Showable` was `Show` through 0.3: the old name is an error that names
// the new one, in a bound (a template's or a block's) and in an `impl ...
// for` block, unless the program declares a trait or a type of that name
// itself.
TEST(Traits, TheOldNameOfShowable) {
  auto r = semaCheck(R"(class A { n: int; }
struct P { x: int; }
fn show<T is Show>(v: view T) -> Str { return v.toString(); }
fn both<T is Hashable & Show>(v: view T) -> Str { return v.toString(); }
fn ok<T is Showable>(v: view T) -> Str { return v.toString(); }
impl Show for P { view fn text() -> Str { return "p"; } }
class Box<T> { v: T; }
impl Box<T is Show> { view fn text() -> Str { return "b"; } }
impl Box<T is Hashable & Show<int>> { view fn more() -> Str { return "c"; } }
fn main() -> int { return ok(A(1)).len(); }
)");
  EXPECT_EQ(r.ErrorCount, 5) << r.Diagnostics;
  for (const char *at : {":3:14:", ":4:25:", ":6:1:", ":8:15:", ":9:26:"})
    EXPECT_NE(r.Diagnostics.find(std::string(at) +
                                 " error: 'Show' is now 'Showable'\n"),
              std::string::npos)
        << at << "\n"
        << r.Diagnostics;
  auto own = semaCheck(R"(trait Show { view fn text() -> Str; }
class A { n: int; }
impl Show for A { view fn text() -> Str { return "a"; } }
fn t<T is Show>(v: view T) -> Str { return v.text(); }
fn main() -> int { return t(A(1)).len(); }
)");
  EXPECT_TRUE(own.Ok) << own.Diagnostics;
  // A type of the program's own named `Show`, a template too, is no trait,
  // in a template's bounds and in a block's; a trait of the program's own
  // of that name is one in both.
  for (const char *decl :
       {"class Show { n: int; }", "class Show<T> { v: T; }",
        "struct Show<T> { v: T; }", "enum Show<T> { One(value: T), Zero }",
        "trait Show { view fn text() -> Str; }"}) {
    const bool trait = std::string(decl).starts_with("trait");
    auto ty = semaCheck(std::string(decl) + R"(
fn t<T is Show>(v: view T) -> int { return 0; }
class Box<T> { v: T; }
impl Box<T is Show> { view fn n() -> int { return 1; } }
fn main() -> int { return 0; }
)");
    EXPECT_EQ(ty.ErrorCount, trait ? 0 : 2) << decl << "\n" << ty.Diagnostics;
    for (const char *at : {":2:11:", ":4:15:"})
      EXPECT_EQ(ty.Diagnostics.find(std::string(at) +
                                    " error: 'Show' is not a trait\n") !=
                    std::string::npos,
                !trait)
          << decl << "\n"
          << ty.Diagnostics;
    EXPECT_EQ(ty.Diagnostics.find("is now"), std::string::npos)
        << decl << "\n"
        << ty.Diagnostics;
  }
}

TEST(Traits, DeclarationsAreChecked) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
trait Named { fn x(); }
trait Shape { fn __init__(); fn area() -> int; fn area() -> int; }
trait Bad { fn f() -> Nope; }
class Showable;
class Named;
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"redefinition of trait 'Named'",
                "a trait cannot require '__init__'",
                "duplicate method 'area' in trait 'Shape'",
                "method 'f' of trait 'Bad' has unknown class type 'Nope'",
                "'Showable' is a builtin trait and cannot be redeclared",
                "'Named' is already declared as a trait"});
}

// An `impl` block must give the class each required method with the
// trait's signature (`view fn` and modes included), and nothing else.
TEST(Traits, ImplsAreChecked) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
trait Into<T> { view fn into() -> T; }
class A { n: int; view fn name() -> int { return 1; } }
impl A { fn __init__() { self.n = 0; } }
impl Named for A;
impl Into<int> for A {
  fn into() -> int { return 1; }
  fn extra() {}
  static fn make() -> A { return A(); }
}
class C { n: int; }
impl C { fn __init__() { self.n = 0; } }
impl Named for C;
impl Into for C;
impl Showable for C;
impl Nope for C;
impl Str for C;
impl Named for int;
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"'view fn name() -> int' of class 'A' does not match 'view fn "
                "name() -> Str' of trait 'Named'",
                "'fn into() -> int' of class 'A' does not match 'view fn "
                "into() -> int' of trait 'Into<int>'",
                "'extra' is not a method of trait 'Into<int>'",
                "'make' is not a method of trait 'Into<int>'",
                "class 'C' does not implement 'view fn name() -> Str' of trait "
                "'Named'",
                "trait 'Into' expects 1 type argument(s), got 0",
                "class 'C' already implements 'Showable' (through 'Obj')",
                "unknown trait 'Nope'", "'Str' is not a trait",
                "'int' is a built-in type"});
}

// A requirement's parameters follow a function's rules (findings 63 and
// new-F1b-1): distinct names, none naming a type.  It has no body, so a
// function of the module may name one, as for a native function.  Each
// error is reported once, at the requirement.
TEST(Traits, RequirementParametersAreChecked) {
  auto r = semaCheck(R"(trait T { fn m(x: int, x: int); }
trait U { fn n(u8: int); }
class A;
trait V { view fn k(a: int, Str: int) -> int; fn j(A: int); }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 4) << r.Diagnostics;
  expectAll(r, {"1:24: error: duplicate parameter 'x' in method 'm' of trait "
                "'T'",
                "2:16: error: 'u8' is a type name and cannot be used as a "
                "parameter name",
                "4:29: error: 'Str' is a type name and cannot be used as a "
                "parameter name",
                "4:52: error: 'A' is a type name and cannot be used as a "
                "parameter name"});

  auto ok = semaCheck(R"(trait T { fn m(x: int, y: int) -> int; fn n(f: int); }
class A { view fn z() -> int { return 0; } }
impl A {
  fn m(x: int, y: int) -> int { return x + y; }
  fn n(v: int) {}
}
impl T for A;
fn f() {}
fn main() -> int { return A().m(1, 2); }
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  EXPECT_EQ(ok.ErrorCount, 0) << ok.Diagnostics;
}

// A requirement that names `Self` or a type parameter of its trait is what
// each implementation makes it, as a generic function's signature is for
// each instance: a template whose parameter is bounded (`view Other<Q>` of
// an `Other<W is Copyable>`, `cl::HashMap<K, int>`, `cl::HashSet<Self>`) and
// a cell (`atomic Q`) are accepted with no implementation, and with one
// that meets them.  Base resolved each with `Obj` for `Self` and the
// parameters, and refused the trait for what `Obj` cannot be (`'Obj' does
// not implement trait 'Copyable', which 'Other' requires of 'W'`).
TEST(Traits, ARequirementNamingSelfOrAParameterIsEachImplementations) {
  struct Case {
    const char *Trait;
    const char *Impl;    // meets it
    const char *Generic; // the same signature in a generic function
  };
  const std::vector<Case> cases = {
      {"trait Conv<Q> { view fn cv(o: view Other<Q>) -> int; }",
       "impl Conv<int> for C { view fn cv(o: view Other<int>) -> int { "
       "return o.w; } }",
       "fn g<Q is Copyable>(o: view Other<Q>) -> int { return 0; }"},
      {"trait Same { view fn same(o: view Other<Self>) -> int; }",
       "impl Same for S { view fn same(o: view Other<S>) -> int { return 1; "
       "} }",
       "fn g<Q is Copyable>(o: view Other<Q>) -> int { return 0; }"},
      {"trait Keyed { view fn peers() -> cl::HashSet<Self>; }",
       "impl Keyed for Key { view fn peers() -> cl::HashSet<Key> { return "
       "cl::HashSet<Key>(); } }",
       "fn g<Q is Hashable>() -> cl::HashSet<Q> { return cl::HashSet<Q>(); }"},
      {"trait Index<K> { view fn table() -> cl::HashMap<K, int>; }",
       "impl Index<int> for C { view fn table() -> cl::HashMap<int, int> { "
       "return cl::HashMap<int, int>(); } }",
       "fn g<K>(m: view cl::HashMap<K, int>) -> int { return 0; }"},
      {"trait Index<K> { view fn count(m: view cl::HashMap<K, int>) -> int; }",
       "impl Index<int> for C { view fn count(m: view cl::HashMap<int, int>) "
       "-> int { return 2; } }",
       "fn g<K>(m: view cl::HashMap<K, int>) -> int { return 0; }"},
      {"trait Conv<Q> { view fn cv(o: atomic Q) -> int; }",
       "impl Conv<int> for C { view fn cv(o: atomic int) -> int { return 3; "
       "} }",
       "fn g<Q>(o: atomic Q) -> int { return 0; }"},
      {"trait Conv<Q> { view fn cv(o: shared view Q, p: Q?) -> (Q, Self); }",
       "impl Conv<Node> for C { view fn cv(o: shared view Node, p: Node?) -> "
       "(Node, C) { return (Node(1), C(2)); } }",
       "fn g<Q>(o: shared view Q, p: Q?) -> int { return 0; }"},
      {"trait Mk<Q> { view fn make(o: view Other<Q>) -> Q ! Nf | "
       "err::Status; }",
       "impl Mk<int> for C { view fn make(o: view Other<int>) -> int ! "
       "err::Status | Nf { return o.w; } }",
       "fn g<Q is Copyable>(o: view Other<Q>) -> int ! err::Status | Nf { "
       "return 0; }"},
      {"trait Mk<Q> { view fn make() -> Q ! err::Status; }",
       "impl Mk<int> for C { view fn make() -> int ! err::Status { return 1; "
       "} }",
       "fn g<Q>(q: Q) -> Q ! err::Status { return q; }"},
  };
  const std::string decls = R"(import ::collections as cl;
import ::error as err;
class Other<W is Copyable> { w: W; }
class Node { n: int; }
class C { n: int; }
struct S { n: int; }
class Key {
  n: int;
  view fn equals(other: Obj) -> bool {
    match other { k: view Key { return k.n == self.n; } _ { return False; } }
  }
}
impl Hashable for Key { view fn hash() -> int { return self.n; } }
class Nf;
impl Nf { view fn message() -> Str { return "Nf"; } }
impl Raisable for Nf;
)";
  for (const Case &c : cases)
    for (const std::string &rest :
         {std::string(), std::string(c.Impl), std::string(c.Generic)}) {
      std::string program = decls;
      program.append(c.Trait).append("\n").append(rest).append(
          "\nfn main() -> int { return 0; }\n");
      auto r = semaCheck(program);
      EXPECT_TRUE(r.Ok) << program << r.Diagnostics;
      EXPECT_EQ(r.ErrorCount, 0u) << program << r.Diagnostics;
    }
}

// An implementation whose `Self` or trait arguments break a requirement's
// signature is an error at its block, with the types it gives: one for
// each block, and one for each instance of a template's block, which says
// which instance it is.
TEST(Traits, ARequirementAnImplementationBreaksIsTheBlocksError) {
  auto r = semaCheck(R"(class Other<W is Copyable> { w: W; }
class Node { n: int; } struct P { n: int; } struct Q2 { n: int; }
trait Conv<Q> { view fn cv(o: view Other<Q>) -> int; }
trait Cell<Q> { view fn get(o: atomic Q) -> int; }
class C { n: int; }
class D { n: int; }
impl Conv<Node> for C { view fn cv(o: int) -> int { return 1; } }
impl Conv<int> for D { view fn cv(o: view Other<int>) -> int { return 1; } }
impl Cell<P> for C { view fn get(o: int) -> int { return 1; } }
impl Cell<Q2> for D { view fn get(o: int) -> int { return 1; } }
class Bx<T> { v: T; }
impl Cell<T> for Bx<T> { view fn get(o: atomic int) -> int { return 1; } }
fn main() -> int {
  let a = Bx<int>(1);
  let b = Bx<P>(P(1));
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  const std::string copy = "'Node' does not implement trait 'Copyable', which "
                           "'Other' requires of 'W': a unique reference, a "
                           "'Str' or a future is move-only\n";
  const std::string cell = "'atomic' qualifies a reference; '";
  EXPECT_EQ(countOf(r.Diagnostics, ":7:1: error: " + copy), 1u)
      << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, copy), 1u) << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, cell), 3u) << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ":9:1: error: " + cell + "P' is a value"),
            1u)
      << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ":10:1: error: " + cell + "Q2' is a value"),
            1u)
      << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ":12:1: error: " + cell + "P' is a value"),
            1u)
      << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ":15:11: note: in instantiation of "
                                   "'Bx<P>' requested here"),
            1u)
      << r.Diagnostics;
  // Nothing wrong at the trait: each error notes the part of the
  // requirement it is in, with the block's arguments, there.
  EXPECT_EQ(countOf(r.Diagnostics, ".pkn:3:"), 1u) << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ":3:28: note: in parameter 'o' of method "
                                   "'cv' of trait 'Conv<Node>'\n"),
            1u)
      << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ".pkn:4:"), 3u) << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ":4:29: note: in parameter 'o' of method "
                                   "'get' of trait 'Cell<P>'\n"),
            2u)
      << r.Diagnostics;
  // The instance's block: its error, then the requirement, then the
  // instance.
  const size_t inBx = r.Diagnostics.find(":12:1: error: ");
  const size_t inGet =
      r.Diagnostics.find(":4:29: note: in parameter 'o' of method 'get'", inBx);
  const size_t inInst = r.Diagnostics.find(":15:11: note: ", inGet);
  EXPECT_NE(inBx, std::string::npos) << r.Diagnostics;
  EXPECT_NE(inGet, std::string::npos) << r.Diagnostics;
  EXPECT_NE(inInst, std::string::npos) << r.Diagnostics;
}

// What a block's arguments make wrong in a requirement is the block's, at
// it, a result's error included, and each error notes where the
// requirement writes the part it is in: two blocks of one trait are two
// errors, and two requirements one block breaks are two, each with its own
// note.  Base reported a result's error at the requirement, with nothing
// saying which block it was for.  A method the block does not write is no
// error of its own then: no method meets a requirement that is wrong
// (#512).
TEST(Traits, ARequirementsPartABlockBreaksIsNotedForTheBlock) {
  auto r = semaCheck(R"(import ::collections as cl;
import ::error as err;
class Other<W is Copyable> { w: W; }
class Node { n: int; }
trait R<A> { view fn r() -> Other<A> ! err::Status; }
trait Conv<Q> { view fn cv(o: view Other<Q>) -> int; view fn dv() -> cl::HashSet<Q>; }
class C { n: int; }
class D { n: int; }
impl R<atomic int> for C;
impl R<atomic bool> for D;
impl Conv<Node> for C;
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, "does not implement 'view fn"), 0u)
      << r.Diagnostics;
  const std::string cell = "error: 'atomic ";
  const std::string moveOnly =
      "' does not implement trait 'Copyable', which 'Other' requires of 'W': "
      "an 'atomic' cell is move-only: it is the storage it names, so a copy "
      "would be a second cell\n";
  EXPECT_EQ(countOf(r.Diagnostics, ":9:1: " + cell + "int" + moveOnly), 1u)
      << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ":10:1: " + cell + "bool" + moveOnly), 1u)
      << r.Diagnostics;
  for (const char *note :
       {":5:29: note: in the result of method 'r' of trait 'R<atomic int>'\n",
        ":5:29: note: in the result of method 'r' of trait 'R<atomic "
        "bool>'\n",
        ":11:1: error: 'Node' does not implement trait 'Copyable', which "
        "'Other' requires of 'W': a unique reference, a 'Str' or a future is "
        "move-only\n",
        ":6:28: note: in parameter 'o' of method 'cv' of trait 'Conv<Node>'\n",
        ":11:1: error: 'Node' does not implement trait 'Hashable', which "
        "'cl::HashSet' requires of 'K'\n",
        ":6:70: note: in the result of method 'dv' of trait 'Conv<Node>'\n"}) {
    EXPECT_EQ(countOf(r.Diagnostics, note), 1u) << note << r.Diagnostics;
  }
  EXPECT_EQ(countOf(r.Diagnostics, ":5:29: error"), 0u) << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ".pkn:6:"), 2u) << r.Diagnostics;
}

// A requirement wrong for every implementation is the trait's error, once,
// where the requirement writes it and as it writes it: a block of the trait
// gets no copy (#511), and no "does not implement" for a method no
// signature could meet, whether the check failed at once or waited for the
// blocks (#512), and a call through a bound of it is a follow-on.
TEST(Traits, ARequirementWrongForEveryBlockIsTheTraitsErrorOnce) {
  const std::string raisable =
      "' does not implement trait 'Raisable': declare it 'class Node is "
      "Raisable', and add 'view fn message() -> Str' in an 'impl Node' "
      "block\n";
  struct Case {
    const char *Program;
    std::string Errors;
  };
  const Case cases[] = {
      {R"(class Node;
trait Src { view fn read() -> int ! Node; }
class C;
impl Src for C { view fn read() -> int { return 1; } }
class D;
impl Src for D;
fn main() -> int { return 0; }
)",
       ":2:37: error: 'Node' in 'int ! Node" + raisable},
      {R"(class Node;
trait R<U> { view fn r() -> U ! Node; }
class C;
impl R<int> for C { view fn r() -> int => 1; }
class D;
impl R<bool> for D { view fn r() -> bool => True; }
fn main() -> int { return 0; }
)",
       ":2:33: error: 'Node' in 'U ! Node" + raisable},
      // A call through a bound of it is a follow-on.
      {R"(class Node;
trait Src { view fn read() -> int ! Node; }
class C is Src { view fn read() -> int => 1; }
fn use<T is Src>(t: view T) -> int { return try t.read(); }
fn main() -> int { return use(C()) + use(C()); }
)",
       ":2:37: error: 'Node' in 'int ! Node" + raisable},
      {R"(class Node { v: int; }
class Other<W is Copyable> { w: W; }
trait Conv<Q> { view fn cv(o: view Other<Node>) -> Q; }
class C;
impl Conv<int> for C;
class D;
impl Conv<bool> for D;
fn main() -> int { return 0; }
)",
       ":3:28: error: 'Node' does not implement trait 'Copyable', which "
       "'Other' requires of 'W': a unique reference, a 'Str' or a future is "
       "move-only\n"},
      {R"(class Node { v: int; }
class Other<W is Copyable> { w: W; }
trait Conv { view fn cv(o: view Other<Node>) -> int; }
class C;
impl Conv for C;
fn main() -> int { return 0; }
)",
       ":3:25: error: 'Node' does not implement trait 'Copyable', which "
       "'Other' requires of 'W': a unique reference, a 'Str' or a future is "
       "move-only\n"},
  };
  for (const Case &c : cases) {
    auto r = semaCheck(c.Program);
    EXPECT_EQ(errorsAndNotes(r.Diagnostics), c.Errors) << c.Program;
  }
}

// A call through a bound is the requirement as the receiver's block meets
// it, which that block resolved and reported: the calls report nothing of
// it, two calls in one instance included, which reported it twice under one
// note and stopped the compiler (#512).
TEST(Traits, ACallThroughABoundReportsNothingOfItsRequirement) {
  auto r = semaCheck(R"(import ::collections as cl;
trait Keyed { view fn peers() -> cl::HashSet<Self>; }
class C;
impl Keyed for C {
  view fn peers() -> cl::HashSet<C> { return cl::HashSet<C>(); }
}
fn use<T is Keyed>(t: view T) -> int {
  let p = t.peers();
  let q = t.peers();
  return 0;
}
fn main() -> int { return use(C()); }
)");
  const std::string hashable = "error: 'C' does not implement trait "
                               "'Hashable', which 'cl::HashSet' requires of "
                               "'K'\n";
  EXPECT_EQ(errorsAndNotes(r.Diagnostics),
            ":5:3: " + hashable + ":4:1: " + hashable +
                ":2:34: note: in the result of method 'peers' of trait "
                "'Keyed'\n:5:46: " +
                hashable)
      << r.Diagnostics;

  // The same through an `is` list and through a generic block's instance.
  auto s = semaCheck(R"(import ::collections as cl;
trait Keyed { view fn peers() -> cl::HashSet<Self>; }
struct S is Keyed { n: int; }
impl S { view fn peers() -> cl::HashSet<S> { return cl::HashSet<S>(); } }
fn need<T is Keyed>(t: view T) -> int { let p = t.peers(); return 0; }
class Bx<T> { v: T; }
impl Keyed for Bx<T> { view fn peers() -> cl::HashSet<Bx<T>> { return cl::HashSet<Bx<T>>(); } }
fn main() -> int { return need(S(1)) + need(S(2)) + need(Bx<int>(1)) + need(Bx<int>(2)); }
)");
  EXPECT_EQ(s.Diagnostics.find("of 'need<"), std::string::npos)
      << s.Diagnostics;
  EXPECT_EQ(countOf(s.Diagnostics, "error:"), 6u) << s.Diagnostics;

  // A subclass's call, by its superclass's block.
  auto sub = semaCheck(R"(import ::collections as cl;
trait Keyed { view fn peers() -> cl::HashSet<Self>; }
class Base;
impl Keyed for Base { view fn peers() -> cl::HashSet<Base> { return cl::HashSet<Base>(); } }
class Sub extn Base;
fn use<T is Keyed>(t: view T) -> int { let p = t.peers(); return 0; }
fn main() -> int { return use(Sub()); }
)");
  EXPECT_EQ(sub.Diagnostics.find("'Sub'"), std::string::npos)
      << sub.Diagnostics;
  EXPECT_EQ(countOf(sub.Diagnostics, "error:"), 3u) << sub.Diagnostics;

  // And a trait wrong at once: its error alone, for every call.
  auto wrong = semaCheck(R"(trait Keyed { view fn peers() -> Nope; }
class C;
impl Keyed for C { view fn peers() -> int => 1; }
fn use<T is Keyed>(t: view T) -> int { let p = t.peers(); let q = t.peers(); return 0; }
fn main() -> int { return use(C()); }
)");
  EXPECT_EQ(errorsAndNotes(wrong.Diagnostics),
            ":1:15: error: method 'peers' of trait 'Keyed' has unknown class "
            "type 'Nope'\n")
      << wrong.Diagnostics;
}

// An instance a block fails is dropped: its other blocks are not checked,
// of a class, a struct or an enum, a block or an `is` entry.  (An enum's
// `is` entries are compared together, before the blocks.)
TEST(Traits, AnInstanceABlockFailsHasNoOtherBlockChecked) {
  auto r = semaCheck(R"(trait A { view fn a() -> int; }
trait B { view fn b() -> int; }
struct Sx<T> is A & B { v: T; }
impl Sx<T> { view fn a() -> T? => None; view fn b() -> T? => None; }
enum Ex<T> is A & B { P(v: T), Q }
impl Ex<T> { view fn a() -> T? => None; view fn b() -> T? => None; }
class Gx<T> { v: T; }
impl A for Gx<T> { view fn a() -> T? => None; }
impl B for Gx<T> { view fn b() -> T? => None; }
struct Hx<T> { v: T; }
impl A for Hx<T> { view fn a() -> T? => None; }
impl B for Hx<T> { view fn b() -> T? => None; }
enum Fx<T> { P(v: T), Q }
impl A for Fx<T> { view fn a() -> T? => None; }
impl B for Fx<T> { view fn b() -> T? => None; }
class Holder { s: Sx<Str>?; e: Ex<Str>?; g: Gx<Str>?; h: Hx<Str>?; f: Fx<Str>?; }
fn main() -> int { return 0; }
)");
  const auto at = [](const char *where, const char *kind, const char *type,
                     const char *note) {
    return std::string(where) + ": error: 'view fn a() -> Str?' of " + kind +
           " '" + type + "' does not match 'view fn a() -> int' of trait " +
           "'A'\n:16:" + note + ": note: in instantiation of '" + type +
           "' requested here\n";
  };
  const std::string ex = "' requested here\n";
  EXPECT_EQ(errorsAndNotes(r.Diagnostics),
            ":5:15: error: 'Ex<Str>' is 'A' but its 'view fn a() -> Str?' "
            "does not match 'view fn a() -> int'\n"
            ":16:29: note: in instantiation of 'Ex<Str>" +
                ex +
                ":5:19: error: 'Ex<Str>' is 'B' but its 'view fn b() -> "
                "Str?' does not match 'view fn b() -> int'\n"
                ":16:29: note: in instantiation of 'Ex<Str>" +
                ex + at(":4:14", "struct", "Sx<Str>", "16") +
                at(":8:20", "class", "Gx<Str>", "42") +
                at(":11:20", "struct", "Hx<Str>", "55") +
                at(":14:20", "enum", "Fx<Str>", "68"))
      << r.Diagnostics;
}

// A method whose signature is refused is that error alone: the trait it
// would meet does not say the type lacks it (#556), in an `is` list or a
// block, of the type or a superclass.
TEST(Traits, ARefusedMethodIsNotMissingFromItsTrait) {
  struct Case {
    const char *Program;
    const char *Errors;
  };
  const Case cases[] = {
      {R"(class _P is Raisable { view fn message() -> Str => "p"; }
trait Src { view fn read() -> Str ! _P; }
class K is Src { view fn read() -> Str ! _P => "k"; }
class L;
impl Src for L { view fn read() -> Str ! _P => "l"; }
fn main() -> int { return 0; }
)",
       ":3:18: error: method 'read' of 'K' is public but its error set names "
       "the private type '_P'; make the method private or the type public\n"
       ":5:18: error: method 'read' of 'L' is public but its error set names "
       "the private type '_P'; make the method private or the type public\n"},
      {R"(trait Src { view fn get() -> int; view fn put(q: int) -> int; }
class K is Src {
  view fn get() -> Nope => 1;
  view fn put(self: int) -> int => 1;
}
fn main() -> int { return 0; }
)",
       ":3:3: error: method 'get' in 'K' has unknown class type 'Nope'\n"
       ":4:15: error: 'self' cannot be used as a parameter name of method "
       "'put' in class 'K'; it is the implicit receiver\n"},
      {R"(class _Q { n: int; }
trait Src { view fn get() -> int; view fn put(q: int) -> int; }
class Base { view fn get() -> _Q => _Q(1); }
class Sub extn Base is Src { view fn put(q: _Q) -> int => 1; }
struct S is Src { n: int; }
impl S { view fn get() -> Nope => 1; view fn put(q: int) -> int => 1; }
fn main() -> int { return 0; }
)",
       ":3:14: error: method 'get' of 'Base' is public but its result names "
       "the private type '_Q'; make the method private or the type public\n"
       ":4:30: error: method 'put' of 'Sub' is public but parameter 'q' "
       "names the private type '_Q'; make the method private or the type "
       "public\n"
       ":6:10: error: method 'get' in 'S' has unknown class type 'Nope'\n"},
      // A refused override: the superclass's method does not stand in for
      // it, for the class or one below it.  A method that overrides a
      // refused one is the type's own.
      {R"(trait Src { view fn read() -> int; }
class Base { view fn read() -> Str => "b"; }
class Sub extn Base is Src { view fn read() -> Nope => 1; }
class Base2 { view fn read() -> Nope => 1; }
class Sub2 extn Base2 is Src { view fn read() -> Str => "s"; }
class Mid extn Base { view fn read() -> Nope => 1; }
class Low extn Mid is Src { view fn other() -> int => 1; }
fn main() -> int { return 0; }
)",
       ":3:30: error: method 'read' in 'Sub' has unknown class type 'Nope'\n"
       ":4:15: error: method 'read' in 'Base2' has unknown class type 'Nope'\n"
       ":6:23: error: method 'read' in 'Mid' has unknown class type 'Nope'\n"
       ":5:32: error: 'view fn read() -> Str' of class 'Sub2' does not match "
       "'view fn read() -> int' of trait 'Src'\n"},
  };
  for (const Case &c : cases) {
    auto r = semaCheck(c.Program);
    EXPECT_EQ(errorsAndNotes(r.Diagnostics), c.Errors) << c.Program;
  }
}

// Two members of a requirement's error set that a block's arguments make
// one are the block's error, at it, with a note where the requirement
// writes its result; a block whose arguments keep them apart meets the
// requirement, its set in any order.
TEST(Traits, AnErrorSetABlockMakesWrongIsTheBlocksError) {
  auto r = semaCheck(R"(class V<T> { v: T; }
impl V<T> { view fn message() -> Str { return "V"; } }
impl Raisable for V<T>;
trait Two<Q> { view fn t() -> int ! V<int> | V<Q>; }
class C { n: int; }
class D { n: int; }
impl Two<int> for C;
impl Two<bool> for D { view fn t() -> int ! V<bool> | V<int> { return 1; } }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  for (const char *line :
       {":7:1: error: 'V<int>' is named twice in 'int ! V<int> | V<int>'\n",
        ":4:31: note: in the result of method 't' of trait 'Two<int>'\n"}) {
    EXPECT_EQ(countOf(r.Diagnostics, line), 1u) << line << r.Diagnostics;
  }
}

// So is any other error a block's arguments make in an error's member, of
// one error or of a set: a bound of the member's own template it breaks,
// or a member that is not Raisable.  Each was reported at the trait's
// member, as a success's part is not, and once for two blocks with the
// same arguments, or, a member not Raisable, twice at one place, which a
// debug build aborted on.
TEST(Traits, AnErrorMemberABlockMakesWrongIsTheBlocksError) {
  const std::string decls = R"(class A;
impl A { view fn message() -> Str { return "A"; } }
impl Raisable for A;
class V<T is Copyable> { v: T; }
impl V<T> { view fn message() -> Str { return "V"; } }
impl Raisable for V<T>;
class W<T> { v: T; }
class Node { n: int; }
class C { n: int; }
class D { n: int; }
)";
  const std::string copy = "error: 'Node' does not implement trait 'Copyable', "
                           "which 'V' requires of 'T': a unique reference, a "
                           "'Str' or a future is move-only\n";
  struct Case {
    const char *Trait;
    const char *Arg;
    std::string Error;
  };
  const Case cases[] = {
      {"trait Two<Q> { view fn t() -> int ! A | V<Q>; }", "Node", copy},
      {"trait Two<Q> { view fn t() -> int ! V<Q>; }", "Node", copy},
      {"trait Two<Q> { view fn t() -> int ! A | W<Q>; }", "int",
       "error: 'W<int>' in 'int ! A | W<int>' does not implement trait "
       "'Raisable'\n"},
  };
  for (const Case &c : cases) {
    const std::string src = decls + c.Trait + "\nimpl Two<" + c.Arg +
                            "> for C;\nimpl Two<" + c.Arg +
                            "> for D;\nfn main() -> int { return 0; }\n";
    auto r = semaCheck(src);
    EXPECT_FALSE(r.Ok) << c.Trait;
    // At each block, each noted at the requirement's result; nothing else
    // on the trait's line.
    EXPECT_EQ(countOf(r.Diagnostics, ":12:1: " + c.Error), 1u)
        << c.Trait << r.Diagnostics;
    EXPECT_EQ(countOf(r.Diagnostics, ":13:1: " + c.Error), 1u)
        << c.Trait << r.Diagnostics;
    const std::string note = std::string(":11:31: note: in the result of "
                                         "method 't' of trait 'Two<") +
                             c.Arg + ">'\n";
    EXPECT_EQ(countOf(r.Diagnostics, note), 2u) << c.Trait << r.Diagnostics;
    EXPECT_EQ(countOf(r.Diagnostics, ":11:"), 2u) << c.Trait << r.Diagnostics;
  }
}

// An instance a requirement makes for a block, which the trait's own
// failed check does not stand for, reports its own error: the trait's
// failure drops what the requirement asked of the block, and nothing the
// instance asked of itself.  It was lost (the instance is made once).
TEST(Traits, AnInstanceARequirementMakesKeepsItsOwnError) {
  auto r = semaCheck(R"(class Other<W is Copyable> { w: W; }
class Node { n: int; }
class Holder<X> { o: Other<X>?; }
trait Conv<Q> { view fn a(o: view Other<Node>) -> int; view fn b() -> Holder<Q>; }
class C { n: int; }
impl Conv<Node> for C;
fn main() -> int { h = Holder<Node>(None); return 0; }
)");
  EXPECT_FALSE(r.Ok);
  const std::string copy = "'Node' does not implement trait 'Copyable', which "
                           "'Other' requires of 'W': a unique reference, a "
                           "'Str' or a future is move-only\n";
  EXPECT_EQ(countOf(r.Diagnostics, ":4:27: error: " + copy), 1u)
      << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, ":3:19: error: " + copy), 1u)
      << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics,
                    "note: in instantiation of 'Holder<Node>' requested here"),
            1u)
      << r.Diagnostics;
}

// A qualifier written on a borrow in a requirement is wrong whatever the
// trait's arguments are, an argument with that qualifier too: one error at
// the trait, which no block meets.  (A borrow's form that only the
// argument gives stands.)  Before, the argument's own qualifier was taken
// for the one written, and the program ran.
TEST(Traits, AQualifierWrittenOnABorrowInARequirementIsTheTraitsError) {
  const std::string decls = R"(class Node { n: int; }
class C { n: int; }
)";
  struct Case {
    const char *Trait;
    const char *Impl;
    const char *Error;
  };
  const std::string borrow =
      " is 'view shared': a borrow carries no qualifier; a 'view' "
      "takes every form of the object (read-only through it) and an 'edit' "
      "a unique or a 'shared' one; write it without 'shared"
      "'\n";
  for (const Case &c :
       {Case{"trait Conv<Q> { view fn get(f: (view shared Q) -> int) "
             "-> int; }",
             "impl Conv<shared Node> for C { view fn get(f: (view "
             "Node) -> int) -> int { return 7; } }",
             "3:29: error: parameter 'f' of method 'get' of trait 'Conv' "
             "parameter 1"},
        Case{"trait Cell { view fn get(f: (view shared Self) -> int) "
             "-> int; }",
             "impl Cell for C { view fn get(f: (view C) -> int) -> int { "
             "return 7; } }",
             "3:26: error: parameter 'f' of method 'get' of trait 'Cell' "
             "parameter 1"}}) {
    for (const std::string &rest : {std::string(), std::string(c.Impl)}) {
      std::string program = decls;
      program.append(c.Trait).append("\n").append(rest).append(
          "\nfn main() -> int { return 0; }\n");
      auto r = semaCheck(program);
      EXPECT_FALSE(r.Ok) << program;
      EXPECT_EQ(r.ErrorCount, 1u) << program << r.Diagnostics;
      EXPECT_EQ(countOf(r.Diagnostics, std::string(c.Error) + borrow), 1u)
          << program << r.Diagnostics;
    }
  }
  // With none written, the argument's form stands.
  auto ok = semaCheck(
      decls + R"(trait Conv<Q> { view fn get(f: (view Q) -> int) -> int; }
impl Conv<shared Node> for C { view fn get(f: (view Node) -> int) -> int { return 7; } }
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
}

// A requirement wrong whatever `Self` and the trait's parameters are is
// the trait's error: one, where the requirement is written, worded with the
// parameter's name, whether the trait is implemented or not, and its
// implementations add none.  So is a part that names no parameter, a
// template's bound checked once the `impl` blocks are known included.
// (Base worded these with `Obj` for the parameter: `'(Obj, int)'`.)
TEST(Traits, ARequirementWrongForEveryImplementationIsTheTraits) {
  struct Case {
    const char *Sig;
    const char *Error;
    bool Waits = false; // a bound checked once the blocks are known
  };
  const std::vector<Case> cases = {
      {"view fn cv(o: atomic (Q, int)) -> int",
       "'atomic' qualifies a reference; '(Q, int)' is a value: box it "
       "('mem::Box<(Q, int)>') to share what it holds"},
      {"view fn cv(o: atomic SPair<Q>) -> int",
       "'atomic' qualifies a reference; 'SPair<Q>' is a value: box it "
       "('mem::Box<SPair<Q>>') to share what it holds"},
      {"view fn cv(o: [Q]) -> int",
       "parameter 'o' of method 'cv' of trait 'Conv' has type '[Q]': a slice "
       "can only be a 'view' or 'edit' parameter, and an array has a length "
       "('[Q; 3]')"},
      {"view fn cv(o: shared view (Q) -> int) -> int",
       "a function value takes no qualifier ('shared view (Q) -> int'): it is "
       "Copyable, and its copies share its closure"},
      {"view fn cv() -> Other<Other<Q>>",
       "'Other<Q>' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': a unique reference, a 'Str' or a future is "
       "move-only"},
      {"view fn cv(o: Nope<Q>) -> int", "unknown generic class 'Nope'"},
      {"view fn cv() -> (Self, Nope)",
       "method 'cv' of trait 'Conv' element 1 has unknown class type 'Nope'"},
      {"view fn cv() -> Q ! Nope",
       "the error set of 'Q ! Nope' has unknown class type 'Nope'"},
      // A set: each member that names no parameter resolved, none named
      // twice and no two related, whatever the parameter is.  (A member
      // that names one is each implementation's:
      // ARequirementsSetMayNameTheTraitsParameter.)
      {"view fn cv() -> Q ! Base | Nope",
       "the error set of 'Q ! Base | Nope' has unknown class type 'Nope'"},
      {"view fn cv() -> Q ! Base | Base",
       "'Base' is named twice in 'Q ! Base | Base'"},
      {"view fn cv() -> Self ! Sub | err::Status | Base",
       "'Sub' and 'Base' are both in 'Self ! Sub | err::Status | Base', and "
       "'Sub' is a subclass of 'Base': 'Self ! err::Status | Base' carries "
       "it, "
       "and a '! Sub' arm matches it"},
      // (An instance of a generic class derives from what its template
      // extends, whatever its arguments are.)
      {"view fn cv() -> int ! Base | Wr<Q>",
       "'Wr<Q>' and 'Base' are both in 'int ! Base | Wr<Q>', and 'Wr<Q>' is "
       "a subclass of 'Base': 'int ! Base' carries it, and a '! Wr<Q>' arm "
       "matches it"},
      {"view fn cv() -> Other<Q> ! Base | Sub | Ch<Q>",
       "'Sub' and 'Base' are both in 'Other<Q> ! Base | Sub | Ch<Q>', and "
       "'Sub' is a subclass of 'Base': 'Other<Q> ! Base | Ch<Q>' carries it, "
       "and a '! Sub' arm matches it"},
      {"view fn cv(o: (Q, Other<Node>)) -> int",
       "'Node' does not implement trait 'Copyable', which 'Other' requires "
       "of 'W': a unique reference, a 'Str' or a future is move-only",
       true},
      {"view fn cv(o: view Other<Node>) -> Q",
       "'Node' does not implement trait 'Copyable', which 'Other' requires "
       "of 'W': a unique reference, a 'Str' or a future is move-only",
       true},
      // `Self` is a class or a struct, never what a cell holds; an optional
      // is no number, a tuple no object; a function value is not Hashable;
      // and a borrow is written with no qualifier.
      {"view fn cv(o: atomic (Self, int)) -> int",
       "'atomic' qualifies a reference; '(Self, int)' is a value: box it "
       "('mem::Box<(Self, int)>') to share what it holds"},
      {"view fn cv(o: atomic Ch<Q>?) -> int",
       "'atomic' qualifies a reference; 'Ch<Q>?' is a value: box it "
       "('mem::Box<Ch<Q>?>') to share what it holds"},
      {"view fn cv(o: mutex (Q, int)) -> int",
       "'mutex' holds an object, not '(Q, int)': lock a 'mem::Box<(Q, "
       "int)>'"},
      {"view fn cv(o: shared view (Q, int)) -> int",
       "'shared view' qualifies a reference; '(Q, int)' is a value: box it "
       "('mem::Box<(Q, int)>') to share what it holds"},
      // An instance of a generic struct or enum is a value too, and so is
      // its optional.
      {"view fn cv(o: shared view SPair<Q>?) -> int",
       "'shared view' qualifies a reference; 'SPair<Q>?' is a value: box it "
       "('mem::Box<SPair<Q>?>') to share what it holds"},
      {"view fn cv(o: mutex Ch<Q>?) -> int",
       "'mutex' holds an object, not 'Ch<Q>?': lock a 'mem::Box<Ch<Q>?>'"},
      {"view fn cv() -> shared view SPair<Self>?",
       "'shared view' qualifies a reference; 'SPair<Self>?' is a value: box it "
       "('mem::Box<SPair<Self>?>') to share what it holds"},
      {"view fn cv() -> HSet<(Q) -> int>",
       "'(Q) -> int' does not implement trait 'Hashable', which 'HSet' "
       "requires of 'K'"},
      {"view fn cv(f: (view shared view Q) -> int) -> int",
       "parameter 'f' of method 'cv' of trait 'Conv' parameter 1 is 'view "
       "shared view': a borrow carries no qualifier; a 'view' takes every form "
       "of "
       "the object (read-only through it) and an 'edit' a unique or a "
       "'shared' one; write it without 'shared view'"},
      {"view fn cv(f: (edit atomic Self) -> int) -> int",
       "parameter 'f' of method 'cv' of trait 'Conv' parameter 1 is 'edit "
       "atomic': a borrow carries no qualifier; a 'view' takes every form of "
       "the object (read-only through it) and an 'edit' a unique or a "
       "'shared' one; write it without 'atomic'"},
  };
  const std::string head = "import ::error as err;\n"
                           "class Other<W is Copyable> { w: W; }\n"
                           "class Node { n: int; }\n"
                           "struct HSet<K is Hashable> { k: K; } "
                           "struct SPair<W> { a: W; b: int; } "
                           "enum Ch<W> { A(v: W), B } class Base; impl Base "
                           "{ view fn message() -> Str { return \"B\"; } } "
                           "impl Raisable for Base; class Sub extn Base; "
                           "class Wr<T> extn Base;\n"
                           "trait Conv<Q> { ";
  const std::vector<std::string> impls = {
      "", "class C { n: int; }\nimpl Conv<int> for C;\n",
      "class C { n: int; }\nimpl Conv<int> for C;\n"
      "class D { n: int; }\nimpl Conv<bool> for D;\n"
      "class Bx<T> { v: T; }\nimpl Conv<T> for Bx<T>;\n"
      "fn f() -> int { let a = Bx<int>(1); let b = Bx<Str>(\"x\"); "
      "return 0; }\n"};
  for (const Case &c : cases)
    for (const std::string &rest : impls) {
      std::string program = head;
      program.append(c.Sig).append("; }\n").append(rest).append(
          "fn main() -> int { return 0; }\n");
      auto r = semaCheck(program);
      EXPECT_FALSE(r.Ok) << program;
      EXPECT_EQ(countOf(r.Diagnostics, ".pkn:5:"), 1u)
          << program << r.Diagnostics;
      EXPECT_EQ(
          countOf(r.Diagnostics, ": error: " + std::string(c.Error) + "\n"), 1u)
          << program << r.Diagnostics;
      // (A block of a trait whose requirement waits for the `impl` blocks
      // is checked against it before the wait ends.)
      if (!c.Waits) {
        EXPECT_EQ(r.ErrorCount, 1u) << program << r.Diagnostics;
      }
    }
}

// A requirement's error set may name the trait's own type parameter (`view
// fn read() -> int ! E` of a `Source<E>`).  A trait's parameters take no
// bounds, so that every member of a set is Raisable is checked of the
// argument each `impl ... for` block gives, where the requirement is
// resolved; a template's own parameter is bounded `is Raisable` instead
// (Generics.AnErrorSetNamesAParameterBoundedRaisable).
TEST(Traits, ARequirementsSetMayNameTheTraitsParameter) {
  const std::string decls =
      "class Base; impl Base { view fn message() -> Str { return \"B\"; } }\n"
      "impl Raisable for Base;\n"
      "class Sub extn Base;\n"
      "trait Source<E> { view fn read() -> int ! E; }\n"
      "trait Twice<E> { view fn read() -> ! Sub | E; }\n"
      "class Dog { n: int; }\n";
  // The trait on its own: nothing stands for its parameter yet.
  auto alone = semaCheck(decls + "fn main() -> int { return 0; }\n");
  EXPECT_TRUE(alone.Ok) << alone.Diagnostics;
  // A block whose argument is Raisable, and a bound that asks for it: the
  // method is the requirement's with the argument put in.
  auto ok = semaCheck(decls + R"(impl Source<Base> for Dog {
  view fn read() -> int ! Base { if self.n < 0 { raise Base(); } return self.n; }
}
fn total<T is Source<Base>>(d: view T) -> int {
  match d.read() {
    v: int { return v; }
    ! e: Base { return -1; }
  }
}
fn main() -> int { return total(Dog(5)); }
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  // A member of the set a block makes concrete must implement Raisable,
  // and the trait's instance is named.
  auto bad = semaCheck(
      decls +
      "impl Source<int> for Dog { view fn read() -> int ! int { return 1; } }\n"
      "fn main() -> int { return 0; }\n");
  EXPECT_FALSE(bad.Ok);
  expectAll(bad,
            {"error: 'int' in 'int ! int' does not implement trait 'Raisable'",
             "note: in the result of method 'read' of trait 'Source<int>'"});
  // The parameter beside a written member, and after it.
  auto both = semaCheck(
      decls + "impl Twice<Base> for Dog { view fn read() -> ! Sub { } }\n"
              "fn main() -> int { return 0; }\n");
  EXPECT_FALSE(both.Ok);
  expectAll(both, {"error: 'Sub' and 'Base' are both in '! Sub | Base'"});
  auto twice = semaCheck(
      decls + "class Other; impl Other { view fn message() -> Str { return "
              "\"O\"; } }\nimpl Raisable for Other;\n"
              "impl Twice<Other> for Dog { view fn read() -> ! Sub { } }\n"
              "fn main() -> int { return 0; }\n");
  EXPECT_TRUE(twice.Ok) << twice.Diagnostics;
}

// A trait is no type.  Where one was meant a type parameter bounded by it
// is said to be the type, but in a block's trait: a block has no type
// parameters of its own, and bounds its type's by built-in traits only.
TEST(Traits, TraitsAreNotTypes) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
trait Into<T> { view fn into() -> T; }
fn f(n: Named) {}
fn g(n: Into<int>) {}
class A { n: int; }
impl Into<Named> for A { view fn into() -> int { return 1; } }
struct S { n: int; }
impl Into<(int, Hashable)> for S { view fn into() -> int { return 1; } }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 4) << r.Diagnostics;
  expectAll(r, {":3:6: error: parameter 'n' names trait 'Named', which is not "
                "a type (use a type parameter bounded by it: '<T is Named>')\n",
                "'Into' is a trait, not a type",
                ":6:1: error: type argument 1 of trait 'Into' names trait "
                "'Named', which is not a type\n",
                ":8:1: error: type argument 1 of trait 'Into' element 1 names "
                "trait 'Hashable', which is not a type\n"});
}

// In a method or `static fn` of an `impl` block, its signature, its bounds
// and its body (the lambdas in it too), the type parameter said to be the
// type is one the method can declare: in a generic type's block, by a name
// neither the block nor the method has (nor a type of the module), and in
// an `impl ... for` block, a type's `__init__` and its `__deinit__` none, as
// they have no type parameters of their own.  Each advice, followed, checks.
TEST(Traits, ATraitAsATypeInABlocksMethodIsToldOfAParameterItCanDeclare) {
  const std::string decls =
      "trait Named { view fn name() -> Str; }\n"
      "trait Into<Q> { view fn into() -> Q; }\n"
      "trait Conv { view fn cv() -> int; }\n"
      "class Nm { s: Str; }\n"
      "impl Named for Nm { view fn name() -> Str { return Str(self.s); } }\n";
  const std::string box = "class Box<T> { v: T; }\n";
  struct Case {
    std::string Program;
    const char *Error;    // the error, to its end
    std::string Followed; // the program with the advice followed
  };
  const std::vector<Case> cases = {
      {box + "impl Box<T> { view fn f(n: Named) -> int { return 0; } }\n"
             "fn main() -> int { let b = Box<int>(1); return 0; }\n",
       "parameter 'n' of method 'f' in 'Box<int>' names trait 'Named', which "
       "is not a type (use a type parameter bounded by it: '<U is Named>')\n",
       box +
           "impl Box<T> { view fn f<U is Named>(n: U) -> int { return 0; } }\n"
           "fn main() -> int { let b = Box<int>(1); return b.f(Nm(\"a\")); "
           "}\n"},
      {box + "impl Box<T> { view fn f() -> Named? { return None; } }\n"
             "fn main() -> int { let b = Box<int>(1); return 0; }\n",
       "method 'f' in 'Box<int>' names trait 'Named', which is not a type (use "
       "a type parameter bounded by it: '<U is Named>')\n",
       box +
           "impl Box<T> { view fn f<U is Named>() -> U? { return None; } }\n"
           "fn main() -> int { let b = Box<int>(1); let r = b.f<Nm>(); return "
           "0; }\n"},
      {box + "impl Box<T> { static fn mk(n: Named) -> int { return 0; } }\n"
             "fn main() -> int { let b = Box<int>(1); return 0; }\n",
       "parameter 'n' names trait 'Named', which is not a type (use a type "
       "parameter bounded by it: '<U is Named>')\n",
       box +
           "impl Box<T> { static fn mk<U is Named>(n: U) -> int { return 0; } "
           "}\nfn main() -> int { return Box<int>::mk(Nm(\"a\")); }\n"},
      {box +
           "impl Box<T> { view fn f() -> int { let n: Named? = None; return "
           "0; } }\nfn main() -> int { let b = Box<int>(1); return b.f(); }\n",
       "variable 'n' names trait 'Named', which is not a type (use a type "
       "parameter bounded by it: '<U is Named>')\n",
       box + "impl Box<T> { view fn f<U is Named>() -> int { let n: U? = None; "
             "return 0; } }\nfn main() -> int { let b = Box<int>(1); return "
             "b.f<Nm>(); }\n"},
      // A generic member's own parameter is taken too.
      {box + "impl Box<T> { view fn f<U>(u: view U, n: Named) -> int { return "
             "0; } }\nfn main() -> int { let b = Box<int>(1); return "
             "b.f<int>(1, 2); }\n",
       "parameter 'n' of method 'f<int>' in 'Box<int>' names trait 'Named', "
       "which is not a type (use a type parameter bounded by it: '<V is "
       "Named>')\n",
       box + "impl Box<T> { view fn f<U, V is Named>(u: view U, n: V) -> int { "
             "return 0; } }\nfn main() -> int { let b = Box<int>(1); return "
             "b.f(1, Nm(\"a\")); }\n"},
      {"class Pair<T, U> { a: T; b: U; }\nimpl Pair<T, U> { view fn f(n: "
       "Named) -> int { return 0; } }\nfn main() -> int { let p = Pair<int, "
       "int>(1, 2); return 0; }\n",
       "parameter 'n' of method 'f' in 'Pair<int, int>' names trait 'Named', "
       "which is not a type (use a type parameter bounded by it: '<V is "
       "Named>')\n",
       "class Pair<T, U> { a: T; b: U; }\nimpl Pair<T, U> { view fn f<V is "
       "Named>(n: V) -> int { return 0; } }\nfn main() -> int { let p = "
       "Pair<int, int>(1, 2); return p.f(Nm(\"a\")); }\n"},
      // And a type's name.
      {"class U { n: int; }\nstruct SB<T> { v: T; }\nimpl SB<T is Copyable> { "
       "view fn f(n: Named) -> int { return 0; } }\nfn main() -> int { let b = "
       "SB<int>(1); return 0; }\n",
       "parameter 'n' of method 'f' in 'SB<int>' names trait 'Named', which is "
       "not a type (use a type parameter bounded by it: '<V is Named>')\n",
       "class U { n: int; }\nstruct SB<T> { v: T; }\nimpl SB<T is Copyable> { "
       "view fn f<V is Named>(n: V) -> int { return 0; } }\nfn main() -> int { "
       "let b = SB<int>(1); return b.f(Nm(\"a\")); }\n"},
      // A generic member's bound.
      {box + "impl Box<T> { view fn m<U is Into<Named>>(u: view U) -> int { "
             "return 1; } }\nfn main() -> int { return 0; }\n",
       "type argument 1 of trait 'Into' names trait 'Named', which is not a "
       "type (use a type parameter bounded by it: '<V is Named>')\n",
       box + "impl Box<T> { view fn m<V is Named, U is Into<V>>(u: view U) -> "
             "int "
             "{ return 1; } }\nfn main() -> int { return 0; }\n"},
      // A lambda's signature and body, at any depth, are the method's, which
      // declares the parameter: a lambda has none of its own.
      {box + "impl Box<T> { view fn f() -> int { let g = fn(n: Named) -> int "
             "{ return 0; }; return 0; } }\nfn main() -> int { let b = "
             "Box<int>(1); return b.f(); }\n",
       "parameter 'n' names trait 'Named', which is not a type (use a type "
       "parameter bounded by it: '<U is Named>')\n",
       box + "impl Box<T> { view fn f<U is Named>() -> int { let g = fn(n: U) "
             "-> int { return 0; }; return 0; } }\nfn main() -> int { let b = "
             "Box<int>(1); return b.f<Nm>(); }\n"},
      {box + "impl Box<T> { static fn s() -> int { let g = fn() -> int { let "
             "h = fn() -> Named? { return None; }; return 0; }; return 0; } }\n"
             "fn main() -> int { return Box<int>::s(); }\n",
       "the lambda's result names trait 'Named', which is not a type (use a "
       "type parameter bounded by it: '<U is Named>')\n",
       box + "impl Box<T> { static fn s<U is Named>() -> int { let g = fn() -> "
             "int { let h = fn() -> U? { return None; }; return 0; }; return "
             "0; } }\nfn main() -> int { return Box<int>::s<Nm>(); }\n"},
      {box +
           "impl Box<T> { view fn f<U>(u: view U) -> int { let g = fn() -> "
           "int { let n: Named? = None; return 0; }; return 0; } }\nfn main() "
           "-> int { let b = Box<int>(1); return b.f(1); }\n",
       "variable 'n' names trait 'Named', which is not a type (use a type "
       "parameter bounded by it: '<V is Named>')\n",
       box +
           "impl Box<T> { view fn f<U, V is Named>(u: view U) -> int { let g = "
           "fn() -> int { let n: V? = None; return 0; }; return 0; } }\nfn "
           "main() -> int { let b = Box<int>(1); return b.f<int, Nm>(1); }\n"},
      // So are the type arguments its body writes, and its match arms.
      {"fn id<X>(x: X) -> X { return x; }\n" + box +
           "impl Box<T> { view fn f() -> int { let x = id<Named>(Nm(\"a\")); "
           "return 0; } }\nfn main() -> int { let b = Box<int>(1); return "
           "b.f(); }\n",
       "type argument 1 of 'id' names trait 'Named', which is not a type (use "
       "a type parameter bounded by it: '<U is Named>')\n",
       "fn id<X>(x: X) -> X { return x; }\n" + box +
           "impl Box<T> { view fn f<U is Named>(u: U) -> int { let x = "
           "id<U>(move u); return 0; } }\nfn main() -> int { let b = "
           "Box<int>(1); return b.f(Nm(\"a\")); }\n"},
      {box + "impl Box<T> { static fn of(v: T) -> Box<T> { return Box<T>(move "
             "v); } view fn f() -> int { let c = Box<Named>::of(Nm(\"a\")); "
             "return 0; } }\nfn main() -> int { let b = Box<int>(1); return "
             "b.f(); }\n",
       "type argument 1 of 'Box' names trait 'Named', which is not a type (use "
       "a type parameter bounded by it: '<U is Named>')\n",
       box + "impl Box<T> { static fn of(v: T) -> Box<T> { return Box<T>(move "
             "v); } view fn f<U is Named>(u: U) -> int { let c = "
             "Box<U>::of(move u); return 0; } }\nfn main() -> int { let b = "
             "Box<int>(1); return b.f(Nm(\"a\")); }\n"},
      {box + "impl Box<T> { view fn g<V>(v: view V) -> int { return 0; } view "
             "fn f() -> int { return self.g<Named>(Nm(\"a\")); } }\nfn main() "
             "-> int { let b = Box<int>(1); return b.f(); }\n",
       "type argument 1 of 'Box<int>.g' names trait 'Named', which is not a "
       "type (use a type parameter bounded by it: '<U is Named>')\n",
       box +
           "impl Box<T> { view fn g<V>(v: view V) -> int { return 0; } view "
           "fn f<U is Named>(u: view U) -> int { return self.g<U>(u); } }\nfn "
           "main() -> int { let b = Box<int>(1); return b.f(Nm(\"a\")); }\n"},
      {"enum Maybe<X> { Just(v: X), Nope }\n" + box +
           "impl Box<T> { view fn f() -> int { let m = Maybe<Named>::Nope; "
           "return 0; } }\nfn main() -> int { let b = Box<int>(1); return "
           "b.f(); }\n",
       "type argument 1 of 'Maybe::Nope' names trait 'Named', which is not a "
       "type (use a type parameter bounded by it: '<U is Named>')\n",
       "enum Maybe<X> { Just(v: X), Nope }\n" + box +
           "impl Box<T> { view fn f<U is Named>() -> int { let m = "
           "Maybe<U>::Nope; return 0; } }\nfn main() -> int { let b = "
           "Box<int>(1); return b.f<Nm>(); }\n"},
      {box + "impl Box<T> { view fn f(o: Obj) -> int { match o { Named { "
             "return 1; } _ { return 0; } } } }\nfn main() -> int { let b = "
             "Box<int>(1); return b.f(Nm(\"a\")); }\n",
       "match arm names trait 'Named', which is not a type (use a type "
       "parameter bounded by it: '<U is Named>')\n",
       box +
           "impl Box<T> { view fn f<U is Named>(o: Obj) -> int { match o { U { "
           "return 1; } _ { return 0; } } } }\nfn main() -> int { let b = "
           "Box<int>(1); return b.f<Nm>(Nm(\"a\")); }\n"},
      // None in a block's `__init__`, which takes its type's parameters, nor
      // in its `__deinit__`, which takes nothing (nor in a lambda there).
      {box + "impl Box<T> { fn __init__(v: T, n: Named) { self.v = v; } }\n"
             "fn main() -> int { let b = Box<int>(1, Nm(\"a\")); return 0; }\n",
       "parameter 'n' of method '__init__' in 'Box<int>' names trait 'Named', "
       "which is not a type\n",
       ""},
      {"class A { n: int; }\nimpl A { fn __init__() { self.n = 0; let g = "
       "fn(n: Named) -> int { return 0; }; } }\nfn main() -> int { let a = "
       "A(); return 0; }\n",
       "parameter 'n' names trait 'Named', which is not a type\n", ""},
      {box + "impl Box<T> { fn __deinit__() { let n: Named? = None; } }\nfn "
             "main() -> int { let b = Box<int>(1); return 0; }\n",
       "variable 'n' names trait 'Named', which is not a type\n", ""},
      // None in an `impl ... for` block, of a generic type or not.
      {box + "impl Conv for Box<T> { view fn cv() -> int { let n: Named? = "
             "None; return 0; } }\nfn main() -> int { let b = Box<int>(1); "
             "return b.cv(); }\n",
       "variable 'n' names trait 'Named', which is not a type\n", ""},
      {"class A { n: int; }\nimpl Conv for A { view fn cv() -> int { return "
       "0; } view fn g(n: Named) -> int { return 0; } }\nfn main() -> int { "
       "return 0; }\n",
       "parameter 'n' of method 'g' in 'A' names trait 'Named', which is not a "
       "type\n",
       ""},
      // A type's that is not generic, and a function's, as before.
      {"class A { n: int; }\nimpl A { view fn g(n: Named) -> int { return 0; "
       "} }\nfn main() -> int { return 0; }\n",
       "parameter 'n' of method 'g' in 'A' names trait 'Named', which is not a "
       "type (use a type parameter bounded by it: '<T is Named>')\n",
       "class A { n: int; }\nimpl A { view fn g<T is Named>(n: T) -> int { "
       "return 0; } }\nfn main() -> int { return A(1).g(Nm(\"a\")); }\n"},
      {"fn f(n: Named) -> int { return 0; }\nfn main() -> int { return 0; }\n",
       "parameter 'n' names trait 'Named', which is not a type (use a type "
       "parameter bounded by it: '<T is Named>')\n",
       "fn f<T is Named>(n: T) -> int { return 0; }\nfn main() -> int { return "
       "f(Nm(\"a\")); }\n"},
      {"fn f() -> int { let g = fn(n: Named) -> int { return 0; }; return 0; "
       "}\nfn main() -> int { return f(); }\n",
       "parameter 'n' names trait 'Named', which is not a type (use a type "
       "parameter bounded by it: '<T is Named>')\n",
       "fn f<T is Named>() -> int { let g = fn(n: T) -> int { return 0; }; "
       "return 0; }\nfn main() -> int { return f<Nm>(); }\n"},
  };
  for (const Case &c : cases) {
    auto r = semaCheck(decls + c.Program);
    EXPECT_FALSE(r.Ok) << c.Program;
    EXPECT_NE(r.Diagnostics.find(std::string("error: ") + c.Error),
              std::string::npos)
        << c.Program << "\n"
        << r.Diagnostics;
    if (c.Followed.empty())
      continue;
    auto followed = semaCheck(decls + c.Followed);
    EXPECT_TRUE(followed.Ok) << c.Followed << "\n" << followed.Diagnostics;
  }
}

// Advice is given only where a type parameter can stand, by a name its
// template does not use (#438).  None in a class body's method (its body
// and lambdas too), which takes no type parameters, nor in a trait's
// requirement, a `for` loop's variable or a conversion's source; in a
// generic function, a generic type's field and a lambda in a generic
// function, a name the template does not have.  Each advice, followed,
// checks.
TEST(Traits, ATraitAsATypeIsAdvisedOnlyWhereAParameterCanStand) {
  const std::string decls =
      "trait Named { view fn name() -> Str; }\n"
      "class Nm { s: Str; }\n"
      "impl Named for Nm { view fn name() -> Str { return Str(self.s); } }\n";
  const std::string main = "fn main() -> int { return 0; }\n";
  struct Case {
    std::string Program;
    const char *Error;    // the error, to its end
    std::string Followed; // the program with the advice followed
  };
  const std::vector<Case> cases = {
      {"class A { n: int; view fn f(m: Named) -> int { return 1; } }\n" + main,
       "parameter 'm' of method 'f' in 'A' names trait 'Named', which is not a "
       "type\n",
       ""},
      {"class A { n: int; view fn f() -> int { let m: Named? = None; return 1; "
       "} }\nfn main() -> int { return A(1).f(); }\n",
       "variable 'm' names trait 'Named', which is not a type\n", ""},
      {"class A { n: int; view fn f() -> int { let h = fn(x: Named) -> int { "
       "return 1; }; return 2; } }\nfn main() -> int { return A(1).f(); }\n",
       "parameter 'x' names trait 'Named', which is not a type\n", ""},
      {"class D { n: int; fn __deinit__() { let z: Named? = None; } }\n" + main,
       "variable 'z' names trait 'Named', which is not a type\n", ""},
      {"trait Q { view fn g(n: Named) -> int; }\n" + main,
       "parameter 'n' of method 'g' of trait 'Q' names trait 'Named', which is "
       "not a type\n",
       ""},
      {"trait Q { view fn g() -> Named?; }\n" + main,
       "method 'g' of trait 'Q' names trait 'Named', which is not a type\n",
       ""},
      {"fn f() -> int { for i: Named in 0..3 { } return 0; }\n" + main,
       "variable 'i' names trait 'Named', which is not a type\n", ""},
      {"fn f(x: float) -> int { return int<Named>(x); }\n" + main,
       "source type of conversion 'int' names trait 'Named', which is not a "
       "type\n",
       ""},
      {"fn f<T>(x: T, n: Named) -> int { return 0; }\nfn main() -> int { "
       "return f(1, 2); }\n",
       "parameter 'n' names trait 'Named', which is not a type (use a type "
       "parameter bounded by it: '<U is Named>')\n",
       "fn f<T, U is Named>(x: T, n: U) -> int { return 0; }\nfn main() -> int "
       "{ return f(1, Nm(\"a\")); }\n"},
      {"class Pt<T> { v: T; n: Named; }\nfn main() -> int { let p: Pt<int>? = "
       "None; return 0; }\n",
       "field 'n' in class 'Pt<int>' names trait 'Named', which is not a type "
       "(use a type parameter bounded by it: '<U is Named>')\n",
       "class Pt<T, U is Named> { v: T; n: U; }\nfn main() -> int { let p = "
       "Pt(1, Nm(\"a\")); return 0; }\n"},
      {"struct Sp<T> { v: T; n: Named; }\nfn main() -> int { let p: Sp<int>? = "
       "None; return 0; }\n",
       "field 'n' in struct 'Sp<int>' names trait 'Named', which is not a type "
       "(use a type parameter bounded by it: '<U is Named>')\n",
       "struct Sp<T, U is Named> { v: T; n: U; }\nfn main() -> int { let p = "
       "Sp(1, Nm(\"a\")); return 0; }\n"},
      {"fn k<T>(x: T) -> int { let h = fn(y: Named) -> int { return 1; }; "
       "return 0; }\nfn main() -> int { return k(1); }\n",
       "parameter 'y' names trait 'Named', which is not a type (use a type "
       "parameter bounded by it: '<U is Named>')\n",
       "fn k<T, U is Named>(x: T) -> int { let h = fn(y: view U) -> int { "
       "return 1; }; return h(Nm(\"a\")); }\nfn main() -> int { return k<int, "
       "Nm>(1); }\n"},
      // A type that is not generic takes the first name.
      {"class Plain { n: Named; }\n" + main,
       "field 'n' in class 'Plain' names trait 'Named', which is not a type "
       "(use a type parameter bounded by it: '<T is Named>')\n",
       "class Plain<T is Named> { n: T; }\nfn main() -> int { let p = "
       "Plain(Nm(\"a\")); return 0; }\n"},
  };
  for (const Case &c : cases) {
    auto r = semaCheck(decls + c.Program);
    EXPECT_FALSE(r.Ok) << c.Program;
    EXPECT_NE(r.Diagnostics.find(std::string("error: ") + c.Error),
              std::string::npos)
        << c.Program << "\n"
        << r.Diagnostics;
    if (c.Followed.empty())
      continue;
    auto followed = semaCheck(decls + c.Followed);
    EXPECT_TRUE(followed.Ok) << c.Followed << "\n" << followed.Diagnostics;
  }
}

// Bounds on functions and classes, met by a subclass through its superclass,
// by every class (`Showable`), and checked for a class field once the
// `impl` blocks are known.
TEST(Traits, BoundsAreChecked) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
trait Into<T> { view fn into() -> T; }
class Box<T is Named> { v: T; }
impl Box<T> { fn __init__(v: T) { self.v = v; } }
class Keeper { b: Box<A>; }
impl Keeper { fn __init__() { self.b = Box<A>(A()); } }
class A { n: int; view fn name() -> Str { return "A"; } }
impl A { fn __init__() { self.n = 0; } }
impl Named for A;
class B extn A;
impl B { fn __init__() { __super__(); } }
class C { n: int; }
impl C { fn __init__() { self.n = 0; } }
fn greet<T is Named & Showable>(x: view T) -> Str { return x.name() + x.toString(); }
fn conv<T, S is Into<T>>(s: view S) -> T { return s.into(); }
fn bad<T is Nope>(x: T) {}
fn main() -> int {
  ok = greet(B()) + Box<B>(B()).v.name();
  greet(C());
  b: Box<C> = Box<C>(C());
  return conv<int, A>(A());
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"'C' does not implement trait 'Named', which 'greet' requires "
                "of 'T'",
                "'C' does not implement trait 'Named', which 'Box' requires of "
                "'T'",
                "'A' does not implement trait 'Into<int>', which 'conv' "
                "requires of 'S'",
                "unknown trait 'Nope'"});
  EXPECT_EQ(r.Diagnostics.find("'B' does not implement"), std::string::npos)
      << r.Diagnostics;
}

// A bounded generic enum named before the `impl` blocks are known (a class
// field's type) is checked once they are, as a generic class is: at the
// field.
TEST(Traits, BoundedGenericEnumDeferred) {
  auto ok = semaCheck(R"(// A key, or none.
enum Maybe<T is Hashable> { Nothing, Just(v: T) }
class C { m: Maybe<int>; }
impl C { fn __init__() { self.m = Maybe<int>::Nothing; } }
fn main() -> int { c = C(); return 0; }
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  EXPECT_EQ(ok.ErrorCount, 0) << ok.Diagnostics;

  auto r = semaCheck(R"(// A key, or none.
enum Maybe<T is Hashable> { Nothing, Just(v: T) }
class C { m: Maybe<float>; }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1) << r.Diagnostics;
  expectAll(r, {":3:11: error: 'float' does not implement trait 'Hashable', "
                "which 'Maybe' requires of 'T'"});
}

// A bound error found once the `impl` blocks are known, in a template this
// module instantiates for a class field's type, has the instantiation note
// at the field, as one found before has at its request: for a class, a
// struct and an enum, and a trait of this module.
TEST(Traits, DeferredBoundErrorHasTheInstantiationNote) {
  struct Case {
    const char *Source, *Error, *Note;
  };
  const Case cases[] = {
      {"class Gen<T is Hashable> { v: T; }\nclass Holder<T> { g: Gen<float>; "
       "}\nclass M { h: Holder<int>; }\nfn main() -> int { return 0; }\n",
       ":2:19: error: 'float' does not implement trait 'Hashable', which "
       "'Gen' requires of 'T'",
       ":3:11: note: in instantiation of 'Holder<int>' requested here"},
      {"trait Named { view fn name() -> Str; }\nclass Gen<T is Named> { v: T; "
       "}\nclass Holder<T> { g: Gen<T>; }\nclass M { h: Holder<int>; }\nfn "
       "main() -> int { return 0; }\n",
       ":3:19: error: 'int' does not implement trait 'Named', which 'Gen' "
       "requires of 'T'",
       ":4:11: note: in instantiation of 'Holder<int>' requested here"},
      {"struct S<T is Hashable> { v: T; }\nstruct W<T> { s: S<T>; }\nclass M { "
       "w: W<float>; }\nfn main() -> int { return 0; }\n",
       ":2:15: error: 'float' does not implement trait 'Hashable', which 'S' "
       "requires of 'T'",
       ":3:11: note: in instantiation of 'W<float>' requested here"},
      {"enum Maybe<T is Hashable> { Just(v: T), Nothing }\nclass Holder<T> { "
       "m: "
       "Maybe<T>; }\nclass M { h: Holder<float>; }\nfn main() -> int { "
       "return 0; }\n",
       ":2:19: error: 'float' does not implement trait 'Hashable', which "
       "'Maybe' requires of 'T'",
       ":3:11: note: in instantiation of 'Holder<float>' requested here"},
  };
  for (const Case &c : cases) {
    auto r = semaCheck(c.Source);
    EXPECT_FALSE(r.Ok) << c.Source;
    EXPECT_EQ(r.ErrorCount, 1) << r.Diagnostics;
    expectAll(r, {c.Error, c.Note});
  }
}

// A bound found to fail once the `impl` blocks are known is the one error
// (KF-6), as one checked at the request is: the instantiation was made
// before, for a class's or a struct's field, but its bodies are not
// checked, and the bound of an instantiation made in it is a follow-on.
// Base also reported the bodies' errors ("method call on non-class type
// 'int'"), and for a `collections::HashMap<Foo, int>` field nine more in
// collections.pkn: "no method 'hash' on type 'Foo'" seven times, and
// `_Table`'s bound twice.  Another request of a template, not made in such
// an instantiation, is still checked.  So are the bodies of a template
// with no bound that such an instantiation uses (`Inner<Foo>` for its
// field `i: Inner<T>?`): not, when it alone uses them, and still, when the
// program uses them too.
TEST(Traits, AFailedDeferredBoundIsTheOneError) {
  struct Case {
    const char *Source, *Error;
  };
  const Case cases[] = {
      {"trait Named { view fn name() -> Str; }\n"
       "struct Box<T is Named> { v: T; }\n"
       "impl Box<T> { view fn label() -> Str => self.v.name(); }\n"
       "class Holder { b: Box<int>; }\n"
       "fn main() -> int { return 0; }\n",
       ":4:16: error: 'int' does not implement trait 'Named', which 'Box' "
       "requires of 'T'"},
      {"trait Named { view fn name() -> Str; }\n"
       "class Box<T is Named> {\n"
       "  v: T;\n"
       "  view fn label() -> Str { return self.v.name() + \"!\"; }\n"
       "}\n"
       "struct S { b: Box<int>; }\n"
       "fn main() -> int { return 0; }\n",
       ":6:12: error: 'int' does not implement trait 'Named', which 'Box' "
       "requires of 'T'"},
      {"import ::collections;\n"
       "class Foo { n: int; }\n"
       "class Holder { m: collections::HashMap<Foo, int>; }\n"
       "fn main() -> int { return 0; }\n",
       ":3:16: error: 'Foo' does not implement trait 'Hashable', which "
       "'collections::HashMap' requires of 'K'"},
  };
  for (const Case &c : cases) {
    auto r = semaCheck(c.Source);
    EXPECT_FALSE(r.Ok) << c.Source;
    EXPECT_EQ(r.ErrorCount, 1) << r.Diagnostics;
    expectAll(r, {c.Error});
  }
  auto r = semaCheck(
      "trait Named { view fn name() -> Str; }\n"
      "struct Inner<T is Named> { v: T; }\n"
      "impl Inner<T> { view fn label() -> Str => self.v.name(); }\n"
      "struct Outer<T is Named> { i: Inner<T>; }\n"
      "impl Outer<T> {\n"
      "  view fn label() -> Str => self.i.label() + self.i.v.name();\n"
      "}\n"
      "class Holder { o: Outer<int>; j: Inner<Str>; }\n"
      "fn main() -> int { return 0; }\n");
  EXPECT_EQ(r.ErrorCount, 2) << r.Diagnostics;
  expectAll(r, {":8:16: error: 'int' does not implement trait 'Named', which "
                "'Outer' requires of 'T'",
                ":8:31: error: 'Str' does not implement trait 'Named', which "
                "'Inner' requires of 'T'"});

  const std::string unbounded =
      "trait H { view fn h() -> int; }\n"
      "class Inner<T> { v: T; }\n"
      "impl Inner<T> { view fn get() -> int { return self.v.h(); } }\n"
      "class Outer<T is H> { i: Inner<T>?; }\n"
      "impl Outer<T> { view fn g() -> int { return 1; } }\n"
      "class Foo { x: int; }\n";
  const char *bound =
      "error: 'Foo' does not implement trait 'H', which 'Outer' requires of "
      "'T'";
  const char *body = ":3:47: error: no method 'h' on type 'Foo'";
  r = semaCheck(unbounded + "class Holder { o: Outer<Foo>?; }\n"
                            "fn main() -> int { return 0; }\n");
  EXPECT_EQ(r.ErrorCount, 1) << r.Diagnostics;
  expectAll(r, {":7:16: error: 'Foo' does not implement trait 'H', which "
                "'Outer' requires of 'T'"});
  // Its own request, by the program: a field before the failed one, one
  // after, or a body's, also one checked after it, an instantiation's (a
  // generic function's, a generic class's method).
  const std::string holder = "class Holder { o: Outer<Foo>?; }\n";
  const std::string uses[] = {
      "class Other { i: Inner<Foo>?; }\n" + holder +
          "fn main() -> int { return 0; }\n",
      holder + "class Other { i: Inner<Foo>?; }\n" +
          "fn main() -> int { return 0; }\n",
      holder +
          "fn main() -> int { let i = Inner<Foo>(Foo(1)); return i.get(); }\n",
      holder + "fn use<U>(u: U) -> int { let i = Inner<Foo>(Foo(1)); "
               "return i.get(); }\n"
               "fn main() -> int { return use<int>(1); }\n",
      holder + "class W<U> { u: U; }\n" +
          "impl W<U> {\n"
          "  view fn run() -> int { let i = Inner<Foo>(Foo(1)); "
          "return i.get(); }\n"
          "}\n"
          "fn main() -> int { let w = W<int>(1); return w.run(); }\n"};
  for (const std::string &use : uses) {
    r = semaCheck(unbounded + use);
    EXPECT_EQ(r.ErrorCount, 2) << r.Diagnostics;
    expectAll(r, {bound, body});
  }
}

// int, float, bool and char implement `Showable`: `n.toString()` is a `Str`. So
// does an enum: its variant's name.
TEST(Traits, ScalarsImplementShow) {
  auto r = semaCheck(R"(enum Color { Red }
fn show<T is Showable>(x: view T) -> Str { return x.toString(); }
fn main() -> int {
  n = 3;
  s: Str = n.toString() + 2.5.toString() + True.toString() + 'c'.toString();
  t = show(n) + show(1.5) + show(False) + show('x') + show("s");
  n.toString(1);
  show(Color::Red);
  return s.len() + t.len();
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"method 'toString' expects 0 argument(s), got 1"});
  EXPECT_EQ(r.ErrorCount, 1) << r.Diagnostics;
}

// A tuple, struct, enum or optional shows itself when every part does.  A
// function value does not, so one holding a function value (directly, as an
// optional, or inside another aggregate) does not implement `Showable`: no
// print function, no `T is Showable` bound and no `toString()` takes it, and
// the message names the part.  They implemented it and printed the closure's
// code address and environment.
TEST(Traits, AnAggregateHoldingAFunctionValueIsNotShow) {
  auto r = semaCheck(R"(import ::io;
struct S { f: (int) -> int; }
struct Outer { n: int; s: S; }
struct O { g: ((int) -> int)?; }
enum E { F(h: (int) -> int), N }
enum Maybe<X> { Just(v: X), Nothing }
fn show<X is Showable>(x: view X) -> Str { return x.toString(); }
fn main() -> int {
  k = 5;
  s = S(fn(x: int) => x + k);
  io::println(s);
  io::println(s.toString());
  io::println((1, fn(x: int) => x));
  io::println((1, S(fn(x: int) => x)).toString());
  io::println(Outer(1, S(fn(x: int) => x)));
  io::println(O(None).toString());
  io::println(E::N);
  io::println(E::N.toString());
  o: S? = S(fn(x: int) => x);
  io::println(o);
  io::println(o.toString());
  io::println(show(s));
  io::println(Maybe::Just(fn(x: int) => x).toString());
  of: ((int) -> int)? = None;
  io::println(of);
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  auto expect = [&](const std::string &d) {
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
  };
  const std::string fn = "has type '(int) -> int', which does not implement it";
  const std::string println = "which 'io::println' requires of 'T': its ";
  const std::string noToString = "no method 'toString' on type ";
  const std::string notShow = "which does not implement trait 'Showable': its ";
  expect("'S' does not implement trait 'Showable', " + println + "field 'f' " +
         fn);
  expect(noToString + "'S', " + notShow + "field 'f' " + fn);
  expect("'(int, (int) -> int)' does not implement trait 'Showable', " +
         println + "element 1 " + fn);
  expect(noToString + "'(int, S)', " + notShow +
         "element 1 has type 'S', whose field 'f' " + fn);
  expect("'Outer' does not implement trait 'Showable', " + println +
         "field 's' has type 'S', whose field 'f' " + fn);
  expect(noToString + "'O', " + notShow +
         "field 'g' has type '((int) -> int)?', which does not implement it");
  expect("'E' does not implement trait 'Showable', " + println +
         "field 'h' of variant 'F' " + fn);
  expect(noToString + "'E', " + notShow + "field 'h' of variant 'F' " + fn);
  expect("'S?' does not implement trait 'Showable', " + println + "field 'f' " +
         fn);
  expect(noToString + "'S?', " + notShow + "field 'f' " + fn);
  expect(
      "'S' does not implement trait 'Showable', which 'show' requires of 'X': "
      "its field 'f' " +
      fn);
  expect(noToString + "'Maybe<(int) -> int>', " + notShow +
         "field 'v' of variant 'Just' " + fn);
  expect("'((int) -> int)?' does not implement trait 'Showable', which "
         "'io::println' requires of 'T'\n");
  EXPECT_EQ(r.ErrorCount, 13) << r.Diagnostics;
}

// An aggregate whose parts share their types (a DAG) is decided part by
// part, each type once per question (Sema::TextQuery), and a part with no
// text is named through every level down to it.
TEST(Traits, ShowThroughSharedPartsNamesTheWholePath) {
  auto r = semaCheck(R"(import ::io;
struct F { f: (int) -> int; }
enum E0 { Z, Y(g: F) }
enum E1 { A(x: E0), B(y: E0), C(z: E0) }
enum E2 { A(x: E1), B(y: E1), C(z: E1) }
struct Ok1 { a: (int, char); b: (int, char); }
struct Ok2 { a: Ok1; b: Ok1; c: Ok1?; }
fn main() -> int {
  io::println(Ok2(Ok1((1, 'a'), (2, 'b')), Ok1((3, 'c'), (4, 'd')), None));
  io::println(E2::C(E1::A(E0::Z)));
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find(
                "'E2' does not implement trait 'Showable', which 'io::println' "
                "requires of 'T': its field 'x' of variant 'A' has type 'E1', "
                "whose field 'x' of variant 'A' has type 'E0', whose field 'g' "
                "of variant 'Y' has type 'F', whose field 'f' has type '(int) "
                "-> int', which does not implement it"),
            std::string::npos)
      << r.Diagnostics;
}

// The aggregates whose parts all show themselves do, through every form:
// printed, `toString()`, an optional of one, a `T is Showable` bound, nested. A
// function value inside a class does not matter: an object shows itself
// through `Obj`.
TEST(Traits, AnAggregateOfShowPartsIsShow) {
  auto r = semaCheck(R"(import ::io;
class Handler { f: (int) -> int; }
impl Handler { fn __init__() { self.f = fn(x: int) => x; } }
struct P { x: int; name: Str; h: Handler; }
struct Q { p: P; at: (float, char?); }
enum E { A(q: Q), B(n: int?), N }
enum Maybe<X> { Just(v: X), Nothing }
fn show<X is Showable>(x: view X) -> Str { return x.toString(); }
fn mkQ(n: int) -> Q { return Q(P(n, "p", Handler()), (2.5, None)); }
fn main() -> int {
  p = P(1, "p", Handler());
  q = mkQ(1);
  io::println(p);
  io::println(q.toString());
  io::println((1, mkQ(2)));
  io::println(E::A(mkQ(3)));
  io::println(E::B(None).toString());
  o: Q? = None;
  io::println(o);
  io::println(o.toString());
  m: Maybe<Q> = Maybe::Just(move q);
  return show(m).len() + show((move p, E::N)).len();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0) << r.Diagnostics;
}

// A struct's `toString` is built in, so one with a part that has no text
// cannot implement `Showable` with an `impl` block; one whose parts all
// have one already does.
TEST(Traits, AStructWithoutATextWritesItsOwn) {
  auto r = semaCheck(R"(struct S { f: (int) -> int; }
struct P { x: int; }
struct Q { f: (int) -> int; }
impl Showable for S;
impl Showable for P;
impl Showable for Q { view fn toString() -> Str { return "q"; } }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":4:1: error: struct 'S' does not implement 'view fn "
                "toString() -> Str' of trait 'Showable'",
                ":5:1: error: struct 'P' already implements 'Showable'"});
  EXPECT_EQ(r.ErrorCount, 2) << r.Diagnostics;
}

// int, bool, char and Str implement `Hashable`: `n.hash()` is an `int`.  A
// class implements it with an `impl Hashable for` block; float, enums and
// other classes do not.
TEST(Traits, BuiltinHashable) {
  auto r = semaCheck(R"(enum Color { Red }
class Key { id: int; }
impl Hashable for Key { view fn hash() -> int { return self.id; } }
class Plain { n: int; }
fn h<T is Hashable>(x: view T) -> int { return x.hash(); }
fn main() -> int {
  n = 3;
  s = "s";
  k: int = n.hash() + True.hash() + 'c'.hash() + s.hash() + "t".hash();
  k = k + h(n) + h(False) + h('x') + h("s") + h(Key(1));
  n.hash(1);
  h(1.5);
  h(Color::Red);
  h(Plain(1));
  return k;
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"method 'hash' expects 0 argument(s), got 1",
                "'float' does not implement trait 'Hashable', which 'h' "
                "requires of 'T'",
                "'Color' does not implement trait 'Hashable', which 'h' "
                "requires of 'T'",
                "'Plain' does not implement trait 'Hashable', which 'h' "
                "requires of 'T'"});
  EXPECT_EQ(r.ErrorCount, 4) << r.Diagnostics;
}

TEST(Traits, HashableIsBuiltin) {
  auto r = semaCheck(R"(trait Hashable { view fn hash() -> int; }
class K { n: int; }
impl Hashable for K { fn hash() -> Str { return ""; } }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"'Hashable' is a builtin trait and cannot be redeclared"});
}

// int, float, bool, char, enums and tuples are ValueTypes; Str, classes and
// optionals are not, and a class cannot implement it.
TEST(Traits, BuiltinValueType) {
  auto r = semaCheck(R"(enum Color { Red }
class P { x: int; }
impl ValueType for P;
fn v<T is ValueType>(x: view T) -> int { return 1; }
fn main() -> int {
  n: int? = 1;
  k: int = v(1) + v(2.5) + v(True) + v('c') + v(Color::Red) + v((1, "s"));
  k = k + v("s") + v(P(1)) + v(n);
  return k;
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"class 'P' cannot implement 'ValueType': a class is shared "
                "by reference, not held in place",
                "'Str' does not implement trait 'ValueType', which 'v' "
                "requires of 'T'",
                "'P' does not implement trait 'ValueType', which 'v' "
                "requires of 'T'",
                "'int?' does not implement trait 'ValueType', which 'v' "
                "requires of 'T'"});
  EXPECT_EQ(r.ErrorCount, 4) << r.Diagnostics;
}

// A method meets a requirement with its forms too (#560): a call through a
// bound hands and holds each part as the requirement declares it, so a
// unique parameter for a `shared` one, or a `shared` result for a unique
// one, is refused at the method, in a block and in a class's body alike,
// and the message spells the forms.
TEST(Trait, ARequirementIsMetWithItsForms) {
  auto r = semaCheck(R"(class Node { id: int; }
trait T {
  fn take(x: shared view Node);
  fn make() -> Node;
  fn keep(x: shared Node) -> shared Node;
}
class K is T;
impl K {
  fn take(x: Node) { }
  fn make() -> shared view Node { return Node(1); }
  fn keep(x: shared view Node) -> shared Node { return Node(2); }
}
class L is T {
  fn take(x: mutex Node) { }
  fn make() -> Node { return Node(1); }
  fn keep(x: shared Node) -> shared view Node { return Node(3); }
}
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(
      r, {"9:3: error: 'fn take(Node) -> void' of class 'K' does not "
          "match 'fn take(shared view Node) -> void' of trait 'T'",
          "10:3: error: 'fn make() -> shared view Node' of class 'K' does not "
          "match 'fn make() -> Node' of trait 'T'",
          "11:3: error: 'fn keep(shared view Node) -> shared Node' of "
          "class 'K' does not match 'fn keep(shared Node) -> "
          "shared Node' of trait 'T'",
          "14:3: error: 'fn take(mutex Node) -> void' of class 'L'",
          "16:3: error: 'fn keep(shared Node) -> shared view Node' of "
          "class 'L'"});
  EXPECT_EQ(r.ErrorCount, 5) << r.Diagnostics;
  // The forms the requirement declares, and its type arguments give, meet
  // it; a plain `view` takes what any `view` takes.
  auto ok = semaCheck(R"(class Node { id: int; }
trait T<A> {
  fn take(x: shared view Node);
  fn make() -> shared view Node;
  fn give(x: A) -> A;
  view fn look(x: view A) -> int;
}
class K is T<shared view Node>;
impl K {
  fn take(x: shared view Node) { }
  fn make() -> shared view Node { return Node(1); }
  fn give(x: shared view Node) -> shared view Node { return x; }
  view fn look(x: view Node) -> int { return x.id; }
}
class M is T<shared Node>;
impl M {
  fn take(x: shared view Node) { }
  fn make() -> shared view Node { return Node(1); }
  fn give(x: shared Node) -> shared Node { return x; }
  view fn look(x: view Node) -> int { return x.id; }
}
fn use<X is T<shared view Node>>(k: X, n: shared view Node) -> int {
  k.take(n);
  return k.look(k.give(n));
}
fn main() -> int {
  n: shared view Node = Node(5);
  return use(K(), n);
}
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
}

// What a block's trait names whatever the instance is, a part that names
// no type parameter or a form no argument makes right, is one error at the
// block, with an instance or without, and none at an instance's request
// (#418, #433).  What an argument makes wrong is that instance's.
TEST(Trait, ABlocksTraitIsCheckedOnceAtTheBlock) {
  struct Case {
    const char *Program;
    const char *Errors;
  };
  const char *const head = "trait Conv<Q> { view fn cv() -> int; }\n"
                           "class Other<W is Copyable> { w: W; }\n"
                           "class Node { n: int; }\n";
  const Case cases[] = {
      // No instance, two, and two made in a field's type before the block.
      {"class Box<T> { v: T; }\n"
       "impl Conv<Other<Node>> for Box<T> { view fn cv() -> int { return 1; } "
       "}\n"
       "fn main() -> int { return 0; }\n",
       ":5:1: error: 'Node' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': a unique reference, a 'Str' or a future is "
       "move-only\n"},
      {"class Box<T> { v: T; }\n"
       "impl Conv<Other<Node>> for Box<T> { view fn cv() -> int { return 1; } "
       "}\n"
       "fn main() -> int { let a = Box<int>(1); let b = Box<bool>(True); "
       "return a.cv(); }\n",
       ":5:1: error: 'Node' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': a unique reference, a 'Str' or a future is "
       "move-only\n"},
      {"class H { b: Box<int>; c: Box<bool>?; }\n"
       "class Box<T> { v: T; }\n"
       "impl Conv<Other<Node>> for Box<T> { view fn cv() -> int { return 1; } "
       "}\n"
       "fn main() -> int { let h = H(Box<int>(1), None); return h.b.cv(); }\n",
       ":6:1: error: 'Node' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': a unique reference, a 'Str' or a future is "
       "move-only\n"},
      // Inside a part that names one.
      {"class Box<T> { v: T; }\n"
       "impl Conv<(T, Other<Node>)> for Box<T> { view fn cv() -> int { return "
       "1; } }\n"
       "fn main() -> int { let a = Box<int>(1); return 0; }\n",
       ":5:1: error: 'Node' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': a unique reference, a 'Str' or a future is "
       "move-only\n"},
      {"class Box<T> { v: T; }\n"
       "impl Conv<[int]> for Box<T> { view fn cv() -> int { return 1; } }\n"
       "fn main() -> int { return 0; }\n",
       ":5:1: error: type argument 1 of trait 'Conv' has type '[int]': a slice "
       "can only be a 'view' or 'edit' parameter, and an array has a length "
       "('[int; 3]')\n"},
      // A form wrong for every argument, worded with the parameter; an `is`
      // entry's too.
      {"class Box<T> { v: T; }\n"
       "impl Conv<[T]> for Box<T> { view fn cv() -> int { return 1; } }\n"
       "fn main() -> int { let a = Box<int>(1); let b = Box<bool>(True); "
       "return 0; }\n",
       ":5:1: error: type argument 1 of trait 'Conv' has type '[T]': a slice "
       "can only be a 'view' or 'edit' parameter, and an array has a length "
       "('[T; 3]')\n"},
      {"class L<T> is Conv<[T]> { v: T; }\n"
       "fn main() -> int { let a = L<int>(1); let b = L<bool>(True); return "
       "0; }\n",
       ":4:15: error: type argument 1 of trait 'Conv' has type '[T]': a slice "
       "can only be a 'view' or 'edit' parameter, and an array has a length "
       "('[T; 3]')\n"},
      {"class Box<T> { v: T; }\n"
       "impl Conv<atomic (T, int)> for Box<T> { view fn cv() -> int { return "
       "1; } }\n"
       "fn main() -> int { let a = Box<int>(1); return 0; }\n",
       ":5:1: error: 'atomic' qualifies a reference; '(T, int)' is a value: "
       "box it ('mem::Box<(T, int)>') to share what it holds\n"},
      // What the argument makes wrong, at each instance that does.
      {"class Box<T> { v: T; }\n"
       "impl Conv<Other<T>> for Box<T> { view fn cv() -> int { return 1; } }\n"
       "fn main() -> int { let a = Box<int>(1); let b = Box<Node>(Node(1)); "
       "let c = Box<Str>(\"x\"); return a.cv(); }\n",
       ":5:1: error: 'Node' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': a unique reference, a 'Str' or a future is move-only\n"
       ":6:49: note: in instantiation of 'Box<Node>' requested here\n"
       ":5:1: error: 'Str' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': a unique reference, a 'Str' or a future is move-only\n"
       ":6:77: note: in instantiation of 'Box<Str>' requested here\n"},
  };
  for (const Case &c : cases) {
    const std::string program = std::string(head) + c.Program;
    auto r = semaCheck(program);
    EXPECT_EQ(errorsAndNotes(r.Diagnostics), c.Errors) << program;
  }
}
