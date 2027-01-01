// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: the traits a type declares in its header, `class B extn A is
// Named { ... }` (docs/language/06-traits.md).  Each entry means
// `impl Named for B;`: its methods are found in the class body, an `impl`
// block, an `impl ... for` block or a superclass, and a missing one is
// reported at the entry with the method to write, which compiles when
// written.  A trait the type has by its structure, built in or from a
// superclass is a claim, checked and adding nothing; a generic type's list
// is checked per instance; an enum's, which has no blocks, is checked
// itself.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace paykan::test;

namespace {

void expectAll(const SemaResult &r, std::initializer_list<const char *> diags) {
  for (const char *d : diags)
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
}

/// @p r has exactly @p n errors.
void expectErrors(const SemaResult &r, unsigned n) {
  EXPECT_FALSE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, n) << r.Diagnostics;
}

void expectOk(const SemaResult &r) {
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
}

/// The method a missing-method message tells to add, between "add '" and
/// "' in an 'impl ", and the block it names.
std::pair<std::string, std::string> advice(const std::string &diags) {
  const std::string add = "add '";
  const std::string in = "' in an 'impl ";
  size_t a = diags.find(add);
  size_t b = a == std::string::npos ? a : diags.find(in, a);
  if (b == std::string::npos)
    return {"", ""};
  size_t c = diags.find("' block", b);
  return {diags.substr(a + add.size(), b - a - add.size()),
          diags.substr(b + in.size(), c - b - in.size())};
}

} // namespace

// Each requirement met where any `impl ... for` block finds it: the class
// body, an `impl` block, an `impl ... for` block with methods, a superclass;
// `Self` and the trait's type arguments substituted.
TEST(TraitList, MethodsAreFoundWhereABlocksAre) {
  expectOk(semaCheck(R"(trait Named { view fn name() -> Str; }
trait Conv<T> { view fn conv(x: view T) -> Self; }
trait Sized { view fn size() -> int; }
class A is Named & Conv<int> & Sized {
  n: int;
  view fn name() -> Str => "a";
}
impl A {
  view fn conv(x: view int) -> A => A(x);
}
impl Sized for A {
  view fn size() -> int => self.n;
}
class B extn A is Named & Sized;
struct S is Named & Conv<Str> { n: int; }
impl S {
  view fn name() -> Str => "s";
  view fn conv(x: view Str) -> S => S(x.len());
}
fn name<T is Named>(t: view T) -> Str => t.name();
fn main() -> int {
  let b = B(1);
  return name(b).len() + name(S(1)).len() + b.size();
}
)"));
}

// The missing method is reported at its entry: what to write, and where.
TEST(TraitList, MissingMethodIsReportedAtTheEntry) {
  const char *src = R"(trait Named { view fn name() -> Str; }
class A { n: int; }
class B extn A is Named;
fn main() -> int { return 0; }
)";
  auto r = semaCheck(src);
  expectErrors(r, 1);
  expectAll(r, {":3:19: error: 'B' is 'Named' but has no method 'name': add "
                "'view fn name() -> Str' in an 'impl B' block"});
}

