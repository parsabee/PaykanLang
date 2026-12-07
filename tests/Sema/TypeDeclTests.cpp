// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: `type` declarations (docs/language/21-types.md).  A `type` is
// its definition: a use of its name is the definition wherever a type's name
// is written (an annotation, a type argument, a constructor or static call,
// an enum's path, an `impl` block, a superclass), and messages spell the
// definition.  A generic `type` is its definition with each use's arguments
// put in, its bounds checked at the declaration and at each use.  A
// definition may carry a form at its top (`shared`, `atomic shared`, `mutex`,
// `atomic`), never the writes or a borrow; it names no `type` that names it
// back and uses each of its parameters; an `is` list is a checked claim.  A
// `type` joined with `|` is an error set, whose members are error types.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <sstream>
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

/// The errors and warnings of @p r, each from its line and column on (the
/// file's name left out).
std::vector<std::string> diagnosticLines(const SemaResult &r) {
  std::vector<std::string> lines;
  std::istringstream in(r.Diagnostics);
  for (std::string line; std::getline(in, line);) {
    if (line.find(": error: ") == std::string::npos &&
        line.find(": warning: ") == std::string::npos)
      continue;
    const size_t at = line.find(".pkn:");
    lines.push_back(at == std::string::npos ? line : line.substr(at + 4));
  }
  return lines;
}

} // namespace

