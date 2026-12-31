# Classes

Classes group data with the functions that work on it. A class has fields, methods and a
constructor; it can extend one other class, and its methods are virtual. This chapter
first teaches classes, with a task in `tasks` becoming an object, and then gives the precise
rules: declarations, fields, methods, construction, inheritance and the `Obj` root.

## Declaring a class

A class lists its **fields** (each with a type) and its **methods**, usually the fields
first. Its constructor, the method called `__init__`, goes in an `impl` block for the class;
it runs when an object is created and must give every field a value. Inside methods, `self`
is the object the method was called on. You never write `self` in a parameter list:

```pkn
import ::io;

class Counter {
  name: Str;
  count: int;

  fn increment() {
    self.count = self.count + 1;
  }

  view fn report() -> Str {
    return self.name + ": " + Str(self.count);
  }
}

impl Counter {
  fn __init__(name: Str) {
    self.name = move name;   // the parameter's string becomes the field's
    self.count = 0;
  }
}

fn main() -> int {
  let c = Counter("visitors");
  c.increment();
  c.increment();
  io::println(c.report());
  c.count = 10;            // fields are accessible from outside
  io::println(c.report());
  return 0;
}
```

Output:

```
visitors: 2
visitors: 10
```

Create an object by calling the class name with the constructor's arguments, as in
`Counter("visitors")`. There is no `new`. Some rules:

