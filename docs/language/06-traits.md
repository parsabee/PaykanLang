# Traits

A trait names the methods a type must have. A class, a struct or an enum lists the traits it
implements in its header, `class Dog is Named`, an `impl Trait for Type` block adds one after
the declaration, and a type parameter's bounds (`<T is Showable>`) say which traits its type
argument must implement. This chapter shows how to declare and use a trait, then gives
the rules, including the built-in traits `Showable`, `Equatable`, `Hashable`, `ValueType`,
`Copyable`, `Cloneable` and `Sendable`.

## Declaring and using a trait

A trait lists method signatures, each ending with `;`. A class names the traits it implements
after `is` in its header and has their methods, in its body or in its `impl` blocks. An
`impl ... for` block declares a trait too, after the declaration, and holds its methods. A
generic function whose type parameter is bounded by the trait can then call those methods on
any type that implements it:

```pkn
import ::io;

trait Named { view fn name() -> Str; }

class Dog is Named {
  view fn name() -> Str { return "Rex"; }
}

class Planet {
  title: Str;
}

impl Named for Planet {
  view fn name() -> Str { return "planet " + self.title; }
}

fn greet<T is Named>(x: view T) -> Str { return "hello, " + x.name(); }

fn main() -> int {
  io::println(greet(Dog()));
  io::println(greet(Planet("Mars")));
  io::println(Planet("Venus").name());
  return 0;
}
```

Output:

```
hello, Rex
hello, planet Mars
planet Venus
```

`Dog` lists `Named` and has the `name` method in its body. `Planet` declares the trait with an
`impl Named for` block, whose `name` becomes an ordinary method of `Planet`: that is the way
to add a trait to a type after its declaration, or to keep a trait's methods together. A type
that does not implement the trait is rejected where the generic function is called, and a
trait cannot be used as a type:

```pkn
trait Named { view fn name() -> Str; }

fn greet<T is Named>(x: view T) -> Str { return "hello, " + x.name(); }

fn main() -> int {
  let s = greet("world");
  let n: Named = "x";
  return 0;
}
```

Error:

```
'Str' does not implement trait 'Named', which 'greet' requires of 'T'
variable 'n' names trait 'Named', which is not a type (use a type parameter bounded by it: '<T is Named>')
```

You use a built-in trait every time you print: `io::println` is declared
`io::println<T is Showable>`, and every class, every number and every string implements `Showable`.
[Generics](13-generics.md) has more on how bounded generic code is checked.

---

## Quick Summary