// Every kind of type is named, and the name is the type itself: values pass
// between the two spellings with no conversion.
TEST(TypeDecl, ATypeIsItsDefinition) {
  expectOk(semaCheck(R"(import ::collections as cl;
import ::error as err;
class Node { v: int; }
struct Point { x: int; y: int; }
enum Color { Red, Green }
type Fd = int;
type Pt = (int, int);
type Callback = (int) -> int;
type Grid = int[3];
type Name = Str;
type MaybeNode = Node?;
type Ints = cl::List<int>;
type Parsed = int ! err::Status;
type P = Point;
type C = Color;
type N = Node;
type FdAgain = Fd;
fn twice(f: Callback, x: Fd) -> int => f(f(x));
fn parse() -> Parsed => 1;
fn main() -> int {
  let fd: Fd = 3;
  let n: int = fd;
  let p: Pt = (n, fd);
  let g: Grid = [1, 2, 3];
  let s: Name = "x";
  let o: MaybeNode = None;
  xs: Ints = Ints();
  xs.push(twice(fn(v: int) => v + 1, p.0));
  let q = P(1, 2);
  let c = C::Red;
  let k = N(5);
  let again: FdAgain = fd;
  match parse() {
    v: int { }
    ! e: err::Status { }
  }
  if c == Color::Red and q.x == 1 and k.v == 5 and again == 3 and g[0] == 1 {
    return xs.at(0) + int(s.len());
  }
  return 0;
}
)"));
}

// A generic `type`: each use's arguments put in, the bounds checked at the
// use, and inference sees through the name.
TEST(TypeDecl, GenericTypes) {
  expectOk(semaCheck(R"(import ::collections as cl;
type Pair<T> = (T, T);
type Index<K is Hashable> = cl::HashMap<K, int>;
type Rows<T> = cl::List<Pair<T>>;
fn swap<T is Copyable>(p: Pair<T>) -> Pair<T> => (p.1, p.0);
fn main() -> int {
  let p: Pair<int> = swap((1, 2));
  seen: Index<Str> = cl::HashMap<Str, int>();
  seen.put("a", p.0);
  rows: Rows<int> = cl::List<(int, int)>();
  rows.push(p);
  return p.0;
}
)"));
}

// The declaration's errors, each once.
TEST(TypeDecl, DeclarationErrors) {
  auto r = semaCheck(R"(class Node { v: int; }
type A = B?;
type B = (A, int);
type S = S;
type Q = mutable Node;
type U<T> = int;
type int = Str;
type Fd = int;
fn Fd() -> int => 1;
fn main() -> int { return 0; }
)");
  expectAll(r, {"'A' names itself through 'B': a 'type' is its definition; "
                "recursion goes through a struct or a class",
                "'S' names itself: a 'type' is its definition",
                "type 'Q' carries no writes at its top: write 'type Q = "
                "Node;', and 'mutable Q' where the writes are wanted",
                "type parameter 'T' of type 'U' is not used in its definition "
                "'int': a 'type' is its definition, so the parameter would "
                "mean nothing",
                "'int' is a builtin type and cannot be redeclared",
                "'Fd' is already declared as a type"});
  expectErrors(r, 6);
}

// A qualifier inside a part is the part's type's: a type argument's, a
// tuple element's, an array's elements', a function type's parameter's.  A
// generic `type` whose definition is its parameter is the argument a
// template's type parameter gives, qualifier included, as `T` is.
TEST(TypeDecl, QualifiersInParts) {
  expectOk(semaCheck(R"(import ::collections as cl;
class Node { v: int; }
type Graph = cl::List<shared Node>;
type Job = (Str, shared Node);
type Owners = shared Node[2];
type Visit = (shared Node) -> int;
type Pending = (shared Node, int)?;
type L<X> = cl::List<X>;
type LS<X> = cl::List<shared X>;
type P<T> = (T, int);
type Id<T> = T;
fn keep<T is Copyable>(x: T) -> T {
  let y: Id<T> = x;
  let z = y;
  return z;
}
fn main() -> int {
  let n: shared Node = Node(1);
  g: Graph = cl::List<shared Node>();
  g.push(n);
  g.push(n);
  let j: Job = ("a", n);
  let o: Owners = [n, n];
  let f: Visit = fn(x: shared Node) => x.v;
  let p: Pending = (n, 2);
  h: L<shared Node> = cl::List<shared Node>();
  h.push(n);
  h.push(n);
  hs: LS<Node> = cl::List<shared Node>();
  hs.push(n);
  let t: P<shared Node> = (n, 1);
  let t2 = t;
  let q: shared Id<Node> = Node(4);
  let q2 = q;
  let k = keep<shared Node>(n);
  let k2 = k;
  return f(j.1) + o[1].v + t2.0.v + q2.v + k2.v + g.at(0).v + h.at(1).v;
}
)"));
}

// A qualifier a template's type argument gives passes on through a
// generic `type` as through `T` itself: `Opt<T>` for `type Opt<X> = X?;`
// is `T?`, and `R<T>` for `type R<X> = X ! err::Status;` is
// `T ! err::Status`, `shared` with a `shared Node` T.
TEST(TypeDecl, ATemplatesQualifierPassesOn) {
  expectOk(semaCheck(R"(import ::error as err;
class Node { v: int; }
type Opt<X> = X?;
type Id<X> = X;
type W<X> = Id<X>?;
type R<X> = X ! err::Status;
fn opt<T is Copyable>(x: T) -> int {
  let y: Opt<T> = x;
  let z = y;
  let w = y;
  let u: W<T> = x;
  let u2 = u;
  let u3 = u;
  return 0;
}
fn res<T is Copyable>(x: T) -> R<T> { return x; }
fn main() -> int {
  let s: shared Node = Node(1);
  let m: shared mutable Node = Node(2);
  match res(s) {
    v: shared Node {
      let a = v;
      let b = v;
    }
    ! e: err::Status { }
  }
  return opt(s) + opt(m);
}
)"));
  // A result's form is on its value, as written (`shared Node ! E`); its
  // writes are not, and the result is written out where they are wanted.
  auto r = semaCheck(R"(import ::error as err;
class Node { v: int; }
type R<X> = X ! err::Status;
type R2 = shared mutable Node ! err::Status;
type W<X> = R<mutable X>;
fn g(n: shared mutable Node) -> R<mutable Node> { return n; }
fn main() -> int { return 0; }
)");
  expectAll(r, {"type 'R2' carries no writes at its top: write 'type R2 = "
                "shared Node ! Status;', and the result with 'mutable' on its "
                "value where the writes are wanted ('shared mutable Node ! "
                "Status')",
                "type 'W' carries no writes at its top: write 'type W<X> = "
                "R<X>;', and the result with 'mutable' on its value where the "
                "writes are wanted",
                "type 'R<mutable Node>' carries no writes at its top: write "
                "'mutable Node ! Status' where the writes are wanted"});
  expectErrors(r, 3);
  expectOk(semaCheck(R"(import ::error as err;
class Node { v: int; }
type R<X> = X ! err::Status;
type R2 = shared Node ! err::Status;
type W<X> = R<shared X>;
fn g(n: shared Node) -> R<shared Node> { return n; }
fn h(n: shared Node) -> R2 { return n; }
fn k(n: shared mutable Node) -> mutable R2 { return n; }
fn mutableNode(n: shared mutable Node) -> mutable Node ! err::Status {
  return Node(n.v);
}
fn main() -> int {
  let s: shared Node = Node(1);
  match g(s) {
    v: shared Node {
      let a = v;
      let b = v;
      return a.v + b.v - 2;
    }
    ! e: err::Status { }
  }
  let w: W<Node> = h(s);
  return 1;
}
)"));
}

// An optional written as the argument of a parameter the definition writes
// `X?` of is a nested optional, refused as `int??` is; one a template's
// type argument gives stays that optional, as in `T?`.
TEST(TypeDecl, ANestedOptionalArgument) {
  auto r = semaCheck(R"(type Opt<X> = X?;
type W<X> = Opt<X>;
type P<X> = (X?, int);
type OI = int?;
fn main() -> int {
  let a: Opt<Opt<int>> = None;
  let b: Opt<OI> = None;
  let c: W<int?> = None;
  let d: P<Str?> = (None, 1);
  let e: Opt<(int?, int)> = None;
  return 0;
}
)");
  // (Each quote after two question marks is split off: together they
  // would be a trigraph.)
  expectAll(r, {"variable 'a' has nested optional type 'int??"
                "', which is not supported",
                "variable 'b' has nested optional type 'int??"
                "'",
                "variable 'c' has nested optional type 'int??"
                "'",
                "variable 'd' has nested optional type 'Str??"
                "'"});
  expectErrors(r, 4);
  expectOk(semaCheck(R"(type Opt<X> = X?;
fn f<T>(x: T) -> int {
  let y: Opt<T> = None;
  let z: T? = None;
  return 0;
}
fn main() -> int {
  let a: int? = 3;
  return f(a);
}
)"));
}

// An alias may carry a form at its top (how the object is held): `shared`,
// `atomic shared`, `mutex` or `atomic`, on the value of an optional or a
// result too, written there or put there by a use's argument.  It means its
// written expansion in every place.
TEST(TypeDecl, AFormAtTheTop) {
  expectOk(semaCheck(R"(import ::error as err;
import ::collections as cl;
class Node { id: int; }
class Holder { s: SN; m: M; c: C; a: AS; o: OS; }
type SN = shared Node;
type AS = atomic shared Node;
type M = mutex Node;
type C = atomic int;
type A3 = atomic int[3];
type OS = shared Node?;
type RS = shared Node ! err::Status;
type S<X> = shared X;
type Id<X> = X;
type W<X> = Id<shared X>;
fn keep(s: SN) -> SN { return s; }
fn mk(n: shared Node) -> RS { return n; }
fn mk2(n: shared mutable Node) -> mutable RS { return n; }
fn apply(f: (SN) -> int, s: SN) -> int => f(s);
fn ident<T is Copyable>(x: T) -> T { let y: Id<T> = x; return y; }
fn main() -> int {
  let s: SN = Node(1);
  s2 = keep(s);
  let h = Holder(s, Node(2), 3, Node(4), None);
  let pair: (Str, SN) = ("a", s);
  let xs: SN[2] = [s, s2];
  l = cl::List<SN>();
  l.push(s);
  let o: OS = s;
  let g: S<Node> = Node(5);
  let i: Id<shared Node> = g;
  let w: W<Node> = i;
  let k = ident(w);
  let n = apply(fn(x: SN) -> int => x.id, s);
  a3: A3 = [1, 2, 3];
  a3[0] += 1;
  total = 0;
  match mk(s) {
    v: shared Node { total += v.id; }
    ! e: err::Status { }
  }
  match mk2(Node(6)) {
    v: shared mutable Node { v.id += 1; total += v.id; }
    ! e: err::Status { }
  }
  match o { p: shared Node { total += p.id; } None { } }
  h.c += 1;
  return total + pair.1.id + xs[1].id + l.get(0).id + k.id + n + a3[0] + h.c;
}
)"));
  // A form that is an error where it is written out is the same error
  // through the alias, once, at the declaration (or a generic one's use).
  auto r = semaCheck(R"(class Node { id: int; }
struct Point { x: int; }
type SP = shared Point;
type SI = shared int;
type MI = mutex int;
type AN = atomic Node;
type ASI = atomic shared int;
type C = atomic int;
type M = mutex Node;
type AS = atomic shared Node;
type S<X> = shared X;
struct Q { c: C; }
fn f(a: S<int>) { }
fn main() -> int {
  let xs: M[2] = [Node(1), Node(2)];
  let ys: AS[2] = [Node(1), Node(2)];
  let o: C? = None;
  let a: C[3] = [0; 3];
  return 0;
}
)");
  expectAll(
      r, {":3:1: error: 'shared' qualifies a reference; 'Point' is a value",
          ":4:1: error: 'shared' qualifies a reference; 'int' is a value",
          ":5:1: error: 'mutex' holds an object for now, not 'int'",
          ":6:1: error: 'atomic' holds a number, a 'bool', a 'char' or a "
          "fixed array of them, not 'Node'",
          ":7:1: error: 'atomic shared' qualifies a reference; 'int' is a "
          "value",
          ":12:12: error: field 'c' in struct 'Q' has type 'atomic int': a "
          "struct cannot hold an 'atomic' field yet",
          ":13:6: error: 'shared' qualifies a reference; 'int' is a value",
          ":15:3: error: 'mutex' holds an object for now, not 'Node[2]'",
          ":16:3: error: 'atomic shared' qualifies a reference; 'Node[2]' is "
          "a value",
          ":17:3: error: 'atomic' holds a number, a 'bool', a 'char' or a "
          "fixed array of them, not 'int?'",
          ":18:3: error: variable 'a' has type 'C[3]', an array of cells "
          "('atomic int'), which is not supported yet: one cell holds an "
          "array written out ('atomic int[3]')"});
  expectErrors(r, 11);
  // A form a part does not take, through an alias, is the part's error.
  auto parts = semaCheck(R"(import ::collections as cl;
class Node { id: int; }
type M = mutex Node;
type AS = atomic shared Node;
type Id<X> = X;
fn a1(x: cl::List<M>) { }
fn a2(x: (int, AS)) { }
fn a3(x: (M) -> int) { }
fn a4(x: cl::List<Id<mutex Node>>) { }
fn a5(x: (int, M)) { }
fn main() -> int { return 0; }
)");
  expectAll(parts,
            {":6:7: error: 'mutex' cannot qualify a type argument yet: a "
             "cell's contents are reached in a 'lock' block",
             ":7:7: error: 'atomic shared' cannot qualify an element yet",
             ":8:7: error: 'mutex' cannot qualify a function type's parameter "
             "or result yet",
             ":9:7: error: 'mutex' cannot qualify a type argument yet",
             ":10:7: error: 'mutex' cannot qualify an element yet"});
  expectErrors(parts, 5);
}

// An alias carries no writes at its top: `mutable T` and `shared mutable T`
// there, written or put there by a use's argument, are errors, and the
// advice (`mutable` where the alias is used) compiles.
TEST(TypeDecl, NoWritesAtTheTop) {
  auto r = semaCheck(R"(import ::error as err;
class Node { id: int; }
type MU = mutable Node;
type SM = shared mutable Node;
type OM = mutable Node?;
type RSM = shared mutable Node ! err::Status;
type G<X> = mutable X;
type GS<X> = shared mutable X;
type Id<X> = X;
type W<X> = Id<mutable X>;
type S<X> = shared X;
fn f(a: Id<mutable Node>) { }
fn main() -> int {
  let b: Id<shared mutable Node> = Node(1);
  let c: S<mutable Node> = Node(2);
  return 0;
}
)");
  expectAll(r, {"type 'MU' carries no writes at its top: write 'type MU = "
                "Node;', and 'mutable MU' where the writes are wanted",
                "type 'SM' carries no writes at its top: write 'type SM = "
                "shared Node;', and 'mutable SM' where the writes are wanted",
                "type 'OM' carries no writes at its top: write 'type OM = "
                "Node?;', and 'mutable OM' where the writes are wanted",
                "type 'RSM' carries no writes at its top: write 'type RSM = "
                "shared Node ! Status;', and the result with 'mutable' on its "
                "value where the writes are wanted ('shared mutable Node ! "
                "Status')",
                "type 'G' carries no writes at its top: write 'type G<X> = "
                "X;', and 'mutable G<...>' where the writes are wanted",
                "type 'GS' carries no writes at its top: write 'type GS<X> = "
                "shared X;', and 'mutable GS<...>' where the writes are "
                "wanted",
                "type 'W' carries no writes at its top: write 'type W<X> = "
                "Id<X>;', and 'mutable W<...>' where the writes are wanted",
                "type 'Id<mutable Node>' carries no writes at its top: write "
                "'mutable Id<Node>' where the writes are wanted",
                "type 'Id<shared mutable Node>' carries no writes at its top: "
                "write 'mutable Id<shared Node>' where the writes are wanted",
                "type 'S<mutable Node>' carries no writes at its top: write "
                "'mutable S<Node>' where the writes are wanted"});
  expectErrors(r, 10);
  // The advice, applied.
  expectOk(semaCheck(R"(import ::error as err;
class Node { id: int; }
type MU = Node;
type SM = shared Node;
type OM = Node?;
type RSM = shared Node ! err::Status;
type G<X> = X;
type GS<X> = shared X;
type Id<X> = X;
type W<X> = Id<X>;
type S<X> = shared X;
fn mk(n: shared mutable Node) -> mutable RSM { return n; }
fn main() -> int {
  a: mutable MU = Node(1);
  a.id = 2;
  b: mutable SM = Node(3);
  let b2 = b;
  b2.id = 4;
  o: mutable OM = Node(5);
  g: mutable G<Node> = Node(6);
  g.id = 7;
  gs: mutable GS<Node> = Node(8);
  gs.id = 9;
  w: mutable W<Node> = Node(10);
  w.id = 11;
  i: mutable Id<Node> = Node(12);
  i.id = 13;
  j: mutable Id<shared Node> = Node(14);
  let j2 = j;
  j2.id = 15;
  s: mutable S<Node> = Node(16);
  s.id = 17;
  match mk(b) {
    v: shared mutable Node { v.id = 18; }
    ! e: err::Status { }
  }
  return a.id + b.id + g.id + gs.id + w.id + i.id + j.id + s.id;
}
)"));
}

// At a use, `mutable` adds the writes to an alias's form where the written
// combination takes them (`mutable SN` is `shared mutable Node`); any other
// qualifier on a form is a second one.  A `view` takes every form, so
// `view SN` is `view Node`; an `inout` takes none.
TEST(TypeDecl, AFormCombinedAtAUse) {
  auto r = semaCheck(R"(class Node { id: int; }
type SN = shared Node;
type AS = atomic shared Node;
type M = mutex Node;
type C = atomic int;
fn f1(a: shared SN) { }
fn f2(a: mutable M) { }
fn f3(a: mutable AS) { }
fn f4(a: mutable C) { }
fn f5(a: atomic SN) { }
fn f6(a: inout SN) { }
fn f7(a: mutex SN) { }
fn f8(a: atomic shared SN) { }
fn f9(a: shared mutable SN) { }
fn f10(a: atomic C) { }
fn f11(a: view M) { }
fn main() -> int { return 0; }
)");
  expectAll(
      r,
      {":6:7: error: a type takes one qualifier: 'shared SN' puts 'shared' on "
       "'shared Node'",
       ":7:7: error: 'mutable M' would be 'mutex mutable Node': 'mutex "
       "mutable' is spelled 'mutex': a mutex is mutable already",
       ":8:7: error: 'mutable AS' would be 'atomic shared mutable Node': "
       "'atomic shared mutable T' would be written from several threads with "
       "no lock",
       ":9:7: error: 'mutable C' would be 'mutable atomic int': an 'atomic' "
       "cell takes no 'mutable'",
       ":10:7: error: a type takes one qualifier: 'atomic SN' puts 'atomic' "
       "on 'shared Node'",
       ":11:7: error: parameter 'a' is 'inout shared Node', a form its type "
       "gives: a borrow carries no qualifier; a 'view' takes every form of "
       "the object (read-only through it) and an 'inout' a 'mutable' or "
       "'shared mutable' one; write 'inout Node'",
       ":12:7: error: a type takes one qualifier: 'mutex SN' puts 'mutex' on "
       "'shared Node'",
       ":13:7: error: a type takes one qualifier: 'atomic shared SN' puts "
       "'atomic shared' on 'shared Node'",
       ":14:7: error: a type takes one qualifier: 'shared mutable SN' puts "
       "'shared mutable' on 'shared Node'",
       ":15:8: error: a type takes one qualifier: 'atomic C' puts 'atomic' on "
       "'atomic int'",
       ":16:8: error: parameter 'a' is 'view mutex Node', a form its type "
       "gives: a borrow carries no qualifier"});
  expectErrors(r, 11);
  // `mutable SN`, `view SN` and the advice for `inout SN`, applied.  A
  // `view` of an `atomic shared` alias is `view Node` too (a frozen object
  // is read through one), and a `view` of an `atomic` one is `view atomic
  // int`, as written out.
  expectOk(semaCheck(R"(class Node { id: int; }
type SN = shared Node;
type AS = atomic shared Node;
type C = atomic int;
type Id<X> = X;
type F<X> = (view X) -> int;
fn show(n: view SN) -> int => n.id;
fn frozen(n: view AS) -> int => n.id;
fn count(c: view C) -> int => c;
fn grow(n: inout Node) { n.id += 1; }
fn main() -> int {
  let s: SN = Node(1);
  t: mutable SN = Node(2);
  t.id = 5;
  let t2 = t;
  grow(t);
  k: mutable Id<shared Node> = Node(6);
  let k2 = k;
  k2.id = 7;
  let a: AS = Node(9);
  c: C = 10;
  let g: F<AS> = frozen;
  let h: (view AS) -> int = frozen;
  return show(s) + show(t) + show(Node(8)) + k.id + t2.id + frozen(a) +
         frozen(Node(11)) + count(c) + g(a) + h(a) - 76;
}
)"));
  // A frozen object a template's type argument gives to a function type's
  // `view` is the template's `(view T) -> int`, which takes none yet.
  auto given = semaCheck(R"(class Node { id: int; }
type F<X> = (view X) -> int;
fn t<T>() -> int { let f: F<T>? = None; return 0; }
fn main() -> int { return t<atomic shared Node>(); }
)");
  expectAll(given, {":3:20: error: 'atomic shared' cannot qualify a function "
                    "type's parameter or result yet"});
  expectErrors(given, 1);
}

// A qualifier a use writes on a generic alias's argument is checked where
// the definition puts it, as written out: under the definition's own form
// it is a second qualifier, in a borrow, an element or an optional the
// part's error.  One a template's type argument gives passes on, as `T`'s,
// through a chain of aliases too.
TEST(TypeDecl, AWrittenArgumentWhereItLands) {
  auto r = semaCheck(R"(import ::collections as cl;
class Node { id: int; }
type SN = shared Node;
type C = atomic int;
type M = mutex Node;
type S<X> = shared X;
type AG<X> = atomic shared X;
type MG<X> = mutex X;
type Id<X> = X;
type W<X> = S<Id<X>>;
type T3<X> = (shared X, int);
type F<X> = (view X) -> int;
type F2<X> = (inout X) -> int;
type G2<X> = F2<Id<X>>;
type T2<X> = (X, int);
type A<X> = X[2];
type O<X> = X?;
type MF<X> = (mutable X) -> int;
type X1 = S<SN>;
fn f1(a: S<shared Node>) { }
fn f2(a: S<C>) { }
fn f3(a: AG<C>) { }
fn f4(a: MG<M>) { }
fn f5(a: W<SN>) { }
fn f6(a: S<S<Node>>) { }
fn f7(a: T3<SN>) { }
fn f8(a: F2<SN>) { }
fn f9(a: F2<mutable Node>) { }
fn f10(a: F<shared mutable Node>) { }
fn f11(a: G2<SN>) { }
fn f12(a: T2<mutable Node>) { }
fn f13(a: A<mutable Node>) { }
fn f14(a: O<C>) { }
fn f15(a: MF<C>) { }
fn g16(a: MF<mutable Node>) { }
fn main() -> int { return 0; }
)");
  expectAll(
      r,
      {":19:1: error: a type takes one qualifier: 'S<SN>' puts 'shared' on "
       "'shared Node'; write 'S<Node>'",
       ":20:7: error: a type takes one qualifier: 'S<shared Node>' puts "
       "'shared' on 'shared Node'; write 'S<Node>'",
       ":21:7: error: a type takes one qualifier: 'S<C>' puts 'shared' on "
       "'atomic int'",
       ":22:7: error: a type takes one qualifier: 'AG<C>' puts 'atomic "
       "shared' on 'atomic int'",
       ":23:7: error: a type takes one qualifier: 'MG<M>' puts 'mutex' on "
       "'mutex Node'",
       ":24:7: error: a type takes one qualifier: 'W<SN>' puts 'shared' on "
       "'shared Node'; write 'W<Node>'",
       ":25:7: error: a type takes one qualifier: 'S<S<Node>>' puts 'shared' "
       "on 'shared Node'; write 'S<Node>'",
       ":26:7: error: a type takes one qualifier: 'T3<SN>' puts 'shared' on "
       "'shared Node'; write 'T3<Node>'",
       ":27:7: error: type 'F2<SN>' lends its argument 'shared Node' by "
       "'inout': a borrow carries no qualifier; a 'view' takes every form of "
       "the object (read-only through it) and an 'inout' a 'mutable' or "
       "'shared mutable' one; write 'F2<Node>'",
       ":28:7: error: type 'F2<mutable Node>' lends its argument 'mutable "
       "Node' by 'inout'",
       ":29:8: error: type 'F<shared mutable Node>' lends its argument "
       "'shared mutable Node' by 'view': a borrow carries no qualifier; a "
       "'view' takes every form of the object (read-only through it) and an "
       "'inout' a 'mutable' or 'shared mutable' one; write 'F<Node>'",
       ":30:8: error: type 'G2<SN>' lends its argument 'shared Node' by "
       "'inout'",
       ":31:8: error: type 'T2<mutable Node>' makes its argument 'mutable "
       "Node' an element: an element takes no 'mutable': it is written as "
       "its variable is (a 'let' variable's never), as a unique field is as "
       "its object is; write 'T2<Node>'",
       ":32:8: error: type 'A<mutable Node>' makes its argument 'mutable "
       "Node' an element",
       ":33:8: error: type 'O<C>' makes its argument 'atomic int' optional: "
       "'atomic' holds a number, a 'bool', a 'char' or a fixed array of "
       "them, not 'int?'",
       ":34:8: error: a type takes one qualifier: 'MF<C>' puts 'mutable' on "
       "'atomic int'",
       ":35:8: error: a type takes one qualifier: 'MF<mutable Node>' puts "
       "'mutable' on 'mutable Node'"});
  expectErrors(r, 17);
  // The advice, applied; a `view` takes a form; and a template's argument
  // passes on (`W3<T>` with T = `mutable Node`).
  expectOk(semaCheck(R"(import ::io;
class Node { id: int; }
type SN = shared Node;
type S<X> = shared X;
type Id<X> = X;
type W<X> = S<Id<X>>;
type W3<X> = Id<Id<X>>;
type T3<X> = (shared X, int);
type F<X> = (view X) -> int;
type F2<X> = (inout X) -> int;
type T2<X> = (X, int);
type A<X> = X[2];
fn grow(n: inout Node) -> int { n.id += 1; return n.id; }
fn look(n: view Node) -> int => n.id;
fn keep<T>(x: S<T>) -> W<T> { return x; }
fn same<T>(x: W3<T>) -> W3<T> { return x; }
fn main() -> int {
  let s: S<Node> = Node(1);
  let w: W<Node> = s;
  let t: T3<Node> = (s, 2);
  let g: F2<Node> = grow;
  let v: F<Node> = look;
  let vs: F<SN> = look;
  let p: T2<Node> = (Node(3), 4);
  let ps: T2<SN> = (s, 5);
  let a: A<Node> = [Node(6), Node(7)];
  let k = keep<Node>(s);
  let k2 = keep<shared Node>(s);
  m: mutable Node = Node(8);
  m2 = same<mutable Node>(move m);
  m2.id = 9;
  u: shared mutable Node = Node(10);
  let u2 = same<shared mutable Node>(u);
  u2.id = 11;
  n: mutable Node = Node(12);
  io::println(Str(w.id + t.0.id + g(n) + v(s) + vs(w) + p.0.id + ps.0.id + a[1].id + k.id + k2.id + m2.id + u.id));
  return 0;
}
)"));
  // A written form on a `weak` or a borrow, and a template's `atomic T`,
  // name what is written.
  auto words = semaCheck(R"(class Node { id: int; }
type SN = shared Node;
type M = mutex Node;
type Id<X> = X;
class H { p: weak SN?; q: weak M?; }
fn a(x: view mutable SN) { }
fn b(x: view M) { }
fn c<T>(x: atomic T) { }
fn main() -> int {
  c<atomic int>(1);
  let k = Id<SN>(1);
  return 0;
}
)");
  expectAll(
      words,
      {":5:11: error: a type takes one qualifier: 'weak SN?' puts 'weak' on "
       "'shared Node?' (a 'weak' reference names a 'shared' object itself); "
       "write 'weak Node?'",
       ":5:24: error: a type takes one qualifier: 'weak M?' puts 'weak' on "
       "'mutex Node?' (a 'weak' reference names a 'shared' object itself)",
       ":6:6: error: parameter 'x' is 'view shared mutable Node', 'mutable' "
       "on the form its type gives: a borrow carries no qualifier; a 'view' "
       "takes every form of the object (read-only through it) and an "
       "'inout' a 'mutable' or 'shared mutable' one; write 'view Node'",
       ":7:6: error: parameter 'x' is 'view mutex Node', a form its type "
       "gives: a borrow carries no qualifier; a 'view' takes every form of "
       "the object (read-only through it) and an 'inout' a 'mutable' or "
       "'shared mutable' one; a mutex's contents are reached in a 'lock' "
       "block: write it without 'view' to take the mutex, or lend the 'lock' "
       "block's binding",
       "error: 'atomic' holds a number, a 'bool', a 'char' or a fixed array "
       "of them, not 'atomic int'"});
  expectErrors(words, 5);
  // The advice for `view M`, applied.
  expectOk(semaCheck(R"(class Node { id: int; }
type M = mutex Node;
fn b(x: M) -> int {
  n = 0;
  lock x as v: view { n = v.id; }
  return n;
}
fn d(v: view Node) -> int => v.id;
fn main() -> int {
  let m: M = Node(1);
  n = 0;
  lock m as v: view { n = d(v); }
  return b(m) + n - 2;
}
)"));
}

// A use is its written expansion, so a value written where a generic
// alias's definition writes `mutable X` gets the error the type written out
// gets (`MF<int>` is `(mutable int) -> int`), through a chain too; the
// program with the aliases and the one with them written out give the same
// diagnostics, line for line.  An argument a template gives keeps the
// template rule (`mutable T` of a value `T` is `T`), and an object takes
// the writes.  A `mutable X` element is an error for every argument a use
// writes, said once at the declaration (with advice that drops that
// `mutable` only).
TEST(TypeDecl, AWrittenValueUnderMutable) {
  const std::string head = R"(import ::collections as cl;
class Node { id: int; }
struct P { x: int; }
type MF<X> = (mutable X) -> int;
type MO<X> = (mutable X?) -> int;
type ML<X> = cl::List<mutable X>;
type GW<X> = MF<X>;
)";
  auto aliased = semaCheck(head + R"(fn f1(a: MF<int>) { }
fn f2(a: MO<int>) { }
fn f3(a: ML<P>) { }
fn f4(a: GW<bool>) { }
class H { v: ML<(int, int)>; }
fn main() -> int { return 0; }
)");
  auto written = semaCheck(head + R"(fn f1(a: (mutable int) -> int) { }
fn f2(a: (mutable int?) -> int) { }
fn f3(a: cl::List<mutable P>) { }
fn f4(a: (mutable bool) -> int) { }
class H { v: cl::List<mutable (int, int)>; }
fn main() -> int { return 0; }
)");
  expectAll(aliased,
            {":8:7: error: 'mutable' applies to objects; 'int' is a value: its "
             "storage is rewritten by assignment, which 'let' fixes",
             ":9:7: error: 'mutable' applies to objects; 'int?' is a value",
             ":10:7: error: 'mutable' applies to objects; 'P' is a value",
             ":11:7: error: 'mutable' applies to objects; 'bool' is a value",
             ":12:11: error: 'mutable' applies to objects; '(int, int)' is a "
             "value"});
  expectErrors(aliased, 5);
  EXPECT_EQ(diagnosticLines(aliased), diagnosticLines(written))
      << aliased.Diagnostics << written.Diagnostics;
  // An object takes the writes, and a template's value argument is the
  // value; the program runs.
  expectOk(semaCheck(head + R"(fn t<T>() -> int {
  let v: MF<T>? = None;
  let w: GW<T>? = None;
  return 0;
}
fn bump(n: mutable Node) -> int { n.id += 1; return n.id; }
fn main() -> int {
  let f: MF<Node> = bump;
  let g: GW<Node> = bump;
  l: ML<Node> = ML<Node>();
  return t<int>() + t<P>() + t<Node>() + f(Node(1)) + g(Node(1)) - 4;
}
)"));
  // The template rule is the template's `T` (or `T?`, or `Id<T>`, which
  // is `T`), whatever its argument; a compound a template writes is what
  // it is written out: `MF<(T, int)>` is `(mutable (T, int)) -> int`, a
  // value's error at each instance.
  const std::string tmpl = head + R"(struct Pt<T> { x: T; }
type Id<X> = X;
type O<X> = X?;
)";
  expectOk(semaCheck(tmpl + R"(fn t<T>() -> int {
  let v: MF<T>? = None;
  let w: MF<Id<T>>? = None;
  let o: MF<O<T>>? = None;
  return 0;
}
fn main() -> int => t<(int, int)>() + t<Pt<int>>() + t<int>();
)"));
  const std::string calls = "fn main() -> int => t<int>() + t<Node>();\n";
  auto compound = semaCheck(tmpl + R"(fn t<T>() -> int {
  let v: MF<(T, int)>? = None;
  let w: MF<Pt<T>>? = None;
  let i: MF<Id<(T, Node)>>? = None;
  return 0;
}
)" + calls);
  auto compoundWritten = semaCheck(tmpl + R"(fn t<T>() -> int {
  let v: ((mutable (T, int)) -> int)? = None;
  let w: ((mutable Pt<T>) -> int)? = None;
  let i: ((mutable (T, Node)) -> int)? = None;
  return 0;
}
)" + calls);
  expectAll(compound,
            {":12:3: error: 'mutable' applies to objects; '(int, int)' is a "
             "value",
             ":13:3: error: 'mutable' applies to objects; 'Pt<int>' is a "
             "value",
             ":14:3: error: 'mutable' applies to objects; '(int, Node)' is a "
             "value",
             ":12:3: error: 'mutable' applies to objects; '(Node, int)' is a "
             "value"});
  expectErrors(compound, 6);
  EXPECT_EQ(diagnosticLines(compound), diagnosticLines(compoundWritten))
      << compound.Diagnostics << compoundWritten.Diagnostics;
  // A `mutable X` element, or `mutable X?`, is refused at the declaration,
  // with the definition without it.
  // (Only the element: a function type's `mutable X` parameter stays.)
  auto decl = semaCheck(R"(class Xa { id: int; }
type M<X> = (mutable X, int);
type M2<X, Y> = (mutable X?, (int, mutable Y));
type M3<X> = (Xa, mutable X)?;
type M4<X> = ((mutable X) -> int, mutable X);
fn main() -> int { return 0; }
)");
  const std::string why =
      " as an element, an error for every argument a use writes: an element "
      "takes no 'mutable' (it is written as its variable is), and a value "
      "takes none at all; write 'type ";
  for (const std::string &d :
       {":2:1: error: type 'M' writes 'mutable X'" + why + "M<X> = (X, int);'",
        ":3:1: error: type 'M2' writes 'mutable X?'" + why +
            "M2<X, Y> = (X?, (int, Y));'",
        ":4:1: error: type 'M3' writes 'mutable X'" + why +
            "M3<X> = (Xa, X)?;'",
        ":5:1: error: type 'M4' writes 'mutable X'" + why +
            "M4<X> = ((mutable X) -> int, X);'"})
    EXPECT_NE(decl.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                           << decl.Diagnostics;
  expectErrors(decl, 4);
  // The advice, applied.
  expectOk(semaCheck(R"(class Xa { id: int; }
type M<X> = (X, int);
type M2<X, Y> = (X?, (int, Y));
type M3<X> = (Xa, X)?;
type M4<X> = ((mutable X) -> int, X);
fn bump(x: mutable Xa) -> int { x.id += 1; return x.id; }
fn main() -> int {
  let m: M<int> = (1, 2);
  let m2: M2<Xa, int> = (None, (3, 4));
  let m3: M3<int> = (Xa(5), 6);
  let m4: M4<Xa> = (bump, Xa(0));
  return m.0 + m2.1.0 + m4.0(Xa(-1)) - 4;
}
)"));
}

// The concurrency checks see an alias's form as written: a `mutex` alias is
// locked, an `atomic` one changes by its operations and copies as a handle,
// an `atomic shared` one is frozen, and the send check and `parallel for`
// see each.  The program with the aliases and the one with them written
// out give the same diagnostics.
TEST(TypeDecl, AFormInConcurrency) {
  expectOk(semaCheck(
      R"(class Node { id: int; view fn get() -> int { return self.id; } }
class Holder { lockNode: M; hits: C; frozen: AS; }
type M = mutex Node;
type C = atomic int;
type AS = atomic shared Node;
type A3 = atomic int[3];
fn bump(m: M) { lock m as n: inout { n.id += 1; } }
fn tick(c: C, by: int) { c += by; }
fn fresh(v: int) -> C { return v; }
fn read(a: AS) -> int { return a.id + a.get(); }
async fn sum(a: AS) -> int { return a.id; }
fn total(a: A3) -> int { return a[0] + a[1] + a[2]; }
fn main() -> int {
  let m: M = Node(1);
  bump(m);
  let h = Holder(Node(2), 0, Node(3));
  lock h.lockNode as n: inout { n.id = 5; }
  h.hits += 2;
  c: C = 5;
  c += 1;
  expected = 6;
  let swapped = c.compareExchange(expected, 9);
  let old = c.exchange(10);
  d = c;
  d += 1;
  tick(c, 2);
  k = fresh(3);
  k += 1;
  let a: AS = Node(7);
  let t = sum(a);
  hits: A3 = [0; 3];
  parallel for i in 0..30 { hits[i % 3] += 1; lock m as n: inout { n.id += i; } }
  n = 0;
  lock m as v: view { n = v.id; }
  return await t + c + d + old + k + read(a) + total(hits) + n + (if swapped then 1 else 0);
}
)"));
  const char *withAliases =
      R"(class Node { id: int; fn tick() { self.id += 1; } }
type M = mutex Node;
type C = atomic int;
type AS = atomic shared Node;
type SN = shared Node;
async fn give() -> SN { return Node(1); }
async fn take(s: SN) -> int { return s.id; }
fn show(n: view Node) -> int { return n.id; }
fn grow(n: inout Node) { n.id = 2; }
fn main() -> int {
  let m: M = Node(1);
  let x = m.id;
  show(m);
  lock m as n: view { n.id = 3; }
  let a: AS = Node(2);
  a.id = 4;
  a.tick();
  grow(a);
  let c: C = 1;
  c += 1;
  let w = c.exchange(2);
  d: C = 0;
  d *= 2;
  s: SN = Node(3);
  let t = take(s);
  parallel for i in 0..2 { let k = s.id; }
  return 0;
}
)";
  const char *writtenOut =
      R"(class Node { id: int; fn tick() { self.id += 1; } }
type M = mutex Node;
type C = atomic int;
type AS = atomic shared Node;
type SN = shared Node;
async fn give() -> shared Node { return Node(1); }
async fn take(s: shared Node) -> int { return s.id; }
fn show(n: view Node) -> int { return n.id; }
fn grow(n: inout Node) { n.id = 2; }
fn main() -> int {
  let m: mutex Node = Node(1);
  let x = m.id;
  show(m);
  lock m as n: view { n.id = 3; }
  let a: atomic shared Node = Node(2);
  a.id = 4;
  a.tick();
  grow(a);
  let c: atomic int = 1;
  c += 1;
  let w = c.exchange(2);
  d: atomic int = 0;
  d *= 2;
  s: shared Node = Node(3);
  let t = take(s);
  parallel for i in 0..2 { let k = s.id; }
  return 0;
}
)";
  auto r = semaCheck(withAliases);
  expectAll(
      r, {":6:1: error: the result of 'async fn' 'give' (a 'shared Node') "
          "cannot cross to the task's awaiter",
          ":12:11: error: 'm' is a 'mutex Node': reach its contents in 'lock "
          "m as c: view { }' (or 'inout')",
          ":13:8: error: 'm' is a 'mutex Node': a cell's contents are reached "
          "in a 'lock' block",
          ":14:23: error: 'n' is a 'view' local; cannot assign to its field "
          "'id'",
          ":16:3: error: 'a' is frozen (an 'atomic shared Node'); cannot "
          "assign to its field 'id'",
          ":17:3: error: 'a' is frozen (an 'atomic shared Node'); 'tick' is "
          "not a 'view fn'",
          ":18:8: error: 'a' is declared with 'let' and cannot be passed to "
          "'inout' parameter 'n'",
          ":20:3: error: 'c' is declared with 'let' and cannot be reassigned",
          ":21:11: error: 'c' is declared with 'let' and cannot be changed by "
          "'exchange'",
          ":23:3: error: 'd' is 'atomic': this operator reads and writes it "
          "separately",
          ":25:16: error: 's' is 'shared Node': it never crosses to a task",
          ":26:36: error: 's' (a 'Node') cannot be used in a 'parallel for' "
          "body"});
  expectErrors(r, 12);
  EXPECT_EQ(diagnosticLines(r), diagnosticLines(semaCheck(writtenOut)));
}

// A call, a path, an `impl` block and a superclass name a class, which an
// alias with a form is not: each is an error that names the class, and the
// advice compiles.  An error set's member is an error type, with no form.
TEST(TypeDecl, AFormIsNoClass) {
  auto r = semaCheck(R"(class Node { id: int; }
impl Node { static fn make() -> Node => Node(0); }
class Bad is Raisable { n: int; }
impl Bad { view fn message() -> Str => "bad"; }
type SN = shared Node;
type S<X> = shared X;
type SB = shared Bad;
type E = SB | Bad;
impl SN { fn more() -> int => 1; }
class D extn SN { k: int; }
fn f() -> int ! SB { return 1; }
fn main() -> int {
  let a = SN(1);
  let b = SN::make();
  let c = S<Node>(2);
  return 0;
}
)");
  expectAll(r, {":8:10: error: 'SB' in error set 'E' is 'shared Bad', which "
                "carries a qualifier: a member is an error type, without one "
                "(write 'Bad')",
                ":9:1: error: 'impl' for type 'SN', which is 'shared Node': an "
                "'impl' block names the class or the struct ('impl Node')",
                ":10:1: error: superclass 'SN' of class 'D' is type 'SN', "
                "which is 'shared Node': a superclass names the class ('extn "
                "Node')",
                ":11:17: error: 'SB' in 'int ! SB' is 'shared Bad', which "
                "carries a qualifier",
                ":14:11: error: 'SN::make' names type 'SN', which is 'shared "
                "Node': a path names the enum, the class or the struct "
                "('Node::make')"});
  expectErrors(r, 5);
  expectOk(semaCheck(R"(class Node { id: int; }
impl Node { static fn make() -> Node => Node(0); }
class Bad is Raisable { n: int; }
impl Bad { view fn message() -> Str => "bad"; }
type SN = shared Node;
type S<X> = shared X;
impl Node { fn more() -> int => 1; }
class D extn Node { k: int; }
fn f() -> int ! Bad { return 1; }
fn main() -> int {
  let a: SN = Node(1);
  let b: SN = Node::make();
  let c: S<Node> = Node(2);
  return a.id + b.id + c.id - 3;
}
)"));
}

// A constructor through an alias with a form constructs the class and
// holds the object as a place of the alias's type does: `SN(1)` is the
// `Node(1)` that `let t: SN = Node(1);` holds, a `shared Node`, with that
// place's checks (the send check of a frozen object or a mutex's, and a
// `shared` value stored only as `shared`).  A cell is no object a call
// makes, and a static call through the alias still names the class.
TEST(TypeDecl, AConstructorThroughAForm) {
  expectOk(semaCheck(R"(class Node { id: int; }
type SN = shared Node;
type AS = atomic shared Node;
type M = mutex Node;
type S<X> = shared X;
type Id<X> = X;
class Bag { s: SN; m: M; }
fn look(n: view Node) -> int => n.id;
fn give() -> AS { return AS(1); }
fn main() -> int {
  let s = SN(2);
  let s2 = s;
  t = S<Node>(3);
  let k = Id<SN>(4);
  let a = give();
  l = M(5);
  lock l as n: inout { n.id += 1; }
  lock M(6) as n: inout { n.id += 1; }
  let b = Bag(SN(7), M(8));
  r = 0;
  lock l as n: view { r = n.id; }
  return s.id + s2.id + t.id + k.id + a.id + look(AS(9)) + look(SN(10)) +
         r + b.s.id - 44;
}
)"));
  auto r = semaCheck(R"(class Node { id: int; }
class Bad { s: shared Node; }
type SN = shared Node;
type AB = atomic shared Bad;
type M = mutex Node;
type C = atomic int;
type OS = shared Node?;
async fn job(n: Node) -> int { return n.id; }
fn look(n: view Node) -> int => n.id;
fn main() -> int {
  let s: SN = Node(1);
  let a = AB(s);
  let u: mutable SN = SN(2);
  let x: Node = SN(3);
  let t = job(SN(4));
  let c = C(5);
  let o = OS(6);
  let v = look(M(7));
  let w = M(8).id;
  let c2 = C(Node(1));
  let c3 = C(True);
  return 0;
}
)");
  expectAll(
      r,
      {":12:11: error: cannot make 'AB(...)' (a 'Bad') 'atomic shared': "
       "field 's' is 'shared Node': a 'shared' reference is aliased on its "
       "own thread",
       ":13:3: error: cannot store a 'shared Node' in variable 'u', a "
       "'shared mutable' reference: a 'shared' reference is stored only as "
       "'shared'",
       ":14:3: error: cannot store a 'shared Node' in variable 'x', a unique "
       "reference",
       ":15:15: error: 'SN(...)' is 'shared Node': it never crosses to a task",
       ":16:11: error: 'C' is 'atomic int', a cell, which no call makes: give "
       "its value to a place of type 'C' ('c: C = 5;')",
       ":17:11: error: type 'OS' is 'shared Node?', which is not made by a "
       "call",
       ":18:16: error: 'M(...)' is a 'mutex Node': a cell's contents are "
       "reached in a 'lock' block, not borrowed by 'view' parameter 'n' of "
       "'look'",
       ":19:11: error: 'M(...)' is a 'mutex Node': reach its contents in "
       "'lock M(...) as c: view { }' (or 'inout')",
       // (An example only with a literal of the cell's value.)
       ":20:12: error: 'C' is 'atomic int', a cell, which no call makes: give "
       "its value to a place of type 'C'\n",
       ":21:12: error: 'C' is 'atomic int', a cell, which no call makes: give "
       "its value to a place of type 'C'\n"});
  expectErrors(r, 10);
  // The advice, applied.
  expectOk(semaCheck(R"(class Node { id: int; }
type C = atomic int;
type M = mutex Node;
fn main() -> int {
  c: C = 5;
  c += 1;
  w = 0;
  lock M(8) as n: view { w = n.id; }
  return c + w - 14;
}
)"));
}

// A slice is a borrowed parameter's type, through a `type` as written:
// each other place is the slice's error, as `int[]` written there is.
TEST(TypeDecl, ASliceIsABorrowedParametersOnly) {
  expectOk(semaCheck(R"(type Ints = int[];
type Each<T> = T[];
fn sum(xs: view Ints) -> int => xs[0] + xs[1];
fn zero(xs: inout Each<int>) { xs[0] = 0; }
fn apply(f: (view Ints) -> int) -> int => f([1, 2]);
fn main() -> int {
  a = [1, 2, 3];
  zero(a);
  return sum(a) + apply(sum) - 8;
}
)"));
  auto r = semaCheck(R"(type Ints = int[];
type Each<T> = T[];
class C { s: Ints; }
fn mk() -> Ints? { return None; }
fn take(x: Each<int>) -> int => 0;
fn pair(t: (Ints, int)) -> int => 0;
fn call(g: (Ints) -> int) -> int => 0;
fn back(a: view Ints) -> view Ints { return a; }
fn main() -> int {
  let s: Ints = [1, 2, 3];
  return 0;
}
)");
  expectAll(r, {"field 's' in class 'C' has type 'int[]': a slice can only be "
                "a 'view' or 'inout' parameter, and an array has a length "
                "('int[3]')",
                "function 'mk' return type has type 'int[]': a slice can only "
                "be a 'view' or 'inout' parameter",
                "parameter 'x' has type 'int[]': a slice can only be a 'view' "
                "or 'inout' parameter",
                "parameter 't' element 0 has type 'int[]': a slice can only be "
                "a 'view' or 'inout' parameter, and a tuple element cannot be "
                "an array yet",
                "parameter 'g' parameter 1 has type 'int[]'",
                "function 'back' return type has type 'int[]'",
                "variable 's' has type 'int[]': a slice can only be a 'view' "
                "or 'inout' parameter"});
  expectErrors(r, 7);
}

// A `type` that names a fixed-size array is that array as another array's
// element: `R[3]` with `type R = int[2];` is `int[3][2]`, and so is
// `G<int>[3]` with `type G<X> = X[2];`.
TEST(TypeDecl, AnArrayInAnArray) {
  expectOk(semaCheck(R"(type R = int[2];
type M = R[3];
type G<X> = X[2];
type H<X> = G<X>;
fn main() -> int {
  let x: R[3] = [[1, 2], [3, 4], [5, 6]];
  let y: M = x;
  let z: int[3][2] = y;
  let g: G<int>[3] = z;
  let h: H<int>[3] = g;
  return h[2][1] - 6;
}
)"));
}

// A struct holding itself through a `type` is the struct's error; a class
// holding itself through one, or an optional field of one, is not.
TEST(TypeDecl, RecursionThroughAStructOrAClass) {
  expectOk(semaCheck(R"(class Tree<T> { kid: Child<T>; v: T; }
type Child<T> = Tree<T>?;
class Link { next: Next; }
type Next = Link?;
fn main() -> int { return 0; }
)"));
  auto r = semaCheck(R"(struct Cons { v: int; rest: Rest; }
type Rest = (int, Cons);
fn main() -> int { return 0; }
)");
  expectAll(r, {"struct 'Cons' contains itself"});
  expectErrors(r, 1);
}

// The bound a parameter needs where the definition passes it to a template
// is asked for at the declaration, with the declaration to write; the use's
// arguments are held to the declared bounds.
TEST(TypeDecl, Bounds) {
  auto r = semaCheck(R"(import ::collections as cl;
type Index<K> = cl::HashMap<K, int>;
fn main() -> int { return 0; }
)");
  expectAll(r, {"'K' does not implement trait 'Hashable', which "
                "'cl::HashMap' requires of 'K': declare it 'type Index<K is "
                "Hashable> = cl::HashMap<K, int>;'"});
  expectErrors(r, 1);
  // The advice compiles.
  expectOk(semaCheck(R"(import ::collections as cl;
type Index<K is Hashable> = cl::HashMap<K, int>;
fn main() -> int { return 0; }
)"));
  r = semaCheck(R"(import ::collections as cl;
struct P { x: int; }
type Index<K is Hashable> = cl::HashMap<K, int>;
type Pair<T> = (T, T);
type Fd = int;
fn a(x: Index<P>) { }
fn b(x: Pair) { }
fn c(x: Pair<int, int>) { }
fn d(x: Fd<int>) { }
fn main() -> int { return 0; }
)");
  expectAll(r, {"'P' does not implement trait 'Hashable', which 'Index' "
                "requires of 'K'",
                "parameter 'x' names generic type 'Pair' without type "
                "arguments (write 'Pair<...>')",
                "type 'Pair' takes 1 type argument, got 2",
                "parameter 'x' names type 'Fd', which is not generic and "
                "takes no type arguments (write 'Fd')"});
  expectErrors(r, 4);
}

// An `is` list is a claim, checked against the definition.
TEST(TypeDecl, AClaimIsChecked) {
  expectOk(semaCheck(R"(struct Point is Hashable { x: int; y: int; }
impl Point {
  view fn hash() -> int => self.x;
}
type P = Point is Hashable;
type I = int is Copyable;
fn main() -> int { return 0; }
)"));
  auto r = semaCheck(R"(struct Point { x: int; y: int; }
type P = Point is Hashable;
fn main() -> int { return 0; }
)");
  expectAll(r, {"struct 'Point' is not 'Hashable' (claimed by type 'P')"});
  expectErrors(r, 1);
  // What a generic one's list names is said at its declaration, with no
  // use: each a trait, named once, with as many arguments as it takes.
  r = semaCheck(R"(trait Conv<U> { view fn conv() -> U; }
class Box<T> { v: T; }
type N<T> = Box<T> is Nope;
type R<T> = Box<T> is Copyable & Copyable;
type A<T> = Box<T> is Conv;
type K<T> = Box<T> is Conv<T, int>;
type S<T> = Box<T> is Box<int>;
fn main() -> int { return 0; }
)");
  expectAll(r, {"type 'R' lists 'Copyable' twice: a trait is named once in "
                "an 'is' list"});
  expectAll(r, {"unknown trait 'Nope'",
                "trait 'Conv' expects 1 type argument(s), got 0",
                "trait 'Conv' expects 1 type argument(s), got 2",
                "'Box' is not a trait"});
  expectErrors(r, 5);
}

// A claim of another module's generic `type` is checked at each use, the
// module's own traits too: the trait is the module's, whatever this file
// names, and what implements it is what the module's interface says (its
// classes, structs and enums, an instance of its templates by their blocks
// or an enum's `is` list, and a subclass of one of them here).  The verdicts
// are those of the program declaring the same in one file.
TEST(TypeDecl, AClaimOfAModulesTrait) {
  const char *lib = R"(trait Named { view fn name() -> Str; }
trait Conv<U> { view fn conv() -> U; }
class Dog is Named { view fn name() -> Str { return "Rex"; } }
class Cat { n: int; }
impl Conv<int> for Cat { view fn conv() -> int { return self.n; } }
struct Pt { x: int; }
impl Named for Pt { view fn name() -> Str { return "pt"; } }
class Box<T> is Named { v: T; view fn name() -> Str { return "box"; } }
class Bx2<T> { v: T; }
impl Named for Bx2<T is Hashable> { view fn name() -> Str { return "bx2"; } }
type Id<T> = T is Named;
type B<T> = Box<T> is Named;
type B2<T> = Bx2<T> is Named;
type CI<T> = T is Conv<int>;
type CT<T> = T is Conv<T>;
fn mk() -> Box<int> => Box<int>(1);
trait Tag;
enum Color is Tag { Red, Green }
enum Hue { Dark, Light }
enum Opt<T> is Tag { Some(v: T), Nothing }
type TT<T> = T is Tag;
)";
  expectOk(semaCheckBeside({{"lib.pkn", lib}}, R"(import lib;
trait Named { view fn other() -> int; }
class Pup extn lib::Dog;
fn main() -> int {
  let d: lib::Id<lib::Dog> = lib::Dog();
  let p: lib::Id<Pup> = Pup();
  let q: lib::Id<lib::Pt> = lib::Pt(1);
  let b: lib::B<int> = lib::mk();
  let s: lib::B<Str> = lib::Box<Str>("a");
  let n: lib::Id<lib::Box<Str>> = lib::Box<Str>("b");
  let h: lib::B2<int> = lib::Bx2<int>(1);
  let c: lib::CI<lib::Cat> = lib::Cat(4);
  let e: lib::TT<lib::Color> = lib::Color::Green;
  let o: lib::TT<lib::Opt<Pup>> = lib::Opt<Pup>::Nothing;
  return c.n - 4;
}
)"));
  const char *uses = R"(fn main() -> int {
  let a: lib::Id<Own> = Own();
  let b: lib::Id<lib::Cat> = lib::Cat(1);
  let c: lib::CT<lib::Cat> = lib::Cat(2);
  let d: lib::CI<lib::Dog> = lib::Dog();
  let e: lib::B2<(int) -> int> = lib::Bx2<(int) -> int>(fn(x: int) => x);
  let f: lib::TT<lib::Hue> = lib::Hue::Dark;
  return 0;
}
)";
  auto r = semaCheckBeside({{"lib.pkn", lib}},
                           std::string("import lib;\nclass Own;\n") + uses);
  const std::vector<std::string> expected = {
      ":4:3: error: class 'Own' is not 'lib::Named' (claimed by type 'Id')",
      ":5:3: error: class 'Cat' is not 'lib::Named' (claimed by type 'Id')",
      ":6:3: error: class 'Cat' is not 'lib::Conv<Cat>' (claimed by type 'CT')",
      ":7:3: error: class 'Dog' is not 'lib::Conv<int>' (claimed by type 'CI')",
      std::string(":8:3: error: class 'Bx2<(int) -> int>' is not ") +
          "'lib::Named' (claimed by type 'B2')",
      ":9:3: error: enum 'Hue' is not 'lib::Tag' (claimed by type 'TT')"};
  EXPECT_EQ(diagnosticLines(r), expected) << r.Diagnostics;
  // In one file: the same verdicts, the trait spelled without a qualifier.
  std::string local = std::string(lib) + "class Own;\n" + uses;
  for (size_t at; (at = local.find("lib::")) != std::string::npos;)
    local.erase(at, 5);
  r = semaCheck(local);
  std::vector<std::string> lines = diagnosticLines(r);
  ASSERT_EQ(lines.size(), expected.size()) << r.Diagnostics;
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string want = expected[i].substr(expected[i].find(" error"));
    for (size_t at; (at = want.find("lib::")) != std::string::npos;)
      want.erase(at, 5);
    EXPECT_NE(lines[i].find(want), std::string::npos) << lines[i] << "\n"
                                                      << want;
  }
}

// A `type` that names a class or a struct stands in for it in an `impl`
// block and as a superclass; one that names neither cannot.
TEST(TypeDecl, ImplAndSuperclass) {
  expectOk(semaCheck(R"(trait Named { view fn name() -> Str; }
class Shape { sides: int; }
type Base = Shape;
class Square extn Base;
impl Base {
  view fn describe() -> Str => Str(self.sides);
}
impl Named for Base {
  view fn name() -> Str => "shape";
}
impl Square {
  fn __init__() { __super__(4); }
}
fn main() -> int {
  s = Square();
  return int(s.describe().len() + s.name().len());
}
)"));
  auto r = semaCheck(R"(class Base { v: int; }
type P = (int, int);
type G<T> = (T, int);
type B2 = (Base, int);
impl P { fn f() -> int => 1; }
impl G<T> { fn f() -> int => 1; }
class D extn B2;
fn main() -> int {
  let x = P(1, 2);
  return 0;
}
)");
  expectAll(r, {"'impl' for type 'P', which is '(int, int)': an 'impl' block "
                "is a class's or a struct's",
                "'impl' for generic type 'G'",
                "superclass 'B2' of class 'D' is type 'B2', which is '(Base, "
                "int)', not a class",
                "type 'P' is '(int, int)', which is not made by a call: a "
                "class or a struct is constructed by its name"});
  expectErrors(r, 4);
  // An instance of a generic type is no block's or superclass's, and a
  // path through a generic `type` is not written yet.
  r = semaCheck(R"(import ::collections as cl;
trait Twice { view fn twice() -> int; }
class Base<T> { v: T; }
enum Opt<T> { Some(v: T), Nothing }
type L = cl::List<int>;
type BI = Base<int>;
type B2 = BI;
type GO<T> = Opt<T>;
impl Twice for L { view fn twice() -> int => 2; }
class D extn BI;
class E extn B2;
fn main() -> int {
  let o = GO<int>::Nothing;
  return 0;
}
)");
  expectAll(r, {"'impl' for type 'L', which is 'cl::List<int>': an 'impl' "
                "block names a class or a struct, not an instance of a "
                "generic one",
                "superclass 'BI' of class 'D' is type 'BI', which is "
                "'Base<int>': a superclass cannot be generic",
                "superclass 'B2' of class 'E' is type 'B2', which is "
                "'Base<int>': a superclass cannot be generic",
                "'GO::Nothing' names generic type 'GO': a path through a "
                "generic 'type' is not supported yet; name what it stands "
                "for ('Opt<T>')"});
  expectErrors(r, 4);
}

// A `type`'s name is a type's: no variable takes it.  A `type` that stands
// for more than kMaxTypeAliasParts parts is an error, however it is used.
// A bare qualifier needs its type.
TEST(TypeDecl, NamesAndSizes) {
  auto r = semaCheck(R"(type Fd = int;
type G<T> = shared;
fn main() -> int {
  let Fd = 1;
  return 0;
}
)");
  expectAll(r, {"'Fd' is a type name and cannot be used as a variable",
                "'shared' needs a type here ('shared T'); only a variable "
                "declaration infers it"});
  expectErrors(r, 2);
  std::string grown = "type A0 = int;\n";
  for (int k = 0; k < 9; ++k)
    grown += "type A" + std::to_string(k + 1) + " = (A" + std::to_string(k) +
             ", A" + std::to_string(k) + ", A" + std::to_string(k) + ");\n";
  r = semaCheck(grown + "fn main() -> int { return 0; }\n");
  expectAll(r, {"type 'A8' stands for a type of more than 4096 parts"});
  expectErrors(r, 1);
}

// A `type` names a type a value has: not `void`, written or as what a
// generic `type`'s instance stands for.  A function type's `void` result
// is its own, a generic one's argument included.
TEST(TypeDecl, NoVoid) {
  expectOk(semaCheck(R"(type Action = () -> void;
type Handler<R> = (int) -> R;
type Task<R> = (int, () -> R);
fn run(a: Action) { a(); }
fn log(x: int) { }
fn main() -> int {
  run(fn() { });
  let h: Handler<void> = log;
  h(3);
  let t: Task<void> = (1, fn() { });
  t.1();
  return t.0 - 1;
}
)"));
  auto r = semaCheck(R"(type V = void;
type G<T> = T;
fn f() -> G<void> { }
fn main() -> int { return 0; }
)");
  expectAll(r, {"type 'V' names 'void', which no value has: a 'type' names a "
                "type a variable can have",
                "type 'G<void>' names 'void', which no value has"});
  expectErrors(r, 2);
}

// `type` is a word only at the start of a top-level declaration.
TEST(TypeDecl, TypeIsAnOrdinaryNameElsewhere) {
  expectOk(semaCheck(R"(struct Tok { type: int; }
fn type() -> int => 1;
fn main() -> int {
  let t = Tok(type());
  return t.type;
}
)"));
  expectOk(semaCheck(R"(fn main() -> int {
  type = 2;
  return type;
}
)"));
}

// A public `type` stands for no private type, generic or not (a private
// `type` it names is what that one stands for, and a parameter what a use
// gives); another module's `type` is named through its qualifier, and a
// private one is not reachable.
TEST(TypeDecl, Modules) {
  auto r = semaCheck(R"(struct _S { x: int; }
struct _B<T> { v: T; }
type _GS<X> = (_S, X);
type _H<X> = _GS<X>;
type Pub = (_S, int);
type _Ok = (_S, int);
type G1<T> = (_S, T);
type G2<T> = _B<T>;
type G3<T> = _H<T>[2];
type G4<T> = (T) -> _S;
type G5 = _H<int>;
type _G6<T> = (_S, T);
fn main() -> int { return 0; }
)");
  expectAll(r, {"type 'Pub' is public but names the private type '_S'; "
                "make the type private or the named type public"});
  expectAll(r, {"type 'G1' is public but names the private type '_S'",
                "type 'G2' is public but names the private type '_B'",
                "type 'G3' is public but names the private type '_S'",
                "type 'G4' is public but names the private type '_S'",
                "type 'G5' is public but names the private type '_S'"});
  expectErrors(r, 6);
  const char *lib = R"(struct Point { x: int; y: int; }
type Fd = int;
type Pt = Point;
type _Hidden = (int, int);
type Pair<T> = (T, T);
type _Priv = int;
type _G<T> = (T, int);
type _H<T> = _G<T>;
type PubG<T> = (_Priv, T);
type PubG2<T> = _G<T>;
type PubG3<T> = _H<T>?;
type PubP<_T> = (_T, int);
fn first(p: Pair<int>) -> Fd => p.0;
)";
  expectOk(semaCheckBeside({{"m.pkn", lib}}, R"(import m;
fn main() -> int {
  let a: m::Fd = 3;
  let p: m::Pt = m::Pt(1, 2);
  let q: m::Pair<int> = (a, p.y);
  let g: m::PubG<int> = (1, 2);
  let h: m::PubG2<Str> = ("s", 3);
  let o: m::PubG3<int> = (4, 5);
  let u: m::PubP<int> = (6, 7);
  return m::first(q) + g.0 + h.1 + u.0 - 10;
}
)"));
  r = semaCheckBeside({{"m.pkn", lib}}, R"(import m;
fn main() -> int { let h: m::_Hidden = (1, 2); return h.0; }
)");
  expectAll(r, {"'m::_Hidden' is private to module 'm'"});
  expectErrors(r, 1);
}

// Another module's `type`s: an instance of a template it names is
// constructed through it and its static functions called, and its generic
// one's claims are checked at each use (a built-in trait's here; the
// module's own: AClaimOfAModulesTrait).  (A `type` named like one of this
// file's import qualifiers is refused: ModuleTests.)
TEST(TypeDecl, AcrossModules) {
  const char *lib = R"(import ::collections as cl;
struct P<T> { v: T; }
impl P<T is Copyable> { static fn make(v: T) -> P<T> => P<T>(v); }
class K<T> { v: T; }
impl K<T is Copyable> { static fn mk(v: T) -> K<T> => K<T>(v); }
type Names = cl::List<Str>;
type PI = P<int>;
type KI = K<int>;
type G<T> = cl::List<T> is Copyable;
type H<T> = T is Showable;
fn f() -> int => PI::make(2).v;
)";
  // (`PI`'s instance is the module's, made by `f`; `KI`'s is made here.)
  expectOk(semaCheckBeside({{"m.pkn", lib}}, R"(import m;
fn main() -> int {
  let p = m::PI(3);
  let k = m::KI(4);
  let q = m::PI::make(5);
  let j = m::KI::mk(6);
  names = m::Names();
  names.push("a");
  return p.v + k.v + q.v + j.v + m::f() - 20;
}
)"));
  auto r = semaCheckBeside({{"m.pkn", lib}}, R"(import m;
fn f(a: view m::G<int>, b: m::H<(int) -> int>) { }
fn main() -> int { return 0; }
)");
  expectAll(r, {"struct 'List<int>' is not 'Copyable'", "(claimed by type 'G')",
                "type '(int) -> int' is not 'Showable' (claimed by type 'H')"});
  expectErrors(r, 2);
}

// A module's alias with a form is the local one: its form comes with it,
// combines at a use as written, and is checked by the concurrency rules.
TEST(TypeDecl, AFormAcrossModules) {
  const char *lib = R"(import ::error as err;
class Node { id: int; }
type SN = shared Node;
type AS = atomic shared Node;
type M = mutex Node;
type C = atomic int;
type OS = shared Node?;
type RS = shared Node ! err::Status;
type S<X> = shared X;
fn mk(n: shared Node) -> RS { return n; }
)";
  expectOk(semaCheckBeside({{"m.pkn", lib}}, R"(import m;
import ::error as err;
fn bump(l: m::M) { lock l as n: inout { n.id += 1; } }
fn main() -> int {
  let s: m::SN = m::Node(1);
  let s2 = s;
  t: mutable m::SN = m::Node(2);
  t.id = 3;
  let a: m::AS = m::Node(4);
  let l: m::M = m::Node(5);
  bump(l);
  c: m::C = 6;
  c += 1;
  d = c;
  d += 1;
  let o: m::OS = s;
  let g: m::S<m::Node> = s;
  let r: m::RS = m::mk(s);
  let s3 = m::SN(7);
  let g2 = m::S<m::Node>(8);
  let a2 = m::AS(9);
  l2 = m::M(10);
  bump(l2);
  total = 0;
  match r {
    v: shared m::Node { total += v.id; }
    ! e: err::Status { }
  }
  return total + s2.id + t.id + a.id + c + d + g.id + s3.id + g2.id + a2.id;
}
)"));
  auto r = semaCheckBeside({{"m.pkn", lib}}, R"(import m;
fn f1(a: mutable m::M) { }
fn f2(a: shared m::SN) { }
fn f3(a: inout m::SN) { }
fn f4(a: m::S<int>) { }
fn main() -> int {
  let a: m::AS = m::Node(4);
  a.id = 5;
  return 0;
}
)");
  expectAll(r, {"'mutable m::M' would be 'mutex mutable Node': 'mutex mutable' "
                "is spelled 'mutex'",
                "a type takes one qualifier: 'shared m::SN' puts 'shared' on "
                "'shared Node'",
                "parameter 'a' is 'inout shared Node', a form its type gives",
                "'shared' qualifies a reference; 'int' is a value",
                "'a' is frozen (an 'atomic shared Node'); cannot assign to its "
                "field 'id'"});
  expectErrors(r, 5);
  // A written argument's error from another module's `type`, with advice
  // spelled as this file names the type.
  auto args = semaCheckBeside({{"m.pkn", lib + std::string(R"(type Id<X> = X;
type F2<X> = (inout X) -> int;
)")}},
                              R"(import m;
fn f1(a: m::S<m::SN>) { }
fn f2(a: m::F2<m::SN>) { }
fn f3(a: m::Id<mutable m::Node>) { }
fn main() -> int { return 0; }
)");
  expectAll(args, {":2:7: error: a type takes one qualifier: 'm::S<m::SN>' "
                   "puts 'shared' on 'shared Node'; write 'm::S<m::Node>'",
                   ":3:7: error: type 'm::F2<m::SN>' lends its argument "
                   "'shared Node' by 'inout'",
                   "write 'm::F2<m::Node>'",
                   ":4:7: error: type 'm::Id<mutable Node>' carries no writes "
                   "at its top: write 'mutable m::Id<m::Node>' where the "
                   "writes are wanted"});
  expectErrors(args, 3);
  expectOk(semaCheckBeside({{"m.pkn", lib + std::string(R"(type Id<X> = X;
type F2<X> = (inout X) -> int;
)")}},
                           R"(import m;
fn f1(a: m::S<m::Node>) { }
fn f2(a: m::F2<m::Node>) { }
fn f3(a: mutable m::Id<m::Node>) { }
fn main() -> int { return 0; }
)"));
}

// A `type` joined with `|` is an error set: each member is an error type,
// a set or a `type` naming one is flattened into it, and the set is named
// in a result as its members are.
TEST(TypeDecl, ErrorSets) {
  expectOk(semaCheck(R"(class Missing is Raisable { key: int; }
impl Missing { view fn message() -> Str => "missing"; }
class Denied is Raisable { who: int; }
impl Denied { view fn message() -> Str => "denied"; }
class Busy is Raisable { n: int; }
impl Busy { view fn message() -> Str => "busy"; }
type Lookup = Missing | Denied;
type Access = Lookup;
type All = Access | Busy;
fn find(k: int) -> int ! Access {
  if k == 0 { raise Missing(k); }
  if k == 1 { raise Denied(k); }
  return k;
}
fn any(k: int) -> int ! All {
  if k == 2 { raise Busy(3); }
  return try find(k);
}
fn main() -> int {
  errors = 0;
  match any(1) {
    v: int { return v; }
    ! e: Missing { errors += e.key; }
    ! e: Denied { errors += e.who; }
    ! e: Busy { errors += e.n; }
  }
  return errors;
}
)"));
}

// A set's errors: a generic set, a qualified member, a member that is not
// an error, and a set that names itself.
TEST(TypeDecl, ErrorSetErrors) {
  auto r = semaCheck(R"(class Missing is Raisable { key: int; }
impl Missing { view fn message() -> Str => "missing"; }
class Plain { v: int; }
type G<T> = Missing | T;
type Q = shared Missing | Missing;
type N = Missing | Plain;
type X = Y | Missing;
type Y = X;
fn main() -> int { return 0; }
)");
  expectAll(r, {"error set 'G' has type parameters: a 'type' joined with '|' "
                "cannot be generic yet; name each member's type",
                "'shared Missing' in error set 'Q' carries a qualifier: a "
                "member is an error type, without one (write 'Missing')",
                "a 'type' joined with '|' holds errors for now: 'Plain' in "
                "error set 'N' does not implement trait 'Raisable': declare "
                "it 'class Plain is Raisable', and add 'view fn message() -> "
                "Str' in an 'impl Plain' block",
                "'X' names itself through 'Y': a 'type' is its definition"});
  expectErrors(r, 4);
  // A member refused for being no error asks for no arm of a match.
  r = semaCheck(R"(class E1 is Raisable;
impl E1 { view fn message() -> Str => "e"; }
class Plain;
type L = E1 | Plain;
fn g(x: L) -> int { match x { E1 { return 1; } } }
fn main() -> int { return 0; }
)");
  expectAll(r, {"holds errors for now: 'Plain' in error set 'L'"});
  expectErrors(r, 1);
}

// A module's error set is named through its qualifier.
TEST(TypeDecl, ErrorSetsInModules) {
  const char *lib = R"(class Missing is Raisable { key: int; }
impl Missing { view fn message() -> Str => "missing"; }
class Denied is Raisable { who: int; }
impl Denied { view fn message() -> Str => "denied"; }
type Lookup = Missing | Denied;
fn find(k: int) -> int ! Lookup {
  if k == 0 { raise Missing(k); }
  return k;
}
)";
  expectOk(semaCheckBeside({{"m.pkn", lib}}, R"(import m;
fn twice(k: int) -> int ! m::Lookup => 2 * try m::find(k);
fn main() -> int {
  match twice(1) {
    v: int { return v; }
    ! e: m::Missing { return e.key; }
    ! e: m::Denied { return e.who; }
  }
}
)"));
}
