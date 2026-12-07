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

### A form at the top

A definition may carry a **form** at its top, how the object is held: `shared T`, `atomic
shared T`, `mutex T` and `atomic T`, on an optional's or a result's value too (`type OS =
shared Node?;`, `type RS = shared Node ! err::Status;`). It never carries the **writes**
(`mutable T`, `shared mutable T`) or a borrow there. Each form either takes the writes away
(`shared`, `atomic shared`) or keeps them explicit where they happen (a `lock` block's
`inout`, an atomic cell's operations), so a signature such as `fn f(c: Cfg)` never hides a
write.

```pkn
import ::io;

class Node {
  id: int;
}

type SN = shared Node;
type Guarded = mutex Node;
type Hits = atomic int;

fn bump(g: Guarded, hits: Hits) {
  lock g as n: inout { n.id += 1; }
  hits += 1;
}

fn main() -> int {
  let s: SN = Node(1);
  let t = s;                        // another reference to the same Node
  let w: mutable SN = Node(2);      // shared mutable Node
  w.id = 5;
  let u = SN(4);                    // a shared Node, as 'let u: SN = Node(4);'
  let g = Guarded(3);               // a mutex holding a new Node
  hits: Hits = 0;
  bump(g, hits);
  lock g as n: view {
    io::println(Str(s.id + t.id + w.id + u.id) + " " + Str(n.id) + " " + Str(hits));
  }
  return 0;
}
```

Output:

```
11 4 1
```

An alias with a form is its definition written out, in every place: a variable, a
parameter, a field, a result and the parts of a type, under the send check and the `lock`,
frozen and atomic rules ([Concurrency](19-concurrency.md#qualifiers-in-a-type)). A form
that is an error where it is written out is the same error through the alias, reported at
the declaration: `type SP = shared Point;` for a struct `Point`, or `type MI = mutex int;`.
At a use, `mutable` adds the writes where the combination written out takes them:
`mutable SN` is `shared mutable Node`. Any other qualifier on an alias with a form is a
second one (`shared SN`, `atomic SN`), and `mutable` on an `atomic`, `mutex` or `atomic
shared` alias is the error that combination gets written out. A `view` takes every form of
the object, so `view SN` is `view Node`, and so is `view AS` for `type AS = atomic shared
Node;` (a frozen object is read through a `view Node`); an `inout` takes none, so `inout SN`
is an error (write `inout Node`, which takes a `shared mutable Node`). `view` of a `mutex`
alias is an error as well: a mutex's contents are lent from a `lock` block. `view C` for
`type C = atomic int;` is `view atomic int`, as written out.

A call through an alias with a form constructs the class and holds the object as a place of
the alias's type does: `SN(1)` is the `Node(1)` that `let t: SN = Node(1);` holds, a
`shared Node`, wherever it is written (`let t = SN(1);` infers `shared Node`), `AS(1)` a
frozen object and `Guarded(1)` a mutex holding a new `Node`, each made at the call and
checked as that place checks it (the send check of what a frozen object or a mutex holds).
So `SN(1)` given to a `shared mutable Node` is the error a `shared Node` is. A cell is no
object a call makes: `C(5)` is an error (write `c: C = 5;`). A path, an `impl` block and a
superclass name the class, not the alias: `Node::make()`, `impl Node`, `extn Node`.

Two places differ from the definition written out on purpose. `view SN` and `view AS` are
`view Node`, where `view shared Node` and `view atomic shared Node` written are errors. And
an array of an `atomic` alias, `C[3]` for `type C = atomic int;`, is refused: written out,
`atomic int[3]` is one cell holding an array, not three cells.

A qualifier inside a part belongs to that part's type, as it does wherever the type is
written: `type Graph = cl::List<shared mutable Node>;`, `type Job = (Str, shared mutable
Node);` and `type Owners = shared Node[4];` (an array of `shared Node`s) are fine, and a
qualifier a part does not take is its error (`(Str, mutable Node)`: an element takes no
`mutable`). A generic `type`
whose definition is its parameter takes its argument whole: `Id<shared Node>` for `type
Id<X> = X;` is a `shared Node`, and `type W<X> = Id<shared X>;` has `shared` at its top.
`Id<mutable Node>` would put the writes there: write `mutable Id<Node>` (and `mutable
Id<shared Node>` for `Id<shared mutable Node>`); `type W<X> = Id<mutable X>;` is the error at
its declaration. A qualifier that a template's type argument gives passes on as it does
through `T` itself: in `fn keep<T>(x: T)` called with a `shared mutable Node`, `Id<T>`,
`Opt<T>` for `type Opt<X> = X?;` and `R<T>` for `type R<X> = X ! err::Status;` are what `T`,
`T?` and `T ! err::Status` are. A borrow is not a type either: `type V = view Node;` is a
syntax error.

A qualifier a use writes on an argument, or an alias with a form given as one, is checked
where the definition puts it, as written out. On the definition's own form it is a second
qualifier: `S<SN>` and `S<shared Node>` for `type S<X> = shared X;` would be `shared shared
Node` (write `S<Node>`), and `S<C>` would put `shared` on a cell. In a function type's
`inout` it is a borrow of a form (`F<SN>` for `type F<X> = (inout X) -> int;`; a `view`
takes `shared` and `atomic shared`, not the writes or a mutex), as an element it is the element's `mutable` (`T<mutable
Node>` for `type T<X> = (X, int);`), and an `atomic` alias in `X?` is `atomic int?`. One a
template's type argument gives passes on, as above, through a chain of aliases too.

A value written where the definition writes `mutable X` is the error that type written out
gets: `MF<int>` for `type MF<X> = (mutable X) -> int;` is `(mutable int) -> int`, and
`'mutable' applies to objects; 'int' is a value`. A template's argument keeps the template
rule, where `mutable T` of a value `T` is `T`: `MF<T>` with T = `int` is `(int) -> int`, as
`MF<Id<T>>` is, and `MF<T?>` is `(int?) -> int`. A compound the template writes is what it
is written out: `MF<(T, int)>` is `(mutable (T, int)) -> int`, an error at each instance. A
`mutable X` that is an error for every argument a use writes is refused once, at the
declaration: `type M<X> = (mutable X, int);` (an element takes no `mutable`, and a value
takes none at all; write `type M<X> = (X, int);`). The alias is refused for a template's use
too, though `(mutable T, int)` written in a template is `(T, int)` for a value `T`.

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
with `_` is private to its module, and a public `type` cannot stand for a private type:
`type Pub = (_Secret, int);` for a struct `_Secret` is an error, and so is `type G<T> =
(_Secret, T);`. A private `type` it names is what that one stands for, so with `type _Fd =
int;` and `type _P<T> = (T, int);`, `type Pub = _Fd;`, `type G<T> = (_Fd, T);` and `type
H<T> = _P<T>;` are fine: an importer's `m::H<Str>` is `(Str, int)`.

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
classes, structs, enums, traits and functions, a builtin type's name cannot be declared,
and neither can one of the file's import qualifiers ([Aliased
Import](15-modules.md#aliased-import)). The definition is any type annotation except a borrow (`view`, `inout`). Two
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
- **A form at the top, never the writes.** `shared`, `atomic shared`, `mutex` and `atomic`
  may be written on a whole definition, or come there from a use's argument (`Id<shared
  Node>` for `type Id<X> = X;`), and mean what they mean written out. `mutable` and
  `shared mutable` may not: the writes are written where the alias is used (`mutable SN`).
  Inside a part every qualifier belongs to the part's type and is allowed:
  `cl::List<shared mutable Node>`, `(Str, shared mutable Node)`, `shared Node[4]`, a
  function type's `(shared Node) -> int` and its parameter modes (`view`, `inout`), where
  the part takes it written out.
- **Type parameters.** Each parameter of a generic `type` is used in its definition, and
  each use writes as many type arguments as the `type` has parameters. A bound is checked
  at each use, and at the declaration a parameter passed to a template is held to that
  template's bounds.
- **An `is` list is a claim.** Each trait is checked against the definition once what
  every type implements is known; for a generic `type`, at each use, and what the list
  names (a trait, once, with its arguments) at the declaration. A module's generic
  `type` used in another module is checked there by the module's own traits: with `type
  Id<T> = T is Named;` in `m`, `m::Id<m::Dog>` is fine for a `Dog` that implements
  `Named` (and for a class here that extends it), and `m::Id<int>` is `type 'int' is not
  'm::Named' (claimed by type 'Id')`.
- **Privacy.** A `type` named with a leading `_` is private to its module. A public `type`
  stands for no private type, checked on what it stands for: a private `type` it names
  is that `type`'s definition, and a generic one's parameter is what a use gives.
- **An error set.** A `type` joined with `|` names an error set, whose members are error
  types, each without a qualifier; it takes no type parameters yet. Its other rules are
  [an error set's](20-errors.md#error-sets).

## Semantic Checks

| Error | Trigger |
|-------|---------|
| `'int' is a builtin type and cannot be redeclared` | `type int = Str;` |
| `'Fd' is already declared as a type` | a `type` and a class, struct, enum, trait or function of the same name |
| `type 'io' is named like the import qualifier 'io' (module '::io'): rename the type, or import the module 'as' another name` | `import ::io; type io = int;`, in either order; a class, a struct, an enum, a trait or an error set the same |
| `'A' names itself through 'B': a 'type' is its definition; recursion goes through a struct or a class` | `type A = B?; type B = (A, int);`; `type S = S;` is `'S' names itself: ...` |
| `type 'Q' carries no writes at its top: write 'type Q = Node;', and 'mutable Q' where the writes are wanted` | `type Q = mutable Node;`; `type Q = shared mutable Node;` is `... write 'type Q = shared Node;' ...`, and `type W<X> = Id<mutable X>;` for `type Id<X> = X;` the same at its declaration; an argument that puts the writes at a generic `type`'s top, `Id<mutable Node>`: `type 'Id<mutable Node>' carries no writes at its top: write 'mutable Id<Node>' where the writes are wanted` |
| `type 'R2' carries no writes at its top: write 'type R2 = shared Node ! Status;', and the result with 'mutable' on its value where the writes are wanted ('shared mutable Node ! Status')` | `type R2 = shared mutable Node ! err::Status;`; `type O = mutable Node?;` is the message above |
| `a type takes one qualifier: 'shared SN' puts 'shared' on 'shared Node'` | a second qualifier on an alias with a form, `shared SN` for `type SN = shared Node;` (also `atomic SN`, `mutex SN`, `atomic C` for `type C = atomic int;`); `weak SN?` is `a type takes one qualifier: 'weak SN?' puts 'weak' on 'shared Node?' (a 'weak' reference names a 'shared' object itself); write 'weak Node?'` |
| `a type takes one qualifier: 'S<SN>' puts 'shared' on 'shared Node'; write 'S<Node>'` | a written argument with a form, or an `atomic` alias, under a generic `type`'s own form: `S<SN>` or `S<shared Node>` for `type S<X> = shared X;`, also through a chain (`W<SN>` for `type W<X> = S<Id<X>>;`) and in a part (`(shared X, int)`); `S<C>` gives no advice |
| `type 'F<SN>' lends its argument 'shared Node' by 'inout': a borrow carries no qualifier; a 'view' takes every form of the object (read-only through it) and an 'inout' a 'mutable' or 'shared mutable' one; write 'F<Node>'` | a written argument with a qualifier in a function type's `inout`, `type F<X> = (inout X) -> int;`; in a `view`, an argument with the writes (`by 'view'`) |
| `type 'T<mutable Node>' makes its argument 'mutable Node' an element: an element takes no 'mutable': ...; write 'T<Node>'` | `T<mutable Node>` for `type T<X> = (X, int);` or `X[2]` |
| `'mutable' applies to objects; 'int' is a value: its storage is rewritten by assignment, which 'let' fixes` | a value written where a generic `type` writes `mutable X`, `MF<int>` for `type MF<X> = (mutable X) -> int;`, as `(mutable int) -> int` written out is; a template's `MF<T>` with T = `int` is `(int) -> int` |
| `type 'M' writes 'mutable X' as an element, an error for every argument a use writes: an element takes no 'mutable' (it is written as its variable is), and a value takes none at all; write 'type M<X> = (X, int);'` | `type M<X> = (mutable X, int);`, or `mutable X?` as an element |
| `type 'O<C>' makes its argument 'atomic int' optional: 'atomic' holds a number, a 'bool', a 'char' or a fixed array of them, not 'int?'` | an `atomic` argument in `X?`, `type O<X> = X?;` |
| `'mutable M' would be 'mutex mutable Node': 'mutex mutable' is spelled 'mutex': a mutex is mutable already` | `mutable M` for `type M = mutex Node;`; on an `atomic shared` alias, `'mutable AS' would be 'atomic shared mutable Node': ...` (the frozen message), on an `atomic` one, `'mutable C' would be 'mutable atomic int': an 'atomic' cell takes no 'mutable': ...` |
| `parameter 'a' is 'inout shared Node', a form its type gives: a borrow carries no qualifier; a 'view' takes every form of the object (read-only through it) and an 'inout' a 'mutable' or 'shared mutable' one; write 'inout Node'` | `a: inout SN`; `inout AS` likewise; `view M` for a `mutex` alias ends `a mutex's contents are reached in a 'lock' block: write it without 'view' to take the mutex, or lend the 'lock' block's binding`; `view mutable SN` is `'view shared mutable Node', 'mutable' on the form its type gives: ...` |
| `'C' is 'atomic int', a cell, which no call makes: give its value to a place of type 'C' ('c: C = 5;')` | `C(5)` for `type C = atomic int;` (`SN(1)` for `type SN = shared Node;` constructs a `Node` held as a `shared Node`) |
| `'SN::make' names type 'SN', which is 'shared Node': a path names the enum, the class or the struct ('Node::make')` | a path through an alias with a form |
| `'impl' for type 'SN', which is 'shared Node': an 'impl' block names the class or the struct ('impl Node')` | `impl SN { ... }` |
| `superclass 'SN' of class 'D' is type 'SN', which is 'shared Node': a superclass names the class ('extn Node')` | `class D extn SN;` |
| `variable 'a' has type 'C[3]', an array of cells ('atomic int'), which is not supported yet: one cell holds an array written out ('atomic int[3]')` | an array of an `atomic` alias, `C[3]` for `type C = atomic int;` (written out, `atomic int[3]` is one cell holding an array) |
| `a 'type' names a type, not a borrow: write 'type V = Node;', and 'view V' where it is borrowed` | `type V = view Node;` (a syntax error) |
| `type 'V' names 'void', which no value has: a 'type' names a type a variable can have` | `type V = void;`, and `G<void>` for `type G<R> = R;` (`type 'G<void>' names 'void', ...`); `Handler<void>` for `type Handler<R> = (int) -> R;` is a function type, and fine |
| `type parameter 'T' of type 'U' is not used in its definition 'int': a 'type' is its definition, so the parameter would mean nothing` | `type U<T> = int;` |
| `'K' does not implement trait 'Hashable', which 'Keyed' requires of 'K': declare it 'type Bad<K is Hashable> = Keyed<K>;'` | a parameter passed to a template whose bound it does not have |
| `parameter 'x' names generic type 'Pair' without type arguments (write 'Pair<...>')` | `x: Pair` |
| `type 'Pair' takes 1 type argument, got 2` | `Pair<int, Str>` |
| `parameter 'x' names type 'Fd', which is not generic and takes no type arguments (write 'Fd')` | `x: Fd<int>` |
| `'P' does not implement trait 'Hashable', which 'Keyed' requires of 'K'` | `Keyed<P>` for a bound `K is Hashable` |
| `struct 'Point' is not 'Hashable' (claimed by type 'P')` | an `is` list that is not true; another module's trait is spelled through its qualifier, `type 'int' is not 'm::Named' (claimed by type 'Id')` |
| `type 'P' is '(int, int)', which is not made by a call: a class or a struct is constructed by its name` | `P(1, 2)` for `type P = (int, int);` |
| `a call names generic type 'Box2' without type arguments (write 'Box2<...>')` | `Box2(1)` for a generic `type` |
| `'impl' for type 'P', which is '(int, int)': an 'impl' block is a class's or a struct's` | `impl P { ... }` for a `type` that names neither; for one that names an instance, `type L = cl::List<int>;`: `'impl' for type 'L', which is 'cl::List<int>': an 'impl' block names a class or a struct, not an instance of a generic one` |
| `'impl' for generic type 'G': an 'impl' block names a class or a struct ('(T, T)' is what 'G' stands for)` | `impl G { ... }` for a generic `type` |
| `'G::Red' names generic type 'G': a path through a generic 'type' is not supported yet; name what it stands for ('Opt<T>')` | `G<int>::Red` for `type G<T> = Opt<T>;` |
| `superclass 'B2' of class 'D' is type 'B2', which is '(Base, int)', not a class` | `class D extn B2;` for a `type` that names no class; for one that names an instance, `type BI = Base<int>;`: `superclass 'BI' of class 'D' is type 'BI', which is 'Base<int>': a superclass cannot be generic` |
| `type 'Pub' is public but names the private type '_S'; make the type private or the named type public` | `type Pub = (_S, int);` for a struct `_S`, and `type G<T> = (_S, T);`; not `type Pub = _Fd;` or `type G<T> = (_Fd, T);` for `type _Fd = int;` |
| `a 'type' joined with '\|' holds errors for now: 'Plain' in error set 'N' does not implement trait 'Raisable': ...` | `type N = Missing \| Plain;` for a `Plain` that is not an error |
| `error set 'G' has type parameters: a 'type' joined with '\|' cannot be generic yet; name each member's type` | `type G<T> = Missing \| T;` |
| `'shared Missing' in error set 'Q' carries a qualifier: a member is an error type, without one (write 'Missing')` | `type Q = shared Missing \| Busy;`; through an alias with a form, `type SB = shared Busy;`: `'SB' in error set 'Q' is 'shared Busy', which carries a qualifier: ...` |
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
- **An array of an `atomic` alias**: `C[3]` for `type C = atomic int;` is refused; one
  cell holds an array written out (`atomic int[3]`).
