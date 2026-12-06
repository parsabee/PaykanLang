# Types

A long type is written once and named with **`type`**: `type Fd = int;` makes `Fd` another
name for `int`, and `type Pair<T> = (T, T);` names a family of tuple types. A `type` is
its definition: `Fd` and `int` are one type, a value of one is a value of the other, and
every message spells the definition. This chapter shows plain and generic types, bounds
and `is` lists, what a `type` can stand in for, and error sets, then gives the precise
rules.

## Naming a type

A `type` declaration is a top-level declaration. It names any type a variable can have: a
builtin, a class or a struct, a tuple, an optional, an array, a function type, a result,
or an instance of a generic template:

```pkn
import ::io;
import ::collections as cl;

type Fd = int;
type Point = (int, int);
type Callback = (int) -> int;
type Names = cl::List<Str>;

fn open(path: view Str) -> Fd => int(path.len());

fn apply(f: Callback, p: Point) -> Point => (f(p.0), f(p.1));

fn main() -> int {
  let fd: Fd = open("notes.txt");
  let n: int = fd;
  let p = apply(fn(x: int) => x * 2, (3, 4));
  names: Names = Names();
  names.push("ada");
  io::println(Str(n) + " " + Str(p.0) + " " + Str(p.1) + " " + names.at(0));
  return 0;
}
```

Output:

```
9 6 8 ada
```

`Fd` and `int` convert to each other with no cast, because they are the same type; a
`type` makes a name, not a new type. To make a type that does not mix with `int`, declare
a struct with one field ([Structs](11-structs.md)).

A `type` that names a class or a struct constructs it, and reaches its static methods and,
for an enum, its variants: `Names()` above makes a `cl::List<Str>`.

## Generic types

A `type` can have type parameters. Each use writes its type arguments, and the use is the
definition with the arguments put in for the parameters:

```pkn
import ::io;
import ::collections as cl;

type Pair<T> = (T, T);
type Index<K is Hashable> = cl::HashMap<K, int>;

fn swap<T is Copyable>(p: Pair<T>) -> Pair<T> => (p.1, p.0);

fn main() -> int {
  let p: Pair<int> = swap((1, 2));
  seen: Index<Str> = cl::HashMap<Str, int>();
  seen.put("a", p.0);
  io::println(Str(p.0) + " " + Str(p.1) + " " + Str(seen.len()));
  return 0;
}
```

Output:

```
2 1 1
```

A bound on a parameter, `K is Hashable`, is checked at each use: `Index<Point>` for a
struct `Point` that is not Hashable is an error. The declaration's own bounds are checked
too: `type Index<K> = cl::HashMap<K, int>;` without the bound is `'K' does not implement
trait 'Hashable', which 'cl::HashMap' requires of 'K'`, with the declaration to write.

An argument is put in as it is written, so `Opt<int?>` for `type Opt<X> = X?;` would be
`int??`, a nested optional: that is an error, as `int??` written is. In a template, a
`T` given an optional `T` stays that optional in `Opt<T>`, as it does in `T?`.

## An `is` list