// What the message says to add compiles where it says, for each shape of
// requirement: modes, a `shared fn`, `Self`, a trait's type arguments, a
// result's mode and errors, an `async fn`, and a generic type's block.
TEST(TraitList, TheAdviceCompilesWhenWritten) {
  struct Case {
    const char *Decls;  ///< the trait and its type's declaration
    const char *Advice; ///< the method the message names
    const char *Block;  ///< the block it names
    const char *Body;   ///< a body for it
  };
  const Case cases[] = {
      {"trait Named { view fn name() -> Str; }\n"
       "class A is Named { n: int; }",
       "view fn name() -> Str", "A", "{ return \"a\"; }"},
      {"trait Conv<T> { fn conv(x: view T, n: edit int) -> Self; }\n"
       "class A is Conv<Str> { n: int; }",
       "fn conv(x: view Str, n: edit int) -> A", "A",
       "{ n = 1; return A(x.len()); }"},
      {"trait Peer { shared fn peer(other: view Self) -> bool; }\n"
       "class A is Peer { n: int; }",
       "shared fn peer(other: view A) -> bool", "A",
       "{ return self.n == other.n; }"},
      {"trait Get { view fn get() -> view Str; }\n"
       "struct S is Get { s: Str; }",
       "view fn get() -> view Str", "S", "{ return self.s; }"},
      {"class Bad { n: int; }\n"
       "impl Bad { view fn message() -> Str { return \"bad\"; } }\n"
       "impl Raisable for Bad;\n"
       "trait Try { fn run(n: int) -> int ! Bad; }\n"
       "struct S is Try { n: int; }",
       "fn run(n: int) -> int ! Bad", "S",
       "{ if n > 0 { raise Bad(n); } return n; }"},
      {"trait Job { async fn run() -> int; }\n"
       "class W is Job { n: int; }",
       "async fn run() -> int", "W", "{ return self.n; }"},
      {"trait Named { view fn name() -> Str; }\n"
       "trait Conv<T> { view fn conv(x: T) -> Self; }\n"
       "class Box<T> is Conv<T> { v: T; }\n"
       "fn make() -> Box<int> { return Box<int>(1); }",
       "view fn conv(x: T) -> Box<T>", "Box<T>", "{ return Box<T>(move x); }"},
      {"struct Pair<A, B> is Raisable { a: A; b: B; }\n"
       "fn make() -> Pair<int, Str> { return Pair<int, Str>(1, \"a\"); }",
       "view fn message() -> Str", "Pair<A, B>", "{ return \"pair\"; }"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.Decls);
    const std::string decls = c.Decls;
    auto r = semaCheck(decls + "\nfn main() -> int { return 0; }\n");
    EXPECT_FALSE(r.Ok);
    auto [method, block] = advice(r.Diagnostics);
    EXPECT_EQ(method, c.Advice) << r.Diagnostics;
    EXPECT_EQ(block, c.Block) << r.Diagnostics;
    std::string applied = decls;
    for (const std::string &part :
         {std::string("\nimpl "), block, std::string(" {\n  "), method,
          std::string(" "), std::string(c.Body)})
      applied += part;
    applied += "\n}\nfn main() -> int { return 0; }\n";
    expectOk(semaCheck(applied));
  }
}

// A generic type's list is checked per instance, as its `impl ... for`
// blocks are: an instance that meets it, and one that does not.
TEST(TraitList, AGenericTypesListIsCheckedPerInstance) {
  const char *decls = R"(trait Shown { view fn shown() -> Str; }
struct Pair<T> is Copyable & Shown { a: T; }
impl Pair<T is Showable> {
  view fn shown() -> Str => "pair";
}
)";
  expectOk(semaCheck(std::string(decls) +
                     "fn main() -> int { let p = Pair<int>(1); let q = p; "
                     "return q.shown().len(); }\n"));
  auto r = semaCheck(std::string(decls) +
                     "fn main() -> int { let p = Pair<Str>(\"a\"); return 0; "
                     "}\n");
  expectErrors(r, 1);
  expectAll(r, {":2:19: error: struct 'Pair<Str>' is not 'Copyable': its "
                "field 'a' has type 'Str', which is not Copyable"});
  // An instance the `impl` block does not apply to has no `shown`.
  r = semaCheck(std::string(decls) +
                "fn inc(n: int) -> int => n + 1;\n"
                "fn main() -> int { let p = Pair<(int) -> int>(inc); return 0; "
                "}\n");
  expectErrors(r, 1);
  expectAll(r, {":2:30: error: 'Pair<(int) -> int>' is 'Shown' but has no "
                "method 'shown': add 'view fn shown() -> Str' in an 'impl "
                "Pair<T>' block"});
}