- Fields have no default values: the compiler checks that `__init__` assigns every field on
  every path (`field 'count' of class 'Counter' is not assigned on every path through
  '__init__'`), and that nothing reads a field, or uses `self` otherwise, before then
  ([Every field before `self`](#every-field-before-self)). The one exception, optional
  fields, comes in [Optionals](12-optionals.md#optional-fields).
- `__init__` has no result type (`'__init__' cannot have a result type: it sets up 'self'
  and returns nothing`): constructing gives the object.
- A class has exactly one `__init__`, and method names are unique within a class: there is
  no overloading. A class that leaves out `__init__` gets one that takes a value for each
  field, in the order they are declared: without its `impl` block, `Counter` would be
  built as `Counter("visitors", 0)` (see [The default `__init__`](#the-default-__init__)).
- A field or method is public unless its name says otherwise. A name starting with two
  underscores (`__count`) is private to its class: only the class's own methods reach it. A
  name starting with one underscore (`_cache`) is private to its module. See
  [Private fields and methods](#private-fields-and-methods).
- An object with one owner is written through that reference: `main`'s `let c =
  Counter("visitors")` calls `increment`, which changes the object, and assigns `c.count`,
  since no other name of the object sees either. `let` fixes the variable to that one
  object, and leaves the object alone; `shared` is the word that makes a reference read
  only ([Variables](02-basics.md#variables--declarations)).
- By convention class names are `UpperCamelCase`.

## Methods that only read: `view fn`

A method may change its object. A method that only reads it is written `view fn`, and the
compiler holds it to that: inside it, `self` is read-only. A `view fn` is what can be called
on a `shared` object, and on a `view` parameter (see
[Parameter modes](03-functions.md#parameter-modes-view-and-inout)), which promises the
caller that the function will not change what it was given:

```pkn
import ::io;

class Account {
  balance: int;
  fn deposit(amount: int) { self.balance = self.balance + amount; }
  view fn report() -> Str { return "balance " + Str(self.balance); }
}

impl Account {
  fn __init__(start: int) { self.balance = start; }
}

fn show(a: view Account) {
  io::println(a.report());
}

fn main() -> int {
  let a = Account(10);
  a.deposit(5);
  show(a);
  return 0;
}
```

Output:

```
balance 15
```

Calling `deposit` in `show`, or changing `self` inside `report`, is an error that names
what to fix:

```pkn
class Account {
  balance: int;
  fn deposit(amount: int) { self.balance = self.balance + amount; }
  view fn report() -> Str { self.balance = 0; return "empty"; }
}

impl Account {
  fn __init__(start: int) { self.balance = start; }
}

fn show(a: view Account) {
  a.deposit(5);
}

fn main() -> int {
  show(Account(10));
  return 0;
}
```

Error:

```
error: 'self' is read-only in 'view fn report'; cannot assign to its field 'balance'
error: 'a' is a 'view' parameter; 'deposit' is not a 'view fn'
```

So is `deposit` on a `shared Account`: with `let a: shared = Account(10);` in `main`,
`a.deposit(5)` is `'a' is immutable (a 'shared Account'; write 'shared mutable Account' to
change it); 'deposit' is not a 'view fn'`.

The compiler warns about a method that never changes its object but is not a `view fn`,
so mark such methods as you write them. A `view fn` that returns part of its object, such
as a `Str` field, says so with `-> view Str`: the caller gets a `view` of it, which it can
read but not change or keep. The exact rules are in
[Methods that don't change self](#methods-that-dont-change-self).

## Objects are references

Objects live on the heap, and a variable holds a **reference** to one. An object has one
owner, the variable, field or element that holds its reference, so assigning it to another
variable or passing it to a plain parameter hands it over: `let b = move a;` leaves `a`
empty, and `let b = a;` is an error (`cannot copy 'a' (a unique 'Box'); write 'move a'
to transfer it, or declare it 'shared Box'`). A function that only reads the object
takes a `view` of it, and one that changes it in place an `inout`, so the caller keeps it
([Parameter modes](03-functions.md#parameter-modes-view-and-inout)); a class that opts into
[`Cloneable`](06-traits.md#cloneable) is copied with `clone()`. Several names hold one
object when its reference is `shared`, or `shared mutable` to change it through them: then
assigning or passing the reference shares the object, and copies nothing
([Ownership transfers](16-memory.md#ownership-transfers)). Each reference says whether the
object may be changed through it: here `a`, `b` and `bump`'s parameter are `shared mutable`,
and each sees the others' writes:

```pkn
import ::io;

class Box {
  value: int;
}

impl Box {
  fn __init__(v: int) { self.value = v; }
}

fn bump(b: shared mutable Box) {
  b.value = b.value + 1;
}

fn main() -> int {
  let a: shared mutable Box = Box(1);
  let b = a;       // b and a are the same object
  a.value = 5;
  bump(a);
  io::println(Str(a.value) + " " + Str(b.value));
  return 0;
}
```

Output:

```
6 6
```

PaykanLang frees an object automatically as soon as nothing refers to it any more;
[Memory](16-memory.md) explains how. A value with named fields that is copied instead of
shared is a [struct](11-structs.md).

## Methods that hand on self: `shared fn`

A method borrows its object: `self` is the caller's reference, lent for the call, so a
method cannot return it, pass it to a plain parameter, store it or capture it in a
function. Any of those would make a second owner of an object that has one (`cannot copy
'self' (a unique 'Counter'); a method borrows its receiver (a 'shared fn' hands on a
shared one)`). A method that hands its object on is declared `shared fn`: its `self` is a
`shared mutable` reference, which copies, so the method may return it (for chained calls),
pass it, store it in a `shared mutable` field or capture it. A `shared view fn` only reads its
object, and its `self` is a `shared` reference. Storing `self` in a weak field or local,
the back link of a child to its parent, takes one of them too: a `weak mutable` reference
names the `shared mutable` `self` of a `shared fn`, a `weak` one the `shared` `self` of a
`shared view fn` ([Weak references](16-memory.md#weak-references)).

```pkn
import ::io;

class Counter {
  n: int;
  shared fn add(by: int) -> shared mutable Counter {
    self.n = self.n + by;
    return self;
  }
  view fn value() -> int { return self.n; }
}

class Board {
  last: shared mutable Counter?;
  fn keep(c: shared mutable Counter) { self.last = c; }
}

impl Counter {
  shared fn post(b: inout Board) { b.keep(self); }
}

fn main() -> int {
  let c: shared mutable = Counter(1);
  c.add(2).add(3);
  b = Board(None);
  c.post(b);
  let fresh = Counter(10).add(5);
  match b.last {
    k: view Counter { io::println(Str(c.value()) + " " + Str(k.value()) + " " + Str(fresh.value())); }
    None       { }
  }
  return 0;
}
```

Output:

```
6 6 15
```

The method hands on what its caller holds, so it is called on a receiver held the same way:
a `shared fn` on a `shared mutable` one (`c` above), a `shared view fn` on a `shared` one, or
on a new object nothing else holds yet (`Counter(10).add(5)`), which the call shares.
On any other receiver it is an error: `'add' is a 'shared fn', which takes its receiver
as a 'shared mutable Counter'; 'u' is a 'mutable Counter': declare it 'shared mutable Counter'`. So
is calling it on `self` in a method that is not a `shared fn` itself (`'self' is borrowed
in 'reset': make it a 'shared fn' too`). The result of `return self` is the shared form,
`-> shared mutable Counter`; `-> Counter` is `cannot store a 'shared mutable Counter' in the
result, a 'Counter'`. An override is a `shared fn` exactly when the method it overrides
is, and a trait's `shared fn` is implemented by one. `__init__` is never one (the new
object is the constructor's result, held as its caller declares), nor is a struct's
method (its `self` is the receiver's storage, a value), nor a free function.

## Inheritance and virtual methods

A class can extend one other class with `class Derived extn Base`. The derived class
inherits the base's fields and methods, may add its own, and may **override** a method by
declaring one with the same name and the same signature. Every method declared in a class
is virtual: the call runs the version of the object's actual class, even through a
variable of the base type. `extn` is a word of a class's header only, after its name
and type parameters and before its `is` list: everywhere else it is an ordinary name (`fn
extn()`, `let extn = 1`), and so is `extends`.

The derived constructor must call the base constructor with `__super__(...)` as its first
statement, and only there:

```pkn
import ::io;

class Animal {
  name: Str;
  view fn sound() -> Str { return "..."; }
  view fn speak() -> Str { return self.name + " says " + self.sound(); }
}

impl Animal {
  fn __init__(name: Str) { self.name = move name; }
}

class Dog extn Animal {
  view fn sound() -> Str { return "woof"; }
}

impl Dog {
  fn __init__(name: Str) { __super__(move name); }
}

class Cat extn Animal {
  lives: int;
  view fn sound() -> Str { return "meow"; }
}

impl Cat {
  fn __init__(name: Str) {
    __super__(move name);
    self.lives = 9;
  }
}

fn main() -> int {
  let pets: [Animal; 3] = [Dog("Rex"), Cat("Tom"), Animal("Generic")];
  i = 0;
  while i < pets.len() {
    io::println(pets[i].speak());
    i = i + 1;
  }
  return 0;
}
```

Output:

```
Rex says woof
Tom says meow
Generic says ...
```

`speak` is declared once, in `Animal`, but its call to `self.sound()` runs `Dog`'s or `Cat`'s
version. A `Dog` can be stored wherever an `Animal` is expected; the reverse needs a
runtime check with `match`, shown below.

Things to know about inheritance:

- A class has at most one base class. A base class whose method has a sensible default
  provides a body, as `Animal.sound` does; one whose subclasses must each supply their own
  declares it without a body, as the next section shows.
  A [trait](06-traits.md) (`trait Named { view fn name() -> Str; }`) lists methods that a
  class can declare it has by naming it in its header, `class Animal is Named { ... }`, but
  it is not a type: generic code requires it of a type parameter.
- A subclass with no fields and no methods of its own is written with `;` in place of its
  body: `class Puppy extn Dog;` ([A class without a body](#a-class-without-a-body)).
- An overriding method cannot call the base class's version of itself (`__super__(...)` can
  only be called in `__init__`), so put shared logic in a separate method (like `speak`
  above) or a free function.
- Arrays are not covariant: a `[Dog; 2]` is not an `[Animal; 2]`. Declare the array with the
  type you need, as `pets: [Animal; 3]` above.

## Pure virtual methods

Sometimes a base class has no sensible body for a method: every shape has an area, but
there is no area of a shape in general. Such a method is declared without a body, its
signature ending with `;`, and is **pure virtual**: the class promises the method, and
each subclass supplies it by overriding it with a body. A class that has a pure virtual
method, declared in it or inherited, that it does not implement is **abstract**: it
cannot be constructed, only extended. A subclass that implements all of them can be:

```pkn
import ::io;

class Shape {
  name: Str;

  view fn area() -> float;

  view fn describe() -> Str {
    return self.name + " of area " + Str(self.area());
  }
}

impl Shape {
  fn __init__(name: Str) { self.name = move name; }
}

class Square extn Shape {
  side: float;
  view fn area() -> float { return self.side * self.side; }
}

impl Square {
  fn __init__(side: float) {
    __super__("square");
    self.side = side;
  }
}

class Rect extn Shape {
  w: float;
  h: float;
  view fn area() -> float { return self.w * self.h; }
}

impl Rect {
  fn __init__(w: float, h: float) {
    __super__("rectangle");
    self.w = w;
    self.h = h;
  }
}

fn total(shapes: view [Shape]) -> float {
  sum = 0.0;
  i = 0;
  while i < shapes.len() {
    sum += shapes[i].area();
    i += 1;
  }
  return sum;
}

fn main() -> int {
  let shapes: [Shape; 2] = [Square(2.0), Rect(2.0, 3.0)];
  io::println(shapes[0].describe());
  io::println(shapes[1].describe());
  io::println("total " + Str(total(shapes)));
  return 0;
}
```

Output:

```
square of area 4
rectangle of area 6
total 10
```

There is no keyword: `Shape` is abstract because `area` has no implementation in it, and
`Square` is not because it implements `area`. `Shape` is still an ordinary type, of
variables, parameters, fields, arrays and optionals, and `describe` calls `area` through
the vtable, reaching each subclass's version. Constructing an abstract class is an error
that lists what is missing:

```pkn
class Shape {
  view fn area() -> float;
  view fn perimeter() -> float;
}

class Line extn Shape {
  length: float;
  view fn perimeter() -> float { return 2.0 * self.length; }
}

fn main() -> int {
  let s = Shape();
  let l = Line(3.0);
  return 0;
}
```

Error:

```
error: cannot instantiate abstract class 'Shape': 'Shape.area' and 'Shape.perimeter' have no implementation
error: cannot instantiate abstract class 'Line': 'Shape.area' has no implementation
```

`Line` implements `perimeter` but not `area`, so it is abstract too; a subclass of it that
implements `area` is not. The precise rules are in
[Pure virtual methods and abstract classes](#pure-virtual-methods-and-abstract-classes).

## Running code when an object is destroyed: `__deinit__`

An object is destroyed when its last reference goes away ([Memory](16-memory.md)). A class
that has something to do at that moment, such as closing what it opened or telling a
registry it is gone, declares `fn __deinit__()`. It is the counterpart of `__init__`: it
takes nothing, returns nothing, and runs once, while everything the object holds is still
alive.

```pkn
import ::io;

class Connection {
  name: Str;
  fn __deinit__() { io::println("closing " + self.name); }
}

class Pooled extn Connection {
  slot: int;
  fn __deinit__() { io::println("freeing slot " + Str(self.slot)); }
}

fn main() -> int {
  let c: Connection = Pooled("db", 3);
  io::println("working");
  return 0;
}
```

Output:

```
working
freeing slot 3
closing db
```

Things to know about `__deinit__`:

- It runs whatever the type of the last reference: `c` is a `Connection`, and the object's
  own class, `Pooled`, runs first. Each superclass's `__deinit__` then runs in turn, with no
  `__super__` call.
- A class that declares none runs nothing, and costs nothing.
- The object is going away, so `__deinit__` cannot keep it: like any method that is not a
  `shared fn` it cannot store, return or capture `self`, or pass it by value, and it cannot
  call a `shared fn` on it. It can read and change the fields, call the object's other
  methods, and lend `self` to a `view` or `inout` parameter (`registry.note(self)`).
- What it drops is destroyed where it is dropped, as in any function.
- An assignment stores its new value before it lets go of the one it replaces. A
  `__deinit__` that runs as the old value goes and reaches the place through another
  reference (`self.h.r`) finds the new value there, and a value it stores there stays.
- It has no `await` in it, and it is never called by name (`c.__deinit__()` is an error).
- It waits for nothing. An object may be let go of inside a `lock` block, and its
  `__deinit__` runs there, so it takes no lock, runs no `parallel for`, and calls only
  functions that do neither and that the compiler can resolve
  ([What a `lock` block calls](19-concurrency.md#what-a-lock-block-calls)). Count in an
  `atomic` cell, and do work that waits in a method called before the object goes.
- A `weak` reference to the object already reads `None` while `__deinit__` runs.

## `Obj`, `toString` and `equals`

Every class extends `Obj`, the root of the class hierarchy, directly or indirectly. An
`Obj` variable holds an object of any class; `Obj` has no objects of its own, and `None` is
not one (a variable that may hold nothing is an `Obj?`, see [Optionals](12-optionals.md)).
`Obj` provides two methods that your classes can override:

- `view fn toString() -> Str`, used by `io::print` and `io::println` to print an object. The
  default prints `Object@` and an address.
- `view fn equals(other: Obj) -> bool`, used by `==` and `!=`. The default compares
  identity: two separately created objects are unequal even if their fields are the same.

Overriding `toString` makes objects printable, and overriding `equals` gives them value
equality. Either may be written in the class body or in a block after it (`impl Point { ...
}`, `impl Equatable for Point { ... }`, `impl Showable for Point { ... }`): both are the
class's vtable method. `equals` receives an `Obj`, so it uses `match` to check that the
other object is of the right class:

```pkn
import ::io;

class Point {
  x: int;
  y: int;

  view fn toString() -> Str {
    return "(" + Str(self.x) + ", " + Str(self.y) + ")";
  }

  view fn equals(other: Obj) -> bool {
    match other {
      p: view Point { return self.x == p.x and self.y == p.y; }
      _             { return False; }
    }
  }
}

impl Point {
  fn __init__(x: int, y: int) { self.x = x; self.y = y; }
}

fn main() -> int {
  let a = Point(1, 2);
  let b = Point(1, 2);
  io::println(a);
  io::println("a == b: " + Str(a == b));
  io::println("a != Point(2, 1): " + Str(a != Point(2, 1)));
  return 0;
}
```

Output:

```
(1, 2)
a == b: True
a != Point(2, 1): True
```

`io::println(a)` works because `io::println` accepts any object (any `Showable` value) and
prints it with `toString()`. `Str(a)` gives the same text, `a.toString()`, when you need
the string ([To a string](04-strings-and-conversions.md#to-a-string)).

## Checking the class at run time

A `match` on an object tests its runtime class against each arm in turn. An arm naming a
class matches an object of that class **or of any subclass of it**, as everywhere else a
subclass's object is one of its superclass, and the first arm that matches runs. An arm of
the form `name: Class` binds the object with that type:

```pkn
import ::io;

class Shape;
impl Shape { fn __init__() {} }
class Circle extn Shape {
  r: float;
}

impl Circle {
  fn __init__(r: float) { __super__(); self.r = r; }
}
class Rect extn Shape {
  w: float;
  h: float;
}

impl Rect {
  fn __init__(w: float, h: float) { __super__(); self.w = w; self.h = h; }
}
class Square extn Rect;

impl Square {
  fn __init__(side: float) { __super__(side, side); }
}

fn describe(s: Shape) -> Str {
  match s {
    c: view Circle { return "a circle of radius " + Str(c.r); }
    q: view Square { return "a square of side " + Str(q.w); }
    r: view Rect   { return "a " + Str(r.w) + " by " + Str(r.h) + " rectangle"; }
    _         { return "some shape"; }
  }
}

fn kind(s: Shape) -> Str {
  match s {
    r: view Rect { return "four corners"; }
    _       { return "no corners"; }
  }
}

fn main() -> int {
  io::println(describe(Circle(1.5)));
  io::println(describe(Square(2.0)));
  io::println(describe(Rect(2.0, 3.0)));
  io::println(describe(Shape()));
  io::println(kind(Square(1.0)));
  return 0;
}
```

Output:

```
a circle of radius 1.5
a square of side 2
a 2 by 3 rectangle
some shape
four corners
```

A `Square` is a `Rect`, so the `Rect` arm of `kind` takes it. In `describe` the `Square`
arm comes first: placed after the `Rect` arm it could never run, and it is rejected as
`unreachable arm: the 'Rect' arm above already matches it`. An arm may name an abstract
class too, which every object of its subclasses is. The `_` arm catches everything else.
When you can, prefer a virtual method over a `match` on classes: adding a new subclass then
does not require updating every `match`.
[Match](08-match.md#type-mode--matching-on-the-runtime-class) has the full rules.

## Project: the `Task` class

A task has a title and a done flag. A task with a deadline is a task too, so it is a
subclass that adds a `due` field and overrides `toString` to show it:

```pkn
import ::io;

class Task {
  title: Str;
  done: bool;

  fn complete() { self.done = True; }

  view fn checkbox() -> Str {
    return if self.done then "[x]" else "[ ]";
  }

  view fn toString() -> Str {
    return self.checkbox() + " " + self.title;
  }
}

impl Task {
  fn __init__(title: Str) {
    self.title = move title;
    self.done = False;
  }
}

class DeadlineTask extn Task {
  due: Str;

  view fn toString() -> Str {
    return self.checkbox() + " " + self.title + " (due " + self.due + ")";
  }
}

impl DeadlineTask {
  fn __init__(title: Str, due: Str) {
    __super__(move title);
    self.due = move due;
  }
}

fn main() -> int {
  let milk = Task("buy milk");
  let taxes: Task = DeadlineTask("file taxes", "April 15");
  milk.complete();
  io::println(milk);
  io::println(taxes);
  return 0;
}
```

Output:

```
[x] buy milk
[ ] file taxes (due April 15)
```

The rest of this chapter gives the precise rules.

---

## Quick Summary

- Class instances are **heap-allocated** with a leading vtable pointer; layout is
  `{ vptr, strong count, weak count, fields… }` (see [Memory](16-memory.md) for the counts).
- Every class transitively extends `Obj`. There is no multiple inheritance. A `final class`
  is extended by none ([Final classes](#final-classes)).
- **All methods declared inside a class are virtual**: dispatched through the vtable.
  Methods of an `impl` block are called directly (see [`impl` Blocks](#impl-blocks)), and
  one of those may have type parameters of its own, `view fn map<U>(...)`
  ([Generic Methods](13-generics.md#generic-methods)).
- A method **borrows** its object: it cannot return, pass, store or capture `self`. A
  **`shared fn`** can: its `self` is `shared mutable` (a `shared view fn`'s is `shared`), and it
  is called on a receiver held that way or on a new object (see
  [Methods that hand on self](#methods-that-hand-on-self-shared-fn)).
- A method of the class body declared **without a body** (`view fn area() -> float;`) is
  **pure virtual**. A class with a pure virtual method that it does not implement is
  **abstract** and cannot be constructed; a subclass implements the method by overriding it
  (see [Pure virtual methods and abstract classes](#pure-virtual-methods-and-abstract-classes)).
- **`__init__` is the constructor.** It goes in the class's `impl` block, is called
  automatically when the object is created, and must assign every field. A class without
  one gets the default `__init__`, which takes the fields as arguments.
- A class may list the [traits](06-traits.md) it implements in its header, `class Dog
  extn Animal is Named { ... }`. A class with no fields and no methods has `;` in place
  of its body, `class NotFound extn IoError;` or `class B extn A is Raisable;`, and
  an empty body is an error ([A class without a body](#a-class-without-a-body)).
- A value with named fields but no vtable, inheritance or identity is a **struct**
  ([Structs](11-structs.md)): held in place like a tuple, with `impl` blocks for its methods.
- **`__deinit__` runs when the object is destroyed**, before what it holds is released: the
  class's own, then each superclass's ([Deinitializers](#deinitializers)).
- **`destroy` is the destructor.** Generated by the compiler and run automatically when the
  reference count drops to zero, it runs the `__deinit__`s, releases the object's fields and
  frees it. `destroy` is **final**: a class cannot define, override, or call it. The name is reserved: a method or
  `static fn` named `destroy`, in a class body or an `impl` block and whatever its signature,
  is `'destroy' is reserved
  for the compiler-generated destructor and cannot be declared in class 'A'` (and in a
  struct's `impl` block `... in struct 'P' (a struct has none)`). `__walk` is reserved the
  same way: the compiler-generated walk of a class's references, which freezing an object as
  `atomic` runs ([Concurrency](19-concurrency.md#atomic-objects)); a
  method or `static fn` named `__walk` is `'__walk' is reserved for the compiler-generated
  walk and cannot be declared in class 'C'`. So is `__parent`, the link to the superclass
  that a class arm of a `match` follows: `'__parent' is reserved for the compiler-generated
  superclass link and cannot be declared in class 'C'`. The three names are the compiler's
  in every type: no field, method or `static fn` of a class, a struct, an enum or a
  variant has one, and no trait requires one (`a trait cannot require '__walk': it is
  reserved for the compiler-generated walk`).
- **`__super__` is reserved** for the call of the superclass's constructor in an `__init__`.
  A method or `static fn` of the name, in a class body or any `impl` block, a struct's and an
  enum's too, is `'__super__' is reserved for the call of the superclass's constructor and
  cannot be declared in class 'C'` (a generic type's is reported once, of the type, not of
  each instance). A trait cannot require one (`a trait cannot require '__super__'`), and a
  free function of the name is `'__super__' is reserved for the call of a superclass's
  constructor and cannot be declared as a function`.

---

## Declaration

- The keyword is `class`, followed by an `UpperCamelCase` name. The body contains **field
  declarations** and **method declarations** in any order (the fields usually first); the
  default `__init__` takes the fields in the order they are declared.
- `self` is in scope inside every method. It is **never written in the parameter list**, and
  it cannot be assigned (`cannot assign to 'self'`) or name anything else: no declaration,
  `for` loop variable, `match` binding or destructuring target in a method's body can be
  called `self` (`'self' cannot be used as a variable name in method 'reset' of class
  'Counter'; it is the implicit receiver`). A lambda written in a method is a function of
  its own, whose parameters may take the name.
- Construct with `ClassName(args)`, the arguments of its `__init__`.
- After its name, type parameters and superclass, a class's header may end with `is` and the
  traits it implements, `class Dog extn Animal is Named & Cloneable { ... }` (see
  [Listing traits](06-traits.md#listing-traits-is)).

### A class without a body

A class with no fields and no methods has `;` in place of its body, and this is the only
way to write it: `class NotFound extn IoError;`, and `class Denied extn IoError is
Raisable;` with its list. An empty body is an error, and so is one that holds only
comments: `class NotFound extn IoError {}` is `class 'NotFound' has no fields or
methods: write 'class NotFound extn IoError;' without a body`, its advice the header as
written. A class without a body is a class like any other: it gets the default `__init__`,
which takes the superclass constructor's arguments ([The default
`__init__`](#the-default-__init__)), it may have `impl` blocks, and it may be `final`. A
struct always has a body, since it has at least one field (`struct 'S' has no fields: a
struct has at least one, in its body ('{ ... }'); only a class can be declared without
one`), and so does an enum. A trait with no methods and an `impl ... for` block that adds
none are written with `;` too ([Traits](06-traits.md#marker-traits)).

```pkn
import ::io;

class IoError {
  path: Str;
  code: int;
}

impl IoError {
  view fn message() -> Str { return self.path + ": error " + Str(self.code); }
}

class NotFound extn IoError is Raisable;
final class Denied extn IoError is Raisable;

impl Denied {
  view fn retry() -> bool { return False; }
}

fn open(path: Str) -> int ! NotFound | Denied {
  if path == "/root" { raise Denied(move path, 13); }
  raise NotFound(move path, 2);
}

fn main() -> int {
  match open("/tmp/x") {
    n: int { io::println(Str(n)); }
    ! e: NotFound { io::println("not found: " + e.message()); }
    ! d: Denied { io::println("denied: " + Str(d.retry())); }
  }
  match open("/root") {
    n: int { io::println(Str(n)); }
    ! e: NotFound { io::println("not found: " + e.message()); }
    ! d: Denied { io::println(d.message() + ", retry: " + Str(d.retry())); }
  }
  return 0;
}
```

Output:

```
not found: /tmp/x: error 2
/root: error 13, retry: False
```

---

## Fields

- Each field has a type annotation. Fields **do not have default values**: every field must be
  assigned inside `__init__`, or passed to the default one. An assignment in every arm of an
  exhaustive `match` counts ([Exhaustiveness and Control
  Flow](08-match.md#exhaustiveness-and-control-flow)).
- Field types may be builtins, `Str`, fixed-size arrays (`[T; n]`), other class types, enums,
  tuples, structs, optionals and function types; not a slice (`[T]`). A field holding an
  object follows the object it is part of: it is written through the owner of that object
  (or through `self` in a method that may change it) and read through a `shared` reference,
  so it takes no word of its own for the writes. A field whose object has several owners says so,
  `next: shared Node` or `next: shared mutable Node` ([Concurrency](19-concurrency.md)); a
  `shared mutable` field is the object's own form and keeps its writes through any object that
  holds it, a `shared` one is read-only by its declaration.
- A field whose type is qualified `weak` is a `shared` reference that owns nothing: it
  refers to its object without keeping it alive and reads as `None` once the object is
  gone; its type is `T?` for a class `T`. `parent: weak Node?` names a `shared` object and
  reads as a `shared Node?`, `parent: weak mutable Node?` a `shared mutable` one, read as a `shared
  mutable Node?`, and what is stored in it has exactly that form. It is the back link that
  breaks a reference cycle (see [Weak references](16-memory.md#weak-references)).

```pkn
class User {
  id: int;
  name: Str;
  scores: [int; 3];
}

impl User {
  fn __init__(id: int, name: Str) {
    self.id = id;
    self.name = move name;
    self.scores = [0; 3];
  }
}
```

### Every field before `self`

Until `__init__` has assigned every field of its class's body, on every path so far (an
optional field starts as `None`), `self` is only the place those fields are assigned in:

- A field assigned on every path so far can be read; one that may not be is an error:
  `field 'start' is read before it is assigned`. Calling the function a field holds
  (`self.f(1)` with `f: (int) -> int`) reads the field, and passes `self` nowhere. A write
  in a field's own storage, to an element of a fixed-size array (`self.a[0] = 5`) or a
  field of a struct (`self.p.x = 1`), reads nothing; the field is still to be assigned.
- Any other use of `self` is an error until every field is assigned: calling a method on it
  (a `view fn` too), passing it to a function or a constructor, storing, returning or
  comparing it, or a lambda capturing it: `'self' is used before every field is assigned:
  'start' is not assigned yet`. The method, an override of it in a subclass, or whatever
  `self` is given to could read a field that has no value yet. So a field that is to hold a
  lambda capturing `self` (a callback, best captured [weakly](14-function-types.md#captures))
  gets a placeholder first, or is optional, and the lambda is made once every field has a
  value.
- In a subclass, `__super__(...)` comes first and assigns the superclass's fields, and its
  arguments cannot use `self` at all (`'self' is used before every field is assigned:
  '__super__' has not run yet`).

A struct's `__init__` follows the same rules. Once every field is assigned, `self` is an
ordinary object.

While a class's `__init__` runs, the object is one of that class, as in C++, from the
point every field of the class's body has a value: a virtual method called by a
superclass's `__init__` runs the superclass's version, and the subclass's runs once the
subclass's own `__init__`, after `__super__(...)`, has assigned every field of its own.
Until then the object is still one of the superclass, also through a reference to it that
the superclass's `__init__` gave away (registering `self` with a parent, say): a method
called through it runs the superclass's version, and a `match` on it finds the superclass.
So nothing reaches an override, or a field of the subclass, before the subclass has given
its fields a value. (Dispatching to the subclass from the start, as Java does, would let an
override read such a field: here a field has no value until it is assigned.) A pure
virtual method called there has no implementation in the class being set up, and stops
the program: `call of the pure virtual method 'Shape.kind', which has no implementation`.

```pkn
import ::io;

class Animal {
  name: Str;
  greeting: Str;
  view fn sound() -> Str { return "..."; }
}

impl Animal {
  fn __init__(name: Str) {
    self.name = move name;
    self.greeting = "";
    self.greeting = self.name + " says " + self.sound();     // Animal's sound
  }
}

class Dog extn Animal {
  loud: bool;
  view fn sound() -> Str { return if self.loud then "WOOF" else "woof"; }
}

impl Dog {
  fn __init__(name: Str, loud: bool) {
    __super__(move name);
    self.loud = loud;
    io::println(self.greeting + ", then " + self.sound());   // Dog's sound
  }
}

fn main() -> int {
  let d = Dog("Rex", True);
  io::println(d.sound());
  return 0;
}
```

Output:

```
Rex says ..., then WOOF
WOOF
```

### Private fields and methods

A field or method whose name starts with two underscores is **private to its class**: it can
be read, assigned or called only from the class's own methods (the ones in its body, in its
`impl` blocks and in its trait impls), and nowhere else: not from a subclass, not from a free
function or another class in the same module, not from an importer. `__init__` and `__super__`
keep their special meaning. The default `__init__` still takes every field in order, private
ones included, since a constructor is the class's own code:

```pkn
import ::io;

class Counter {
  __count: int;
  step: int;

  fn tick() { self.__bump(self.step); }          // its own private method
  view fn value() -> int { return self.__count; }
  fn __bump(by: int) { self.__count = self.__count + by; }
}

fn main() -> int {
  let c = Counter(0, 2);                           // the private field is a constructor argument
  c.tick();
  c.tick();
  io::println(Str(c.value()) + " " + Str(c.step));
  return 0;
}
```

Output:

```
4 2
```

`c.__count` or `c.__bump(1)` in `main`, or in a method of another class, is an error:
`'__count' is private to 'Counter': it is reachable only from its own methods`. The same
holds in a subclass: `self.__count` inside `class Sub extn Counter` is rejected. A
subclass cannot declare a field of the same name either, private or not: `field '__count'
in class 'Sub' shadows a field in superclass 'Counter'`.

A field or method whose name starts with **one** underscore (`_cache`, `_rebuild()`, `static fn
_make()`) is **private to its module** instead: every function and class of the module that
declares the class reaches it, a subclass and a free function included, and an importer does
not (`'_cache' of 'Counter' is private to module 'm'`). A public field or a public method whose
type or signature names a module-private class (`fn make() -> _Node`) is rejected in the
declaring module, because an importer would receive a value it cannot name; see
[Modules](15-modules.md#private-to-the-module).

An initializer written `___init__` (three underscores) is **private to the module**. It is
the class's `__init__` in every other way (the one initializer, in an `impl` block, what a
subclass's `__super__` calls), but `Counter(...)`, and `__super__(...)` into it from a
subclass, are allowed only in the module that declares the class: its functions, its other
types' methods, and its templates wherever they are instantiated. An importer gets
`'m::Counter' cannot be constructed here: its initializer '___init__' is private to module
'm'` (`cannot be extended here` from a subclass), and makes one through a function the module
provides, as `io::open` and `io::stdin` make an `io::File`.
Privacy does not hide a field from what the compiler generates: a struct's `toString` and
`==` include its private fields ([Structs](11-structs.md)). The rules are in
[the visibility design](../design/visibility.md).

### The default `__init__`

A class that declares no `__init__` gets one. It takes one argument per field, in the order
the fields are declared, and stores each. A subclass's takes the superclass constructor's
arguments first, those of its `__init__` (written or default), and passes them to
`__super__`:

```pkn
import ::io;

class Point {
  x: int;
  y: int;
}

class Named extn Point {
  name: Str;
}

fn main() -> int {
  let p = Point(1, 2);        // x = 1, y = 2
  let n = Named(3, 4, "n");   // Point's x and y, then name
  io::println(Str(p.x + p.y) + " " + n.name + Str(n.y));
  return 0;
}
```

Output:

```
3 n4
```

Every field is an argument; `Point()` does not leave them unset:

```pkn
class Point {
  x: int;
  y: int;
}

fn main() -> int {
  let p = Point(1);
  return p.x;
}
```

Error:

```
function 'Point' expects 2 argument(s), got 1 (it has no '__init__', so it takes x: int, y: int)
```

- A class with no fields, and no superclass with any, is built with no arguments: `Empty()`.
- A subclass's names the superclass constructor's arguments as it declares them: `Named(3,
  4)` is `function 'Named' expects 3 argument(s), got 2 (it has no '__init__', so it takes
  x: int, y: int, name: Str)`, and one a field of the subclass also names gets a `_` (`x_:
  int`). An imported superclass's are `arg1`, `arg2`, ... unless one of them is `view` or
  `inout`: its module records no other names.
- A generic class's infers its type arguments from the fields: with `class Box<T> { v: T; }`,
  `Box(3)` is a `Box<int>` (see [Generics](13-generics.md)).
- Writing an `__init__` replaces the default one.

---

## Methods

Every method declared inside a class is **virtual**: dispatched through the vtable.

There is **no method overloading**: each method name must be unique within a class.
This also means a class has **exactly one `__init__`**; multiple constructors with
different parameter lists are not supported.

### Methods that hand on self

A method's `self` is a borrow of its receiver. A `shared fn` (`shared fn name(...)`, in the
class body or an `impl` block) has a `shared mutable` `self`, and a `shared view fn` a
`shared` one, which the body may return, pass, store or capture like any `shared`
reference ([Methods that hand on self: `shared fn`](#methods-that-hand-on-self-shared-fn)).

- It is called on a receiver of exactly that form, or a temporary: `'add' is a 'shared
  fn', which takes its receiver as a 'shared mutable Counter'; 'u' is a 'mutable Counter': declare
  it 'shared mutable Counter'`, and for `self` in a method that is not one, `'self' is
  borrowed in 'reset': make it a 'shared fn' too`.
- An override is a `shared fn` exactly when the method it overrides is (`override of
  'bump' must be a 'shared fn', like the method it overrides: ...`), and a trait's `shared
  fn` requirement is met by a `shared fn`.
- `__init__` is not one (`'__init__' cannot be a 'shared fn': the new object is the
  constructor's result, held as its caller declares`), nor a struct's method (`a struct's
  method cannot be a 'shared fn': its 'self' is the receiver's storage, a value, which is
  never shared`), nor a free function (`only a method can be a 'shared fn': 'free' is a
  free function, with no 'self'`).
- It gets no warning to make it a `view fn`: a `shared view fn` takes a `shared` receiver,
  not a `shared mutable` one.
- A module's `shared fn` markers are part of its interface, from source or from a `.pkm`.

### Methods that don't change self

A method may change `self`. One that does not is written `view fn`, like `report` in
`Account` above, and `self` is read-only in its body: through `self` it cannot

- assign a field or an element (`self.n = 1`, `self.xs[0] = 1`);
- call a method that is not a `view fn` (`self.tick()`, `self.child.tick()`), an
  [`atomic fn`](19-concurrency.md#the-cells-change) included, or lend one of its `atomic`
  cells to a `view` parameter, whose operations write it;
- pass `self`'s fields to an `inout` parameter (`bump(self.n)`) or name one with an
  `inout` local;
- pass `self` or its fields to a parameter that is not `view`, or store `self` or a
  reference reached through it ([A `view` stays a
  `view`](03-functions.md#a-view-of-a-reference-stays-a-view)); a `weak` local
  may name a reference reached through `self`, since it takes none, and what it
  reads is a `view` as well ([Weak references](16-memory.md#weak-references)).

Each is an error that names the method: `'self' is read-only in 'view fn value'; 'tick' is
not a 'view fn'`. Other objects can change as usual. In every other method `self` is
written through (`__init__` builds it), and so is what its fields hold: `self.child.tick()` and
`self.child.n = 1` are fine in a method that may change `self`.

Part of `self` that is an object, string or optional, or an array or tuple holding one,
is a `view` in a `view fn`, so the method returns it as one, `-> view T`
([Borrowed results](03-functions.md#borrowed-results)), and its caller cannot
change it. `view fn name() -> Str { return self.name; }` is an error: `'self' is read-only
in 'view fn name', so part of it can only be returned as a 'view': write '-> view Str'`. A
field of a value type, or an array or tuple of them, is returned as a copy (`view fn
count() -> int`, `view fn bounds() -> (int, int)`). An override of a
method that returns a copy, such as `toString`, returns a new value instead. A method that
is not a `view fn` may return part of `self` for its caller to change.

Only a `view fn` can be called on a `shared` object, held by a variable, a
parameter or a field alike (`'c' is immutable (a 'shared Counter'; write 'shared mutable
Counter' to change it); 'increment' is not a 'view fn'`), or on a `view`, a parameter or a
local ([`view`: read-only](03-functions.md#view-read-only)): `'c' is a 'view' parameter;
'increment' is not a 'view fn'`. The builtin methods that only read are `view fn`s:
`toString`, `equals`, `len`; `concat` is not, so it needs the string's owner or a `shared
mutable Str`. `let` is about the
variable, not the object: a `let` local cannot be reassigned, and whether a method may
change what it holds is its type's ([Variables](02-basics.md#variables--declarations)).

- `__init__` cannot be a `view fn`: it sets up `self`.
- An override keeps the marker of the method it overrides, both ways:
  `override of 'toString' must be a 'view fn', like the method it overrides`, and
  `override of 'tick' cannot be a 'view fn': the method it overrides may change 'self'`.
  So an override of `toString` or `equals` is a `view fn`.
- Only a method can be one: `only a method can be a 'view fn': 'f' is a free function,
  with no 'self'`.
- A module's `view fn` markers are part of its interface, whether it is imported from
  source or from a `.pkm` file.

A method that never changes `self` but is not a `view fn` gets a warning, so that `view`
parameters can call it: `'value' never changes 'self': make it a 'view fn' so 'view'
parameters can call it`. A method counts as changing `self` when it does one of the
things a `view fn` cannot (returning part of `self` for its caller to change is one), or
calls on `self` a method that does; a method with an
override that changes `self` gets no warning, and neither does its override. Nor does a
method that meets a requirement of a trait that is not a `view fn`, which decides its
marker ([Traits](06-traits.md#declaring-and-implementing)), nor one that calls it on
`self`. A method of a
generic class or struct is one declaration for all its instances, and gets the warning,
once, only when it could be a `view fn` in each of them, whatever its type arguments: `fn
get() -> T { return self.v; }` gets none, since a copy of a type argument's value is a
`view fn`'s to hand out only while the argument is a value (`int`): one that is not
Copyable is never copied (a `Box<Str>`'s `get` is `cannot copy 'self.v'`), and a `shared`
reference could be changed through the copy; nor does one that keeps part of `self`
holding a type argument in a local, an array or a tuple (`let x = self.v;`, `[self.v]`,
`(self.v, 1)`), nor a method that calls either on `self`. So it is in a module that makes
only a `Box<int>`, whose importers may make other instances. The warning is
not given while the program has errors.

### `impl` Blocks

An `impl` block adds methods to a class of the same module, outside its declaration.
Its methods are **statically dispatched**: called directly, not through the vtable. A
class may have several `impl` blocks, and its subclasses inherit their methods.
`impl` is a word only where a declaration starts: anywhere else it is an ordinary
name (`fn impl()`, `let impl = 1`), and so is `implement`.

```pkn
class Point {
  x: int;
  y: int;
}

impl Point {
  fn __init__(x: int, y: int) { self.x = x; self.y = y; }
  static fn origin() -> Point { return Point(0, 0); }      // Point::origin()
  view fn lengthSquared() -> int { return self.x * self.x + self.y * self.y; }
  fn shift(d: int) { self.x = self.x + d; self.y = self.y + d; }
}

fn main() -> int {
  let p = Point::origin();
  p.shift(3);
  return p.lengthSquared();   // 18
}
```

- `fn` and `view fn` methods follow the same rules as those of the class body, and the
  two can call each other.
- A `static fn` has no `self`. It is called as `Type::name(...)`, or `mod::Type::name(...)`
  from a module that imports it; one of a generic class is called on an instantiation,
  `Box<int>::of(1)`, whose arguments may be inferred, `Box::of(1)` (see
  [Generics](13-generics.md)).
- No method may reuse a name that the class or one of its superclasses already has, and
  a subclass cannot override an `impl` method (`method 'g' of 'A' is declared in an 'impl'
  block and cannot be overridden`). `equals` and `toString` are the exception: in a block
  of a class that does not write them in its body, `impl C { ... }`, `impl Equatable for
  C { ... }` or `impl Showable for C { ... }`, they override the superclass's, as the
  body's would, and a subclass may override them in turn.
- A method of an `impl` block, and a `static fn`, may have type parameters of its own:
  `view fn measured<U>(unit: view U, ...)`, called as `s.measured("m2", ...)` or
  `s.measured<Str>("m2", ...)`. A class body's method may not: it is virtual, and a generic
  method has no vtable slot (see [Generic Methods](13-generics.md#generic-methods)).
- `__init__` goes in an `impl` block, not the class body: it is the class's constructor, 
  not a virtual method, and a class has one.
- An `impl` block can only add to a class of its own module; built-in types and enums
  cannot have one. A generic class's names its type parameters: `impl Box<T> { … }`
  (see [Generics](13-generics.md)).

---

### Deinitializers

`fn __deinit__() { ... }` in a class body (or in an `impl` block of the class) is the
class's deinitializer. It is a plain `fn` with no parameters, no result and a body: not
`static`, `view`, `shared` or `async`, and with no type parameters of its own:
`fn __deinit__<T>()` is a syntax error (`'__deinit__' cannot have type parameters of its
own: it runs when its object or value is destroyed, and no call gives it type arguments`).

When the last reference to an object goes, the generated `destroy` of the object's class
runs the class's own `__deinit__`, then the `__deinit__` of each superclass that declares
one, from the nearest up, and only then releases the fields. So every field, inherited ones
too, is alive in every `__deinit__`, and a superclass's runs on an object whose subclass has
already run its own. Like `__init__`, a `__deinit__` is its class's own: it has no vtable
slot, a subclass does not override it, and declaring none costs nothing.

It runs on the thread that drops the last reference. A `weak` reference to the object reads
`None` from the moment its count reaches zero, in `__deinit__` too. A panic in it aborts the
program, as any panic does, and the objects of a leaked reference cycle are never destroyed,
so theirs never runs.

A `__deinit__` is the program's code, and runs as any of it does: the object can be lent
(to a `view` parameter, and to `==` and `io::println` where the rule below lets its `equals`
and `toString` run), and an object the code drops is
destroyed where it is dropped, not once the object being destroyed is done.

An assignment lets go of the value it replaces after the new one is in its place: in an
object's field, in what an `inout` parameter, an `inout` local, an `inout` result or a
struct method's `self` names, in an element of a slice and in an `inout` arm's write-back,
for a reference and for a value held in memory (a buffer, a struct, a tuple, an array, an
optional, a result, a function value) alike. So a `__deinit__` that the old value's end
runs, and that reads or assigns the place through another reference to what holds it,
finds the new value there, and what it assigns stays: `h.r = None` lets go of the object
`h.r` held once `h.r` is None, and a `__deinit__` of that object that writes `self.h.r =
Res(self.h, 2)` leaves the new object in `h.r`.

It runs wherever the object's last reference goes, inside a `lock` block too, by no call
the block writes. So a `__deinit__` is held to a block's rule
([What a `lock` block calls](19-concurrency.md#what-a-lock-block-calls)): it takes no lock
(`a '__deinit__' cannot take a lock: it may run in a 'lock' block`), runs no `parallel for`
(`a '__deinit__' cannot run a 'parallel for': it may run in a 'lock' block`), and calls no
function that may wait or that the compiler cannot resolve (`'record' may wait (it takes a
lock, through 'bump'); a '__deinit__' cannot call it (it may run in a 'lock' block)`;
`'self.onClose' may run code that takes a lock; a '__deinit__' calls only functions it can
resolve (it may run in a 'lock' block)`).

In a module that others import, an importer's class may override a method of the class's
body, and `toString` and `equals`, which every class has. The `__deinit__` of a class that
is not `final` calls none of them on such an object, by name or through `Str(self)`,
`io::println(self)` or `==`: `'Shape.area' may run code that takes a lock (a class derived
from 'Shape' may override it; a 'final class Shape' has none)`. A method of an `impl` block
is called as it is, and in a program's main module so is every method, where the compiler
follows each override. What a `__deinit__` itself lets go of is held to the same rule, so
no object's end waits.

The object cannot be kept: `self` is borrowed as in any method that is not a `shared fn`, so
it is not stored, returned, passed by value or captured, a `shared fn` is not called on it
(`'share' is a 'shared fn', which takes its receiver as a 'shared mutable Node'; 'self' is
borrowed in '__deinit__', where the object is being destroyed`), and a field is not moved
out of it. Should a reference to the object remain when its `__deinit__`s are done, the
program stops (`an object was kept by its '__deinit__'`). `await` is an error there (`'await' cannot be used in '__deinit__': an object is
destroyed where its last reference goes, which waits for no task`), and so is a call by name
(`'__deinit__' cannot be called directly; it runs when the object is destroyed`).

A `__deinit__` sees the whole object, so no field leaves by `move` an object that runs one:
`let n = move c.name;` on an owned `c` is `cannot move 'c.name' out of 'c': a 'C' has a
'__deinit__', which runs on the whole object; write 'mem::replace(c.name, v)'`, and so it is
when a superclass has one or a class the module derives from `C` does
([Memory](16-memory.md#ownership-transfers)).

Every class implements the built-in trait `Deinitializable`
([Traits](06-traits.md#deinitializable)). A struct declares a `__deinit__` too, which runs
where a value of it is destroyed
([Structs](11-structs.md#running-code-when-a-value-is-destroyed-__deinit__)); an enum has
none. A generic class's goes in a block of every instance, `impl Box<T>`, not in a
conditional one (`'__deinit__' cannot be in a conditional 'impl' block: every 'Box<T>' is
destroyed the same way; declare it in 'impl Box<T>'`).

## Inheritance

- Inheritance is declared with `extn`: `class Derived extn Base { … }`, the
  superclass before the `is` list (`class Dog extn Animal is Named { … }`). The
  superclass may be an instance of a generic class, `class IntBox extn Box<int> { … }`
  ([Generic superclasses](13-generics.md#generic-superclasses)).
- A class may extend at most one base (no multiple inheritance).
- An `__init__` that a derived class writes **must call `__super__(args…)` as its first
  statement**, also when the base's takes no arguments. Only when the base's constructor is the
  default one of a class with no fields, and so are its superclasses', may `__super__()` be left
  out: it does nothing. A derived class without an `__init__` gets the default one, which
  calls `__super__` for it.
- `__super__(…)` may only be called inside `__init__`, and only once, as its first statement.
  It assigns the base's fields, which only the first statement finds unassigned: a second
  call, after the first or under an `if` or a loop, or one after another statement, is an
  error (`'__super__' may be called only once, as the first statement of '__init__'`).
- A method with the same name as a base method is an **override**. The override must have the
  same parameter and return types, and keep each parameter's mode (`view`, `inout`; see
  [Parameter modes](03-functions.md#parameter-modes-view-and-inout)) and the `view fn`
  marker.

### Three-Level Inheritance

```pkn
class Vehicle {
  speed: int;
  fn kind() -> Str    { return "vehicle"; }
}

impl Vehicle {
  fn __init__(s: int) { self.speed = s; }
}

class Car extn Vehicle {            // the default __init__(s: int) calls __super__(s)
  fn kind() -> Str    { return "car"; }
}

class SportsCar extn Car {
  boost: int;
  fn kind() -> Str    { return "sports car"; }
  fn topSpeed() -> int { return self.speed + self.boost; }
}

impl SportsCar {
  fn __init__(s: int, b: int) {
    __super__(s);
    self.boost = b;
  }
}
```

### Pure virtual methods and abstract classes

- A method of a class body whose signature ends with `;` instead of a body (`fn area() ->
  float;`, `view fn name() -> Str;`, with parameters as usual) is **pure virtual**: it has a
  vtable slot and no definition. There is no keyword for it. Only a class body's method can
  be one: a free function, an `impl` block's method or `static fn`, and so a struct's
  method, written that way is a syntax error (`function 'f' has no body: only a method in a
  class body can end its signature with ';' (a pure virtual method)`; in an `impl` block
  `'f' in an 'impl' block has no body: an 'impl' block's methods are called directly, so
  only a method in a class body can end its signature with ';' (a pure virtual method)`, or
  `'f' has no body: a 'static fn' needs one`). `__init__` is not a virtual method and goes
  in an `impl` block with its body (`'__init__' has no body: an initializer needs one`),
  and `destroy` cannot be written at all (`'destroy' is reserved for the compiler-generated
  destructor and cannot be declared`), nor `__walk`, the walk the compiler generates
  (`'__walk' is reserved for the compiler-generated walk and cannot be declared`), nor
  `__parent`, the link to the superclass (`'__parent' is reserved for the
  compiler-generated superclass link and cannot be declared`).
- A class is **abstract** when a slot of its vtable is pure virtual: declared without a body
  in the class or a superclass, and implemented by none of them. Abstractness is never
  declared; the compiler works it out from the vtable. A subclass implements a pure virtual
  method by overriding it with a body, under the usual rules of an override (the same
  parameter and result types, modes and `view fn` marker). A subclass that implements every
  one it inherits is concrete; one that leaves some unimplemented is abstract too, which is
  allowed.
- An abstract class cannot be constructed, anywhere a value can be written (a local, an
  argument, a `return`, an array literal, a field's assignment, a lambda's body, a generic
  function's code): `cannot instantiate abstract class 'Square': 'Shape.area' has no
  implementation`, naming every missing implementation by the class that declares the
  method pure. Its name is no function value either, as no constructor is (`'Shape' is a
  constructor, not a function value, and its class is abstract: it cannot be
  instantiated`).
- Otherwise an abstract class is an ordinary class: the type of variables, parameters,
  results, fields, arrays (`[Shape; 3]`, `view [Shape]`), optionals (`Shape?`) and type
  arguments (`Box<Shape>`), and a subtype of `Obj`. It may have fields, an `__init__`, which
  its subclasses run with `__super__(...)` (or the default one), `impl` methods and `static
  fn`s.
- A call of a pure virtual method is always dispatched through the vtable, `self.area()`
  in an `impl` method of the declaring class included, so it runs the object's class's
  implementation.
- While a class's `__init__` runs, the object is one of that class
  ([Every field before `self`](#every-field-before-self)): a superclass's `__init__` that
  calls a virtual method runs the superclass's implementation, and one that calls a pure
  virtual method its class does not implement stops the program (`call of the pure virtual
  method 'Shape.kind', which has no implementation`). The subclass's implementation runs
  once the subclass's own `__init__` has assigned its fields after `__super__(...)`.
  Java's rule, the subclass's implementation from the start, would run it before the
  subclass has assigned its fields, which have no default values, so it could read one
  with no value.
- An override cannot make an implemented method pure virtual again: `method 'area' of class
  'Tile' has no body, but its superclass 'Square' implements it: an implemented method
  cannot become pure virtual again`. A pure virtual method may be declared pure again in a
  subclass (with the same signature); it stays unimplemented.
- A `match` arm may name an abstract class: `s: Shape { ... }` matches an object of any
  subclass of `Shape` ([Match](08-match.md#subclasses-and-arm-order)).
- A generic class's pure virtual methods follow the same rules in each instantiation: a
  class that extends an instance implements them (`class Square extn Shape<int> { ... }`),
  and a generic class does for each of its instances (`class Twice<T> extn Shape<T> { ...
  }`; [Generic superclasses](13-generics.md#generic-superclasses)). A generic class can
  implement a non-generic class's pure virtual methods (`class Wrap<T> extn Shape { ...
  }`).
- A module's pure virtual methods are part of its interface, from its source or its `.pkm`
  file; an importer works out which of its classes are abstract itself. A subclass in
  another module is concrete once it implements them.
- A pure virtual method gets no `never changes 'self'` warning: whether it does is up to
  its implementations. Make it a `view fn` when none of them should.

An `impl` method that calls a pure virtual method, and a superclass's `__init__` that calls
a virtual one:

```pkn
import ::io;

class Shape {
  label: Str;
  view fn kind() -> Str { return "shape"; }
  view fn area() -> float;
}

impl Shape {
  fn __init__() {
    self.label = "";
    self.label = "made as a " + self.kind();            // Shape's kind: a Shape so far
  }
  view fn report() -> Str {
    return self.label + ", now a " + self.kind() + " of area " + Str(self.area());
  }
}

class Square extn Shape {
  side: float;
  view fn kind() -> Str { return "square"; }
  view fn area() -> float { return self.side * self.side; }
}

impl Square {
  fn __init__(side: float) {
    __super__();
    self.side = side;
  }
}

fn main() -> int {
  let s: Shape = Square(3.0);
  io::println(s.report());
  return 0;
}
```

Output:

```
made as a shape, now a square of area 9
```

---

### Final classes

`final class Name { ... }` declares a class that no class extends:

```pkn
final class Token {
  text: Str;
}

fn text(t: Token) -> Str {
  return move t.text;     // nothing but a Token is a Token
}

fn main() -> int {
  return text(Token("if")).len() - 2;
}
```

- A class that names a final one as its superclass is an error (`cannot inherit from
  'Token': class is final`), in the module that declares it and in every module that
  imports it: the module's interface says the class is final. `Str` is final.
- `final` goes before `class` only (`expected 'class' after 'final': only a class can be
  'final' (one no class extends)`): a struct and an enum have no subclasses, and a method of
  an `impl` block is never overridden as it is. `final` is a keyword, so it names nothing
  else.
- An instance of a generic class is extended like any class (`class IntBox extn
  Box<int>`, [Generic superclasses](13-generics.md#generic-superclasses)); `final class
  Box<T>` makes every instance of it final (`cannot inherit from 'Box<int>': class is
  final`). The standard library's generic classes are final.

What it buys is what the compiler knows of an object whose type is the class: it is of
exactly that class.

- **A field can leave it by `move`.** A `__deinit__` runs on the whole object, so a field
  leaves only an object that can run none ([Memory](16-memory.md#ownership-transfers)). In a
  module that others import, a class that is not final may be derived from elsewhere, with a
  `__deinit__`, and `move c.name` is refused; a final class's own chain is all there is.
- **A virtual call on it is resolved**, and what destroying it runs is known, so a
  `parallel for` body may call its methods and let go of it
  ([Concurrency](19-concurrency.md)).
- A program's main module is imported by none: it knows every class derived from its own,
  final or not.

## The `Obj` Root

Every class transitively extends `Obj`. It is the root of the hierarchy and nothing else:
every `Obj` value is an object of a class (or a `Str`), `Obj()` is an error (`cannot make an
'Obj': it is the root of the class hierarchy, and every object is one of a class`), and
`None` is not an `Obj` but the absent value of an optional, `Obj?` included. `Obj` defines:

| Slot       | Signature                            | Default                      |
|------------|--------------------------------------|------------------------------|
| `toString` | `view fn toString() -> Str`          | Returns `Object@<address>` (a per-class name is planned) |
| `equals`   | `view fn equals(other: Obj) -> bool` | Identity (pointer) comparison |
| `destroy`  | (compiler-generated)                 | Frees the object             |
| `__walk`   | (compiler-generated)                 | Freezes what the object holds when it is made `atomic` ([Concurrency](19-concurrency.md#atomic-objects)) |
| `__parent` | (compiler-generated)                 | Links the class to its superclass, for a class arm of a `match` ([Checking the class at run time](#checking-the-class-at-run-time)) |

Override `toString` and `equals` in your class to customise behaviour. `destroy`, `__walk`
and `__parent` are generated by the compiler and are final: none can be declared,
overridden or called.

The `==` and `!=` operators are defined in terms of `equals`: `a == b` evaluates `a.equals(b)`
and `a != b` its negation, dispatched through the vtable. So overriding `equals` also changes how
`==`/`!=` behave for your class. Through `Obj`, every class implements the built-in traits
`Showable` and `Equatable` ([Traits](06-traits.md#equatable)).

---

## Subtyping

- `Derived <: Base` whenever `class Derived extn Base`.
- A `Derived` instance may be stored in a variable of type `Base` or `Obj`.
- `[Derived; n]` is **not** a `[Base; n]`, and a `view [Base]` parameter does not take one
  (an array's element type is exact).

```pkn
a: Animal = Dog();   // Dog stored as Animal — valid
```

---

## Generics

A class may take type parameters (`class Box<T> { v: T; … }`) and is then used
as `Box<int>`, `Box<Str>`, `Box<Box<int>>`, each of which is an ordinary class
created for that argument list. See [Generics](13-generics.md).

---

## Semantic Checks

| Error | Trigger |
|-------|---------|
| Class name taken | The class is named like a builtin class (`class Str`) or type (`class int`), an enum, or another class — a class name is also its constructor, so top-level names are shared (see [Builtin Names Are Reserved](02-basics.md#builtin-names-are-reserved)) |
| Field named like a type | `class C { u8: int; }`, a field named like a builtin type, a class or another type, whether or not the class writes its `__init__`: `'u8' is a type name and cannot be used as a field name`, at the field (see [Builtin Names Are Reserved](02-basics.md#builtin-names-are-reserved)) |
| Missing field init in `__init__` | `__init__` exits with an uninitialised field on some path |
| Field read before it is assigned | `self.count = self.start;` in `__init__` before `self.start` is assigned on every path: `field 'start' is read before it is assigned` |
| `self` used before every field is assigned | A method called on `self`, `self` passed, stored, returned or captured in `__init__` before every field is assigned, or in `__super__(...)`'s arguments: `'self' is used before every field is assigned: 'start' is not assigned yet` |
| `__init__` with a result type | `fn __init__() -> Str`: `'__init__' cannot have a result type: it sets up 'self' and returns nothing` |
| `__deinit__` declared otherwise | One with a parameter, a result type, no body, or declared `static`, `view`, `shared` or `async`; one in a conditional `impl` block of a generic class; a trait's requirement (`a trait cannot require '__deinit__'`): `'__deinit__' takes no parameters ('fn __deinit__() { ... }' runs when the object is destroyed)`; one with type parameters of its own, `fn __deinit__<T>()` (a syntax error): `'__deinit__' cannot have type parameters of its own: it runs when its object or value is destroyed, and no call gives it type arguments` (see [Deinitializers](#deinitializers)) |
| `__deinit__` called or waiting | `x.__deinit__()`: `'__deinit__' cannot be called directly; it runs when the object is destroyed`; an `await` in its body; a `lock` block, a `parallel for`, or a call that a `lock` block cannot make: `a '__deinit__' cannot take a lock: it may run in a 'lock' block` |
| A field moved out of an object that runs a `__deinit__` | `move c.name` where `c`'s class, a superclass, or a class the module derives from it declares one: `cannot move 'c.name' out of 'c': a 'C' has a '__deinit__', which runs on the whole object; write 'mem::replace(c.name, v)'` |
| A field moved out of an object another module may extend | In a module that others import, `move c.name` where `c`'s class is not final: `cannot move 'c.name' out of 'c': a class another module derives from 'Open' may declare a '__deinit__', which runs on the whole object; declare 'Open' a 'final class', or write 'mem::replace(c.name, v)'` |
| Extending a final class | `class Sub extn Token` for a `final class Token`, or `extn Str`: `cannot inherit from 'Token': class is final` |
| `final` before anything but `class` | `final struct S`, `final fn f()`: `expected 'class' after 'final': only a class can be 'final' (one no class extends)` |
| Default `__init__` arguments | A class without an `__init__` is constructed with other than its superclass constructor's arguments followed by its fields (`Point()` for `class Point { x: int; }`) |
| `__super__(…)` missing | A derived `__init__` whose base has one (other than the default one of a class with no fields) does not begin with `__super__(…)`: `'__init__' in class 'Dog' must call '__super__' as its first statement because its superclass 'Animal' has an '__init__'` |
| `__super__(…)` twice or not first | A `__super__(…)` call that is not the first statement of `__init__`: a second one, after the first or under an `if` or a loop, or one after another statement: `'__super__' may be called only once, as the first statement of '__init__'`, at the call |
| `__super__(…)` outside `__init__` | `__super__(…)` called in any method other than `__init__` |
| Direct call to `destroy` | User code calls `obj.destroy()` explicitly |
| `weak` field of the wrong type | `f: weak Node;` (not optional) or `f: weak int?;` (not a class): `'weak' field 'f' of class 'C' must be optional ...` / `... has type 'int?'; a weak reference is an optional class type` |
| `weak` field passed `inout` | `f(obj.parent)` where `parent` is `weak` and the parameter is `inout`: a weak reference is not a place a strong reference could be written to |
| Store of another form in a `weak` field | A `weak` field takes a `shared T` and a `weak mutable` one a `shared mutable T` (or `None`), assigned or passed to the generated `__init__`: `cannot store 'a' (a 'mutable Node') in field 'tail', a 'weak mutable Node?': a 'weak mutable' reference names a 'shared mutable' object; declare 'a' 'shared mutable Node'`, `cannot pass 'b' (a 'shared Node') to parameter 'tail' of 'Node', a 'weak mutable' field's: ...`; for `self` in a plain method, `...; a 'shared fn' has a 'shared mutable' 'self'` |
| `weak` before the field's name | `weak parent: Node?;`, the spelling of earlier releases: `'weak' goes after the colon, before the type: write 'parent: weak Node?' (a weak reference names a 'shared' object, 'weak mutable' a 'shared mutable' one)` |
| A qualifier after `weak` but `mutable` | `parent: weak shared Node?;`: `'weak' takes 'mutable' or nothing: 'weak Node?' names a 'shared' object, 'weak mutable Node?' a 'shared mutable' one` |
| Override of `destroy` | A class declares its own `fn destroy()` or `static fn destroy()`, in its body or an `impl` block, with any signature (never checked as an override of `Obj`'s): `'destroy' is reserved for the compiler-generated destructor and cannot be declared in class 'A'` |
| Declaration of `__walk` | A class, a struct or an enum declares a field, method or `static fn` named `__walk`, in its body or an `impl` block, or a variant a field of the name: `'__walk' is reserved for the compiler-generated walk and cannot be declared in class 'C'` (the walk freezes what an `atomic` object holds, [Concurrency](19-concurrency.md#atomic-objects)) |
| Declaration of `__super__` | A method or `static fn` named `__super__`, in a class body or an `impl` block of a class, a struct or an enum: `'__super__' is reserved for the call of the superclass's constructor and cannot be declared in class 'C'`; a trait's requirement: `a trait cannot require '__super__'`; a free function: `'__super__' is reserved for the call of a superclass's constructor and cannot be declared as a function` |
| Declaration of `__parent` | A class, a struct or an enum declares a field, method or `static fn` named `__parent`, or a variant a field of the name: `'__parent' is reserved for the compiler-generated superclass link and cannot be declared in class 'C'` (`destroy` is reserved the same way: `... in struct 'P' (a struct has none)`) |
| Override signature mismatch | Override has a different parameter or return type than the base method |
| Constructing an abstract class | `Shape()` where a pure virtual method of `Shape` has no implementation: `cannot instantiate abstract class 'Shape': 'Shape.area' has no implementation` |
| Pure virtual over an implementation | A subclass declares without a body a method its superclass implements |
| Bodiless function outside a class body | `fn f();` at the top level: `function 'f' has no body: ...`; in an `impl` block: `'f' in an 'impl' block has no body: ...`, `'f' has no body: a 'static fn' needs one` or `'__init__' has no body: an initializer needs one` (syntax errors) |
| Override changes a parameter mode | Override drops, adds or changes a parameter's `view` / `inout` |
| Override changes `view fn` | Override of a `view fn` is not one, or an override of another method is one |
| `view fn __init__` or a free `view fn` | `__init__` sets up `self`; a free function has no `self` |
| `self` handed on by a method that is not a `shared fn` | Returned, passed to a plain parameter, stored or captured: a method borrows its receiver |
| `shared fn` called on another receiver | The receiver is not held in the method's form (`shared mutable`, or `shared` for a `shared view fn`) and is not a temporary |
| Override changes `shared fn` | An override is a `shared fn` exactly when the method it overrides is |
| `shared fn` on `__init__`, a struct's method or a free function | The new object is the constructor's; a struct's `self` is a value; a free function has no `self` |
| `self` changed in a `view fn` | A `view fn` assigns `self`'s fields or elements, calls a method on `self` that is not a `view fn`, passes them to `inout`, or passes on or stores a reference reached through `self` |
| Multiple bases | More than one superclass (`class C extn A, B`, a syntax error) |
| Superclass after the `is` list | `class B is Named extn A`: `a class names its superclass before its 'is' list: write 'extn A' before 'is'` (a syntax error) |
| Superclass that is not a class | `class A extn S` with `S` a struct, an enum, a builtin type, a function, a generic struct, enum or function named without type arguments or a generic class's own type parameter: `superclass 'S' of class 'A' is a struct, not a class` (`is a generic struct, not a class`, and so on); a generic class named without type arguments: `superclass 'GC' of class 'H' is a generic class: write its type arguments, as in 'extn GC<U>'`; a trait: `superclass 'T' of class 'C' is a trait, not a class: a class implements a trait with 'impl T for C { ... }'`; a name that is none of these: `superclass 'Nope' of class 'A' is not defined`. The class is still declared, without the superclass: where it, or a subclass of it, is given for another class, one that can have subclasses (`x: Animal = A()`, an argument, a return value, an array element), the mismatch is not reported again. One it could not have kept its superclass for still is: given for a type that is not a class or for a final one (`s: Str = A()`), the other way round (`a: A = Animal()`), or an `A?` given for a class. A superclass of a module whose import failed (`class P extn m::Dog`) is a follow-on of the import's error, and so are those mismatches of `P` |
| `self` in parameter list | Writing `self` as an explicit method parameter |
| Private member used outside its class | `c.__count`, `c.__bump()`, `self.__count` in a subclass, or in a free function: `'__count' is private to 'Counter': it is reachable only from its own methods` |
| Module-private member used by an importer | `c._cache` or `m::Counter::_make()` outside the module that declares `Counter`: `'_cache' of 'Counter' is private to module 'm'` |
| Private type in a public signature | A public field, a public method or a free function naming a `_`-prefixed class, struct, enum or trait: `'make' is public but its result names the private type '_Node'; make the function private or the type public` |
| `__` on a top-level declaration | `fn __f()`, `class __C`: `function '__f': the '__' prefix makes a member private to its class or struct; a module's own function is spelled '_f'` |
| Assigning `self` | `self = C(1)` in a method: `self` names the object the method was called on (`cannot assign to 'self'`) |
| Binding `self` | A declaration, `for` loop variable, `match` binding (`self: C { … }`) or destructuring target named `self` in a method's body (`'self' cannot be used as a variable name in method 'm' of class 'C'; it is the implicit receiver`) |
| Empty class body | `class B extn A {}`, or a body that holds only comments: `class 'B' has no fields or methods: write 'class B extn A;' without a body`, with the header as written (`final`, type parameters and bounds, the superclass, the `is` list), at the `{` (a syntax error) |
| `__init__` in the class body | `class A { fn __init__() { … } }`; it goes in `impl A { … }` |
| Generic method in a class body | A class body's method declares type parameters of its own, `view fn map<U>(x: U) -> U` (a syntax error): `a class body's method cannot have type parameters of its own: its methods are virtual, and a generic method has no vtable slot; declare it in an 'impl' block, whose methods are called directly`; `__init__` and `__deinit__` take none either, in a class body or an `impl` block, each told by its own error (`'__init__' cannot have type parameters of its own: ...`) ([Generic Methods](13-generics.md#generic-methods)) |
| `impl` method name taken | An `impl` method or `static fn` has the name of a method of the class or a superclass, or a subclass declares one with an `impl` method's name |
| `impl` for another type | The block names a built-in type, an enum, or a class of another module |
