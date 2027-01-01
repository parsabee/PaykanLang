# Generics

Generic classes and functions are written once for any type. A `Stack<T>` works as a
`Stack<int>`, a `Stack<Str>` or a `Stack<Task>`, each fully type-checked. This chapter
shows how to declare and use them, gives `tasks` an undo history built on a generic stack,
and then states the rules: type arguments, inference, how generic bodies are checked, and
generics across modules. A type parameter's bounds (`<T is Showable>`) are covered in
[Traits](06-traits.md); variance is not supported.

## Generic classes

Type parameters go in angle brackets after the class name, and stand for a type
everywhere in the class:

```pkn
import ::io;

class Pair<A, B> {
  first: A;
  second: B;
  view fn swap() -> Pair<B, A> { return Pair<B, A>(self.second.clone(), self.first.clone()); }
}

impl Pair<A, B> {
  fn __init__(a: A, b: B) { self.first = move a; self.second = move b; }
}

fn main() -> int {
  let p = Pair<Str, int>("answer", 42);
  let q = p.swap();                 // Pair<int, Str>
  io::println(q.second + " = " + Str(q.first));

  let r = Pair(2.5, True);          // Pair<float, bool>, inferred
  io::println(Str(r.first) + " " + Str(r.second));
  return 0;
}
```

Output:

```
answer = 42
2.5 True
```

