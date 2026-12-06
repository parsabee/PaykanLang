// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: `type` declarations (docs/language/21-types.md).  A `type` is
// its definition: a use of its name is the definition wherever a type's name
// is written (an annotation, a type argument, a constructor or static call,
// an enum's path, an `impl` block, a superclass), and messages spell the
// definition.  A generic `type` is its definition with each use's arguments
// put in, its bounds checked at the declaration and at each use.  A
// definition carries no qualifier at its top, names no `type` that names it
// back and uses each of its parameters; an `is` list is a checked claim.  A
// `type` joined with `|` is an error set, whose members are error types.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <string>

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
type Q = shared Node;
type U<T> = int;
type int = Str;
type Fd = int;
fn Fd() -> int => 1;
fn main() -> int { return 0; }
)");
  expectAll(r, {"'A' names itself through 'B': a 'type' is its definition; "
                "recursion goes through a struct or a class",
                "'S' names itself: a 'type' is its definition",
                "type 'Q' carries no qualifier: write 'type Q = Node;', and "
                "'shared Q' where the qualifier is wanted",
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
  // A result takes a qualifier on its value only: written, it is the
  // top-level error, with the result written out as the advice.
  auto r = semaCheck(R"(import ::error as err;
class Node { v: int; }
type R<X> = X ! err::Status;
type R2 = shared Node ! err::Status;
type W<X> = R<shared X>;
fn g(n: shared Node) -> R<shared Node> { return n; }
fn main() -> int { return 0; }
)");
  expectAll(r, {"type 'R2' carries no qualifier: write 'type R2 = Node ! "
                "Status;', and the result with 'shared' on its value where "
                "the qualifier is wanted ('shared Node ! Status')",
                "type 'W' carries no qualifier: write 'type W<X> = R<X>;', "
                "and the result with 'shared' on its value where the "
                "qualifier is wanted",
                "type 'R<shared Node>' carries no qualifier: write 'shared "
                "Node ! Status' where the qualifier is wanted"});
  expectErrors(r, 3);
  expectOk(semaCheck(R"(import ::error as err;
class Node { v: int; }
type R<X> = X ! err::Status;
type R2 = Node ! err::Status;
type W<X> = R<X>;
fn g(n: shared Node) -> shared Node ! err::Status { return n; }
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

// A qualifier at a definition's top, written there or put there by a use's
// argument, is the `type`'s own: an error, at the declaration or the use.
TEST(TypeDecl, QualifierAtTheTop) {
  auto r = semaCheck(R"(class Node { v: int; }
type Id<T> = T;
type Id2<T> = Id<T>;
type M = mutable (int, int);
type A = atomic int;
type G<T> = shared T;
type Opt<X> = X?;
type W<X> = Id<shared X>;
type W2 = Opt<shared Node>;
fn main() -> int {
  let o: Opt<shared Node> = Node(2);
  let n: Id<shared Node> = Node(1);
  let j: Id<mutable Node> = Node(3);
  let w: Id<atomic int> = 3;
  let x: Id2<shared Node> = Node(1);
  let y: (Id<shared Node>, int) = (Node(1), 2);
  return 0;
}
)");
  expectAll(r, {"'mutable' applies to objects; '(int, int)' is a value",
                "type 'A' carries no qualifier: write 'type A = int;', and "
                "'atomic A' where the qualifier is wanted",
                "type 'G' carries no qualifier: write 'type G<T> = T;', and "
                "'shared G<...>' where the qualifier is wanted",
                "type 'Id<shared Node>' carries no qualifier: write 'shared "
                "Id<Node>' where the qualifier is wanted",
                "type 'Id<mutable Node>' carries no qualifier: write 'mutable "
                "Id<Node>' where the qualifier is wanted",
                "type 'Id<atomic int>' carries no qualifier: write 'atomic "
                "Id<int>' where the qualifier is wanted",
                "type 'Id2<shared Node>' carries no qualifier: write 'shared "
                "Id2<Node>' where the qualifier is wanted",
                "type 'Opt<shared Node>' carries no qualifier: write 'shared "
                "Opt<Node>' where the qualifier is wanted",
                "type 'W' carries no qualifier: write 'type W<X> = Id<X>;', "
                "and 'shared W<...>' where the qualifier is wanted",
                "type 'W2' carries no qualifier: write 'type W2 = Opt<Node>;', "
                "and 'shared W2' where the qualifier is wanted"});
  expectErrors(r, 11);
  // The advice, applied.
  expectOk(semaCheck(R"(class Node { v: int; }
type Id<T> = T;
type Id2<T> = Id<T>;
type M = (int, int);
type Opt<X> = X?;
type W<X> = Id<X>;
type W2 = Opt<Node>;
fn main() -> int {
  let o: shared Opt<Node> = Node(2);
  let o2 = o;
  let v: shared W<Node> = Node(5);
  let v2 = v;
  let v3: shared W2 = Node(6);
  let v4 = v3;
  let n: shared Id<Node> = Node(1);
  let m = n;
  let j: mutable Id<Node> = Node(3);
  j.v = 4;
  let w: atomic Id<int> = 3;
  let x: shared Id2<Node> = Node(1);
  let y: (shared Id<Node>, int) = (Node(1), 2);
  let t: M = (1, 2);
  return m.v + j.v + x.v + y.0.v + t.0;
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

// A public `type` names no private type; another module's `type` is named
// through its qualifier, and a private one is not reachable.
TEST(TypeDecl, Modules) {
  auto r = semaCheck(R"(struct _S { x: int; }
type Pub = (_S, int);
type _Ok = (_S, int);
fn main() -> int { return 0; }
)");
  expectAll(r, {"type 'Pub' is public but names the private type '_S'; make "
                "the type private or the named type public"});
  expectErrors(r, 1);
  const char *lib = R"(struct Point { x: int; y: int; }
type Fd = int;
type Pt = Point;
type _Hidden = (int, int);
type Pair<T> = (T, T);
fn first(p: Pair<int>) -> Fd => p.0;
)";
  expectOk(semaCheckBeside({{"m.pkn", lib}}, R"(import m;
fn main() -> int {
  let a: m::Fd = 3;
  let p: m::Pt = m::Pt(1, 2);
  let q: m::Pair<int> = (a, p.y);
  return m::first(q);
}
)"));
  r = semaCheckBeside({{"m.pkn", lib}}, R"(import m;
fn main() -> int { let h: m::_Hidden = (1, 2); return h.0; }
)");
  expectAll(r, {"'m::_Hidden' is private to module 'm'"});
  expectErrors(r, 1);
}

// Another module's `type`s: an instance of a template it names is
// constructed through it and its static functions called, its generic one's
// claims are checked at each use (a built-in trait's), and a `type` named like
// one of this file's import qualifiers leaves the qualifier's paths alone.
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
type m = Str;
fn main() -> int {
  let p = m::PI(3);
  let k = m::KI(4);
  let q = m::PI::make(5);
  let j = m::KI::mk(6);
  names = m::Names();
  names.push("a");
  let s: m = "x";
  return p.v + k.v + q.v + j.v + m::f() - 20 + int(s.len()) - 1;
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