A `type` can list traits after its definition. The list is a claim, checked like a class's
([Listing traits](06-traits.md#listing-traits-is)): it adds no implementation, and a claim
that is not true is an error:

```pkn
struct Point { x: int; y: int; }

type P = Point is Hashable;

fn main() -> int {
  return 0;
}
```

Error:

```
error: struct 'Point' is not 'Hashable' (claimed by type 'P')
```

## A `type` is its definition

Because a `type` is its definition, it stands in for its definition wherever a type's name
is written: in an annotation, a type argument, a call that constructs a class or a struct,
an `impl` block, a superclass:

```pkn
import ::io;

class Shape { sides: int; }
type Base = Shape;

class Square extn Base;

impl Base {
  view fn describe() -> Str => Str(self.sides) + " sides";
}

impl Square {
  fn __init__() { __super__(4); }
}

fn main() -> int {
  let s = Square();
  io::println(s.describe());
  return 0;
}
```

Output:

```
4 sides
```

`impl Base` adds methods to `Shape`, and `class Square extn Base` extends `Shape`. An
`impl` block or a superclass names a class or a struct, so a `type` whose definition is a
tuple or a generic `type` cannot be named there.

A definition carries no qualifier at its top. `type Q = shared Node;` is an error: write
`type Q = Node;`, and `shared Q` where the qualifier is wanted. A qualifier inside a part
belongs to that part's type, as it does wherever the type is written: `type Graph =
cl::List<shared Node>;`, `type Job = (Str, shared Node);` and `type Owners = shared
Node[4];` (an array of `shared Node`s) are fine. A generic `type` whose definition is its
parameter takes its argument whole, so `type Id<X> = X;` used as `Id<shared Node>` would
put `shared` at its top: that is the same error, at the use (write `shared Id<Node>`). So
is `Opt<shared Node>` for `type Opt<X> = X?;`, as the qualifier of a `T?` is the place's,
and `type W<X> = Id<shared X>;` is the error at its declaration. A qualifier that a
template's type argument gives passes on as it does through `T` itself: in `fn
keep<T>(x: T)` called with a `shared Node`, `Id<T>`, `Opt<T>` and `R<T>` for `type R<X> =
X ! err::Status;` are `shared` as `T`, `T?` and `T ! err::Status` are. A borrow is not a
type either: `type V = view Node;` is a syntax error.

## Error sets

A `type` whose members are joined with `|` names an error set: `type Lookup = Missing |
Denied;` names the errors a result `int ! Lookup` may hold ([Errors](20-errors.md#error-sets)).
A set may name another set, or a `type` that names one, and is flattened into it:

```pkn
import ::io;

class Missing is Raisable { key: int; }
impl Missing { view fn message() -> Str => "missing " + Str(self.key); }
class Busy is Raisable { n: int; }
impl Busy { view fn message() -> Str => "busy"; }

type Lookup = Missing;
type All = Lookup | Busy;

fn find(k: int) -> int ! All {
  if k == 0 { raise Missing(k); }
  if k == 1 { raise Busy(k); }
  return 10 * k;
}

fn main() -> int {
  for k in 0..3 {
    match find(k) {
      v: int { io::println(Str(v)); }
      ! e: Missing { io::println(e.message()); }
      ! e: Busy { io::println(e.message()); }
    }
  }
  return 0;
}
```

Output:

```
missing 0
busy
20
```

A `type` joined with `|` holds errors for now: each member is an error type, written
without a qualifier, and the set has no type parameters yet.

## Types in modules

A module's `type` declarations are exported as its other declarations are, and an importer
writes them through the module's qualifier, `m::Fd` or `m::Pair<int>`. A name that starts
with `_` is private to its module, and a public `type` cannot name a private type: `type
Pub = (_Secret, int);` is an error.

---

## Quick Summary

| Form | Meaning |
|------|---------|
| `type Fd = int;` | `Fd` is another name for `int` |
| `type Pair<T> = (T, T);` | `Pair<int>` is `(int, int)` |
| `type Index<K is Hashable> = cl::HashMap<K, int>;` | a bound, checked at each use |
| `type P = Point is Hashable;` | a checked claim |
| `type Lookup = Missing \| Denied;` | an error set |
| `Names()`, `impl Base { }`, `class C extn Base;` | a `type` stands in for the class or struct it names |

---

## Declaration

```
typeDecl ::= "type" IDENT typeParams? "=" typeAnnotation ( "|" typeAnnotation )* traitList? ";"
```

`type` is a word only at the start of a top-level declaration, followed by a name: a local
variable, a field or a function can be called `type`. The name shares the namespace of
classes, structs, enums, traits and functions, and a builtin type's name cannot be
declared. The definition is any type annotation except a borrow (`view`, `inout`). Two
members or more, joined with `|`, are an error set; a function type is a member in
parentheses, `((int) -> int) | A`.

## Rules

- **A `type` is its definition.** A use of its name is the definition, wherever a type's
  name is written, so the two are one type: they convert to each other, compare with `==`,
  and match with the same arms. The checks' messages spell the definition, never the
  `type`'s name (a syntax error quotes the source as written).
- **No recursion.** A definition cannot name its own `type`, directly or through another:
  `type A = B?; type B = (A, int);` is `'A' names itself through 'B': a 'type' is its
  definition; recursion goes through a struct or a class`. A struct or a class can hold
  itself through a `type` as it can through its own name, and a struct cannot contain
  itself through one.
- **No qualifier at the top.** `shared`, `mutable`, `atomic` and `mutex` cannot be written
  on a whole definition, nor come there from a use's argument (`Id<shared Node>` for `type
  Id<X> = X;`). Inside a part they belong to the part's type and are allowed:
  `cl::List<shared Node>`, `(Str, shared Node)`, `shared Node[4]`, a function type's
  `(shared Node) -> int` and its parameter modes (`view`, `inout`).
- **Type parameters.** Each parameter of a generic `type` is used in its definition, and
  each use writes as many type arguments as the `type` has parameters. A bound is checked
  at each use, and at the declaration a parameter passed to a template is held to that
  template's bounds.
- **An `is` list is a claim.** Each trait is checked against the definition once what
  every type implements is known; for a generic `type`, at each use.
- **Privacy.** A `type` named with a leading `_` is private to its module. A public `type`
  names no private type.
- **An error set.** A `type` joined with `|` names an error set, whose members are error
  types, each without a qualifier; it takes no type parameters yet. Its other rules are
  [an error set's](20-errors.md#error-sets).

## Semantic Checks

| Error | Trigger |
|-------|---------|
| `'int' is a builtin type and cannot be redeclared` | `type int = Str;` |
| `'Fd' is already declared as a type` | a `type` and a class, struct, enum, trait or function of the same name |
| `'A' names itself through 'B': a 'type' is its definition; recursion goes through a struct or a class` | `type A = B?; type B = (A, int);`; `type S = S;` is `'S' names itself: ...` |
| `type 'Q' carries no qualifier: write 'type Q = Node;', and 'shared Q' where the qualifier is wanted` | `type Q = shared Node;`, and `type W<X> = Id<shared X>;` for `type Id<X> = X;`; a qualified argument that a generic `type` puts at its top, `Id<shared Node>`: `type 'Id<shared Node>' carries no qualifier: write 'shared Id<Node>' where the qualifier is wanted` |
| `type 'R2' carries no qualifier: write 'type R2 = Node ! Status;', and the result with 'shared' on its value where the qualifier is wanted ('shared Node ! Status')` | `type R2 = shared Node ! err::Status;`: a result takes a qualifier on its value only; `R<shared Node>` for `type R<X> = X ! err::Status;` is `type 'R<shared Node>' carries no qualifier: write 'shared Node ! Status' where the qualifier is wanted` |
| `a 'type' names a type, not a borrow: write 'type V = Node;', and 'view V' where it is borrowed` | `type V = view Node;` (a syntax error) |
| `type 'V' names 'void', which no value has: a 'type' names a type a variable can have` | `type V = void;`, and `G<void>` for `type G<R> = R;` (`type 'G<void>' names 'void', ...`); `Handler<void>` for `type Handler<R> = (int) -> R;` is a function type, and fine |
| `type parameter 'T' of type 'U' is not used in its definition 'int': a 'type' is its definition, so the parameter would mean nothing` | `type U<T> = int;` |
| `'K' does not implement trait 'Hashable', which 'Keyed' requires of 'K': declare it 'type Bad<K is Hashable> = Keyed<K>;'` | a parameter passed to a template whose bound it does not have |
| `parameter 'x' names generic type 'Pair' without type arguments (write 'Pair<...>')` | `x: Pair` |
| `type 'Pair' takes 1 type argument, got 2` | `Pair<int, Str>` |
| `parameter 'x' names type 'Fd', which is not generic and takes no type arguments (write 'Fd')` | `x: Fd<int>` |
| `'P' does not implement trait 'Hashable', which 'Keyed' requires of 'K'` | `Keyed<P>` for a bound `K is Hashable` |
| `struct 'Point' is not 'Hashable' (claimed by type 'P')` | an `is` list that is not true |
| `type 'P' is '(int, int)', which is not made by a call: a class or a struct is constructed by its name` | `P(1, 2)` for `type P = (int, int);` |
| `a call names generic type 'Box2' without type arguments (write 'Box2<...>')` | `Box2(1)` for a generic `type` |
| `'impl' for type 'P', which is '(int, int)': an 'impl' block is a class's or a struct's` | `impl P { ... }` for a `type` that names neither; for one that names an instance, `type L = cl::List<int>;`: `'impl' for type 'L', which is 'cl::List<int>': an 'impl' block names a class or a struct, not an instance of a generic one` |
| `'impl' for generic type 'G': an 'impl' block names a class or a struct ('(T, T)' is what 'G' stands for)` | `impl G { ... }` for a generic `type` |
| `'G::Red' names generic type 'G': a path through a generic 'type' is not supported yet; name what it stands for ('Opt<T>')` | `G<int>::Red` for `type G<T> = Opt<T>;` |
| `superclass 'B2' of class 'D' is type 'B2', which is '(Base, int)', not a class` | `class D extn B2;` for a `type` that names no class; for one that names an instance, `type BI = Base<int>;`: `superclass 'BI' of class 'D' is type 'BI', which is 'Base<int>': a superclass cannot be generic` |
| `type 'Pub' is public but names the private type '_S'; make the type private or the named type public` | `type Pub = (_S, int);` |
| `a 'type' joined with '\|' holds errors for now: 'Plain' in error set 'N' does not implement trait 'Raisable': ...` | `type N = Missing \| Plain;` for a `Plain` that is not an error |
| `error set 'G' has type parameters: a 'type' joined with '\|' cannot be generic yet; name each member's type` | `type G<T> = Missing \| T;` |
| `'shared Missing' in error set 'Q' carries a qualifier: a member is an error type, without one (write 'Missing')` | `type Q = shared Missing \| Busy;` |
| `a function type joined with '\|' is written in parentheses: '((int) -> int) \| A'` | `type X = (int) -> int \| A;` (a syntax error) |

---

## Not supported yet

- **A generic `type` as a path's owner**: `Pair<int>::make()` and `G<int>::Red` are not
  written; name the class, struct or enum.
- **An array as a generic `type`'s argument**: `G<int[3]>` and `G<Ints>` for `type Ints =
  int[];` are refused, as a generic struct's are; write the array in the definition
  (`type G3<X> = X[3];`) or in place of the use.
- **A `type` joined with `|` of other types than errors**, and **a generic error set**: both
  are errors for now.
- **Another module's traits in a generic `type`'s claim**: an importer checks the built-in
  traits a module's generic `type` lists (`type G<T> = cl::List<T> is Copyable;`), and
  not the module's own traits, as a template's bounds cannot name them yet.