Each distinct list of type arguments makes a separate, ordinary class: `Pair<Str, int>` and
`Pair<int, Str>` are different types, and so are `Box<Dog>` and `Box<Animal>` even when
`Dog` extends `Animal` (there is no variance). A type argument's qualifier is part of it, so
`List<shared view Node>` is an instance of its own beside `List<Node>` ([Qualifiers in a
type](19-concurrency.md#qualifiers-in-a-type)). When the type arguments can be worked out
from the constructor's arguments, as in `Pair(2.5, True)`, you can leave them out.

## Generic functions

A free function can have type parameters too. They are usually inferred from the arguments;
when they cannot be (for example when the parameter appears only in the return type), write
them explicitly:

```pkn
import ::io;

fn lastOf<T>(xs: view [T]) -> view T {
  return xs[xs.len() - 1];
}

fn indexOf<T is Equatable>(xs: view [T], x: view T) -> int? {
  i = 0;
  while i < xs.len() {
    if xs[i] == x { return i; }
    i = i + 1;
  }
  return None;
}

fn three<T is Cloneable>(x: T) -> [T; 3] {
  return [x.clone(), x.clone(), move x];
}

fn main() -> int {
  io::println(Str(lastOf([3, 1, 4])));
  io::println(lastOf(["x", "y"]));
  io::println(indexOf(["a", "b", "c"], "c"));
  io::println(indexOf([1, 2], 5));
  let words = three<Str>("ab");      // a [Str; 3]
  io::println(Str(words.len()) + " " + lastOf(words));
  io::println(Str(three(7)[1] + 1 == 8));
  return 0;
}
```

Output:

```
4
y
2
None
3 ab
True
```

A slice parameter (`view [T]`, see [Slices](09-arrays.md#slices)) takes `T` from the
array's elements, so `lastOf` works on an array of any type and length. `lastOf` returns a
`view` of the caller's element, and `indexOf` an `int?` that is `None` when the value is
not there; it compares with `==`, which a `T` has only under `T is Equatable`
([Equatable](06-traits.md#equatable)). `three` makes its elements with `clone()`, which every `Cloneable` type has
([Cloneable](06-traits.md#cloneable)), and requires it with a bound, `T is Cloneable`
([below](#how-generic-code-is-checked)): `[x; 3]` copies `x`, which a `Str` does not allow.
[Inference](#inference) below gives the exact rules.

## How generic code is checked

A type parameter can name the traits its type argument must implement, as a **bound**:
`fn show<T is Showable>(x: T)` accepts only types with a `toString()`, and `io::println` is
declared just so. A trait such as `Showable` or `Hashable` is built in, and a program declares
its own with `trait` (see [Traits](06-traits.md)). A call with a type that lacks the trait
is an error at the call (`'Task' does not implement trait 'Named', which 'f' requires of
'T'`). That error is the only one: the instantiation's body is not checked, nor are the
bounds of the templates it uses or the bodies of the instantiations only it uses, also when
it is named before the program's `impl` blocks are known (a field's type, `m:
collections::HashMap<Foo, int>`), where the bound is checked once they are. An
instantiation the program uses elsewhere too, in a declaration or in any body (a generic
function's or a generic class's method included), is checked as ever.

Bounds or not, the body of a generic class or function is type-checked again for each set
of type arguments it is used with. If an operation does not work for one of them, the error
points at the generic code and says which instantiation needed it:

```pkn
class Doubler<T> {
  v: T;
  fn twice() -> T { return self.v + self.v; }
}

impl Doubler<T> {
  fn __init__(v: T) { self.v = move v; }
}

fn main() -> int {
  let a = Doubler<int>(21);     // fine: int has +
  let s = Doubler<Str>("ab");   // fine: Str has + too
  let b = Doubler<bool>(True);  // bool does not
  return 0;
}
```

Error:

```
error: operator '+' is not defined for types 'bool' and 'bool'
note: in instantiation of 'Doubler<bool>' requested here
```

An instantiation asked for by another one, in its fields or in its code, names that one
too, and so on out to the program's own request, the innermost first: an error in the
`__deinit__` of `Inner<int>`, a field of `Mid<int>`, which is a field of the `Outer<int>`
that `main` makes, has a note for each of the three. A function whose result is inferred
([Expression Bodies](03-functions.md#expression-bodies)) is checked where an instance of
it is first used, and its errors also name the instantiations that use is in, after the
ones it was asked for in.

A type argument may be a result, `cl::List<int ! ParseError>` or `id(parse(s))` binding `T`
to `int ! ParseError` ([Errors](20-errors.md#results-are-values)). The instance is checked
with it as with any type, so a `T?` there is an optional result and a `match` on a `T` is in
result mode, `==` on two `T`s compares results (so `cl::List<int ! E>`'s `indexOf` works),
and two rules keep the template's meaning
([Generic code](20-errors.md#generic-code)):

- **A dropped result is read as the template writes it.** In an instance's code an expression
  statement is the error `the result of 'f' (...) is not used` only when its callee's
  declaration writes its result with `!`. `self.items.pop();` in `cl::List<int ! E>`'s own
  code drops a `T` and is fine; `xs.pop();` in `main` drops an `int ! E` and is the error.
- **A call through a bound has the trait's signature.** With `S is Source` and `trait Source {
  view fn read() -> Str ! A | B; }`, `s.read()` is a `Str ! A | B` in every instance, also for
  an `S` whose `read()` declares fewer errors or none: its result converts to the trait's.
  Only a value the template writes as `S` goes through the bound (`s` with `s: S`). A call on
  a value written with its class (`g.read()` with `g: G`) has `G`'s own signature, also at
  `S = G`.

### The archetype check

Checked per instantiation, a template used only with `int` would hide a copy of its `T`:
an `int` copies, a class does not ([Copyable](06-traits.md#copyable)). So each template of a
module is checked once more. Every type parameter not bounded `Copyable` is given an
archetype, a class of its own that no program can name. Like every class, an archetype is
move-only. A copy of an archetype is reported at the template, whether or not any instance
asks for it:

```pkn
fn dup<T>(x: T) -> (T, T) { return (x, x); }

fn main() -> int {
  let p = dup(1);   // fine for an int: the copies are hidden
  return p.0;
}
```

Error:

```
error: 'T' is not 'Copyable': declare 'T is Copyable' to copy it
```

A copy is any of these:
- a value used twice, or read from a place into a slot that owns it without `move`;
- a value read out of a borrow: a `view fn`'s field returned, or a `view` parameter's
  element returned, stored or passed by value (`... to return a copy`, `... to pass a
  copy`);
- a `T` handed to a template that needs `T is Copyable` (`... for 'twice', which needs it`).

Fix it where the value goes:
- `move` it where it leaves, which works for every `T` (`self.v = move v;` in an
  `__init__`, `Res::Ok(move v)`);
- declare `T is Copyable` where it is copied;
- or put a copying method in a conditional `impl Box<T is Copyable>` block, which only the
  instances meeting the bound have (`..., or put the method in 'impl Box<T is Copyable>'`).
  A call of it on another instance says which bound is not met: `no method 'get' on type
  'Box<Node>': 'get' is in 'impl Box<T is Copyable>', and 'Node' is not 'Copyable'`, and for a
  `static fn`, `'Box<Node>' has no static function 'of': 'of' is in 'impl Box<T is
  Copyable>', ...`. A method that several conditional blocks have names each of them, and
  so does one of a trait's block (`... is in 'impl Named for Box<T is Copyable>', ...`).

The message names the parameter as the code does, an `impl R<U>` block's `U` included.

A conditional block's bound is any trait, as a template's is: a built-in one, or one of the
program's own, with type arguments (`impl Box<T is Conv<int>>`, `impl Box<T is Conv<T>>`).

```pkn
import ::io;

trait Named {
  view fn name() -> Str;
}

struct Dog {
  v: int;
}

impl Named for Dog {
  view fn name() -> Str { return "dog"; }
}

class Box<T> {
  v: T;
}

impl Box<T is Named> {
  view fn greet() -> Str { return "hi " + self.v.name(); }
}

fn main() -> int {
  io::println(Box(Dog(1)).greet()); // hi dog
  return 0;
}
```

Whether an instance has a conditional block is decided from its type arguments, wherever the
instance is first named: an argument declared later in the file, one that is itself an
instance, or one that holds the instance (`class Tree { kids: Box<Tree>?; }`), is judged
once its fields and its `impl` blocks are known. A bound on a field's type (`kids:
Set<Box<Node<T>>>`) and the `clone` that listing `Cloneable` (or a bodiless `impl Cloneable for`
block) derives wait for the same. So do the two blocks that lay a type out: a generic class's
`Cloneable`, listed or in an `impl Cloneable for` block, whose `clone` is virtual, and a block that declares `__init__`, which replaces the
default one.

A class is Sendable when no class derived from it holds what does not cross, and an
instance of a generic class is derived where it is first named. So a block bounded
`Sendable` may have joined `Box<Base>` before a `Sub<T> extn Base` that holds a
`shared` reference is first named; the block's sends are then refused in that instance
(`'Base' does not implement trait 'Sendable' ... (of class 'Sub<Node>', derived from
'Base')`). Name the subclass's instance first.

A parameter sent to another thread is reported the same way, by its missing `T is Sendable`
([Sendable](06-traits.md#sendable)): a `T` given to a task, made `atomic` or `mutex`,
returned from an `async fn` or handed to a template that needs `T is Sendable` (`'T' is not
'Sendable': declare 'T is Sendable' to send it to a task`). A parameter bounded `Copyable` has
no archetype, so what it sends is checked per instance.

A parameter named in an **error set** is reported the same way, by its missing `E is
Raisable` ([Raisable](06-traits.md#raisable)): every member of a set is an error, and only
the bound says so of a parameter, whatever its instances are given (`'E' is not 'Raisable':
declare 'E is Raisable' to name it in an error set`). A parameter bounded `Copyable` has no
archetype, so the member it stands for is checked per instance ([A type parameter as an
error](20-errors.md#a-type-parameter-as-an-error)).

Only copies, sends and a set's members are reported. Everything else an archetype lacks
(`+`, `Str(x)`, a method) is checked per instance, as before. The check runs only when the
module has no other error.

A parameter bounded by a trait other than `Copyable` (`K is Hashable`, `T is Showable`,
`T is ValueType`) is an archetype too, which meets the bound, whatever another archetype makes
of its type arguments (`B is Into<Other<A>>` of an `Other<W is Copyable>`). Its copies are
checked the same way: a value type that holds a unique object is move-only, so
`twice<T is ValueType>` copies only with `T is ValueType & Copyable`.

A parameter bounded `Copyable` copies, so it is given a type that meets its bounds instead
(`int`, `float`, `bool` or `Str`). A template whose `Copyable` parameter none of these meets is
not checked. A conditional block bounded `Copyable` on a parameter (`impl Pair<A is Copyable,
B>`) is checked with such a type there, and the archetypes elsewhere.

A generic method or generic `static fn` ([Generic Methods](#generic-methods)) is checked
once too, with an archetype for each of its own parameters and, in a generic type, for each
of the type's: `view fn twice<U>(u: U) -> (U, U) { return (u, u); }` needs `U is Copyable`
whether or not anything calls it.

What a copy needs is the code's own: a method's, its signature's, and a lambda's in it, a
static fn's, a field's type, an enum's payload. A `T is Copyable` instance copies a `view` of
its type argument's form as the argument copies: with `T` = `shared view Node`, the copy is the
same object.

An archetype has `Obj`'s methods and a `clone`. Code that needs another method of a bound
(a trait's own, `x.make()`) is checked per instance only, and so are the copies after it. A
class whose two conditional blocks give the same method under different bounds is checked
per instance only too, since an archetype meets both.

## Project: undo with a generic stack

`tasks` remembers the tasks it removes, so the last removal can be undone. The history is a
`Stack<Task>`, and since nothing about a stack depends on what it holds, `Stack<T>` is
generic. It keeps its items in a `[T?; 8]` with a count, so its empty slots are `None`.
`push` returns `False` when the stack is full, and `pop` returns `T?`, `None` when the stack
is empty. `push` stores its item with `move`: `x` is the stack's own, and a move-only value
goes into a slot only by `move` ([Memory](16-memory.md#ownership-transfers)); for an `int`
the move is a copy. `TaskList.add` stores its task the same way. An item leaves its slot
the same way, since reading it would copy it: `pop` takes the top item out by
[`mem::take`](../stdlib/memory.md#moving-values-out-of-places-swap-replace-and-take), which
leaves `None` in the slot, and `remove` moves the removed task and the ones after it by
`mem::replace`, which leaves a blank task in each slot it empties. An array element is an
`edit` place, as a variable is ([Functions](03-functions.md#edit-the-callers-storage)):

```pkn
import ::io;
import ::memory as mem;

class Stack<T> {
  items: [T?; 8];
  count: int;

  fn push(x: T) -> bool {
    if self.count == self.items.len() { return False; }
    self.items[self.count] = move x;
    self.count = self.count + 1;
    return True;
  }

  fn pop() -> T? {
    if self.count == 0 { return None; }
    self.count = self.count - 1;
    return mem::take(self.items[self.count]);
  }

  view fn size() -> int { return self.count; }
}

impl Stack<T> {
  fn __init__() {
    self.items = [None; 8];
    self.count = 0;
  }
}

class Task {
  title: Str;
}

impl Task {
  fn __init__(title: Str) { self.title = move title; }
}

class TaskList {
  tasks: [Task; 8];
  count: int;
  removed: Stack<Task>;

  fn add(t: Task) -> bool {
    if self.count == self.tasks.len() { return False; }
    self.tasks[self.count] = move t;
    self.count = self.count + 1;
    return True;
  }

  // Removes task number `n`, moving the ones after it down.
  fn remove(n: int) {
    if n < 1 or n > self.count { return; }
    self.removed.push(mem::replace(self.tasks[n - 1], Task("")));
    i = n;
    while i < self.count {
      self.tasks[i - 1] = mem::replace(self.tasks[i], Task(""));
      i = i + 1;
    }
    self.count = self.count - 1;
  }

  fn undo() {
    match self.removed.pop() {
      t: Task {
        let title = t.title.clone();
        if self.add(move t) { io::println("restored '" + title + "'"); }
        else { io::println("no room for '" + title + "'"); }
      }
      None    { io::println("nothing to undo"); }
    }
  }

  view fn titles() -> Str {
    out = "";
    i = 0;
    while i < self.count {
      out = out + (if i > 0 then ", " else "") + self.tasks[i].title;
      i = i + 1;
    }
    return out;
  }
}

impl TaskList {
  fn __init__() {
    self.tasks = [Task(""); 8];
    self.count = 0;
    self.removed = Stack<Task>();
  }
}

fn main() -> int {
  let list = TaskList();
  list.add(Task("buy milk"));
  list.add(Task("fix the leak"));
  list.add(Task("call mum"));
  list.remove(1);
  list.remove(1);
  io::println(list.titles());
  list.undo();
  io::println(list.titles());
  list.undo();
  list.undo();

  let numbers = Stack<int>();   // the same Stack, for ints
  numbers.push(1);
  numbers.push(2);
  let size = numbers.size();
  match numbers.pop() {
    top: int { io::println(Str(size) + " numbers, top " + Str(top)); }
    None     { }
  }
  return 0;
}
```

Output:

```
call mum
restored 'fix the leak'
call mum, fix the leak
restored 'buy milk'
nothing to undo
2 numbers, top 2
```

In [Modules and imports](15-modules.md), `tasks` is split into several files.

## Declaring a Generic Class

```pkn
class Box<T is Copyable> {
  v: T;
  fn get() -> T      { return self.v; }
  fn set(v: T)       { self.v = v; }
}

impl Box<T> {
  fn __init__(v: T) { self.v = v; }
}

class Pair<K is Copyable, V is Copyable> {
  k: K;
  v: V;
  fn key() -> K   { return self.k; }
  fn value() -> V { return self.v; }
}

impl Pair<K, V> {
  fn __init__(k: K, v: V) { self.k = k; self.v = v; }
}
```

`get`, `key` and `value` hand out copies of the fields, so their parameters are bounded
`Copyable` ([The archetype check](#the-archetype-check)); a class that only moves its values,
`self.v = move v`, takes any `T`.

- Type parameter names go in `<…>` right after the class name. Any identifier
  works; single capital letters are the convention.
- A parameter may not be repeated (`class P<T, T>`) and may not reuse the name
  of a type in scope (`class Bar<Foo>` when `Foo` is a class, `fn f<Str>`).
- A generic class may extend a concrete class, `class Wrap<T> extn Base { … }`, and any
  class may extend an instance of a generic class: `class Full extn Half<int> { … }`, or
  `class Pair<T> extn Half<(T, T)> { … }`, whose type arguments name its own parameters
  ([Generic superclasses](#generic-superclasses)).
- A generic class may mention its own instantiation in signatures
  (`fn link(n: Node<T>)`).

### Generic superclasses

A superclass may be an instance of a generic class. A class that extends `Shape<int>`
inherits that instance's fields and methods and overrides its virtual methods as it would
any class's; a generic class that extends `Shape<T>` does so for each of its instances, so
`Twice<int>` extends `Shape<int>`:

```pkn
import ::io;

class Shape<T> {
  size: T;
  view fn area() -> T;
  view fn name() -> Str { return "shape"; }
}

impl Shape<T> {
  fn __init__(size: T) { self.size = move size; }
}

class Square extn Shape<int> {
  view fn area() -> int { return self.size * self.size; }
  view fn name() -> Str { return "square"; }
}

class Twice<T is Copyable> extn Shape<T> {
  view fn area() -> T { return self.size; }
}

fn total(xs: view [Shape<int>]) -> int {
  t = 0;
  i = 0;
  while i < xs.len() {
    t = t + xs[i].area();
    i = i + 1;
  }
  return t;
}

fn main() -> int {
  let shapes: [Shape<int>; 2] = [Square(3), Twice(4)];
  io::println(Str(total(shapes)) + " " + shapes[0].name() + " " + shapes[1].name());
  return 0;
}
```

Output:

```
13 square shape
```

- `Shape<int>` is an ordinary class: `Square` and `Twice<int>` are its subclasses, given
  where a `Shape<int>` is expected and told apart by `match` (`s: view Twice<int> { … }`).
  `Twice<Str>` extends `Shape<Str>`, which is no `Shape<int>`.
- The subclass's `__init__` calls the instance's with `__super__(...)`. A class without
  one gets the default `__init__`, the superclass's parameters and then its own fields, so
  `Twice(4)` infers `T = int` from `Shape`'s `__init__(size: T)`.
- The type arguments meet the generic class's bounds: `class Twice<T> extn Sorted<T>`
  with `class Sorted<T is Hashable>` is checked where `Twice` is instantiated.
- A generic class named without its type arguments is no superclass (`superclass 'Shape'
  of class 'Box' is a generic class: write its type arguments, as in 'extn Shape<T>'`),
  nor is a type parameter (`class K<U> extn U`), a generic struct's or enum's instance
  (`superclass 'Pair<int, int>' of class 'P' is a struct, not a class`), or an instance
  of a `final` generic class (`cannot inherit from 'Leaf<int>': class is final`).
- A chain of superclasses that comes back to where it started is an error, through
  generic classes too (`class A<T> extn B<T>` and `class B<T> extn A<T>`: `cyclic
  inheritance involving class 'A'`).
- Another module's instance is extended like its own (`class Circle extn
  shapes::Shape<float>`), and so a module that others import cannot tell what is
  derived from an instance of its generic class: a field leaves such an object by `move`,
  and a `parallel for` body calls its virtual methods, only when the generic class is
  `final` ([Final classes](05-classes.md#final-classes)).

### `impl` Blocks

A generic class's `impl` block names its type parameters after the class's name, and
each instantiation gets the block's methods with the type arguments put in. The names
are the block's own: they need not be the ones the class uses.

```pkn
impl Box<T is Equatable> {
  view fn isSame(other: view Box<T>) -> bool { return self.v == other.v; }
}

trait Keyed<K> { fn key() -> K; }
impl Keyed<K> for Pair<K, V>;   // met by Pair's own key()
```

- The block names as many type parameters as the class has (`impl Pair<K, V>`), and
  `impl Box` without them is an error.
- Its methods are checked when the class is instantiated, like the class body's: a
  method name already in the class is reported for `Box<int>`, the instantiation.
- `impl Keyed<K> for Pair<K, V>` makes every instantiation implement the trait:
  `Pair<int, bool>` implements `Keyed<int>`, and meets a `T is Keyed<int>` bound. Listed in
  the class's header, `class Pair<K is Copyable, V is Copyable> is Keyed<K>`, it means the same.
- The class's `__init__` goes in one (it cannot be in the class body, see
  [Classes](05-classes.md)): `Box(3)` infers `T` from it.
- A generic class's `impl` block can have `static fn`s; one is called on an
  instantiation, `Box<int>::of(3)` (or `m::Box<int>::of(3)` through an import), and is that
  instantiation's function. The instantiation's arguments may be left to the call, as a
  constructor's are: `Box::of(3)` is `Box<int>::of(3)`, inferred from the arguments and from
  the type the result flows into (`b: Box<int>? = Box::none()`). Where neither gives them they
  are written (`'Box::none' is a function of the generic class 'Box': write
  'Box<...>::none(...)' with its type arguments`).
- A method of an `impl` block, and a `static fn`, can have type parameters of its own next
  to the class's: see [Generic Methods](#generic-methods).

A struct can be generic in the same way (`struct Pair<A, B> { a: A; b: B; }`, with
`impl Pair<A, B>` blocks): see [Generic structs](11-structs.md#generic-structs). So can an
enum, whose variants' fields name its type parameters (`enum Maybe<T> { Just(value: T),
Nothing }`): see [Generic Enums](07-enums.md#generic-enums).

## Declaring a Generic Function

```pkn
fn first<T>(xs: view [T]) -> view T { return xs[0]; }

fn unbox<T>(b: Box<T>) -> T { return b.get(); }

fn pick<A, B>(a: A, b: B) -> B { return b; }
```

A method of an `impl` block and a `static fn` can be generic too: see
[Generic Methods](#generic-methods).

A parameter written without its type has a type parameter of its own, after
the written ones: `fn pick(a, b) => b;` is generic in both parameters, as
`fn pick<A, B>(a: A, b: B) => b;` is (see [Untyped
Parameters](03-functions.md#untyped-parameters)).  So is a method's of an
`impl` block, and a `static fn`'s: `view fn scaled(k) -> int` is
`view fn scaled<K>(k: K) -> int`.

## Generic Methods

A method of an `impl` block, and a `static fn`, can declare type parameters of
its own, next to the type parameters of the type it belongs to:

```pkn
import ::io;

class Box<T> {
  v: T;
}

impl Box<T> {
  fn __init__(v: T) { self.v = move v; }

  // `U` is the method's own type parameter; `T` is the class's.
  view fn map<U>(f: (view T) -> U) -> Box<U> {
    return Box<U>(f(self.v));
  }

  // A `static fn` with a type parameter of its own.
  static fn withTag<U>(v: T, tag: U) -> (Box<T>, U) {
    return (Box<T>(move v), move tag);
  }
}

fn main() -> int {
  let b = Box<int>(20);
  let s = b.map(fn(n: view int) => "n=" + Str(n + 1));     // U = Str, inferred
  let f = b.map<float>(fn(n: view int) => float(n) / 8.0);  // U written out
  let t = Box<int>::withTag<Str>(7, "seven");               // both lists written
  io::println(s.v + " " + Str(f.v) + " " + Str(t.0.v) + " " + t.1);
  return 0;
}
```

Output:

```
n=21 2.5 7 seven
```

- **Where.** In an `impl` block of a class or a struct, generic or not: a `fn`, a
  `view fn`, a `shared fn`, an `async fn` and a `static fn`. A struct has only `impl`
  methods, so every method of a struct can be generic.
- **Type arguments** go where a free function's go, after the name: `b.map<float>(f)`,
  `Point::make<int>(1)`. They are inferred where a free function's are: from the
  arguments, from a lambda's result, and from the type the call flows into
  ([Inference](#inference)). A method's owner's come from its receiver; a `static fn`'s
  are written after the owner, `Box<int>::withTag(7, "seven")`, or inferred with the
  function's own, `Box::withTag(7, "seven")`. The type a call flows into is that call's own: in
  `let s: Str = k.none().toString();` the `Str` is `toString`'s, and `none` needs its type
  argument written. A method call on the left of `==`, or in the first arm of a
  conditional expression that flows into no typed slot, is typed before the other side, so
  it takes nothing from it: `x == k.none()` and `if c then x else k.none()` infer,
  `k.none() == x` and `if c then k.none() else x` do not.
- **Two lists.** In `Box<int>::withTag<Str>(7, "seven")` the first list is `Box`'s and the
  second is `withTag`'s. A list after the function's name is always the function's:
  `Box::withTag<Str>(7, "seven")` writes `withTag`'s and leaves `Box`'s to the arguments.
- **Bounds** work as on a free function: `view fn slot<K is Hashable>(k: view K) -> int`.
  One may name the type's parameters: `view fn of<U is Keyed<T>>(u: view U) -> T` in an
  `impl Slot<T>` block.
- **Names.** A method's own type parameter may not be named like a type or like a type
  parameter of its `impl` block (`type parameter 'T' of generic method 'map' shadows type
  parameter 'T' of the 'impl' block for 'Box'`).
- **Each instantiation** is an ordinary method of its type, named after its type arguments
  (`Box<int>.map<Str>`), or the function `Box<int>::withTag<Str>`. Its body is checked
  when it is first asked for, with the note `in instantiation of 'Box<int>.map<Str>'
  requested here`; a generic method nothing calls is only parsed, and
  [the archetype check](#the-archetype-check) reads it for copies and sends of its
  parameters.

### A generic method is called directly

A class body's methods are virtual: each has a slot in the class's vtable, the same in
every module. A generic method is as many functions as it has instantiations, so it has
no slot, and that is why it is declared in an `impl` block, whose methods are called
directly. A subclass inherits it and cannot override it; inside it, `self.area()` still
goes through the vtable.

```pkn
import ::io;

class Shape {
  view fn area() -> float;     // virtual: a vtable slot
}

impl Shape {
  // Called directly; a subclass inherits it and cannot override it.
  view fn measured<U>(unit: view U, show: (float, view U) -> Str) -> Str {
    return show(self.area(), unit);
  }
}

class Square extn Shape {
  side: float;
  view fn area() -> float { return self.side * self.side; }
}

fn main() -> int {
  let s = Square(1.5);
  io::println(s.measured("m2", fn(a: float, u: view Str) => Str(a) + " " + u));
  return 0;
}
```

Output:

```
2.25 m2
```

`s.measured<Str>(...)` on a `Square` is `Shape.measured<Str>`, whose `self` is a `Shape`.
A subclass that declares `measured` gets the errors of any `impl` method: in its body,
`method 'measured' of 'Shape' is declared in an 'impl' block and cannot be overridden`;
in an `impl` block, `class 'Square' already has a method 'measured' (from 'Shape')`.

A class body's method with type parameters is a syntax error at the `<`:

```pkn
class Shape {
  view fn area() -> float;
  view fn scaled<U>(k: U) -> float;
}

fn main() -> int { return 0; }
```

Error:

```
a class body's method cannot have type parameters of its own: its methods are virtual, and a generic method has no vtable slot; declare it in an 'impl' block, whose methods are called directly
```

So are `fn __init__<U>(...)` (`'__init__' cannot have type parameters of its own: a
type's constructor takes the type's`), `fn __deinit__<U>()` (`'__deinit__' cannot have
type parameters of its own: it runs when its object or value is destroyed, and no call
gives it type arguments`), each in a class body too, a method of an `impl Trait for`
block (`a method of an 'impl ... for' block cannot have type parameters of its own: a
trait's requirements have none`) and a trait's method (`a trait method cannot be
generic`). No requirement is generic, so a generic method meets none: `method 'map' of
'Box<int>' is generic and cannot meet the requirement 'map' of trait 'Mapper'`.

### What a generic method is not

- **A value.** A generic `static fn` named without a call is `'Point::make' is a generic
  function; a generic function cannot be a function value yet (wrap a call to it in a
  lambda)`. A method is never a value.
- **A way to bound the type's own parameters.** A method adds type parameters; a bound on
  `T` goes on the type or on a conditional `impl` block (`impl Box<T is Showable>`), whose
  generic methods are on the instances that meet it. Two blocks may give one name under
  different bounds, as for any method; an instance that meets both reports the clash
  (`class 'Two<int>' already has a method 'which'`).
- **Out of reach of an enum.** An enum takes `impl` blocks and generic methods like a
  struct ([Enums: Methods](07-enums.md#methods)); only a `static fn` named like one of its
  variants is refused (`a 'static fn' of an enum cannot be named like a variant: 'Tag::A'
  is variant 'A' of enum 'Tag'`).

## Using Type Arguments

Type arguments are accepted wherever a type is written:

```pkn
b: Box<int> = Box<int>(3);            // variable annotation and constructor
p: Pair<Str, int> = Pair<Str, int>("age", 42);
nested: Box<Box<int>> = Box<Box<int>>(b);
arr: [Box<int>; 2] = [Box<int>(1), Box<int>(2)];   // array of instantiations

class Holder {
  b: Box<int>;                         // field
  fn get() -> Box<int> { return self.b; }        // return type
}

impl Holder {
  fn __init__() { self.b = Box<int>(1); }
}

fn take(b: Box<Str>) -> int { … }      // parameter

match o {
  x: Box<int> { … }                    // match arm (with binding)
  Box<Str>    { … }
  _           { … }
}
```

`Box<int>` is a real class: it has fields, virtual methods, a constructor and
a destructor, and it takes part in `match`, `==`/`equals`, arrays and module
export exactly like a hand-written class.

## Inference

The type arguments of a generic **function** are inferred from the argument
types when they are not written:

```pkn
first([10, 20]);          // T = int
first(["a", "b"]);        // T = Str
unbox(Box<int>(4));       // T = int, found through Box<T>
first<Str>(words);        // explicit — always allowed
```

Inference looks through slices (`view [T]`, against an array's elements),
fixed arrays (`[T; 2]` or `view [T; 2]`, against a fixed array's elements),
cells (`atomic T` against a cell or an `atomic` result, `[atomic T; 2]` against an array of
cells or of numbers; a number gives an `atomic T` nothing, so `k(5, 2.5)` with
`fn k<T>(c: atomic T, t: T)` is `k<float>`),
tuples (`(A, B)`, element by element), optionals (`T?` against a `U?` or a
plain `U`), function types (`(T) -> U`, parameter by parameter and the
result, see [Function types and lambdas](14-function-types.md)) and instantiations
(`Box<T>`, or a generic struct's `Pair<A, B>`). A by-value or `edit` `T`, `T?` or `T ! E`
parameter takes a `shared` argument's form (`twice(s)` with `s: shared view Node` is `twice<shared view Node>`,
and `pass(x)` with `fn pass<T>(x: T ! E)` and `x: shared view Node ! E` is `pass<shared view Node>`,
a result's form being its value's), and a `view` one the plain type; a slice's, a tuple's or a function type's part takes the
part's form ([Qualifiers in a type](19-concurrency.md#qualifiers-in-a-type)). A `None` argument has no type of its own and
carries no information about `T`: `unwrapOr(None, Node(3))` infers `T = Node` from the
second argument, but `wrap(None)` alone cannot be inferred and needs
`wrap<Node>(None)`. A literal of numbers (`5`, `2.5`, `(7, 8)`, `[3, 4]`) takes the
type the other arguments give its parameter, as an operator's literal operand takes the
other operand's: `mem::replace(xs[0], 5)` with `xs: [u8; 2]` is `mem::replace<u8>`, and
`keep(p, (7, 8))` with `p: (i8, f32)` is `keep<(i8, f32)>`. So does one in a tuple beside
other elements, which the rest of the arguments or the tuple's own elements give a type:
`keep(p, (x, 5))` with `p: (i32, u8)` is `keep<(i32, u8)>`, and `both((y, 9))` with `fn
both<T>(p: (T, T))` and `y: u8` is `both<u8>`. Where the parameter's type names no type
parameter (`b: u8` of `fn k<T>(a: T, b: u8)`), the literal is of that type, as any call's
argument is; so are the literals of a tuple or an array where their part names none
(`first((7, 9))` with `fn first<U>(p: (u8, U))` gives a `(u8, int)`, and `[1, 2]` for an
`xs: view [u8]` is a `[u8; 2]`). Otherwise it is exact: a
parameter that appears twice must be deduced as the same type, and no promotion or
subtyping is applied: two literals of different types are a conflict (`same(1, 2.0)`
below), and a literal that does not fit the type the others give is an error (`keep(x,
300)` with `x: u8` is `the literal 300 does not fit in 'u8' (0 to 255)`). When inference
is impossible or ambiguous the call is an error with a hint to write the arguments
explicitly:

```pkn
fn mk<T>() -> int { return 1; }
mk();                     // error: cannot infer type parameter 'T' of 'mk' from the call arguments
mk<int>();                // ok

fn same<T>(a: T, b: T) -> T { return a; }
same(1, 2.0);             // error: cannot infer type parameter 'T' of 'same': deduced as both 'int' and 'float'
same<float>(1, 2.0);      // ok (1 promotes to float)
```

A type parameter the arguments leave open is taken from the type the call's value flows
into, when the function's result type names it: a declared variable, a parameter, a
`return`, a field, an array element, the other side of `==` or `!=` or the other arm of a
conditional expression (in either order: `none() == s` and `s == none()`), as for a
generic enum's variant ([Generic Enums](07-enums.md#generic-enums)). The arguments come
first, and what they determine stays theirs:

```pkn
fn none<T>() -> T? { return None; }
fn paired<T, U>(x: T) -> (T, U?) { return (move x, None); }
s: Str? = none();                       // T = Str, from the variable
p: (int, Str?) = paired(1);             // T = int from 1, U = Str from the variable
x = none();               // error: cannot infer type parameter 'T' of 'none' from the call arguments
```

A conversion's argument flows into no one type (`Str(x)` takes any `Showable`), so it
gives a call in it nothing: `Str(none())` is the same error as `x = none()`, and
`Str(first(vals))` takes `T` from `vals` alone.

A cell a place names (`n: atomic int`), given to a bare `T`, gives `T` only where nothing
else does. Then `T` is what the cell holds, which the call reads: `id(n)` with
`fn id<T>(x: T) -> T` is `id<int>`. An array of cells (`a: [atomic int; 2]`) is a move-only
value, so `id(a)` is refused as a copy of it, and `id(move a)` is `id<[atomic int; 2]>`.
Where the slot or another argument makes `T` the cell's type, the call is that instance, as
written: `b: Bx<[atomic int; 2]> = Bx(move a)` is
`Bx<[atomic int; 2]>(move a)`, and `two(freshArr(1), a)`, with `freshArr` returning an
`[atomic int; 2]`, is `two<[atomic int; 2]>(freshArr(1), a)`, which refuses to copy `a`. A
`move` of a cell hands the cell over, so `keep(move n)` is `keep<atomic int>`.

A generic **class** may be constructed without type arguments when they can be
inferred from its `__init__` parameters, or its fields' types when it has the
default `__init__` ([The default `__init__`](05-classes.md#the-default-__init__)):
`Box(3)` is `Box<int>(3)`, also for a `class Box<T> { v: T; }` with no `impl` block.

## Type Parameters Are Types

Inside a generic declaration `T` stands for the type argument and nothing
else. It can be used in annotations, `[T; 3]`, `view [T]`, `Box<T>`, tuple types
`(T, int)`, optional types `T?`, and `match` arms, but `y = T;` and `T()` are
errors ("type parameter 'T' cannot be used as a value"). Like any type's name,
it names no field, parameter or local of the declaration: `class D<T> { T: int;
v: T; }` is `'T' is a type name and cannot be used as a field name`, at the field
(once, whether or not `D` is instantiated), and `fn g<T>(T: int, y: T)` is `... as a
parameter name` (`T = 3;` in a body `... as a variable`), for each instantiation. An
`impl` block's type parameters are the names it gives them: in `impl Box<U> { … }`,
`U` is the type and `T` an ordinary name.

Tuples and optionals work inside templates and as type arguments:

```pkn
class Pair<A is Copyable, B is Copyable> {
  p: (A, B);
  fn swap() -> (B, A) { return (self.p.1, self.p.0); }
}

impl Pair<A, B> {
  fn __init__(a: A, b: B) { self.p = (a, b); }
}
fn orElse<T>(x: T?, d: T) -> T {
  match move x {
    v: T { return v; }
    None { return d; }
  }
}
b = Box<(int, Str)>((1, "a"));     // tuple type argument
m = ident<Node?>(n);               // optional type argument
```

A tuple type argument is a value like any tuple: `Box<(int, Str)>`'s field
holds the tuple's elements in place, a `T` parameter is a copy of one, and a
tuple meets a `T is Showable` bound when its elements do (`(int, Str)` does, a tuple
holding a function value does not).

Because each instantiation is checked separately, a `T?` in a template is
an optional of whatever `T` is: `Slot<int>` below holds an `int?` (an
optional primitive, see [Optional Primitives](12-optionals.md#optional-primitives)),
`Slot<Color>` a `Color?` and `Slot<(int, Str)>` an `(int, Str)?`, and `orElse(x, 0)` with
`x: int?` works as written above. When `T` is itself optional, `T?` would be a
nested optional, which is an error, as a written `int??` is: `Slot<int?>` and
`orElse<int?>(y, None)` are refused where they are instantiated (`field 'v' in class
'Slot<int?>' has nested optional type 'int??', which is not supported`, with a note at
the instantiation). A `T` that is optional is otherwise an ordinary argument:
`ident<Node?>(n)` above takes and returns a `Node?`.

```pkn
import ::io;

enum Color { Red, Green }

class Slot<T> {
  v: T?;
}

impl Slot<T> {
  fn __init__() { self.v = None; }
  fn put(x: T) { self.v = move x; }
}

fn main() -> int {
  let a = Slot<int>();
  a.put(3);
  let b = Slot<(int, Str)>();
  b.put((1, "one"));
  let c = Slot<Color>();
  c.put(Color::Green);
  io::println(a.v.toString() + " " + b.v.toString());
  match c.v {
    k: Color { io::println(k == Color::Green); }
    None     { io::println("empty"); }
  }
  return 0;
}
```

Output:

```
3 (1, one)
True
```

## How Errors Are Reported

A generic body is checked once per instantiation. An error is reported at the
template's source and says which instantiation was being checked, as the `Doubler<bool>`
example in [How generic code is checked](#how-generic-code-is-checked) shows: the error
points at `self.v + self.v`, and a note points at `Doubler<bool>(True)`.

A generic declaration that is never instantiated is only parsed, not checked, but for its
copies, which [the archetype check](#the-archetype-check) reports.
Nested instantiation is bounded: a class that instantiates itself with an
ever-growing argument (`inner: Bad<Bad<T>>`) stops with "exceeds the maximum
instantiation depth (16)". An argument that grows faster, as a tuple of two or
three of the last one (`n: C<(T, T, T)>?`), stops sooner: an instantiation
requested inside an instantiation of its own template, directly or through
other templates, a method's body or a function's included, that grows its
type arguments from that one's has a name of at most 4,096 characters, and the
one that passes it is "exceeds the maximum instantiation name length (4096
characters; this one has 4374)", the name cut to its first 60 characters
([the limits](../grammar.md#9-diagnostics-and-recovery)). It grows them when
one of its arguments holds one of that instantiation's, nested more deeply,
and coming back the same way would deepen it again: `C<(T, T)>` in `C<T>`,
`P<B, (A, A)>` in `P<A, B>`. What an argument holds is followed through the
type arguments written at each request on the way (`X<T>` holds `T`,
`L0<int>` nothing); an inferred one (`Box(x)`, `f(x)`) may hold any, so a
finite program that comes back through an inferred call still stops there.
Templates that instantiate one another without returning to one are held to
the depth only: ten classes each holding the next with a tuple of three of
their argument (`class L0<T> { v: T; n: L1<(T, T, T)>?; }`, and so on) are
accepted, the last name 354,296 characters long. So is a template that
instantiates itself with arguments that do not grow, however long they are:
`fn swap() -> Pair<B, A>` and `fn dup() -> Pair<A, A>` in `impl Pair<A, B>`
nest them no deeper (the `Pair<B, A>` of a `Pair<B, A>` is the first one
again), the `Pair<A, (A, A)>` of `fn grow() -> Pair<A, (A, A)>` is itself, and
`class X<T> { c: L0<int>?; }`, with the chain's last class holding an `X<T>`,
comes back to `X` with an argument that holds none of `X<int>`'s, whose own
`L0<int>` is the first one.

A type parameter used as a `match` arm (`T { … }`) is substituted first and then
follows the ordinary arm rules, so in an instantiation with `T = int` the arm is
rejected like any `int` arm.

## Modules

A module's generic classes and functions are exported with the rest of it,
and an importer instantiates them under the module's qualifier, in every
position a local template may be used: `gen::Box<int>(1)`, `gen::Box("s")`
(inferred), `b: gen::Box<Str>`, `gen::first(xs)`, and inside the importer's
own templates (`gen::Box<T>`).

```pkn
// lib/gen.pkn
import lib::util;
class Box<T> {
  v: T;
  view fn get() -> view T { return self.v; }
  view fn tag() -> Str { return util::bracket(Str(_serial())); }
}

impl Box<T> {
  fn __init__(v: T) { self.v = move v; }
}
fn _serial() -> int { return 7; }
fn mk() -> Box<int> { return Box<int>(41); }

// main.pkn
import lib::gen;
b = gen::Box<Str>("s");   // instantiated here
c = gen::mk();            // the module's own Box<int>
d = gen::Box<int>(1);     // the same class as c's
```

- **Names in a body are the module's.** A template's body is resolved where
  it is declared: `_serial`, `Box` and `util::bracket` above are what
  `lib::gen` declares and imports, whatever the importer calls those names
  (its own `_serial`, its own `util`). So are the traits its bounds name: an
  importer's own trait of the same name never satisfies one. A name the
  module does not declare names nothing in the body, whatever the importer
  declares, and another module's private name is the error the module's own
  code gets. A template may use the module's
  [private](15-modules.md#private-to-the-module) names: the importer runs
  that code, it just cannot write the names.
- **Checked per instantiation, as the module would check it.** An error in
  the body is reported in the template's file, with the instantiation note
  at the request, and what it advises to write is the module's code, with
  the module's import aliases (`write 'cl::List<...>'`, `'R::No'`). A
  bound by the module's own trait is the exception: the
  importer cannot instantiate such a template yet, which is reported at the
  request ([Traits](06-traits.md#not-supported-yet)).
- **One class per instantiation per program.** `gen::Box<int>` is one class
  whoever instantiates it: the template's module, the importer, or another
  importer. Values pass between them, and inference sees through them (a
  `fn peek<T>(b: Box<T>)` of `lib::gen` binds `T = int` from a `Box<int>` any
  of them made). An instantiation is compiled once per program.
- **An instance is its template's.** An instance is named by its template,
  whichever module made it: your own `class Box<T>` instantiated as
  `Box<Str>` and `gen::Box<Str>` are two classes, as two modules'
  `Box<int>`s are, and a generic function named like a template
  (`fn Buffer<T>`) has instances of its own beside `mem::Buffer<int>`. A
  message names an instance short where that says which it is, and by its
  module where two of one name meet (`initializer of type 'other::Box<int>'
  does not match declared type 'm::Box<int>'`). This holds for a library's
  private templates too ([the standard library](../stdlib/index.md)). A
  type that is not generic is its module's, whatever its name
  ([Modules](15-modules.md#types-belong-to-their-module)).
- A generic class's or struct's `impl` blocks go with it, `impl Trait for`
  blocks too, and each instantiation checks their methods as the module
  would check its own, whichever module makes it: an importer's
  `gen::Box<float>` is an error when `Box<float>` is one in `lib::gen`, even
  for a method the importer never calls. `impl Hashable for Box<T>` makes
  every instantiation `Hashable`. A block of the module's own trait gives an
  importer's instantiation that trait as well as its methods, and the
  importer may name the trait itself
  ([#147](https://github.com/parsabee/PaykanLang/issues/147),
  [Traits](06-traits.md#traits-across-modules)).
- A type's [generic methods](#generic-methods) and generic `static fn`s go
  with it too, those of a class or struct that is not generic included: an
  importer calls `lib::Point`'s `p.scaled<int>(...)` and
  `lib::Point::make<Str>(...)`, and makes the instantiation it calls. One is
  `Point.scaled<int>` whichever module makes it, and a program keeps one
  copy.
- A module's `.pkm` holds its templates: an importer instantiates them from
  a prebuilt or cached module as from its source (the standard library's
  `::collections` is one). Each module compiles its own copy of the
  instantiations of other modules' templates it uses, so its `.pkm` is the
  same in every program; a program keeps one copy of each
  ([`docs/design/pkm.md`](../design/pkm.md) §4.8). Editing a template's body
  recompiles the modules that import its module, directly or not
  ([The compilation cache](15-modules.md#the-compilation-cache)).

## Syntax Notes

- `a < b` stays a comparison everywhere; `f<int>(x)` is a generic call because
  the `>` is followed by `(`, and `Maybe<int>::Nothing` a generic enum's variant
  because it is followed by `::` and a name. The one ambiguous shape is `g(a < b, c > (d))`,
  which reads as a generic call — parenthesise a comparison to get the other
  meaning.
- A method's name follows the same rule: `b.map<float>(f)` is a generic method's call
  because the `>` is followed by `(`, and `x.m < y` stays a comparison. `g(a.b < c, d >
  (e))` reads as a call of `a.b<c, d>(e)`.
- After `Box<int>::`, a second list is the function's own: `Box<int>::withTag<Str>(7,
  "seven")`.
- A type argument list closes at a `>` with `=` directly after it: `x: Box<int>= v;`
  declares `x`, and `fn mk() -> Box<int>=> Box(1);` has an expression body.

## Semantic Checks

| Error | Trigger |
|-------|---------|
| Wrong number of type arguments | `Box<int, Str>` for a one-parameter class, `f<int, int>(…)` |
| Unknown generic | `Nope<int>` with no such class |
| Type arguments on a non-generic | `f<int>(1)` where `f` is ordinary; `Str<int>` in a type position (`t: Str<int>`) — as an expression, `Str<int>(n)` is a conversion constructor ([Conversions](04-strings-and-conversions.md#conversions)) |
| Missing type arguments | `b: Box = …` for a generic `Box` |
| Type parameter used as a value | `y = T;`, `T()` inside a generic body |
| Type parameter as a name | A field, a parameter (of a function, a method, a `static fn` or a lambda), a local or a `for` variable named like a type parameter of its declaration: `class D<T> { T: int; … }`, `fn g<T>(T: int, y: T)`, `T = 3;`: `'T' is a type name and cannot be used as a field name` (`... as a parameter name`, `... as a variable`) |
| Duplicate / shadowing type parameter | `class P<T, T>`, `class Bar<Foo>` when `Foo` is a type, `impl Box<Foo>`; reported once, at the declaration, whose uses (`P<int, int>(1)`, `P(1)`) are not reported again |
| Type parameter as a bound | `fn f<T, U is T>`, `class C<T, U is T>`, `view fn m<T, U is T>`: `'T' is a type parameter of 'f', not a trait` (of `'C'`, of `'m'`), a parameter named `Show` too; a trait named like the parameter is that trait |
| A `static fn` the type does not have | `SB::nope(1)`, `SB::nope<int>(1)`, `Point::nope(1)`, and a method called as one, `Point::get()`: `'SB' has no static function 'nope'` (`'Point' has no static function 'get'`); one the type has, whose type's arguments nothing gives, `SB::none()`: `'SB::none' is a function of the generic struct 'SB': write 'SB<...>::none(...)' with its type arguments` |
| A variant with type arguments of its own | `EB<int>::One<int>(1)`: `'EB<int>::One' is a variant, which takes no type arguments of its own: write 'EB<int>::One(...)'`; `EB::One<int>(1)`: `'EB::One' is a variant of the generic enum 'EB': write 'EB<...>::One(...)' with its type arguments`; a name that is no variant, `EB<int>::nope<int>(1)`: `enum 'EB<int>' has no variant 'nope'` |
| `impl` type parameters | `impl Box` or `impl Box<T, U>` for a one-parameter `Box`, `impl A<T>` for a non-generic `A` |
| Generic superclass | the generic class named without type arguments, `class H extn GC { … }`: `superclass 'GC' of class 'H' is a generic class: write its type arguments, as in 'extn GC<U>'`; type arguments for a class that is not generic, `class A extn Animal<int>`: `'Animal' is not a generic class and takes no type arguments`; a generic struct's or enum's instance: `superclass 'Pair<int, int>' of class 'P' is a struct, not a class`; a `final` generic class's instance: `cannot inherit from 'Leaf<int>': class is final`; a chain of superclasses back to the class, through generic classes too: `cyclic inheritance involving class 'A'` |
| Generic method outside an `impl` block | A class body's method with type parameters of its own, `view fn map<U>(x: U) -> U` (a syntax error): `a class body's method cannot have type parameters of its own: its methods are virtual, and a generic method has no vtable slot; declare it in an 'impl' block, whose methods are called directly`; `fn __init__<U>(...)`: `'__init__' cannot have type parameters of its own: a type's constructor takes the type's`; `fn __deinit__<U>()`: `'__deinit__' cannot have type parameters of its own: it runs when its object or value is destroyed, and no call gives it type arguments` (each in a class body too); in an `impl Trait for` block: `a method of an 'impl ... for' block cannot have type parameters of its own: a trait's requirements have none` ([Generic Methods](#generic-methods)) |
| A generic method's type parameters | `fn map<U, U>(...)`: `duplicate type parameter 'U' in generic method 'map'`; `fn map<Str>(...)`: `type parameter 'Str' of generic method 'map' shadows a type of the same name`; `fn map<T>(...)` in `impl Box<T>`: `type parameter 'T' of generic method 'map' shadows type parameter 'T' of the 'impl' block for 'Box'` (a `static fn`'s say `generic function 'Box::of'`) |
| Type arguments of a generic method | `b.map<int, int>(f)`: `generic method 'Box<int>.map' expects 1 type argument(s), got 2`; on a method that is not generic, `p.get<int>()`: `method 'get' of 'Point' is not generic and takes no type arguments`; on a builtin method, `n.toString<int>()`: `method 'toString' of 'int' is not generic and takes no type arguments`; on a field of function type, `p.cb<int>(2)`: `'cb' is a field of function type; a call through it takes no type arguments`; on a `static fn` that is not generic: `'Point::zero' is not generic and takes no type arguments`; on one an instance does not have, `Box<int>::nope<int>(1)`: `'Box<int>' has no static function 'nope'`, as without the type arguments |
| A public generic member's signature | a type private to the module written in the signature of a public generic method or `static fn` of a public type, `view fn leak<U>(u: view U) -> _Loc`: `method 'leak' of 'Pub' is public but its result names the private type '_Loc'; make the method private or the type public` (a private type as a type argument is fine: `p.apply<_Loc>(...)`) |
| A generic method and a trait | a requirement whose only method of the name is generic: `method 'map' of 'Box<int>' is generic and cannot meet the requirement 'map' of trait 'Mapper'` |
| A generic method's name | declared again, generic or not, in the type or a class derived from it: `class 'Square' already has a method 'measured' (from 'Shape')`; in a subclass's body: `method 'measured' of 'Shape' is declared in an 'impl' block and cannot be overridden` |
| Name reuse | a class or function named like a generic declaration |
| Error inside an instantiation | any ordinary error in a body, reported with the instantiation note |
| A result dropped in an instance | an expression statement whose callee writes its result with `!` (`-> U ! E`): `the result of 'f' ('int ! E') is not used: ...`, with the instantiation note; one whose callee writes a `T` bound to a result is not reported ([Errors](20-errors.md#rule-2-a-result-is-not-dropped)) |
| A type parameter in an error set without the bound | `-> U ! E` with `E` a type parameter the template does not bound `is Raisable`, used or not: `'E' is not 'Raisable': declare 'E is Raisable' to name it in an error set` ([The archetype check](#the-archetype-check)) |
| A conditional block's method on another instance | a method or `static fn` of an `impl Box<T is Copyable>` block, called on a `Box<Node>`: `no method 'get' on type 'Box<Node>': 'get' is in 'impl Box<T is Copyable>', and 'Node' is not 'Copyable'` |
| Copy of a parameter without bounds | a template's copy of an unbounded `T`, used or not: `'T' is not 'Copyable': declare 'T is Copyable' to copy it` ([The archetype check](#the-archetype-check)) |
| Send of a parameter without bounds | a template's send of a `T` not bounded `Sendable`, used or not: `'T' is not 'Sendable': declare 'T is Sendable' to send it to a task` ([The archetype check](#the-archetype-check)) |
| Inference failure / ambiguity | see [Inference](#inference) |
| Instantiation depth exceeded | 17 instantiations deep, each in the one before (a field, a signature, an `impl ... for` block or a body): a chain of distinct templates, `class L1<T> { a: L0<T>?; }` and so on, `instantiating 'L0<int>' exceeds the maximum instantiation depth (16)`; a template in the chain already, as self-instantiation with a growing argument, `instantiating 'Bad<…>' exceeds the maximum instantiation depth (16); a generic class may not instantiate itself with an ever-growing type argument`. Reported once for the chain's outermost instantiation: the template's other instantiations inside it are not made |
| Instantiation name too long | an instantiation inside one of its own template's that grows its type arguments from that one's, and a name over 4,096 characters, `n: C<(T, T, T)>?`: `instantiating 'C<((((((int, …' inside an instantiation of 'C' exceeds the maximum instantiation name length (4096 characters; this one has 4374); a generic class may not instantiate itself with an ever-growing type argument` |
| Bounds that grow their own instance | a bound that names an instance of its own template with a growing argument, checked before the instance is made, at a use: `class G<W is Conv<G<(W, int)>>>`, `checking the bounds of 'G<…>' exceeds the maximum instantiation depth (16); a generic class may not name itself in its bounds with an ever-growing type argument`; growing faster, `G<(W, W, W)>`, a name over 4,096 characters with an argument nested more deeply than the first's: `checking the bounds of 'G<(((((((N, N, N), …' inside a check of the bounds of 'G' exceeds the maximum instantiation name length (4096 characters; this one has 8748); …` |

## Not Supported Yet

Variance, default type arguments, explicit specialisation, generic
trait requirements, generic methods in a class body (a virtual method has one vtable slot),
and a generic method or function as a function value. Each instantiation is compiled on its
own, also over class-type arguments; sharing one compiled copy among those would be an
optimisation a program cannot observe.
