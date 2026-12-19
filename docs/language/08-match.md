# Match

`match` takes a value and runs the first **arm** whose pattern fits it. It is PaykanLang's
structured branching construct: it tells enum variants apart, compares a number or a string
against literals, checks the runtime class of an object, unwraps an optional, and handles
the errors of a result. This
chapter introduces each of these modes, gives tasks in `tasks` a priority, and then gives the
precise rules.

What a pattern can be depends on the type of the value, the **subject**. The mode is chosen
by the static type of the subject; you do not select it explicitly:

| Subject type | Mode | Arms compare against |
|--------------|------|----------------------|
| A class type (`Obj`, a user class, …) | **type mode** | the **runtime class** of the object |
| An `enum` | **variant mode** | the enum's **variants** (and binds a variant's fields) |
| A builtin (`int`, `float`, `bool`, `char`, `Str`, a sized numeric type) | **value mode** | **literal** values |
| An optional `T?` | **optional mode** | **present** (`T` arm) vs **absent** (`None` arm) |
| A result `T ! E`, or an error set's value | **result mode** | the **success** (a `T` arm, or `void` for `! E`) and **each error** (a `!` arm naming its type on a result; an unmarked arm on a set's value) |

## Matching enum variants

On an enum, each arm names a variant, **without** the `Enum::` prefix. A `match` that names
every variant is **exhaustive**, which the compiler knows, so a function that returns from
each arm needs no `return` after the `match` (see [Enums](07-enums.md#exhaustiveness)). To
handle only some variants, end with the wildcard arm `_`, which matches anything:

```pkn
import ::io;

enum Day { Mon, Tue, Wed, Thu, Fri, Sat, Sun }

fn isWeekend(d: Day) -> bool {
  match d {
    Sat { return True; }
    Sun { return True; }
    _   { return False; }
  }
}

fn main() -> int {
  io::println(Str(isWeekend(Day::Sun)) + " " + Str(isWeekend(Day::Wed)));
  return 0;
}
```

Output:

```
True False
```

## Matching values

On an `int`, `float`, `char`, `bool`, `Str` or a sized numeric type (`u8`, …), the arms are
literals, compared by value (strings by content):

```pkn
import ::io;

fn command(word: Str) -> Str {
  match word {
    "add"  { return "adding"; }
    "done" { return "completing"; }
    "list" { return "listing"; }
    _      { return "unknown command '" + word + "'"; }
  }
}

fn main() -> int {
  io::println(command("add"));
  io::println(command("list"));
  io::println(command("frobnicate"));
  let n = 2;
  match n * 3 {
    0 { io::println("zero"); }
    6 { io::println("six"); }
    _ { io::println("something else"); }
  }
  return 0;
}
```

Output:

```
adding
listing
unknown command 'frobnicate'
six
```

A negative number is a pattern too, `-` and the number written together or apart: `-1`,
`- 2.5`, and the smallest `int`, `-9223372036854775808` (which an expression writes
`-9223372036854775807 - 1`, [Basics](02-basics.md#literals)):

```pkn
import ::io;

fn sign(n: int) -> Str {
  match n {
    -1 { return "minus one"; }
    0 { return "zero"; }
    -9223372036854775808 { return "the smallest int"; }
    _ { return "something else"; }
  }
}

fn main() -> int {
  io::println(sign(-1) + ", " + sign(-9223372036854775807 - 1) + ", " + sign(5));
  return 0;
}
```

Output:

```
minus one, the smallest int, something else
```

Only a number follows the `-`: `-'a' { ... }` is the error `unexpected character literal;
expected a number after '-' in a match pattern`, at the `'a'`.

An arm is any literal of the subject's type, a hexadecimal or binary one too, and on an
`unsigned` the arms reach its whole range, up to `0xFFFF_FFFF_FFFF_FFFF`
([Basics](02-basics.md#literals)). An arm whose literal does not fit the subject's type is
the error an assignment of it is: `0xFF { ... }` on an `i8` is `the literal 255 does not fit
in 'i8' (-128 to 127)`.

```pkn
import ::io;

fn bits(u: unsigned) -> Str {
  match u {
    0 { return "none"; }
    0b1 { return "the lowest"; }
    0x8000_0000_0000_0000 { return "the highest"; }
    0xFFFF_FFFF_FFFF_FFFF { return "all of them"; }
    _ { return "some"; }
  }
}

fn main() -> int {
  io::println(bits(1) + ", " + bits(0x8000_0000_0000_0000) + ", " + bits(unsigned(-1)) + ", " + bits(6));
  return 0;
}
```

Output:

```
the lowest, the highest, all of them, some
```

A `bool` match with both `True` and `False` arms is exhaustive. On numbers and strings
there are always values you did not list, so a `match` that must produce a result needs a
`_` arm.

## Matching classes

On an object, the arms name classes, and an arm matches an object of its class or of any
subclass of it, as shown in [Classes](05-classes.md#checking-the-class-at-run-time). An arm
can bind the object to a name with the narrower type: `c: Circle { ... }`.

## Matching optionals

On an optional value (`int?`, `Str?`, `Task?`) the arms tell a present value from `None`.
This is how a parsed number is unwrapped
([Strings and conversions](04-strings-and-conversions.md)); [Optionals](12-optionals.md)
covers it, and [Optional Mode](#optional-mode--unwrapping-a-t) below gives the rules.

## Matching results

On a result of a function that can fail (`int ! ParseError`, see [Errors](20-errors.md)),
an unmarked arm names the success type and an arm that starts with `!` an error type
(`! e: ParseError { }`), and `e: _` binds whatever the arms above it leave. Such a `match` must
handle every case; [Result Mode](#result-mode--handling-a-t--e) below gives the rules.

## One arm

Where one case is the interesting one, the arm is written after **`as`**, in place of the
braces, as a `lock` statement names its cell's contents
([Concurrency](19-concurrency.md)). The block runs for what the arm names, and anything
else the subject may be is passed over:

```pkn
import ::io;

class Shape;
class Circle extn Shape { r: int; }

fn main() -> int {
  let s: Str? = "hello";
  match s as text: view Str {
    io::println(text);
  }

  let shape: Shape = Circle(3);
  match shape as c: view Circle {
    io::println("radius " + Str(c.r));
  }

  let plain: Shape = Shape();
  match plain as c: view Circle {
    io::println("not printed");
  }
  io::println("after");
  return 0;
}
```

Output:

```
hello
radius 3
after
```

The arm after `as` is written exactly as it is written in the braces, and means the same
thing: a binding and its type (`text: view Str`), a type or a variant alone (`match shape as
Circle { }`, `match st as Waiting { }`), or an error arm (`! e: Bad { }`). The binding is in
scope in the block alone, an `inout` one is written back to the subject there, and `match
move x as p: P { }` moves the subject as it does in the full form.

A subject whose every case must be taken is the one this form does not shorten. A result is
such a subject: `match parse(s) as v: int { }` is `the 'match' on 'int ! ParseError' does not
handle 'ParseError'`, as a `match` with that one arm in braces is. An error is never passed
over, so a result is written with all of its arms.

---

## Project: task priorities

Each task gets a priority. The enum has three variants; `priorityName` turns one into text,
and `parsePriority` reads the words a user would type. Since an unknown word must still
give a priority, it falls back to `Normal`:

```pkn
import ::io;

enum Priority { Low, Normal, High }

fn priorityName(p: Priority) -> Str {
  match p {
    Low    { return "low"; }
    Normal { return "normal"; }
    High   { return "high"; }
  }
}

fn parsePriority(word: Str) -> Priority {
  match word {
    "low"  { return Priority::Low; }
    "high" { return Priority::High; }
    "!"    { return Priority::High; }
    _      { return Priority::Normal; }
  }
}

class Task {
  title: Str;
  done: bool;
  priority: Priority;

  fn complete() { self.done = True; }

  view fn toString() -> Str {
    let box = if self.done then "[x]" else "[ ]";
    let marker = if self.priority == Priority::High then " !" else "";
    return box + " " + self.title + marker;
  }
}

impl Task {
  fn __init__(title: Str, priority: Priority) {
    self.title = move title;
    self.done = False;
    self.priority = priority;
  }
}

fn main() -> int {
  let a = Task("water the plants", parsePriority("low"));
  let b = Task("fix the leak", parsePriority("!"));
  let c = Task("read a book", parsePriority("whenever"));
  b.complete();
  io::println(a);
  io::println(b);
  io::println(c.title + " has priority " + priorityName(c.priority));
  return 0;
}
```

Output:

```
[ ] water the plants
[x] fix the leak !
read a book has priority normal
```

The rest of this chapter gives the precise rules.

---

## Quick Summary

- Syntax: `match <expr> { arm … }`. Each arm is `pattern { statements }`. One arm alone is
  written after `as`, without the braces: `match <expr> as <arm>` ([One arm](#one-arm)).
- **`match` is a statement, not an expression**: it does not produce a value. Arms act by
  running statements (assigning, calling, `return`ing).
- Arm patterns:
  - `TypeName { … }`: type/variant pattern, no binding.
  - `name: TypeName { … }`: type pattern that **binds** the narrowed object to `name`; on
    an enum, `name: Variant { … }` binds the variant's fields. It is the **owning**
    spelling, so where the `match` reads its subject — a variable, a parameter, a field —
    an arm binding a move-only part says how it binds instead, and `match move x { … }`
    moves `x` and binds owned parts ([Bindings](#bindings)).
  - `name: view TypeName { … }` / `name: inout TypeName { … }`: the binding borrows the
    subject, read-only or as its storage ([Borrowing the subject](#borrowing-the-subject)).
  - `literal { … }`: value pattern (`int`, `float`, `bool`, `char`, or `Str` literal, or
    a negative number, `-1 { … }`; a numeric literal takes a sized subject's type, `match
    b { 255 { … } }` with `b: u8`, and one that does not fit it is an error, `-1` on an
    `unsigned` as when assigned).
  - `_ { … }`: wildcard catch-all.
  - `name: _ { … }`: in result mode only, binds what the arms above leave
    ([Result Mode](#result-mode--handling-a-t--e)).
  - `! name: Error { … }`: on a result only, an arm that takes an error, never the value.
    Every arm of a result that names an error starts with `!`, also where the value's type
    is an error too (`err::Status ! err::Status`). On an error set's value, as on a single
    error or in any other mode, no arm is marked.
- The first matching arm wins, and only that one runs; there is no fallthrough.
- `_` must be the **last** arm. Any arm after it is unreachable and rejected.
- Each arm body is its own scope and is fully type-checked.
- If no arm matches, nothing happens and execution continues after the `match`. A `match`
  may be **exhaustive** (covers every case) and then needs no `_`; otherwise a `_` arm is
  required wherever every path must produce a result.
- A tuple, an array, a struct or a function value cannot be a subject (`match subject must
  be a class type, got '(int, int)'`; `match on a struct ('S') is not supported yet: a
  struct is a value, not an object`).

---

## Type Mode — matching on the runtime class

When the subject is a class-typed value, `match` dispatches on the object's **runtime class**.
This is how you test and downcast a value held under a more general static type such as `Obj`
or a base class.

```pkn
a: Animal = Dog();
match a {
  Dog  { io::println("a dog"); }
  Cat  { io::println("a cat"); }
  Bird { io::println("a bird"); }
  _    { io::println("some other animal"); }
}
```

### Subclasses and arm order

A type arm matches when the object's runtime class is the arm's class **or a subclass of
it**, as everywhere else an object of a subclass is one of its superclass: a `Labrador` can
be stored in a `Dog` variable or passed for a `view Dog` parameter, and it matches a `Dog`
arm. The first arm that matches runs, so an arm for a subclass goes before the arm of its
superclass:

```pkn
import ::io;

class Animal;
class Dog extn Animal;
class Labrador extn Dog;
class Cat extn Animal;

fn describe(a: view Animal) -> Str {
  match a {
    Labrador { return "a labrador"; }
    Dog      { return "some other dog"; }
    Animal   { return "an animal that is no dog"; }
  }
}

fn main() -> int {
  io::println(describe(Labrador()));
  io::println(describe(Dog()));
  io::println(describe(Cat()));
  return 0;
}
```

Output:

```
a labrador
some other dog
an animal that is no dog
```

The `Animal` arm names the subject's own class, so it matches every object the subject can
hold: like `_`, it makes the `match` exhaustive, and `describe` needs no `return` after it.

An arm placed after the arm of a class it is or derives from can never run, and is rejected:

```pkn
class Animal;
class Dog extn Animal;
class Labrador extn Dog;

fn describe(a: view Animal) -> Str {
  match a {
    Dog      { return "a dog"; }
    Labrador { return "a labrador"; }
    _        { return "another animal"; }
  }
}

fn main() -> int {
  return 0;
}
```

Error:

```
error: unreachable arm: the 'Dog' arm above already matches it
```

### Valid arm types

In type mode, every arm type must be the subject's type or a subtype of it. Naming an unrelated
class is an error, as is naming a type that does not exist:

```pkn
match a {          // a: Animal
  Car { }          // error: type 'Car' is not a subclass of 'Animal'
}

match x {          // x: Obj
  Dragon { }       // error: match arm has unknown class type 'Dragon'
}
```

A subject typed as `Obj` accepts any class as an arm, since every class is a subtype of `Obj`.

An arm may name an **abstract class** (one with a pure virtual method it does not implement,
[Classes](05-classes.md#pure-virtual-methods-and-abstract-classes)): it matches the objects
of its subclasses.

```pkn
import ::io;

class Shape { view fn area() -> float; }
class Square extn Shape {
  side: float;
  view fn area() -> float { return self.side * self.side; }
}

fn describe(o: view Obj) -> Str {
  match o {
    s: view Shape { return "a shape of area " + Str(s.area()); }
    _        { return "something else"; }
  }
}

fn main() -> int {
  io::println(describe(Square(3.0)));
  io::println(describe("text"));
  return 0;
}
```

Output:

```
a shape of area 9
something else
```

---

## Bindings

A type arm may bind the narrowed object to a name with `name: TypeName`. Inside that arm body the
name has the arm's type, so you can access fields and call methods directly:

```pkn
x: Obj = Dog("Rex");
match x {
  d: Dog {
    io::println(d.name);          // d has type Dog here
    io::println(d.bark());
  }
  _ { }
}
```

What a binding may do with what it names depends on what is matched. Where the `match`
**reads** its subject — a variable, a parameter or a field, a call's `inout` result, or a
conditional with a branch that is one of these — an arm that binds a move-only part (an
object, a `Str`, a value holding one) says how it binds:

- `d: view Dog` **borrows** the subject: the subject keeps the object, and the binding
  reads it, calls its `view fn` methods and is passed on to `view` parameters, but is not
  stored, moved, returned or written through (the errors are below). A copy of it is made
  with `clone()` when its type is [Cloneable](06-traits.md#cloneable).
- `d: inout Dog` borrows it to change the object in place
  ([Borrowing the subject](#borrowing-the-subject)).
- `d: shared Dog`, `d: shared mutable Dog` copy the reference the subject holds, which
  asks the subject for that form ([A qualified subject](#a-qualified-subject)).

The bare spelling, `d: Dog`, is the **owning** one, so the subject must be one the `match`
takes:

- `match move x` moves `x` at the `match`, as by `move x`, and the arm owns what it binds,
  which it may store, return or hand on with `move d`; under a unique subject the binding
  writes the object too.
- On a temporary (a call's result, a constructor), the binding owns what it binds, as a
  local does.

A Copyable part (a number, a `bool`, an enum of such fields) is copied into the binding
whatever the subject, so its arm is written bare.

```pkn
class Animal { n: int; }
class Dog extn Animal;

fn main() -> int {
  let a: Animal = Dog(1);
  match a {
    d: Dog { }
    _ { }
  }
  return 0;
}
```

Error:

```
'd' binds part of 'a', which the 'match' reads: write 'd: view Dog' to read it, or 'd: inout Dog' to change it
```

An owned binding is in the subject's form ([A qualified subject](#a-qualified-subject)):
under a `shared` subject it reads the object and calls its `view fn` methods (`'d' is
immutable (a 'shared Dog'; write 'shared mutable Dog' to change it); cannot assign to its
field 'n'`). To change a borrowed subject's object in place, match on a variable or field
with an `inout` binding ([Borrowing the subject](#borrowing-the-subject)).

```pkn
import ::io;

class Animal { n: int; }
class Dog extn Animal;

fn keep(d: Dog) -> int { return d.n; }
fn show(d: view Dog) -> int { return d.n; }

fn main() -> int {
  let a: Animal = Dog(1);
  match a {
    d: view Dog { io::println(show(d)); }               // a borrow: a keeps the Dog
    _ { }
  }
  match move a {
    d: Dog { d.n = 2; io::println(keep(move d)); } // the arm owns it
    _ { }
  }
  return 0;
}
```

Output:

```
1
2
```

```pkn
class Animal { n: int; }
class Dog extn Animal;

fn keep(d: Dog) -> int { return d.n; }

fn main() -> int {
  let a: Animal = Dog(1);
  match a {
    d: view Dog {
      d.n = 2;
      let e = d;
      let k = keep(d);
    }
    _ { }
  }
  return 0;
}
```

Error:

```
'd' is a 'view' local; cannot assign to its field 'n'
'd' is a 'match' binding, a borrow of 'a' ('match move a' binds what it owns); it cannot be stored, only read or passed to a 'view' parameter
'd' is a 'match' binding, a borrow of 'a' ('match move a' binds what it owns); it can only be passed to a 'view' parameter, and parameter 1 of 'keep' is not one
```

The binding is scoped to its arm body. Redeclaring the binding name inside the same body is an
error:

```pkn
match x {
  d: Dog {
    d: int = 1;   // error: redeclaration of variable 'd'
  }
}
```

Bindings are available on type arms (including the `T` arm of an optional) and on the arms
of an enum's variants with fields, which bind the fields
([Variant Mode](#variant-mode--matching-on-an-enum)): value-pattern arms, the arms of a
variant without fields and `_` do not bind.

### A qualified subject

A binding holds its subject's [form](19-concurrency.md#who-holds-an-object-the-qualifiers),
as a part of it does. A downcast of a `shared Animal` binds a `shared Dog`: like any
`shared` reference it is Copyable, so the arm may store it or hand it on, and it reads the
object. On a `shared mutable Animal`, the binding writes the object too.

You may write the form on the arm, `d: shared Dog`. It must then be the subject's, the
writes included: `d: shared mutable Dog` takes a `shared mutable` subject, and a unique
subject's binding is written plain. An arm with no binding follows the same rule
(`the arm matches part of a 'shared Animal': its type is 'shared Dog', not 'atomic
Dog'`).

```pkn
import ::io;

class Animal { n: int; }
class Dog extn Animal;

fn main() -> int {
  let s: shared Animal = Dog(1);
  let m: shared mutable Animal = Dog(2);
  kept: shared Dog? = None;
  match s {
    d: shared Dog { kept = d; }           // a 'shared Dog', copied out
    _ { }
  }
  match m {
    d: shared mutable Dog { d.n = 3; }   // the form, written
    _ { }
  }
  match kept { d: view Dog { io::println(Str(d.n)); } None { } }
  io::println(Str(m.n));
  return 0;
}
```

Output:

```
1
3
```

```pkn
class Animal { n: int; }
class Dog extn Animal;

fn main() -> int {
  let s: shared Animal = Dog(1);
  match s {
    d: shared mutable Dog { }
    _ { }
  }
  let a: Animal = Dog(2);
  match a {
    d: shared Dog { }
    _ { }
  }
  return 0;
}
```

Error:

```
'd' binds part of a 'shared Animal': its type is 'shared Dog', not 'shared mutable Dog'
'd' binds part of an 'Animal': its type is 'Dog', not 'shared Dog'
```

A [borrowing](#borrowing-the-subject) binding is in the subject's form too:
- A `view` arm reads the subject in its form.
- An `inout` arm of a `shared mutable` subject names `shared mutable` storage, so what
  `mem::replace` takes out through it is a `shared mutable` reference, never a unique one.

A borrowing arm takes no written qualifier: `'view' arm 'd' takes no qualifier ('shared
mutable'): a borrow binds the subject whatever its form`. In a template's code, a binding keeps
the form a type argument gave. For example, `v: T` on a `view T?` subject, with T =
`shared mutable Node`, is a `shared mutable Node`, and its `clone()` is a copy of the reference
([Qualifiers in a type](19-concurrency.md#qualifiers-in-a-type)).

A conditional subject is held in one form, so each of its branches must have it. A
`None` branch is allowed, and so is a new object becoming `shared`:

```
'n' binds part of a conditional whose branches have two forms, 'shared mutable Base' and 'atomic Base': a binding holds one
```

A `mutex` subject's class is its contents' class, and only a `lock` block reaches the
contents ([`mutex` cells](19-concurrency.md#mutex-cells-and-lock-blocks)). So a
type arm on a cell is an error, and so is a value-mode `match` on a `mutex Str`: `'c' is a
'mutex Str': reach its contents in 'lock c as c: view { }' (or 'inout')`. Match the block's binding instead, `lock c as v: view { match v { … }
}`. On an optional cell, `mutex Node?`, the arm naming `Node` binds the cell, a handle
that a `lock` block opens.

### Borrowing the subject

A binding may borrow the subject instead, written with a mode where the type goes, as for a
[local borrow](02-basics.md#local-borrows): `name: view TypeName { … }` or
`name: inout TypeName { … }`.

With `view`, the binding is a `view` local of the subject, whatever the subject is:

- nothing changes through it: no field or element write, only `view fn` calls, no `inout`
  argument (`'d' is a 'view' local; 'tick' is not a 'view fn'`);
- it can only be passed on to a `view` parameter, and if it shares what it holds (an
  object or a string) it is never stored or returned;
- it cannot be assigned (`cannot assign to 'view' local 'd'`);
- while it is live, from the start of the arm to its last use there, the variable the
  subject starts from cannot change (`'a' is viewed by 'view' local 'd' until 'd' is last
  used; 'tick' is not a 'view fn'`).

```pkn
fn describe(a: Animal) -> Str {
  match a {
    d: view Dog { return "a dog, " + d.name; }
    _ { return "an animal"; }
  }
}
```

With `inout`, the binding stands for the subject, narrowed to the arm's type, like an
`inout` local of it: assigning to it, or to its fields, changes the matched variable or
field. The binding holds the matched value, which goes back into the subject after the
binding's last use in the arm, or when the arm ends before then, whichever way it ends:
`return`, `break` or `continue`.

```pkn
import ::io;

class Animal { n: int; }
impl Animal { fn __init__(n: int) { self.n = n; } }
class Dog extn Animal;
impl Dog { fn __init__(n: int) { __super__(n); } }

fn main() -> int {
  a: Animal = Dog(1);
  match a {
    d: inout Dog { d = Dog(d.n + 1); }   // a now holds the new Dog
    _ { }
  }
  io::println(Str(a.n));
  return 0;
}
```

Output:

```
2
```

- The subject must be a place an `inout` argument could be: a variable, a field or a call's
  `inout` result (`match b.slot() { … }`, with `slot` returning `inout`), holding an object
  it is written through when it holds one (`a: Animal` above), not another expression
  (`'inout' arm 'd' needs a variable or a field to match on`), `self`, a
  `shared` object (`'a' is immutable (a 'shared Animal'; write 'shared mutable Animal' to
  change it); it cannot be bound by 'inout' arm 'd'`) or a `view` (`'v' is a 'view'
  parameter; it cannot be bound by 'inout' arm 'd'`).
  While the binding is live, what the call borrowed (its receiver, its `inout` arguments)
  is borrowed by it.
- A `let` subject lends its storage to the arm as a `let` of its own: the objects it holds
  are their own and the arm writes them (`a.c.sent = 1` where the payload holds a `Conn`),
  while what the subject holds in its own value stays frozen (`a.c = Conn(9)`, and `b.k = 2`
  where the payload is an `int`: `'st' is declared with 'let'; its fields are part of its
  value and cannot be assigned`, naming the subject, no `let` having been written on the
  binding). Nothing is reassigned through a binding that is read-only itself, so the `let`
  travels with it rather than refusing it; an arm's body is right here, unlike a parameter's,
  which is compiled apart and can carry no such restriction (so passing a `let`'s field to an
  `inout` parameter is still refused).
- The subject's storage is found once, when the `match` starts, and the binding's value is
  read there: a call on the way to it (`b.slot().a`, or `mk().a`), or the subject's own call
  (`b.slot()`), runs once, and the binding goes back to that storage, wherever another
  call would lead.
- What is assigned to the binding has its type, `Dog`, which the subject's storage can
  hold: `d = Animal(1)` is an error.
- While the binding is live, from the start of the arm to its last use there, the variable
  the subject starts from cannot be used except through it (`'a' is borrowed by 'inout' local 'd' until 'd' is last used; it cannot be used before
  then`).
- Another reference to the subject's object can still reach it: `g` after `g = h` in an arm
  of `match h.s`, a parameter that is the same object as `self`, or a variable `h` passed
  next to `h.s` to a function whose `inout` parameter is matched. What it writes there
  before the binding's last use does not change the binding, which keeps the arm's type
  (the variant, the present value, the subclass), and the binding's value replaces it at
  that last use; what it writes after stays, as does an assignment of the subject's
  variable then. An object the subject of the `match` is reached through (`o.h` in `match
  o.h.p.s`, with `p` a struct) is kept until then: if another reference replaces it
  (`g.h = H(...)` with `g = o`), the binding's value goes back to that object, which
  nothing else reaches any more.
- The `match` keeps the object it matched until it ends, so the arm can replace it.
- A tuple or a struct inside an optional (`p: inout Point` on a `Point?`) is the present
  value, put back as one, so a write through the binding changes the subject. A
  primitive or an enum inside one (`n: inout int` on an `int?`, `k: inout Suit` on a
  `Suit?`) cannot be changed this way yet (`'inout' arm 'n' cannot change the 'int' inside
  an optional yet`).

The mode goes after the colon: `view d: Dog { }` is a syntax error that shows the fix,
`d: view Dog`. A subject reached through a `view` (a `view` parameter, or `self.msg` in
a `view fn`) is read like any other, so its arm says `view` too, the only way it can
bind: `'m' binds part of 'self.msg', which the 'match' reads: write 'm: view Str' to read
it` ([A `view` stays a `view`](03-functions.md#a-view-of-a-reference-stays-a-view)).

---

## Variant Mode — matching on an enum

When the subject is an `enum`, each arm names a **bare variant** (not `Enum::Variant`):

```pkn
fn dirName(d: Direction) -> Str {
  match d {
    North { return "North"; }
    East  { return "East"; }
    South { return "South"; }
    West  { return "West"; }
  }
}
```

An enum `match` that names every variant is **exhaustive** and needs no `_`. Naming an identifier
that is not a variant of the subject enum is an error, and so is a qualified arm
(`base::Color::Green`). See [Using `enum` with `match`](07-enums.md#using-enum-with-match)
for the full enum treatment.

On a tagged union, an arm `name: Variant { … }` binds the fields of a variant that has them
([Variants With Fields](07-enums.md#variants-with-fields)): a copy when they are Copyable, a
borrow of a variable's or a field's move-only fields ([Bindings](#bindings)), or with
`view` or `inout` a borrow of the subject's own
([Borrowing the subject](#borrowing-the-subject)):

```pkn
fn area(s: Shape) -> float {
  match s {
    Empty { return 0.0; }
    c: Circle { return 3.0 * c.r * c.r; }
    r: Rect { return float(r.w * r.h); }
  }
}
```

---

## Value Mode — matching on a builtin value

When the subject is a builtin (`int`, `float`, `bool`, `char`, `Str`, or a sized numeric
type), arms are **literal patterns** and the subject is compared by value. The first equal
literal wins. The subject can be any expression of a builtin type: a variable, a call, a
temporary such as `a + b`, or even a literal (`match "s" { … }`).

```pkn
n: int = 2;
match n {
  1 { io::println("one"); }
  2 { io::println("two"); }     // taken
  3 { io::println("three"); }
  _ { io::println("many"); }
}
```

- **`int` / `float` / `char`** arms compare by value.
- **`Str`** arms compare by **content**, not reference identity:

  ```pkn
  greeting: Str = "World";
  match greeting {
    "Hello" { io::println("hi"); }
    "World" { io::println("hello world"); }   // taken — content match
    _       { io::println("other"); }
  }
  ```

- **`bool`** has only two values, so `True` / `False` arms are exhaustive without a `_`:

  ```pkn
  match flag {
    True  { io::println("yes"); }
    False { io::println("no"); }
  }
  ```

Each literal must have the same type as the subject, and a number must fit a sized one as
it must when assigned to it (`-1` on an `unsigned` is `the literal -1 does not fit in
'unsigned' (0 to 18446744073709551615)`). A literal of the wrong type, or a type-name arm in
a value-mode `match`, is an error:

```pkn
match n {            // n: int
  1     { }
  "two" { }          // error: match arm literal of type 'Str' does not match subject type 'int'
  _     { }
}

match x {            // x: int
  Animal { }         // error: match on a value of type 'int' requires literal patterns, not type names
  _ { }
}
```

---

## Optional Mode — unwrapping a `T?`

When the subject is an optional type `T?` (see [Optionals](12-optionals.md)), `match` is the
way to get at the wrapped value. The arm naming `T` itself matches **every present value**,
whatever its runtime subclass, and binds it as `T`; a `None` arm (or `_`) covers the absent
case:

```pkn
match find(head, key) {          // find returns Node?
  n: Node { io::println(Str(n.v)); }
  None    { io::println("not found"); }
}
```

Compared with type mode:

- The `T` arm matches every present value, as a class arm matches every object of its
  class: a `Leaf` stored in a `Node?` is matched by `n: Node`. An arm naming a strict
  subclass tests the present value's class, as in type mode, and must come before the `T`
  arm (anything after the `T` arm is unreachable and rejected: `unreachable arm: the 'Node'
  arm above already matches every non-None value`). Either may name an abstract class.
- A `T` arm alone is **not exhaustive**; `T` together with `None` (or `_`) is, and then the
  `match` satisfies the "always returns" and field-initialisation analyses.

A `None` arm is only valid on an optional subject: a subject of a class type, `Obj`
included, is never `None`. An `Obj?` is matched as any class optional is, each subclass arm
a class test, the `Obj` arm every other present value:

```pkn
match found {                    // found: Obj?
  d: Dog { io::println("a dog"); }
  s: Str { io::println(s); }
  x: Obj { io::println("something else"); }
  None   { io::println("nothing"); }
}
```

---

## Result Mode — handling a `T ! E`

When the subject is a result `T ! E` (or `! E`), or an error set's value, the arms tell the
success apart from each error ([Errors](20-errors.md)):

```pkn
match parse(text) {
  n: int          { io::println("got " + Str(n)); }
  ! e: ParseError { io::println(e.message()); }
}
```

- **The success arm** names the success type and takes the success whatever its runtime
  class, as an optional's `T` arm does. On `! E` it is `void { … }`, which binds nothing.
  An arm on a result that is not marked always takes the success.
- **An error arm starts with `!`**: `! e: NotFound { … }` names an error of the set and
  binds the error. It takes an error, never the value, also where a type is both, as in
  `err::Status ! err::Status`; there the `match` handles both (or leaves one to `_` or
  `e: _`):

  ```pkn
  match buf.copy(0) {                  // an err::Status ! err::Status
    s: err::Status   { io::println("stored " + s.message()); }
    ! e: err::Status { io::println("failed " + e.message()); }
  }
  ```

  An error arm written without its mark is `'NotFound' is an error of 'int ! NotFound', and
  an error arm starts with '!': write '! e: NotFound'`. The mark goes only on an arm that
  names an error: `! n: int` on an `int ! A` is `'int' is the value of 'int ! A', not an
  error: drop the '!'`, and on a subject that is not a result `a '!' arm takes an error of a
  result; on an 'Animal' drop the '!'`.
- **The mark belongs to a match on a result only**, where an arm can take the value or an
  error. On an error set's value (`A | B`: an `e: _` that holds errors), as on a single
  error, every arm names an error and none is marked (`e: NotFound { … }`), so an inner
  `match e { b: B { … } _ { … } }` reads the same whether `e` is a `B` or a `B | C`. A `!`
  arm there is `a '!' arm takes an error of a result; on an 'A | B' drop the '!'`.
- **An arm naming a strict subclass of a class error**, `! s: Sub { … }`, is a runtime test
  of the error's class, as in type mode: it takes an error of `Sub` or of a subclass of it,
  and comes before the arm of the error it derives from. After that arm, or after the arm of
  a class `Sub` derives from, it is unreachable (`unreachable arm: the 'Base' arm above
  already matches it`). It may name an abstract class.
- **An arm naming a superclass of some errors**, `! a: Animal { … }` on an
  `int ! Dog | Cat | Rock`, takes each of them the arms above left, as an object of that
  class, and counts for them: an arm after it for `Dog`, `Cat` or a subclass of either is
  unreachable (`unreachable arm: the 'Animal' arm above already matches it`). It cannot be
  `inout`, since an `Animal` written through it need not be a `Dog`.
- **`e: _ { … }`** binds what the arms above leave: one error as itself, several as an error
  set's value (`A | B`), the success alone as the success type, the success and some errors as
  a smaller result. **`_ { … }`** drops it. Either is the last arm. On a subject of another
  mode, `e: _` is an error: `'e: _' binds what the arms above leave of a result or an error
  set; on an 'Animal' write '_', or name a type`.
- **The arms must handle every case**, the success and each error, or a `_` or `e: _` must
  take what is left: `the 'match' on 'int ! A | B' does not handle 'B': add a '! B' arm, or an
  'e: _' or '_' arm`. A `match` on an error set's value need not be exhaustive.
- **Bindings** follow variant mode ([Bindings](#bindings)): on a variable, a parameter or a
  field, a move-only part is borrowed; on a temporary, or with `match move r`, the arm owns
  it. An `inout` arm on a result goes back into its subject as the case it binds, whatever
  that is, as in variant mode. A reference success is changed through it as the success's
  form allows, as an optional's value is, so a `shared K ! E` reads it only; an error, which
  takes no qualifier, always changes
  ([Errors](20-errors.md#matching-a-result-result-mode)).

---

## The Wildcard `_`

`_` matches anything and is the catch-all. It must appear as the **last** arm; anything after
it can never run:

```pkn
match x {
  _   { }
  Dog { }   // error: unreachable arm: wildcard '_' must be the last arm
}
```

`_` is optional. When no arm matches the subject's value, the `match` simply runs no arm and
execution continues after it, so `match 3 { 1 { … } }`, a type match that leaves some classes
uncovered, or an enum match naming one variant all compile. A `_` (or full coverage: every enum
variant, or both `bool` values) is needed only where every path must produce a result, such as
a `match` that ends a non-`void` function by returning from each arm; without it the function
is rejected with "does not always return a value".

On a result or an error set, `_` may bind what the arms above leave
([Errors](20-errors.md)), and such a binding says how it binds it as a named type's arm does:
`e: view _` reads it, `e: inout _` changes it in place.

---

## Arm Bodies

An arm body is a normal block: it has its own scope, may declare locals, and is fully
type-checked. Errors inside an arm are reported like any other code:

```pkn
match x {
  d: Dog {
    sound: Str = d.bark();   // local to this arm
    io::println(sound);
  }
  Dog {
    y: int = 3.14;           // error: initializer of type 'float' does not match declared type 'int' for variable 'y'
  }
  _ { }
}
```

---

## Exhaustiveness and Control Flow

`match` participates in the same flow analysis as the rest of the language. When a `match` is the
last thing in a function whose every path must `return` a value, the analysis treats the `match`
as guaranteeing a result only if it is exhaustive: every arm returns *and* the arms cover every
case (via `_`, all enum variants, both `bool` values, an arm naming the subject's class on
an object, or `T` and `None` on an optional). A `match` with uncovered cases and no
fallthrough is rejected:

```pkn
fn main() -> int {
  let x: Obj = Dog();
  match x {
    Dog { return 0; }
    Cat { return 1; }
    // no '_' arm and no return after the match —
    // error: non-void function 'main' does not always return a value
  }
}
```

The same exhaustiveness rule lets `match` satisfy field-initialisation analysis inside `__init__`
(see [Fields](05-classes.md#fields)): a field assigned in every arm of an exhaustive `match`
counts as definitely assigned.

---

## Common Patterns

### Matching an error result

`io::open()` returns an `io::File ! err::Status` ([Errors](20-errors.md)): the file, or the
`err::Status` that says why the open failed. Match it in [result mode](#result-mode--handling-a-t--e), an arm for the
success's type and a `!` arm for the error's:

```pkn
match io::open("/tmp/data.txt", io::Mode::Read) {
  f: io::File {
    while True {
      match f.readln() {
        line: Str { io::print(line); }
        _         { break; }      // the error: the end of the file
      }
    }
  }
  ! e: err::Status { io::printerrln("open failed: " + e.message()); }
}
```

### Unwrapping parsed primitives

`s.toInt()` / `s.toFloat()` return an `int?` / `float?`: `None` when `s` is not a valid
number. They are unwrapped in optional mode, and the arm binds a plain `int`:

```pkn
match s.toInt() {
  n: int { return "ok: " + Str<int>(n); }
  None   { return "not a number: " + s; }
}
```

### Detecting end of input

`readln()` returns a `Str ! err::Status` whose error at EOF has the code `EndOfFile`; the
error is matched by falling through to `_` (or a `! e: err::Status` arm):

```pkn
match f.readln() {
  line: Str { process(line); }
  _         { break; }   // the error
}
```

---

## Semantic Checks

| Error | Trigger |
|-------|---------|
| Subject is not matchable | The subject type supports neither type-, variant-, value- nor optional-mode matching: a tuple, an array, a struct or a function type |
| Arm type not a subtype | A type arm names a class that is not the subject type or a subtype of it |
| Unreachable class arm | A type arm after the arm of a class it is or derives from, which matches every object it would: `unreachable arm: the 'Dog' arm above already matches it` |
| Unknown arm type | A type arm names a class that is not declared anywhere |
| Unknown enum variant | A variant arm names an identifier that is not a variant of the subject enum, or a type that is no name (`a: int { }`: `'int' is not a variant of enum 'E': an arm names one of its variants, such as 'A'`) |
| Binding a variant without fields | `x: Variant { … }` where the variant has no fields to bind |
| Qualified variant arm | A variant arm is written qualified (`base::Color::Green`); arms use the bare variant name (`Green`) |
| Literal type mismatch | A value arm's literal has a different type than the subject |
| Literal out of range | A value arm's number does not fit the subject's sized type (`-1` on an `unsigned`, `256` on a `u8`), as when assigned to it |
| Type name in value mode | A value-mode `match` has a type-name arm instead of a literal |
| Binding redeclaration | An arm body redeclares the arm's binding name |
| Binding named `self` | In a method's body, an arm's binding is named `self`, which names the method's object or receiver (`'self' cannot be used as a variable name in method 'm' of class 'C'; it is the implicit receiver`) |
| `view` binding changed or passed on | A `name: view T` binding is assigned, written through, passed to a parameter that is not `view`, or stored; or the subject's variable changes while it is live |
| Bare arm of a subject the `match` reads | An arm binding a move-only part of a variable, a parameter, a field or a call's `inout` result is written bare, which is the owning spelling: `'d' binds part of 'a', which the 'match' reads: write 'd: view Dog' to read it, or 'd: inout Dog' to change it` (under a `shared` subject, `or 'd: shared Dog' to copy it`; through a `view`, only `'m: view Str'`) |
| Arm qualifier not the subject's form | A qualifier written on a type arm, with a binding or without, is not the subject's form, `mutable` included (`'d' binds part of a 'shared Animal': its type is 'shared Dog', not 'shared mutable Dog'`, `the arm matches part of ...`) |
| Qualifier on a borrowing arm | A `view` or `inout` arm is written with a qualifier (`'view' arm 'd' takes no qualifier ('shared mutable'): a borrow binds the subject whatever its form`) |
| Conditional subject of two forms | A binding's subject is a conditional whose branches are held in two forms (`'n' binds part of a conditional whose branches have two forms, 'shared mutable Base' and 'atomic Base': a binding holds one`) |
| Cell's contents outside a `lock` | A type arm tests the class of a `mutex` subject, or a value-mode `match` compares one (`'c' is a 'mutex Str': reach its contents in 'lock c as c: view { }' (or 'inout')`) |
| `inout` binding of something else | A `name: inout T` arm's subject is not a variable, a field or a call's `inout` result, is `self`, a `let` local, a `view` or a `weak` reference, or is an optional primitive or enum; or the subject's variable is used while the binding is live |
| Arm body type error | Any type error inside an arm body |
| Wildcard not last | A `_` arm is followed by another arm |
| Non-exhaustive match | A `match` leaves cases uncovered where every path must produce a value |
| `None` arm outside optional mode | A `None` literal arm on a non-optional subject |
| Unreachable arm after the `T` arm | A type arm follows the `T` arm of an optional-mode `match` |
| Not an error of the result | An unmarked result-mode arm names a type that is neither the success nor an error of the set: `'C' is neither the value nor an error of 'int ! A \| B': an unmarked arm names the value type ('int'), and a '!' arm one of its errors`; so does one naming a result that is not the value (`'Str ! B' is neither ...`), and for the subject's own type `'int ! A' is the whole result, not its value or an error: ...`; on an error set's value, `'int' is not an error of 'A \| B'` |
| Error arm without its mark | An unmarked arm on a result names an error of the set, a set of them (a type parameter that stands for a set value), a strict subclass of a class error or a superclass of some, not the value: `'NotFound' is an error of 'int ! NotFound', and an error arm starts with '!': write '! e: NotFound'` (`'A \| B' is a set of errors of ...`, `'Sub' is a subclass of 'Base', an error of ...`, `'Animal' is a superclass of 'Cat' and 'Dog', errors of ...`). An arm that has an error of its own marked (unreachable, `inout` on a call) has that error instead |
| Unhandled case of a result | A result-mode `match` leaves the success or an error to no arm: `the 'match' on 'int ! A \| B' does not handle 'B': add a '! B' arm, or an 'e: _' or '_' arm` (several: `add their arms ('int' and '! B'), ...`) |
| Error arm for the value | On a result whose value is also an error (`A ! A`), an unmarked arm takes the value, so a second one is `unreachable arm: the 'A' arm above takes the value of 'A ! A': write '! e: A' for the error` (on a `T ! A \| B` whose `T` is an `A \| B`, while errors of the set are left, `write '! w: T' for the error`), and an unhandled error is `the 'match' on 'A ! A' does not handle the error 'A': add a '! A' arm, or an 'e: _' or '_' arm` |
| `!` on the value's arm | A `!` arm names the success, which is not an error: `'int' is the value of 'int ! A', not an error: drop the '!'` (or `'void' is the success of '! A', ...`) |
| `!` on an arm that is no error | A `!` arm names a type that is not an error of the set: `'B' is not an error of 'int ! A': a '!' arm names one of its errors` |
| `inout` superclass error arm | A `!` arm naming a superclass of errors of the set is `inout`: `'inout' arm 'a' cannot bind 'Cat' and 'Dog' as their superclass 'Animal': an object of 'Animal' written through it need not be one of them; bind it without 'inout'` |
| `!` on a subject that is not a result | A `!` arm on a subject that is not a result, an error set's value included: `a '!' arm takes an error of a result; on an 'Animal' drop the '!'` (`on an 'A \| B' drop the '!'`) |
| `void` arm with a binding | `v: void { … }` on a `! E`: `a 'void' arm binds nothing: write the arm as 'void'` |
| `e: _` with nothing to bind | `e: _` where only the success of a `! E` is left (`'e' would bind the success of '! A', which has no value: write the arm as '_'`), or on a subject that is not a result or an error set's value |