// What a type has by its structure, built in or from a superclass may be
// listed: a claim, which compiles when it is true.
TEST(TraitList, TrueClaimsCompile) {
  expectOk(semaCheck(R"(trait Named { view fn name() -> Str; }
class Bad { n: int; }
impl Bad { view fn message() -> Str => "bad"; }
impl Raisable for Bad;
class Worse extn Bad is Raisable & Showable & Deinitializable & Sendable;
class Base is Named { view fn name() -> Str => "base"; }
class Derived extn Base is Named;
struct S is Copyable & Showable & ValueType & Sendable & Cloneable { a: int; }
struct U is Cloneable & Sendable { s: Str; n: int; }
struct D is Deinitializable { a: int; }
impl D { fn __deinit__() {} }
enum E is Copyable & Showable & Cloneable & Sendable & ValueType { X(n: int), Y }
enum F is Cloneable & Sendable { X(s: Str), Y(u: U) }
struct P<T> is Copyable & ValueType { a: T; }
fn main() -> int {
  let p = P<int>(1);
  let q = p;
  return q.a;
}
)"));
}

// A claim that is not true says why, as a bound check does.
TEST(TraitList, FalseClaimsSayWhy) {
  struct Case {
    const char *Src;
    const char *Message;
  };
  const Case cases[] = {
      {"class A is Copyable { n: int; }",
       "class 'A' is not 'Copyable': a unique reference is not Copyable"},
      {"struct S is Copyable { name: Str; n: int; }",
       "struct 'S' is not 'Copyable': its field 'name' has type 'Str', "
       "which is not Copyable"},
      {"struct S is Copyable { n: int; }\nimpl S { fn __deinit__() {} }",
       "struct 'S' is not 'Copyable': a struct with a '__deinit__' is "
       "move-only"},
      {"enum E is Copyable { X(s: Str), Y }",
       "enum 'E' is not 'Copyable': its field 's' of variant 'X' has type "
       "'Str', which is not Copyable"},
      {"class C { n: int; }\nstruct S is Sendable { c: shared view C; }",
       "struct 'S' is not 'Sendable': field 'c' is 'shared view C': a 'shared' "
       "reference is aliased on its own thread"},
      {"class A is ValueType;",
       "class 'A' is not 'ValueType': a class is shared by reference, not "
       "held in place"},
      {"struct S is Deinitializable { n: int; }",
       "struct 'S' is not 'Deinitializable': it declares no '__deinit__' (a "
       "struct is Deinitializable with one)"},
      {"enum E is Deinitializable { X }",
       "enum 'E' is not 'Deinitializable': an enum has no '__deinit__'"},
      {"struct S is Showable { f: (int) -> int; }",
       "struct 'S' is not 'Showable': its field 'f' has type '(int) -> "
       "int', which does not implement it"},
      {"enum E is Showable { X(f: (int) -> int) }",
       "enum 'E' is not 'Showable': its field 'f' of variant 'X' has type "
       "'(int) -> int', which does not implement it"},
      {"class Node { k: int; }\nenum E is Cloneable { X(s: Str), Y(n: Node) }",
       "enum 'E' is not 'Cloneable': its field 'n' of variant 'Y' ('Node') is "
       "not Cloneable"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.Src);
    auto r =
        semaCheck(std::string(c.Src) + "\nfn main() -> int { return 0; }\n");
    expectErrors(r, 1);
    expectAll(r, {c.Message});
  }
}

// Only the list takes a claim: `impl ... for` keeps its errors.
TEST(TraitList, ImplForKeepsItsErrors) {
  auto r = semaCheck(R"(struct S { a: int; }
impl Copyable for S;
impl Showable for S;
fn main() -> int { return 0; }
)");
  expectErrors(r, 2);
  expectAll(r, {"'Copyable' is built in: a type is Copyable by what it holds, "
                "and cannot be implemented",
                "struct 'S' already implements 'Showable'"});
}

// `Cloneable` keeps its rule: listed on a class without a `clone`, the
// compiler writes one; a struct whose fields are Cloneable has its own
// built in; any other struct writes one.
TEST(TraitList, CloneableKeepsItsRule) {
  expectOk(semaCheck(R"(class Node is Cloneable { key: int; name: Str; }
class Leaf extn Node is Cloneable;
struct T is Cloneable { s: Str; }
fn main() -> int {
  let n = Node(1, "a");
  let c = n.clone();
  let l = Leaf(2, "b");
  let d = l.clone();
  let t = T("x").clone();
  return c.key + d.key + t.s.len();
}
)"));
  auto r = semaCheck(R"(class Node { key: int; }
struct S is Cloneable { n: Node; }
fn main() -> int { return 0; }
)");
  expectErrors(r, 1);
  expectAll(r, {":2:13: error: 'S' is 'Cloneable' but has no method 'clone': "
                "add 'view fn clone() -> S' in an 'impl S' block"});
}

// A trait declared both ways is declared once, by a class, a struct or an
// enum; named twice in one list, it is an error.
TEST(TraitList, BothWaysOnceButNotTwiceInAList) {
  expectOk(semaCheck(R"(trait Named { view fn name() -> Str; }
class A is Named & Cloneable { n: int; }
impl Named for A { view fn name() -> Str => "a"; }
impl Cloneable for A { view fn clone() -> A => A(self.n); }
struct S is Raisable { n: int; }
impl Raisable for S { view fn message() -> Str => "s"; }
enum F is Named { X, Y }
impl Named for F { view fn name() -> Str => "f"; }
trait Conv<Q> { view fn cv() -> int; }
enum E<T> is Conv<T> { P(v: T), Q }
impl Conv<T> for E<T> { view fn cv() -> int => 1; }
fn main() -> int {
  let e = E<int>::Q;
  let g = E<bool>::Q;
  return A(1).clone().name().len() + F::X.name().len() + e.cv();
}
)"));
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
class A is Named & Showable & Named { view fn name() -> Str => "a"; }
enum E is Copyable & Copyable { X }
fn main() -> int { return 0; }
)");
  expectErrors(r, 2);
  expectAll(r, {":2:31: error: class 'A' lists 'Named' twice: a trait is "
                "named once in an 'is' list",
                ":3:22: error: enum 'E' lists 'Copyable' twice: a trait is "
                "named once in an 'is' list"});
}

// An entry whose trait a bounded `impl ... for` block of the type also
// declares is an error at the entry: the entry declares it for every
// instance, the block only for some, and neither is dropped silently.  (The
// entry won: `Box<Node>` was told it cannot derive a `clone`.)  An enum's
// too, which an instance whose argument breaks the bound does not report
// again.  An unbounded block still means the trait once.
TEST(TraitList, AnEntryAndABoundedBlockOfItsTraitIsAnError) {
  auto r = semaCheck(R"(class Node { v: int; }
class Box<T> is Cloneable { v: T; }
impl Cloneable for Box<T is Cloneable>;
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
fn main() -> int { let a = Box(1).clone(); let b = Box(Node(1)); return 0; }
)");
  expectErrors(r, 1);
  expectAll(r, {":2:17: error: class 'Box' lists 'Cloneable' and also has a "
                "bounded block for it: drop one"});
  r = semaCheck(R"(trait Conv<Q> { view fn cv() -> int; }
class Box<T> is Named & Conv<T> { v: T; }
trait Named { view fn name() -> Str; }
impl Named for Box<T> { view fn name() -> Str => "box"; }
impl Conv<U> for Box<U is Copyable> { view fn cv() -> int => 1; }
struct S<T> is Cloneable { v: T; }
impl Cloneable for S<T is Copyable>;
enum E<T> is Conv<T> { A(v: T), B }
impl Conv<U> for E<U is Copyable> { view fn cv() -> int => 1; }
class Node { n: int; }
fn main() -> int { let a = E<int>::B; let b = E<Node>::B; return 0; }
)");
  expectErrors(r, 3);
  expectAll(r, {":2:25: error: class 'Box' lists 'Conv<T>' and also has a "
                "bounded block for it: drop one",
                ":6:16: error: struct 'S' lists 'Cloneable' and also has a "
                "bounded block for it: drop one",
                ":8:14: error: enum 'E' lists 'Conv<T>' and also has a "
                "bounded block for it: drop one"});
  expectOk(semaCheck(R"(class Box<T> is Cloneable { v: T; }
impl Cloneable for Box<T>;
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
fn main() -> int { let a = Box(1).clone(); return 0; }
)"));
}

// A list names traits: a class, a struct, an enum, a builtin type or an
// unknown name is an error at its entry.
TEST(TraitList, OnlyTraitsAreListed) {
  auto r = semaCheck(R"(class A { n: int; }
struct S { n: int; }
enum E { X }
class B is A & S & E & Nope & int & Str & Box<int>;
fn main() -> int { return 0; }
)");
  expectErrors(r, 7);
  expectAll(r, {":4:12: error: 'A' is not a trait",
                ":4:16: error: 'S' is not a trait",
                ":4:20: error: 'E' is not a trait",
                ":4:24: error: unknown trait 'Nope'",
                ":4:31: error: 'int' is not a trait",
                ":4:37: error: 'Str' is not a trait",
                ":4:43: error: unknown trait 'Box'"});
}

// An enum has no `impl` blocks: its built-in traits are claims, a trait
// without methods it implements, and one with methods it cannot meet.
TEST(TraitList, EnumLists) {
  expectOk(semaCheck(R"(trait Marker;
enum Color is Marker & Copyable & Showable { Red, Green }
enum Maybe<T> is Marker & Copyable { Just(v: T), Nothing }
fn mark<T is Marker>(t: T) -> int => 1;
fn main() -> int {
  let m: Maybe<int> = Maybe::Just(1);
  return mark(Color::Red) + mark(m);
}
)"));
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
enum Color is Named & Hashable { Red }
fn main() -> int { return 0; }
)");
  expectErrors(r, 2);
  expectAll(r, {":2:15: error: 'Color' is 'Named' but has no method 'name': "
                "add it in an 'impl Color' block",
                ":2:23: error: 'Color' is 'Hashable' but has no method "
                "'hash': add it in an 'impl Color' block"});
  // Per instance.
  r = semaCheck(R"(enum Maybe<T> is Copyable { Just(v: T), Nothing }
fn main() -> int { let m: Maybe<Str> = Maybe::Nothing; return 0; }
)");
  expectErrors(r, 1);
  expectAll(r, {":1:18: error: enum 'Maybe<Str>' is not 'Copyable': its "
                "field 'v' of variant 'Just' has type 'Str', which is not "
                "Copyable"});
}

// A class without a body has the default `__init__` (its superclass
// constructor's arguments), `impl` blocks, and may be final.
TEST(TraitList, ClassWithoutABody) {
  expectOk(semaCheck(R"(class Bad { code: int; }
impl Bad {
  fn __init__(code: int) { self.code = code; }
  view fn message() -> Str => "bad";
}
impl Raisable for Bad;
class NotFound extn Bad;
final class Denied extn Bad is Raisable;
impl Denied {
  view fn twice() -> int => self.code * 2;
}
class Empty;
fn find(n: int) -> int ! NotFound | Denied {
  if n == 0 {
    raise NotFound(404);
  }
  if n == 1 {
    raise Denied(403);
  }
  return n;
}
fn main() -> int {
  let e = Empty();
  match find(2) {
    v: int { return v; }
    ! d: Denied { return d.twice(); }
    _ { return 1; }
  }
}
)"));
  auto r = semaCheck(R"(final class A;
class B extn A;
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
}

// `is` stays a name outside a type declaration's header.
TEST(TraitList, IsIsAName) {
  expectOk(semaCheck(R"(class Is { is: int; }
impl Is {
  view fn is() -> int => self.is;
}
fn check(is: int) -> int => is + 1;
fn main() -> int {
  let is = Is(1);
  return check(is.is());
}
)"));
}

// A message that tells how to make a type Cloneable or Raisable advises its
// `is` list, keeping its header as written (a bodiless class's too), or
// adding to the list it has; an `is` entry's block is never quoted as a
// block the program wrote.
TEST(TraitList, AdviceNamesTheList) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
class Node { v: int; }
class Holder is Cloneable { n: Node; }
class Shape is Cloneable { v: int; }
class Circle extn Shape;
class Sq extn Shape is Named { view fn name() -> Str => "sq"; }
final class Fin<T is Showable> extn Shape { w: T; }
impl Fin<T> { fn __init__(w: T) { __super__(0); self.w = move w; } }
class Q { v: int; }
struct R { v: int; }
impl R { view fn message() -> Str => "r"; }
class W is Named { view fn name() -> Str => "w"; }
fn fails() -> ! Q | R | W { }
class Gen<T> { v: T; }
impl Gen<T> { fn __init__(v: T) { self.v = move v; } }
class Bad { n: Node; }
class Link { next: Link?; }
fn main() -> int {
  let m = Node(1).clone();
  let g = Gen(1).clone();
  let b = Bad(Node(1)).clone();
  let l = Link(None).clone();
  let f = Fin<int>(1);
  return 0;
}
)");
  expectAll(
      r,
      {":5:1: error: class 'Circle' inherits 'Cloneable' from 'Shape', whose "
       "'clone' makes a 'Shape': declare it 'class Circle extn Shape is "
       "Cloneable' to derive its own, or write a 'clone' of its own",
       ":6:1: error: class 'Sq' inherits 'Cloneable' from 'Shape', whose "
       "'clone' makes a 'Shape': add 'Cloneable' to Sq's 'is' list to derive "
       "its own, or write a 'clone' of its own",
       ":7:1: error: class 'Fin<int>' inherits 'Cloneable' from 'Shape', "
       "whose 'clone' makes a 'Shape': declare it 'final class Fin<T is "
       "Showable> extn Shape is Cloneable' to derive its own",
       ":3:17: error: class 'Holder' cannot derive 'clone': its field 'n' "
       "('Node') has no clone: a class is Cloneable only when declared so: "
       "declare it 'class Node is Cloneable'; write the 'clone' instead",
       ":13:17: error: 'Q' in '! Q | R | W' does not implement trait "
       "'Raisable': declare it 'class Q is Raisable', and add 'view fn "
       "message() -> Str' in an 'impl Q' block",
       ":13:21: error: 'R' in '! Q | R | W' does not implement trait "
       "'Raisable': declare it 'struct R is Raisable'\n",
       ":13:25: error: 'W' in '! Q | R | W' does not implement trait "
       "'Raisable': add 'Raisable' to W's 'is' list, and add 'view fn "
       "message() -> Str' in an 'impl W' block",
       ":19:11: error: class 'Node' is not Cloneable: declare it 'class Node "
       "is Cloneable' to derive its 'clone', or write one",
       ":20:11: error: class 'Gen<int>' is not Cloneable: declare it 'class "
       "Gen<T> is Cloneable' to derive its 'clone', or write one",
       // Declared so, it could not derive one.
       ":21:11: error: class 'Bad' is not Cloneable: it cannot derive a "
       "'clone' (its field 'n' ('Node') has no clone): write one",
       // Its own field is the clone being derived.
       ":22:11: error: class 'Link' is not Cloneable: declare it 'class Link "
       "is Cloneable' to derive its 'clone', or write one"});
  EXPECT_EQ(r.Diagnostics.find("impl Cloneable for"), std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("impl Raisable for"), std::string::npos)
      << r.Diagnostics;
  // An `impl Cloneable for` block the program wrote is quoted as before.
  r = semaCheck(R"(class Node { v: int; }
class Holder { n: Node; }
impl Cloneable for Holder;
fn main() -> int { return 0; }
)");
  expectAll(r, {":3:1: error: 'impl Cloneable for Holder;' cannot derive "
                "'clone': its field 'n' ('Node') has no clone"});
  // The advice, applied as written, compiles.
  expectOk(semaCheck(R"(trait Named { view fn name() -> Str; }
class Node is Cloneable { v: int; }
class Holder is Cloneable { n: Node; }
class Shape is Cloneable { v: int; }
class Circle extn Shape is Cloneable;
class Sq extn Shape is Named & Cloneable { view fn name() -> Str => "sq"; }
final class Fin<T is Showable> extn Shape is Cloneable { w: T; }
impl Fin<T> { fn __init__(w: T) { __super__(0); self.w = move w; } }
class Q is Raisable { v: int; }
impl Q { view fn message() -> Str => "q"; }
struct R is Raisable { v: int; }
impl R { view fn message() -> Str => "r"; }
class W is Named & Raisable { view fn name() -> Str => "w"; }
impl W { view fn message() -> Str => "w"; }
fn fails() -> ! Q | R | W { }
class Gen<T> is Cloneable { v: T; }
impl Gen<T> { fn __init__(v: T) { self.v = move v; } }
class Link is Cloneable { next: Link?; }
fn main() -> int {
  let m = Node(1).clone();
  let g = Gen(1).clone();
  let l = Link(None).clone();
  let f = Fin<int>(1).clone();
  return m.v;
}
)"));
}

// What a generic enum's list names is checked once, of the template, as a
// generic class's is: with no instance, and not again for each one.
TEST(TraitList, AGenericEnumsNamesAreCheckedOnce) {
  const char *decls = R"(trait Conv<U> { view fn conv() -> U; }
trait Tag;
enum K<T> is Nope & int & Tag<int> & Conv & Conv<Nope2> & Tag { X(v: T) }
)";
  const std::string errors[] = {
      ":3:14: error: unknown trait 'Nope'",
      ":3:21: error: 'int' is not a trait",
      ":3:27: error: trait 'Tag' expects 0 type argument(s), got 1",
      ":3:38: error: trait 'Conv' expects 1 type argument(s), got 0",
      std::string(":3:45: error: type argument 1 of trait 'Conv' has ") +
          "unknown class type 'Nope2'",
  };
  for (const char *main :
       {"fn main() -> int { return 0; }\n",
        "fn main() -> int { let a = K::X(1); let b = K::X(\"s\"); return 0; "
        "}\n"}) {
    SCOPED_TRACE(main);
    auto r = semaCheck(std::string(decls) + main);
    expectErrors(r, 5);
    for (const std::string &e : errors) {
      size_t at = r.Diagnostics.find(e);
      EXPECT_NE(at, std::string::npos) << e << "\n" << r.Diagnostics;
      EXPECT_EQ(r.Diagnostics.find(e, at + 1), std::string::npos)
          << e << "\n"
          << r.Diagnostics;
    }
    EXPECT_EQ(r.Diagnostics.find("note: in instantiation"), std::string::npos)
        << r.Diagnostics;
  }
}

// A generic class is never Copyable or a ValueType, whatever its type
// arguments: listing one is said once, of the template.
TEST(TraitList, AGenericClassClaimThatNoInstanceMeetsIsSaidOnce) {
  const char *decls =
      R"(class G<T> is Copyable & ValueType & Sendable { v: T; }
impl G<T> { fn __init__(v: T) { self.v = move v; } }
)";
  for (const char *main :
       {"fn main() -> int { return 0; }\n",
        "fn main() -> int { let a = G(1); let b = G(\"s\"); return 0; }\n"}) {
    SCOPED_TRACE(main);
    auto r = semaCheck(std::string(decls) + main);
    expectErrors(r, 2);
    expectAll(r, {":1:15: error: class 'G<T>' is not 'Copyable': a unique "
                  "reference is not Copyable",
                  ":1:26: error: class 'G<T>' is not 'ValueType': a class is "
                  "shared by reference, not held in place"});
  }
}

// An entry that repeats another by what it resolves to names both.
TEST(TraitList, TwiceByResolutionNamesBothEntries) {
  auto r = semaCheck(R"(trait Into<U> { view fn into() -> U; }
trait Tag<U>;
class Box<T> is Into<T> & Into<int> { v: T; }
impl Box<T> { view fn into() -> int => 1; }
enum F<T> is Tag<T> & Tag<int> { A(v: T) }
fn main() -> int { let b = Box<int>(1); let f = F::A(1); return 0; }
)");
  expectAll(r, {":3:27: error: class 'Box<int>' lists 'Into<int>' twice "
                "('Into<T>' and 'Into<int>'): a trait is named once in an "
                "'is' list",
                ":5:23: error: enum 'F<int>' lists 'Tag<int>' twice ('Tag<T>' "
                "and 'Tag<int>'): a trait is named once in an 'is' list"});
}

// A claim is checked once the parts of its type are whole: an instance made
// while another one is (a field of a class instance made in a function
// body) waits for it, so what the claim finds does not depend on the order
// of the fields, and a claim never counts as the trait it claims.
TEST(TraitList, AClaimWaitsForItsPartsToBeWhole) {
  // Not Cloneable by its parts (a `Bx` has no clone): the entry is the empty
  // block, which needs a `clone`.
  auto r = semaCheck(R"(class Bx<T> { v: T; }
struct G<T> is Cloneable { v: T; }
struct K<T> { b: Bx<G<K<T>>>?; n: int; }
fn main() -> int {
  let g = G<K<int>>(K<int>(None, 4));
  let h = g.clone();
  return h.v.n - 4;
}
)");
  expectAll(r, {":2:16: error: 'G<K<int>>' is 'Cloneable' but has no method "
                "'clone': add 'view fn clone() -> G<T>' in an 'impl G<T>' "
                "block"});
  // The entry does not make the list of its type Cloneable.
  r = semaCheck(R"(import ::collections as cl;
struct Entry<T> is Cloneable { value: T; }
struct Dir<T> { children: cl::List<Entry<Dir<T>>>; name: Str; }
fn main() -> int {
  let e = Entry<Dir<int>>(Dir<int>(cl::List<Entry<Dir<int>>>(), "root"));
  let f = e.clone();
  return 0;
}
)");
  expectAll(r, {":2:20: error: 'Entry<Dir<int>>' is 'Cloneable' but has no "
                "method 'clone'"});
  // A structural claim, of a struct and of an enum, either field first.
  for (const char *fields : {"g: G<K<T>>?; s: shared view Obj?;",
                             "s: shared view Obj?; g: G<K<T>>?;"}) {
    SCOPED_TRACE(fields);
    r = semaCheck(std::string(R"(fn need<T is Sendable>() -> int { return 1; }
struct G<T> is Sendable { v: T?; }
class K<T> { )") + fields +
                  R"( }
fn main() -> int { let k: K<int>? = None; return 0; }
)");
    expectErrors(r, 1);
    expectAll(r, {":2:16: error: struct 'G<K<int>>' is not 'Sendable': field "
                  "'v.s' is 'shared view Obj'"});
    std::string enumFields = fields;
    enumFields.replace(enumFields.find("G<K<T>>?"), 8, "W<K<T>>");
    r = semaCheck(R"(enum W<T> is Sendable { A, B(v: T?) }
class K<T> { )" + enumFields +
                  R"( }
fn main() -> int { let k: K<int>? = None; return 0; }
)");
    expectErrors(r, 1);
    expectAll(r, {":1:14: error: enum 'W<K<int>>' is not 'Sendable'"});
  }
}

// A struct's `Cloneable` claim sees the blocks its fields' types get from
// their bounded blocks (`impl Cloneable for List<T is Cloneable>`), which join
// once the module's blocks are known.
TEST(TraitList, AStructsCloneableClaimSeesItsFieldsBoundedBlocks) {
  expectOk(semaCheck(R"(import ::collections as cl;
struct P { n: int; }
struct S is Cloneable { xs: cl::List<P>; }
struct G<T> is Cloneable { xs: cl::List<T>; }
fn main() -> int {
  let s = S(cl::List<P>());
  let t = s.clone();
  let g = G(cl::List<P>());
  let h = g.clone();
  return 0;
}
)"));
}

// An entry's errors name the declaration, not an 'impl' block the program
// never wrote, and a declaration that was reported gets no follow-on at its
// entries.
TEST(TraitList, AnEntrysErrorsNameTheDeclaration) {
  auto r = semaCheck(R"(class Y<Str> is Cloneable { v: Str; }
class X<T> is T { v: T; }
fn main() -> int { return 0; }
)");
  expectErrors(r, 2);
  expectAll(r, {":1:1: error: type parameter 'Str' of generic class 'Y' "
                "shadows a type of the same name",
                ":2:15: error: 'T' is a type parameter of 'X', not a trait"});
}