- `trait Name { view fn f() -> T; ... }` lists method signatures, each ending with `;`.
  A trait can be generic (`trait Into<T>`), and `Self` in its signatures is the type
  that implements it. A trait with no methods is written `trait Tag;` (see [Marker
  traits](#marker-traits)).
- `class A is Name & Other { ... }` declares that class `A` implements the traits it
  lists, after its name, type parameters and superclass (`class B extn A is Name;`, a
  class without a body, too). A struct's header takes a list (`struct S is Name { ... }`)
  and so does an enum's. Each entry means what `impl Name for A;` means: every method the
  trait requires is found in the body, an `impl` block or a superclass (see [Listing
  traits: `is`](#listing-traits-is)). A built-in trait the type has by its structure
  (`struct P is Copyable`) may be listed too, as a claim the compiler checks.
- `impl Name for A { ... }` declares that `A` implements `Name` after the declaration. The
  block's methods join `A` like the methods of any `impl` block (see
  [`impl` Blocks](05-classes.md#impl-blocks)), and a method that `A` already has meets a
  requirement too. A block that adds no methods is written `impl Name for A;`, and an
  empty body, `{}`, is an error. A trait declared both ways is declared once.
- A class implements every trait its superclasses implement. Every class implements the
  built-in trait `Showable` (`view fn toString() -> Str`; named `Show` through 0.3, which is
  now an error: `'Show' is now 'Showable'`) through `Obj`, and so do `int`,
  `float`, `bool`, `char` and every sized numeric type (`n.toString()` is `Str(n)`), tuples (`(1, "a").toString()`
  is `(1, a)`), structs (`Point(x: 1, y: 2)`), enums (the variant's name, `North`, and a
  variant's fields after it, `Rect(w: 2, h: 3)`) and the optional of a `Showable` type
  (`"None"` or the value's text). A tuple, struct or enum implements it only when every
  element, field and variant field does: a function value does not, so `struct S { f: (int)
  -> int; }` is not `Showable` (`'S' does not implement trait 'Showable', which 'io::println'
  requires of 'T': its field 'f' has type '(int) -> int', which does not implement it`, and
  `s.toString()` is an error), nor is `(1, f)` or an enum with such a variant. The
  standard library's print functions (`io::println<T is Showable>`) take any `Showable` value, and
  `Str(x)` gives the text `x.toString()` gives for every `Showable` value `x` (see
  [To a string](04-strings-and-conversions.md#to-a-string): `Str(s)` of a `Str` is a new
  string with `s`'s text, and takes no `view` of one). A struct or an enum writes its own
  text in an `impl Showable for` block (see [Equatable](#equatable)).
- The built-in trait `Equatable` (`view fn equals(other: view Self) -> bool`) is `==` and
  `!=`. Numbers, `bool`, `char`, `Str`, enums and every class (through `Obj`) implement it,
  and a struct, tuple, tagged union, optional, fixed-size array or result does when its
  parts do. A function value does not. A struct or an enum writes its own `equals` in an
  `impl Equatable for` block, and a type parameter's values compare under `T is Equatable`
  (see [Equatable](#equatable)).
- The built-in trait `Hashable` (`view fn hash() -> int`) is implemented by `int`, `bool`,
  `char` and `Str`, every sized integer type, and by a class or a struct that lists it or has
  an `impl Hashable for` block. The standard library's hash tables take `Hashable` keys (see
  [Hashable](#hashable)).
- The built-in trait `ValueType` has no methods. It is implemented by the types held in
  place rather than on the heap: `int`, `float`, `bool`, `char`, every sized numeric type,
  every enum, every tuple, every struct and every function type (see
  [ValueType](#valuetype)).
- The built-in trait `Copyable` has no methods and is never implemented: a type is
  Copyable by what it holds. A number, `bool`, `char`, a `shared` reference (`shared T` or
  `shared mutable T`) and an `atomic` or `mutex` handle of an object are, and so are a
  struct, a tuple, a fixed-size array, an optional and an enum of such parts, and a
  function value (its copies share its closure); a unique reference, a `Str`, a container,
  an `atomic` cell and a task are not. `T is Copyable`
  bounds a template (see [Copyable](#copyable)).
- The built-in trait `Cloneable` (`view fn clone() -> Self`) is the explicit copy of a
  value. Every Copyable type implements it, and so do `Str`, an `atomic` cell (a new cell
  holding what it holds now), a struct, a tuple, a
  fixed-size array and an optional of Cloneable parts, and a class that lists it
  (`class Note is Cloneable`) or has an `impl Cloneable for` block, which may leave the
  method to the compiler (see [Cloneable](#cloneable)).
- The built-in trait `Sendable` has no methods and is never implemented: a type is Sendable
  when its ownership can move to another thread, which is what the send check of a task's
  argument finds. A number, `bool`, `char`, a `Str`, a unique object, a struct, a tuple, an
  array, an optional and an enum whose parts are, and an `atomic` or
  `mutex` handle are; a `shared` or `weak` reference, a function value and an `Obj` are not,
  nor is what holds one. `T is Sendable` bounds a template that sends its value (see
  [Sendable](#sendable)).
- The built-in trait `Raisable` (`view fn message() -> Str`) is the trait of errors: a class
  or a struct that lists it (`struct ParseError is Raisable`) can be raised and named in a result's error
  set, `-> int ! ParseError` (see [Raisable](#raisable) and [Errors](20-errors.md)).
- `struct S is Name` and `impl Name for S { ... }` declare that struct `S` implements `Name`
  too, with the same rules (see [Structs](11-structs.md)).
- `!` opts a type out of a built-in trait its structure gives it: `struct Fd is Cloneable &
  !Copyable`, or `impl !Sendable for Window;`. `Copyable`, `Cloneable`, `Equatable`,
  `Showable` and `Sendable` can be opted out of (see [Opting out: `!`](#opting-out-)).
- `fn f<T is Showable & Into<int>>(...)` and `class Box<T is Named>` bound their type
  parameters. Each instantiation checks its type arguments against the bounds.
- A trait is not a type: `x: Named` is an error.

---

## Declaring and Implementing

```pkn
trait Named { view fn name() -> Str; }
trait Into<T> { view fn into() -> T; }
trait Same { view fn same(other: view Self) -> bool; }

class A is Named {
  n: int;
  view fn name() -> Str { return "A" + Str(self.n); }   // meets Named's requirement
}

impl A {
  fn __init__(n: int) { self.n = n; }
}

impl Into<int> for A { view fn into() -> int { return self.n; } }
impl Same for A {
  view fn same(other: view Self) -> bool { return self.n == other.n; }
}
```

A requirement is met by the method of the same name. Its signature must be the trait's,
with `Self` and the trait's type parameters replaced. That covers the parameter and
result types and their forms, the `view` / `inout` modes, and whether it is a `view fn`.
A call through a bound hands and holds each part as the requirement declares it, so a
method meets `fn take(x: shared Node)` only with a `shared Node` parameter, as an
[override](19-concurrency.md#qualifiers-in-a-type) takes its base's forms (`'fn take(Node)
-> void' of class 'K' does not match 'fn take(shared Node) -> void' of trait 'T'`). An `impl ... for`
block holds only the methods its trait requires, and no `static fn`. No requirement has
type parameters of its own, so a [generic method](13-generics.md#generic-methods) meets
none, and none goes in an `impl ... for` block.

A requirement that names `Self` or a type parameter of its trait means, for each block,
what it says with that block's type and trait arguments, as a generic function's signature
does for each instance. With `class Other<W is Copyable>`, `trait Conv<Q> { view fn cv(o:
view Other<Q>) -> int; }` is met by `impl Conv<int> for C { view fn cv(o: view Other<int>)
-> int { ... } }`, and `impl Conv<Node> for C` is an error at that block (`'Node' does not
implement trait 'Copyable', which 'Other' requires of 'W'`), with a note at the part of the
requirement it is in (`in parameter 'o' of method 'cv' of trait 'Conv<Node>'`); so are
`-> cl::HashSet<Self>` for a type that is not Hashable and `o: atomic Q` for a
`Conv<(int, bool)>` (`'atomic' qualifies a reference; '(int, bool)' is a value`).
What no block can make right is the trait's error, once, where the requirement is written:
an unknown type, a template given the wrong number of type arguments, or a form that is
wrong whatever the parameter is (`o: atomic (Q, int)`: `'atomic' qualifies a reference;
'(Q, int)' is a value: box it ('mem::Box<(Q, int)>') to share what it holds`). `Self` is a
class or a struct, so `o: atomic (Self, int)` is one, and so is a qualifier written on a
borrow (`f: (view shared Q) -> int`), whatever the argument is. So is an error set that names a parameter, names a member
twice or holds two related ones (`-> Q ! Base | Sub`, or `Base | W<Q>` with `class W<T>
extn Base`). Members that only a block's arguments make one (`-> int ! V<int> | V<Q>` for
`impl Two<int> for C`) are that block's error, and so is a member whose own bound they break
or that they make not Raisable (`-> int ! A | V<Q>` of a `class V<T is Copyable>` for `impl
Two<Node> for C`).

`Self` also names the enclosing type in its own methods, those of its body and of its `impl`
blocks, and in its `static fn`s: a class, a struct or an enum, and an instance of a generic
one (`Box<int>` in `impl Box<T>`). It is fixed by where the code is written, not by the
object a method runs on: in a subclass's `static fn` it is the subclass. `Self(...)`
constructs that type and `Self::name` names its `static fn` or variant, as the type's own
name would:

```pkn
import ::io;

class Point {
  x: int;
  y: int;
}

impl Point {
  static fn origin() -> Self { return Self(0, 0); }
  static fn on(x: int) -> Self { return Self::moved(Self::origin(), x); }
  static fn moved(p: view Self, by: int) -> Self { return Self(p.x + by, p.y); }
  view fn twin() -> Self { return Self(self.x, self.y); }
}

enum Light { Off, Dim(level: int) }

impl Light {
  static fn at(level: int) -> Self {
    if level > 0 {
      return Self::Dim(level);
    }
    return Self::Off;
  }
}

fn main() -> int {
  io::println(Point::on(3).twin().x);
  match Light::at(2) {
    d: Dim { io::println(d.level); }
    _ { }
  }
  return 0;
}
```

Output:

```
3
2
```

A free function has no type of its own, and `Self` is an unknown type there.

A generic class implements a trait with `impl Named for Box<T> { … }`: each
instantiation (`Box<int>`) implements it, checked when it is instantiated (see
[Generics](13-generics.md)).

## Marker traits

A trait with no methods, a marker, is written with `;` in place of its body, `trait Tag;`,
and so is an `impl ... for` block that adds no methods, `impl Tag for Bird;` (the type has
every method its trait requires already, or the trait requires none). A generic trait's
type parameters and a bounded block's bounds are written as usual: `trait Keyed<K>;`, `impl
Cloneable for Box<T is Cloneable>;`, `impl !Copyable for Handle;`. This is the only way to
write them, as it is for [a class without a body](05-classes.md#a-class-without-a-body):

```pkn
import ::io;

trait Tag;
trait Named { view fn name() -> Str; }

class Animal {
  legs: int;
  view fn name() -> Str { return "an animal"; }
}

class Bird extn Animal;

impl Named for Animal;   // Animal's own 'name' meets it
impl Tag for Bird;

fn tagged<T is Tag & Named>(x: view T) -> Str { return "tagged: " + x.name(); }

fn main() -> int {
  io::println(tagged(Bird(2)));
  return 0;
}
```

Output:

```
tagged: an animal
```

An empty body, `{}` or one that holds only comments, is an error at its `{`, and the
message gives the form to write, the header as written. An `impl` block of the type's own
that adds nothing, `impl Animal {}` or `impl Animal;`, is an error too:

```pkn
trait Tag {}

class Animal {
  legs: int;
}

class Bird extn Animal is Tag {
  // nothing yet
}

impl Tag for Animal {}
impl Animal {}

fn main() -> int {
  return 0;
}
```

Error:

```
trait 'Tag' has no methods: write 'trait Tag;' without a body
class 'Bird' has no fields or methods: write 'class Bird extn Animal is Tag;' without a body
'impl Tag for Animal' adds no methods: write 'impl Tag for Animal;' without a body
'impl Animal' adds nothing: remove it
```

## Listing traits: `is`

A class's header may end with `is` and the traits the class implements, after its name,
its type parameters and its superclass: `class Box<T> extn Base is Named & Into<int>
{ ... }`, the traits joined by `&` as a type parameter's bounds are. A struct's header
takes a list in the same place (`struct Status is Raisable { ... }`), and so does an
enum's (`enum Suit is Copyable { ... }`). `is` is a word of a declaration's header and of
a type parameter's bounds only (see [Bounds](#bounds)), and an ordinary name everywhere
else (`fn is()`, `let is = 1`).

```pkn
import ::io;

trait Named { view fn name() -> Str; }

class Animal is Named {
  legs: int;
  view fn name() -> Str { return "an animal"; }
}

class Bird extn Animal is Named;       // a claim: Animal is Named already

struct Point is Copyable & Showable {
  x: int;
  y: int;
}

enum Suit is Copyable { Hearts, Spades }

fn greet<T is Named>(x: view T) -> Str { return "hello, " + x.name(); }
fn twice<T is Copyable>(v: T) -> (T, T) { return (v, v); }

fn main() -> int {
  io::println(greet(Bird(2)));
  io::println(twice(Point(1, 2)).1);
  io::println(twice(Suit::Spades).0);
  return 0;
}
```

Output:

```
hello, an animal
Point(x: 1, y: 2)
Spades
```

- Each entry of a class's or a struct's list means exactly what `impl Named for A;` written
  after the declaration means. Every method the trait requires is found where it
  is, in the body, an `impl A` block, an `impl Named for A { ... }` block or a superclass,
  and checked as the block's would be once all of them are known: its signature, its modes
  and whether it is a `view fn`, with `Self` and the trait's type arguments put in. A
  generic type's list is checked per instance, as `impl Named for Box<T>;` is.
- A missing method is reported at its entry, with the method to write and where:
  `'Bird' is 'Named' but has no method 'name': add 'view fn name() -> Str' in an 'impl
  Bird' block`.
- A list may name a trait the type has without a declaration, as a claim: `Copyable`,
  `Sendable`, `ValueType` and `Deinitializable`, which a type has by what it is, a trait
  built in for it (`Showable` or `Equatable` of a struct or an enum), and one it inherits from a
  superclass (`Bird` above). A claim adds nothing. It compiles when it is true, and
  otherwise the error says why, as a bound's does: `struct 'Person' is not 'Copyable': its
  field 'name' has type 'Str', which is not Copyable`. A class is never Copyable, being a
  unique reference. Only the list takes a claim: `impl Copyable for X;` and `impl
  Showable for S;` keep their errors.
- `Cloneable` keeps its rule: listed by a class without a `clone`, it has the compiler write
  one, as `impl Cloneable for A;` does ([Cloneable](#cloneable)).
- A trait may be declared both ways, in the list and by an `impl ... for` block that holds
  its methods, and is then declared once. A bounded block (`impl Cloneable for Box<T is
  Cloneable>;`) declares it for some instances only, so listing its trait as well is an
  error at the entry: `class 'Box' lists 'Cloneable' and also has a bounded block for it:
  drop one`. Named twice in one list, a trait is an error too.
- A list names traits, with their type arguments (`is Into<int>`, `is Into<T>` in a generic
  type): a class, a struct, an enum, a builtin type or an unknown name is an error at its
  entry. A trait of another module is refused, as in an `impl ... for` block
  ([Not Supported Yet](#not-supported-yet)).
- An enum's list is checked on its own: a built-in trait is a claim, a trait without methods
  is implemented, and a trait with methods is met by the methods of the enum's `impl` block
  ([Enums](07-enums.md#declaration)).

```pkn
trait Named { view fn name() -> Str; }

class Animal {
  legs: int;
}

class Bird extn Animal is Named;

struct Person is Copyable {
  name: Str;
}

class Node is Copyable {
  id: int;
}

class Cat is Named & Showable & Named {
  view fn name() -> Str { return "Tom"; }
}

class Tag is Animal & Nope {
  s: Str;
}

fn main() -> int {
  return 0;
}
```

Error:

```
'Bird' is 'Named' but has no method 'name': add 'view fn name() -> Str' in an 'impl Bird' block
struct 'Person' is not 'Copyable': its field 'name' has type 'Str', which is not Copyable
class 'Node' is not 'Copyable': a unique reference is not Copyable
class 'Cat' lists 'Named' twice: a trait is named once in an 'is' list
'Animal' is not a trait
unknown trait 'Nope'
```

## Opting out: `!`

A type has some built-in traits by its structure, without saying so: a struct of numbers is
`Copyable`, `Cloneable`, `Equatable`, `Showable` and `Sendable`. A type that must not have
one of them opts out with `!` before the trait, in its `is` list (`struct Fd is Cloneable &
!Copyable`) or in a block without a body (`impl !Sendable for Window;`):

```pkn
import ::io;

// A file descriptor: cloned on purpose, never copied by accident.
struct Fd is Cloneable & !Copyable {
  raw: int;
}

// A key that is never printed, nor compared by '=='.
struct Secret is !Showable & !Equatable {
  bytes: int;
}

// A window belongs to the thread that opened it.
struct Window {
  id: int;
}

impl !Sendable for Window;

fn close(f: Fd) -> int { return f.raw; }

fn main() -> int {
  let f = Fd(3);
  let g = f.clone();
  io::println(Str(close(move f)) + " " + Str(g.raw));
  let s = Secret(42);
  io::println(Str(s.bytes > 0));
  return 0;
}
```

Output:

```
3 3
True
```

- `!Copyable`: a value of the type is move-only, as a `Str` is. A read moves it, and a copy
  is an error (`cannot copy 'f': 'Fd' opts out of 'Copyable'; write 'move f' to transfer
  it, or 'f.clone()' to copy it`).
- `!Cloneable`: the type has no `clone`, and is not Copyable either, since every Copyable
  type is Cloneable.
- `!Equatable`: no `==`, `!=` or `equals`. `!Showable`: no text, so no `Str(x)` and no
  printing.
- `!Sendable`: the type stays on the thread that made it ([Sendable](#sendable)).
- What holds such a type is affected the same way: a struct with a `!Copyable` field is
  move-only, a tuple with a `!Showable` element has no text, and a type argument that opts
  out fails a bound that asks for the trait (`'Fd' does not implement trait 'Copyable',
  which 'twice' requires of 'T': 'Fd' opts out of 'Copyable'`).
- A generic type's opt-out holds for every instance, and an opt-out crosses modules with its
  type, from the source and from a [module file](15-modules.md#prebuilt-modules).
- A class has `equals` and `toString` through `Obj`, so it cannot opt out of `Equatable` or
  `Showable`. An object is never Copyable, so `!Copyable` changes nothing for a class. A
  class's `!Cloneable` and `!Sendable` hold for its subclasses too, and a class whose
  superclass is Cloneable cannot opt out of it, since an object of the class may be held as
  one of its superclass.
- Only those five traits are opted out of. A type has `Hashable`, `Raisable` and a module's
  own trait only by saying so, `ValueType` follows from its kind, and `Deinitializable`
  from its `__deinit__`.
- A type that implements a trait and opts out of it is an error, and so are `Copyable` with
  `!Cloneable` and `Hashable` with `!Equatable`. A bound asks for traits, so `<T is
  !Copyable>` is an error too.

```pkn
import ::io;

struct Fd is !Copyable {
  raw: int;
}

struct Secret is !Showable & !Equatable {
  bytes: int;
}

struct Window {
  id: int;
}

impl !Sendable for Window;
impl !Hashable for Window;

class Node is !Equatable {
  id: int;
}

async fn show(w: Window) -> int { return w.id; }

fn main() -> int {
  let f = Fd(3);
  let g = f;
  let s = Secret(42);
  io::println(s);
  let same = s == s;
  let n = await show(Window(1));
  return 0;
}
```

Error:

```
struct 'Window' cannot opt out of 'Hashable': a type implements it only by saying so, so there is nothing to opt out of
class 'Node' cannot opt out of 'Equatable': every class implements it through 'Obj'
cannot copy 'f': 'Fd' opts out of 'Copyable'; write 'move f' to transfer it, or 'f.clone()' to copy it
'Secret' does not implement trait 'Showable', which 'io::println' requires of 'T': 'Secret' opts out of 'Showable'
operator '==' is not defined for type 'Secret': 'Secret' opts out of 'Equatable'
cannot send 'Window(...)' (a 'Window'): it is 'Window', which its module keeps on the thread that made it ('!Sendable')
```

## Bounds

A type parameter's bounds follow `is` after its name and name the traits its type argument
must implement. Several traits are joined by `&`, as in an `is` list, and a comma always
separates type parameters: `<T is Named & Showable, U>`.

```pkn
fn greet<T is Named>(x: view T) -> Str { return "hi " + x.name(); }
fn show<T is Showable>(x: view T) -> Str { return x.toString(); }   // show(42), show(a), show("s")
fn tag<T is Named & Showable, U>(x: view T, u: view U) -> Str { return x.name() + x.toString(); }

class Holder<T is Named> {
  v: T;
}

impl Holder<T> {
  fn __init__(v: T) { self.v = v; }
}

greet(A(1));          // A implements Named
Holder<A>(A(2));
greet("s");           // error: 'Str' does not implement trait 'Named', which 'greet' requires of 'T'
```

Bounds are checked where a template is instantiated. The body is still checked once per
instantiation (see [Generics](13-generics.md)), so it may call what the bound requires. A
bound may name another type parameter: `<T, C is Into<T>>`. Such a bound is what each
instantiation's arguments make it: `<A, B is Into<Other<A>>>`, with a `class Other<W is
Copyable>`, takes an `int` for `A`, and is an error where it is instantiated with a `Str`.
One that no argument makes right (`<A, B is Into<A[]>>`, `<A, B is Into<(A, Other<Str>)>>`)
is an error where it is written.

## Equatable

`Equatable` is the built-in trait of `==`, `!=` and `equals`:

```pkn
trait Equatable { view fn equals(other: view Self) -> bool; }
```

`a == b` is `a.equals(b)`, and `a != b` is its negation. Every number (a `float` by IEEE
754, so NaN is not equal to itself), `bool`, `char`, `Str` and enum implements it, and so
does every class, through `Obj`'s `equals(other: Obj)`. A struct, a tuple, a tagged union,
an optional, a fixed-size array and a result implement it when their parts do, and compare
part by part. A slice (`view int[]`) does not implement it. A function value does not
either: `f == g` is an error, and so is `==`
of a struct that holds one (`operator '==' is not defined for type 'H': its field 'f' has
type '(int) -> int', which is not Equatable; write its 'equals' in an 'impl Equatable for
H' block`).

A class overrides `equals` in its body or in a block, `impl C { ... }` or `impl Equatable
for C { ... }`: each is the method of its vtable. A struct or an enum writes its own
`equals` in an `impl Equatable for` block, and its own text, `toString`, in an `impl
Showable for` block. Its own method replaces the part-by-part one everywhere: for `==`,
`print` and `Str(x)`, and where the value is a part of another (a field, a tuple's element,
a variant's field, an optional's value or an array's element). Written in any other block,
the method is an error (`'equals' of struct 'P' is its '==': write it in an 'impl
Equatable for P' block`); listing the trait (`struct P is Equatable`) lets the type's other
blocks hold it.

```pkn
import ::io;

// A version compares and shows by its major and minor numbers alone.
struct Version { major: int; minor: int; build: int; }

impl Equatable for Version {
  view fn equals(other: view Version) -> bool {
    return self.major == other.major and self.minor == other.minor;
  }
}

impl Showable for Version {
  view fn toString() -> Str { return Str(self.major) + "." + Str(self.minor); }
}

fn main() -> int {
  let a = Version(1, 2, 100);
  let b = Version(1, 2, 200);
  io::println(Str(a == b) + " " + Str((a, 1) == (b, 1)) + " " + Str(a));
  return 0;
}
```

Output:

```
True True 1.2
```

A type parameter's values compare only under a bound that says they can: `T is
Equatable`, or `T is Hashable`, which implies it. Without one, `a == b` is an error (`'T'
is not 'Equatable': declare 'T is Equatable' to compare its values with '=='`), and a method
of a generic type compares in a bounded block, `impl Box<T is Equatable> { ... }`.

## Hashable

`Hashable` is a built-in trait, like `Showable`:

```pkn
trait Hashable { view fn hash() -> int; }
```

`int`, `bool`, `char`, `Str` and the sized integer types (`i8` … `unsigned`) implement it.
Their `hash()` is the same for equal values,
in every run and on every backend, and its bits are well mixed: a `bool` hashes as `0` or
`1` does, and a `char` as its code does. A `float` does not implement it, and neither does
an enum, a tuple or an optional. A class or a struct implements it with an `impl Hashable
for` block. A `Hashable` type is `Equatable` (a struct that holds a function value and
writes no `equals` cannot implement it), and values that are `==` must have the same hash:
a class that overrides `equals`, or a struct that writes its own, hashes the same fields
that `equals` compares, and any other struct (whose `==` is field by field) hashes its
fields:

```pkn
import ::io;

class Point {
  x: int;
  y: int;
  view fn equals(other: Obj) -> bool {
    match other {
      p: view Point { return p.x == self.x and p.y == self.y; }
      _ { return False; }
    }
  }
}

impl Hashable for Point {
  view fn hash() -> int { return (self.x * 31 + self.y).hash(); }
}

fn sameHash<T is Hashable>(a: view T, b: view T) -> bool { return a.hash() == b.hash(); }

fn main() -> int {
  io::println(Str(sameHash(Point(1, 2), Point(1, 2))) + " " + Str(sameHash("ab", "ab")) +
          " " + Str(sameHash(7, 8)));
  return 0;
}
```

Output:

```
True True False
```

The standard library's `HashMap<K, V>` and `HashSet<K>` require `K is Hashable` (see
[Collections](../stdlib/collections.md)). Declaring a trait named `Hashable` is an
error, as for `Showable`.

A conformance crosses modules with its type. A struct or a class of module `keys` with an
`impl Hashable for` block is `Hashable` in every module that imports `keys`, and wherever
the type is reached through another module (a function of `mid` that returns a
`keys::Key`), whether `keys` is compiled from its source or loaded from a `.pkm` file
([Prebuilt modules](15-modules.md#prebuilt-modules)):

```pkn
// file: keys.pkn
struct Key { a: int; b: int; }

impl Hashable for Key {
  view fn hash() -> int { return (self.a * 31 + self.b).hash(); }
}
```

```pkn
import ::io;

import ::collections;
import keys;

fn main() -> int {
  counts = collections::HashMap<keys::Key, int>();
  counts.put(keys::Key(1, 2), 5);
  counts.put(keys::Key(1, 2), 6);
  io::println(Str(counts.len()) + " " + Str(counts.get(keys::Key(1, 2))));
  return 0;
}
```

Output:

```
1 6
```

The `impl` block stays in the type's module: an importer can neither write `impl Hashable
for keys::Key` nor repeat it for a subclass of an imported `Hashable` class, which is
`Hashable` through its superclass. A generic type's `impl Hashable for Box<T>` block goes
with its template, so every instantiation is `Hashable`, also one an importer makes
([Generics](13-generics.md#modules)).

## ValueType

`ValueType` is a built-in trait with no methods. It is implemented by the types whose
values are held in place rather than on the heap: `int`, `float`, `bool`, `char`, the
sized numeric types (`u8`, `i32`, `unsigned`, `f32`, …), every enum, every tuple, every
struct and every function type (see [Memory](16-memory.md)). It says where a value lives,
not that it copies: a tuple holding a `Str` is a `ValueType` and is move-only, so a
template that copies its value bounds it by [`Copyable`](#copyable) or, as `twice` below,
copies it with `clone()`.
A fixed-size array is one too. A class, `Str` and
an optional are not, and `impl ValueType for` a class is an error: a class is shared by
reference. A struct implements it already, so `impl ValueType for` a struct is an error
too (`struct 'P' already implements 'ValueType'`).

```pkn
import ::io;

enum Suit { Hearts, Spades }

fn twice<T is ValueType & Cloneable>(x: T) -> (T, T) { return (x.clone(), move x); }

fn main() -> int {
  let p = twice((1, "one"));
  let s = twice(Suit::Spades);
  io::println(Str(twice(2).1) + " " + p.1.1 + " " + Str(s.0 == Suit::Spades));
  return 0;
}
```

Output:

```
2 one True
```

The standard library's `memory::Box<T is ValueType>` holds one in a shared object (see
[Memory utilities](../stdlib/memory.md)).

## Copyable

`Copyable` is a built-in trait with no methods, of the types a program may copy freely
([Ownership transfers](16-memory.md#ownership-transfers)). It is structural: a type is
Copyable by what it holds, and no `impl` block gives it. A number, `bool`, `char`, a
`shared` reference (`shared T` or `shared mutable T`) and an `atomic` or
`mutex` handle of an object are Copyable, and so are a struct, a tuple, a fixed-size array
and an
optional whose every part is (a struct's `shared` field counts), and an enum whose every
variant's fields are (`enum Color { Red, Green }` is; `enum Shape { Named(s: Str), Empty }`
is not, `it holds move-only field 's' ('Str')`), and a function value is, its copies
sharing its closure. A unique reference, a `Str`, a container, an `atomic` cell (which is
the storage it names, so a copy would be a second cell) and a task are not: they are
move-only, and reach another owner by
[`move`](19-concurrency.md#move-an-explicit-transfer), or a copy of them is made with
[`clone()`](#cloneable). `T is Copyable` bounds a type parameter that copies its value:

```pkn
import ::io;

struct Point {
  x: int;
  y: int;
}

class Node {
  id: int;
}

struct Ref {
  n: shared mutable Node;
}

fn twice<T is Copyable>(v: T) -> (T, T) { return (v, v); }

fn main() -> int {
  let p = twice(Point(1, 2));
  let n = twice(3);
  let s: shared mutable Node = Node(7);
  let both = twice(s);                // twice<shared mutable Node>: a shared reference
  let pair = twice(Ref(s));           // a struct of a shared reference is Copyable
  s.id = 8;                           // the one node, seen through every copy
  io::println(Str(p.0.x + p.1.y) + " " + Str(n.0 + n.1));
  io::println(Str(both.1.id) + " " + Str(pair.1.n.id));
  return 0;
}
```

Output:

```
3 6
8 8
```

`impl Copyable for X` is an error for any `X` (listing it, `struct Point is Copyable`, is a
claim the compiler checks: see [Listing traits](#listing-traits-is)), and a move-only type
argument fails the bound:

```pkn
class Node {
  id: int;
}

impl Copyable for Node;

fn twice<T is Copyable>(v: T) -> (T, T) { return (v, v); }

fn main() -> int {
  let d = twice(Node(2));
  let e = twice("text");
  return 0;
}
```

Error:

```
'Copyable' is built in: a type is Copyable by what it holds, and cannot be implemented
'Node' does not implement trait 'Copyable', which 'twice' requires of 'T': a unique reference, a 'Str' or a future is move-only
'Str' does not implement trait 'Copyable', which 'twice' requires of 'T': a unique reference, a 'Str' or a future is move-only
```

A qualifier is part of a type argument ([Qualifiers in a
type](19-concurrency.md#qualifiers-in-a-type)), so `twice(s)` with `s: shared mutable Node`
binds `T` to `shared mutable Node`, which is Copyable: its copies are the same node, as the
copies of `Ref` are. A value that is not Copyable flows into an owning slot only by `move`,
by `clone()` or to a borrow ([Ownership transfers](16-memory.md#ownership-transfers)).
A template that copies its `T` without the bound is reported at the template, even if it
is only ever used with `int`: `'T' is not 'Copyable': declare 'T is Copyable' to copy it`
([The archetype check](13-generics.md#the-archetype-check)).

## Cloneable

`Cloneable` is a built-in trait, the explicit copy of a value that does not copy by itself:

```pkn
trait Cloneable { view fn clone() -> Self; }
```

`clone` is a `view fn`, so it is called through every form of a value: a unique
one, a `shared` one, a frozen `atomic` one and a `view`. It returns a new value with
one owner, which a variable takes as it takes a temporary (`m = n.clone();`).

- Every Copyable type is Cloneable: its clone is the copy. So a template bounded by
  `T is Cloneable` takes numbers and `shared` references as well as `Str`: a `T` whose
  argument is `shared Node` clones to the same node. A variable declared `shared Node` is
  cloned by its class, into a new unique object
  ([Qualifiers in a type](19-concurrency.md#qualifiers-in-a-type)).
- `Str` is Cloneable: `s.clone()` is a new string with the same text.
- An `atomic` cell is Cloneable though it is not Copyable: `n.clone()` is a new cell holding
  what this one holds now -- the one thing a copy of a counter can honestly mean -- so a
  struct, a tuple or an optional holding a cell is Cloneable too, and clones it.
- A struct, a tuple, a fixed-size array and an optional are Cloneable when every part is,
  and the clone clones each part (a struct's `shared` or `weak` field is the same object
  in the clone). One that holds a part that is not is `'Pair' is not Cloneable: its field
  'a' ('Node') is not Cloneable`. Such a struct may write its own, `impl Cloneable for Pair
  { view fn clone() -> Pair { ... } }`; one whose every field is Cloneable has its clone
  built in, and the block is an error (`struct 'Q' already implements 'Cloneable': each of
  its fields is Cloneable, so its 'clone' is built in`).
- An enum is Cloneable when every variant's fields are, and the clone clones the fields of
  the variant it holds, as a struct's. One with a field that is not says which (`'Item' is
  not Cloneable: its field 'n' of variant 'Of' ('Node') is not Cloneable`), and may write its
  own, `impl Cloneable for Item { view fn clone() -> Item { ... } }` (or with `Cloneable` in
  its `is` list and the method in an `impl Item` block); one whose every field is Cloneable
  has its clone built in, and the block is an error (`enum 'F' already implements
  'Cloneable': each of its variants' fields is Cloneable, so its 'clone' is built in`). A
  result clones the value or the error it holds, and an error set value its error
  ([Errors](20-errors.md)), so each is Cloneable when every case is.
- A function value is Cloneable, being Copyable: its clone is a copy, sharing its closure.
  A task is never Cloneable.
- A class is Cloneable only when it says so, by listing it (`class Note is Cloneable`) or
  with an `impl Cloneable for` block, since an object may have an identity or hold a
  resource that a copy should not have. Listed, or declared by `impl Cloneable for Note;`, it has the
  compiler write `clone`: a new object whose
  unique fields are clones of the original's, whose Copyable fields are copies, whose
  `shared` and `weak` fields refer to the same objects, and whose `atomic` fields are new
  cells holding the original's current values. A block may write `clone` instead,
  `impl Cloneable for C { view fn clone() -> C { ... } }`, with that signature.
- A `T is Cloneable` bound an argument does not meet says why, by the same rules:
  `'Node' does not implement trait 'Cloneable', which 'twoOf' requires of 'T': a class is
  Cloneable only when declared so: declare it 'class Node is Cloneable'`, or `... its field
  'n' ('Node') is not Cloneable`.

```pkn
import ::io;

class Tag is Cloneable {
  label: Str;
}

class Note is Cloneable {
  text: Str;
  tag: Tag;
  owner: shared mutable Tag;
}

fn twoOf<T is Cloneable>(v: view T) -> (T, T) { return (v.clone(), v.clone()); }

fn main() -> int {
  let s = "text";
  let t = s.clone();                      // a new string: s is still s
  let pair = twoOf((1, "one"));           // a tuple of Cloneable parts
  let owner: shared mutable Tag = Tag("me");
  let a = Note("a", Tag("todo"), owner);
  let b = a.clone();                      // the derived clone
  a.tag.label = "done";                   // b's tag is its own
  owner.label = "us";                     // b's owner is a's
  io::println(s + " " + t + " " + pair.1.1);
  io::println(a.tag.label + " " + b.tag.label + " " + b.owner.label);
  return 0;
}
```

Output:

```
text text one
done todo us
```

A derived `clone` clones every unique field, so each field's type must be Cloneable, a
class field's by a list or a block of its own. `clone` is virtual: called through a
reference to a superclass, it runs the clone of the object's own class. So a subclass of a
Cloneable class has a clone of its own, derived by listing `Cloneable` itself (`class
Circle extn Shape is Cloneable { ... }`) or written in an `impl Cloneable for` block,
and returns its own class (`view fn clone() -> Circle`); one without is an error, rather
than a clone that would make an object of the superclass. The error that rejects a copy of
a Cloneable value offers the clone (`cannot copy 's' (a unique 'Str'); write 'move s' to
transfer it, 's.clone()' to copy it, or declare it 'shared Str'`).

```pkn
class Node {
  id: int;
}

class Holder is Cloneable {
  node: Node;
}

class Shape is Cloneable {
  name: Str;
}

class Circle extn Shape {
  r: int;
}

fn main() -> int {
  let n = Node(1);
  let m = n.clone();
  return 0;
}
```

Error:

```
class 'Holder' cannot derive 'clone': its field 'node' ('Node') has no clone: a class is Cloneable only when declared so: declare it 'class Node is Cloneable'; write the 'clone' instead
class 'Circle' inherits 'Cloneable' from 'Shape', whose 'clone' makes a 'Shape': declare it 'class Circle extn Shape is Cloneable' to derive its own, or write a 'clone' of its own
class 'Node' is not Cloneable: declare it 'class Node is Cloneable' to derive its 'clone', or write one
```

## Sendable

`Sendable` is a built-in trait with no methods, of the types whose ownership can move to
another thread. It is the name of the
[send check](19-concurrency.md#what-crosses-to-a-task-the-send-check): a type is Sendable
exactly when that check finds nothing against it. Like `Copyable` it is structural, so no
`impl` block gives it:

- a number, `bool`, `char` and a `Str`;
- a unique object (a `T`) whose fields, own and inherited, are Sendable;
- a struct, a tuple, a fixed-size array, an optional and an enum whose parts are;
- an `atomic` cell, and an `atomic` or `mutex` handle, whose contents were checked when it
  was made;
- not a `shared` or `weak` reference, whose object is aliased on its own thread, not a
  function value, whose captures are not known, and not an `Obj`, which may be any class.

A task's argument, the receiver of an async method, the result of an `async fn` and a value
made `atomic` or `mutex` are Sendable. `T is Sendable` says so of a type parameter, so
that a template is checked once, where it is written, and an instance that does not meet
the bound is refused where it is asked for, with the reason:

```pkn
import ::io;
import ::collections as cl;

class Node {
  v: int;
}

async fn total<T is Sendable>(xs: cl::List<T>) -> unsigned {
  return xs.len();
}

fn publish<T is Sendable>(x: T) -> atomic T {
  return move x;
}

fn main() -> int {
  xs = cl::List<Node>();
  xs.push(Node(1));
  xs.push(Node(2));
  let n = await total(move xs);
  let p = publish(Node(40));
  io::println(Str(n) + " " + Str(p.v));
  return 0;
}
```

Output:

```
2 40
```

A template that sends a `T` without the bound is an error in the template, whatever it is
used with:

```pkn
async fn eat<T>(x: T) -> int {
  return 1;
}

fn relay<T>(x: T) -> int {
  return await eat(move x);
}

fn main() -> int {
  return relay(1) - 1;
}
```

Error:

```
'T' is not 'Sendable': declare 'T is Sendable' to send it to a task
```

A type argument that is not Sendable is refused where the instance is asked for: `await
total(move xs)` with `xs` a `cl::List<shared Node>` is `'shared Node' does not implement
trait 'Sendable', which 'total' requires of 'T': a 'shared' reference is aliased on its own
thread`. A method that sends the type's `T` can instead go in a conditional `impl` block,
`impl Box<T is Sendable> { ... }`, which only the instances that meet the bound have.

There is no second trait for sharing between threads: threads share an object only frozen
(`atomic`), behind a lock (`mutex`) or as a single atomic value, and each of
those is made by a send.

A type its structure makes Sendable may be tied to the thread that made it, a native handle
for one. It says so with `impl !Sendable for T;` or a `!Sendable` entry of its `is` list
([Opting out: `!`](#opting-out-)). The opt-out is in the module's interface, so an
importer's send check refuses the type, and what holds it (`cannot send 'h' (a 'Handle'):
it is 'Handle', which its module keeps on the thread that made it ('!Sendable')`); a
`parallel for` body, which runs on the pool's threads, reads no such value of the enclosing
function either. `impl Sendable for C` is an error too: a class whose
`shared` links stay inside it would cross safely, which the compiler cannot check yet
([#377](https://github.com/parsabee/PaykanLang/issues/377)).

## Raisable

`Raisable` is the trait of errors ([Errors](20-errors.md)): a type may be raised, and named
in a result's error set (`-> int ! ParseError`), when it implements it.

```pkn
trait Raisable {
  view fn message() -> Str;
}
```

A class or a struct implements it by listing it, `class ParseError is Raisable`, with its
`message()` in its body or an `impl` block, or with an `impl Raisable for X` block that holds
`message()`; a class's subclasses implement it through the class, as every trait. An error
set's value (`e: _` binding what several arms leave) implements it too, its `message()` the
one of the error it holds. No builtin type, tuple, optional, array, function type or result
does. An enum implements it with `message()` in an `impl` block of its own, as a struct
does.

A trait's requirement may be fallible: `trait Source { view fn read() -> Str ! A | B; }`. An
implementation meets it with the trait's signature or with a smaller error set, none
included, so `view fn read() -> Str` meets it; a larger set does not: `'view fn read() -> Str
! A | C' of class 'G' does not match 'view fn read() -> Str ! A | B' of trait 'Source': an
implementation may leave errors out of the trait's set, not add any ('C')`. A call on the
implementing type has its own signature, and a call through a bound in generic code, on a
value written as the bounded type parameter, the trait's ([Generic
code](20-errors.md#generic-code)).

## Deinitializable

`Deinitializable` is the trait of the types that run code when a value of them is
destroyed: `__deinit__` ([Classes](05-classes.md#deinitializers),
[Structs](11-structs.md#running-code-when-a-value-is-destroyed-__deinit__)). Every class is
Deinitializable, by the `__deinit__` it declares or by none, since an object of it may be of
a subclass that declares one. A struct is when it declares one. No other type is: not a
struct without one, also when a field of it has one, nor a tuple, an enum or an optional.

The trait has no method a bound can call (`__deinit__` is never called by name), and no
block implements it: `impl Deinitializable for C` is `'Deinitializable' is built in: every
class is Deinitializable, by the '__deinit__' it declares or by none, and a struct that
declares one; it cannot be implemented`. As a bound, `T is Deinitializable` takes `Node`,
`shared Node`, `Str` and a struct with a `__deinit__`, and not `int` or a plain struct.

## Semantic Checks

| Error | Trigger |
|-------|---------|
| Empty body | `trait Tag {}`: `trait 'Tag' has no methods: write 'trait Tag;' without a body`; `impl Tag for A {}`: `'impl Tag for A' adds no methods: write 'impl Tag for A;' without a body`; `impl A {}` or `impl A;`: `'impl A' adds nothing: remove it`. A body that holds only comments is empty too; each is a syntax error at its `{` (see [Marker traits](#marker-traits)) |
| Trait name taken | A trait is named like a class, enum, function or another trait, or a built-in trait (`Showable`, `Equatable`, `Hashable`, `ValueType`, `Copyable`, `Cloneable`, `Sendable`, `Deinitializable`, `Raisable`: `'Copyable' is a builtin trait and cannot be redeclared`); likewise a class, struct, enum or function named like a built-in trait |
| A larger error set | An implementation's method declares an error its requirement does not: `... an implementation may leave errors out of the trait's set, not add any ('C')` (see [Raisable](#raisable)) |
| Bad requirement | A requirement names an unknown type, repeats a method's name, has two parameters of one name or one named like a type (`fn m(u8: int)`) or `self`, or is `__init__`, `__deinit__`, or a member the compiler makes (`destroy`, `__walk`, `__parent`: `a trait cannot require '__walk': it is reserved for the compiler-generated walk`); or it names `Self` or a type parameter in a form no block can make right (`o: atomic (Q, int)`, `-> Q ! Base | Sub`). Reported once, at the requirement |
| Requirement the block breaks | A requirement that names `Self` or a type parameter is wrong with the block's type and trait arguments: at the block, `'Node' does not implement trait 'Copyable', which 'Other' requires of 'W'` for `impl Conv<Node> for C` against `view Other<Q>`, with a note at the part of the requirement (`in parameter 'o' of method 'cv' of trait 'Conv<Node>'`) |
| Missing or mismatched method | The class has no method a requirement names, or its signature differs; for a trait of an `is` list, at its entry: `'B' is 'Named' but has no method 'name': add 'view fn name() -> Str' in an 'impl B' block` (an enum's: `'Color' is 'Named' but has no method 'name': add it in an 'impl Color' block`) |
| A generic method for a requirement | The type's only method of a requirement's name has type parameters of its own: `method 'map' of 'Box<int>' is generic and cannot meet the requirement 'map' of trait 'Mapper'` |
| Extra method | An `impl ... for` block has a method, or a `static fn`, its trait does not require |
| Implemented twice | An `impl ... for` block of a trait the class, or a superclass (also one of another module), already implements (every class implements `Showable` and `Equatable`, whose blocks override `Obj`'s methods instead); in an `is` list such a trait is a claim, and an entry an `impl ... for` block also declares is declared once |
| Listed twice | One trait twice in an `is` list: `class 'A' lists 'Named' twice: a trait is named once in an 'is' list` |
| Listed and bounded | An entry of an `is` list whose trait a bounded `impl ... for` block of the type also declares (`class Box<T> is Cloneable` with `impl Cloneable for Box<T is Cloneable>;`): `class 'Box' lists 'Cloneable' and also has a bounded block for it: drop one` |
| A claim that is not true | A trait of an `is` list the type does not have by its structure: `struct 'P' is not 'Copyable': its field 'name' has type 'Str', which is not Copyable`; `class 'A' is not 'Copyable': a unique reference is not Copyable`; `class 'A' is not 'ValueType': a class is shared by reference, not held in place`; likewise `Sendable`, `Deinitializable`, `Showable` and an enum's `Cloneable` (see [Listing traits](#listing-traits-is)) |
| Not a trait | An `impl ... for`, an entry of an `is` list (`'A' is not a trait`, `unknown trait 'Nope'`) or a bound names a class, a built-in type or an unknown name, or gives the wrong number of type arguments; a generic type's `impl` block names its own type parameter where a trait goes, as its trait (`impl T for Box<T>`, also when a trait is named `T`: each instance has its type argument there) or as the bound of a generic method where no trait is named like it (`view fn m<U is T>`): `'T' is a type parameter of the 'impl' block for 'Box', not a trait`, and for an entry of its `is` list (`class Box<T> is T`) `'T' is a type parameter of 'Box', not a trait`. A template's or a generic member's own parameter named as a bound where no trait is named like it, `fn f<T, U is T>`, is `'T' is a type parameter of 'f', not a trait`, one named `Show` too. With type arguments, the block's trait is a trait of the name if there is one (`impl Item<int> for Bag<Item>`): a type parameter takes none |
| `impl Copyable` | `impl Copyable for X`, for a class or a struct: `'Copyable' is built in: a type is Copyable by what it holds, and cannot be implemented` (see [Copyable](#copyable)) |
| `impl Deinitializable` | `impl Deinitializable for X`: `'Deinitializable' is built in: ...` (see [Deinitializable](#deinitializable)) |
| `impl Sendable` | `impl Sendable for X`: `'Sendable' is built in: a type is Sendable by what it holds, and cannot be implemented (...)` (see [Sendable](#sendable)) |
| Opt-out | `impl !Hashable for X;` (`struct 'X' cannot opt out of 'Hashable': a type implements it only by saying so, so there is nothing to opt out of`), likewise `!ValueType`, `!Deinitializable` and a module's own trait; a class's `!Equatable` or `!Showable` (`every class implements it through 'Obj'`), or `!Cloneable` under a Cloneable superclass; a trait both implemented and opted out of (`struct 'K' implements 'Cloneable' and opts out of it: drop one`), `Copyable` with `!Cloneable` or `Hashable` with `!Equatable`; a body (`'impl !Copyable for' takes no methods`); `<T is !Copyable>` (see [Opting out: `!`](#opting-out-)) |
| Not Sendable | A type argument that fails `T is Sendable`; a template that sends a `T`, makes it `atomic` or `mutex`, or returns it from an `async fn`, without the bound: `'T' is not 'Sendable': declare 'T is Sendable' to send it to a task` |
| Not Cloneable | `x.clone()` of a class that neither lists `Cloneable` nor has an `impl Cloneable for` block, of a struct, tuple, array, enum or result with a part that is not Cloneable (`'Item' is not Cloneable: its field 'n' of variant 'Of' ('Node') is not Cloneable`); a type argument that fails `T is Cloneable` (see [Cloneable](#cloneable)). For a class of the program, the message advises its list (`class 'Node' is not Cloneable: declare it 'class Node is Cloneable' to derive its 'clone', or write one`, or `add 'Cloneable' to Node's 'is' list` when it has one), or says why no `clone` could be derived (`it cannot derive a 'clone' (its field 'n' ('Item') has no clone): write one`) |
| `clone` not derived | `class C is Cloneable` or `impl Cloneable for C;` for a class with a unique field whose type is not Cloneable: `class 'C' cannot derive 'clone': its field ...` at the entry, `'impl Cloneable for C;' cannot derive 'clone': its field ...` at the block |
| Inherited `clone` | A subclass of a Cloneable class that neither lists `Cloneable` nor has an `impl Cloneable for` block of its own: `class 'D' inherits 'Cloneable' from 'C', whose 'clone' makes a 'C': ...`; a `clone` returning another class: `'view fn clone() -> C' of class 'D' does not match 'view fn clone() -> D' of trait 'Cloneable'` |
| Unmet bound | A type argument does not implement a trait its parameter is bounded by; the instantiation's body, the bounds of the templates it uses and the bodies of the instantiations only it uses are not checked, so it is the one error |
| Trait of another module | A template of another module is bounded, directly or through a template it uses, by that module's own trait ([#147](https://github.com/parsabee/PaykanLang/issues/147); see below) |
| Aggregate without a text | `io::println(s)`, `s.toString()` or `impl Showable for S;` for a tuple, struct, enum or optional holding a function value (the message names the part) |
| No `==` | `a == b`, `a != b` or `a.equals(b)` of a function value (`operator '==' is not defined for type '(int) -> int': a function value is not Equatable`), or of a tuple, struct, enum, optional or fixed-size array holding one (the message names the part, and for a struct or an enum adds `write its 'equals' in an 'impl Equatable for S' block`) |
| `==` of a type parameter | `a == b`, `a != b` or `a.equals(b)` of a `T` without `T is Equatable` or `T is Hashable` (`'T' is not 'Equatable': declare 'T is Equatable' to compare its values with '=='`, and in a method of a generic type's block `, or put the method in 'impl Box<T is Equatable>'`) |
| A value's `equals` or `toString` outside its block | A struct's or an enum's `equals` or `toString` in a block other than `impl Equatable for` or `impl Showable for`, unless the type lists the trait (`'equals' of struct 'P' is its '==': write it in an 'impl Equatable for P' block`, `'toString' of struct 'Q' is its text: write it in an 'impl Showable for Q' block`) |
| Hashable without Equatable | `impl Hashable for S` of a struct or an enum that is not Equatable and writes no `equals` (`struct 'F' cannot implement 'Hashable': its field 'f' has type '(int) -> int', which is not Equatable, and a Hashable type is Equatable`) |
| Trait as a type | A trait is used where a type is expected (`variable 'n' names trait 'Named', which is not a type (use a type parameter bounded by it: '<T is Named>')`); the advice names a parameter the function, the block or the template can declare, by a name none of them has (`'<U is Named>'` in `impl Box<T>`, in `fn f<T>` and in a field of `class Pt<T>`), and a lambda's is the function's it is in. Without the advice where no type parameter can stand: in a type argument of an `impl` block's trait (`impl Conv<Named> for Box<T>`), in a class body's method (its body and lambdas too) and a method of an `impl ... for` block, which have none of their own, in an `__init__`, which takes its type's, and a `__deinit__`, which takes nothing, in a trait's requirement, which is never generic, and in a `for` loop's variable and a conversion's source type |
| Trait as a superclass | `class C extn T` for a trait `T`: `superclass 'T' of class 'C' is a trait, not a class: a class implements a trait with 'impl T for C { ... }'` |

## Traits Across Modules

An importer names another module's trait wherever a trait goes — a bound, an `is` list, an
`impl ... for` block — and a type's conformance to one is part of the module's interface, so
a template of that module bounded by one is instantiated like any other
([#147](https://github.com/parsabee/PaykanLang/issues/147)):

```pkn
// file: lib.pkn
trait Named { view fn name() -> Str; }

class Dog is Named { view fn name() -> Str { return "Rex"; } }

fn greet<T is Named>(x: view T) -> Str { return "hello, " + x.name(); }

fn wrap<T>(x: T) -> Str { return greet(Dog()); }
```

```pkn
import ::io;

import lib;

class Cat is lib::Named { view fn name() -> Str { return "Tom"; } }

fn twice<T is lib::Named>(x: view T) -> Str { return x.name() + x.name(); }

fn main() -> int {
  io::println(lib::wrap(1));
  io::println(lib::greet(Cat()));
  io::println(twice<lib::Dog>(lib::Dog()));
  return 0;
}
```

Output:

```
hello, Rex
hello, Tom
RexRex
```

The trait travels with the module (`docs/design/pkm.md` §4), and a bound of the module spells
it by the module, so it is that trait and no other. A trait the importer declares under the
same name is a **different trait**: implementing it satisfies no bound of the module's, and
the note says which one the type does implement.

```pkn
// file: lib.pkn
trait Named { view fn name() -> Str; }

class Dog is Named { view fn name() -> Str { return "Rex"; } }

fn greet<T is Named>(x: view T) -> Str { return "hello, " + x.name(); }
```

```pkn
import ::io;

import lib;

trait Named { view fn name() -> Str; }

class Cat is Named { view fn name() -> Str { return "Tom"; } }

fn main() -> int {
  io::println(lib::greet(Cat()));
  return 0;
}
```

Error:

```
main.pkn:10:15: error: 'Cat' does not implement trait 'Named', which 'lib::greet' requires of 'T'
main.pkn:5:1: note: 'Cat' implements this module's trait 'Named', which is a different trait
```

A trait whose name starts with an underscore is [private to its
module](15-modules.md#private-to-the-module), as any other declaration is: `lib::_Hidden` is
`'lib::_Hidden' is private to module 'lib'`.

## Not Supported Yet

`impl ... for` a built-in type or a class, struct or enum of another module
([#526](https://github.com/parsabee/PaykanLang/issues/526)), default methods, `static fn`
requirements, and requirements with type parameters of their own.

There are no trait objects, by design: a trait is a bound on a type parameter, never a
type of its own, and a class hierarchy is what dispatches at run time (see
[Inheritance and virtual methods](05-classes.md#inheritance-and-virtual-methods)).
