// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: qualifiers on the parts of a type (#368;
// docs/language/19-concurrency.md, "Qualifiers in a type"): a type
// argument (`List<shared Node>`), a tuple's or an array's element
// (`(int, shared Node)`, `shared Node[4]`) and a function type's parameter
// or result (`(shared Node) -> int`).  A qualified part is part of the
// type: `List<shared Node>` is an instance of its own, Copyable where
// `List<Node>` is not, and a qualifier written on `T` joins T's own.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <string>

using namespace paykan::test;

namespace {

/// Expect @p r to have failed with each of @p diags.
void expectErrors(const SemaResult &r,
                  std::initializer_list<const char *> diags) {
  EXPECT_FALSE(r.Ok);
  for (const char *diag : diags)
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
}

} // namespace

// A qualifier on a part is kept on the type: a tuple's or an array's
// element held `shared` copies, and so does what holds it; the instance of
// a qualified type argument is its own, and its members take T's form.
TEST(QualifiedPart, PartsKeepTheirQualifier) {
  auto r = semaCheck(R"(import ::collections as cl;
class Node { v: int; }
fn keep(n: shared mutable Node) -> int { return n.v; }
fn main() -> int {
  s: shared mutable Node = Node(1);
  t: (int, shared mutable Node) = (1, s);
  u = t;
  xs: shared mutable Node[3] = [s, s, Node(2)];
  ys = xs;
  l = cl::List<shared mutable Node>();
  l.push(s);
  l.push(Node(3));
  first = l.get(0);
  first.v = 4;
  f: (shared mutable Node) -> int = keep;
  return u.1.v + ys[2].v + f(s) + keep(t.1);
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // `List<shared Node>` is not `List<Node>`, and a `shared` element never
  // becomes a unique one.
  auto distinct = semaCheck(R"(import ::collections as cl;
class Node { v: int; }
fn main() -> int {
  a: cl::List<Node> = cl::List<shared Node>();
  t = (1, Node(2));
  b: (int, shared Node) = move t;
  s: shared Node = Node(3);
  c: (int, Node) = (1, s);
  d = (1, s);
  e: (int, Node) = d;
  return 0;
}
)");
  expectErrors(distinct,
               {":4:3: error: initializer of type 'List<shared Node>' does not "
                "match declared type 'List<Node>' for variable 'a'",
                ":8:24: error: cannot store a 'shared Node' in an element of "
                "the tuple, a unique reference: a 'shared' reference is "
                "stored only as 'shared'",
                ":10:3: error: initializer of type '(int, shared Node)' does "
                "not match declared type '(int, Node)' for variable 'e'"});
  EXPECT_EQ(distinct.ErrorCount, 3u) << distinct.Diagnostics;
}

// What each part takes: a type argument every form but `mutex`, a tuple's
// element and a function type's parameter or result every form a variable
// or a parameter takes (#522); a borrow in a function type takes none, as a
// parameter does.
TEST(QualifiedPart, EachPartTakesItsForms) {
  auto r = semaCheck(R"(import ::collections as cl;
class Node { v: int; }
fn main() -> int {
  a: (int, Node) = (1, Node(1));
  c: cl::List<mutex Node> = cl::List<mutex Node>();
  e: (view shared Node) -> int = fn(n: view Node) => 1;
  g: cl::List<shared int> = cl::List<shared int>();
  return 0;
}
)");
  expectErrors(
      r, {":5:3: error: 'mutex' cannot qualify a type argument yet: a "
          "cell's contents are reached in a 'lock' block",
          ":6:3: error: variable 'e' parameter 1 is 'view shared': a borrow "
          "carries no qualifier",
          ":7:3: error: 'shared' qualifies a reference; 'int' is a value"});
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  auto fine = semaCheck(R"(import ::collections as cl;
class Node { v: int; }
fn read(n: mutex Node) -> int { return 0; }
fn mk() -> mutex Node { return Node(1); }
trait Conv<Q> {
  fn f(x: (mutex Node, Q)) -> int;
  fn g(x: (atomic Q, int)) -> int;
  fn h(x: (mutex Q, int)) -> int;
}
class C is Conv<Node>;
impl C {
  fn f(x: (mutex Node, Node)) -> int { return 1; }
  fn g(x: (atomic Node, int)) -> int { return 2; }
  fn h(x: (mutex Node, int)) -> int { return 3; }
}
fn main() -> int {
  a: cl::List<Node> = cl::List<Node>();
  b: cl::List<atomic Node> = cl::List<atomic Node>();
  c: (Node) -> shared Node = fn(n: Node) -> shared Node { return move n; };
  d: shared Node?[2] = [None, Node(1)];
  e: (int, atomic Node) = (1, Node(1));
  f: (mutex Node, int) = (Node(1), 2);
  g: (atomic Node) -> int = fn(n: atomic Node) => 1;
  h: (mutex Node) -> int = read;
  k: () -> mutex Node = mk;
  l: cl::List<(mutex Node, int)> = cl::List<(mutex Node, int)>();
  return 0;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// An array's element is unique, `shared` or `shared mutable`: a type argument
// that makes it a frozen object is refused where the template writes the
// array, a fixed-size one's, a slice's and a field's.
TEST(QualifiedPart, AnArraysElementIsUniqueOrShared) {
  auto r = semaCheck(R"(class Node { v: int; }
fn f<T>(xs: T[2]) -> int { return 0; }
fn g<T>(xs: view T[]) -> int { return 0; }
struct W<T> { xs: T[2]; }
fn main() -> int {
  a = f<atomic Node>([Node(1), Node(2)]);
  b = g<atomic Node>([Node(1), Node(2)]);
  w = W<atomic Node>([Node(1), Node(2)]);
  c = f<shared mutable Node>([Node(1), Node(2)]);
  d = g<shared Node>([Node(1), Node(2)]);
  return 0;
}
)");
  const std::string why =
      "error: 'atomic' cannot qualify an array's element yet: an array's "
      "element is 'shared' or 'shared mutable' (a frozen object or a cell "
      "goes in a tuple's element or a struct's field)";
  EXPECT_FALSE(r.Ok);
  for (const char *at : {":2:9: ", ":3:9: ", ":4:15: "})
    EXPECT_NE(r.Diagnostics.find(at + why), std::string::npos) << at << "\n"
                                                               << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
}

// A tuple's element and a function type's parameter or result take a cell
// and a frozen object (#522), as a variable and a parameter do: a tuple of
// one keeps its form, a fresh object becomes the cell where a slot or a join
// holds one, and a conditional's arm keeps its own form for the join.  A
// place converts as it is (a unique reference into a cell only by `move`, a
// tuple's parts not at all), and the cell in a tuple is reached in a `lock`
// block.
TEST(QualifiedPart, ATupleOrAFunctionTypeHoldsACell) {
  const std::string decls = R"(class Node { v: int; }
fn read(n: mutex Node) -> int { return 0; }
)";
  const std::string locals = "fn main() -> int { c = True; m: mutex Node = "
                             "Node(1); s: shared Node = Node(1); at: atomic "
                             "Node = Node(1); ";
  for (auto [body, type] :
       std::initializer_list<std::pair<const char *, const char *>>{
           {"x = (m, 1);", "(mutex Node, int)"},
           {"x = (at, 1);", "(atomic Node, int)"},
           {"x = if c then (m, 1) else (Node(2), 2);", "(mutex Node, int)"},
           {"x = if c then (Node(2), 2) else (m, 1);", "(mutex Node, int)"},
           {"x = if c then (Node(2), 2) else (s, 1);", "(shared Node, int)"},
           {"x = [(m, 1), (Node(2), 2)];", "(mutex Node, int)[2]"},
           {"x = [(Node(2), 2), (at, 1)];", "(atomic Node, int)[2]"},
           {"x = read;", "(mutex Node) -> int"}}) {
    auto r = semaCheck(decls + locals + body +
                       std::string(" bad: int = x; return 0; }"));
    EXPECT_NE(r.Diagnostics.find("initializer of type '" + std::string(type) +
                                 "' does not match declared type 'int'"),
              std::string::npos)
        << body << "\n"
        << r.Diagnostics;
    EXPECT_EQ(r.ErrorCount, 1u) << body << "\n" << r.Diagnostics;
  }
  for (auto [body, msg] :
       std::initializer_list<std::pair<const char *, const char *>>{
           {"n = Node(1); t: (mutex Node, int) = (n, 1);",
            "cannot store a 'Node' in an element of the tuple, a 'mutex' "
            "cell: a reference becomes a 'mutex' only by 'move'"},
           {"x = if c then (s, 2) else (m, 1);",
            "cannot store a 'mutex Node' in an element of the tuple, a "
            "'shared' reference: a 'mutex' cell is stored only as 'mutex'"},
           {"let f: (Node) -> int = read;",
            "initializer of type '(mutex Node) -> int' does not match "
            "declared type '(Node) -> int'"},
           {"p = (Node(1), 2); let q: (mutex Node, int) = move p;",
            "initializer of type '(Node, int)' does not match declared type "
            "'(mutex Node, int)'"},
           {"t: (mutex int, int) = (1, 2);",
            "'mutex' holds an object, not 'int': share it as 'atomic int'"},
           {"f: (mutex int) -> int = fn(n: mutex int) => 1;",
            "'mutex' holds an object, not 'int': share it as 'atomic int'"},
           {"t: (mutex Node, int) = (Node(1), 2); y = t.0.v;",
            "'t.0' is a 'mutex Node': reach its contents in 'lock t.0 as c: "
            "view { }' (or 'inout')"},
           {"t: (mutex Node, int) = (Node(1), 2); b = t.0 == t.0;",
            "'t.0' is a 'mutex Node': reach its contents in 'lock t.0 as c: "
            "view { }' (or 'inout')"}}) {
    auto r = semaCheck(decls + locals + body + std::string(" return 0; }"));
    EXPECT_NE(r.Diagnostics.find(msg), std::string::npos) << body << "\n"
                                                          << r.Diagnostics;
  }
}

// A mutex's contents are reached only in a `lock` block, so a value that
// holds one, a tuple, a struct or an enum, at any depth, neither compares
// nor shows by its parts, as the cell itself does not: `==`, `!=`, `Str`,
// `equals`, `toString` and a bound asking for either name the part.  Its own
// `impl` block gives it the trait, and an `atomic` part compares and shows
// as its object.
TEST(QualifiedPart, WhatHoldsACellNeitherComparesNorShows) {
  const std::string decls = R"(class Node { v: int; }
struct S { m: mutex Node; n: int; }
struct W { s: S; }
enum E { A(m: mutex Node), B }
fn same<T is Equatable>(a: view T, b: view T) -> bool { return a == b; }
fn show<T is Showable>(a: view T) -> Str { return Str(a); }
)";
  const std::string locals =
      "fn main() -> int { m: mutex Node = Node(1); s = S(m, 2); w = W(S(m, "
      "2)); t: (mutex Node, int) = (Node(1), 2); o: (mutex Node, int)? = t; "
      "e = E::A(m); ";
  // What each refusal says before the part that holds the cell, and after.
  struct Refused {
    const char *Body, *Head, *Part, *Tail;
  };
  const char *inS = "its field 'm' is a 'mutex Node', which ";
  const char *inT = "its element 0 is a 'mutex Node', which ";
  const char *inW = "its field 's' has type 'S', whose field 'm' is a 'mutex "
                    "Node', which ";
  const char *inE = "its field 'm' of variant 'A' is a 'mutex Node', which ";
  const char *notEq = "is not Equatable";
  const char *noText = "does not implement it";
  for (const Refused &c : std::initializer_list<Refused>{
           {"b = s == s;", "operator '==' is not defined for type 'S': ", inS,
            "is not Equatable; write its 'equals' in an 'impl Equatable for "
            "S' block"},
           {"b = s != s;", "operator '!=' is not defined for type 'S': ", inS,
            notEq},
           {"b = t == t;",
            "operator '==' is not defined for type '(mutex Node, int)': ", inT,
            notEq},
           {"b = o == o;",
            "operator '==' is not defined for type '(mutex Node, int)': ", inT,
            notEq},
           {"b = w == w;", "operator '==' is not defined for type 'W': ", inW,
            notEq},
           {"b = e == e;", "operator '==' is not defined for type 'E': ", inE,
            notEq},
           {"b = s.equals(s);", "'S' has no method 'equals': ", inS, notEq},
           {"b = t.equals(t);",
            "'(mutex Node, int)' has no method 'equals': ", inT, notEq},
           {"x = Str(s);",
            "'Str' cannot convert a value of type 'S', which does not "
            "implement trait 'Showable': ",
            inS, noText},
           {"x = Str(t);",
            "'Str' cannot convert a value of type '(mutex Node, int)', which "
            "does not implement trait 'Showable': ",
            inT, noText},
           {"x = Str(o);",
            "'Str' cannot convert a value of type '(mutex Node, int)?', which "
            "does not implement trait 'Showable': ",
            inT, noText},
           {"x = Str(e);",
            "'Str' cannot convert a value of type 'E', which does not "
            "implement trait 'Showable': ",
            inE, noText},
           {"x = s.toString();",
            "no method 'toString' on type 'S', which does not implement trait "
            "'Showable': ",
            inS, noText},
           {"b = same(s, s);",
            "'S' does not implement trait 'Equatable', which 'same' requires "
            "of 'T': ",
            inS, notEq},
           {"b = same(t, t);",
            "'(mutex Node, int)' does not implement trait 'Equatable', which "
            "'same' requires of 'T': ",
            inT, notEq},
           {"x = show(w);",
            "'W' does not implement trait 'Showable', which 'show' requires of "
            "'T': ",
            inW, noText}}) {
    std::string msg = c.Head;
    msg += c.Part;
    msg += c.Tail;
    std::string program = decls;
    program += locals;
    program += c.Body;
    program += " return 0; }";
    auto r = semaCheck(program);
    EXPECT_NE(r.Diagnostics.find(msg), std::string::npos) << c.Body << "\n"
                                                          << r.Diagnostics;
    EXPECT_EQ(r.ErrorCount, 1u) << c.Body << "\n" << r.Diagnostics;
  }
  std::string hashedProgram = decls;
  hashedProgram += R"(impl Hashable for S {
  view fn hash() -> int { return 1; }
}
fn main() -> int { return 0; }
)";
  std::string hashedMsg = "7:1: error: struct 'S' cannot implement "
                          "'Hashable': ";
  hashedMsg += inS;
  hashedMsg += "is not Equatable, and a Hashable type is Equatable";
  auto hashed = semaCheck(hashedProgram);
  EXPECT_NE(hashed.Diagnostics.find(hashedMsg), std::string::npos)
      << hashed.Diagnostics;
  EXPECT_EQ(hashed.ErrorCount, 1u) << hashed.Diagnostics;

  auto fine = semaCheck(R"(class Node { v: int; }
struct S { m: mutex Node; n: int; }
impl Equatable for S {
  view fn equals(other: view Self) -> bool { return self.n == other.n; }
}
impl Showable for S {
  view fn toString() -> Str {
    r = 0;
    lock self.m as x: view { r = x.v; }
    return Str(r);
  }
}
struct A { a: atomic Node; s: shared Node; }
fn same<T is Equatable>(a: view T, b: view T) -> bool { return a == b; }
fn show<T is Showable>(a: view T) -> Str { return Str(a); }
fn main() -> int {
  m: mutex Node = Node(1);
  s = S(m, 2);
  a = A(Node(1), Node(2));
  t: (atomic Node, shared Node) = (Node(1), Node(2));
  b = s == s and s != s and same(s, s) and a == a and same(a, a) and t == t;
  x = Str(s) + show(s) + Str(a) + show(a) + Str(t) + show(t);
  return 0;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// `shared` and `shared mutable` bind to the primary type: on an array of
// references they qualify its elements, and an array of values takes none.
TEST(QualifiedPart, SharedOnAnArrayIsItsElements) {
  auto r = semaCheck(R"(class Node { v: int; }
fn total(xs: view shared Node[]) -> int { return xs[0].v + xs[1].v; }
fn main() -> int {
  s: shared Node = Node(1);
  xs: shared Node[2] = [s, s];
  ys: shared Node[2][2] = [xs, [s, s]];
  copy = ys;
  return total(xs) + copy[1][0].v;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(class Node { v: int; }
fn main() -> int {
  ns: shared int[2] = [1, 2];
  s: shared Node = Node(1);
  xs: shared Node[2] = [s, s];
  xs[0].v = 2;
  t = (1, s);
  t.1.v = 3;
  return 0;
}
)");
  expectErrors(bad,
               {":3:3: error: 'shared' qualifies a reference; 'int[2]' is a "
                "value",
                ":6:3: error: element 'xs[0]' is immutable (a 'shared Node'; "
                "write 'shared mutable Node' to change it)",
                ":8:3: error: element 't.1' is immutable (a 'shared Node'"});
  EXPECT_EQ(bad.ErrorCount, 3u) << bad.Diagnostics;
}

// A qualifier written on `T` joins T's own (docs/design/concurrency.md,
// "Generics and Copyable"): `T` with T = `shared mutable Node` is written
// through it, `T?` with T = `shared Node` is `shared Node?`, and a join
// that is no qualifier is an error.
TEST(QualifiedPart, AWrittenQualifierJoinsTheArgument) {
  auto r = semaCheck(R"(class Node { v: int; }
struct Slot<T> { x: T; o: T?; }
fn main() -> int {
  s: shared mutable Node = Node(1);
  w = Slot<shared mutable Node>(s, None);
  w.x.v = 2;
  w.o = s;
  return w.x.v;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(class Node { v: int; }
struct Slot<T> { x: T; }
struct Twice<T> { x: shared T; }
fn main() -> int {
  s: shared Node = Node(1);
  w = Slot<shared Node>(s);
  m: shared mutable Node = Node(2);
  t = Twice<shared mutable Node>(m);
  return 0;
}
)");
  expectErrors(
      bad, {"error: 'shared' cannot qualify the type argument 'shared mutable "
            "Node': a type takes one qualifier, and 'shared' and 'shared "
            "mutable' are two"});
}

// A by-value `T` (or `T?`) parameter binds T to a `shared` argument's form,
// so a shared reference meets `T is Copyable`; a unique argument beside it
// joins that form; a borrow binds the plain type.
TEST(QualifiedPart, InferenceBindsASharedForm) {
  auto r = semaCheck(R"(class Node { v: int; }
fn twice<T is Copyable>(x: T) -> (T, T) { return (x, x); }
fn pick<T>(a: T, b: T) -> T { return a; }
fn maybe<T is Copyable>(x: T?) -> (T?, T?) { return (x, x); }
fn look<T>(x: view T) -> int { return 0; }
fn main() -> int {
  s: shared Node = Node(1);
  p = twice(s);
  q = pick(s, Node(2));
  o: shared Node? = s;
  m = maybe(o);
  n = look(s);
  e = twice<shared Node>(s);
  return p.1.v + q.v + n + e.0.v;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(class Node { v: int; }
fn twice<T is Copyable>(x: T) -> (T, T) { return (x, x); }
fn main() -> int {
  p = twice(Node(1));
  return 0;
}
)");
  expectErrors(bad, {":4:7: error: 'Node' does not implement trait "
                     "'Copyable', which 'twice' requires of 'T'"});
}

// A literal's elements take its slot's forms, or with none their own
// `shared` one; an array literal's elements agree on it.  A destructuring's
// targets are held as its elements are.
TEST(QualifiedPart, LiteralsAndDestructuringTakeTheElementsForms) {
  auto r = semaCheck(R"(class Node { v: int; }
fn main() -> int {
  s: shared Node = Node(1);
  t = (1, s);
  u = t;
  xs = [s, Node(2)];
  ys = xs;
  ks = [s; 3];
  ls = ks;
  a, b = t;
  c = b;
  w: weak Node? = s;
  a, w = t;
  return u.1.v + ys[1].v + ls[2].v + c.v;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(class Node { v: int; }
fn main() -> int {
  s: shared Node = Node(1);
  m: shared mutable Node = Node(2);
  xs = [s, m];
  t = (1, s);
  a, b: Node = t;
  return 0;
}
)");
  expectErrors(bad, {":5:12: error: array literal has elements of two forms: "
                     "'shared Node' and 'shared mutable Node'",
                     ":7:6: error: cannot store element 1 of the tuple (a "
                     "'shared Node') in variable 'b', a 'Node': a 'shared' "
                     "reference is stored only as 'shared'"});
}

// A function type's parts are part of it: a function value matches only
// the same qualifiers, and a call through one gives each argument its
// parameter's form and its result the function type's.
TEST(QualifiedPart, FunctionTypesCarryTheirPartsForms) {
  auto r = semaCheck(R"(class Node { v: int; }
fn make() -> shared mutable Node { return Node(1); }
fn read(n: shared Node) -> int { return n.v; }
fn main() -> int {
  f: () -> shared mutable Node = make;
  n = f();
  n.v = 2;
  g = n;
  h: (shared Node) -> int = read;
  s: shared Node = Node(3);
  return h(s) + g.v;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(class Node { v: int; }
fn read(n: shared Node) -> int { return n.v; }
fn take(n: Node) -> int { return n.v; }
fn main() -> int {
  f: (Node) -> int = read;
  g: (Node) -> int = take;
  s: shared Node = Node(1);
  return g(s);
}
)");
  expectErrors(bad,
               {":5:3: error: initializer of type '(shared Node) -> int' does "
                "not match declared type '(Node) -> int' for variable 'f'",
                ":8:12: error: cannot store a 'shared Node' in parameter 1 of "
                "'g', a unique reference: a 'shared' reference is stored only "
                "as 'shared'"});
}

// A template's `T` with T = `shared Node` is Copyable, and so Cloneable: its
// clone is the copy, the same object, though Node has no `clone`.  A
// reference declared `shared` is cloned by its class, into a new unique
// object, which Node cannot.
TEST(QualifiedPart, TheCloneOfASharedTypeArgumentIsItsCopy) {
  auto r = semaCheck(R"(class Node { v: int; }
fn dup<T is Cloneable>(x: view T) -> T { return x.clone(); }
fn main() -> int {
  s: shared mutable Node = Node(1);
  c = dup<shared mutable Node>(s);
  c.v = 2;
  return s.v;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(class Node { v: int; }
fn main() -> int {
  s: shared mutable Node = Node(1);
  c = s.clone();
  return 0;
}
)");
  expectErrors(bad, {":4:7: error: class 'Node' is not Cloneable"});
}

// A `shared` part never crosses to another task, as a `shared` field does
// not: not in a tuple, an array or a buffer.
TEST(QualifiedPart, ASharedPartDoesNotCross) {
  auto r = semaCheck(R"(import ::memory as mem;
class Node { v: int; }
class Pair { t: (int, shared Node); }
class Row { xs: shared Node[2]; }
class Store { b: mem::Buffer<shared Node>; }
async fn pair(p: Pair) -> int { return 0; }
async fn row(r: Row) -> int { return 0; }
async fn store(s: Store) -> int { return 0; }
fn main() -> int {
  s: shared Node = Node(1);
  a = pair(Pair((1, s)));
  b = row(Row([s, s]));
  c = store(Store(mem::Buffer<shared Node>()));
  return (await a) + (await b) + (await c);
}
)");
  expectErrors(r, {"field 't.1' is 'shared Node': a 'shared' reference is "
                   "aliased on its own thread",
                   // An array's elements, not the field itself.
                   "field 'xs' holds 'shared Node': a 'shared' reference",
                   "field 'b' holds 'shared Node': a 'shared' reference"});
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
}

// A `view T` or `inout T` whose T is a `shared` form reads as that form, so
// the template's code may keep a copy: it takes exactly that form (a
// `view` also a temporary), and inference binds an `inout` T to its
// argument's form, so `mem::replace` of a `shared mutable` place gives back a
// `shared mutable` reference, never the object as a unique one.
TEST(QualifiedPart, ABorrowOfATypeArgumentsFormTakesThatForm) {
  auto r = semaCheck(R"(import ::memory as mem;
class Node { id: int; }
fn grab<T>(a: T, x: inout T) -> T { return x; }
fn put<T>(slot: inout T, v: T) { slot = v; }
fn dup<T is Cloneable>(x: view T) -> T { return x.clone(); }
fn main() -> int {
  s: shared mutable Node = Node(1);
  u: Node = Node(2);
  a = grab(s, u);
  w: shared mutable Node = Node(3);
  ro: shared Node = Node(4);
  put(w, ro);
  f = dup<atomic Node>(u);
  m: shared mutable Node = Node(5);
  let back: Node = mem::replace(m, Node(6));
  return 0;
}
)");
  expectErrors(
      r,
      {":9:15: error: cannot pass 'u' (a 'Node') to parameter 'x' of "
       "'grab<shared mutable Node>', an 'inout shared mutable Node': a borrow "
       "of a "
       "type argument's form takes that form, which the callee may keep a "
       "copy of",
       ":12:3: error: cannot infer type parameter 'T' of 'put': deduced as "
       "both 'shared mutable Node' and 'shared Node'",
       ":13:24: error: cannot pass 'u' (a 'Node') to parameter 'x' of "
       "'dup<atomic Node>', a 'view atomic Node'",
       ":15:3: error: cannot store a 'shared mutable Node' in variable 'back', "
       "a unique reference: a 'shared mutable' reference is stored only as "
       "'shared mutable'"});
  auto fine = semaCheck(R"(import ::memory as mem;
class Node { id: int; }
fn dup<T is Cloneable>(x: view T) -> T { return x.clone(); }
fn main() -> int {
  m: shared mutable Node = Node(5);
  let back = mem::replace(m, Node(6));
  back.id = 7;
  a: shared mutable Node = Node(1);
  b: shared mutable Node = Node(2);
  mem::swap(a, b);
  c = dup<shared mutable Node>(Node(3));
  d = dup<shared mutable Node>(a);
  return back.id + c.id + d.id;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// A tuple of unique references converts into one of `shared` ones only as
// a temporary or by `move`: under a `view` the place would still own the
// object the `shared` copy names.  An element declared `shared` is never
// changed through an `inout`.
TEST(QualifiedPart, APlacesUniqueElementsStayUnique) {
  auto r = semaCheck(R"(class Node { id: int; }
fn dup(t: view (int, shared Node)) -> (int, shared Node) { return t.clone(); }
fn grow(n: inout Node) { n = Node(2); }
fn main() -> int {
  u = (1, Node(5));
  let d = dup(u);
  s: shared Node = Node(1);
  xs: shared Node[2] = [s, s];
  grow(xs[0]);
  return 0;
}
)");
  expectErrors(r, {":6:15: error: argument 1 of 'dup' has type '(int, Node)', "
                   "expected '(int, shared Node)'",
                   ":9:8: error: element 'xs[0]' is a 'shared Node', which "
                   "nothing changes, so it cannot be passed to 'inout' "
                   "parameter 'n'"});
  auto fine = semaCheck(R"(class Node { id: int; }
fn dup(t: view (int, shared Node)) -> (int, shared Node) { return t.clone(); }
fn main() -> int {
  u = (1, Node(5));
  let d = dup((2, Node(6)));
  let e: (int, shared Node) = move u;
  return d.1.id + e.1.id;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// Inference sees a part's form through a slice, a tuple and a function
// type, and an inferred result keeps its value's form.
TEST(QualifiedPart, InferenceSeesThePartsForms) {
  auto r = semaCheck(R"(class Node { id: int; }
fn head<T is Cloneable>(xs: view T[]) -> T { return xs[0].clone(); }
fn first<T is Copyable>(t: (T, int)) -> T { return t.0; }
fn call<T>(f: (T) -> int, x: T) -> int { return f(move x); }
fn read(n: shared Node) -> int { return n.id; }
fn same(n: shared Node) => n;
fn main() -> int {
  s: shared Node = Node(1);
  xs: shared Node[2] = [s, s];
  let h = head(xs);
  let x = first((s, 1));
  let f = fn(n: shared Node) => n;
  let k: shared Node = f(s);
  let j: shared Node = same(s);
  return h.id + x.id + call(read, Node(1)) + k.id + j.id;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// What a `view` of a type argument's form takes beyond that form: a fresh
// unique value only (a new object, a unique result, `move u`), never one
// whose form is another (a call's `shared` result, a field of a call's
// result, a branch of a conditional).  An `inout` result names storage of
// exactly its form, and an `inout` of an object's field writes the object.
TEST(QualifiedPart, OnlyAFreshValueTakesABorrowsForm) {
  auto r = semaCheck(R"(class Node { id: int; }
class H { n: Node; m: shared mutable Node; }
fn dup<T is Cloneable>(x: view T) -> T { return x.clone(); }
fn giveRO(r: shared Node) -> shared Node { return r; }
fn getH(h: shared mutable H) -> shared mutable H { return h; }
fn slot(xs: inout shared Node[2]) -> inout Node { return xs[0]; }
fn put<T>(s: inout T, v: T) { s = v; }
fn main() -> int {
  ro: shared Node = Node(1);
  a = dup<shared mutable Node>(giveRO(ro));
  h: shared mutable H = H(Node(2), Node(6));
  b = dup<shared mutable Node>(getH(h).n);
  u: Node = Node(3);
  c = dup<shared Node>(if ro.id > 0 then ro else u);
  let fixed: shared H = H(Node(4), Node(7));
  put(fixed.m, Node(5));
  return 0;
}
)");
  expectErrors(
      r, {":10:32: error: cannot pass 'giveRO(...)' (a 'shared Node') to "
          "parameter "
          "'x' of 'dup<shared mutable Node>', a 'view shared mutable Node'",
          ":12:32: error: cannot pass 'getH(...).n' (a 'Node')",
          ":14:50: error: cannot pass 'u' (a 'Node') to parameter 'x' of "
          "'dup<shared Node>'",
          ":6:58: error: element 'xs[0]' is a 'shared Node', which nothing "
          "changes, so it cannot be returned 'inout'",
          ":16:7: error: 'fixed' is immutable (a 'shared H'; write 'shared "
          "mutable H' to change it); its field 'm' cannot be passed to 'inout' "
          "parameter 's'"});
  auto fine = semaCheck(R"(class Node { id: int; }
fn dup<T is Cloneable>(x: view T) -> T { return x.clone(); }
fn make() -> Node { return Node(1); }
fn main() -> int {
  a = dup<shared mutable Node>(Node(1));
  b = dup<atomic Node>(make());
  u: Node = Node(2);
  c = dup<shared Node>(move u);
  return a.id + b.id + c.id;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// A form the template writes is its own: in a template's code, the clone
// of a `shared` variable of a concrete type, or of a `shared T`, is its
// class's, as in the program's code; only a type argument's form clones
// as its copy.  A trait's type argument keeps its form.
TEST(QualifiedPart, ATemplatesOwnFormsCloneByTheirClass) {
  auto r = semaCheck(R"(class Node { id: int; }
impl Cloneable for Node;
class Box1<T> {
  item: shared T;
  view fn fresh() -> T { return self.item.clone(); }
}
fn gen<T>(x: T, s: shared mutable Node) -> Node { return s.clone(); }
trait Src<T> { view fn count() -> int; }
class Bag<T> { item: T; }
impl Src<T> for Bag<T> { view fn count() -> int { return 1; } }
fn need<S is Src<U>, U>(s: view S) -> int { return 1; }
fn main() -> int {
  s: shared mutable Node = Node(1);
  b = Box1<Node>(Node(2));
  let f: Node = b.fresh();
  let g = gen(0, s);
  let bag = Bag<shared mutable Node>(s);
  return need<Bag<shared mutable Node>, shared mutable Node>(bag) + f.id + g.id;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(class Node { id: int; }
trait Src<T> { view fn count() -> int; }
class Bag<T> { item: T; }
impl Src<T> for Bag<T> { view fn count() -> int { return 1; } }
fn need<S is Src<U>, U>(s: view S) -> int { return 1; }
fn main() -> int {
  s: shared mutable Node = Node(1);
  let bag = Bag<shared mutable Node>(s);
  return need<Bag<shared mutable Node>, Node>(bag);
}
)");
  expectErrors(bad,
               {":9:10: error: 'Bag<shared mutable Node>' does not implement "
                "trait 'Src<Node>'"});
}

// A function type holds only the forms a caller sees, and a borrow carries
// none.  Values whose parts differ only in their forms
// compare; a constructor takes its forms from the slot's type; and a
// literal in a conditional's branch takes the slot's forms.
TEST(QualifiedPart, FormsTheTypeDoesNotTie) {
  auto r = semaCheck(R"(class Node { id: int; }
class H<T> { v: T; }
fn grow(n: Node) -> int { n.id += 1; return n.id; }
fn mk() -> Node { return Node(1); }
fn apply(f: (Node) -> int, n: Node) -> int { return f(move n); }
fn make(g: () -> Node) -> Node { return g(); }
fn pick(c: bool, s: shared mutable Node) -> (int, shared mutable Node) {
  return if c then (1, s) else (2, Node(0));
}
fn main() -> int {
  let n = apply(grow, Node(1));
  let m = make(mk);
  s: shared Node = Node(2);
  let a = (1, s);
  let same = a == (1, Node(2));
  let h: H<shared Node> = H(Node(3));
  return n + m.id + h.v.id + pick(True, Node(4)).1.id;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// Where a form must be the same: an override's result and by-value
// parameters, as a caller through the base sees them; a copy of what an
// `-> inout` result names (another owner); a conditional made a cell or
// frozen whole; a `parallel for` reading a payload of references.
TEST(QualifiedPart, FormsThatMustAgree) {
  auto r = semaCheck(R"(class Node { v: int; }
class Base { fn make() -> Node { return Node(1); } }
class Der extn Base {
  s: shared mutable Node;
  fn make() -> shared mutable Node { return self.s; }
}
class H { n: Node; fn slot() -> inout Node { return self.n; } }
enum E<T> { A(v: T), B }
fn main() -> int {
  h: H = H(Node(2));
  let c = h.slot();
  l: mutex Node = Node(3);
  let m: mutex Node = if c.v > 0 then l else Node(4);
  let e = E<shared mutable Node>::A(Node(5));
  total = 0;
  parallel for i in 0..4 {
    match e { a: A { total += a.v.v; } B { } }
  }
  return 0;
}
)");
  expectErrors(
      r,
      {":5:3: error: override of 'Base.make() -> Node' takes and gives the "
       "forms "
       "it does: its result is 'shared mutable Node', not 'Node'",
       ":11:3: error: cannot copy 'h.slot()' (a unique 'Node')",
       "has a branch of that form and a new value: make the new value 'mutex"
       "' first",
       ":17:11: error: 'e' (an 'E<shared mutable Node>') cannot be used in a "
       "'parallel for' body"});
}

// What the rules leave free: a type argument's form through destructuring,
// a function value's result and an inferred result; a `T` given a
// `shared mutable` argument; arrays of tuples, slices and literals whose parts
// join; a returned local, `move` and `None` as fresh values.
TEST(QualifiedPart, FormsTheRulesLeaveFree) {
  auto r = semaCheck(R"(class Node { v: int; }
fn bump<T>(x: T) -> T { return x; }
fn sum<T>(xs: view T[], n: T) -> int { return 0; }
fn pair(s: shared Node) -> (int, shared Node) {
  let u = (1, Node(2));
  return u;
}
async fn make() -> Node { return Node(9); }
fn keep<T is Cloneable>(x: view T) -> T { return x.clone(); }
fn main() -> int {
  s: shared mutable Node = Node(1);
  let b = bump(s);
  let n = sum([Node(1), Node(2)], b);
  let xs: (int, shared Node)[2] = [(1, Node(1)), (2, Node(2))];
  let r: shared Node = Node(3);
  let ys = [(1, r), (2, Node(4))];
  let o: (int, shared Node)? = if b.v > 0 then (1, Node(5)) else None;
  let t = make();
  made = await t;
  let k = keep<shared Node>(move made);
  return pair(r).0 + ys[1].0 + k.v + n;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A borrow of a type argument's form is held to it everywhere: an
// override's `view T` or `-> inout T` of a base's plain borrow, a local
// `v: view T`; and a `move` takes only what it owns, never a borrowed
// result or a conditional as a whole.
TEST(QualifiedPart, ABorrowsFormHoldsEverywhere) {
  auto r = semaCheck(R"(class Node { v: int; }
class Base {
  view fn alias(x: view Node) -> int { return 0; }
}
class Copier<T> extn Base {
  view fn alias(x: view T) -> int { return 1; }
}
fn poke<T is Cloneable>(n: view Node, w: T) -> T {
  v: view T = n;
  return v.clone();
}
class H { n: Node; fn slot() -> inout Node { return self.n; } }
fn main() -> int {
  let c = Copier<shared mutable Node>();
  s: shared mutable Node = Node(1);
  let p = poke(Node(2), s);
  h: H = H(Node(3));
  let m = move h.slot();
  u: Node = Node(4);
  w: Node = Node(5);
  let k = move (if s.v > 0 then u else w);
  return 0;
}
)");
  expectErrors(
      r,
      {":6:3: error: override of 'Base.alias(Node) -> int' takes and gives the "
       "forms it does: its parameter 'x' is 'shared mutable Node', not 'Node'",
       ":9:15: error: cannot pass 'n' (a 'Node') to local 'v', a 'view shared "
       "mutable Node': a borrow of a type argument's form takes that form",
       ":18:11: error: cannot move 'h.slot()': it is a borrow of storage its "
       "owner keeps",
       ":21:11: error: cannot move a conditional: write 'move' in each "
       "branch"});
}

// An array or a slice of results held in a form is spelled with the form
// inside the parentheses, on the value it qualifies (#519):
// `shared (Node ! Status)[]` was the form of the slice, which no source
// may write.  Every spelling a message shows is the type it names.
TEST(QualifiedPart, AnArrayOfResultsIsSpelledAsWritten) {
  auto r = semaCheck(R"(import ::error as err;
class Node { id: int; }
fn count(xs: view (shared Node ! err::Status)[]) -> int { return 0; }
fn grid(xs: view (shared mutable Node ! err::Status)[2][3]) -> int { return 0; }
fn main() -> int {
  a = [1, 2];
  return count(a) + count([3]) + grid(a);
}
)");
  expectErrors(
      r, {":7:16: error: argument 1 of 'count' has type 'int[2]', expected "
          "'(shared Node ! Status)[]' (a slice takes a fixed-size array of "
          "exactly its element type)",
          ":7:28: error: array literal element of type 'int' does not match "
          "the element type 'Node ! Status' of '(shared Node ! Status)[1]'",
          ":7:39: error: argument 1 of 'grid' has type 'int[2]', expected "
          "'(shared mutable Node ! Status)[2][3]'"});
  // As shown, it compiles.
  auto ok = semaCheck(R"(
class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "d"; }
fn count(xs: view (shared Node ! D)[]) -> int { return xs.len(); }
fn grid(xs: view (shared mutable Node ! D)[2][3]) -> int { return 0; }
fn main() -> int {
  s: shared Node = Node(1);
  r: shared Node ! D = s;
  return count([r, r]);
}
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
}

// A result's form is its value's, and inference takes it as it takes a
// plain argument's (#546): a `T ! E` given a `shared Node ! E` binds T to
// `shared Node`, through a function, a generic method, a struct's and a
// variant's field and a `T? ! E`.  The plain `Node` gave the shared object
// back as a unique one, which a `mutable` local then wrote.
TEST(QualifiedPart, AResultArgumentBindsItsValuesForm) {
  auto r = semaCheck(R"(
class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "d"; }
struct Bx<T> { r: T ! D; }
enum Ev<T> { Has(r: T ! D), Not }
class H { id: int; }
impl H { view fn pass<T>(x: T ! D) -> T ! D { return x; } }
fn pass<T>(x: T ! D) -> T ! D { return x; }
fn opt<T>(x: T? ! D) -> T? ! D { return x; }
fn main() -> int {
  s: shared Node = Node(1);
  x: shared Node ! D = s;
  o: shared Node? ! D = s;
  h = H(1);
  match pass(x) { n: Node { k: Node = move n; } ! e: D { } }
  match h.pass(x) { n: Node { k: Node = move n; } ! e: D { } }
  match opt(o) { n: Node? { k: Node? = move n; } ! e: D { } }
  let b: int = Bx(x);
  let v: int = Ev::Has(x);
  return 0;
}
)");
  expectErrors(
      r,
      {":16:29: error: cannot store a 'shared Node' in variable 'k'",
       "'k', a unique reference: a 'shared' reference is stored only as",
       ":17:31: error: cannot store a 'shared Node' in variable 'k'",
       ":18:29: error: cannot store a 'shared Node?' in variable 'k'",
       ":19:3: error: initializer of type 'Bx<shared Node>' does not match",
       ":20:3: error: initializer of type 'Ev<shared Node>' does not match"});
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  // A call that only reads the result compiles, and leaves it as it was.
  auto ok = semaCheck(R"(
class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "d"; }
fn pass<T>(x: T ! D) -> T ! D { return x; }
fn main() -> int {
  s: shared Node = Node(1);
  x: shared Node ! D = s;
  n = 0;
  match pass(x) { v: shared Node { n = v.id; } ! e: D { } }
  match x { v: view Node { n = n + v.id; } ! e: view D { } }
  return n + s.id;
}
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
}
